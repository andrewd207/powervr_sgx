# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (--probe-page-reg=15 -m 1=0x2801e000 --probe-page-keep -n 2) the base field with r15, one dword, no repeat; o0 0xcafe010f; page dword 0 0xcafe010f after round 2 (or after round 1 with slc_flush_done)
limm o0, #41120 [skipinv]
limm r1, #0xcafe010f
st.a.d r15, #0, r1 [moe]
limm r2, #0
ld.a.d r2, r15, #0 [moe]
wdf
or o0, r2, #0
nop [end]
