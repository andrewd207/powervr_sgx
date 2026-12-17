# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (-m 1=WORD --probe-target=128 -n 1, DUMP=1; 9 words) registers to 40: r1 = this instance's g24 << 8, r0 = r1 | 1, r24 = r1 | 2, r30 = r1 | 4, r37 = r1 | 8 (the last temporary below pa0 at a window of 40), o0 = r0 ^ r24 ^ r30 ^ r37 (four copies of r1 cancel): 0xf on every pixel if each register kept this instance's value
shl r1, g24, #8
or r0, r1, #1
or r24, r1, #2
or r30, r1, #4
or r37, r1, #8
xor r0, r0, r24
xor r0, r0, r30
xor o0, r0, r37
nop [end]
