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
- **No vertex program has run through the TA yet.** The target is still the full hardware
  path: the TA running vertex programs on the GPU, then the 3D. Host tiling (the SGX530's
  `sgx_frame530.c` and `sgx_draw530.c`) is **not** the plan for this core: it would be
  rewritten once the TA works. So the first Mesa triangles wait for TA bring-up on the
  tablet, which starts next.
- What can be done before that, and is done (work package 1, section 5): the core entry
  (`host_tiled = false`), the 3D stage's words, the winsys's device check and kick, all
  checked on the PC word for word against the blit.
- Mesa's winsys took the device only with `JOB_TYPE_RENDER`; it now also takes transfer
  jobs with the region extension (section 1.2). A context on the SGX544 is refused, with
  the reason logged, until the TA stage runs (`sgx544_frame_supported()`).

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
  - `host_tiled = false`: the TA path is the target (section 0). **(done)**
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
- **Variant 1: the device check. (done)**
  - Device create accepts a kernel with no render jobs when it offers transfer jobs with
    `DRM_POWERVR_SGX_EXT_SGX544_TRANSFER_REGIONS`.
  - A USSE2 core's contexts are transfer contexts with no RT dataset (`transfer_frames()`).
- **Variant 2: the transfer kick. (done, compile-checked: `psgx_kick_sgx544()`)**
  - The kick builds `struct drm_powervr_sgx_cmd_transfer`: `bg_block_addr`,
    `pixel_event_pds_addr`/`rows`, the tile range and `bg_depth_f32`.
  - It chains `struct drm_powervr_sgx_ext_sgx544_transfer_regions` (id 6) instead of the
    SGX530's `DRM_POWERVR_SGX_EXT_SGX530_TRANSFER`.
  - It sets `DRM_POWERVR_SGX_SUBMIT_JOB_TRANSFER_DST_TWIDDLED` when the destination is
    twiddled.
  - The blit's `submit()` is the reference: it builds exactly this job with one syncobj
    signal op.
  - The kick is chosen by `core->usse == SGX_USSE2`, from the core table: Mesa's code
    never tests a core's id (`sgx_core.h`).
  - The kernel zeroes the tile range on a render with the region extension; the kick
    still passes the frame's last tile (32-pixel tiles), as the blit's job does.
- **Ext id 7 (the TA pass)** is chained after ext 6 when the frame has a VDM stream (its
  address, the target's width and height). The kick does it; nothing builds the stream yet.
- **UAPI:** `drm/powervr_sgx/include/uapi/drm/powervr_sgx_drm.h`, which `mesa/build.sh`
  copies to `include/drm-uapi`. It already has both extension structs.

### 1.3 Frame builder: new `sgx_frame544.c`

`sgx_frame544.c` (done) has a **TA stage** and a **3D stage**, as the SGX545's render in
`sgx_frame.c`; it does not use the host-tiled hooks (`sgxws_ht_*`). Almost every word
differs from the other cores'.

- **The 3D stage** (`sgx544_frame_3d()`): the background block, the region array, the
  pixel event with its end-of-tile and end-of-render tasks, and the job (section 1.2).
- **The TA stage** (`sgx544_frame_ta()`): the draws' VDM stream, run by the kernel's TA pass
  (ext 7). Not brought up: it fails loudly, and there is no CPU fallback.
- **The clear's host-written objects** (`sgx544_frame_clear_objects()`): one triangle and a
  stream per tile, the 3D-only render the tablet runs today. With a TA pass, the TA writes
  these.
- Every builder is pure and is checked word for word by `sgx_frame544_test` (section 5).

What the blit's frame has, as built (the table below is the plan's reading of it):

| What | SGX530 (`sgx_frame530.c`) | SGX544 (the blit) |
|---|---|---|
| region headers | the SGX530 layout | 64 entries of 12 bytes, x fastest in halves of 4: word 0 `2x<<16 \| 2y \| (y>=4)<<12 \| xh<<13`, b9 = outside; word 1 the stream's offset from the request base; with no TA pass, b26 on the first entry and b31\|b28 on the last with a stream (`arr=2`; whether a TA pass sets them is U) (HW) |
| tile size | the SGX530's | 32x32 on the render (HW) |
| control streams | the SGX530 form | one per tile, 64 bytes apart, from block + 0x3800: `0x80000002`, then `0x4488ffff`, `0x04000000 \| dword offset of the object's ISP words from the request base`, then `0xc0000000` (HW) |
| request base | (n/a) | the background block's 1 MiB-aligned base (`X.bg & 0xfff00000`) |
| object | `object()`, `object_sets()` | at block + 0x4800: PDS state words 0-2 (word 1 the pixel control, word 2 the primary's address >> 4), the TSP words per vertex (1/w, colour), the ISP words (`0x01d00200 0x0000f000 0x4a304a30` for the clear), the format word (`OBJ_FMT_RHW_FLAG \| words`), the sets word (`0x40000000`), then x/y/z per vertex (HW) |
| pixel control | (no window) | word 1 b27-29 = the window in units of 4 registers (`pctl_window_sized()`); the object's own word 1 is the one used, not the block's (HW, 2026-12-14) |
| pixel event | `pds_put` SGX530 forms | `copy_words[]` (the end-of-tile DOUTU's src2 from the input registers, field 32), or `pe3_program()` (HW). `copy_words[]` names two tasks: the end-of-tile task (data words 0 and 4) and the end-of-render task (word 2: `limm r0, r1` = 0, emit `0x81200000 0xfb260000`) |
| end of tile | `eot_program()` (USSE1) | `fa440700`; `limm r0-r5`; `emit [end]`. Render form: r0 `EOT_R0_RENDER` 0x00310000 (channel order b20-23 = 3), r1 the destination, r2 0x1f, r3 0, r4 0, r5 `(w-1) \| (h-1) << 12`, emit low word 0x03200082 (HW) |

- **Nothing from `sgx_frame530.c` or `sgx_draw530.c`:** no CPU binning on this core.
- **New code:** the word builders. Each one is checked word for word against the blit's
  code paths for the same frame (section 5).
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
  - `sgx_screen.c` (core lookup at line 721);
  - `sgx_context.c`, `sgx_state.c`, `sgx_resource.c`, `sgx_texture.c`.
- **Not used on this core:** the host-tiled draw path in `sgx_draw530.c`. Vertex programs
  run on the GPU through the TA.
- **Variant 1: the ISA is its own option.** `compile_shader()` in `sgx_program.c` sets
  `opts.sgx530 = true` whenever the core is host-tiled (around line 4837). The SGX544 is
  not host-tiled, so it needs the ISA choice from `core->usse` (USSE2), apart from
  host tiling, for both its vertex and its fragment programs.
- **Variant 2: the draw's state words.** The SGX545's TA state, VDM entries and pixel PDS
  programs (`sgx_frame.c`) are not the SGX544's. They come with the TA stage (M2-M3).
- **Variant 3: `sgx_screen.c` limits.** ES 2.0 only: the screen should force
  `SGX_DEBUG_NO_GLSL130 | SGX_DEBUG_NO_CBF` on this core as it does on a host-tiled one.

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

**Status (2026-12-15, PC only; nothing has run on the tablet):**

- **Where it is:**
  - `sgx2_compile.c` runs after `sgx_lower()` when `opts.usse2` is set.
  - The gallium driver sets `opts.usse2` for a core with `usse == SGX_USSE2`, then refuses
    the shader after the compile, because no USSE2 draw path exists yet.
  - Tests: `tests/sgx2_compile_test.cpp` (`meson test --suite sgx`, `sgx2_compiler`).
- **What compiles (pixel programs):**
  - fadd, fsub, fmul, fmin, fmax, and ffma/fmad as fma;
  - frcp, frsq, flog2, fexp2;
  - fdot2/3/4 through `movi i0` plus `fdp3`/`fdp4`;
  - ffract, and ffloor as x - fract(x) (ceil comes to it through NIR);
  - fsat as min/max, sqrt as rcp(rsq), sin/cos by polynomial;
  - mov and vec, with neg/abs where a slot has the bit, else xor/and/or with a mask;
  - slt/sge/seq/sne as `testmask` values;
  - `if`/`else` as `test` into p0 plus `(!p0) br`;
  - f32 varyings read from pa;
  - the colour as `pck o0` (the plan's 2.7 route; the pa route is not used);
  - uniforms: one SA register per component read, from sa10 in both stages (the
    compiler's own table: slot 1 over base 9 for pixels, sa10-sa25 for a vertex matrix).
    They are read through `or` (sa counts single registers there) and copied into r for
    every pair-numbered class, since how those classes number sa is unproven. The constant
    table goes out as `sgx_shader.consts` (k, slot, f32), with `sa_base` and `sa_slots`.
    No secondary program yet: uniform-only math runs per vertex or pixel.
- **Vertex programs:**
  - attributes in pa slots of four, outputs through `or o<n>, x, #0`: position o0-o3,
    then the sets, point size last (clamped with fmin to 511.0, the USSE1 path's limit);
  - `in_mask` holds the pa registers read and `n_pa` the last one plus one, as the doc's rule
    says; `set_comps`, `point_size` and `n_out_regs` are filled in;
  - the program is the body alone. The driver adds `phas.i` before it and
    `emit.t1 r0, #0, #0 [end f12 f3_20]` after it, and sgx2.xml has no form for that emit yet;
  - the sets keep their component counts, as on the SGX545 (a vec2 varying takes o4-o5).
    Whether the SGX544 gives every varying four registers is not settled: the corpus only
    shows vec4s;
  - `u_mvp * a` is built from fmul/fma (fop03, h20-22 = 3, stays undecoded).
- **Register allocation:**
  - every value takes whole, even-aligned pairs (linear scan over the linear order; the
    control flow is acyclic);
  - copies into a new pair where a slot's lane form doesn't fit;
  - test and testmask operands are copied into bank r first;
  - temps from r0, at most 14 (window 16 less the pa pair), else a loud failure.
- **Loud stubs, with the reason in the log:**
  - select (class 0x05: value operands undecoded), so a short `if` that NIR flattens to
    fcsel fails;
  - indexed uniform arrays and uniform blocks;
  - textures, loops, discard, F16, ftrunc, integer and non-f32 varyings, clip distances,
    pixel outputs other than the colour.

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

The target is the TA path. Each milestone lists the files it touches, what must be known
first, and the test that proves it. The PC-checkable ones come first; the first triangles
wait for TA bring-up on the tablet, which starts next. The PC checks:

- `meson test --suite sgx`;
- the compiler gtests;
- the armhf cross-build (`mesa/build.sh armhf`, `mesa/cross`).

`mesa/build.sh` copies `sgx_frame_test` and `sgx_hwt` next to the install.

### M0. The 3D stage's words on the PC (done: work package 1, section 5)

- **Files:** `sgx_core.c`, `sgx544_words.h`, `sgx_frame544.c`, `sgx_frame544_test.c`,
  `sgx_powervr_sgx.c`, `sgx_frame.c`.
- **Test:** `sgx_frame544_test` (`meson test --suite sgx`): the 64x64 clear word for word
  against the blit's code paths; the armhf build links.

### M1. The 3D-only clear through the winsys, on the tablet

- **Files:** a small hardware check beside `sgx_hwt.c` that allocates the frame's buffers,
  writes `sgx544_frame_3d()` and `sgx544_frame_clear_objects()`'s words there, and kicks
  `psgx_kick_sgx544()` with no VDM stream.
- **Known first:** all of it is HW in the blit (1.3); the clear's pixel task (`limm o0`) is
  HW on the copy's round (sgx544-a31.md, "Instruction probes on the copy").
- **Test:** every pixel read back equals the clear colour (4096/4096 for 64x64), and the
  fence signals. o0 persists across runs: change the colour between runs.

### M2. The TA stage on the tablet

- **Files:** `sgx_frame544.c` (`sgx544_frame_ta()`: a VDM stream, its state and terminate
  PDS programs, a vertex task), the same hardware check with a VDM stream.
- **Known first:** the TA pass's registers (the kernel's, ext 7) and the terminate stream
  (`wk` form) are HW; a draw's VDM entry, the vertex program's emit to the TA, and the TA's
  object and stream words are U (section 4).
- **Test:** one triangle whose vertices come from a hand-written vertex task covers its
  pixels and no others; the TA-written streams and object read back in the region array's
  tiles.

**Status (C 2026-12-15): built and unit-tested on the PC, not run on the tablet yet.**
Since this milestone was written, the TA's words became HW in the blit (sgx544-a31.md,
"TA bring-up", rounds 12-15), so M2 builds the words of that run and goes to the tablet
through Mesa (M3's program), not through a separate hardware check.

- **The TA stage** (`sgx544_frame_ta()`, the builders in `sgx_frame544.c`, the fields in
  `sgx544_words.h`), per draw:
  - a VDM stream: the state update, the draw (16-bit indices), then the terminate frame
    (the empty update, three state updates, the terminate) and its end;
  - the state block (12 words, no viewport group) and its state task (phas.i,
    `limm o0-o11`, the state emit), cached by its words;
  - the vertex PDS program, one stream per attribute (a MUL16 and an `.x2` DOUTD each,
    2-dword rows), and the vertex task (phas.i, the compiled body, the vertex emit);
  - the frame's terminate, state-update and empty programs and tasks.

  The emits assemble from sgx2.xml's emit form. The kicks are the draws' streams, then
  the closing kick at the last stream's terminate frame (the blit's `rjclose` 0x20).
  `sgx_frame544_test.c` holds every word to the blit's j1-draw run (1326 pixels), with
  addresses masked and checked against the blit's formulas.
- **Submission** (`psgx_kick_sgx544()`): with `DRM_POWERVR_SGX_EXT_SGX544_RENDER`, a render
  context with RT datasets. A frame is a `JOB_TYPE_RENDER` with ext 8 and its kicks (none
  for a 3D-only frame, j4's form). Without ext 8, the 3D-only transfer (ext 6) stays.
- **Winsys** (`sgx_frame544_rec.c`): records the clear's colour and up to three triangle
  draws (one scene's TA kicks). The flush lays the frame out in the frame rings and builds
  the job. `sgxws_upload_usse2` loads compiled programs.
- **Gallium:** `compile_shader` loads USSE2 programs; `sgx_draw544.c` draws triangle lists.
  Render targets are linear on this core.
- **Stubbed** (each logged):
  - no SA load: uniforms are per-value immediates (below);
  - no varyings or iteration (below);
  - no background load: a frame starts from its clear, or from colour 0;
  - a fourth draw in a frame is dropped;
  - twiddled or 4x targets, and targets whose pitch differs from the width, are not rendered;
  - the TA's output field (5) and output select are the proven run's for o0-o7;
  - the vertex task sets the outputs the program leaves (o4-o7 for a position-only
    program) to 0 by limm;
  - streams past the first are the same words again, not yet tried on hardware.
- **Tablet test** (`mesa/tests/sgx_tri544.c`):
  - What it does: clears a 64x64 RGBA texture (FBO) to blue, then draws one constant-red
    triangle (8,8) (60,8) (8,60) through `glDrawElements` with the indices 1, 0, 2 (the
    hardware run's order; `arrays` uses `glDrawArrays` 0, 1, 2, the other winding), then
    `glReadPixels`.
  - Expected: **1326 pixels differ from the clear** (51·52/2), box (8,8)-(58,58).
  - What the output shows: the red count and pixel (16,16) show whether the compiled `pck`
    writes o0 (round 13 saw the stock pack word not write it). The channel order shows
    whether the end-of-tile task's word order matches the texture's format.
  - Build (PC):
    1. `PATH=$PWD/build/m544/bin:$PATH SGX_MESA_BUILD=$PWD/build/m544 mesa/build.sh armhf`
       (musl, the install in `build/m544/armhf/install/usr`);
    2. `zig cc -target arm-linux-musleabihf -mcpu=cortex_a8 -O2
       -Ibuild/m544/armhf/install/usr/include mesa/tests/sgx_tri544.c
       -Lbuild/m544/armhf/install/usr/lib -lEGL -lGLESv2 -o sgx_tri544`.
  - On the tablet's Debian (glibc):
    1. Install the `musl` package, for `/lib/ld-musl-armhf.so.1`.
    2. Copy `install/usr/lib` (libEGL, libGLESv2, libgallium, libdrm, libgbm) to, say,
       `/opt/m544/lib`.
    3. Run `LD_LIBRARY_PATH=/opt/m544/lib ./sgx_tri544`, with the module that offers ext 8
       (s40 or later) loaded.
    4. `SGX_DEBUG=frame` prints the frame line.
  - A glibc build is `mesa/build.sh debian`, natively on the tablet.

**After the first run (C 2026-12-15, sgx544-a31.md round 21; PC only, not yet rerun).**
The render job completed in both index orders, but the whole target read as the clear,
and the clear itself came out wrong. Changes since:
- **The colour word.**
  - The end-of-tile order was 3, which stores o0 rotated left 8 bits. It is now 0, which
    stores o0 as it is (r0 0x00010000, round 16's c9).
  - The clear's limm comes from `sgx544_o0_word()`.
  - Targets on this core are BGRA8888 only (`is_format_supported`; the recorder refuses
    other PBE formats), so sgx_tri544's texture is now BGRA8888, not RGBA8.
- **The pack.**
  - The compiled pack did write o0, but in R, G, B, A byte order. Red then packs to
    0xff0000ff, which is exactly the clear's word for blue, so the triangle could not be
    seen.
  - It now reads lanes (z, y, x, w), which is round 16's working `a01d0082 40800c3d` for
    pa sources.
- **The triangle's shape.**
  - 1404 pixels is not a whole right triangle at any offset, so the drawn edge was
    uneven. That run was at z 1.0, the far plane.
  - sgx_tri544 now draws at z 0.5, the blit's depth. `z=1.0` repeats the old run, and
    `w1` takes w as a literal from the program.
  - It lists the rows that differ from the expected triangle, and it passes only when all
    1326 pixels are red.

**Round 23 (tablet):** all four variants passed: 1326 red pixels, box (8,8)-(58,58), a blue
clear.

**Targets past one macrotile (C 2026-12-15, PC only).** The kernel takes
`region_headers_core_stride` (sgx544-a31.md round 27).
- A frame whose TA pass covers more than 4 x 4 tiles gets one region array per core: two,
  0x300 apart, each starting as core 0's words. The job passes that stride.
- One macrotile or less, or the 3D alone, keeps one array and stride 0, the form every such
  run took.
- The last tile, the region bound, the TA clip and the end-of-tile pitch and extents follow
  the target. The region array's 8 x 8 tiles (256 x 256) stay the limit.
- Golden tests cover 64, 128 and 256.
- sgx_tri544 takes `size=64|128|256` (the blit's triangles: 1326, 6216 and 29161 pixels)
  and `full`, a triangle over the whole target.

**Targets to the panel's size (C 2026-12-15, tablet; sgx544-a31.md round 32).** Done, with
two things open (below).
- The region array covers the macrotile grid: 2 x 2 macrotiles below 300 tiles, 4 x 4 from
  there, each side a multiple of 4 tiles. Mesa lays it out in the TA's own order
  (`sgx544_tiling()`, `sgx544_region_array()`); the kernel writes the TA's and the 3D's
  macrotile registers from the same rule and checks every core's array for the whole grid.
- The kernel's tail pointers are 16 bytes a tile; one word let a large target's run into
  the other core's and, at 2048 x 1536, off the end of the buffer; two words hung 2048 x 2048.
- Proven on the tablet, pixel-exact: 512 x 512, 512 x 256, 256 x 512, 640 x 480, 2048 x 2048,
  triangle and `full`, and 2048 x 1536 `full`. The limits (`sgx_core.c`) are 2048 a side.
- Open: about half the 2048 x 1536 triangle runs lose 1-3 hypotenuse pixels (one covered
  pixel of a quad); the cause is not found.
- Open: the TA clamps window coordinates at about 3072, so geometry far past the target
  needs clipping first; sgx_tri544's `full` uses two triangles there.
- sgx_tri544 takes `size=N` or `size=WxH` up to 2048, and `far=N` for the triangle's far
  vertex.

**The viewport transform (C 2026-12-15, PC only; not run on the tablet).**
- **Where:** the vertex program. The TA state block of this core has no viewport group (12
  words, as the hardware's own draw), and that draw's vertices are window coordinates, so the
  program maps `gl_Position` itself, after its own work and the polygon offset:
  `rw = 1 / w`, then x, y and z become `v * (rw * scale) + translate`, with gallium's
  `pipe_viewport_state` scale and translate. They are immediates (a `frcp`, three `fmul`
  and three `fma` at most: a literal w of 1.0 folds the divide away).
- **Pass:** `lower_viewport()` in `sgx_nir.c`, after `nir_lower_io`, switched on by
  `sgx_compile_options.viewport` (USSE2 vertex programs only). A `gl_Position` stored in
  parts (a partial write mask) fails the compile with the reason.
- **Driver:** `sgx_usse2_specialize()` makes the vertex program again whenever the context's
  viewport changes (a key of the six floats on the shader), from the shader's NIR; the first
  draw makes it once, the compile at creation having had no viewport. The recorded draws keep
  the code they were given (the winsys frees code after the frame).
- **Test:** `sgx_tri544` now gives clip coordinates (`2 * px / N - 1`, z as `2 * z - 1`) and the
  viewport puts the triangle where it was; `w=<f>` scales clip coordinates and w together and
  must not move it.
- **Open (the tablet decides):**
  1. What o3 holds. Every working draw had w = 1.0 there (both w and 1 / w). The program
     writes `rw` (`SGX_VP_O3_IS_RHW` in `sgx_nir.c`, the object's perspective word being a
     reciprocal). It shows only in a perspectively interpolated varying, so a flat colour
     cannot tell; the first varying draw with w other than 1 can.
  2. Clipping. Whether the TA clips a triangle that crosses w <= 0 (or past the guard band)
     is not known; with the divide done in the program such a vertex flips sign. Nothing is
     clipped in software.
  3. The hardware's `frcp` rounding: a 1/w that is not exactly 1.0 at w = 1 would move an edge
     by an ulp. The `w1` variant folds the divide away; the default shader does not.

**Uniforms (C 2026-12-15, PC only; not run on the tablet).** The secondary program that
loads constants into SA is not grounded in our docs for this core: the compiler's own table
and secondary-program words are corpus readings (sgx544-a31.md "Constants and the secondary
program"), the PDS word that loads SA is not known, and the hardware's `limm` into sa and a
read back through bank 3 gave garbage (round "Register banks"). Nothing there is HW, so the
form 2.2 marks HW is used: **per-value `limm` specialization**.
- **Compiler:** `sgx_compile_options.uniform_immediates` makes `s2_uniform()` return the
  value of constant buffer dword k (`uniform_values`, `uniform_dwords` of them; a component
  past them reads 0) as an immediate, instead of an SA register and a constant-table record.
  `sgx_shader.uniform_dwords_read` is 1 + the highest dword read. No SA register, no table
  (`n_consts`, `sa_slots` are 0), no secondary program.
- **Driver:** `sgx_usse2_specialize()` (both stages) keys each program by the dwords it
  reads (and, for the vertex program, the viewport) and compiles it again from the shader's
  NIR when the key changes. One slot a shader: a draw sequence alternating two values
  compiles each time. A cache by value is the next step if the compile time matters.
- **Not covered:** indexed uniform arrays, uniform blocks, driver constants above the
  uniforms (texture sizes, the render target's size), F16 uniforms: each still fails the
  compile with its reason.
- **Test:** compiler tests with the values of a colour and of an identity matrix, and a
  component past the values; `sgx_tri544 uniform` draws the red triangle with its colour
  from a fragment uniform and a zero position offset from a vertex one.

**Varyings (C 2026-12-15, PC only; not run on the tablet).** Built as far as the docs ground
it; the rest is a loud stub on blocker 1 (section 4).
- **Built and tested on the PC (`sgx_frame544_test`):**
  - `sgx544_douti_word(set, comps)`: the DOUTI word that iterates `comps` (1-4) components of
    a set and samples with it: b11, the set at b12-15, components less 1 at b22-23, b25
    (0x02400800, 0x02c00800, set 1 0x02401800: each ran);
  - `sgx544_primary_iterated()`: the textured primary's 16 words (DOUTU word 1 0xa, the DOUTI
    word, the texture's address and request base, the 64 x 64 state words, the code DOUTU
    `0x07000185`, DOUTI `0x07040002 | (comps - 1) << 4`, DOUTT `0x07081004`, HALT), the sample
    landing right after the iteration's registers (the compiler's layout);
  - `SGX544_TA_BLOCK_OUTSEL_RAW_POS_SET0` (`0x08001000`): the output select that makes o4-o7 set
    0, four f32 a vertex, for the TA (round 13, c4-fset, c7-pa0).
- **Already done by the compiler** (`sgx2_compiler`): a vertex program's varyings in o4.., sets
  as the page's layout, and a fragment program's f32 varyings read from pa.
- **Loud stub:** a vertex or fragment program with varyings is refused at compile with the
  reason (`usse2_unsupported()`): a pixel task that iterates with no texture has no form
  (blocker 1), and the form that ran needs a bound texture, which is M5. Nothing in the
  winsys calls `sgx544_primary_iterated()` yet.
- **Facts needed to lift it:**
  1. A DOUTI that iterates with no sample (b11 clear or b0-3 = 15 timed out, with or without
     a DOUTT): the word, or the DOUTU/pixel-control setting that makes the task not wait.
  2. Where a second set lands (a second DOUTI's iteration was seen nowhere) and what the
     TA's output select and VDM output field are for more than set 0; a vec2 varying's
     object format (the 4-component form is the one that ran).
  3. That a vertex output of w other than 1 interpolates correctly (o3, above).

**More than 3 draws, and a background load (C 2026-12-15, PC only).** Both are loud stubs.
- A draw is one TA kick and the kernel allows 4 kicks with the closing one, so a frame holds
  3 draws. The 4th draw and later are not drawn, and the winsys logs a STUB line once.
- Open facts for several draws in a kick: whether one VDM stream may hold more than one draw
  entry (the six-word entry then the end word; only a single entry was seen), and a state
  block per draw inside one kick's state task.
- Open facts for a background load: the form of a background object that loads the target's
  tiles (the frame's background is the clear's colour, no load), which a mid-frame flush
  needs to keep a split frame's earlier draws.
- Not tried: splitting a frame at 3 draws into two renders, which would lose the first
  render's pixels without that load.

### M3. The first clear and flat triangle through Mesa

- **Files:**
  - `sgx_frame.c` (route a USSE2 core's frame to `sgx_frame544.c`'s stages; lift
    `sgx544_frame_supported()`'s refusal);
  - `sgx_screen.c` (ES 2.0 limits, 1.6);
  - `sgx_program.c` (the ISA option, 1.6);
  - fixed SGX544 programs: a vertex task that passes the position on, and the pixel task
    `phas`, `limm o0, #colour`, `nop [end]`.
- **Known first:** M1, M2.
- **Test:** `mesa/tests/sgx_clearcheck.c` (several colours, every pixel read back);
  `sgx_eglinfo` prints "PowerVR SGX544"; `mesa/tests/sgx_tricheck.c` (the `full`, `blit`
  and `half` scenes).

### M4. A varying-coloured triangle

- **Files:** the USSE2 backend for vertex and fragment programs (2.2-2.7); the pixel
  program's iteration (DOUTI) on the SGX544.
- **Known first:** a DOUTI that iterates (HW with a sample, round 33); the vertex
  program's outputs as the TA takes them (HW, round 33).
- **Test:** `sgx_tricheck` (blended scenes within `SGX_TRICHECK_TOL`); the compiler gtests on
  the encoded words.
- **Status (round 33, sgx544-a31.md): one varying set works on the tablet.**
  - `sgx_tri544 colour` (a per-vertex vec4 colour) draws 1326 of 1326 pixels within 1 of
    the barycentric reference; a vec2 and a mediump vec4 draw right too (HW).
  - The pixel task needs a sample after the iteration: the primary samples a 64 x 64
    texture it reserves per frame, into the register after the varying, which the
    program never reads (`f->va.iter_tex`).
  - The vertex side carries up to 8 sets of 2-4 components to the TA (output select
    dwords, the set sizes word, the VDM output field; HW for one and two).
  - Open: a second set in the pixel task (blocker 1). Until then a fragment program
    with more than one iterated set is not drawn (LOUD STUB in `usse2_unsupported`).

### M5. A textured quad

- **Files:**
  - the textured primary of 1.4;
  - csbgen texture words (1.5);
  - `sgx_texture.c` (twiddled upload);
  - the backend (the texel in pa, then a pack to o0).
- **Known first:**
  - the plain-read DOUTI + DOUTT form (HW);
  - texture words for more than one size and format (U).
- **Test:** `mesa/tests/sgx_texcheck.c` (NEAREST, every pixel against its texel).
  `SGX_TEXCHECK_MOD=1` (texel times a vertex colour) also needs M4.

### M6. es2gears

- **Files:** the backend's full float set (dp3/dp4, rsq, mul/add, max), vertex side
  included.
- **Known first:**
  - **Uniforms:** an SA load, or per-value `limm` specialization (2.2).
  - **Depth:** depth test and depth buffer across triangles (U; the clear's ISP words are
    the only ones known).
- **Test:** `mesa/tests/sgx_es2gears.c -p 256 256 -o frame.rgba -f 10`, compared with a CPU
  reference frame (`sgx_cpugears`, same geometry).

## 4. Blockers known today

1. **A second varying set needs a second iteration that lands.**
   - One DOUTI that iterates a set and samples, then a DOUTT, works (HW): that is how one
     varying is drawn, with a throw-away sample (M4 status).
   - No form iterates without a sample: b11 clear, b0-3 = 15, b26-27 = 3 with DOUTU word
     1 0x2 run but write nothing (pa keeps the last job's values); with word 1 0x6, or
     0xa and no sample, or a DOUTI with no sample followed by a DOUTT, the task times out
     (HW, round 33).
   - Two DOUTIs (iterate-only, then iterate or sample-only + DOUTT) timed out three times
     in the Mesa layout (24 data words); in the blit layout (sgx544-a31.md "DOUTI on
     hardware", z1-z6) the second's iteration was never seen.
   - Blocks two varyings, so kmscube's textured modes and anything with a colour and a
     texture coordinate.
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
     the TA stream proven is the terminate. This is what M2 brings up.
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
2. **A second iterated set** (PDS side, but it decides where the backend's inputs come from).
   One set works (round 33); a second blocks two varyings.
3. **SA loading.** It blocks real uniforms and dependent `smp`; the stopgap is `limm`
   literals.
4. **The 0x05 select.** It blocks if-conversion as the reference compiler does it; the
   stopgap is predicated `limm`/moves.
5. **The remaining forms:**
   - texture state words beyond one;
   - `smp` on hardware;
   - the 0x07 move's numbering;
   - the 0x03 dots in the XML (decoded, HW, but not described yet);
   - the vertex program's emit to the TA (M2).

A flat triangle's pixel task (M3) needs none of these: `phas`, `limm o0`, `nop [end]` are
all HW. Its vertex side needs the TA stage (M2).

## 5. First work package (PC only, no tablet)

**Status: done.** What changed from the steps below while it was being done is listed
under "As done" at the end of this section.

**Goal:** a new SGX544 core entry and the 3D stage of an SGX544 frame builder (TA and 3D
stages, section 1.3) that produces, word for word, the 3D-only clear render the blit runs on
hardware. Proved by unit tests on
the PC. No submission is needed for the package to be done.

**Read first:**

- this file;
- [sgx544-a31.md](sgx544-a31.md): the region array, the TA pass, the PBE fix and the
  channel-order sections;
- `mesa/src/gallium/winsys/sgx/drm/sgx_frame.c` (the SGX545's TA and 3D stages: the shape
  to follow);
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
   - `id` 0x0119, revision 0x00010105, `usse = SGX_USSE2`, `host_tiled = false`.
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
   Then a TA stage and a 3D stage, as `sgx_frame.c` has for the SGX545. The TA stage is a
   stub that fails loudly. No host-tiled hooks, no CPU binning. Do not touch the SGX530 path.
4. **`sgx_powervr_sgx.c`:**
   - let a kernel with transfer jobs and the region extension through the device check;
   - add the ext 6 kick beside the SGX530 one, with ext 7 chained when there is a VDM
     stream, chosen by `core->usse == SGX_USSE2`.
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
files above. The next packages are on the tablet: M1 (the 3D-only clear through the
winsys) and M2 (TA bring-up).

**Out of scope:** the USSE2 compiler backend, DOUTI, textures, and the TA pass.

**As done** (where the code differs from the steps above):

- `sgx544_object()` takes the pixel task's temporaries, not a register window: the pixel
  control word is made from them by the `pctl_window_sized()` rule.
- `sgx544_pixel_event()` takes two DOUTU words, the end-of-tile task's and the
  end-of-render task's: `copy_words[]` names both (1.3). `sgx544_eor_task()` builds the
  second.
- The clear program is the blit's `--pix=8` form: `fa440700`, `limm o0, #argb`,
  `fa440700`, `nop [end]`, then 16 `nop`s. There is no `phas.i`.
- `sgx_frame.c` adds no host-tiled route: `sgxws_ctx_create()` refuses a USSE2 core
  through `sgx544_frame_supported()`, which logs that the TA stage is not brought up.
- `sgx_powervr_sgx.c` makes a USSE2 core's contexts transfer contexts with no RT dataset.
- The golden words come from the blit's code paths, computed on the PC: no `-v` log. The
  combined blit line in `sgx_frame544_test.c`'s header has run on the tablet piece by
  piece, not as one job.

## 6. kmsro on the A31 (kmscube; PC side, 2026-12-15)

Goal: `kmscube -D /dev/dri/card1` on the tablet, our SGX544 rendering and sun4i-drm's display
controller scanning the frames out. Nothing new is needed in the Mesa patches: the kmsro work
for the CE5300 (docs/WINSYS.md "scanout (kmsro)", patch 0004) already covers a platform
display device. This section records why, and what was added around it.

### 6.1 The pairing

- **The path.** kmscube opens card1 and `gbm_create_device`s on it. libgbm's `dri` backend
  (`gbm/dri_gbm.so`) asks the loader for the kernel driver of that fd: `sun4i-drm`.
  `pipe_loader_drm_probe_fd` finds no driver of that name in the descriptor table and falls
  back to the `kmsro` descriptor ("kmsro supports lots of drivers, try as a fallback"). So
  `sun4i-drm` needs no entry in a driver list for the GBM path. (dril's stub list, used
  only by an X server's GLX, has `sun4i-drm` upstream; the armhf build has no dril.)
- **The render node.** `kmsro_drm_screen_create` calls
  `pipe_loader_get_compatible_render_capable_device_fds`. sun4i-drm is a platform device, so
  `loader_open_render_node_platform_devices` opens each platform or PCI render node
  (libdrm's `drmGetDevices2` lists the A31's platform devices from the device tree) and keeps
  the ones whose kernel driver name is in kmsro's list. Patch 0004 added `powervr_sgx` to
  that list under `GALLIUM_SGX`. The A31's SGX544 is a platform device (renderD128 beside
  card1), so it is found with no loader change; the child and sibling lookups patch 0004 added
  are for non-platform displays (gma500, the CE5300) and aren't reached.
- **The screen.** `kmsro_drm_screen_create` sees `powervr_sgx` and builds the screen with
  `create_for_resource = renderonly_create_kms_dumb_buffer_for_resource` and
  `sgx_drm_screen_create_renderonly`. `GALLIUM_SGX` and `with_gallium_kmsro` follow from
  `-Dgallium-drivers=sgx` (patch 0004's `with_gallium_drm` hunk); the armhf build already
  compiles kmsro.

### 6.2 Who allocates the scanout buffers

The display device's dumb buffers, imported by our driver (the same as simpledrm and gma500).
`sgx_resource_create` makes a BGRA/BGRX8888 render target with `PIPE_BIND_SCANOUT` as the SGX's
own buffer first (`dumb_later`). The first time a KMS handle is asked for (`gbm_bo_get_handle`,
which kmscube's `drmModeAddFB2` needs), `make_scanout`:
1. waits for the frame recording into it and for the GPU;
2. makes a dumb buffer on sun4i-drm whose width is taken up to whole tiles
   (`renderonly_scanout_for_resource`), and exports it as a dma-buf;
3. checks the dumb buffer's pitch is the render target's own (`sgx_scanout_dumb_stride_ok`);
4. imports it into the SGX (`sgxws_bo_import`), copies the contents so far and drops the
   SGX-allocated buffer. From then on that buffer is rendered into in place.

If the display's pitch differs, the target stays ours and is exported to the display by PRIME
(`renderonly_create_gpu_import_for_resource`); sun4i would need that memory to be contiguous,
which ours isn't, so that fallback is not expected to scan out. Hence the check is the
important part, and the SGX is told nothing but pitch and size.

Why the display allocates: the sun4i display backend scans out of CMA memory only, so the buffer
has to come from sun4i-drm's allocator. The SGX has an MMU and takes any dma-buf.

### 6.3 Pitch and format against the display

- **Format.** kmscube asks for GBM `XRGB8888`, which Mesa maps to `PIPE_FORMAT_B8G8R8X8_UNORM`.
  `sgx_is_format_supported` takes BGRA8888 and BGRX8888 for render, scanout, display and
  shared targets, the only target formats on the SGX544 (BGRX is the BGRA path).
  sun4i-drm's planes take XRGB8888 and ARGB8888, linear.
- **Pitch.** Our target's row is `align(width, 32) * 4` bytes (`SGX_SCANOUT_PITCH_ALIGN_PX`),
  a multiple of 128 bytes (`SGX_SCANOUT_STRIDE_ALIGN_BYTES`, the import rule). The tablet's
  2048 x 1536 mode is 8192 bytes, as a dumb buffer's `width * 4`, whatever the kernel's pitch
  alignment (the DMA helper aligns to at most 8 bytes). A width off a tile is rounded
  up before the dumb buffer is asked for, so the two agree there too. Maximum is 2048 a side
  on this core, which the mode just meets.
- **Modifier.** `PIPE_RESOURCE_PARAM_MODIFIER` is LINEAR (0). kmscube then uses plain
  `drmModeAddFB2` (it adds the modifier flags only for a non-zero one), which sun4i-drm takes.
- **Code.** The row rules were scattered numbers; they are `sgx_scanout.h` now
  (`sgx_scanout_pitch_px`, `sgx_scanout_stride_bytes`, `sgx_scanout_import_stride_ok`,
  `sgx_scanout_dumb_stride_ok`), used by resource create, import, user-memory wrap and
  `make_scanout`, with `sgx_scanout_test.c` (suite sgx). Behaviour is unchanged.

### 6.4 GBM and the EGL platform in the armhf build

- `mesa/build.sh armhf` already passes `-Dgbm=enabled`. Mesa 26.2 has no `drm` entry in
  `-Dplatforms`: the EGL GBM platform (`platform_drm.c`, `HAVE_DRM_PLATFORM`,
  `EGL_KHR_platform_gbm`) is built with GBM on any KMS system. `-Dplatforms=fbdev` stays,
  so the fbdev build and the GBM/KMS one are the same install (checked in `libEGL`'s
  client extensions and the compile flags). No new variant and no build.sh change.
- Install outputs (`build/m544/armhf/install/usr/lib`): `libgbm.so.1`, `gbm/dri_gbm.so`
  (the backend: it needs `libgallium-26.2.5.so`, which holds the sgx driver and kmsro),
  `libEGL.so.1`, `libGLESv2.so.2`, `libGLESv1_CM.so.1`, `libdrm.so.2`.
- libgbm looks for `dri_gbm.so` in `/usr/lib/gbm` (compiled in): on the tablet set
  `GBM_BACKENDS_PATH`.
- kmscube is cross-built with `mesa/tests/kmscube/build-armhf.sh` (the public clone, the
  install's pkg-config files, zig, musl). Output `build/m544/kmscube-armhf/build/kmscube`
  (and `texturator`), linked to libdrm, libgbm, libEGL, libGLESv2.

### 6.5 The tablet run

Copy (to the tablet's Debian, where `/opt/m544/lib` and the musl loader already are):
- `build/m544/kmscube-armhf/build/kmscube` to `/root/m544/kmscube`;
- from `build/m544/armhf/install/usr/lib`: `libgallium-26.2.5.so`, `libEGL.so.1`, `libGLESv2.so.2`,
  `libgbm.so.1`, `libdrm.so.2` to `/opt/m544/lib/` (the first three already there from
  `build/m544/deploy.sh`), and `gbm/dri_gbm.so` to `/opt/m544/lib/gbm/dri_gbm.so`.

Run (nothing else holding card1: stop the display manager or any process that has it as DRM master):
```
LD_LIBRARY_PATH=/opt/m544/lib GBM_BACKENDS_PATH=/opt/m544/lib/gbm \
  SGX_DEBUG=frame ./kmscube -D /dev/dri/card1 -N -c 120
```
(`-N` no keyboard polling; `-c` frames; `SGX_DEBUG=frame` for the winsys's frame lines; leave
it off for a quiet run. If the display picks the wrong mode: `-n <connector id>` or
`-v 2048x1536`.)

Success, in order:
1. kmscube prints `Using display ... EGL version 1.5`, `vendor` and the extension lists, then
   `OpenGL ES 2.x ... renderer`: libgbm, the dri backend, kmsro's pairing and the SGX screen
   all worked. If instead it says `failed to initialize` or `failed to choose config`, it is the
   pairing or the config: check `ls -l /dev/dri`, `EGL_LOG_LEVEL=debug`, and that the SGX render node
   exists (the `powervr_sgx` module loaded).
2. The panel changes to the cube's frames (kmscube sets the CRTC with the first buffer, then
   page flips each swap) and kmscube runs the count and exits with no `drmModePageFlip` or
   `drmModeAddFB2` error. An `AddFB2` failure points at the pitch (6.3).
3. The picture: kmscube's smooth mode draws a cube of 6 faces (one `glDrawArrays` strip each),
   face culling on, a colour gradient (varying colours), spinning on a black background. Today the GPU side draws 3
   per frame and has no face culling, so look for: black with some of the cube's faces
   (up to three; which ones changes with the draw order), the faces that are drawn
   are the right colours, and back faces may overdraw front ones (no culling). That is the
   draw limit and the missing culling, not a scanout fault. The scanout is right if
   the frames are not torn, shifted (a wrong pitch skews diagonally) or colour-swapped
   (red and blue exchanged would point at the format), and the image is full-frame 2048 x 1536.
4. A black screen throughout with no error: the GPU wrote nothing, or the page flip scanned a
   buffer before the render finished. `SGX_DEBUG=serial` makes each render finish before the
   next step; if that fixes it, the dma-buf fence handoff between the SGX and sun4i-drm is
   the suspect (the winsys attaches the job's fence to the dma-buf, and sun4i-drm must wait
   on it at the flip). `SGX_DEBUG=nolazyscanout` makes each target the display's buffer
   from the start.

### 6.6 Open

- Nothing here has run on the tablet. The sun4i side is as read from the public kernel's
  behaviour, not checked on this one.
- Not covered by kmscube's default mode: `-M rgba` (a texture), `-A` (atomic with native
  fence fds: needs `EGL_ANDROID_native_fence_sync`) and `-O`/`-x` (surfaceless/offscreen:
  dma-buf import, already supported, `sgx_resource_from_handle`).
- If the display's dumb pitch ever differs from ours, the fix is to render at the display's
  pitch; the SGX544's draw path does not take a pitch other than the width yet (section 4).
