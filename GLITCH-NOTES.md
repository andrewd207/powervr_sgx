<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright © 2026 Andrew Haines -->

# The missing-pixel glitch: geometry, causes and tablet probes

Branch `a31-glitch` (worktree `/home/andrew/Programming/Projects/nextway-f9x/src/powervr_sgx-glitch`,
from `a31-combined`). This file is the PC-side analysis: the geometry of dEQP's
failure, the ranked hypotheses with the evidence in our code and docs, and
the probes for the tablet.

What changed on the branch:

- `mesa/tests/sgx_tri544.c`: a new `glitch` mode (the probe below).
- `mesa/src/gallium/winsys/sgx/drm/sgx_frame544.c` and `sgx544_words.h`: one
  probe switch, `SGX544_DOUTU_SEL3_STOCK=1`, that makes the pixel primary and
  secondary DOUTUs use select 3 = 0 (the stock copy's primary word
  `0x07000185`) instead of 1 (`0x070001a5`). The TA's own DOUTUs are unchanged.
  No bug fix is claimed: the switch only separates a hypothesis.
- Built: the armhf driver libs in
  `/home/andrew/Programming/Projects/nextway-f9x/src/powervr_sgx-combined/build/m544-cmb/armhf-install/usr/lib`
  and the probe binary
  `/home/andrew/Programming/Projects/nextway-f9x/src/powervr_sgx-glitch/build/m544-cmb/sgx_tri544`
  (also copied to `.../powervr_sgx-combined/build/m544-cmb/sgx_tri544`; the old
  one is `sgx_tri544.before-glitch`). Native `sgx_frame544_test` passes.

## 1. Geometry

### 1.1 What dEQP draws and where

- Surface: EGL **pbuffer**, 256 x 256 (`mesa/tests/deqp/tablet-run-gles2.sh`:
  `SURFACE_TYPE=pbuffer SURFACE_W=256 SURFACE_H=256`).
- Viewport: 128 x 128 at `(vx, vy)` with `vx, vy` in 0..128
  (`glsShaderLibraryCase.cpp:1020-1023`), two triangles
  `(-1,-1),(-1,+1),(+1,-1),(+1,+1)` with indices `0,1,2,1,3,2`, w = 1.
- Clear: `glClearColor(0.125, 0.25, 0.5, 1.0)` = bytes `#204080`; draw colour
  for the failing white cases is white.
- Readback: `glReadPixels(vx, vy, 128, 128)` into a `tcu::Surface`;
  `glu::readPixels` (`gluPixelTransfer.cpp:49`) does **no** vertical flip, so
  Surface row `r` is GL window row `r` (row 0 = GL bottom, row 127 = GL top).
  `checkPixels` checks the subregion `x=1..127, y=1..127`; GL row 0 is
  excluded, GL row 127 is checked.
- The failed image's 4 clear pixels at Surface row 127 are therefore the GL
  **top** row of the viewport, which is the **top** memory row of the
  viewport in our pbuffer.

### 1.2 Our pbuffer y flip

Mesa's window/pbuffer framebuffer has `FlipY = true`
(`st_manager.c:656` `_mesa_initialize_window_framebuffer`,
`framebuffer.c:144`), so `_mesa_fb_orientation()` is `Y_0_TOP` and
`st_update_viewport` negates the y scale and mirrors the y translate
(`st_atom_viewport.c:65`). For `glViewport(vx, vy, 128, 128)` on 256 x 256:

- `vp_scale = (64, -64, ...)`, `vp_translate = (vx + 64, 192 - vy, ...)`.
- GL window row `g` maps to target memory row
  `mem_y = 255 - (vy + g)` (memory rows are y-down, the same rows the region
  headers and MTE use).
- The viewport's memory rows are `128 - vy` (GL top row 127) through
  `255 - vy` (GL bottom row 0).

Call `y_t = 128 - vy` the memory row of the GL top row. It is the **first
row inside** the quad; the quad's top edge is the grid line at memory
coordinate `y_t`.

### 1.3 Why odd viewport y, and why the top row

The hardware's pixel unit is a 2 x 2 quad; a 4 x 2 block is two adjacent
quads (x a multiple of 4, y even). Consider the 4 x 2 block straddling the
quad's top edge:

- `vy` odd => `y_t` odd => the block is rows `y_t - 1` (even, outside the
  quad) and `y_t` (odd, inside). It is **partially covered**: only its lower
  row of 4 pixels is inside. If that block is lost, exactly 4 clear pixels
  remain at GL row 127 (memory row `y_t`).
- `vy` even => `y_t` even => the block rows `y_t, y_t + 1` are both inside
  and the block rows `y_t - 2, y_t - 1` are both outside. No partial block
  straddles the top edge, so no pixels are lost.

The bottom edge of the viewport is at memory row `256 - vy` (just below row
`255 - vy`). For odd `vy` the block rows `255 - vy` (even, inside) and
`256 - vy` (odd, outside) is also partial, but its inside row is GL row 0,
which dEQP's `checkPixels` excludes (and the logged image shows no loss
there). Our probe counts both GL row `vh - 1` (top) and GL row 0 (bottom).

This also explains the ±1.0 vs ±1.01 hand observation: at ±1.0 the edge lies
on the pixel grid line, so the straddling block has 4 of 8 pixel centres
inside (partial). At ±1.01 the edge moves 0.64 px beyond the viewport; all 8
pixel centres of the straddling block are inside, so the block is fully
covered and is not lost. The trigger is a **partially covered 4 x 2 block**,
not the edge as such.

### 1.4 Tiles, macrotiles and the 16-row unit

For the 256 x 256 target:

- 8 x 8 tiles of 32 x 32 px (`sgx544_tiling()` in `sgx_frame544.c`:
  `tiles_x = tiles_y = 8`).
- 64 tiles < `SGX544_MT_GRID_LARGE_MIN_TILES` (300), so the grid is 2 x 2.
  `mt_side(8, 2) = 4`: each macrotile is 4 x 4 tiles = 128 x 128 px. There
  are 4 macrotiles and 64 region entries.
- Region-header coordinates are in **16-px units** (`SGX544_RGN_COORD_PX =
  16`, so tile x/y are encoded `2x, 2y`); the region clip's ymax is in
  16-px rows (`STATE.md` "Region clip words": `y0/16 << 16 | (y1-1)/16`).
- The viewport's top row `y_t = 128 - vy` for `vy` in 1..15 is in rows
  113..127: inside macrotile row 0 (rows 0..127), near its bottom boundary
  at 128, not at a 32-px tile-row boundary in general.

The dEQP table's high-rate residues are `vy mod 16 = 11, 13, 15`. Since
`y_t = 128 - vy` and 128 is a multiple of 16:

| `vy mod 16` | `y_t mod 16` | straddling block rows within the 16-row band | dEQP rate |
|---|---:|---|---:|
| 15 | 1 | 0-1 (first pair) | 9.5% |
| 13 | 3 | 2-3 (second pair) | 1.8% |
| 11 | 5 | 4-5 (third pair) | 2.3% |
| 9, 7, 5, 3, 1 | 7, 9, 11, 13, 15 | 6-7 .. 14-15 | ~0.2% |
| even | even | no partial block at top edge | ~0.2% |

So the failures are concentrated when the partial block lies in the **first
6 rows (first three 2-row pairs) of a 16-row band**, and fall to ~0.2% in
the lower 10 rows of the band. The 16-row unit is not the 32-px tile: it is
the hardware's 16-row granularity, seen in the docs in three places:

- the **PBE's 16-row strips** (the transfer form writes 64 x 16 strips, and
  the render form's PBE writes 16-row strips; `sgx544-a31.md` "The PBE
  writes" / V2: "the first 64 x 16 strip");
- region header coordinates and region clip ymax in 16-px rows;
- the SGX545 TE screen/MTILE2 y fields in 16-px units (`STATE.md`).

The shape of the data (sharp top-of-band bias, intermittent, all covered
pixels of a partial 4 x 2 block lost together) points at a **race between a
16-row PBE strip write and the late pixel task output of a partially covered
4 x 2 block**: the PBE starts writing the strip at its top rows before the
partial block's pixel task has delivered its output, so the first few rows
of the strip keep the background/clear colour; later rows in the strip are
written after the output arrives. The next section ranks this and the other
candidates.

## 2. Ranked candidate causes

### H1 (most likely). PBE 16-row strip / end-of-tile race against partial-block pixel tasks

Evidence:

- The 16-row band bias (section 1.4) matches the PBE strip height, not the
  32-px tile or the 128-px macrotile.
- Intermittent, different 4 x 2 blocks each run; same case passes on rerun.
- Only partially covered blocks are lost; fully covered blocks never are.
- All covered pixels of the block are lost and keep the clear colour: the
  draw's pixel task output never reached the tile buffer for that block, or
  the background/clear won the write.
- Our frame's clear is the **3D background object** (`sgx544_bg_block` with
  `sgx544_clear_program`, `f->load == false` when `colour_cleared`), whereas
  the stock DDK's clear is a **TA stream object** (the frame's first object,
  block header `0xd4c3`, with its own PDS/clear program and the region clip
  group; `sgx544-a31.md` round 34 "The clear is the stream's first object").
  Our per-tile object order is background clear/load then the stream's draw;
  the DDK's is background load then clear stream object then draws. A timing
  difference between the background clear and the draw's partial-block task
  is plausible.
- Our end-of-tile task and pixel-event program match the working forms in
  function (`sgx544_pixel_event`, `sgx544_eot_task`), but not byte for byte
  with the DDK's clear program: our EOT task's `r0` is `0x00010000` (channel
  order 0) against the DDK render's `0x00310000`; our clear program is
  `limm o0, #argb; nop [end]` (no `skipinv` on the limm, separate `nop
  [end]`), while the stock clear ends on its output instruction; our
  pixel-event program orders the end-of-render path before the in0 path and
  its direct EOT DOUTU takes src2 field 32. The doc already ruled out the
  *draw* program ending on a separate `nop [end]` (round 44: ending on the
  output instruction changed nothing), so the clear/background ordering and
  the PE/EOT timing are the open parts.

What would confirm H1: failures concentrate in the first ~6 rows of every
16-row memory band, disappear when the partial block becomes full (quad
1.01), follow memory rows rather than the viewport when `vp` height is not a
multiple of 16, and are sensitive to replacing the background clear with a
background load (`twopass` + `fbo`) or to a delayed/stock end-of-tile path.

### H2. Partial instance mask / pixel task set-up (PDS primary)

Evidence:

- The lost unit is exactly the two-quad 4 x 2 block; the covered lanes of
  that block never write `o0`, so the clear colour remains. That is what a
  zero/stale instance mask for the block looks like.
- `sgx544_pds_doutu()` builds the pixel primary/secondary DOUTU with select
  3 = 1 (`0x070001a5`), while the stock working copy's primary DOUTU is
  `0x07000185` (selects `0,0,3,0`; `sgx544-a31.md` line 2834 and 2892). Our
  TA DOUTUs use `0x070001a5` (correct for the TA), but the pixel primary's
  select 3 is a field we copied from the TA form. The words.h comment says
  `(0,0,3,1)` delivers for a secondary or primary; the stock primary's word
  differs.
- The draw's pixel control word and DOUTU word 1 vary with the program kind
  (untextured `0x2`, iterated `0x6`, sampled `0xa`). The glitch occurs with
  both untextured (slope=2 probe, constant-colour shaders) and textured dEQP
  cases (C21), so it is probably not one program kind; a `vary` probe checks
  the iterated primary separately.
- Already ruled out by the doc: the draw program's ending (`nop [end]` vs
  ending on the output instruction, round 44) and the PDS secondary's DOUTU
  word form (round 33-34).

What would confirm H2: the `SGX544_DOUTU_SEL3_STOCK=1` switch (or a later
textured-primary variant) removes or changes the rate; a varying-primary
probe behaves differently from the untextured one.

### H3. Background clear vs draw object interaction

Evidence:

- See H1: our clear is the 3D background object; the DDK's is a TA stream
  clear object. If the background clear's pixel task and the stream draw's
  partial-block task can commit in the wrong order for a block, the covered
  pixels revert to clear colour. Full blocks are not lost because their
  output arrives early/always overwrites correctly; partial blocks are the
  slow path.
- The background clear program `limm o0, #argb; nop [end]` has no `skipinv`
  on the output and writes `o0` for all lanes; the draw uses compiled
  programs with `skipinv`.

What would confirm H3: with `twopass` + `fbo` (the draw frame has no colour
clear, so the background is the **load** program instead of the clear
program) the glitch rate changes or vanishes; a clear-only `nodraw` frame is
always exact (already known from the doc).

### H4. End-of-tile / pixel-event program and EOT emit timing

Evidence:

- The end-of-tile task is started by the pixel-event program per tile; if
  the ISP's end-of-tile event can be answered before all partial-block pixel
  tasks have finished, the PBE writes a tile with clear-coloured holes.
- Our PE program is logically equivalent to the stock working clear's paths
  but not byte-identical (path order; our first-path DOUTU takes src2 field
  32; our in0 path's test/conditional-move sequence; the working render's
  EOT task `r0` channel/layout word). The doc's V1-V4 found the PBE is
  sensitive to the PE's path structure (core 0's b18 needed the in0 path's
  conditional move).
- A probe here needs a driver-side variant (stock PE raw words or a
  delayed/simplified EOT), not just the GL probe; the GL probes first
  establish whether the loss is timing (H1/H3) or per-block mask (H2).

### H5. Missing TA region clip group (0x80) / visible bit / scissor

Evidence:

- Our TA state block (`sgx544_ta_block`, header `0xdf43`) has no region clip
  group; the stock clear block (`0xd4c3`) has it, and the DDK emits
  pass-type-3 reset/set objects for a partial viewport (`STATE.md` "Scissor
  and partial viewports"). The region clip is sticky and its y fields are in
  16-px rows, the same granularity as the glitch.
- Counter-evidence: region clip limits which tiles the TA bins into, so a
  wrong clip would drop whole tiles/bands, not 4 pixels inside a drawn tile;
  and draws at many targets work without the group. Our 544 draw path also
  ignores `ctx->scissor` entirely (`sgx_draw544.c` never reads it; only the
  530 path's `build_clip` uses it).

What would confirm H5: `scissor` on/off changes the result (today expected
identical because 544 ignores scissor), or a driver variant that sends the
region clip group / pass-type-3 objects changes the rate.

### H6. Viewport transform / rounding / guard band / clip

Evidence against: the viewport transform values are exact integers in float
(`vx+64`, `192-vy`, `±64`), the TA applies them exactly, and ±1.01 moves the
edge without changing the integer part of the transform. The 16-row bias is
not a rounding pattern (it is the top 6 rows of each 16-row band). Still,
probe `quad=1.001`, `vp` height not a multiple of 16, and `tri=one` to rule
out an edge/sample rule or a clip-plane degeneracy.

### H7. Region header last flags / TE-MTE tile masks

Evidence against: the loss is 4 pixels inside a tile whose other pixels are
drawn; last-tile flags, region-bound marks and tile masks operate on whole
tiles. The doc confirmed the region array layout and marks at 64..2048. Low
priority; the `target=512` macrotile-boundary probe checks it cheaply.

### H8. Two-core / TA split

Already largely ruled out: the triage says the glitch happens on one core
too, and 256 x 256 renders use the two-core TA. Run the main sweep once on
the one-core setup to confirm.

## 3. Tablet probes

Binary: `sgx_tri544` with the new `glitch` mode (same armhf musl build as
before). Deploy the rebuilt armhf libs to `/opt/m544/lib` (the only driver
change is the `SGX544_DOUTU_SEL3_STOCK` switch) and run with
`LD_LIBRARY_PATH=/opt/m544/lib`.

`glitch` options:

- `pbuf` (default): 256 x 256 EGL pbuffer, the dEQP orientation (GL top row
  = memory row `target-1-(vpy+vh-1)`); `fbo`: 256 x 256 RGBA texture FBO
  (positive y scale; GL top row = memory row `vpy+vh-1`).
- `vp=WxH` viewport size (default 128 x 128), `vpx=X`, `vpy=Y` or
  `vpy=LO,HI[,STEP]` sweep, `target=N` target side.
- `quad=S` vertex clip coordinates ±S (default 1.0); `tri=two` (dEQP's two
  triangles, default) or `tri=one` (the clear-style triangle
  `(-S,-S),(3S,-S),(-S,3S)`, whose edges are at the viewport's left and
  bottom, not top/right).
- `runs=N` frames per `vpy` (default 1); `twopass` clears and reads back a
  frame before the draw frame (the draw frame then has no colour clear, so
  an FBO target's background is the load program); `nodraw` clear-only;
  `scissor` enables GL scissor over the viewport; `vary` draws with a
  varying (iterated primary) instead of the constant-colour program;
  `quiet` prints only the per-`vpy` summary.
- Output: one line per failing run with the first 8 missing pixels as
  `(gx,gy,mem_y)`, and one line per `vpy`:
  `vpy=Y: runs= fail= missing= max= extra= wrong= top= bottom= other= mod16: R:N ...`.
  `top` counts missing on GL row `vh-1` (dEQP's row 127), `bottom` on GL row
  0, `other` elsewhere; `mod16` is the missing pixels' memory-row residues.
  Exit 0 iff no run failed.

Run counts below are chosen to beat the intermittency: 50 runs per residue
for the residue sweep (~1600 frames), 100 runs for the single-position
comparisons. Each frame waits for readback; run long sweeps in the
background.

### P0. Sanity

```
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 runs=20
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 nodraw runs=20
```
Expected: `nodraw` `wrong=0` every run; the draw loses pixels in some runs.
If `nodraw` is not exact, the background clear path itself is broken.

### P1. The residue sweep (the dEQP signature)

```
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=0,31,1 runs=50 quiet
```
Expected under H1: failures only at odd `vpy`, concentrated at `vpy mod 16
= 15, 13, 11` (memory row `y_t mod 16 = 1, 3, 5`), `top` only, `bottom=0`,
`missing` multiples of 4, ~9.5% / ~2% / ~2% and ~0.2% elsewhere. If all odd
residues fail equally, H1's strip bias is wrong; if even `vpy` fails too,
re-examine the orientation.

Repeat with `vpx=37` to rule out an x-dependent pattern.

### P2. Full sweep and macrotile boundary

```
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=0,128,1 runs=10 quiet
```
Expected: the 16-row pattern repeats every 16 through the whole 0..128
range, with no special behaviour at `vpy=0` (y_t=128, macrotile boundary)
or at 32-px tile boundaries; any change at `vpy=0` points at the macrotile
boundary.

### P3. Vertex extent (partial block vs exact edge)

```
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 quad=1.0 runs=100 quiet
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 quad=1.001 runs=100 quiet
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 quad=1.01 runs=100 quiet
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 quad=1.5 runs=100 quiet
```
Expected under H1/H2: `1.0` loses pixels; `1.001` and `1.01` have
`missing=0` inside the viewport (the straddling block becomes fully covered
and the partial block moves outside; the probe's expected region grows with
`quad`, so it also checks the outside partial block — watch whether it
loses pixels there). If `1.001` still loses, the trigger is the exact grid
line/sample rule (H6), not partial coverage.

### P4. Target type and background (clear vs load)

Note the memory-row orientation differs for `fbo`: its top memory row is
`vpy + 127`, so the memory-row residue 1, 3, 5 corresponds to `vpy mod 16 =
2, 4, 6` (and the partial block needs even `vpy`). Run the matching
positions.

```
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 runs=100 quiet
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 twopass runs=100 quiet
./sgx_tri544 glitch fbo  vp=128x128 vpx=0 vpy=2  runs=100 quiet
./sgx_tri544 glitch fbo  vp=128x128 vpx=0 vpy=2  twopass runs=100 quiet
```
Expected: if H3 (background clear vs draw ordering) is right, `fbo
twopass` (background is the load program) differs from `fbo` and from the
pbuffer runs. If all four have the same rate, the background clear is not
the cause and the loss is in the draw/ISP/PBE path. A pbuf `twopass` run is
also useful: for a pbuffer target `f->load` may be false, so the draw frame
clears to argb 0; missing pixels there would be black rather than `#204080`
(a diagnostic of whether the background clear runs in the draw frame).

### P5. Primary kind (untextured vs iterated varying)

```
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 vary runs=100 quiet
./sgx_tri544 glitch fbo  vp=128x128 vpx=0 vpy=2  vary runs=100 quiet
```
Expected: if the rate matches the untextured runs, the PDS primary's
iteration is not the cause; if untextured only, H2's primary set-up is
strongly implicated.

### P6. The primary DOUTU select 3 switch

```
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 runs=100 quiet
SGX544_DOUTU_SEL3_STOCK=1 ./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 runs=100 quiet
SGX544_DOUTU_SEL3_STOCK=1 ./sgx_tri544 glitch fbo vp=128x128 vpx=0 vpy=2 runs=100 quiet
```
Expected: if H2 is right and select 3 matters, the env run drops to
`missing=0` (and the fix is `sgx544_pds_doutu` using select 3 = 0 for the
pixel primary/secondary); if the rate is unchanged, the DOUTU select is
not the cause. Also run the env switch with `vary` to cover the iterated
primary.

### P7. Triangle shape and edge location

```
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 tri=one runs=100 quiet
```
`tri=one` has edges at the viewport's left and bottom and a diagonal; it
has no edge at the top/right. Expected: `top=0`; if losses move to the
bottom row (`bottom>0`) or to left/diagonal blocks (`other>0`), the same
partial-block loss follows the edge wherever it is; if `missing=0`
everywhere, the top-edge triangle shape matters (compare with P3's
`quad=1.5`).

### P8. Viewport height not a multiple of 16 (memory band vs viewport)

For `vp=128x120` on a 256 target, GL top row is `vpy+119`, memory row is
`255-(vpy+119) = 136-vpy`. The memory residue `136-vpy mod 16` is 1, 3, 5
at `vpy mod 16 = 7, 5, 3`; the viewport-relative top row is always 119.

```
./sgx_tri544 glitch pbuf vp=128x120 vpx=0 vpy=0,31,1 runs=50 quiet
```
Expected under H1: failures concentrate at `vpy mod 16 = 3, 5, 7` (the
memory-row residue) and the `mod16:` column shows memory rows 1, 3, 5. If
instead they concentrate at `vpy mod 16 = 11, 13, 15` (the viewport offset
pattern), the 16-row unit is tied to the viewport transform, not to memory
rows.

### P9. Scissor on/off

```
./sgx_tri544 glitch pbuf vp=128x128 vpx=0 vpy=15 scissor runs=50 quiet
```
Expected: identical to the non-scissor control, because `sgx_draw544.c`
never reads `ctx->scissor` and sends no region clip/visible-bit objects.
If it differs, the scissor/region-clip path (H5) is involved.

### P10. Target sizes and macrotiles

```
./sgx_tri544 glitch pbuf target=128 vp=64x64 vpx=0 vpy=0,31,1 runs=50 quiet
./sgx_tri544 glitch pbuf target=512 vp=128x128 vpx=0 vpy=113,143,1 runs=20 quiet
./sgx_tri544 glitch pbuf target=512 vp=128x128 vpx=0 vpy=15 runs=50 quiet
```
For target 512 the macrotiles are 256 x 256 px; the viewport top memory row
is `512-(vpy+128) = 384-vpy`, so `vpy=128` puts it on the macrotile
boundary at 256. Expected under H1/H2: the 16-row bias persists at both
target sizes and does not change at the macrotile boundary; a change there
points at H7/H5.

### P11. The 64 x 64 viewport (random-shader case)

```
./sgx_tri544 glitch pbuf vp=64x64 vpx=0 vpy=0,31,1 runs=50 quiet
./sgx_tri544 glitch pbuf vp=64x64 vpx=0 vpy=0,192,1 runs=10 quiet
```
Expected: no y bias (matching dEQP's random-shader tests, which use a
64 x 64 viewport and show no residue pattern). If the bias is present, the
difference is elsewhere (shader/geometry), not the viewport size.

### P12. One core

Repeat P1, P3 and P6 on the one-core setup (the coordinator's single-core
module/configuration). Expected: the same result (the triage says the
glitch happens on one core too).

## 4. What a fix would look like

No clear deterministic bug was found on the PC side; the branch carries the
probe and the DOUTU select switch only. Depending on the probes:

- If P6 (`SGX544_DOUTU_SEL3_STOCK=1`) removes it: change
  `sgx544_pds_doutu` to use `SGX544_PDS_DOUTU_SEL3_VAL_STOCK` for the pixel
  primary/secondary (keeping `ta_movs` at 1), update
  `sgx_frame544_test.c`'s expected `0x070001a5` to `0x07000185`, and re-run
  the native tests.
- If P4 (`twopass`/load background) or the clear-object difference is
  responsible: move the clear into the TA stream as the frame's first
  object (the stock form: state block header `0xd4c3`, ISPA/ISPB/PDS/region
  clip, clear program ending on its output instruction), leaving the 3D
  background block as the load object only. That is the larger change and
  needs the clear object's PDS/ISP words from the stock capture.
- If the probes point at the PE/EOT timing: compare our `sgx544_pixel_event`
  and `sgx544_eot_task` words with the stock clear's raw program and task
  (the doc's `--pe-raw` capture) and try the stock's path order/fields, or
  an explicit delay between the pixel task and the end-of-tile emit, to
  confirm the race before changing the frame builder.

## 5. Tablet results and candidate fixes (2026-12-17)

The probes were run on the tablet; the raw outputs are in
`/tmp/claude-1000/s/777423564925/scratchpad/glitch/`. What they changed:

- `vpx=0` is almost clean (0/1600 frames), while `vpx=37` fails 551/1600 at
  every odd `vpy`. The 16-row band bias does not reproduce.
- The lost pixels are an aligned 8-wide x 4-tall block at a quad edge: on the
  top edge, 8 contiguous top-row pixels with x aligned to 8; on a side edge,
  1 column x 4 rows aligned to 4 rows. They keep the clear colour.
- The failure rate depends on `vpx`: 0 -> 0/100, 1 -> 1, 4 -> 2, 32 -> 65,
  37 -> 90, 64 -> 84, 100 -> 79, 127 -> 54, 128 -> 7. Crossing the 128-px
  macrotile boundary in x is the trigger (vpx=0 and vpx=128 do not cross).
- `quad=1.0` and `1.001` fail (90, 86 of 100); `1.01` and `1.5` fail 0/100:
  the block must be partially covered.
- `twopass` (clear in its own render, draw frame loads the cleared target)
  fails 0/100 on both pbuf and fbo; the single-frame clear+draw fails 90/100.
  So the 3D background clear object in the same frame as the draw is needed.
- `SGX544_DOUTU_SEL3_STOCK=1` changes nothing (H2 is out).
- One core (module p45 with `probe_xfer_regs=0x4000,0`) fails 100/100 at
  `vpx=37 vpy=5`, top edge only; two cores add the side-edge losses and make
  it intermittent.

The likely mechanism is how the background object and a partially covered
8x4 block of the draw resolve in the ISP/HSR: the background clear object
leaves the block's draw pixels at the background colour. The stock frame
puts the clear in the TA stream as an object (and the background object is
the load object only); our driver uses the 3D background object as the clear.

### Candidate fixes behind environment switches

All are read at run time by the driver; the default path is unchanged.

- `SGX544_CLEAR_STREAM=1`: adds a clear draw as the TA stream's first object
  (fixed USSE2 vertex task `sgx544_clear_vertex_task`, clip-space triangle
  over the whole target, the clear pixel program, full-target viewport).
  The background block stays as it is.
- `SGX544_CLEAR_STREAM=1 SGX544_BG_NOP=1`: as above, and the background
  pixel task is the nop task (the stream clear object is the only colour
  write).
- `SGX544_CLEAR_END=1`: the clear pixel program ends on its output
  instruction (`limm r0 [skipinv]; or o0, r0, #0 [skipinv end_guess]`)
  instead of a separate `nop [end]`, matching the stock clear's ending.
- `SGX544_BG_ITER=1`: the background clear's primary iterates the pixel
  position (DOUTU word 1 = 6, DOUTI) as the background load's does, instead
  of the untextured DOUTU alone.
- `SGX544_BG_B17=1`: the background pixel control word gets bit 17 (the
  secondary-program flag the load path sets).
- `SGX544_BG_STOCK_BLOCK=1`: background block words 17 and 22 = 0x3f80 and
  word 19 = 1.0f, as the stock render's background block has them
  (STATE.md "Background object block"); the transfer block we copied leaves
  them 0.
- `SGX544_TA_CLIP=1`: the TA state block gains the region clip group (header
  0xdfc3, 20 words) over the whole target, as the stock clear/draw block
  carries it (header 0xd4c3 / 0xdfc3).
- `SGX544_BG_DEPTH=<f>`: overrides the render's background depth (default
  1.0) to test HSR depth resolution; the probe's draw z is 0.5 by default
  and `zwin=<f>` in the glitch probe changes it.
- `SGX544_DRAW_ISPA=<hex>`: overrides the draw's ISP A word (pass type,
  depth compare/write).

The probe binary now also takes `zwin=F` (window depth of the quad, default
0.5). Builds: the armhf libs are in
`/home/andrew/Programming/Projects/nextway-f9x/src/powervr_sgx-combined/build/m544-cmb/armhf-install/usr/lib`;
the binary is
`/home/andrew/Programming/Projects/nextway-f9x/src/powervr_sgx-glitch/build/m544-cmb/sgx_tri544`
(also `.../powervr_sgx-combined/build/m544-cmb/sgx_tri544`).

### Commands (g.sh is the coordinator's tablet wrapper)

Two-core baseline (expect ~90/100 fail) and controls:

```
sh g.sh C0   "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet"
sh g.sh C0x0 "pbuf vp=128x128 vpx=0  vpy=5 runs=100 quiet"
sh g.sh C0tp "pbuf vp=128x128 vpx=37 vpy=5 twopass runs=100 quiet"
sh g.sh C0fbo "fbo vp=128x128 vpx=37 vpy=4 runs=100 quiet"
```

One-core baseline (expect 100/100 top-edge only):

```
sh g.sh C1 "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "" /root/powervr_sgx-p45.ko "probe_xfer_regs=0x4000,0"
```

Candidate A/B (each two-core; run the one-core form too if a switch moves
the rate):

```
sh g.sh A1  "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_CLEAR_STREAM=1"
sh g.sh A2  "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_CLEAR_STREAM=1 SGX544_BG_NOP=1"
sh g.sh A3  "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_CLEAR_END=1"
sh g.sh A4  "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_BG_ITER=1"
sh g.sh A5  "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_BG_B17=1"
sh g.sh A6  "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_BG_STOCK_BLOCK=1"
sh g.sh A7  "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_TA_CLIP=1"
sh g.sh A8  "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_BG_DEPTH=0.0"
sh g.sh A9  "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_BG_DEPTH=0.5"
sh g.sh A10 "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_BG_DEPTH=0.75"
sh g.sh A11 "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_DRAW_ISPA=03d00200"
sh g.sh A12 "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_DRAW_ISPA=01c00200"
sh g.sh A13 "pbuf vp=128x128 vpx=37 vpy=5 runs=100 quiet" "SGX544_DRAW_ISPA=00d00200"
sh g.sh A14 "pbuf vp=128x128 vpx=37 vpy=5 zwin=0.0 runs=100 quiet"
sh g.sh A15 "pbuf vp=128x128 vpx=37 vpy=5 zwin=1.0 runs=100 quiet"
```

Expected outcomes:

- A1/A2 (or A3/A4/A5/A6) dropping to 0/100: the 3D background clear
  object's interaction with the draw is the cause. The fix is the switch
  that works: clear in the TA stream, background nop, the clear program's
  ending, the background primary's form, or the stock background block
  words. If A1 alone works, move the clear into the TA stream; if only A2
  works, the background object must also stop writing.
- A7 (region clip) dropping to 0/100: the TA state block's missing region
  clip group (stock header 0xd4c3/0xdfc3) is the cause; make the 20-word
  clip block the default.
- A8-A10 changing the rate (A8, nearer background, likely worse): HSR depth
  resolution between background and draw is involved; the fix is the
  background depth/compare or the draw's depth state.
- A11-A13 changing the rate: pass type or depth compare/write affects the
  partial-block resolution.
- A14/A15 changing the rate: the draw's z relative to the background depth
  matters.
- All unchanged: the background clear object's pixel task/primary form is
  not the trigger; next probe the stock clear object as a TA stream object
  with its own 12-word block (header 0xd4c3, region clip, MTE 0x40, output
  select 0x00081800, screen-space `clear_vs` vertices) and dump the TA's
  binned object for the failing frame to compare its vertex/coverage state
  with the stock one.
