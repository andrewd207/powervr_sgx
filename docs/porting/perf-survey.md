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
    init_ns signal_ns

The last two (since a31-overlap bb321ab5) are when submit had made the job's
objects and when the completion path signalled its fence (0: not seen); see
ta-3d-overlap.md §9.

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

**Measured (2026-12-17, run q): it was the CPU, in the winsys's text
assembler.** On the tablet, 1000 draws took 1114 ms in the draw calls and
19 ms in `glFinish`. The process used 3.6 s of user time for three frames.
The ring's TA pass for the 1000-draw scene was 4.3 ms and its 3D 1.4 ms, so
the GPU's own per-draw cost is a few µs.

A native benchmark of the recorder on the fake backend of
`sgx_fprint_test.c` found it (72 µs a draw on the PC at -O2), and callgrind
named the cause:
- `sgxws_544_draw` builds each draw's TA state task with `sgx544_ta_state_task()`
  (`sgx_frame544.c`), a dozen `limm o<i>, #<word>` lines plus the task's
  first word and the emit.
- Each line went through `usse2()`, which calls `sgx2_isa_asm_line()`. That
  function checks every line by encoding it, disassembling it and parsing
  the result again (`misfit()`, `too_wide()`): about 130,000 host
  instructions a line.
- The per-frame clear, load and end-of-tile programs were assembled the same
  way at every flush. That cost about 8 ms a frame on the tablet, and is what
  made glmark2's client and Weston spend 80% and 40% of a CPU.

`SGX_DEBUG=nosubmit` is not a clean "no GPU" split: it also turns on the
fingerprints (`sgx_screen.c:776`), which hash and log every draw. It ran
about 10 times slower than a real submit. The draw calls against `glFinish`
(sgx_quad544 since 51960306) is the clean split.

**Fix (e452f40d):** constant lines are assembled once a process, and limm
lines once per form and register, with the immediate set in the parsed
instruction (`usse2_const()`, `usse2_limm()`). A new test holds 64 blocks
of state-task limms to the text assembler's words (`sgx_frame544_test.c`,
`test_limm_memo`). The recorder went from 72 to 2 µs a draw natively. On the
tablet, 1000 draws went from 1134 to 40 ms a frame, 128 draws from 165 to
11 ms, and the single 1000-quad draw from 21 to 9 ms (§9).

What remains per draw on the CPU is about 30 µs (1000 draws in 29.7 ms of
draw calls). Most of it is Gallium's `draw_one()` (`sgx_draw544.c:333`):
- two mallocs;
- a `util_format_unpack_rgba()` per attribute per vertex, from the buffer's
  mapping;
- the screen lock and `sgx_draw_begin_frame()`.

The scenes with many vertices (build, pulsar) still keep the client at
87% of a CPU (§9).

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

Gains are for glmark2 under Weston unless stated. The numbers are §9's,
measured after the recorder fix (e452f40d), which was item 1 of the first
ranking: the score went from 31 to 65.

| # | work | expected gain | evidence |
|---|---|---|---|
| 1 | **The TA pass: about 3 ms a scene whatever its size.** One draw (effect2d) takes 3.0 ms and 1000 draws 4.3 ms, so nearly all of it is fixed cost. That is the CPU-driven pass with sleeping polls (`pvrsgx_ta.c:779`, 50 and 200 µs sleeps, about a dozen waits a scene). Spin before sleeping, poll the whole scene in one place, or take the TA's events as an interrupt | in effect2d the TA is 42% of a pipeline that is 99% busy. Bringing it to 0.5 ms gives about 1.6x on GPU-bound scenes, and about 3 ms more on every Weston composite | measured: ring TA column, runs e/t/q |
| 2 | **Weston's composite: 16 ms of 3D for each 2048x1536 frame** (64x48 tiles), plus 3.3 ms of TA. Weston composites only about 20 times a second while the client renders 115 (effect2d), so the panel shows about 20 FPS. Options: render only the tiles in the damage or scissor, skip the background load where the composite covers the tile, or put the client on a plane (no composite) | up to 3x in what the screen shows; also frees 33% of the GPU for clients | measured: 64x48 jobs at 19.9/s, 3D 16.2 ms (ktime and timer agree) |
| 3 | **Gallium's per-vertex CPU** (`sgx_draw544.c:333` `draw_one`: mallocs, `util_format_unpack_rgba()` per attribute per vertex, a copy into the ring). Build and pulsar keep the client at 87% of a CPU | build 39 FPS and pulsar 76 are CPU-bound; a straight float copy, or zero copy, could give 1.5-2x there | measured: client CPU in runs b and p; about 30 µs per one-quad draw in run q |
| 4 | **TA/3D overlap** (§6.1) | now larger than first thought: effect2d is TA 42% and 3D 57% of busy time, so hiding the TA gives up to 1.7x. After item 1, much less | measured split; design risk unchanged |
| 5 | **Import syncs**: sync only the damage rows (`pvrsgx_prime.c:126`) | not measured on its own. Weston now uses 14% of a CPU at 20 composites/s (about 7 ms each) and its jobs' `run->TA` is 9-16 µs, so the sync before the job is small. The one after completion is in the gap, which is 61 µs median in effect2d | probably small now; a debugfs counter would settle it |
| 6 | **Pipeline idle between jobs** | effect2d: 61 µs median gap, pipeline 99% busy. Build, shading and pulsar: 1-5 ms gaps, from client CPU (item 3), not the kernel | measured |
| 7 | **Reuse the per-job TA objects** (`pvrsgx_ta.c:606`) | `submit->queue` is 170-400 µs a job, on the client's CPU | measured, small |
| 8 | **CPU and bus clocks**: AHB1 at 50 MHz against the stock 200 MHz; schedutil (all four CPUs stayed at 1008 MHz in the effect2d window) | a few % of item 1's register traffic | clocks read (§1) |
| 9 | Memory clock 330 -> 336 MHz as the stock OS has it | <2% | not worth a run |

Not limits: the GPU core clock (300 MHz, as stock), DVFS (none), the
texture heap (§5), and the completion interrupt (it works without
`DONE_SEQ`).

**Off-screen numbers are not comparable.** glmark2-es2-drm `--off-screen`
renders at the panel's size, not the `-s 800x600` window: its jobs have the
64x48 tile grid, 13.3 ms of 3D each. Its frames are also serial, so CPU
recording, TA, 3D and completion add up. It went from 32 to 49 FPS with the
fix. Under Weston the client is not held to the panel's 60 Hz: it renders
115 FPS in effect2d while Weston composites about 20 times a second (item 2).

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
- 5c4e3c8b: a31-cmb3 7aaa8e05 (the a31-draws merge) merged in.
- 51960306: sgx_quad544 times the draw calls and `glFinish` apart.
- e452f40d: the SGX544 task words without the text assembler per draw (§4).

## 9. Measured on the tablet (2026-12-17)

Two runs of §7's plan, as written in `run.sh` and `run2.sh`:
- **before:** module `powervr_sgx-prof.ko` with `job_timing=1`, the glibc
  Weston libs 54dcfe0c and the musl libs cba44067 (a31-cmb3 7aaa8e05);
- **after:** the same, with libgallium relinked with e452f40d's
  `sgx_frame544.c` (glibc c95c5232, musl cd4e8c1b).

The clocks read as §1 says: gpu-core 300 MHz from pll9, gpu-memory and
gpu-hyd 330 MHz from pll-gpu, ahb1 50 MHz, the GPU timer at 18.75 MHz.
`perf` is not installed.

**glmark2-es2-wayland under Weston** (FPS):

| scene | before | after |
|---|---|---|
| six-scene run: build / texture / shading / bump / desktop / effect2d | 19 / 40 / 18 / 38 / 19 / 59, score 31 | 36 / 100 / 26 / 76 / 40 / 118, score 65 |
| effect2d, 20 s | 57 | 115 |
| pulsar, 20 s | 28 | 76 |
| build (use-vbo), 20 s | 20 | 39 |
| texture (mipmap), 20 s | 39 | 100 |
| glmark2-es2-drm off-screen, effect2d | 32 | 49 |

No "frame ring full" message in any run: the a31-draws merge fixed it.
Desktop still has shader compile failures. Weston runs had no resets
before or after. The off-screen run before the fix had two job page faults
with resets (0x3f332000, 0x3f1d2000); it had none after.

**CPU** (5 s window, % of one CPU):

| scene | glmark2 before | glmark2 after | weston before | weston after |
|---|---|---|---|---|
| effect2d | 80 | 18 | 41 | 14 |
| pulsar | 84 | 88 | 40 | 14 |
| build | 72 | 87 | 41 | 16 |
| texture | 76 | 71 | 41 | 15 |

**Where a frame's time goes after the fix** (the ring, 5 s window; mean µs
a job):

| scene | job | jobs/s | TA | 3D | pipeline busy | gap median |
|---|---|---|---|---|---|---|
| effect2d | client 25x19 | 118 | 2983 | 2156 | 99% (TA 42%, 3D 57%) | 61 |
| effect2d | Weston 64x48 | 20 | 3349 | 15841 | | |
| pulsar | client | 79 | 3015 | 1744 | 78% (TA 30%, 3D 47%) | 937 |
| build | client | 40 | 3876 | 1361 | 60% (TA 22%, 3D 38%) | 4854 |
| texture | client | 102 | 3023 | 1706 | 88% (TA 38%, 3D 50%) | 1401 |
| off-screen effect2d | client 64x48 | 48 | 3426 | 13346 | 80% | 3635 |

The 3D by ktime and by the GPU timer agree to within 1%. Host set-up in
`run_job` (import flush, cache invalidates, directory) is 8-16 µs. The 3D
set-up after the TA is 17-29 µs. Submit to queue is 170-400 µs.

**sgx_quad544, 800x600** (ms a frame, steady state):

| case | before | after |
|---|---|---|
| 1000 draws: draw calls + `glFinish` | 1114 + 19 | 29.7 + 10.6 |
| 128 draws | 148-154 + 15.5 | 4.1 + 6.7 |
| 1000 quads in one draw | 6.3 + 14.8 | 2.9 + 6.3 |
| 1000 draws, `SGX_DEBUG=nosubmit` (fingerprints on) | 10683 | 1045 |

For 1000 draws the ring's TA pass was 4.3 ms and its 3D 1.4 ms. That is the
GPU's whole share of a frame that used to take 1134 ms.
