# ukernel: an open SGX545 microkernel

The open replacement for Imagination's USSE microkernel (the "EDM"). Written
from the behavioral spec in `docs/UKERNEL.md` — what the DDK microkernel
*does*, reproduced in our own code and layout — never translated from its
bytes.

| file | what |
|---|---|
| `ukernel.py` | the microkernel in USSE assembly (entries as labels; register-programming tables = docs/UKERNEL.md §7) |
| `build.py` | assembles it with `sgx-asm` (built from `sgx.xml` by `sgx-asm.sh`; `SGX_ASM` points at it) into the firmware image, plus a JSON manifest of entry byte-offsets |
| `test_emu.py` | drives each entry through the offline emulator (`tools/ukernel/`) and asserts docs/UKERNEL.md's behavior; no GPU, no trace |
| `run_ours.py` | runs ours through a whole frame and lists the core registers it programs, per phase |
| `usse2.py` | the USSE2 layer: the handlers' text for `sgx2-asm` (SGX544), and the forms it refuses |
| `test_usse2.py` | offline checks of the SGX544 image (gaps refused, moe, end flag, branch targets, patch site) |
| `stores.py` | memory stores per handler in one task (the SGX544's ten-store limit) |
| `build.sh` | build + test |

    ukernel/build.sh                                    # build + the no-dependency tests
    python3 ukernel/run_ours.py TRACE                   # the registers a frame programs

`TRACE` is a pvrtrace log (a DDK capture, or a `tools/gen` `frame-fake -t`
run, which builds on any machine). `srvinit` will grow a mode that loads this
image and takes its entry offsets from the manifest, with the host-kick table
set to the identity (so a command's `ui32ServiceAddress` is its type);
`docs/SRVINIT.md` covers the DDK build's fixed constants ours replaces. The
build outputs are generated, not committed.

## State

Implemented and validated offline (no hardware):

- **event entry** — the one task the bare-DOUTU event program starts. It loads
  the control-block base from a loader-patched limm, populates the four `sa`
  the handlers use (self / host-control / CCB-control / kernel-CCB), and
  dispatches on `ui32InitStatus` and `EUR_CR_EVENT_STATUS` (host kick → kick,
  TA finished → ta_finished, 3D end → render_done). Every handler is a branch
  target of this one task;
- **init** — reached from the event entry (sa populated). Clean boot sets
  `ui32InitStatus`; **recovery** re-init (the host control block's HWR bit set)
  first discards the surviving kernel CCB (read offset := write offset) and
  empties the render-in-flight list (docs/UKERNEL.md §5a — the double-lockup fix);
- **host-kick dispatch** — reads the kernel CCB command, dispatches on its
  type (our host-kick table is the identity);
- **TA kick** — derives the TA command, render details, PB descriptor and RT
  entry from the context and the client CCB, points the BIF at the context's
  page directory, invalidates the caches and **waits** for the done bits,
  programs the parameter-buffer registers, loads the DPM state/control and
  **waits** for the free list, programs the TE/macrotile/screen and RT
  registers (41 struct-sourced), then starts the TA;
- **TA finished** — walks the TA command's status-value list (count at
  command+0x5c, `{address, value}` pairs from +0x118) and writes each value to
  its sync-heap address (the counters the host and next client wait on);
- **3D start** — programs the ISP/PBE 3D state from the render details (61
  struct-sourced registers), invalidates the 3D-side caches and **waits**,
  then starts the 3D;
- **render done** — the TA3D destination sync update (`*complete = pending+1`
  for the sync the host/replay polls on) and the write-ops reset, then the
  host-interrupt tail (`SW_EVENT`).

`run_ours.py` confirms ours programs **every** struct-sourced core register
with the same value as the DDK, per phase, for four frames (the reference DDK
capture and three `frame-fake` scenes: default, a 320×200 clear+color, and a
depth test), and that the TA status-value writes to the sync heap match the
DDK's (7 on the reference capture).

Not yet reproduced (the next increments, each needs its own validation): the rest
of the render teardown the DDK does
at 3D-end (its other sync-category list walks, the parameter-buffer free-list
return, the render-in-flight list and context refcount — these need the
control-block bookkeeping a multi-render scheduler keeps; ours does the one
destination-sync write a single replayed frame is polled on), transfers,
cleanup, power, and the `srvinit --ours` loader. Nothing runs on hardware until
a full frame's completion path is reproduced offline and the box + recovery
method are chosen.

## Building

One command, no external dependencies — only CPython (3.7 or newer; dict
insertion order, which the manifest relies on, is guaranteed from 3.7):

    ukernel/build.sh                 # assemble + run the no-GPU emulator tests

or just the assemble step:

    python3 ukernel/build.py [OUT.bin] [MANIFEST.json]

The build is **reproducible**: `sgx-asm` and the label resolution write no timestamps,
host paths or randomness, so the same source produces byte-identical `.bin` and
`.json` on any machine and any supported Python. `UK_BUILD_ID` sets the manifest
`build_id` (default `dev`); set it to the commit for a release. The outputs
(`<core>_ukernel.bin`, its `.bin.pat`, and the `.json` manifest) are
generated, not committed.

## Per-core images

The microkernel programs the SGX core registers for one specific SGX5xx variant
(the register-programming tables are docs/UKERNEL.md §7). `ukernel.py`'s
`CORE_NAME` names that core — `sgx545`, the GPU in the Intel Atom CE5300 — and
build.py names the output binary and the manifest `core` field from it, so a
build for another core (e.g. `sgx540`, `sgx531`) produces a distinctly-named
image and the two never collide. Porting to another SGX5xx core means a
core-specific source and its own `CORE_NAME`; the loader selects the image by
core.

## USSE2: the SGX544 image

`cores/sgx544.py` is the SGX544MP2 of the Allwinner A31, from
`docs/porting/cores/sgx544-a31.md` and `sgx544-a31-plan.md` (stage 5); its
values carry their tags (K, C, D, G, U), and the TA, 3D and DPM registers,
unknown on this core, are the SGX545's until stages 6 and 7. Its `ISA` is
`usse2`, so `build.py sgx544` passes the handlers' text through `usse2.py` and
assembles it with `sgx2-asm` (built beside `sgx-asm` by `sgx-asm.sh`). The
handler logic is the same source as the SGX545's.

The event entry is two tasks on the SGX544 (`EVENT_EMIT` in `cores/sgx544.py`;
the SGX545 keeps one). A task the event PDS starts may make only ten memory
operations, loads and stores alike, and a task started by `emit` with bit 24 of
its control word clear has no such limit (`docs/porting/cores/sgx544-a31.md`,
"Ten memory operations per event task"). So `event` makes none: `limm r0,
#0x00800900`, `limm r2` with the emitted PDS program's address >> 4 (the
`emitpds` patch site), `limm r4, #0`, `emit`, `00000000 fa440700` (without it the emitted task never
starts; what it does is unknown), `nop [end]`. Every other task end gets
`fa440700` before its `nop [end]` too (without it the core starts no further
event task until a reset). The loader writes
that PDS program (data `DOUTU0 DOUTU1 0 0`, code `07000185 af000000`, 16-byte
aligned; DOUTU0 = the `worker` entry in 8-byte instructions << 4 | 0xf,
DOUTU1 = 1), and `worker` is the SGX545's event entry, unchanged.

`usse2.py` keeps what `sgx2.xml` encodes (`docs/porting/cores/usse2-isa.md`;
`emit`, `fa440700`, `ldr` and `str` included), rewrites `ba LABEL` to the relative
`br`, `mov d, s` to `or d, s, #0` and `ldr rD, #i` to `ldr r14, #i; wdf; or rD, r14, #0`
(`ldr`'s field counts register pairs), drops `phas.i`, and refuses the forms
no USSE2 word is known for: `idf`, `setl`, `savl`. The SGX544 build leaves
`setl`/`savl` out (`SAVE_LINK`), so only `idf` remains, and a build names it:

    SGX_ASM=DIR/sgx-asm UK_USSE2_GUESS=idf python3 ukernel/build.py sgx544 out.bin out.json
    UK_USSE2_GUESS=idf=drop ...     # idf left out, wdf alone

A guessed form is encoded as the SGX545 encodes it (`sgx-asm`), and the
manifest lists each with its use count (`guesses`): such an image is for
testing those guesses on the board, nothing more. `test_usse2.py` checks the
image offline; `stores.py sgx544` prints the loads and stores each handler
makes in one task (the fact sheet, "Ten memory operations per event task"):
with `EVENT_EMIT` the event task makes none and the worker is not limited.

**Which assembler.** The SGX544 images in use (md5 90bcc527, 8136e31a) were first built with an
`sgx2-asm` of 2026-12-11. From f596583e (2026-12-14) on the assembler took every `test` to
count register pairs and refused odd registers; an image built from source changed to suit it
would have tested the wrong registers. The hardware counts pairs for the float ops alone
(`docs/porting/cores/usse2-isa.md`, "Register numbering by class"; `UK_TEST_PROBE=1` builds the
image that asks it). With the rule corrected the current assembler builds both images again,
byte for byte, from this source, with
`UK_XFER_CONST_DROP=0x63c,0x480 UK_TA_FINISH_GUARD=1 UK_USSE2_GUESS=idf`, and for 8136e31a
`UK_HOST_TA_EVENTS=1`, packed with features 0x82 and 0x182.

For the first transfers (the plan's stage 6) the SGX544 image's cache waits are
bounded (`WAIT_BOUND`): a wait that gives up leaves its number (the `_waitN`
label in the manifest) at control block +0xa0, a count at +0xa4 and the last
value it polled at +0xa8, and goes on. `k_transfer` leaves `PDS_EXEC_BASE`
out (`XFER_PDS_EXEC_BASE`) and every `BIF_BANK0` value has the core's EDM
index (`BANK0_EDM`, 7). Build variants of the SGX544 image:

| variable | effect |
|---|---|
| `UK_INV_DONE_3D`, `UK_INV_DONE_TA` | the invalidate-done masks the waits spin on (default 0x5 for the 3D side, from the board; the SGX545's TA mask) |
| `UK_3D_KICK_BANKS` | `k_transfer` writes the 3D kick at 0x0428 plus each of these offsets (default `0`; e.g. `0,0x4000,0xc000`), as `str` indexes into the 64 KiB window: whether an index past 0xfff reaches another bank is unknown |
| `UK_WAIT_BOUND` | polls before a wait gives up (default 0xffff; 0: unbounded, as the SGX545's) |
| `UK_XFER_PDS_EXEC_BASE=1` | `k_transfer` writes 0x0ab8 from command word 15 (for the driver's `probe_pds_event_offset=1`) |
| `UK_XFER_EXTRA` | more `reg:word` pairs `k_transfer` programs after words 0-16 (default none; e.g. `0x41c:43,0x420:44` sends command words 43 and 44, which the driver's `probe_xfer` sets, to two ISP registers a render writes: no effect on the board, 2026-12-11). The SGX545 has none |

## Feature bits

The manifest's `features` word (and the image header a packaging tool writes
from it) declares the capabilities the loader must assume. Bits:

| bit | name | meaning |
|---|---|---|
| 0 (0x1) | `CLEANUP_V2` | the DDK's two-phase resource cleanup. **This image does NOT set it** — this microkernel uses a simpler defer-and-hold cleanup, so the loader must not expect the v2 protocol. |
| 1 (0x2) | `SECURE` | the background-object PDS block is written by the host (CPU) at submit, not by the microkernel's event-driven module, so the loader can isolate each client address space from the firmware's own heaps instead of mapping them into every context. Set by default. |
| 4 (0x10) | `VIS_RESULTS` | (SGX545) at each render's completion the microkernel adds the ISP's eight visibility counters to the result block the render details name, so occlusion queries count in hardware. Set by default; the SGX545's `UK_FEATURES` default is 0x12. |
| 7 (0x80) | `RENDER_3D` | the image runs `CMD_RENDER_3D` (8): a render job's 3D in the render form, kicked in a render's order (0x043c's handshake after the invalidates) and completed on both EVENT_STATUS b18 and b0 (the SGX544 image, `cores/sgx544.py`, `RENDER_3D_FORM`). The driver sends it only to an image that declares it. |

A loader keys its behavior on these bits, not on the build id, so an image can
state exactly which protocol it implements. The upstream DRM driver loads only
images that declare `SECURE` (bit 1) unless a compat config is set, so a
feature-0 image is a dev/test-only build; the default build sets `SECURE` so it
is the upstream-loadable one.

## Manifest fields

`build.py` writes a JSON manifest beside the binary:

| field | meaning |
|---|---|
| `core` | the SGX core this image targets (see Per-core images) |
| `version` | microkernel interface version, `major.minor` |
| `features` | the feature-bit word (see Feature bits) |
| `build_id` | a free-form build identifier (`UK_BUILD_ID`, default `dev`) |
| `bytes`, `instructions` | image size and instruction count |
| `entries` | byte offset of each entry/label the loader points its PDS programs and host-kick table at |
| `patches` | byte offset of each `limm` site the loader fills at load (e.g. `ctlblk`, the control-block base; on the SGX544 `emitpds`, the emitted PDS program's address >> 4) |
| `isa`, `guesses` | a USSE2 image only: `usse2`, and each form built from a guess with its use count and how (`sgx545` or `drop`) |

## License

MIT OR Apache-2.0, at your option (`LICENSE` holds both texts); every source
file carries an `SPDX-License-Identifier: MIT OR Apache-2.0` header. The
Apache-2.0 option carries an explicit patent grant, which linux-firmware's
LICENSE-CRITERIA (section 3.1) asks of a firmware license.
