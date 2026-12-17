# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (-m 1=0x3801e000 --probe-target=128 -n 1, DUMP=1; 9 words) sanity at a window of 28: r1 = this instance's g24 << 8, r0 = r1 | 1, r10 = r1 | 2, r20 = r1 | 4, r25 = r1 | 8 (all below pa0 = r26), o0 = r0 ^ r10 ^ r20 ^ r25 (four copies of r1 cancel): 0xf on every pixel
shl r1, g24, #8
or r0, r1, #1
or r10, r1, #2
or r20, r1, #4
or r25, r1, #8
xor r0, r0, r10
xor r0, r0, r20
xor o0, r0, r25
nop [end]
