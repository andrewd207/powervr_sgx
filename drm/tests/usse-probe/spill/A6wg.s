# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (base r6: --probe-page-reg=6) rpt=16 at window 20 (-m 1=0x2801e000): r0-r15; o0 0xcafe000f, page dword 15 0xcafe000f
limm o0, #41120 [skipinv]
limm r15, #0xcafe000f
st.l.d r6, #0, r0 [rpt=16]
limm r15, #0
ld.l.d r0, r6, #0 [rpt=16]
wdf
or o0, r15, #0
nop [end]
