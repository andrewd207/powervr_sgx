# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (-m 1=WORD --probe-target=128 -n 1, DUMP=1; 9 words) registers to 72: r1 = this instance's g24 << 8, r0 = r1 | 1, r60 = r1 | 2, r63 = r1 | 4, r69 = r1 | 8 (the last temporary below pa0 at a window of 72), o0 = r0 ^ r60 ^ r63 ^ r69 (four copies of r1 cancel): 0xf on every pixel if each register kept this instance's value
shl r1, g24, #8
or r0, r1, #1
or r60, r1, #2
or r63, r1, #4
or r69, r1, #8
xor r0, r0, r60
xor r0, r0, r63
xor o0, r0, r69
nop [end]
