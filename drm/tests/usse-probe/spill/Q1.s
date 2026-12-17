# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (--probe-page-reg=8 --probe-page-reg2=9:0 or 9:0x100, -m 1=0x2801e000 --probe-page-keep -n 2) moe rpt=2 store of r0, r1 from base r8: where iteration 1 goes. Base steps: 0xcafe0101 at the page (9:0) or page + 0x100 (9:0x100), plus #1 if the offset steps too; base fixed: dword 1 both times
limm o0, #41120 [skipinv]
limm r0, #0xcafe0100
limm r1, #0xcafe0101
st.a.d r8, #0, r0 [moe rpt=2]
wdf
or o0, r1, #0
nop [end]
