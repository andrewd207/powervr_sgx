<!--
SPDX-License-Identifier: MIT
Copyright © 2026 Andrew Haines
-->

# USSE2 vector code (survey, plan and results)

On the same GLSL, the reference compiler's SGX544 programs are 3-6x shorter than
ours. For the 8-step vec4 chain `w`, for example, it emits 21 words and we emitted
141. This page covers four things:

- what the USSE2 backend (`mesa/src/sgx/compiler/sgx2_compile.c`) already does
  with vectors;
- which vector forms are documented (`docs/porting/cores/usse2-isa.md`) and which
  the assembler takes (`mesa/src/sgx/isa/sgx2.xml`);
- the stages built on that, with their counts;
- the encoding questions that block the rest.

Only the ISA page, our compiler and public NIR behaviour were used.

## Survey

### How NIR reaches the backend

The pipeline (`sgx_nir.c`) keeps float ALU ops as vectors for USSE2:

- `nir_lower_alu_to_scalar` runs only on vector compares (`vec_cmp_instr`), for
  `all()`/`any()`.
- `nir_lower_vec_to_regs` is skipped when `opts->usse2` is set, so vecN values
  arrive whole.
- `fuse_ffma` / `has_fmad` give `ffma`/`fmad` for `a * b + c`.
- `fdot2-4` stay dots.
- `fsat` is lowered to min/max.

The backend is pair-vectorised: one word computes a register pair, which is two
lanes.

| NIR | selection | per vec4 |
|---|---|---|
| fadd fsub fmul fmin fmax | class 0x01 (`s2_falu`) | 2 words |
| ffma fmad | class 0x00 fma (`s2_fma`) | 2 words |
| frcp frsq flog2 fexp2 | class 0x06 (`s2_scalar`), one lane each | 4 words |
| fdot3 fdot4 | class 0x08 movi into i0, then class 0x03 fdp3/fdp4 | 2 words |
| ffract ffloor | class 0x01 sub-op 2 (fract), floor = x - fract | 2-4 words |
| mov vec swizzle | `or d, s, #0` per lane | 1 word per lane |

The bloat was in `s2_pair_src`. Any operand a pair form could not read as it
stood was copied into a new pair with one `or` or `limm` per lane, on every use.
That covers:

- a swizzle across pairs;
- a constant;
- a uniform (now an immediate).

In `w`, each step paid 2 `limm` per constant and 2 `or` per swizzled pair. Values
that are only ever read in another order were copied each time.

### Vector forms the ISA page documents

| form | where | status |
|---|---|---|
| fma: per-lane write mask h7-8; per-source vector or X broadcast (h21 a, h12 b, h15 addend); lane-1 selects l18 (a), l21 (b) | "fma on hardware" | hardware |
| fma banks: srca r/pa (h2), srcb and addend r/pa (l28-31), dst r/o/pa (h0-1) | same | hardware (o: pairs 0-1) |
| class 0x01: slot a vector only, slot b vector or X broadcast (l18) with a negate (h5) | "Ops on hardware" | hardware |
| class 0x01 write mask | C01_H7_8, unnamed | **open**: we write whole pairs and copy lanes back |
| class 0x06: one lane (h3) to the masked lanes | "Ops on hardware" | hardware |
| fdp3/fdp4: A a pair run with a select per product (or zero), B i0-i3 with an order (l18-21) | "The dot products on hardware" | hardware |
| class 0x08 movi: four lane selects from two pairs into i0-i3 | 0x08 | hardware (i0) |
| class 0x08 vmov to an r/pa/o register | 0x08 | **never seen** |
| bitwise repeat (h12-15, rpt=n) | "Bitwise" | corpus only |
| no read-after-write hazard between words | "fma on hardware" | hardware |

### What the assembler takes

`sgx2.xml` has every form above. It also has `dot3/dot4/dot3s/dot4s` and `fpma`,
but their operands are not understood, so the compiler uses none of them:

- fma, with lane suffixes `.x` (X broadcast) and per-lane write masks;
- the class 0x01 ops;
- the class 0x06 scalars;
- `fdp3`/`fdp4`;
- `movi` (vmov), `pck`;
- the bitwise ops with `rpt=`.

## What was built

Each stage has a debug flag (`SGX_COMPILER_DEBUG`) that turns it off. With every
flag off, the compiler emits exactly the old programs.

1. **Broadcast scalars** (`nopairbcast`). When every lane of an operand reads
   one value (a scalar constant, a uniform, a `.xxxx` swizzle), it is one
   register read as an X broadcast in the slots that have that form (fma's three
   sources, class 0x01's slot b). Before, every lane got its own copy.
2. **Copy reuse** (`nopairreuse`). A copy made for an operand is remembered for
   the rest of the block: a constant, a uniform, an SSA value, or pa while no
   dependent read writes pa. A later operand that needs the same lanes reads it
   again. A copy is dropped 16 words after its last read, or 32 for a
   constant's broadcast register, so it does not hold a pair for long. The list
   is emptied at labels and branches.
3. **Reader-ordered layouts** (`nopairlayout`, `s2_plan_layouts`).
   - Each SSA vector that an add, multiply, min, max or fma writes is held in
     the register order its readers take it in.
   - A backward walk scores every order of the components by the pair reads
     that need no copy. Readers count twice, because a copy of the value serves
     no one else; the writer's own operands that keep their order count once.
   - The writer computes its pairs in that order, and every read of the value
     goes through it (`s2_src_comp`).
   - A chain like `t = t.yzwx * k + v.wxyz * k` then has no swizzle copies of `t`.
   - The colour pack's lane selects take any order, so a final value is free.
4. **Vertex outputs from fma** (`nooutdirect`).
   - fma's destination bank o is confirmed on hardware.
   - A vertex value whose only reader is an output store, written by fma words
     whose pairs land on an even output register and the next, writes o directly
     with no move after.
   - An add, subtract or multiply that feeds only an output becomes an fma
     (`a * 1.0 + b`, `a * b + -0.0`; adding -0.0 keeps the product exact, sign
     included).
   - Class 0x01's o bank was never probed, so its words keep the move.

Mad fusion and dot products were already in place (NIR's ffma, fdp3/fdp4 with
movi). Repeat counts are not used: the float classes have no documented repeat,
and the bitwise one is corpus-only.

### Counts

These are words and temporaries from `sgx_pcrepro` built against this tree:

- the uniforms are given values, so the vertex programs are the draw's
  specialisations;
- "before" is every new flag set, which is the old compiler's output;
- `fs` is the pixel program, `vs` the vertex program.

| shader | fs before | fs after | vs before | vs after |
|---|---|---|---|---|
| w (8-step vec4 chain) | 141/12 | 46/26 | 26/8 | 19/8 |
| p24 | 123/24 | 58/26 | | |
| p30 | 183/30 | 80/34 | | |
| p38 | 243/38 | 102/42 | | |
| p50 | 331/50 | 130/54 | | |
| t28 | 184/28 | 122/30 | | |
| t36 | 244/36 | 153/38 | | |
| w1 (one texture) | 211/12 | 116/18 | | |
| w4 (four textures) | 419/16 | 282/22 | | |
| glmark2 shading-phong | 53/18 | 50/18 | 95/16 | 76/10 |
| glmark2 shading-cel | 121/28 | 117/30 | 94/16 | 79/14 |
| glmark2 shading-blinn | 36/12 | 35/14 | 63/12 | 53/10 |
| glmark2 shading-gouraud | 7/4 | 7/4 | 77/12 | 69/12 |
| glmark2 bump-height | 116/12 | 109/14 | 141/20 | 65/14 |
| glmark2 bump-normals | 72/14 | 64/14 | 34/8 | 28/8 |
| glmark2 bump-poly | 37/12 | 35/14 | 63/12 | 53/10 |
| glmark2 desktop-blur | 269/12 | 232/18 | 10/4 | 10/4 |
| glmark2 effect2d | 11/6 | 11/6 | 15/6 | 10/4 |
| glmark2 pulsar | 7/4 | 7/4 | 36/8 | 30/8 |
| Weston RGBA (surface) | 18/8 | 15/10 | 36/12 | 25/8 |

What the gap that remains is made of:

- Most of the rest is one `limm` per constant or uniform value. fma and class
  0x01 have no documented immediate or constant bank.
- In `w`, the second multiply of each step remains (`v.P * k`).
- desktop-blur's dependent reads unpack bytes one at a time.

Temporaries rise by 2-8 in the longer shaders, because cached copies live longer.
The reuse windows are the knob for that.

### Checks

- `tools/usc/usse_sim.py` gained:
  - `fdp3`/`fdp4` with their selects, zero select, negate and abs;
  - the `movi` into i0-i3;
  - bitwise repeats stepping the destination and every register source;
  - a texture read modelled as a fixed hash of its coordinate and state
    registers, so that two programs reading the same texel compare equal.
  - `--compare` also checks the colour pack's lanes.
  - Five self-tests cover these.
- Every shader above was compiled twice: once with all the new flags set (the
  old code) and once without.
- Both programs were run by `usse_sim.py --compare` on 30 sets of random
  attributes, with uniform values set. All 80 programs agree, and a deliberately
  broken program is caught.
- `sgx2_compile_test` has new cases:
  - `scalar_constant_is_one_broadcast_register`;
  - `swizzled_source_copy_is_reused`;
  - `swizzled_value_is_written_in_its_readers_order`.
  - Goldens that the new forms changed were updated, e.g. `vertex_mvp` now
    writes `fma o0`/`fma o2`.

## Encoding questions

Each would unlock a further cut. They are written for the spec side.

1. **i registers as fma/class 0x01 operands.**
   - How does a pair-numbered source or destination field (6 bits, l0-5 /
     l6-11 / l12-17 / l22-27) of fma or class 0x01 name i0-i3?
   - Which lanes of the four-lane internal register does a pair read return?
   - The reference compiler keeps `w` in internal registers (0 temporaries;
     pairs 60-62 appear), so this is likely its whole trick.
2. **vmov to r/pa/o.**
   - Does class 0x08 with h22 set (F32 vmov) and destination bank r and mask
     xyzw write four consecutive registers r(d)..r(d+3), with the four lane
     selects as in movi?
   - The same question for pck with h9-11 = 6.
   - A yes makes any swizzle one word.
3. **fma's lane-1 broadcast.** With h21/h12/h15 clear (vector) and l18/l21 set,
   the page has lane 0 reading lane 1. Is there a form where both lanes read
   lane 1 (a .y broadcast)? With one, two scalar constants would share a pair.
4. **Class 0x01's h7-8.** Is it a write mask like fma's? Today a partial write
   copies the untouched lane back.
5. **Class 0x01's destination bank o** (and its source banks). A vertex output an
   add, min or max writes could then skip its move without becoming an fma.
6. **A repeat count on the float classes.** Is there one, as on SGX545 (inc/moe)?
7. **The bitwise `or` repeat on hardware.**
   - Is h12-15 (rpt=n) on hardware, stepping both the destination and the
     register source?
   - It would halve the remaining two-lane copies.
8. **Immediate or constant-bank operands for fma/class 0x01.** Most remaining
   words are `limm`.
   - Can fma or class 0x01 read sa (bank 3) as the dots do?
   - Does either have a short immediate form?
