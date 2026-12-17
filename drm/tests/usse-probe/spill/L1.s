# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (--probe-page-reg=6 --probe-page-align=8192 --probe-page-keep, DUMP=1; 11 words) the stock spill form (usse2-isa.md, "Spilling and per-instance scratch"): the base r0 = page + 64 x S x (4 x g45 + g17) with S = 16 (g45 << 12 | g17 << 10), the offset register r1 = S << 16 | 0, an l store of the token g24 and its load back. o0 = loaded xor token: 0 on every pixel if each instance has its own slot (a shared slot gives 0 only where the last writer's g24 matched). The page shows where the slots fell (16 bytes apart within a 1 KiB region if the hardware indexes by S)
shl r0, g45, #12
shl r1, g17, #10
or r0, r0, r1
or r0, r0, r6
limm r1, #0x100000
or r3, g24, #0
st.l.d r0, r1, r3 [moe]
ld.l.d r4, r0, r1 [moe]
wdf
xor o0, r4, r3
nop [end]
