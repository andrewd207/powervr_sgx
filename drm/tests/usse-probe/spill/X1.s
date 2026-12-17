# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (--probe-page-reg=6 --probe-page-keep -n 2) load dword 2, then store 0xcafe0030 there: o0 0 in round 1 and 0xcafe0030 in round 2 if a store outlives its job; page dword 2 after round 2
limm o0, #41120 [skipinv]
ld.a.d r2, r6, #2 [moe]
wdf
limm r1, #0xcafe0030
st.a.d r6, #2, r1 [moe]
or o0, r2, #0
nop [end]
