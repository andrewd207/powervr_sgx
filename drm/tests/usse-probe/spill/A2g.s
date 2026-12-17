# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (base r6: --probe-page-reg=6) l-mode store then load, no word between (also A4); o0 0xcafe0002; the page shows where the instances' stores went (A2b)
limm o0, #41120 [skipinv]
limm r1, #0xcafe0002
st.l.d r6, #0, r1
ld.l.d r2, r6, #0
wdf
or o0, r2, #0
nop [end]
