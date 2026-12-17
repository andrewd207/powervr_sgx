# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (as L1) the A/B: S = 0 in the offset register's high half; expected the shared result (few zeros, one dword a region)
limm o0, #41120 [skipinv]
shl r0, g45, #12
shl r1, g17, #10
or r0, r0, r1
or r0, r0, r6
limm r1, #0
shl r3, g23, #5
or r3, r3, g24
st.l.d r0, r1, r3 [moe]
ld.l.d r4, r0, r1 [moe]
wdf
xor o0, r4, r3
nop [end]
