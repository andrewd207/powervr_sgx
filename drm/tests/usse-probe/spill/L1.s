# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (--probe-page-reg=6 --probe-page-align=8192 --probe-page-keep, DUMP=1) the stock spill form (usse2-isa.md, "Spilling and per-instance scratch"): the base r0 = page + 64 x S x (4 x g45 + g17) with S = 16 (g45 << 12 | g17 << 10), the offset register r1 = S << 16 | 0, an l store of a token (g23 << 5 | g24) and its load back. o0 = loaded xor token: 0 on every pixel if each instance has its own slot. The page shows where the slots fell (per-instance S apart within a 1 KiB region if the hardware indexes by S)
limm o0, #41120 [skipinv]
shl r0, g45, #12
shl r1, g17, #10
or r0, r0, r1
or r0, r0, r6
limm r1, #0x100000
shl r3, g23, #5
or r3, r3, g24
st.l.d r0, r1, r3 [moe]
ld.l.d r4, r0, r1 [moe]
wdf
xor o0, r4, r3
nop [end]
