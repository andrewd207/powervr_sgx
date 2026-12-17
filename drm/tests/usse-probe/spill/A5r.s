# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# 32 dwords through 4 memory words (rpt=8 at offsets 0 and 8, each way): past ten dword operations; o0 0xcafe0006
limm o0, #41120 [skipinv]
limm r7, #0xcafe0006
st.l.d sa8, #0, r0 [rpt=8]
st.l.d sa8, #8, r0 [rpt=8]
limm r7, #0
ld.l.d r0, sa8, #0 [rpt=8]
ld.l.d r0, sa8, #8 [rpt=8]
wdf
or o0, r7, #0
nop [end]
