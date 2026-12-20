# SPDX-License-Identifier: MIT OR Apache-2.0
# Copyright © 2026 Andrew Haines
"""Offline checks of the SGX544 (USSE2) microkernel image. No GPU.

    SGX_ASM=.../sgx-asm python3 -I ukernel/test_usse2.py

sgx2-asm is taken from beside SGX_ASM (or SGX2_ASM), sgx2-disasm from beside
sgx2-asm. Checks:
  - without UK_USSE2_GUESS the build stops and names exactly the forms
    usse2.py lists as gaps;
  - with every gap guessed, the image disassembles through sgx2-disasm with
    only the guessed words left undecoded, and as many of them as were
    guessed;
  - every ld/st carries moe (h21: base + 4*i on the SGX544);
  - h18 is set only in nop (the end flag the hardware confirmed) and in the
    fixed word fa440700, and the
    task ends only there;
  - every br lands on the instruction its label resolved to (the targets are
    relative, 20 bits, signed);
  - the control-block patch site is a limm with the 0xdbeef placeholder the
    driver's loader checks for (pvrsgx_fw.c, fw_limm());
  - the event task (EVENT_EMIT) is limm r0, the emitpds patch site, limm r4,
    emit, fa440700 and nop [end], with no memory operation, and the worker after it
    starts with the ctlblk patch site;
  - idf=drop builds and leaves no idf word.
"""
import json
import re
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import usse2  # noqa: E402


def build(tmp, guess):
    env = dict(os.environ)
    env.pop("UK_USSE2_GUESS", None)
    env.pop("SGX_CORE", None)
    if guess is not None:
        env["UK_USSE2_GUESS"] = guess
    b, j = os.path.join(tmp, "u.bin"), os.path.join(tmp, "u.json")
    p = subprocess.run([sys.executable, "-I", os.path.join(HERE, "build.py"), "sgx544", b, j],
                       env=env, capture_output=True, text=True)
    return p, b, j


def words(path):
    data = open(path, "rb").read()
    return [struct.unpack_from("<II", data, i) for i in range(0, len(data), 8)]


def main():
    asm = os.environ.get("SGX_ASM")
    asm2 = os.environ.get("SGX2_ASM") or (asm and os.path.join(os.path.dirname(asm), "sgx2-asm"))
    if not asm or not asm2 or not os.path.exists(asm2):
        sys.exit("test_usse2.py: set SGX_ASM (with sgx2-asm and sgx2-disasm beside it)")
    dis2 = os.path.join(os.path.dirname(asm2), "sgx2-disasm")
    fails = []

    def check(ok, what):
        print(f"  {what}  {'OK' if ok else 'FAIL'}")
        if not ok:
            fails.append(what)

    with tempfile.TemporaryDirectory() as tmp:
        p, _, _ = build(tmp, None)
        named = {f for f in usse2.GAPS if f"\n  {f}:" in p.stderr}
        check(p.returncode != 0 and named == {"idf"},
              f"no guesses: the build stops on {', '.join(sorted(named)) or 'nothing'} (idf only)")

        p, b, j = build(tmp, "all")
        check(p.returncode == 0, "every gap guessed: the image builds")
        if p.returncode:
            print(p.stderr)
            sys.exit(1)
        man = json.load(open(j))
        w = words(b)
        guessed = sum(g["uses"] for g in man["guesses"].values())
        text = subprocess.run([dis2, b], capture_output=True, text=True).stdout.splitlines()
        undecoded = [i for i, t in enumerate(text) if t.startswith(("no match", "unknown"))]
        check(len(text) == len(w) and len(undecoded) == guessed,
              f"{len(w)} words; undecoded {len(undecoded)} = guessed {guessed}")

        cls = [hi >> 27 for lo, hi in w]
        ldst = [i for i, c in enumerate(cls) if c in (0x1d, 0x1e)]
        check(all(w[i][1] >> 21 & 1 for i in ldst), f"{len(ldst)} ld/st, every one with moe")

        # the fixed word fa440700 has h18 set too; it is not a task end
        h18 = [i for i, (lo, hi) in enumerate(w) if hi >> 18 & 1 and text[i] != "fa440700"]
        nop_end = [i for i in h18 if text[i].startswith("nop") and "end" in text[i]]
        # smlsi has nosched at h18 (usse2-isa.md); the microkernel has none
        check(h18 == nop_end and len(nop_end) > 0,
              f"h18 only in nop [end] and fa440700 ({len(nop_end)} task ends)")

        entries = {v // 8 for v in man["entries"].values()}
        bad = []
        nbr = 0
        for i, t in enumerate(text):
            body = t.split(") ", 1)[1] if t.startswith("(") else t
            if body.startswith("br #"):
                nbr += 1
                tgt = i + int(body.split("#", 1)[1].split()[0])
                if tgt not in entries:
                    bad.append((i, t))
        check(not bad and nbr > 0, f"{nbr} br, every target a label")

        off = man["patches"]["ctlblk"] // 8
        lo, hi = w[off]
        check(text[off].startswith("limm r17") and (lo & 0x1fffff) == 0xdbeef
              and not (hi & 0x0003f1f0), "ctlblk patch site: limm r17, #0xdbeef")

        # every ldr loads the pair r14/r15 and is waited for; every task end
        # has fa440700 before it
        lds = [i for i, t in enumerate(text) if t.startswith("ldr ")]
        check(lds and all(text[i].startswith("ldr r14, #") and text[i + 1] == "wdf" for i in lds),
              f"{len(lds)} ldr, each into r14 and followed by wdf")
        strs = [i for i, t in enumerate(text) if t.startswith("str ")]
        check(len(strs) > 0 and all((w[i][1] >> 16) == 0xfe29 for i in strs), f"{len(strs)} str")
        check(all(text[i - 1] == "fa440700" for i in nop_end),
              f"every task end ({len(nop_end)}) has fa440700 before it")
        check(not any(re.search(r"\br1[45]\b", t) for t in text if not t.startswith(("ldr r14", "or "))
                      ) and all(not re.search(r"\br15\b", t) for t in text),
              "r14/r15 only in the ldr rewrites")

        # EVENT_EMIT: the event task is six words with no memory operation and
        # no core register access, fa440700 before nop [end]; emitpds is r2's limm
        ev, wk = man["entries"]["event"] // 8, man["entries"]["worker"] // 8
        epds = man["patches"]["emitpds"] // 8
        lo, hi = w[epds]
        check(text[ev:wk] == ["limm r0, #8390912", text[epds], "limm r4, #0", "emit.t2 r0, r1, r2 [f12 f13 imm=2115]",
                              "fa440700", "nop [end]"] and epds == ev + 1
              and w[ev + 3] == (0x00c00082, 0xfb20b108) and w[ev + 4] == (0, 0xfa440700)
              and text[epds].startswith("limm r2") and (lo & 0x1fffff) == 0xdbeef
              and not (hi & 0x0003f1f0),
              "event task: limm r0 #0x00800900, limm r2 #emitpds, limm r4 #0, emit, "
              "fa440700, nop [end]")
        check(man["patches"]["ctlblk"] // 8 == wk, "the worker starts with the ctlblk limm")

        p, b, j = build(tmp, "idf=drop")
        w2 = words(b) if p.returncode == 0 else []
        idf = [x for x in w2 if x == (0, 0xf8200000)]
        check(p.returncode == 0 and not idf and len(w2) == len(w) - man["guesses"]["idf"]["uses"],
              "idf=drop: no idf word left")

    print("all OK" if not fails else f"{len(fails)} FAILED")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
