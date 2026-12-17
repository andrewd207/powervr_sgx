# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# a-mode store then load through sa8 (--probe-page-sa=8); o0 0xcafe0001, page dword 0 0xcafe0001
limm o0, #41120 [skipinv]
limm r1, #0xcafe0001
st.a.d sa8, #0, r1
ld.a.d r2, sa8, #0
wdf
or o0, r2, #0
nop [end]
