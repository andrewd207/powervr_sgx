# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (--probe-page-reg=6 --probe-page-keep -n 2) a store without moe (base + 4, sgx544 rule) read with moe #1; o0 0xcafe0040, page dword 1
limm o0, #41120 [skipinv]
limm r1, #0xcafe0040
st.a.d r6, #0, r1
ld.a.d r2, r6, #1 [moe]
wdf
or o0, r2, #0
nop [end]
