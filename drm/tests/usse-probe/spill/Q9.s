# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (as Q1, 9:0x100) a register offset stepped by smlsi's src1 increment: r10 = 0, r11 = 4, base held. 0xcafe0101 at dword 1: the offset register steps and counts bytes; at dword 4: it counts dwords; at dword 0: it doesn't step
limm o0, #41120 [skipinv]
limm r0, #0xcafe0100
limm r1, #0xcafe0101
limm r10, #0
limm r11, #4
smlsi #0, #0, #1, #1
st.a.d r8, r10, r0 [moe rpt=2]
wdf
or o0, r1, #0
nop [end]
