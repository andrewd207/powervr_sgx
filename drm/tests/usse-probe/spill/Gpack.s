# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (DUMPFILE=...) the SGX545's instance-key registers packed as its compiler's g17colour=pack: g17 in byte 3, g21 byte 2, g25 byte 1, g22 byte 0 (each read whole, so a wider value spills into the next byte)
limm o0, #41120 [skipinv]
shl r0, g17, #24
shl r1, g21, #16
or r0, r0, r1
shl r1, g25, #8
or r0, r0, r1
or o0, r0, g22
nop [end]
