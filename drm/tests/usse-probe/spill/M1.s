# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (--probe-page-reg=6 --probe-page-keep -n 2) two stores at moe offsets 0 and 1, the second loaded back; o0 0xcafe0022; after round 2 page dwords 0 and 1 0xcafe0021, 0xcafe0022
limm o0, #41120 [skipinv]
limm r1, #0xcafe0021
st.a.d r6, #0, r1 [moe]
limm r2, #0xcafe0022
st.a.d r6, #1, r2 [moe]
limm r2, #0
ld.a.d r2, r6, #1 [moe]
wdf
or o0, r2, #0
nop [end]
