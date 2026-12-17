# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (-m 1=WORD --probe-target=128 -n 1, DUMP=1; 8 words) registers to 32: r1 = this instance's g24 << 8, r0 = r1 | 1, r28 = r1 | 2, r31 = r1 | 4, o0 = r0 ^ r28 ^ r31 ^ r1: 0x7 on every pixel if r28 and r31 kept this instance's values. A low byte other than 7 is a lost or foreign write; a nonzero high part another instance's g24
shl r1, g24, #8
or r0, r1, #1
or r28, r1, #2
or r31, r1, #4
xor r0, r0, r28
xor r0, r0, r31
xor o0, r0, r1
nop [end]
