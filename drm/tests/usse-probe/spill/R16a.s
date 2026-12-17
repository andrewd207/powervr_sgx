# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (--probe-page-reg=16 -m 1=0x2801e000 --probe-page-keep -n 2) a-mode rpt=8 with the base r16 outside r0-r7; o0 0xcafe0007; page dwords 0-7 after round 2, dword 7 0xcafe0007
limm o0, #41120 [skipinv]
limm r7, #0xcafe0007
st.a.d r16, #0, r0 [moe rpt=8]
limm r7, #0
ld.a.d r0, r16, #0 [moe rpt=8]
wdf
or o0, r7, #0
nop [end]
