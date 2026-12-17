# SPDX-License-Identifier: MIT OR Apache-2.0
# Copyright © 2026 Andrew Haines
"""The USSE2 layer: ukernel.py's instruction text, as the SGX545 spells it, for
sgx2-asm (mesa/src/sgx/isa/sgx2.xml).

ukernel.py's handlers stay shared; build.py runs every line of a USSE2 core's
program through translate() before it resolves the labels. Sources: the USSE2
page, docs/porting/cores/usse2-isa.md (its "Settled on the hardware" table and
its corpus words), and the SGX544 fact sheet, docs/porting/cores/sgx544-a31.md
("The first task ran", "Ten stores per EDM task").

What the layer does with each form:

  kept       the text assembles through sgx2-asm as it is: limm, the bitwise
             classes, imae and ima16, test, ld/st (every one carries [moe],
             so the address is base + 4*i), wdf, lapc, br, str (immediate
             index), emit (the one word the docs give), fa440700 (one word,
             meaning unknown). Of these the hardware has run nop [end],
             br, limm, and/or with immediates, imae as an add, ld/st with
             [moe], ldr/str, emit and fa440700; the rest are corpus forms.
  rewritten  ba LABEL      -> br LABEL: br is relative and sign-extended from
                              bit 19 (hardware); ba has no USSE2 word.
             ldr rD, #i    -> ldr r14, #i; wdf; or rD, r14, #0: ldr's
                              destination field counts register pairs, and
                              whether it writes the odd half too is unknown,
                              so every load goes to the pair r14/r15, which
                              the handlers never use (checked), and is
                              waited for before the copy (usse2-isa.md,
                              "Settled on the hardware", ldr (immediate)).
             nop [end]     -> fa440700; nop [end]: without that word before a
                              task's end the core starts no further event
                              task until a reset (sgx544-a31.md, "One event
                              task per reset without fa440700"). Not doubled
                              where the program has it already.
             mov d, s [mask=1] -> or d, s, #0: class 0x05 is re-encoded on
                              USSE2, and or #0 is the compiler's own move.
  dropped    phas.i        no USSE2 form. The EDM programs that ran on the
                              SGX544 had no phase instruction.
  gaps       idf, setl, savl: no USSE2 form is known. translate()
             refuses them (Gap) unless the build names them in UK_USSE2_GUESS;
             then each is encoded as the SGX545 encodes it (sgx-asm), on the
             guess that the special class kept those words as it kept nop,
             limm and wdf. idf may instead be named "idf=drop", leaving the
             wdf after it alone, as the stage-4 store program ended.

Nothing in the gaps' list is emitted without its name in UK_USSE2_GUESS.
"""
import re

# The forms no USSE2 encoding is known for: what the SGX545 word would be and
# why that is only a guess. The keys are what UK_USSE2_GUESS takes.
GAPS = {
    "idf": "data fence (SGX545: other group op 0). The fact sheet ran the path-0 "
           "word after stores (all ten landed; path 1 takes a store's place); "
           "what it waits for is unknown",
    "setl": "set the link register from a register (SGX545: flow op 3). Not in "
            "usse2-isa.md",
    "savl": "save the link register to a register (SGX545: flow op 4). Not in "
            "usse2-isa.md",
}

# The one alternative a gap has: idf=drop.
DROPPABLE = {"idf"}

_PRED = re.compile(r"^(\(!?p\d\)\s*)?")

# The pair every ldr loads into (ldr's field counts pairs); the handlers must not use it.
LDR_PAIR = 14


class Gap(Exception):
    """Forms with no known USSE2 encoding, and where the program uses them."""

    def __init__(self, uses):
        self.uses = uses          # form -> {label: count}
        lines = ["no USSE2 encoding is known for these forms (ukernel/usse2.py):"]
        for form, where in uses.items():
            n = sum(where.values())
            lines.append(f"  {form}: {n} use(s): {GAPS[form]}")
            lines.append("    in " + ", ".join(f"{k} ({v})" for k, v in where.items()))
        lines.append("Name them in UK_USSE2_GUESS (e.g. UK_USSE2_GUESS="
                     + ",".join(uses) + ") to build with the SGX545's words for them.")
        super().__init__("\n".join(lines))


def parse_guesses(spec):
    """UK_USSE2_GUESS: comma-separated forms of GAPS, "idf=drop", or "all"."""
    out = {}
    for tok in filter(None, (t.strip() for t in (spec or "").split(","))):
        if tok == "all":
            out.update({k: "sgx545" for k in GAPS})
            continue
        form, _, how = tok.partition("=")
        if form not in GAPS:
            raise ValueError(f"UK_USSE2_GUESS: {form!r} is not a gap ({', '.join(GAPS)})")
        if how and not (how == "drop" and form in DROPPABLE):
            raise ValueError(f"UK_USSE2_GUESS: {tok!r}: only idf=drop is an alternative")
        out[form] = how or "sgx545"
    return out


def mnemonic(text):
    """The instruction's mnemonic without its predicate and modifiers."""
    body = _PRED.sub("", text.strip())
    return body.split(None, 1)[0].split(".", 1)[0] if body else ""


def translate(lines, guesses):
    """Map Asm.lines to USSE2. Returns (lines, used): lines as Asm.lines, with
    ("i45", text) for a guessed form sgx-asm encodes; used = the guesses taken,
    form -> (count, "sgx545" or "drop"). Raises Gap listing every use of a form not guessed."""
    out, missing, used = [], {}, {}
    where = "(start)"
    for kind, val in lines:
        if kind == "i" and re.search(rf"\br({LDR_PAIR}|{LDR_PAIR + 1})\b", val):
            raise ValueError(f"usse2: r{LDR_PAIR}/r{LDR_PAIR + 1} are the ldr pair: {val!r}")
    for kind, val in lines:
        if kind == "label":
            if not val.startswith("_"):
                where = val
            out.append((kind, val))
            continue
        if kind != "i":
            out.append((kind, val))
            continue
        text = val.strip()
        pred = _PRED.match(text).group(0)
        body = text[len(pred):]
        m = mnemonic(text)
        if m == "phas":
            continue
        if m == "ldr":
            mm = re.match(r"ldr\s+r(\d+),\s*#(\d+)$", body)
            if pred or not mm:
                raise ValueError(f"usse2: no USSE2 form for this ldr: {text!r}")
            out.append(("i", f"ldr r{LDR_PAIR}, #{mm.group(2)}"))
            out.append(("i", "wdf"))
            if int(mm.group(1)) != LDR_PAIR:
                out.append(("i", f"or r{mm.group(1)}, r{LDR_PAIR}, #0"))
            continue
        if m == "nop" and re.search(r"\bend\b", body):
            if not (out and out[-1] == ("i", "fa440700")):
                out.append(("i", "fa440700"))
            out.append(("i", text))
            continue
        if m == "ba":
            if not re.match(r"ba\s+[A-Za-z_]\w*\s*(\[.*\])?$", body):
                raise ValueError(f"usse2: an absolute ba to a number has no USSE2 form: {text!r}")
            out.append(("i", pred + "br" + body[2:]))
            continue
        if m == "mov":
            mm = re.match(r"mov\s+(\w+),\s*(\w+)\s*(\[mask=1\])?$", body)
            if not mm:
                raise ValueError(f"usse2: no USSE2 form for this mov: {text!r}")
            out.append(("i", f"{pred}or {mm.group(1)}, {mm.group(2)}, #0"))
            continue
        if m in GAPS:
            how = guesses.get(m)
            if how is None:
                missing.setdefault(m, {}).setdefault(where, 0)
                missing[m][where] += 1
                continue
            used[m] = (used.get(m, (0,))[0] + 1, how)
            if how == "drop":
                continue
            out.append(("i45", text))
            continue
        out.append(("i", text))
    if missing:
        raise Gap(missing)
    return out, used
