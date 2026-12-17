# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (G=N, --probe-page-reg=6 --probe-page-keep, DUMPFILE=...) gN as a slot key: each instance stores 0x8000 | key at the page + key x 4 (register offset; its unit only scales the address), loads it back and returns it. o0 = 0x8000 | its own key on every pixel: no two instances in flight share the key; another key's value or 0: they do. The page's nonzero dwords count the keys used
limm o0, #41120 [skipinv]
or r2, g@G@, #0
shl r3, r2, #2
or r5, r2, #0x8000
st.a.d r6, r3, r5 [moe]
wdf
ld.a.d r4, r6, r3 [moe]
wdf
or o0, r4, #0
nop [end]
