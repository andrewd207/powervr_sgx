# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (base r6: --probe-page-reg=6) rpt=8: r0-r7 stored as 8 dwords, r7 cleared, the 8 loaded back; o0 0xcafe0007, page dwords 0-7 per instance with dword 7 0xcafe0007
limm o0, #41120 [skipinv]
limm r7, #0xcafe0007
st.l.d r6, #0, r0 [rpt=8]
limm r7, #0
ld.l.d r0, r6, #0 [rpt=8]
wdf
or o0, r7, #0
nop [end]
