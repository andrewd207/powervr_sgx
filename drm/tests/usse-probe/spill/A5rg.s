# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (base r6: --probe-page-reg=6) 32 dwords through 4 memory words (rpt=8 at offsets 0 and 8, each way): past ten dword operations; o0 0xcafe0006
limm o0, #41120 [skipinv]
limm r7, #0xcafe0006
st.l.d r6, #0, r0 [rpt=8]
st.l.d r6, #8, r0 [rpt=8]
limm r7, #0
ld.l.d r0, r6, #0 [rpt=8]
ld.l.d r0, r6, #8 [rpt=8]
wdf
or o0, r7, #0
nop [end]
