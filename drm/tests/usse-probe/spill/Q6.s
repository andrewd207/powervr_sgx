# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (as Q1, 9:0x100, after Q5 passes) the load: smlsi #1, #0, #1, #0 (dest and offset step) then ld rpt=2 of dwords 0 and 1 written by limm+st first; o0 0xcafe0111
limm o0, #41120 [skipinv]
limm r0, #0xcafe0110
limm r1, #0xcafe0111
smlsi #0, #0, #1, #1
st.a.d r8, #0, r0 [moe rpt=2]
limm r1, #0
smlsi #1, #0, #1, #0
ld.a.d r0, r8, #0 [moe rpt=2]
wdf
or o0, r1, #0
nop [end]
