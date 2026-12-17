# SPDX-License-Identifier: MIT
# Copyright © 2026 Andrew Haines
# (G=N, DUMPFILE=...) special register gN into o0: its values (histogram) and layout (quads of one value or four, 8x8 blocks). Sweep G=0..45
limm o0, #41120 [skipinv]
or o0, g@G@, #0
nop [end]
