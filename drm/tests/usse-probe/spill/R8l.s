# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (--probe-page-reg=8 -m 1=0x2801e000 --probe-page-keep -n 2) R8a in l mode: the per-instance layout; o0 0xcafe0007
limm o0, #41120 [skipinv]
limm r7, #0xcafe0007
st.l.d r8, #0, r0 [moe rpt=8]
limm r7, #0
ld.l.d r0, r8, #0 [moe rpt=8]
wdf
or o0, r7, #0
nop [end]
