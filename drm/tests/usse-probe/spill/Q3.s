# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (as Q1, 9:0x100) the same repeat without moe (h21 clear): which operands step with no MOE (no-moe offsets are base + 4)
limm o0, #41120 [skipinv]
limm r0, #0xcafe0100
limm r1, #0xcafe0101
st.a.d r8, #0, r0 [rpt=2]
wdf
or o0, r1, #0
nop [end]
