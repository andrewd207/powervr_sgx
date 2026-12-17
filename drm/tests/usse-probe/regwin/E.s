# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (-m 1=WORD --probe-target=128 -n 1, DUMP=1; 9 words) registers to 96: r1 = this instance's g24 << 8, r0 = r1 | 1, r72 = r1 | 2, r85 = r1 | 4, r93 = r1 | 8 (the last temporary below pa0 at a window of 96), o0 = r0 ^ r72 ^ r85 ^ r93 (four copies of r1 cancel): 0xf on every pixel if each register kept this instance's value
shl r1, g24, #8
or r0, r1, #1
or r72, r1, #2
or r85, r1, #4
or r93, r1, #8
xor r0, r0, r72
xor r0, r0, r85
xor o0, r0, r93
nop [end]
