# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (--probe-page-reg=16 -m 1=0x2801e000 --probe-page-keep -n 2) the base field with r16, one dword, no repeat; o0 0xcafe0110; page dword 0 0xcafe0110 after round 2 (or after round 1 with slc_flush_done)
limm o0, #41120 [skipinv]
limm r1, #0xcafe0110
st.a.d r16, #0, r1 [moe]
limm r2, #0
ld.a.d r2, r16, #0 [moe]
wdf
or o0, r2, #0
nop [end]
