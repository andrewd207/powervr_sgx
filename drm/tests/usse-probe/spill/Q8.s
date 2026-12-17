# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (as Q7) the same with preinc (h8)
limm o0, #41120 [skipinv]
limm r0, #0xcafe0100
limm r1, #0xcafe0101
smlsi #0, #0, #0, #1
st.a.d r8, #0, r0 [moe preinc rpt=2]
wdf
or o0, r8, #0
nop [end]
