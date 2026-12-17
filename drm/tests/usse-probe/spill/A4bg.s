# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (base r6: --probe-page-reg=6) A2 with a wdf between the store and the load; o0 0xcafe0004
limm o0, #41120 [skipinv]
limm r1, #0xcafe0004
st.l.d r6, #0, r1
wdf
ld.l.d r2, r6, #0
wdf
or o0, r2, #0
nop [end]
