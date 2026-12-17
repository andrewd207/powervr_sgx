# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (--probe-page-reg=16 -m 1=0x2801e000 --probe-page-keep -n 2) R16a in l mode: the per-instance layout of 8 dwords; o0 0xcafe0007
limm o0, #41120 [skipinv]
limm r7, #0xcafe0007
st.l.d r16, #0, r0 [moe rpt=8]
limm r7, #0
ld.l.d r0, r16, #0 [moe rpt=8]
wdf
or o0, r7, #0
nop [end]
