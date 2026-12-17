# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (-m 1=WORD --probe-target=128 -n 1, DUMP=1; 9 words) registers to 48: r1 = this instance's g24 << 8, r0 = r1 | 1, r36 = r1 | 2, r44 = r1 | 4, r47 = r1 | 8, o0 = r0 ^ r36 ^ r44 ^ r47 (four copies of r1 cancel): 0xf on every pixel if r36, r44 and r47 kept this instance's values
shl r1, g24, #8
or r0, r1, #1
or r36, r1, #2
or r44, r1, #4
or r47, r1, #8
xor r0, r0, r36
xor r0, r0, r44
xor o0, r0, r47
nop [end]
