# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (as Q1, 9:0x100) base held (smlsi #0, #0, #0, #1) with postinc (h9): does the address step, and does r8 change? o0 = r8 after (the page, or page + 4/8 if postinc writes the base back); the page shows where 0xcafe0101 went
limm o0, #41120 [skipinv]
limm r0, #0xcafe0100
limm r1, #0xcafe0101
smlsi #0, #0, #0, #1
st.a.d r8, #0, r0 [moe postinc rpt=2]
wdf
or o0, r8, #0
nop [end]
