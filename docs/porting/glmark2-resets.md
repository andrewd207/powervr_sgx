# glmark2 resets on the SGX544: diagnosis and test

A31 tablet (SGX544MP2, two cores), our open stack (kernel `powervr_sgx`, Mesa
`sgx`, the open microkernel). PC-only work: code and docs read, public
glmark2 source, no tablet run. What is **confirmed** from the code and the
captured logs is marked so; what is a **hypothesis** is marked and names the
test or fact that settles it.

## 1. What the logs say

Three resets per scene, `effect2d` and `pulsar`, at 3 FPS on an 800x600
window under Weston. The kernel messages, in order, repeat this pattern:

1. `ta: store timed out (0x012c & 0x00080480, read 0x00280180)`, then a BIF
   fault at a page such as `0x2007a000` or `0x2006c000`, then
   `job timed out (ccb 0, ...); resetting`.
2. After the restart, the same store timeout and fault again (`0x2006c000`).
3. `ta: TA finish timed out on every core (0x012c read 0x00200100)`, a BIF
   fault at `0x2008c000` (`effect2d`) or `0x200c6000` (`pulsar`), another
   job timeout.

Decoded against our register and event names (`drm/powervr_sgx/pvrsgx_ta.c`,
`docs/UKERNEL.md`):

- **Confirmed:** the store wait's mask `0x00080480` is `BIT(7) | BIT(10) |
  BIT(19)` = `SGX544_TA_EVENT_STATUS_STORE_DONE_VAL` (`pvrsgx_ta.c:404`,
  used at `pvrsgx_ta.c:1589`): `DPM_CONTROL_STORE` (b7), `TPC_FLUSH` (b10),
  `OTPM_FLUSHED` (b19) (`docs/UKERNEL.md:1066`). The value read,
  `0x00280180`, has b7 and b19 set and **b10 clear**; its b8
  (`DPM_CONTROL_LOAD`) and b21 (`ISP2_ZLS_CSW_FINISHED`) are left over from
  earlier waits because `ta_wait_mask()` clears only the bits it waited for
  (`pvrsgx_ta.c:770-780`).
- **Confirmed:** at that timeout both cores' own `EVENT_STATUS` are
  `0x243c0780` / `0x043c0780`, which include b7, b8, b9 and b10
  (`0x780`), i.e. both cores report the TPC flush done, while the master's
  `0x012c` does not. This is the same "the master's copy of an event can
  miss while the cores report it" behaviour round 40 found for
  `TA_FINISHED` (`docs/porting/cores/sgx544-a31.md:6773-6827`). Our store
  wait polls only the master (`pvrsgx_ta.c:1589`), unlike `scene_kick_wait()`
  (`pvrsgx_ta.c:1483-1510`).
- **Confirmed:** at the third timeout core 0's `EVENT_STATUS` is
  `0x243c2780`, which has b13 `TA_FINISHED` (`0x2000`) set, while core 1's
  `0x043c0780` does not. `scene_kick_wait()` accepts the master's b13 or
  every core's b13 (`pvrsgx_ta.c:1483-1500`), so core 1's TA is the one still
  stuck.
- **Confirmed:** the BIF fault is `BIF_INT_STAT 0x00090004`: faulting
  requestors b0-15 = `0x4`, bit 2, the **TA requestor** (`docs/porting/cores/
  sgx530.md:181`; the SGX544's own confirmation at
  `docs/porting/cores/sgx544-a31.md:5743`), fault type 1 (bits 16-18;
  reads/unmapped pages in the examples at `sgx544-a31.md:404-405, 1932`).
  `BIF_FAULT 0x2007a020` has the page in b12-31 (`0x2007a000`), CID 0 in b0-3
  and SB 2 in b4-8 (`pvrsgx_core.h:288-290`, `pvrsgx_device.c:926-931`,
  `docs/UKERNEL.md:1076`). **The `+0x20` is SB = 2, not an offset in the
  page**; the fault is at page start.
- **Confirmed:** the DPM live counters (`pvrsgx_ta.c:825-834`) show the
  parameter buffer nearly empty at every fault. `0x0700` packs the PB's last
  page in b16-31 and the TA's free-list head in b0-15 (the same
  `last << 16 | head` form as the descriptor's `free_head`,
  `pvrsgx_render.c:146`; `docs/UKERNEL.md:1184-1194`). In the logs `0x0700`
  is `0x10210000`, `0x1021000d`, `0x10210005`, `0x10210001`: head 0, 13, 5,
  1 of `0x1021` (4129) pages. `0x0724`/`0x072c` high halves (local and
  global pages taken) are 0-13 and 0-1. No out-of-memory or threshold event
  bit (`DPM_OUT_OF_MEMORY_MT` b1, `_GBL` b2, `DPM_REACHED_MEM_THRESH` b3,
  `DPM_OUT_OF_MEMORY_ZLS` b25, `docs/UKERNEL.md:1066`) is set in either
  `0x00280180` or `0x00200100`.

## 2. Question 1: which address range are the fault pages in?

**Confirmed: the TA data heap, `0x20000000`-`0x2d000000`.** The heap table is
`pvrsgx_fw.h:14-26` and `docs/UAPI.md:708-720`:

| heap | base | upper bound | what the SGX544 render path puts there |
|---|---|---|---|
| 3D params | `0x10000000` | `0x20000000` | PB, free list, scratch, background block copy (`pvrsgx_render.c:180-195, 343, 684`; `pvrsgx_ta.c:573`) |
| TA data | `0x20000000` | `0x2d000000` | kernel TA objects: state page, tail pointers, store/load areas (`pvrsgx_ta.c:651-652, 670`), RT dataset arrays (`pvrsgx_render.c:675-688`) |
| general | `0x3e000000` | `0xf0000000` | the client's frame rings: VDM stream, region array, streams, object, vertices and indices (`sgx_frame544_rec.c:1080-1117, 1272-1294`; `sgx_frame.c:1174-1176`; heap map `pvrsgx_vm.c:41-72`, `sgx_powervr_sgx.c:1995-2008`) |

`0x2007a000`, `0x2006c000`, `0x2008c000`, `0x200c6000` are all in the TA data
heap (`0x20000000`-`0x2d000000`). They are **not** the parameter buffer (in
the 3D params heap at `0x10000000`, 16 MiB, see §3), not the TA control
stream or vertex/index data (the client's general heap at `0x3e000000`+), and
not the frame ring (also in the general heap: `sgxws_bo_alloc_heap(...,
H_GENERAL, ...)` at `sgx_frame.c:239-243, 1174-1176`, and
`SGXWS_FRAME_GEN`/`SGXWS_FRAME_VDM` both map to `c->gen`/`c->vdm` in
`H_GENERAL`, `sgx_frame.c:388-397`).

What is in the TA data heap on this core's path:

- Every job's TA pass allocates three kernel objects in
  `PVRSGX_KRANGE_TADATA` with `pvrsgx_kobj_new(..., vm)`:
  - `ta->state`: one page, the DPM state page (`0x062c`),
    `pvrsgx_ta.c:651, 1335, 1552, 1605, 1685`;
  - `ta->tail`: the per-core tail-pointer arrays (`big*big*16` bytes a core
    plus the 0x200-byte per-frame buffer with per-core arrays),
    `pvrsgx_ta.c:641-652`, `SGX544_TA_TAIL_BYTES` = 16 at
    `pvrsgx_ta.c:204`;
  - `ta->areas`: one page holding the master's 0x100-byte buffer and, per
    core, the 0x80-byte DPM store area (`0x0634`) and the 0x100-byte
    control store/load area (`0x0230`/`0x0234`), `pvrsgx_ta.c:61-69,
    418-419, 670`.
- `CREATE_RT_DATASET` also allocates, in TA data, `s->rgn[0..1]`,
  `s->tailptr`, `s->ta40`, `s->ta50`, `s->ta88[0..1]` (`pvrsgx_render.c:
  675-688`). On the SGX544 the render job goes through
  `pvrsgx_transfer_sgx544_render_init()` (`pvrsgx_job.c:1602-1607`), which
  plans the TA scene from the **client's** `region_headers_addr`
  (`pvrsgx_transfer.c:470-480`) and uses the kernel's per-job `ta->state`,
  `ta->tail` and `ta->areas`; the RT dataset's kernel `rgn`/`tailptr` are
  not used by the TA on this path. Region headers are therefore in the
  client's general heap, not TA data.
- Kernel objects are mapped only in the VM of the context that created them
  (`pvrsgx_kobj.c:96-120`; the PB is the exception, mapped in every VM at
  the same address, `pvrsgx_render.c:263-300`), and released objects are
  unmapped after a later job completes and on a restart
  (`pvrsgx_kobj.c:180-236`, `pvrsgx_job.c:630-647`). So a TA data page that
  belongs to another context, or to a reaped job, is unmapped in the
  faulting job's VM.

**Confirmed:** the faulting page is one of the TA data heap's kernel-owned
TA structures (or the unmapped page just past one), not any client buffer.
Which structure exactly is not logged (see §5 for the leading hypothesis).

## 3. Question 2: the parameter buffer, its page list, and out-of-memory

**Confirmed from the code:**

- **Size:** 16 MiB by default: `PVRSGX_PB_DEFAULT_PAGES` = `0x1000` pages
  requested plus `PB_EXTRA_PAGES` = `0x22`, i.e. `0x1022` pages (4130),
  `pvrsgx_render.h:68, 76`; `pb_create()` `pages = (req_pages ?:
  pvrsgx_pb_default_pages(sdev)) + PB_EXTRA_PAGES` at `pvrsgx_render.c:171`;
  the dmesg line `parameter buffer: 0x1022 pages` is
  `pvrsgx_render.c:245`. The default is capped by the core's
  `pb_max_pages` = `0x8000` (128 MiB, `pvrsgx_core.c:266-282`,
  `pvrsgx_render.h:81-82`). `PVRSGX_PB_MIN_PAGES` = `0x100`
  (`pvrsgx_render.h:70`).
- **One PB per device, shared by every render context of every client, at
  the 3D-params heap base** (`pvrsgx_render.c:160-167, 233-253`;
  `pvrsgx_render.h:27-44`). The first context creates it; a later context
  asking for a different size is refused with `-EINVAL`
  (`pvrsgx_render.c:246-249`); asking with 0 (the default) gets the shared
  one. The DPM numbers PB pages from the heap base and a PB anywhere else
  hangs it (`pvrsgx_render.c:182-185`, `docs/UAPI.md:1262` G15).
- **Its page list ("free list"):** `FREELIST_BYTES` = `0x40000` (256 KiB,
  one 32-bit `prev<<16 | next` word per page of the 256 MiB range),
  `pvrsgx_render.c:45, 189`; indexed from the heap base, filled by
  `pvrsgx_pb_freelist_reset()` (`pvrsgx_render.c:109-117`) before every
  SGX544 scene (`pvrsgx_ta.c:1304`) and on re-arm
  (`pvrsgx_render.c:1005-1012`). `0xffff` is the end-of-list value
  (`pvrsgx_render.h:78`).
- **Thresholds** programmed at each scene's load (`pvrsgx_ta.c:958-960`,
  from `pb_init()` `pvrsgx_render.c:138-156`): TA `0x0620` = `pages + 0x10`
  (`PVRSGX_PB_TA_EXTRA_PAGES`), ZLS `0x0624` = `pages - 0x22`, global
  `0x0628` = `(pages - 0x22) | 0x10000` (policy b16), PDS `0x0614` =
  `min(ZLS, TA) - 0x100` (`PVRSGX_PB_PDS_HEADROOM_PAGES`). For `0x1022`
  pages: TA 0x1032, ZLS 0x1000, PDS 0xf00.
- **Fixed, not growing:** nothing in `pvrsgx_pb_*` grows the PB. There is a
  bring-up cap (`sgx544_ta_pb_pages`, `pvrsgx_ta.c:214-243`) that can only
  shrink the request, and `pb_rearm()` only rebuilds the list and
  descriptor after a restart or reset (`pvrsgx_render.c:1005-1012`).
- **Out-of-memory / partial render in the driver: not handled at all.**
  `drm/powervr_sgx/` has no `DPM_OUT_OF_MEMORY_*` or `DPM_REACHED_MEM_THRESH`
  handling: the TA pass waits only for `TA_FINISHED` (b13), the store/load
  and clear events, and the hand-over (b0/b1 of `EVENT_STATUS2`)
  (`pvrsgx_ta.c:74-88, 402-405, 954-998, 1140-1150, 1552-1595,
  1605-1625`); a TA that stops for OOM ends in the finish timeout, the job
  fails and the core resets (`pvrsgx_job.c:780-815`, `pvrsgx_ta.c:860-892`).
  The **open microkernel** does implement the exhaustion path
  (`ukernel/ukernel.py:884-885` dispatches `EVENT_STATUS` 0x6 = b1|b2 to
  `k_oom` and b12 `TA_TERMINATE` to `k_oom_terminate`; state in
  `ukernel/cores/sgx545.py:48-90, 247-251`; described in
  `docs/UKERNEL.md:814-960`), including the partial render: stop the TA,
  terminate, render what is binned, free pages, resume, with the register
  names `0x69c` (`CR_DPM_OOM`: 4 hold, 1 resume), `0x0a74` b0 pause,
  `0x063c` deallocate, `0x050c = 0x0408` region-header redirect,
  `0x065c` load-select gate and `0x0658`. So a hardware OOM today would be
  handled inside the firmware, and the driver's job is to (a) keep those
  events enabled for the microkernel's event program and (b) not mistake a
  partial render's `TA_TERMINATE` (b12) or `DPM_3D_MEM_FREE` (b0) for a
  failure. It does not currently wait on or acknowledge either itself.
- **In these glmark2 failures the PB is not full** (DPM counters in §1): at
  most ~14 of 4130 pages were in use. The resets are **not** a PB
  out-of-memory failure.

## 4. Question 3: do effect2d and pulsar exceed our limits?

From glmark2's public source (github.com/glmark2/glmark2, `src/scene-effect-2d.cpp`,
`src/scene-pulsar.cpp`, `data/shaders/effect-2d*.frag`, `pulsar.vert`):

| scene | draws/frame | triangles | vertices | indices | other |
|---|---|---|---|---|---|
| `effect2d` | 1 (`mesh_.render_vbo()` once) | 2 (`make_grid(1,1,2.0,2.0,0.0)`) | 4 | 6 | one full-screen quad; fragment shader is a 3x3 convolution, 9 `texture2D` samples (the default kernel normalises to centre 1, the 9 samples are still emitted); one texture |
| `pulsar` | 5 (default `quads=5`, one `glBindBuffer`/`render_vbo` per quad) | 10 | 20 | 30 | 4 vertices and 6 indices per quad; 2 attributes (pos vec3, colour vec4), one varying; blending on (src alpha, 0.4) |

So both scenes are tiny: **1 draw** and **5 draws**, far below
`SGX544_TA_DRAWS_MAX` = 128 (`sgx_frame544.h:39`), and 4/20 vertices, far
below any vertex limit. The PB pages they need match the logs' ~1-14 pages:
for 800x600 the target is 25 x 19 = 475 tiles of 32x32 (32-pixel tiles,
`sgx544_words.h:115-119`); the 4x4 macrotile grid (300-tile threshold,
`pvrsgx_transfer.h:77`) has 8x8-tile macrotiles, 32 x 32 = 1024 grid entries
per core (`pvrsgx_sgx544_tiling()`, `pvrsgx_transfer.c:238-260`). Each
tile's control stream is 64 bytes (`sgx544_words.h:169`), so a full-screen
quad's streams are ~475 x 64 = 30,400 bytes ≈ 8 PB pages, plus one object
page per draw (1 for effect2d, 5 for pulsar) in the global list, plus a
little — the 1 to 14 pages observed. Per-tile lists: one stream page per
macrotile (8x8 tiles = 64 streams of 64 bytes = 4096 bytes = one page), one
global object page per draw; the DPM state page's 16 macrotile descriptors
(8 bytes each, `+0x0`..`+0x7f`) and global list descriptor at `+0x80`
(`sgx544-a31.md:5781-5786`, `5674-5677`) are well inside one page.

**Confirmed by this arithmetic:** neither scene approaches the 128-draw cap,
the vertex/stream limits, the PB's 4130 pages or the DPM state page's
capacity. The 800x600 target's 4x4 macrotile grid with 1024 entries per core
and the two-kick, two-core scene are exercised, but 2048x1536 (3072 entries,
`sgx544-a31.md:6155-6235`) works in the existing tests. What glmark2 adds
over those tests is **two clients/contexts sharing the one device PB and one
set of DPM registers** (Weston compositing to the 2048x1536 panel and
glmark2 drawing the 800x600 window), and repeated context/job churn.

## 5. Diagnosis: what is broken

### Confirmed

1. The fault is a **TA requestor** BIF fault at an **unmapped TA data heap
   page** (requestor b2, type 1, CID 0, SB 2; §1, §2).
2. The PB is **not** exhausted and no OOM event bit is set (§1, §3).
3. The scenes are **1 and 5 draws**; the 128-draw cap and geometry sizes are
   not the cause (§4).
4. In the store timeouts the **cores report the TPC flush (b10) but the
   master does not**, and the driver polls only the master
   (`pvrsgx_ta.c:1589`). In the third timeout core 0 reports
   `TA_FINISHED` (b13) and core 1 does not (`pvrsgx_ta.c:1483-1510`).
5. `scene_begin()` programs `0x062c` (state page) but **never programs the
   store/load area registers** `0x0634` (`DPM_STATE_STORE`), `0x0230`
   (`CTL_STORE`) or `0x0234` (`CTL_LOAD`) (`pvrsgx_ta.c:1294-1387, 1342-1351` vs
   `pvrsgx_ta.c:393-395`). `scene_store()` sets `0x0634` only **after**
   writing `0x0694 = 1` and waiting for `DPM_STATE_STORE` (b4)
   (`pvrsgx_ta.c:1552-1566`), and `scene_load()` sets them after its own
   `0x0694 = 4` wait (`pvrsgx_ta.c:1605-1620`). The reference firmware's scene set-up writes
   the RT entry's words 5 and 6 to `0x062c`/`0x0634` **at the first kick,
   before the DPM clear** (`docs/UKERNEL.md:1246-1266`; in our words
   `sgx544-a31.md:4926-4927`), and the hardware's store sequence also writes
   `0x0634` after the b4 wait only because the first-kick value is already
   this scene's (`sgx544-a31.md:5061-5065`).
6. TA data kobjects are mapped **only in their owner context's VM**
   (`pvrsgx_kobj.c:96-120`), and a restart reaps and unmaps objects from
   earlier runs (`pvrsgx_kobj.c:219-224`).

### Leading hypothesis (settles by the test below and a one-line log)

**The DPM state/control area registers are stale when a scene first uses
them, so the DPM/TA reads or writes a previous job's TA data page.**

- The DPM registers are one device-wide set (`pvrsgx_ta.c:9-12`;
   `sgx544-a31.md:1881-1886`: "the DPM registers are the master's").
- With Weston and glmark2 both rendering, consecutive jobs belong to
  different contexts and VMs. Job N's `scene_begin()`/`scene_first_clear()`
  and the first `scene_store()`'s `0x0694 = 1` (state store, before `0x0634`
  is written) use the `0x0634`/`0x0230`/`0x0234` left by job N-1, which is
  an address in job N-1's `ta->areas` page — mapped in job N-1's VM, not in
  job N's VM. The TA/DPM's access faults at that TA data page. After a
  reset, the restart has unmapped the old objects even in the same VM, so
  the stale address faults there too. That fits all three timeouts, the
  deterministic first two fault pages (`0x2007a000`, `0x2006c000` in both
  boots), the faulting requestor (TA, b2), and why both scenes (800x600,
  two clients) fail the same way while the single-client tests (64-2048
  px, `sgx_tri544`, `sgx_bigscene`, kmscube) pass.
- The store's b4 wait still succeeds (the event can be raised before the
  stalled memory access), and the stalled TA/DPM then never raises the
  master's `TPC_FLUSH` (b10), giving the `0x00280180` read. In the closing
  kick / first kick case the stalled core 1 never raises `TA_FINISHED` (b13),
  giving the "on every core" timeout.
- **Not yet proven:** which of `0x0634`, `0x0230`, `0x0234` the first
  kick's clear/store actually reads, and whether the faulting page is
  exactly a prior job's `ta->areas` page. The test below separates "frame
  size" from "two contexts"; logging `kobj_va(ta->state/tail/areas)` and
  the live `0x0634`/`0x0230`/`0x0234` at each scene start in the driver
  would confirm it directly (one line per job, `sgx544_ta_dpm_log`-style).
- **Separate bug, confirmed:** even when the hardware does complete, the
  store wait requires the master's b10 and the kick wait the master's b13;
  round 40 showed the master's copy can miss while the cores report it.
  The store wait needs the same core fallback as `scene_kick_wait()`.

### Other candidates ruled out or lower

- PB exhaustion: ruled out by the DPM counters (§1, §3).
- Tail-pointer or region-array overflow: 1024 entries x 16 bytes per core =
  0x4000 allocated per core, 2 words (8 bytes) written per tile
  (`sgx544-a31.md:5252-5256`); 2x headroom. Region array 1024 x 12 = 0x3000
  per core matches the client allocation (`sgx_frame544_rec.c:1082-1084`).
- The 128-draw cap / frame-ring full: not reached by these scenes (§4, §6).

## 6. Question 4: are the 128-draw limit and "frame ring full" related?

**Confirmed: they are two different per-frame limits in different layers.**

- **128 draws** is `SGX544_TA_DRAWS_MAX` (`sgx_frame544.h:39`): one frame is
  one TA kick's VDM stream, sized for 128 draws
  (`SGX544_TA_STREAM_WORDS(n)` = `n * 8 + 11 + 1` words,
  `sgx_frame544.h:114-116`, `sgx544_frame_ta()` refuses more with `-E2BIG` at
  `sgx_frame544.c:1078`). The recorder silently drops draws past 128 and logs
  a STUB (`sgx_frame544_rec.c:825-835`); the comment says a split frame
  would need a background load. The cap is the TA stream's one-kick design.
- **"frame ring full"** is `sgxws_frame_alloc()` finding
  `ring_room(r) < bytes + align` and logging `frame ring at %#x full`
  (`sgx_frame.c:403-411`); `sgxws_544_draw()` then returns `-ENOMEM`
  (`sgx_frame544_rec.c:944-951`) and the frame fails. The rings live in the
  general heap (`sgx_frame.c:1174-1176`): for the SGX544 (`ht = 8`,
  `sgx_frame.c:1167-1168`) they are fixed, not growing: `gen` 0x680000
  bytes, `vdm` 0x61000, `pds_pix` and `pds_vtx` 0x1c0000 each, split into
  `c->slots` (default 6) frame parts (`sgx_frame.c:1172-1187, 1279-1284`).
  A frame with very large vertex/index buffers (or many big draws) fills a
  slot's `gen` part; the cap on draws does not prevent that, since 128
  draws can carry any number of vertices. They interact only in that both
  bound a frame's size: the draw cap drops draws silently, the ring fails
  the frame with `-ENOMEM`. Neither is reached by effect2d (1 draw, 4
  vertices) or pulsar (5 draws, 20 vertices).

## 7. Test of our own: `mesa/tests/sgx_quad544.c`

A surfaceless-EGL probe, built for armhf like `sgx_loop544`/`sgx_tri544`
(`zig cc -target arm-linux-musleabihf -mcpu=cortex_a8 -O2 -I<install>/usr/include
mesa/tests/sgx_quad544.c -L<install>/usr/lib -lEGL -lGLESv2 -o sgx_quad544`).

- One frame of N quads covering the whole target in a grid, red on a blue
  clear, rendered on an 800x600 pbuffer (glmark2's window).
- `draws` (default): one `glDrawElements` per quad, so N is the frame's draw
  count; `single`: one `glDrawElements` of all 6N indices, same geometry
  without the draw count.
- Prints ms a frame, `glGetError`, `glGetGraphicsResetStatusEXT`, and the
  pixels at the centre, the first quad's cell and the last quad's cell (the
  last one detects draws dropped past 128). Exit 0 when no error/reset and
  the first quad and centre are red.

Ten runs that bracket the thresholds (one process each; watch `dmesg` for
`ta: store timed out`, `TA finish timed out`, `BIF: ... requestor ... 0x4`,
`job timed out` and `microkernel started again`):

```
EGL_PLATFORM=surfaceless LD_LIBRARY_PATH=/opt/m544/lib ./sgx_quad544 64   draws
EGL_PLATFORM=surfaceless LD_LIBRARY_PATH=/opt/m544/lib ./sgx_quad544 128  draws
EGL_PLATFORM=surfaceless LD_LIBRARY_PATH=/opt/m544/lib ./sgx_quad544 129  draws
EGL_PLATFORM=surfaceless LD_LIBRARY_PATH=/opt/m544/lib ./sgx_quad544 256  draws
EGL_PLATFORM=surfaceless LD_LIBRARY_PATH=/opt/m544/lib ./sgx_quad544 1024 draws
EGL_PLATFORM=surfaceless LD_LIBRARY_PATH=/opt/m544/lib ./sgx_quad544 4096 draws
EGL_PLATFORM=surfaceless LD_LIBRARY_PATH=/opt/m544/lib ./sgx_quad544 64   single
EGL_PLATFORM=surfaceless LD_LIBRARY_PATH=/opt/m544/lib ./sgx_quad544 256  single
EGL_PLATFORM=surfaceless LD_LIBRARY_PATH=/opt/m544/lib ./sgx_quad544 1024 single
EGL_PLATFORM=surfaceless LD_LIBRARY_PATH=/opt/m544/lib ./sgx_quad544 4096 single
```

What each settles:

- If a run resets with the same TA data-heap BIF fault at the first frame,
  the frame's geometry/tile lists or the single-context path reproduce it;
  if only a second client (a second `sgx_quad544` process, or Weston
  running) triggers it, the stale-area-register hypothesis of §5 is
  confirmed. A pair run (`sgx_quad544 64 draws` in one process while another
  renders) is the follow-up for that case.
- `129 draws` is the first draw past the cap: the last quad should be
  missing with the STUB log and no reset, separating the drop from a reset.
- `single` at 4096 quads (24576 indices, 16384 vertices) checks the frame
  ring and vertex/stream limits without the draw count.
- Run `frames=8` on the first failing size to see whether the fault needs a
  second frame or the first (the logs' resets are 1-2.5 s apart, a few
  frames at 3 FPS).

## 8. Fix plan

### 8.1 Stale DPM area registers (leading fix)

In `pvrsgx_ta.c`:

1. In `scene_begin()`, alongside `0x062c` (`SGX544_TA_DPM_STATE_PAGE`,
   `pvrsgx_ta.c:1335`), program the scene's own areas **before**
   `scene_first_clear()`'s DPM clear (`0x0694 = 0x0698 = 2`,
   `SGX544_TA_DPM_CLEAR_A/B`, `pvrsgx_ta.c:1426-1435`):
   - bank 0 and each core's bank: `0x0634` (`SGX544_TA_DPM_STATE_STORE`) =
     `scene_area(ta, SGX544_TA_SCENE_DPM_OFF, SGX544_TA_SCENE_DPM_BYTES,
     core)`;
   - `0x0230` (`SGX544_TA_CTL_STORE`) and `0x0234` (`SGX544_TA_CTL_LOAD`) =
     `scene_area(ta, SGX544_TA_SCENE_CTL_OFF, SGX544_TA_SCENE_CTL_BYTES,
     core)`;
   - the master's `0x4804` (`SGX544_MASTER_SCENE_BUF`) =
     `scene_area(ta, SGX544_TA_SCENE_MASTER_OFF, 0, 0)` (already done before
     the master's clear, `pvrsgx_ta.c:1426`).
   This is the reference firmware's first-kick order (`docs/UKERNEL.md:1246-1266`).
2. In `scene_store()`, set `0x0634` before the `0x0694 = 1` / b4 wait (the
   same value; harmless if already set) so the state store never depends on
   an earlier register write.
3. Clear the areas (or zero the master's buffer) at the scene's end if a
   later job could read them before its own `scene_begin()`; after 1 and 2
   no job does.

Events and registers: `SGX544_TA_DPM_STATE_PAGE` (0x062c),
`SGX544_TA_DPM_STATE_STORE` (0x0634), `SGX544_TA_CTL_STORE` (0x0230),
`SGX544_TA_CTL_LOAD` (0x0234), `SGX544_TA_DPM_CLEAR_A/B` (0x0694/0x0698),
`SGX544_TA_DPM_SLOT` (0x0630), `SGX544_TA_DPM_065C` (0x065c),
`SGX544_MASTER_SCENE_BUF` (0x4804), events `DPM_STATE_STORE` b4,
`DPM_STATE_LOAD` b5, `DPM_CONTROL_STORE` b7, `DPM_CONTROL_LOAD` b8,
`DPM_CONTROL_CLEAR` b9, `TPC_FLUSH` b10, `OTPM_FLUSHED` b19,
`DPM_3D_MEM_FREE` b0, `TA_TERMINATE` b12, `TA_FINISHED` b13.

### 8.2 Master/core completion waits

- `scene_store()`'s second wait (`pvrsgx_ta.c:1589`) polls only the master
  (`0x012c`) for `STORE_DONE_VAL` = bits 7|10|19. Give it the same fallback
  as `scene_kick_wait()` (`pvrsgx_ta.c:1483-1510`): done when the master has
  all three bits or every core's `EVENT_STATUS` has them, clearing each
  register's bits that were seen. The logs show both cores with b7-b10 set
  (`0x780`) while the master reads `0x00280180`.
- `ta_wait_mask()` (`pvrsgx_ta.c:770-780`) clears only the bits it waited
  for; clear every set bit of the event register that is acknowledged (or
  at least the documented event bits) so the next timeout's read is not
  polluted by b8/b21 leftovers.
- The same core fallback belongs on the clear/load waits if they can miss
  on the master.

### 8.3 Parameter buffer: size, growth, out-of-memory

- **Size today:** 16 MiB shared device PB, `0x1000 + 0x22 = 0x1022` pages
  (`PVRSGX_PB_DEFAULT_PAGES`, `PB_EXTRA_PAGES`, `pvrsgx_render.h:68-76`),
  one PB at `0x10000000` mapped in every VM (`pvrsgx_render.c:160-207,
  263-300`). Keep it; the logs show it is not the limit.
- **Growth (only if needed):** one PB per device at the heap base means
  growth cannot be a per-job swap: the DPM numbers pages from the heap base
  and one shared free list serves every VM (`pvrsgx_render.c:9-14`). A
  growth path must be device-wide, under `sdev->pb_lock`: quiesce the GPU
  (no job in flight; the scheduler runs one job at a time,
  `pvrsgx_job.c:1123-1127`), drop the old PB's objects, create a larger one
  at the same base with `pb_create()` (up to `pb_max_pages` = `0x8000`
  pages = 128 MiB, `pvrsgx_core.c:280`), remap its `pb_nodes` in every VM
  (`pvrsgx_pb_map()` already does this once per VM), rebuild the free list
  and descriptor (`pb_init()`), and bump `fw_gen` so `pb_rearm()` re-arms
  the next job (`pvrsgx_render.c:1005-1012`). **Unknown (spec-side):**
  whether the hardware accepts a larger PB without a full core reset and
  microkernel restart; the descriptor's free list is 0x40000 bytes (256 MiB
  of pages), so up to `0x10000` pages fit, and `pb_max_pages` 0x8000 is
  within it. Until that fact is known, the safe growth is "reset the core
  and recreate the device PB", and the first context's `req_pages` (or a
  device property) sets the size.
- **Out-of-memory / partial render:** the open microkernel implements the
  exhaustion path (`k_oom`, `k_oom_terminate`, `ukernel/ukernel.py:884-885`,
  `ukernel/cores/sgx545.py:48-90, 247-251`; `docs/UKERNEL.md:814-960`).
  The driver's part:
  - keep `DPM_OUT_OF_MEMORY_MT` (b1), `_GBL` (b2), `_ZLS` (b25),
    `DPM_REACHED_MEM_THRESH` (b3), `TA_TERMINATE` (b12) and
    `DPM_3D_MEM_FREE` (b0) enabled in the event program/host enables so the
    microkernel's event handler runs the partial-render path
    (`docs/UKERNEL.md:856-960`, `1066`);
  - do not treat `TA_TERMINATE` (b12) or a `DPM_3D_MEM_FREE` (b0) arriving
    without `TA_FINISHED` (b13) as a failure, and do not reset a job that
    is in a partial render (the microkernel resumes the TA and completes
    the render normally, `docs/UKERNEL.md:956-960`);
  - if a firmware image without the OOM handler is ever used, the driver
    fallback is: on a TA finish timeout with any of b1/b2/b3/b25 set, pause
    the TA (`0x0a74` b0), hold allocation (`0x069c = 4`), let the 3D render
    the binned scene with the region-header redirect (`0x050c = 0x0408`)
    and `0x063c = 3`, wait for `DPM_3D_MEM_FREE` (b0), resume the TA
    (`0x069c = 1`, `0x0a74` clear), then continue the scene. **Unknown
    (spec-side):** what `0x069c` values 1 and 4 command exactly, the
    stage-1 threshold-raise and grant sequence, and which of
    `DPM_OUT_OF_MEMORY_ZLS`/`DPM_REACHED_MEM_THRESH` are acknowledged where
    (`docs/UKERNEL.md:945-960`). Those need the reference firmware facts
    before the fallback is written; the microkernel path is the supported
    one.
- **Thresholds to keep in step with any size:** `pb_init()` sets
  `ta_pages = pages + 0x10`, `zls_pages = pages - 0x22`, global
  `zls_pages | 0x10000`, PDS `min(zls, ta) - 0x100`
  (`pvrsgx_render.c:138-156`); the TA load writes them to `0x0620`, `0x0624`,
  `0x0628`, `0x0614` (`pvrsgx_ta.c:958-960`).

### 8.4 Tests for the fixes

- `sgx_quad544` above, run with the fix: `draws` up to 129 and `single` up
  to 4096 must not reset; the 129-draw run should drop only the last quad.
- Two processes at once (one `sgx_quad544`, one Weston or a second probe):
  the stale-area case.
- `sgx_bigscene` (120,000 quads a frame) to exercise a real PB exhaustion
  once the OOM path is enabled; today it passes through the microkernel's
  handler (`docs/PERF.md:56, 80-92`).
- `sgx_tri544`, `sgx_loop544` and the 64-2048 px regression set to show the
  area-register and wait changes break nothing.

## 9. Facts still open (spec side)

1. Whether the hardware's DPM clear/store on a first kick reads `0x0634` /
   `0x0230` / `0x0234` before they are written (the stale-address
   hypothesis). The hardware's working driver sets entry word 5 to `0x062c`
   and word 6 to `0x0634` at the first kick (`docs/UKERNEL.md:1263-1266`),
   so it never relies on a previous value; what our core does with a stale
   value is only observable on hardware.
2. Whether the master's `TPC_FLUSH` (b10) is a reporting quirk like the
   master's `TA_FINISHED` (b13) in round 40, or a consequence of the stalled
   TA. The fix in §8.2 handles either.
3. A PB resize without a core reset (for §8.3 growth).
4. The `0x069c` values and the grant/stage-1 sequence of the OOM path
   (`docs/UKERNEL.md:945-960`).

## 10. Tablet results for the §8.1/§8.2 fix (2026-12-17)

Module `powervr_sgx-glmark.ko` (commit 7a5d72a6, md5 2f4864f8), with the
parameters `sgx544_ta_areas_begin`, `sgx544_ta_store_area_early` and
`sgx544_ta_store_wait_cores` (default 1) and `sgx544_ta_area_log` (default 0).

- **glmark2 under Weston, all three on: no change.** `effect2d` scored 3 and
  `pulsar` 2, with 2-3 GPU resets each. The log shows the same
  `ta: store timed out on the master and every core (0x012c & 0x00080480,
  read 0x00280180)`, then a TA-requestor BIF fault (`0x00090004`) on a
  TA-data page (`0x2007a000`, `0x20103000`, `0x2006c000`). The cores' events
  were now `0x24340300`/`0x04340300`. Both the master's and the cores' store
  bits are cleared before the store, so these are this store's events. **The
  master raises b7 and b19 but not b10 (`TPC_FLUSH`), and the cores raise
  none of the three.** The cores' `0x780` in the earlier logs was left over
  from earlier stores, not a sign that the cores finished. The TPC flush
  really does not complete; the master is not just missing a bit the cores
  have. The "store done on every core" line never appeared.
- **sgx_quad544, one process** (64 draws, 129 draws, 4096 single, 8 frames):
  clean. The 129-draw run drops the last quad (blue) with no reset.
- **Two sgx_quad544 processes at once** (64 draws, 16 frames each, area log
  on):

  | run | areas_begin | store_area_early | store_wait_cores | result |
  |---|---|---|---|---|
  | r6 | 1 | 1 | 1 | one `cache invalidate timed out (0x0118 & 0x80)`, BIF fault requestor 0x0 at page 0, one job time-out |
  | r7 | 0 | 0 | 0 | the same as r6 |
  | r8 | 1 | 0 | 0 | clean |
  | r9 | 0 | 0 | 1 | clean |

  **r7 (all off): the stale area values are real, but they did not fault.**
  The area log shows each job starting with the previous job's `0x0634`,
  `0x0230` and `0x0234`: `job+0x100`/`+0x200` in bank 0 and core 0,
  `+0x180`/`+0x300` in core 1. After a module load all three start at 0.
  The two processes' jobs interleave, so those values are often the other
  context's pages. Yet no TA-requestor (0x4) fault came. The one failure in
  r6 and r7 alike is a cache-invalidate time-out with a requestor-0 fault at
  page 0, which the fix does not change.

**Conclusion: the stale-area hypothesis (§5) is not confirmed as the cause
of the glmark2 resets.** The registers are stale as §5 says, but stale
values did not reproduce the fault. The kernel change stays: it is
harmless, its parameters default on, and it makes each scene independent
of the last.

### 10.1 The pixel control words glmark2 and Weston get (PC compile)

The other lead is the 3D hang with a fragment program at window 28, one
DOUTI and a secondary (`0x3803e000` on a31-cmb3, fixed by b22/b24). To test
it, glmark2's shaders were compiled on the PC through the driver pipeline:
`sgx_pcrepro` (a31-pcrepro) linked against a31-cmb3's compiler. The GLSL is
rebuilt as glmark2 2023.01 generates it: `effect-2d-convolution.frag` with
the default kernel `0,0,0;0,1,0;0,0,0`, `TextureStepX/Y` = 1/800, 1/600, and
`precision mediump float`; `pulsar.vert` with `light-basic.frag`; Weston
14.0.2's `fragment.glsl` for RGBX, RGBA and SOLID, identity colour
pipeline. Each word comes from that branch's own `sgx544_pctl_iterated()`.
The compiler differences between a31-cmb3 and a31-bigwin are only the
window cap and spilling, which these small programs never reach.

| program | temporaries | pa | DOUTIs | secondary | window | a31-cmb3 | a31-bigwin |
|---|---|---|---|---|---|---|---|
| effect2d fragment | 6 | 2 (one PDS sample) | 1 | no | 8 | `0x1001e000` | `0x1001e000` |
| pulsar fragment | 4 | 4 (one vec4 varying) | 1 | no | 8 | `0x1001e000` | `0x1001e000` |
| Weston RGBX/RGBA | 8 | 2 (one PDS sample) | 1 | no | 12 | `0x1801e000` | `0x1801e000` |
| Weston SOLID | 8 | 0 | 0 | no | 12 | `0x1801e000` | `0x1801e000` |
| background load | 4 | 2 | 1 | yes | 8 | `0x1003e000` | `0x1003e000` |
| (for comparison) 22 temporaries + 6 pa, 1 DOUTI, secondary | | | | | 28 | `0x3803e000` | `0x3903e000` |

effect2d's eight zero-weighted samples fold away, leaving one non-dependent
sample. **Predicted: no draw in either scene, glmark2's or Weston's, uses a
window of 28 or a secondary of its own, and the words are the same on both
branches.** This is a prediction: the PC compile has no real texture
formats or uniform values. `SGX_DEBUG=draw` on the tablet prints the real
words (`draw N pixel window ... control word 0x...` on a31-bigwin).

## 11. The stuck TPC flush: what the code shows, and a bisect (2026-12-17)

The lead: in the glmark2 store, the master raises b7 and b19 but never b10
(`TPC_FLUSH`), and a TA-requestor fault lands on a TA-data page (§10).

### 11.1 What a TPC flush could be waiting on

- **A pending 3D render: not from the driver's side.** The scheduler's
  credit limit is 1 (`pvrsgx_job_init()`, `pvrsgx_job.c`). A job's fence
  signals only when the microkernel reports it done, so the next job's
  `run_job()`, and with it its TA pass, starts after the previous job's 3D
  has been reported finished. Whether the 3D's last writes have drained by
  then is the microkernel's business, and nothing here checks it.
- **The SLC flush (`slc_flush_done`, default on).** `pvrsgx_slc_flush()`
  writes `0x4d2c` b4 when jobs finish, before their fences signal. It has no
  known done bit; the read-back only orders the write. The next job then
  runs `pvrsgx_cache_invalidate()` (SLC flush+invalidate, PDS invalidates,
  also with no wait) and `scene_first_clear()`'s SLC step (`0x4d34 = 0x22`,
  a poll of `0x4d10` b2 that is logged but never fails). So an SLC
  write-back could still be running when the TA starts. But the first kick
  then finishes, which a stalled memory path should prevent; this is a
  candidate, not a fit. A/B: `slc_flush_done=0` (0644).
- **The cache-invalidate time-out (`0x0118 & 0x80`).** This is
  `scene_first_clear()`'s DCU invalidate: `0x0810 = 1`, waiting for
  `EVENT_STATUS2` b7 (`SGX544_CR_DCU_INVAL`, `pvrsgx_hw.h`). In r6 and r7
  (two 800x600 processes) it read 0 and came with a requestor-0, type-0
  fault at page 0, with the area fix on or off.
  - That is a different failure: it happens before the first kick, has no
    TA requestor, and never involves a store.
  - What it shares with the glmark2 resets is two VMs alternating.
  - Not explained yet. The new fault-owner line (below) prints "in none of
    the last 16 scenes" for it, because the requestor field is 0 and the
    log skips it.
- **Stale tail-pointer cache lines (the best fit).**
  - **What the driver does:** it stores a scene's TA state (the
    `0x024c = 4` store with its OTPM and TPC flushes) only between kicks,
    never after the closing kick. The handover runs `scene_dpm_move()`,
    which is DPM state only.
  - **What the working driver does:** at a kick of another scene, it first
    stores the TA's current scene, including `0x24c = 4` and the
    `0x220`/`0x224` OTPM and TPC flushes, with the BIF pointed at that
    scene's own context (`docs/UKERNEL.md`, "At every kick").
  - **So:** after our closing kick, the TPC may still hold dirty
    tail-pointer lines carrying the last scene's addresses. The next
    scene's first store flushes them under the new scene's VM. If the last
    scene was another context's, those tail pages are unmapped here: a
    TA-requestor fault on a TA-data page, and a TPC flush (b10) that never
    completes, while b7 (control store) and b19 (OTPM) do.
  - **Why the earlier two-process runs did not fault:** both processes
    drew 800x600 scenes with the same tiles. Each scene's own lines may
    replace the last one's, leaving nothing stale. Under Weston the
    compositor draws 2048x1536 and glmark2 800x600, so Weston's lines for
    tiles outside 800x600 would survive into glmark2's scene.
  - **What it predicts:** two `sgx_quad544` processes at different sizes
    should reproduce the fault. The fault page should be the previous
    scene's (Weston's) tail-pointer object, in the other VM. A store after
    the closing kick should cure it.
  - **What is unknown:** whether the TA's closing-kick terminate or the
    first kick's clear (`0x024c = 1`) already writes back or drops the
    TPC's lines. If either does, this hypothesis is wrong.

### 11.2 New logging and an experiment (module `powervr_sgx-glmark-b.ko`)

| param | default | what |
|---|---|---|
| `sgx544_ta_fault_owner` | 1 | On any TA wait's time-out with a BIF fault, names the owner of the fault page from a ring of the last 16 render scenes' TA objects: `ta: fault page 0x... is scene N's tail pointers + 0x... (K scenes back; its pd ..., screen ...; this scene's pd ..., screen ...)`. Logging only. |
| `sgx544_ta_area_log` | 0 | Now also prints the scene number, its pd, its screen (`0x0248`) and the tail pointers' size. |
| `sgx544_ta_store_log` | 0 | Each store: `0x0220` (bank 0 and per core), each core's `0x0230`, and the master's and cores' events before it starts; then `done`/`timed out`, how long it took, and the events after. |
| `sgx544_ta_close_flush` | 0 | Experiment: `scene_store()` after the closing kick too, in the scene's own VM (the working driver's store-before-switch). |
| `slc_flush_done` | 1 | (existing) the SLC write-back after jobs. |

### 11.3 The bisect (8 runs)

What separates glmark2 under Weston (faults) from one sgx_quad544 process
(clean): two submitting processes, two target sizes, dmabuf and window
surfaces, textures and glmark2's GL state. The runs, in order:

| run | what | separates | expected if §11.1's TPC hypothesis holds |
|---|---|---|---|
| q1 | two sgx_quad544 at once, 2048x1536 and 800x600, logs on | two VMs **and two sizes**, no Weston, no dmabuf, no textures | TA fault; owner = the other process's tail pointers |
| q2 | two sgx_quad544, both 2048x1536 | the same with one size | clean, like r8/r9 |
| q3 | q1 with `sgx544_ta_close_flush=1` | the candidate fix | clean |
| w1 | Weston + weston-simple-egl, 60 s | compositor and one small GL client, dmabuf, no glmark2 | faults (sizes differ) |
| w2 | Weston + glmark2 effect2d `--off-screen`, logs on | glmark2's GL state, with no window surface or dmabuf frames | faults if size and VM are what matter |
| w3 | Weston + glmark2 effect2d with `sgx544_ta_close_flush=1`, logs on | the candidate fix on the real case | no resets, Score above 3 |
| b1 | a31-bigwin glibc libs, cmb3 module, effect2d, `SGX_DEBUG=draw` | confirms the predicted pixel control words (§10.1) | `0x1001e000` / `0x1801e000` only |
| d1 | `glmark2-es2-drm -b effect2d --off-screen -s 800x600`, no Weston | glmark2 alone, one VM | clean |

**How to read it:**
- If q1 is clean, the size/TPC hypothesis is wrong. Then w1 and w2 tell
  "any compositor and client" from "glmark2 itself", and d1 tells
  "glmark2's own GL state" from "two processes".
- If q1 faults and q3 cures it, w3 is the check on the real case.
- If the fault-owner line names something else, for example "in none of
  the last 16 scenes", the fault is not on a TA object of a recent scene.

d1 needs the Debian trixie `glmark2-es2-drm` binary
(`glmark2-es2-drm_2023.01+dfsg-2_armhf.deb`, 0.3 MB, one file
`/usr/bin/glmark2-es2-drm`). Its dependencies (`glmark2-data`, `libgles2`,
`libgbm1`, `libdrm2`, `libudev1`, `libjpeg62-turbo`, `libpng16-16t64`) are
the Wayland flavour's, already met by `/opt/weston`, apart from `libudev1`
from the rootfs. It can be unpacked into `/opt/weston/bin` the way
`scripts/build-weston-bundle.sh` takes `glmark2-es2-wayland`, with no apt
install. glmark2's `--off-screen` (an FBO, no swap) is in 2023.01 for every
flavour, so w2 needs nothing new.

Fault-page reading for every run: with `sgx544_ta_area_log=1`, each
`ta: areas: scene N pd P screen S: job A (state B tail C + size)` line gives
the pages a later fault can be matched against, and the fault-owner line
does that matching automatically.

### 11.4 The DCU-invalidate time-out happens in one process too (regtime, 2026-12-17)

The regtime probe ran one process: a 1024x768 full-screen quad, 200 frames
a run, with 3D jobs of 40-580 ms a frame, on the a31-regtime module (cmb3
plus job timing). It had 8
`ta: cache invalidate timed out (0x0118 & 0x80, read 0x00000000)` events
in 7 of 12 runs. Each was followed by a BIF fault (`int stat 0x00080000`,
requestor 0x0, type 0, page 0) and a job time-out and reset, and every run
recovered. **So the DCU-invalidate stall is not a two-process effect** (r6
and r7 in §10 were two processes).

What the logs (`scratchpad/regtime/res/*/dmesg.txt`) add:

- **When it happens:** 6 of the 7 logged cases are the first error line
  after `parameter buffer: 0x1022 pages`, and the seventh the first after
  `microkernel started again`. The timestamps put them 4-45 s after those
  lines, so they are scenes deep in a run, not a process's first scene
  (corrected in §12; the info lines are simply all the log has between).
- **What is read at the time-out, every time:**
  - the master's `EVENT_STATUS2` is 0, and so are `CLKGATESTATUS` and
    `BIF_MEM_REQ_STAT`;
  - both cores' `EVENT_STATUS2` is `0x000000a0`, which includes b7, the
    DCU-invalidate done bit the wait looks for;
  - the cores' `EVENT_STATUS` are `0x243c0780`/`0x043c0780`.
- **Caveat on the cores' b7:** nothing clears the cores' `EVENT_STATUS2`,
  so their b7 may be left over from an earlier invalidate, just as their
  store bits were (§10).
- **What the readings could mean:** the master's clock-gate status reading
  0 could mean its clocks were gated when the invalidate was requested. It
  could also mean only that the master's copy of the event was missed, like
  `TA_FINISHED` in round 40. Neither is shown.
- **The page-0 fault:** with requestor 0x0 and a fault address of 0, it is
  not a TA-requestor fault on a TA-data page. After a module load the area
  registers are 0 (r7's log), and the regtime module (cmb3) does not
  set them, so a clear on a 0 area cannot be ruled out. But r6 had the
  area fix on and showed the same time-out and page-0 fault, so the stale
  areas are not its cause.

How it fits the bisect:

- A q-run or w-run that shows this time-out is not evidence for or against
  the TPC hypothesis. Count it separately.
- If it shows up at a scene's first clear right after a restart that a TPC
  fault caused, the two can chain: TPC fault, reset, then the DCU stall on
  the first scene after the restart.
- Cheap follow-ups, each a module parameter only once the bisect is in:
  - give the DCU wait the same master-or-every-core fallback as the store
    wait, after clearing the cores' `EVENT_STATUS2` b7 first;
  - log `CLKGATESTATUS` and the cores' `EVENT_STATUS2` just before the
    `0x0810` write.

## 12. Bisect results, the DCU-invalidate race, and the next runs (2026-12-17)

### 12.1 What the bisect showed

| Run | Setup | Result |
|---|---|---|
| q1 | 2048x1536 + 800x600 quads | 16 resets, TA store time-outs, BIF requestor 0x4. 14 owner lines: 7 name the other (2048x1536) process's tail pointers at + 0x0-0x18000, 3-12 scenes back; 4 name the faulting process's own state page or tail pointers; 3 name none of the last 16 |
| q2 | two 2048x1536 quads | clean |
| q3 | q1 with `sgx544_ta_close_flush=1` | no TA-store fault and no owner line; 2 resets, both DCU time-outs |
| w1 | Weston and weston-simple-egl, 60 s | 10 resets, all DCU time-outs |
| w2 | glmark2 effect2d, off-screen | score 5; one TA-store time-out (BIF 0x4 at `0x2007a000`, owner none of the last 16) |
| w3 | w2 with `sgx544_ta_close_flush=1` | score 2; 2 resets, both DCU time-outs; no TA fault |
| b1 | bigwin libs, effect2d | control words `0x1001e000` (glmark2) and `0x1801e000` (Weston), as §10.1 predicted; TA-store faults as before |

- **The TPC hypothesis (§11) holds for the TA-store faults.** They need two
  scene sizes (q1 against q2), they name another scene's tail pointers, and
  a store after the closing kick cures them (q3, w3). `sgx544_ta_close_flush`
  now defaults to 1.
- **The owner lines that name the faulting process's own objects, or none of
  the last 16 scenes,** fit the same cause: a stale TPC line holds whatever
  tail address the TA last had, and objects are reaped and their pages reused.
- **The DCU-invalidate time-out is the remaining reset, everywhere:** Weston
  with simple-egl (w1), glmark2 (w3), two quads (q3) and one quad (regtime,
  §11.4).

### 12.2 Why the DCU wait misses its done bit: the microkernel clears it

From the code:

- `scene_first_clear()` writes `0x0810` = 1 and polls the master's
  `EVENT_STATUS2` for b7 every 50 µs, for up to 10 ms.
- The microkernel runs alongside this host-driven TA. Its event
  dispatcher writes `EVENT_HOST_CLEAR2` = b7 (bank 0) unconditionally,
  before dispatching any event (`ukernel/ukernel.py`, the `DCU_INVALID`
  acknowledge, added for the CE5310's post-init storm, `docs/UKERNEL.md` §2).
  Every event task runs it, including the EVENT_TIMER task at 1 kHz
  (`UKERNEL_TIMER_HZ`, `pvrsgx_fw.c`).
- So if the invalidate completes and a timer (or kick or 3D-end) task
  starts before the host's next read, the microkernel clears the master's b7.
  The host never sees it, and the wait times out reading 0.
- The image on the tablet declares features 0x82, without DCU_INVAL, so the
  microkernel does not itself invalidate the DCU. That is the only
  difference: its acknowledge alone is enough.

The logs fit this:

- **The master reads 0, both cores read b7.** The bank-0 clear does not
  reach the cores' banks (the cores' b7 and b26 stay set though the
  transfers' waits acknowledge them, `docs/porting/cores/sgx544-a31.md`),
  so the cores keep the done the master lost.
- **The rate depends on how late the host's reads are.** About 0.3% of
  scenes in a single quiet quad process (regtime), and once every few
  seconds with Weston and a client (w1), where the host's sleeping poll
  wakes later.
- **The "page-0 fault" is not a fault.** `BIF_INT_STAT` reads `0x00080000`
  at these time-outs: b19 alone, with requestor 0 and fault address 0. The
  real TA-store faults read `0x00090004` (requestor 0x4, type 1, b19 too).
  So b19 is set in both cases, and the DCU time-out has no BIF fault at all;
  the reset follows only because the pass failed.

The working driver has no such race: its microkernel does the TA's kicks
and the invalidates itself, so only one agent writes `EVENT_HOST_CLEAR2`.
`docs/UKERNEL.md` ("At every kick") lists the stores and loads around a kick
but no host-side DCU invalidate.

**Is the invalidate needed at the first clear?** It came with the
hardware's own first-kick order (`sgx544_ta_first_seq` b3). The DCU is
the USSE data cache. It is on from init (`0x0814` = 0xffff,
`sgx544_cache_on()`), and with a 0x82 image nothing else invalidates it
while the device runs. So the TA's USSE loads in a scene, and the
microkernel's own loads, could see lines from before the host wrote the
memory. The A/B below tests it, rather than dropping it on reasoning alone.

**The clocks:** `CLKGATESTATUS` reads 0 in the master and both cores at
every time-out. With the race above, the invalidate is not stuck, so
there's no reason to suspect gated clocks. The new before-snapshot will show
whether the reading is the same before the invalidate.

### 12.3 New parameters (module `powervr_sgx-glmark-c.ko`)

| Parameter | Default | What it does |
|---|---|---|
| `sgx544_ta_close_flush` | **1** (was 0) | the store after the closing kick (§11.2) |
| `sgx544_ta_dcu_inval` | 1 | 0 leaves the first clear's `0x0810` invalidate and its wait out |
| `sgx544_ta_dcu_wait_cores` | 1 | each core's b7 cleared through its own `EVENT_HOST_CLEAR2` first, then done is b7 on the master **or** on every core; a done on the cores alone logs `ta: DCU invalidate done on every core, not the master` (rate-limited); 0 is the old master-only wait |
| `sgx544_ta_dcu_soft` | 0 | a wait that times out is logged and the scene goes on (no pass failure, no reset) |
| `sgx544_ta_dcu_log` | 0 | b0: before each invalidate, the master's `EVENT_STATUS2`, `CLKGATESTATUS`, `BIF_INT_STAT` and each core's `EVENT_STATUS2`/`CLKGATESTATUS`, then the wait's time and result |

At a time-out, the "before" snapshot and an "at the time-out" snapshot are
always logged (`ta: DCU invalidate before: ...`, `... at the time-out: ...`).
Then come the old status lines, unless `sgx544_ta_dcu_soft` is set. The time-out
line now reads `ta: DCU invalidate timed out`, not `ta: cache invalidate
timed out` (the TCU's `0x0808` wait keeps the old name).

### 12.4 The next runs (8)

The script is `scratchpad/gm-dcu/run.sh`. Each run loads `powervr_sgx-glmark-c.ko` with
the render image (features 0x82). Weston runs use `tools/tablet/weston-run.sh` with
`REUSE_MODULE=1`, as the bisect did.

| Run | Client | Parameters (else the defaults) | What it answers |
|---|---|---|---|
| e0 | simple-egl, 60 s | `dcu_wait_cores=0` | baseline with close_flush on: expect about 10 DCU time-outs, as w1 |
| e1 | simple-egl, 60 s | defaults | the fallback: no DCU time-out; `done on every core` lines count the master's lost bits |
| e2 | simple-egl, 60 s | `dcu_wait_cores=0 dcu_soft=1` | the time-outs counted, with no reset: does the scene draw right when b7 was missed? |
| e3 | simple-egl, 60 s | `dcu_inval=0` | is the invalidate needed? Watch for faults and wrong pixels |
| q4 | three quads: 2048x1536 and 800x600 (64 draws), and 1024x768 single, 16 frames each (the probe's limit, `PROBE_FRAMES_MAX`; first written as 48 and 200, which it rejects) | defaults | the quad probe with both fixes: no store time-out and no DCU time-out |
| g1 | glmark2 effect2d and pulsar under Weston | defaults | the score with both fixes |
| d1a | glmark2-es2-drm, no Weston, off-screen, 800x600 | defaults | glmark2 alone |
| d1b | as d1a | `close_flush=0` | close_flush against one process alone |

**How glmark2-es2-drm picks the card.** `--winsys-options drm-device=PATH`
names it. Unset, it scans udev for a `card*` whose parent has `boot_vga`
(PCI only, so none on the A31). It then tries `drmOpen()` on a list of
kernel driver names that includes `sun4i-drm` (the binary's strings). So the
default should find sun4i-drm's card. The script names it anyway, taking the
`card*` whose driver link is `sun4i-drm` from sysfs (card1 in the kmsro work,
`sgx544-mesa-plan.md` §6). It renders through kmsro on `renderD128`, as
kmscube does. It needs DRM master, so Weston must not be running; the
script checks.

**How to read them:**
- **If e1 has no DCU time-out and some `done on every core` lines**, the
  race is the cause and the fallback is the fix.
- **If e1 still times out,** look at the before-snapshot: are the cores' b7
  0 after the clear, and does it never come on either? Then the invalidate
  really stalls, and e2 and e3 say whether the scene can do without it.

### 12.5 Results (2026-12-17): the fix holds

| Run | Result |
|---|---|
| e0, old master-only wait | 5 resets, all DCU time-outs |
| e1, defaults | 0 resets; 2 `DCU invalidate done on every core, not the master` (master read 0) |
| e2, old wait, soft | 8 misses logged, no reset, no fault; the scenes went on |
| e3, no invalidate | clean (no reset or fault), but no pixel check was made |
| q4r, the three quads at 16 frames each | all PASS (red at first, centre and last pixel), no time-out |
| g1, glmark2 under Weston, effect2d and pulsar 5 s each | Score 36 (effect2d 53 FPS, pulsar 21 FPS), no reset |
| d1a, glmark2-es2-drm off-screen on `/dev/dri/card1` | Score 26 (effect2d 31 FPS, pulsar 23 FPS), no reset |
| d1b, as d1a with `close_flush=0` | Score 26, no reset (one process alone doesn't need it) |

What they show:

- **The race of §12.2 is the cause.** e1's two fallbacks are b7 found on
  both cores after the wait had cleared them first, so they are this
  invalidate's done bits, with the master's lost. In e2 the scenes after each
  miss ran on with no fault and no later stall, so the invalidate had
  completed; only its done bit was gone.
- **Clearing the cores first is needed.** The before-snapshots (e2) show the
  master's `EVENT_STATUS2` at 0 and both cores' at `0xa0`, b7 already set
  before the invalidate starts. A wait that took the cores' b7 without
  clearing it would pass on stale bits.
- **`CLKGATESTATUS` before the invalidate** reads `0x01000080` (master) or 0,
  on core 0 `0x01000080`, `0x01000880` or `0x00000880`, and on core 1
  always 0. It reads 0 everywhere at the time-out. So nothing points to a gated clock stalling the invalidate.
- **The resets glmark2 showed are gone** with both fixes on (g1, d1a), and
  the scores, 36 under Weston and 26 off-screen on DRM, are the first clean
  ones.
- **The invalidate itself stays on.** e3 shows that leaving it out didn't
  break a 60 s simple-egl run. Without a pixel check, that is no reason to
  drop it.
- Defaults now: `sgx544_ta_close_flush=1`, `sgx544_ta_dcu_wait_cores=1`,
  `sgx544_ta_dcu_inval=1`, `sgx544_ta_dcu_soft=0`.
