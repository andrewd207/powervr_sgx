# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (base r6: --probe-page-reg=6) a-mode store then load through r6 (--probe-page-reg=6); o0 0xcafe0001, page dword 0 0xcafe0001
limm o0, #41120 [skipinv]
limm r1, #0xcafe0001
st.a.d r6, #0, r1
ld.a.d r2, r6, #0
wdf
or o0, r2, #0
nop [end]
