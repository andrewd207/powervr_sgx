# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (as Q1, 9:0x100) smlsi #0, #0, #0, #1 first (only the data steps): 0xcafe0101 at dword 0 over 0xcafe0100 means the address doesn't step by itself; at dword 1 that it does
limm o0, #41120 [skipinv]
limm r0, #0xcafe0100
limm r1, #0xcafe0101
smlsi #0, #0, #0, #1
st.a.d r8, #0, r0 [moe rpt=2]
wdf
or o0, r1, #0
nop [end]
