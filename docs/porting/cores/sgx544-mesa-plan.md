# SGX544MP2 (A31): the Mesa GLES2 plan (stage 9)

The concrete plan for bringing the Mesa GLES2 driver (`mesa/src`) up on the SGX544MP2 of the
Nextway F9X. It follows the order of [mesa.md](../mesa.md) and the stage 9 text of
[sgx544-a31-plan.md](sgx544-a31-plan.md). Each fact comes from this tree: the hardware
notes in [sgx544-a31.md](sgx544-a31.md), the ISA notes in [usse2-isa.md](usse2-isa.md) and
[../sgx2-float-classes.md](../sgx2-float-classes.md), the SGX544 reference client
`drm/tests/powervr_sgx_blit.c` (called "the blit" below), and the Mesa overlay itself.
Anything not stated there is marked **inferred**.

Tags for an ISA or PDS form:

- **HW**: decoded, and confirmed on the tablet;
- **D**: decoded from compiler output (the corpus), not run;
- **U**: unknown.

All new code follows [docs/NAMING.md](../../NAMING.md): every constant named, flags and fields
with the reserved suffixes (`_SHIFT`, `_FLAG`, `_MASK`, `_VAL_`, `_RAW_`), set with
`FIELD_PREP` and never written as bare shifts.

## 0. Where things stand

- The kernel offers the SGX544 **transfer jobs only**. `sgx544_render` and `sgx544_ta_kick`
  are unsupported in `pvrsgx_cmd_defs.c`.
- What works on hardware (4096/4096 pixels) is a transfer job carrying
  `DRM_POWERVR_SGX_EXT_SGX544_TRANSFER_REGIONS` (ext id 6: the region headers' address).
  The kernel's `pvrsgx_transfer_sgx544_setup()` writes the region registers.
  `DRM_POWERVR_SGX_EXT_SGX544_TA` (ext id 7: VDM address, width, height) adds a TA pass,
  but the only TA stream proven so far is the terminate (`wk` form).
- The render's objects are written by the host (`--ta st=2`, `--rgn obj=1`):
  - region array, control streams and the object are written on the CPU;
  - the ISP rasterizes them and runs a pixel task per pixel;
  - the end-of-tile task writes the tile out through the PBE.
- **No vertex program has run through the TA yet.** So the first Mesa triangles use the
  host-tiled model the SGX530 uses (`sgx_core.host_tiled`, `sgx_frame530.c`,
  `sgx_draw530.c`), over the SGX544 3D-only render (**inferred**: it is the only proven
  path).
- Mesa's winsys refuses the device today. `sgx_powervr_sgx.c`'s device create (near line
  1705) requires `JOB_TYPE_RENDER`, and `sgx_core.c` has no 0x0119 entry.

## 1. Layer by layer

| Layer | Carries over | Needs an SGX544 variant | New |
|---|---|---|---|
| Core table | `struct sgx_core`, `sgx_core_lookup()` | (none) | the entry |
| Winsys / kernel | device, BOs, heaps, syncobj fences, `psgx_kick_transfer` shape | the device-create check; a transfer kick with ext 6 (later 7) | (none) |
| Frame builder | the ring and BO plumbing of `sgx_frame.c`, the host-tiled call sites | `pds_sizeinfo`, `doutu_w0`/`doutu_w1_pixel`, `eot_program`, `pixel_event` | `sgx_frame544.c` |
| PDS | `pds_emit` 16-byte rows, DOUTU word 0 formula | MOVS encoding, DOUTI layout, DOUTU selects | a no-sample DOUTI (U) |
| State words (csbgen) | the XML generator | pixel control (window), texture words, object TSP format | `sgx544` XML files |
| Gallium driver | nearly all: state, resources, screen, the draw module path | `compile_shader` options, `ht_finish_fs` iteration list | (none) |
| Compiler | the NIR front end and `sgx_lower()` | (none) | a USSE2 backend |

### 1.1 Core table: `mesa/src/sgx/common/sgx_core.c`

- **Today:**
  - Entries exist for the SGX545 (0x0115) and the SGX530 (0x0112, `host_tiled`).
  - `sgx_core_lookup()` matches `id == core_id >> 16`.
- **New: an SGX544 entry.**
  - `id` 0x0119. The kernel reads CORE_ID 0x01191201 and CORE_REVISION 0x00010105.
  - `usse = SGX_USSE2`.
  - `host_tiled = true` for stage 9 (**inferred**, see section 0).
  - `pa_regs`: the window caps it. `pctl_window_sized()` in the blit allows 4 units of 4
    registers = 16, the most tested; 20-28 are untried, and b30 hung.
  - `coord_sets` and `max_iters`: the DOUTI iterated-set field is b12-15 (HW); the count
    the hardware takes is not yet measured (**inferred**: up to 16; set it to the number
    proven, 1, until a second varying works).
  - `fragcoord_iter` = 14 (D).
  - `sa_regs` = 0 until an SA load is known (section 4).
  - `verified_on` = "Nextway F9X (A31)".
- **Tag the entry's fields per mesa.md "Adding a core": [HW], [D] or [G].**

### 1.2 Winsys and kernel backend: `mesa/src/gallium/winsys/sgx/drm/sgx_powervr_sgx.c`

- **Carries over:**
  - BO allocation by heap;
  - syncobj wait and signal;
  - `ht_submit` (the SGX530's one-transfer-per-frame submit);
  - reading `usse_base_index`, `usse_window_log2`, `doutu_offset_bytes` and `transfer_exts`
    from the device info.
- **Variant 1: the device check.**
  - Device create must accept a core with `host_tiled` and transfer jobs only.
  - The check today refuses a device without `JOB_TYPE_RENDER` (near line 1705).
- **Variant 2: the transfer kick.**
  - The kick builds `struct drm_powervr_sgx_cmd_transfer`: `bg_block_addr`,
    `pixel_event_pds_addr`/`rows`, the tile range and `bg_depth_f32`.
  - It chains `struct drm_powervr_sgx_ext_sgx544_transfer_regions` (id 6) instead of the
    SGX530's `DRM_POWERVR_SGX_EXT_SGX530_TRANSFER`.
  - It sets `DRM_POWERVR_SGX_SUBMIT_JOB_TRANSFER_DST_TWIDDLED` when the destination is
    twiddled.
  - The blit's `submit()` is the reference: it builds exactly this job with one syncobj
    signal op.
  - Pick the extension by core id (`PVRSGX_CORE_SGX544`), not by a number.
- **Later:** ext id 7 (the TA pass), once a vertex program's draw words work there.
- **UAPI:** `drm/powervr_sgx/include/uapi/drm/powervr_sgx_drm.h`, which `mesa/build.sh`
  copies to `include/drm-uapi`. It already has both extension structs.

### 1.3 Frame builder: new `sgx_frame544.c`

`sgx_frame.c` routes a host-tiled core to `sgxws_ht_init/begin/clear/build`
(`sgx_frame530.c`). The SGX544 needs its own builder behind the same calls, because almost
every word differs.

| What | SGX530 (`sgx_frame530.c`) | SGX544 (the blit) |
|---|---|---|
| region headers | the SGX530 layout | 64 entries of 12 bytes, x fastest in halves of 4: word 0 `2x<<16 \| 2y \| (y>=4)<<12 \| xh<<13`, b9 = outside; word 1 the stream's offset from the request base (HW) |
| tile size | the SGX530's | 32x32 on the render (HW) |
| control streams | the SGX530 form | one per tile, 64 bytes apart, from block + 0x3800: `0x80000002`, then `0x4488ffff`, `0x04000000 \| dword offset of the object's ISP words from the request base`, then `0xc0000000` (HW) |
| request base | (n/a) | the background block's 1 MiB-aligned base (`X.bg & 0xfff00000`) |
| object | `object()`, `object_sets()` | at block + 0x4800: PDS state words 0-2 (word 1 the pixel control, word 2 the primary's address >> 4), the TSP words per vertex (1/w, colour), the ISP words (`0x01d00200 0x0000f000 0x4a304a30` for the clear), the format word (`OBJ_FMT_RHW_FLAG \| words`), the sets word (`0x40000000`), then x/y/z per vertex (HW) |
| pixel control | (no window) | word 1 b27-29 = the window in units of 4 registers (`pctl_window_sized()`); the object's own word 1 is the one used, not the block's (HW, 2026-12-14) |
| pixel event | `pds_put` SGX530 forms | `copy_words[]` (the end-of-tile DOUTU's src2 from the input registers, field 32), or `pe3_program()` (HW) |
| end of tile | `eot_program()` (USSE1) | `fa440700`; `limm r0-r5`; `emit [end]`. Render form: r0 `EOT_R0_RENDER` 0x00310000 (channel order b20-23 = 3), r1 the destination, r2 0x1f, r3 0, r4 0, r5 `(w-1) \| (h-1) << 12`, emit low word 0x03200082 (HW) |

- **Reuse from `sgx_frame530.c`:**
  - the frame shape: `sgxws_ht_begin` clears the triangle list, and `sgxws_ht_build` bins
    the triangles to tiles;
  - CPU binning of transformed triangles from `sgx_draw530.c`.
- **New code:** the word builders. Each one is checked word for word against what the blit
  prints for the same frame (`-v`).
- **Pixel control:** a draw's PDS word 1 must carry the window, as the blit's
  `pctl_window_sized()` does (sgx544-a31.md). `pds_sizeinfo()` in `sgx_frame.c` is the
  SGX545 form and must not be used.
- **Window writes:** writes past the window are lost (HW), so the window must be sized from
  the program's temporaries and its pa registers.

### 1.4 PDS programs

- **Carries over:**
  - `pds_emit`'s data layout, 16-byte rows (DS0 DS0 DS1 DS1), is the SGX544's too (HW).
  - The DOUTU word 0 formula `((temps + 3) >> 2) << 24 | off >> win | (in >> 3) << 4` (HW).
- **Needs a variant:**
  - **MOVS.** On the SGX544 the src2 row sits at b12-17 and SW0 is one bit (b11) (HW).
    `mesa/src/sgx/pds/sgx_pds.xml` has the SGX545 split (SW0 b11-12, R2 b13-17).
    `pds_movs_encode` needs an SGX544 form.
  - **DOUTU.** The working form uses selects (0, 0, 3, 1) = `0x070001a5 | row << 18`; a
    primary's is `0x07000185` (HW). `tools/tex/sgxtex.c` `sgxtex_doutu_movs` already
    encodes the usse2 case and can be the reference. DOUTU word 1 of a textured pixel task
    is 0xa (HW).
  - **DOUTI.** The SGX544 layout differs from `struct sgx_pds_douti` in `sgx_pds.h` (HW):
    - b12-15 is the iterated set;
    - b22-23 is the number of components less 1 (a 2-component set comes out as u, v, 0, 1);
    - b0-3 = 0 with b11 samples set 0, and it must be followed by a DOUTT;
    - the working merged word is `0x02400800` (4 components: `0x02c00800`).
- **New (U):**
  - A DOUTI that iterates **without** a texture sample. b11 clear, or b0-3 = 15 with no
    DOUTT, both time out (HW).
  - The secondary program's load of constants into SA. sa writes via `limm` + h19 and reads
    via bank 3 gave garbage (HW).
- **The textured primary that works (HW):**
  - 12 data words: 0 DOUTU w0, 1 0xa, 4 DOUTI 0xf800, 6-9 the texture state;
  - code `0x07000185, 0x07040002, 0x07081004, 0xaf000000`;
  - the blit's `primary()` builds it.

### 1.5 State words: `mesa/src/sgx/csbgen/`

- `ta.xml`, `tex.xml`, `pbe.xml` and `vdm.xml` are the SGX545's.
- **New XML for the SGX544:**
  - **pixel control** (object word 1): the window b27-29, as `BG_PCTL_WINDOW_MASK`
    GENMASK(29,27) in units of `BG_PCTL_WINDOW_REGS_PER_UNIT` 4;
  - **the object's format word**: `OBJ_FMT_RHW_FLAG` BIT(6), the TSP word count;
  - **the object's sets word**: `OBJ_SETS_COLOUR_FLAG` BIT(30);
  - **the region header words** and **the control stream words** of 1.3;
  - **the end-of-tile r0-r5 words** (`EOT_R0_*`);
  - **the texture state words** (4 words): source address, then `0x10000000` (or the 3D
    request base), `0x000e0e00`, `0xcc03f03f` with size 63 at b0-5 and b12-17 (HW for that
    one texture). Every other field is U: format, filter, wrap, mip count.
- Until a field is understood it is a `_RAW_` word with a comment, per NAMING.md.

### 1.6 Gallium driver: `mesa/src/gallium/drivers/sgx/`

- **Carries over, with no change expected:**
  - `sgx_screen.c` (core lookup at line 721, `sgx_get_nir_options(host_tiled)`);
  - `sgx_context.c`, `sgx_state.c`, `sgx_resource.c`, `sgx_texture.c`;
  - the host-tiled draw path in `sgx_draw530.c` (the draw module runs the vertex shader on
    the CPU).
- **Variant 1: split `host_tiled` from the ISA.** `compile_shader()` in `sgx_program.c`
  sets `opts.sgx530 = true` whenever the core is host-tiled (around line 4837). Two
  separate options are needed:
  - "host-tiled" (no vertex program on the GPU);
  - the ISA (`core->usse`: USSE1 for the SGX530, USSE2 for the SGX544).
- **Variant 2: `ht_finish_fs`.** It builds a fragment program's DOUTI list in the SGX530
  form; it needs an SGX544 form (1.4).
- **Variant 3: `sgx_screen.c` limits.** The screen already forces
  `SGX_DEBUG_NO_GLSL130 | SGX_DEBUG_NO_CBF` on a host-tiled core. That fits ES 2.0.

### 1.7 Compiler: `mesa/src/sgx/compiler/`

- **Shared:**
  - the NIR front end;
  - `sgx_lower()` in `sgx_nir.c`;
  - the IR in `sgx_priv.h` (`sgx_ins`, `sgx_ref`, `sgx_vreg`, `sgx_iter`, `sgx_sample`);
  - the program description in `sgx_program.c`.
- **USSE1-specific today:**
  - `emit_alu`, `emit_tex`, `emit_color`;
  - `place_in_pa`, `place_in_o`, `allocate()`, `place_constants`, `encode_ins`;
  - `sgx_fixed.c` (the fixed programs are USSE1 text).
- **New:** a USSE2 backend over `mesa/src/sgx/isa/sgx2.xml` and the `sgx2_isa.h` API
  (`struct sgx2_isa_instr`, `sgx2_isa_encode()`, `sgx2_isa_asm_line()`).
  [usse2-isa.md](usse2-isa.md) says USSE2 needs its own description, instruction selection
  and scheduling. Section 2 has the detail.

## 2. The compiler: a USSE2 backend

**Shape (inferred):**

- A new `sgx2_compile.c` (or a backend switch inside `sgx_compile.c` after `sgx_lower()`).
  It takes the same lowered NIR and emits `struct sgx2_isa_instr` through `sgx2_isa_encode()`.
- The USSE1 backend stays untouched, so the SGX530 and SGX545 keep passing
  `tests/sgx_compile_test.cpp`.
- `sgx_compile_options` gains the ISA choice (1.6).

### 2.1 Forms the backend needs

| Need | Form | Status |
|---|---|---|
| program start | `phas.i` `00000000 fa440700` | HW |
| program end | `nop [end]` `00000000 f8040140` (h18 = end) | HW |
| float mul/add/sub/fract/floor/min/max | class 0x01, sub-op l12-14 (0 mul, 1 add, 1+h5 sub, 2 fract/floor, 5 min, 6 max) | HW |
| dFdx, dFdy | class 0x01 sub-op 3, 4 | HW (2026-12-14) |
| fma (mad) | class 0x00: addend l0-5, srcb l6-11, srca l12-17, dst l22-27; banks 0 r, 1 o, 2 pa; modifiers h3-h6, h18 | HW |
| rcp, rsq, log2, exp2 | class 0x06, h9-10 | HW |
| dp3, dp4 | class 0x03, h20 = 0/1; second operand from internal i0/i1, filled by a class 0x08 move to number 124+k | HW |
| constant load | `limm` (plain numbering); predicate h9-11 (1 = p0, 5 = !p0) works per pixel | HW |
| bitwise or/and/xor | plain numbering | HW |
| compare | `test` (pair numbering), writes p0/p1 | HW (in loops); D for the full condition set |
| branch | `br`, 20-bit signed target l0-19 in instructions, relative to the branch | HW |
| select (?:, if-converted if/else) | testmask, then class 0x05 select | testmask D; 0x05 U (being decoded) |
| move | class 0x07; vertex output slot l19-21; the source number is not in the word | D (partial) |
| float to unorm8 pack | class 0x08: lane selects l0+l7, l16-17, l14-15, l19-20; write mask h2-5; destination bank h0-1. `001d8002 40800c3d` with dst o0 gave o0 = 0x004080ff | HW (that word); register numbering U |
| integer movi, vmov | class 0x08 | U (probes queued) |
| texture sample | class 0x1c `smp`: lod h8-9 (D), dim h10-11, coordinate pair l14-20 (bank h2/h18), dst l21-27 (bank h7), state l7-13 (always sa0), F16 coordinates h3 | D (corpus, USSE1-fit); not run |
| lowp forms | classes 0x10-0x12, 0x18, 0x19 | D (USSE1-fit) |
| discard | test writing p1 with the inverted condition, then a nop placeholder | D |
| store | `st` (the blit's `u2_st_*` words) | **does not land from a pixel task** on the render path (HW, section 4) |

`sgx2.xml` holds fma, the 0x01 ops, the 0x06 ops, test, testmask, the bitwise ops, ima16,
imae, ima32, ld, st, ba, br, lapc, nop, smlsi, wdf, emit, ldr, str, limm and `fa440700`.
The classes c02, c03, c04, c05, c07, c08, c0e, c10-c13, c16-c19, c1b and c1c are still
placeholders. Phases 3-5 of [sgx2-float-classes.md](../sgx2-float-classes.md) (the 0x03
dots; the 0x08 movi/pck/vmov; lowp; the 0x1c smp) are not in the XML yet, even where the
words are decoded.

### 2.2 Instruction selection

- **Float ALU:**
  - `fmul`, `fadd`, `fsub` map to 0x01;
  - `ffma` maps to 0x00, fusing a mul whose only use is an add (**inferred**: the same fusion
    the USSE1 backend does);
  - `ffract`, `ffloor`, `fmin`, `fmax`, `fddx`, `fddy` map to 0x01;
  - `frcp`, `frsq`, `flog2`, `fexp2` map to 0x06;
  - `fdot3`, `fdot4` map to 0x03, with a 0x08 move filling i0/i1 first.
- **Lowering in NIR:**
  - `fdiv` becomes `rcp` + mul; `fsqrt` becomes `rsq` + `rcp`;
  - `fpow` becomes log2/mul/exp2;
  - `sin`/`cos`: none is decoded, so lower them to a polynomial (**inferred**).
- **Constants:**
  - Every immediate and, until SA loads work, every uniform, is a `limm` into a temporary
    (**inferred** from the SA gap).
  - Uniforms then mean a program per uniform value. The gallium side can cache by the
    uniform words, as `sgx_draw530.c` already re-specializes per draw (**inferred**).
- **Comparisons:** `flt`/`fge`/`feq`/`fne` feeding a `bcsel` map to testmask + select
  (0x05) once decoded. Until then use `test` + a predicated `limm`/move pair (HW: a
  predicated `limm` works per pixel).
- **Output:** the colour goes to o0 (2.7).

### 2.3 Register allocation

- **Two numberings:**
  - Pair numbering (operand n names r2n, r2n+1): fma (0x00), 0x01, 0x06, `test` sources,
    the `smp` coordinate and destination, and the `ldr` destination.
  - Plain numbering: `limm`, the bitwise ops and the `str` source.
  - The move/pack (0x07, 0x08) and integer classes: U (probes queued).
- **Consequence (inferred):** a value a pair-numbered instruction reads or writes must sit at
  an even register. The allocator works in register pairs for those classes and in single
  registers only for values that flow only between plain-numbered instructions. The simplest
  correct first version gives every value its own pair (twice the registers, no conflicts).
- **pa:**
  - The iterated inputs land in pa in iteration-list order (D). pa0 sits at r(window-2): a
    fixed pair, confirmed with 4 attributes (HW).
  - pa2 and pa3 above the window still read back right (HW).
  - Writes past the window are lost (HW), so a value must never be placed above
    `window - 1`.
- **Iteration list** (the program description's, D): 6 u16 per entry:
  - flags;
  - sampler;
  - iterator (the set + 1, or 14 for FragCoord);
  - components;
  - format: 1 f32, 2 f16, 3 c10;
  - registers = ceil(comps / (f32 ? 1 : 2)).
  The rules for entry order are not settled (U).
- **Window:** the program reports its temporaries plus pa count. The frame builder sizes
  pixel control b27-29 from them (`pctl_window_sized()`), capped at 16 registers until 20-28
  are tried. A program needing more fails to compile with a reason (**inferred**).

### 2.4 Scheduling

- There is no read-after-write hazard (HW, classes 0x00 and 0x01). Instructions can be
  emitted in plain dependency order with no nops or waits between a write and a read.
- The `smp` result wait (`wdf`, `u2_wdf_w` {0, 0xf9200000} in the blit) must come after a
  sample and before its result is read (**inferred** from the name and its use in the blit's
  programs).
- Whether 0x06 or 0x03 have latency beyond a single issue is not recorded (U). Treat them
  like 0x01 until a probe says otherwise.

### 2.5 Control flow

- **if/else and `?:`:** the reference compiler if-converts them to a testmask then a 0x05
  select (or a 0x07 move) (D). The backend should do the same for small bodies: NIR's
  `nir_opt_peephole_select` and `bcsel` give exactly that shape (**inferred**). Until 0x05
  is decoded, use predicated `limm` and moves.
- **Loops and nesting** (3 levels seen): `test` writing p0, then `(p0) br` (D; `br` HW).
- **Branch targets** count instructions and are relative to the branch (HW).
- **Predicates are not cleared between tasks** (HW). Every program must write a predicate
  before its first read.
- **discard:** a `test` writing p1 with the inverted condition, then a nop placeholder (D).
  Whether the hardware kills the pixel from that is U.

### 2.6 Textures

- **A plain read** (a coordinate straight from a varying, no arithmetic): the PDS samples
  it. A DOUTI with b11 set, then a DOUTT, puts the texel in pa (HW). The iteration comes
  first in pa, and the sample lands in pa1, overwriting v (HW).
- **A dependent read:** `smp` in the program, with the texture state in sa0 (D). This needs
  SA loads, which are U, so dependent reads come after milestone 5.
- **The texture state words:** 1.5.

### 2.7 Fragment output

- **What works:** o0 reaches the PBE (HW).
  - `limm o0` writes it (HW: read back in the pixel task, `--pix=17`, `--pix=25`).
  - A pack to o0 writes it (HW, the 0x08 word in 2.1).
- **What is open:**
  - The reference compiler puts the pack's result in pa, then emits `a0000000 28851001`
    (class 0x05, not an `or`). What carries it from there to the PBE is U.
  - o0 keeps its last value across runs (HW), so a test must change the colour between runs
    to prove a program ran.
- **The first backend writes o0 directly** (**inferred**): a pack of the four float channels
  to unorm8 with its destination bank set to o.

## 3. Milestones

Each milestone lists the files it touches, what must be known first, and the test that
proves it. Everything up to the tablet run can be checked on the PC:

- `meson test --suite sgx`;
- the compiler gtests;
- the armhf cross-build (`mesa/build.sh armhf`, `mesa/cross`).

`mesa/build.sh` copies `sgx_frame_test` and `sgx_hwt` next to the install.

### M1. `sgx_frame_test` on the SGX544 (job and fence)

- **Files:**
  - `sgx_core.c` (the entry);
  - `sgx_powervr_sgx.c` (the device check, the ext 6 kick);
  - new `sgx_frame544.c` (the 3D-only render: background block, region array, streams,
    pixel event, end of tile);
  - `sgx_frame.c` (route `host_tiled` + USSE2 to it);
  - `meson.build`.
- **Known first:** all of it is HW in the blit (1.3).
- **Test:** `sgx_frame_test` clears the target and the fence signals. Read back every pixel
  and compare with the clear colour (4096/4096 for 64x64).
  - The test's green triangle needs `sgxws_prog_builtin`, which returns nothing on a
    host-tiled core. So M1 is the clear only.
  - The clear uses `limm o0` with the colour, as `--pix` does (HW).

### M2. The first clear through Mesa

- **Files:**
  - `sgx_screen.c` (accept the core);
  - `sgx_program.c` (`compile_shader`: split host-tiled from the ISA);
  - `sgx_frame544.c` (`sgxws_ht_clear` and `build`).
- **Known first:** M1.
- **Test:** `mesa/tests/sgx_clearcheck.c` (several colours, every pixel read back);
  `sgx_eglinfo` prints "PowerVR SGX544".

### M3. A flat triangle (fixed shaders)

- **Files:**
  - `sgx_frame544.c` (objects per triangle, CPU binning to 32x32 tiles, the object's own
    pixel control word);
  - `sgx_draw530.c` (shared CPU vertex path; the tile size and object writer by core);
  - a fixed SGX544 pixel program: `phas`, `limm o0, #colour`, `nop [end]`.
- **Known first:**
  - the object form (HW);
  - more than one triangle per stream (**inferred** to work as on the SGX530; not yet run);
  - the stream's object-entry word `0x4488ffff` for other triangle counts (U).
- **Test:** `mesa/tests/sgx_tricheck.c` (the `full`, `blit` and `half` scenes);
  `sgx_hwt530.c`'s flat quad.

### M4. A varying-coloured triangle

- **Files:** new USSE2 backend (2.2-2.7: 0x00, 0x01, `limm`, pack to o0);
  `ht_finish_fs` (SGX544 iteration list); `sgx_frame544.c` (the object's TSP colour words
  and their format word).
- **Known first, two routes:**
  - **(a) The object's TSP colour, as the clear's object carries it** (HW: format 0x40|n,
    sets 0x40000000), iterated into pa. Whether the pixel task sees it in pa without a
    DOUTI is U.
  - **(b) A DOUTI.** This needs the no-sample DOUTI (U, section 4).
- **Test:** `sgx_tricheck` (blended scenes within `SGX_TRICHECK_TOL`); the compiler gtests on
  the encoded words.

### M5. A textured quad

- **Files:**
  - `sgx_frame544.c` (the textured primary of 1.4);
  - csbgen texture words (1.5);
  - `sgx_texture.c` (twiddled upload);
  - the backend (the texel in pa, then a pack to o0).
- **Known first:**
  - the plain-read DOUTI + DOUTT form (HW);
  - texture words for more than one size and format (U).
- **Test:** `mesa/tests/sgx_texcheck.c` (NEAREST, every pixel against its texel).
  `SGX_TEXCHECK_MOD=1` (texel times a vertex colour) also needs M4.

### M6. es2gears

- **Files:** the backend's full float set (dp3/dp4, rsq, mul/add, max).
- **Known first:**
  - **Uniforms:** an SA load, or per-value `limm` specialization (2.2). es2gears' fragment
    shader only passes the varying through; its vertex work runs on the CPU in this model.
  - **Depth:** depth test and depth buffer across triangles in the host-written render (U;
    the clear's ISP words are fixed today).
- **Test:** `mesa/tests/sgx_es2gears.c -p 256 256 -o frame.rgba -f 10`, compared with a CPU
  reference frame (`sgx_cpugears`, same geometry).

## 4. Blockers known today

1. **A second varying needs a DOUTI without a sample.**
   - Every working DOUTI has b11 set and is followed by a DOUTT. b11 clear, or b0-3 = 15
     with no DOUTT, times out (HW).
   - The sample also overwrites pa1 (v). So today only one iterated set reaches a pixel
     task, and only next to a texture.
   - Blocks M4 route (b), M5 with a colour, and M6.
2. **The register numbering of the move/pack (0x07, 0x08) and the integer classes.**
   - Probes are queued. Until then the backend cannot place a move's source or a pack's
     destination except as the one HW word (dst o0).
   - Blocks the general colour output and dp3/dp4 (whose i0/i1 fill is a 0x08 move).
3. **Pixel-task stores don't land.** `st` from a pixel task writes nothing on the render
   path (HW). Debugging cannot read registers back through memory; it goes through o0
   instead (one 32-bit value per pixel, as `sgx_hwt` does). Not on the triangle path, but
   it slows every probe.
4. **Where a real fragment program's colour goes.**
   - The reference program packs into pa, then runs class 0x05 `a0000000 28851001`.
   - How that reaches the PBE is U. o0 does reach it (HW), so the backend writes o0 and
     this is not a blocker for M3-M5 (**inferred**).
   - It matters if the end-of-tile or PBE setup Mesa ends up with expects the colour
     elsewhere.
5. **Other blockers found:**
   - **No SA load.** The secondary program's constant load on the SGX544 is U; sa writes
     via `limm` + h19 and reads via bank 3 gave garbage (HW). Uniforms must be literals
     (M6), and dependent `smp` (which needs sa0) is blocked.
   - **The select class 0x05** is undecoded (being decoded). Without it if-conversion uses
     predicated `limm`/moves.
   - **No vertex program through the TA.** The only working draw words are observed ones;
     the TA stream proven is the terminate. Hence the host-tiled model for stage 9.
   - **The kernel offers no SGX544 render job.** Everything rides on transfer + ext 6.
   - **Window above 16 registers** is untried (20-28), and b30 hung. This caps a program's
     temporaries plus pa at 16.
   - **Texture state words:** only one size/format is known.
   - **Depth/stencil state** in the host-written object (the ISP words) is known only for
     the clear.
   - **o0 persists across runs** (HW): every hardware test must change its expected colour
     between runs, or it can pass on a stale value.

### Compiler gap list, ranked by what blocks a first triangle

1. **The 0x08 pack/movi forms in `sgx2.xml` with their register numbering.** The pack to
   o0 is HW for one word; the numbering is U. This is needed for any computed colour.
2. **A no-sample DOUTI** (PDS side, but it decides where the backend's inputs come from).
   It blocks varyings.
3. **SA loading.** It blocks real uniforms and dependent `smp`; the stopgap is `limm`
   literals.
4. **The 0x05 select.** It blocks if-conversion as the reference compiler does it; the
   stopgap is predicated `limm`/moves.
5. **The remaining forms:**
   - texture state words beyond one;
   - `smp` on hardware;
   - the 0x07 move's numbering;
   - the 0x03 dots in the XML (decoded, HW, but not described yet);
   - a vertex-side TA emit for the later non-host-tiled path.

A flat triangle (M3) needs none of these: `phas`, `limm o0`, `nop [end]` are all HW.

## 5. First work package (PC only, no tablet)

**Goal:** a new SGX544 core entry and an SGX544 host-tiled frame builder that produces,
word for word, the 3D-only clear render the blit runs on hardware. Proved by unit tests on
the PC. No submission is needed for the package to be done.

**Read first:**

- this file;
- [sgx544-a31.md](sgx544-a31.md): the region array, the TA pass, the PBE fix and the
  channel-order sections;
- [sgx530-host-tiling.md](sgx530-host-tiling.md);
- `mesa/src/gallium/winsys/sgx/drm/sgx_frame530.c` (the shape to follow);
- the blit, `drm/tests/powervr_sgx_blit.c`:
  - `submit()` (the job, the object at +0x4800, the streams at +0x3800);
  - `pctl_window_sized()`;
  - `copy_words[]`;
  - `eot_emit_words()`;
  - `ta_build()` (the region array);
  - the `OBJ_*`, `EOT_R0_*` and `BG_PCTL_*` constants;
- [docs/NAMING.md](../../NAMING.md).

**Steps:**

1. **`mesa/src/sgx/common/sgx_core.c`:** add the SGX544 entry (1.1).
   - `id` 0x0119, revision 0x00010105, `usse = SGX_USSE2`, `host_tiled = true`.
   - Conservative limits: `pa_regs` 16, one coordinate set, `sa_regs` 0.
   - Tag each field [HW]/[D]/[G].
2. **New `mesa/src/gallium/winsys/sgx/drm/sgx544_words.h`** (or a csbgen XML if the
   generator suits). Name every field the blit uses:
   - pixel control: `PCTL_WINDOW_MASK` GENMASK(29,27), regs per unit 4, units max 4;
   - region header: word 0's x, y, half, outside fields; word 1 the stream offset;
   - control stream words: `0x80000002`, the object entry `0x4488ffff`, the object pointer
     `0x04000000 | offset`, the terminate `0xc0000000`. Use `_RAW_` where the bits are not
     understood, each with a comment;
   - object: format, sets, the TSP default words;
   - end of tile: r0 (channel order b20-23), r2, r5's width/height fields, and the emit
     words;
   - the PDS MOVS (src2 row b12-17, SW0 b11) and the DOUTU selects (`0x070001a5`,
     `0x07000185`).
   - Use `BIT()`/`GENMASK()`/`FIELD_PREP()` from the shared userspace header.
3. **New `mesa/src/gallium/winsys/sgx/drm/sgx_frame544.c`:** pure functions first, each
   writing into a caller's buffer:
   - `sgx544_region_array(tiles_x, tiles_y, stream_base, request_base, out)`;
   - `sgx544_stream(object_isp_offset, out)`;
   - `sgx544_object(pds_words[3], window_regs, colour, verts, out)`;
   - `sgx544_pctl_window(word1, regs)`: the blit's `pctl_window_sized()` rule;
   - `sgx544_eot_task(dst_addr, w, h, out)` (the render form);
   - `sgx544_pixel_event(eot_code_addr, out)` (`copy_words`' form);
   - a clear pixel program: `phas.i`, `limm o0, #argb`, `nop [end]`, built through
     `sgx2_isa_encode()`.
   Then `sgxws_ht544_init/begin/clear/build` behind the host-tiled hooks `sgx_frame.c`
   already calls, chosen by `core->usse == SGX_USSE2`. Do not touch the SGX530 path.
4. **`sgx_powervr_sgx.c`:**
   - let a host-tiled core with transfer jobs only through the device check;
   - add the ext 6 kick beside the SGX530 one, chosen by `PVRSGX_CORE_SGX544`.
   Compile-checked only; it is run on the tablet later.
5. **Tests:** a new `mesa/src/gallium/winsys/sgx/drm/sgx_frame544_test.c` in
   `meson test --suite sgx`.
   - Build a 64x64 clear (2x2 tiles of 32) and compare every word with golden arrays.
   - The golden arrays are the words the blit prints for the same frame (its `-v` output:
     `--ta st=2: the object's PDS words`, `the object:`, the streams, the region array).
   - An agent without the tablet takes them from the blit's source: it can compute them by
     reading the code paths named above, or ask the caller for a saved `-v` log. Never
     invent them.
   - One test per builder function, plus one for the whole frame.
6. **Check:**
   - `meson test --suite sgx` and the compiler gtests pass (the SGX530 and SGX545 unchanged);
   - `mesa/build.sh armhf` builds.

**Done when:** the unit tests pass, the cross-build links, and the diff touches only the
files above. The first tablet run (M1: `sgx_frame_test`'s clear) is the next package, done
by whoever has the tablet.

**Out of scope:** the USSE2 compiler backend, DOUTI, textures, and the TA pass.
