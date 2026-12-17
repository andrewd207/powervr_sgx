# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# A2 with a wdf between the store and the load; o0 0xcafe0004
limm o0, #41120 [skipinv]
limm r1, #0xcafe0004
st.l.d sa8, #0, r1
wdf
ld.l.d r2, sa8, #0
wdf
or o0, r2, #0
nop [end]
