# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# A2 with two nops between the store and the load; o0 0xcafe0005
limm o0, #41120 [skipinv]
limm r1, #0xcafe0005
st.l.d sa8, #0, r1
nop
nop
ld.l.d r2, sa8, #0
wdf
or o0, r2, #0
nop [end]
