<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright © 2026 Andrew Haines -->

# SGX544 speed survey: what limits glmark2, and what to measure

A31 tablet (SGX544MP2, two cores, 4x Cortex-A7, 2048x1536 panel), our open
stack on a31-cmb3 b45b593f (module `powervr_sgx-cmb4.ko`). PC-only work:
code and docs read, no tablet run. **Confirmed** marks what the code or a
logged run shows; **hypothesis** marks a reading that the runs in §7 settle.
File:line references are to branch a31-prof, which is a31-cmb3 plus the
job-timing ring (§3) and the commits listed in §8.

Starting numbers (2026-12-17, no resets):

| run | effect2d | pulsar | build | texture | score |
|---|---|---|---|---|---|
| glmark2-es2-wayland under Weston 14 | 53-60 FPS | 21 | 19 | 40 | 31-36 |
| glmark2-es2-drm `--off-screen`, 800x600 | 31 | 23 | | | 26 |
| sgx_quad544, 800x600, N one-quad draws | 128: 160 ms, 1000: 1.15 s, 4096: 4.7 s a frame (about 1.14 ms a draw); one draw of 4096 quads: 32-59 ms | | | | |

## 1. The GPU clock

**Confirmed (code and DT).**

- The driver never sets a rate. It takes the bus clocks `hyd`, `core`,
  `sys` and `mem` (`drm/powervr_sgx/pvrsgx_of.c:148`), enables them with
  `clk_bulk_prepare_enable()` at each power-up (`pvrsgx_of.c:121`) and logs
  the core clock's rate at probe (`pvrsgx_of.c:308`, index
  `SUN6I_GPU_CLK_CORE`, `pvrsgx_of.c:261`).
- The rates come from the device tree's `assigned-clocks`
  (`linux/dts/sun6i-a31-nextway-f9x.dts:155-171` in the board repository):
  PLL9 300 MHz and gpu-core 300 MHz under it; PLL-GPU (PLL8) 330 MHz with
  gpu-memory and gpu-hyd under it. Without that block all three run from
  PLL-GPU at 297 MHz.
- The tablet's logs agree: `SGX544 bring-up with the microkernel, 300 MHz`
  (`research/runs-2026-12-17/gm-dcu/g1-dmesg.txt`).
- The microkernel is told 300 MHz (`pvrsgx_core.c:482`), only for its
  1 kHz timer (`pvrsgx_fw.c:99`, `:1212`).
- **No DVFS.** No devfreq, no OPP table, no `clk_set_rate()` anywhere in the
  driver, and the board's kernel has no devfreq governor for the GPU. The
  original driver's DVFS hooks were stubs too (`research/sgx-km-source.md`,
  "The sunxi platform glue").
- The rail is DCDC2, fixed at 1.2 V and always on
  (`sun6i-a31-nextway-f9x.dts`, `&reg_dcdc2`).

**What the original Android setup runs** (our docs only):

- `research/sgx-km-source.md` ("The sunxi platform glue"): core from PLL9
  at `SYS_SGX_CORE_CLOCK_SPEED` 300 MHz, mem and hyd from PLL8 at
  `SYS_SGX_HYD_CLOCK_SPEED` 330 MHz, 300 MHz reported to its microkernel.
- `docs/porting/cores/sgx544-a31.md:6954-6966` (round 41, read under the
  stock OS): PLL9 300 MHz for the core; PLL8 at **336 MHz** (N 14, M 1) for
  memory and hyd. So the stock memory clock is 1.8% above ours. AHB1 is
  200 MHz under the stock OS and **50 MHz** in ours (CCU 0x054), which only
  slows the host's register reads and writes.
- `sgx544-a31.md:2241` ("The GPU clocks"): with the DT block the CCU words
  match a working system's exactly.

So the core runs at the stock clock, and the clocks are not a speed
problem. Two small differences remain: the memory clock (+1.8% at 336 MHz)
and AHB1 (x4). The AHB1 difference counts here because the TA is driven by
the host's register accesses and polls (§2, §3).

**Tablet readout:** `prof-clk.sh` (§7, run q): the clock tree's
`clk_summary` and each GPU clock's `clk_rate`, enable and prepare counts and
parent; cpufreq; the GPU's runtime-PM state; and the driver's
`pvrsgx_timer_cal`, read with the GPU idle. `SGX_CR_TIMER` counts at the
core clock / 16, so 18.75 MHz means 300 MHz (`sgx544-a31.md`, "The GPU timer
and the perf block").

## 2. How a frame runs today

**Confirmed (code).** For one SGX544 render job:

1. **Submit** (`job_create`, `pvrsgx_job.c:1562`ff). The render becomes a
   *transfer* (`pvrsgx_transfer.c:518`), with a TA scene of at most
   `PVRSGX_SGX544_MAX_TA_KICKS` = 4 kicks (`pvrsgx_transfer.h:41`). Mesa
   sends two: the draws, then the terminate frame (`sgx_frame544.c`,
   `sgx544_frame_ta()`). `pvrsgx_ta_job_init()` (`pvrsgx_ta.c:606`)
   **allocates and maps new kernel objects for every job**: the TA state page,
   the tail pointers (up to 128 x 128 x 16 B a core for a 2048x1536 target,
   `pvrsgx_ta.c:661`), the scene areas, and a copy of the background block.
2. **One job on the GPU at a time.** The drm_sched scheduler has
   `credit_limit = 1` (`pvrsgx_job.c:1134`). The next job's `run_job` is
   called only after the previous job's hardware fence has signalled.
3. **run_job** (`pvrsgx_job.c:706`): the import cache flush before the job
   (`:745`), the SLC and PDS cache invalidates (`:748`, `pvrsgx_cache_invalidate()`,
   `:86`), directory list 0, then the **TA pass, done by the CPU**
   (`pvrsgx_ta_setup()`, `pvrsgx_ta.c:2235`, called at `pvrsgx_job.c:797`).
   That pass writes the TA's registers and **sleep-polls** for each step:
   `scene_begin` (the free-list load, `pvrsgx_ta.c:1448`), `scene_first_clear`
   (the DCU invalidate on every core and two clears, `:1650`, `:1703`), each
   kick and its finish (`:1896`), the stores (`:1935`, including the store
   after the closing kick, close_flush=1), and the hand-over to the 3D (`:2173`).
   About ten handshake waits per scene poll every 50 µs
   (`SGX544_TA_HANDSHAKE_POLL_US`, `:90`) and each kick's finish every 200 µs
   (`SGX544_TA_FINISH_POLL_US`, `:91`), through `read_poll_timeout()`
   (`:779`), which sleeps 13-50 or 51-200 µs between reads. There is no
   interrupt for the TA's events.
4. Then the 3D: the kernel's 3D set-up and one `PVRSGX_KCMD_RENDER_3D`
   command to the microkernel (`pvrsgx_job.c:850` stamps the kick).
5. **Completion.** The microkernel raises SW_EVENT; the hard IRQ
   (`pvrsgx_device.c:555`) wakes the thread when the oldest job is done
   (`:600`), and `pvrsgx_job_process_done()` (`pvrsgx_job.c:530`) writes the
   SLC back, flushes the imports a job wrote (`:605`) and signals. The tablet's
   image declares features 0x82, with no `DONE_SEQ`, so the done test is the
   CCB read pointer or the job's done word (`pvrsgx_job.c:465`); the 1-jiffy
   poll (10 ms at HZ=100, `:631`) is only a backstop. The interrupt does
   work: the 3D of a small job takes about 87 µs from kick to signal,
   ktime and the GPU timer agreeing (`sgx544-a31.md`, "The GPU timer and the
   perf block").

So a frame's GPU path is strictly serial:

    [run_job: flush, invalidate, CPU-driven TA, 3D set-up] -> [3D] -> [IRQ, done]
      -> [scheduler wakes] -> next job's run_job

With Weston, a client frame is at least two such jobs: the client's render
and Weston's composite. The composite can be skipped when Weston puts the
client's buffer on a plane. Both run back to back on the one pipeline.

### Imports on ARM: the whole buffer is synced, both ways

**Confirmed (code).** On this core imports use the DMA API
(`PVRSGX_FEATURE_IMPORT_DMA_SYNC`, `pvrsgx_core.c:407`). For an import that
Mesa lists, `range_flush()` (`pvrsgx_prime.c:126`) syncs **the whole
sg table**: `dma_sync_sgtable_for_device()` before the job and
`dma_sync_sgtable_for_cpu()` after a job that wrote it (`:139`, `:141`).
It ignores the damage rectangle Mesa sends (`sgx_powervr_sgx.c:1198`,
`cache_ranges()`). Weston's scanout buffers are dumb buffers from sun4i-drm
imported into the render node, so every composite job would maintain
2048 x 1536 x 4 = 12.6 MB of cache lines twice: once in `run_job`, before the
TA, and once in the completion path, before the fence signals. Both are on
the serial path. **Hypothesis:** 1-4 ms per composite on an A7. Run e shows
it: Weston's job's `run->TA` column and the gap after its completion.

## 3. Where the time goes: the job-timing ring

cmb3 did not have the ring. a31-prof carries the a31-gputime commits
(f44e63d0, fa790659, 13133f81, c496f3c7) and extends them (59aed12d):

- **The label fix.** The ring labelled every job "transfer": it read
  `job->type` at completion, after `pvrsgx_transfer_sgx544_render_init()`
  had turned the render into a transfer (`pvrsgx_transfer.c:518`). The type
  is now recorded at submit (`pvrsgx_gputime_job_created()`, hooked at
  `pvrsgx_job.c:1606`). The labels are `render` (a TA scene), `render3d` (a
  render with no TA kick), `transfer` and `null`.
- **Phases.** ktime at submit, at the push to the queue (`pvrsgx_job.c:1744`),
  at `run_job` (`:719`), around the TA pass (`:796-798`), at the kick and at
  completion. Also the client id, the tile grid and the TA kicks.
- **Fewer register reads.** `job_timing=1` reads `SGX_CR_TIMER` through
  bank 0 only, at the kick and at completion, as the interrupt path already
  does. `job_timing=2` adds the cores' banks and the perf block, the old
  behaviour. The ring holds 1024 jobs.

`debugfs/dri/N/pvrsgx_job_times`, one line per job:

    id kind client cores tiles_x tiles_y ta_kicks submit_ns queued_ns run_ns
    ta_start_ns ta_end_ns kick_ns end_ns ticks_bank0 ticks_core0 ticks_core1

From these, for one glmark2 scene (`jt-summary.awk` in the plan's directory):

| quantity | from |
|---|---|
| TA busy per frame | `ta_end - ta_start` (the CPU-driven pass: GPU work plus poll slack) |
| 3D busy per frame | `end - kick` (ktime), and `ticks_bank0 / 18.75 MHz` |
| host set-up per job (the fixed overhead) | `ta_start - run` (import flush, cache invalidate, directory) plus `kick - ta_end` (3D registers, CCB) |
| pipeline idle between jobs | next `run - end`: the completion path (SLC flush, import flush, signal) and the scheduler's wake-up |
| jobs per frame | jobs/s per client against glmark2's FPS; Weston and the client have different client ids, and Weston's jobs have the 64x48 tile grid |
| submit cost | `queued - submit` (TA object allocation and mapping, sync ops) |

The CPU side comes from two `/proc` snapshots 5 s apart (`prof-snap.sh`):
per-process utime+stime (glmark2, weston, `irq/NN-powervr_sgx`, the
kworkers that run `run_job` and the reap), `/proc/stat` per CPU, and
cpufreq residency. The window's ktime bounds come from `/proc/timer_list`,
so the ring and the snapshots cover the same 5 s. No `perf` is assumed;
`prof-clk.sh` reports whether it is installed (`command -v perf`). Mesa's
`SGX_DEBUG=stats` adds each process's own breakdown every 2 s: thread CPU,
flush, kick, slot wait, sync wait and render latency
(`sgx_context.c:143`).

## 4. The per-draw cost (about 1.14 ms a draw)

The draw-limit runs (`research/runs-2026-12-17/draws/`) are linear in the
number of draws: 128 draws 160 ms, 4096 draws 4.7 s. One draw of all 4096
quads takes 32-59 ms. The draws repeat the same state and differ only in
the index offset (`mesa/tests/sgx_quad544.c`, the `draws` loop). Since a31-draws
(656fe94c) all of a frame's draws go into one render, so this is per draw
**within one TA scene**, not per job. It is also not a ring copy that grows
with the frame, which would be quadratic.

Where it can go, and which reading of run q tells them apart:

| candidate | where | run q shows it as |
|---|---|---|
| Mesa CPU per draw: state build, constant fill, program lookup, vertex/index staging (`sgx_draw.c`, `sgx_draw_vbo_impl`; `sgx_frame544_rec.c:1338` on a31-draws, `sgxws_544_draw`: `s544_draw_bytes`, `s544_room`, `s544_place_draw`, the vertex and index copies at `:1490-1497` there) | client CPU | `user` time near the frame time, `TA` small in the ring, `thread CPU` in the stats line |
| the vertex cache missing on every draw (each draw has its own index range) | client CPU | `vertex cache N misses` per draw; the `novcache` variant no slower |
| the TA's per-draw work: a state update (the PDS state program and its block DMA) and a vertex task launch per draw (`sgx544_frame_ta()`, `sgx_frame544.c`) | GPU, inside the TA pass | the ring's `TA` near the frame time with low client CPU (the kworker running `run_job` sleeps in the polls) |
| the 3D's per-draw state: each draw is its own object with its own pixel state in every tile it touches | GPU 3D | the ring's `3D` near the frame time |

**Hypothesis**, from the numbers: 1.14 ms is about 340,000 GPU clocks a
draw. That is far too much for one state update and two triangles on the
GPU, unless something per draw waits on memory or the TA restarts. On the
CPU it is about a million A7 cycles, which fits work done per draw over a
large buffer: a copy or fetch from write-combined (uncached) memory, a
fingerprint, or a large per-draw structure. Run q settles which side it is
on.

## 5. The "texture heap is full" warning

**Confirmed (code).** It is printed once a process by `texture_heap_full()`
(`mesa/src/gallium/winsys/sgx/drm/sgx_frame.c:124`), from `sgxws_bo_alloc()`.
On the SGX544, `sample_texture_heap_only` is off
(`mesa/src/sgx/common/sgx_core.c:110`ff sets none, so it is false), and the
render-target branch went straight to the general heap. It still printed
the warning, the first time any render target was made (Weston's and
glmark2's first window buffer). **The texture heap was never full.** Nothing
is evicted, copied or slowed: the target is an ordinary general-heap buffer,
and this core may sample from any heap, so it costs nothing.

If a texture ever finds the texture heap (0xf0000000 to 4 GiB, 256 MiB)
really full, it goes to the general heap too. That is no slower on this core
either. Commit 1f77d550 prints the warning only after the texture heap has
refused a buffer (`sgx_frame.c:158-180`); it needs a Mesa rebuild to reach
the tablet.

## 6. Ranked speed work

Gains are for glmark2 under Weston unless stated. Run numbers are §7's.

| # | work | expected gain | certainty, and what settles it |
|---|---|---|---|
| 1 | **The per-draw cost** (§4): find the 1.14 ms and remove it (CPU: cache or skip per-draw work; TA: skip identical state updates) | for scenes and apps with many draws, up to 10-100x on the draw part; pulsar (5 draws) about 5 ms a frame; little for effect2d (1 draw) | measured cost, unknown cause; run q |
| 2 | **Import syncs**: sync only the damage rows, or skip the CPU maintenance for exporters that map write-combined (`pvrsgx_prime.c:126`) | 1-4 ms a composited frame (hypothesis); helps every Weston frame | run e: Weston's `run->TA` and the gap after its jobs |
| 3 | **TA waits**: spin briefly before sleeping in `read_poll_timeout()` (or a TA-finish interrupt); the polls give 10+ sleeps a scene of 13-200 µs each | 0.3-1.5 ms a scene, two scenes a composited frame; 5-15% at 60 FPS, less in slower scenes | run e/p: `TA` against a few-draw TA's real length |
| 4 | **Reuse the per-job TA objects** (state page, tail pointers, areas, background copy: `pvrsgx_ta.c:606-700`) per context rather than allocating, mapping and reaping them for every job | submit CPU and reap kworker time; 0.2-1 ms a job (hypothesis) | the `submit->queue` column; kworker CPU in the snapshot |
| 5 | **Pipeline idle between jobs**: the completion path's import flush and SLC write-back before signalling, and the scheduler's work-queue wake-up | whatever the gap column shows; each 100 µs is 1-2% of a 2-job frame at 60 FPS | the gap median |
| 6 | **TA/3D overlap** (§6.1) | 0-10% for fill-bound scenes; up to the 3D's length per frame when the TA is long (if #1 is on the TA side, overlap hides some of it, but fixing #1 is better) | after 1-3, from the ring's TA and 3D busy |
| 7 | **CPU and bus clocks**: cpufreq governor (schedutil) during polled TA passes; AHB1 at 50 MHz against the stock 200 MHz | a few % of the host's register-heavy TA path | cpufreq residency in the snapshot; one run with the performance governor |
| 8 | Memory clock 330 -> 336 MHz as the stock OS has it | <2%, fill-bound scenes only | not worth a run yet |

Not limits: the GPU core clock (300 MHz, as stock), DVFS (none), the
texture heap (§5), and the completion interrupt (it works without
`DONE_SEQ`).

**Off-screen numbers are not comparable.** glmark2's `--off-screen` ends
each frame with `glFinish()` (its generic canvas's default frame end
off-screen; hypothesis from glmark2's source, to check). So CPU recording,
submit, TA, 3D and completion all add up: effect2d is 32 ms off-screen,
against 16.7-19 ms on screen, where Mesa's six frame slots
(`sgx_frame.c:1044`) let the client record frame N+1 while N renders.
Under Weston, effect2d at 53-60 FPS is at or near the panel's 60 Hz, so it
is probably display-bound. Pulsar (about 50 ms) and build (55 ms) are not.

### 6.1 Design note: TA of frame N+1 during the 3D of frame N

**Today (confirmed).**

- `credit_limit = 1` (`pvrsgx_job.c:1134`).
- The TA is driven inside `run_job` (`pvrsgx_job.c:797`), so a TA can never
  start while a 3D runs.
- One device parameter buffer is shared by every context
  (`pvrsgx_ta.c:8-11`, `:637`). Each scene reloads the whole free list at
  `scene_begin` (`:1448`), which assumes that no 3D still holds PB pages.
- The DPM state slot is fixed at 8 for every scene
  (`SGX544_TA_DPM_SLOT_RENDER_VAL`, `pvrsgx_ta.c:54`, written at `:1497`).
- The hand-over writes the 3D's free-list registers
  (`pvrsgx_ta_handover()`, `pvrsgx_ta.c:983`).

**What overlap needs:**

1. **Parameter buffer.** Two scenes live at once must not share pages. Either
   two PB halves used by scene parity (simple; each half needs the room the
   biggest scene needs, so the PB doubles or partial renders get likelier),
   or one PB whose free list the 3D returns pages to as the TA takes them, as
   the DDK runs it (`docs/UKERNEL.md:1279-1282`: "slot 1 exists so that the
   TA can bin a new scene while the 3D renders the other one"; the TA and 3D
   free-list loads stay per PB). Our scene_begin's full reload must then go.
2. **DPM slots.** Scene N in slot 0 for the 3D and N+1 in slot 1 for the TA
   (0x630 b0/b1/b2 and 0x62c/0x674, `docs/UKERNEL.md:1244-1290`), instead of
   the fixed slot 8 on this core. How the SGX544's slot numbers map to the
   545's is **unknown**; it needs a capture or a probe.
3. **Split the hand-over off the TA.** The hand-over loads the 3D's free-list
   registers (`pvrsgx_ta.c:983`, `:2173`). For N+1 it must wait until N's 3D
   is done, so it moves to the start of N+1's 3D. The same goes for
   `MASTER_CORE` (`pvrsgx_ta.c:2247`, written for non-per-core scenes),
   which must not change under a running 3D.
4. **Cache maintenance under a live 3D.** `run_job` invalidates the SLC and
   each core's PDS caches (`pvrsgx_job.c:86`), and the scene's first clear
   invalidates each core's DCU (`pvrsgx_ta.c:1650`). Under a running 3D
   these hit the 3D's caches. They must move to the 3D's start, or be split
   per unit (the 0x138 TA bits 0x27 against the 3D bits 0x4b,
   `docs/UKERNEL.md`). The DCU invalidate's done bit is already lost to the
   microkernel's event acknowledge (`docs/porting/glmark2-resets.md` §12.2),
   and a running 3D makes that race more likely.
5. **Directory lists.** The TA runs through list 0, which `run_job` loads
   with the job's directory. Weston and the client are different VMs. The
   3D of one and the TA of the other need different lists and
   per-requestor `BIF_BANK0` nibbles (`docs/UKERNEL.md:1140-1160`); no
   capture has two contexts live at once (unconfirmed there too).
6. **Scheduling and fences.** Two queues, as the upstream Rogue driver
   has: a TA queue (credit 1) and a 3D queue (credit 1). The 3D job depends
   on its own TA job's fence, and TA N+1 depends on its PB half or slot being
   free (3D N-1 done). Out-fences stay the 3D's. Implicit sync through
   `dma_resv` does not change. Alternatively, one scheduler with credit 2 and
   the TA stage run from a work item, but then two jobs' host polls race on
   `EVENT_STATUS`.
7. **Microkernel.** None is needed for the host-driven TA as such, but the
   host then writes TA registers and clears TA event bits while the
   microkernel runs a 3D and acknowledges events. The 545 overlap attempt
   (`docs/UKERNEL.md:1529`ff) hung on the queued 3D's kick and was parked.
   The clean form puts the TA's kicks in the microkernel (the DDK's design),
   which is the larger job.

**Expected gain.** It saves min(TA, 3D) per adjacent pair. Measured on the
SGX545 with the DDK's own overlap: +1.5% (Minecraft, GPU 96% busy,
`docs/UKERNEL.md` §11). For glmark2 here, under 10% unless run e/p show TA
passes comparable to the 3D. Fixing the TA's poll slack (#3) and the
per-draw cost (#1) shrinks the TA first and costs much less.

**Risk.** High. Concurrent host register traffic next to the microkernel
is what caused the last two reset bugs: the TPC store and the DCU done bit
(`glmark2-resets.md` §11-12). The SGX544's slot and BIF-list behaviour with
two live scenes is unknown. A wrong PB split corrupts the 3D silently. Do it
only after items 1-5, and behind a module parameter that defaults off.

### 6.2 For the emulator

Nothing here changes how the GPU behaves as `tools/ukernel/sgxsim.py`
(`install_hw_model`) models it. These findings concern the host and Mesa,
not new register behaviour. If overlap is taken up, the DPM slot registers
(0x630, 0x62c/0x674) and the per-unit invalidate bits are what the model
would need first.

## 7. Tablet plan (six GPU runs)

Scripts: `/tmp/claude-1000/s/777423564925/scratchpad/prof/` (`run.sh`, the
tablet helpers `t-*.sh` installed as `/root/prof-*.sh`, `analyze.sh`,
`cpu-diff.awk`, `jt-summary.awk`). Module
`out/powervr_sgx/powervr_sgx-prof.ko`, md5 `baa30f7e1a466f323c8a6afb57702dc3`
(59aed12d's kernel code, cmb4's defaults: `sgx544_ta_close_flush=1`,
`sgx544_ta_dcu_wait_cores=1`), with `job_timing=1`, the render microkernel,
and `SGX_DEBUG=stats`.

| run | what | answers |
|---|---|---|
| q | clocks (`prof-clk.sh`, timer calibration at idle), then sgx_quad544 on the a31-draws musl libs: 1000 draws x3 frames, 1000 single x100, 1000 draws without the vertex cache | §1; the per-draw cost: CPU (bash `time`, the stats line) against TA and 3D (the ring) |
| e | effect2d under Weston, 20 s, a 5 s window | composite jobs, import syncs, display bound or not |
| p | pulsar | 5 draws and blending: TA against 3D |
| b | build (use-vbo=true) | a vertex-heavy scene |
| t | texture (mipmap) | sampling-bound 3D |
| d | glmark2-es2-drm off-screen, effect2d | the serial path without Weston (glFinish) |

Plus `L` and `R` before and after: install the glibc Weston libs
(`out/weston-mesa-cmb3-81a4208e.tar.gz`) and put `/opt/weston`'s own Mesa back.

## 8. Commits on a31-prof

- f44e63d0, fa790659, 13133f81, c496f3c7: the a31-gputime timing ring and
  its doc, cherry-picked onto cmb3. The one conflict, in
  `pvrsgx_job_process_done()`, was resolved as a31-regtime resolved it (the
  sample before the SLC write-back).
- 59aed12d: the ring labelled by what was submitted, by phase, by level.
- 1f77d550: the texture-heap warning only when the heap refused a buffer.
