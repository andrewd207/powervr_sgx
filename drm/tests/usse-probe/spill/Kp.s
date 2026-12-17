# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (as Kg, no G) the SGX545's key g17 << 11 | g21 << 6 | g22 << 2 | g25 as the slot key
limm o0, #41120 [skipinv]
shl r0, g17, #11
shl r1, g21, #6
or r0, r0, r1
shl r1, g22, #2
or r0, r0, r1
or r2, r0, g25
shl r3, r2, #2
or r5, r2, #0x8000
st.a.d r6, r3, r5 [moe]
ld.a.d r4, r6, r3 [moe]
wdf
or o0, r4, #0
nop [end]
