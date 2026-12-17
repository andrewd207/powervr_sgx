# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (-m 1=WORD --probe-target=128 -n 1, DUMP=1; 9 words) registers to 32: r1 = this instance's g24 << 8, r0 = r1 | 1, r24 = r1 | 2, r27 = r1 | 4, r29 = r1 | 8 (the last temporary below pa0 at a window of 32), o0 = r0 ^ r24 ^ r27 ^ r29 (four copies of r1 cancel): 0xf on every pixel if each register kept this instance's value
shl r1, g24, #8
or r0, r1, #1
or r24, r1, #2
or r27, r1, #4
or r29, r1, #8
xor r0, r0, r24
xor r0, r0, r27
xor o0, r0, r29
nop [end]
