# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (--probe-page-reg=6 --probe-page-keep) a pa register as the ld/st base, as a keyed spill's: page dword 3 = 0xcafe0201 and o0 = 0xcafe0201 on every pixel
limm o0, #41120 [skipinv]
or pa0, r6, #0
limm r1, #0xcafe0201
st.a.d pa0, #3, r1 [moe]
wdf
ld.a.d r2, pa0, #3 [moe]
wdf
or o0, r2, #0
nop [end]
