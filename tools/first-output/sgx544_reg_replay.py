#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
Turn two SGX544 register dumps (a stock transfer's and ours, taken at the same
moment) into probe_xfer_regs lists for the powervr_sgx driver, one per block,
so each block can be replayed in a run of its own
(docs/porting/cores/sgx544-a31.md, "End of tile").

A dump is text: every line holding an offset and a value as hex numbers
(`0x0a74 0x0e208200`, `0a74: 0e208200`, `0a74 = 0x0e208200`) counts; other
lines are skipped. Offsets are bank 0's (0x0000-0x0fff); with --bank, only
that bank's offsets (0x4000, 0x8000, 0xc000) are read and compared, and the
echo lines write them back through that bank.

Left out of every list: the BIF (0x0c00-0x0cff, 0x0bb4: the driver's directory
list 0 and probe_stock_init set them), the event and status registers, the code
bases, the counters, and the registers the transfer command programs (the
microkernel's writes come after probe_xfer_regs and win). Values that look
like device addresses (at least 0x02000000 and page-aligned, or at least
0x20000000 and 16-byte aligned) are listed in a comment, not replayed, unless
--addresses.

    python3 -I sgx544_reg_replay.py stock.txt ours.txt [--block 0x400-0x5ff ...]
"""
import argparse
import re
import sys

BLOCKS = [(0x0000, 0x03ff), (0x0400, 0x05ff), (0x0600, 0x07ff), (0x0800, 0x08ff),
          (0x0900, 0x09ff), (0x0a00, 0x0bff), (0x0d00, 0x0fff)]

# Never replayed: set elsewhere, status, counters, or the transfer command's.
SKIP_RANGES = [
    (0x0c00, 0x0cff),       # BIF: lists, banks, faults, request bases
    (0x0a0c, 0x0a48),       # USE_CODE_BASE_0-15
    (0x0b08, 0x0b18),       # counters
    (0x0b88, 0x0b98),       # counters
]
SKIP = {
    0x0000, 0x0004, 0x0008, 0x0080,   # clock gating, core id, soft reset
    0x0110, 0x012c, 0x0130, 0x0138, 0x013c,   # events and their enables
    0x0a58, 0x0a68, 0x0a6c, 0x0a70,   # the event PDS (the microkernel's)
    0x0ac0, 0x0ac4, 0x0acc,           # event kick, kicker, event timer
    0x0bb4,                           # 3D-side directory choice (probe_stock_init)
    0x0a74,                           # probe_init and the transfer's field
    0x0428,                           # the 3D kick
}
# the transfer command's registers by the SGX545's map (UKERNEL.md, "Transfer"), and its
# constants: our microkernel writes them after probe_xfer_regs; --cmd lists them too
CMD_REGS = {0x04c4, 0x04bc, 0x04b8, 0x0404, 0x0408, 0x0414, 0x042c, 0x04c8, 0x0a5c, 0x0a60,
            0x0a64, 0x040c, 0x0410, 0x0400, 0x0ab8, 0x0148, 0x0480, 0x063c, 0x043c}
PAIR = re.compile(r"(?:0x)?([0-9a-fA-F]{3,5})\s*[:=]?\s*(?:0x)?([0-9a-fA-F]{1,8})\b")


def read_dump(path, bank):
    regs = {}
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = PAIR.search(line)
            if not m:
                continue
            off, val = int(m.group(1), 16), int(m.group(2), 16)
            if off & 3 or off >= 0x10000:
                continue
            if bank is None:
                if off >= 0x1000:
                    continue
            elif off & ~0xfff != bank:
                continue
            regs[off & 0xfff] = val
    return regs


def skipped(off, cmd=False):
    return off in SKIP or (off in CMD_REGS and not cmd) or any(lo <= off <= hi for lo, hi in SKIP_RANGES)


def address_like(v):
    return v >> 24 >= 0x02 and (not v & 0xfff or (not v & 0xf and v >> 24 >= 0x20))


def parse_block(s):
    lo, hi = s.split("-")
    return int(lo, 0), int(hi, 0)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("stock")
    ap.add_argument("ours")
    ap.add_argument("--block", action="append", type=parse_block,
                    help="an offset range lo-hi (default: every block)")
    ap.add_argument("--bank", type=lambda s: int(s, 0), default=None,
                    help="read this bank's offsets (0x4000, 0x8000, 0xc000)")
    ap.add_argument("--addresses", action="store_true", help="replay address-like values too")
    ap.add_argument("--cmd", action="store_true",
                    help="list the transfer command's registers too (the microkernel rewrites them)")
    a = ap.parse_args()

    stock, ours = read_dump(a.stock, a.bank), read_dump(a.ours, a.bank)
    if not stock or not ours:
        sys.exit("no registers read from %s" % (a.stock if not stock else a.ours))
    for lo, hi in a.block or BLOCKS:
        pairs, addrs = [], []
        for off in range(lo, hi + 1, 4):
            if off not in stock or stock[off] == ours.get(off) or skipped(off, a.cmd):
                continue
            (addrs if address_like(stock[off]) and not a.addresses else pairs).append(
                (off, stock[off], ours.get(off)))
        print("# block 0x%04x-0x%04x: %d to replay, %d address-like left out" %
              (lo, hi, len(pairs), len(addrs)))
        for off, s, o in addrs:
            print("#   0x%04x stock 0x%08x ours %s" % (off, s, "0x%08x" % o if o is not None else "-"))
        for i in range(0, len(pairs), 128):
            chunk = pairs[i:i + 128]
            for off, s, o in chunk:
                print("#   0x%04x 0x%08x (ours %s)" % (off, s, "0x%08x" % o if o is not None else "-"))
            print("echo %s > /sys/module/powervr_sgx/parameters/probe_xfer_regs" %
                  ",".join("0x%x,0x%x" % ((a.bank or 0) | off, s) for off, s, _ in chunk))


if __name__ == "__main__":
    main()
