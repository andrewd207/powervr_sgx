# SPDX-License-Identifier: MIT OR Apache-2.0
# Copyright © 2026 Andrew Haines
"""Per-core microkernel configuration for the SGX544MP2 of the Allwinner A31
(docs/UKERNEL-TOOLING.md §3; the bring-up plan's stage 5,
docs/porting/cores/sgx544-a31-plan.md).

Sources: the fact sheet docs/porting/cores/sgx544-a31.md and the plan, whose
tags each value carries: K (the A31 DDK's GPL/MIT kernel headers), C
(confirmed on the A31 board, with its date), D (derived), G (a guess), U
(unknown). Where the plan has nothing for this core, the SGX545's value stands
in and is marked U: those registers (TA, 3D, DPM, ISP, PBE) belong to stages 6
and 7, and no TA, 3D or transfer command may reach this image until they are
known.

The core is USSE2 (ISA = "usse2"): build.py assembles the handlers through
sgx2-asm with the per-ISA layer in usse2.py, which refuses every form with no
known USSE2 encoding unless a build names it in UK_USSE2_GUESS.

The microkernel runs on core 0, the core the event PDS starts (the fact sheet,
"The first task ran"). Which of the four register banks its ldr/str reach is
U: the offsets below are a core bank's, which is a guess.
"""
# The host interface is not the core's: the control block, the host control
# block, the kernel CCB command and the client commands are the layout the
# driver writes (drm/powervr_sgx/pvrsgx_fwif.h) and the microkernel reads, the
# same on every core. Take it from the SGX545's file; everything after this
# import that names a register or an event bit is this core's.
import os

from cores.sgx545 import *  # noqa: F401,F403
from cores import sgx545 as _sgx545

CORE_NAME = "sgx544"
ISA = "usse2"
MISC_CORE = 544              # get-misc-info's core number

# ---- identification (K; C 2026-12-10: 0x01191201, 0x00010105 in every bank)
CR_CORE_ID = 0x20
CR_CORE_REVISION = 0x24

# ---- events -----------------------------------------------------------------
# The status/enable/clear pairs keep the SGX545's offsets (plan §1.2,
# "Unchanged", K). EVENT_STATUS read and EVENT_HOST_CLEAR written on the board
# (C 2026-12-10).
CR_EVENT_STATUS = 0x12C
CR_EVENT_HOST_CLEAR = 0x134
CR_EVENT_STATUS2 = 0x118
CR_EVENT_HOST_CLEAR2 = 0x114
# EVENT_TIMER: b24 enables, b0-23 the period (K); the timer raises
# EVENT_STATUS b29 (C 2026-12-10).
CR_EVENT_TIMER = 0xACC
EVENT_TIMER_ENABLE = 0x01000000
EVENT_TIMER = 0x20000000
# SW_EVENT, EVENT_STATUS b14: what the stock interrupt handler services and the
# only host enable the stock init sets (K, and the stock script part 2). Whether
# the EDM's write of it in core 0 reaches the host interrupt, which is enabled,
# read and cleared through bank 0 (C 2026-12-10), is U.
SW_EVENT = 0x4000
# EVENT_STATUS2 DCU_INVAL is b7 here (b10 on the SGX545; plan §1.2, K).
DCU_INVALID = 0x80
# The other EVENT_STATUS bits the event entry acknowledges and dispatches on
# (0x1, 0x6, 0x1000, 0x2000, 0x40000, 0x800000) are written as literals in
# ukernel.py. The plan gives EVENT_STATUS "as the SGX545 except
# TCU_INVALCOMPLETE b26 and OTPM_LOADED b21" (K), so they stand; their units
# are stage 6 and 7 work.

# ---- caches -----------------------------------------------------------------
# BIF: no INVALDC or FLUSH in BIF_CTRL; BIF_CTRL_INVAL (0x0c34) has ALL b3 and
# PTE b2, and the DDK invalidates the directory cache there when the register
# exists (plan §1.2 and §1.4, K). Whether it clears itself, and so whether the
# 0 written after the pulse matters, is U.
CR_BIF_INVAL = 0xC34
BIF_INVAL_PD = 0x8
BIF_INVAL_PT = 0x4
# The DDK's reset writes BIF_CTRL_INVAL = ALL and never 0 after it (kernel/src
# sgxreset.c); a stock transfer's cores read 8 there. UK_BIF_INVAL_HOLD=1 builds
# the pulses without the 0 (default: 0 after, the image unchanged).
BIF_INVAL_HOLD = os.environ.get("UK_BIF_INVAL_HOLD", "0") != "0"
# No MADD: the SGX544's clock gating names no MADD unit and its EVENT_STATUS b26
# is TCU_INVALCOMPLETE (plan §1.2, K). How this core invalidates its data cache
# (the DCUs) from the microkernel is U, so a command's INVAL_DATA does nothing
# here and the TA/3D invalidates skip the MADD.
HAS_MADD = False
CR_MADD_INVAL = None
MADD_INVAL_BIT = None
EV_MADD_DONE = None
# PDS_INV0/1 (TA and 3D side) and PDS_INV_CSC keep their offsets (K).
CR_PDS_INV0 = 0xAD0
CR_PDS_INV1 = 0xAD4
CR_PDS_INV_CSC = 0xAE0
# USE cache invalidate: not in the plan's lists. U, the SGX545's.
CR_USE_INVAL = _sgx545.CR_USE_INVAL
# The invalidate-done status and its acknowledge, and the done masks the waits
# spin on (the bounded waits): U, the SGX545's. Stage 6 finds the 3D side's
# (plan stage 6: "the 3D-side invalidate-done mask").
CR_INV_DONE = _sgx545.CR_INV_DONE
CR_EVENT_HOST_CLEAR_0x140 = _sgx545.CR_EVENT_HOST_CLEAR_0x140
# UK_INV_DONE_TA / UK_INV_DONE_3D build an image with other masks.
INV_DONE_TA = int(os.environ.get("UK_INV_DONE_TA", "0"), 0) or _sgx545.INV_DONE_TA
# The 3D side's: 0x138 reads 0x5 when the SGX545's 0x4b never comes (the fact
# sheet, "First transfers", C 2026-12-11).
INV_DONE_3D = int(os.environ.get("UK_INV_DONE_3D", "0"), 0) or 0x5
# So the waits are bounded here: after WAIT_BOUND polls a wait goes on, and
# leaves its number at control block +0xa0 (the `_waitN` label in the
# manifest), a count at +0xa4 and the last value it polled at +0xa8, which
# shows the bits this core sets (first-output.md, "What a core needs to get
# right"). Words 0x28-0x2a are no other use's. UK_WAIT_BOUND=0 builds the
# unbounded waits.
WAIT_BOUND = int(os.environ.get("UK_WAIT_BOUND", "0xffff"), 0)
WAIT_TIMEOUT_WORD = 0x28

# The cache units' control registers, 0x0800-0x0818 (the fact sheet, "Cache
# units", G: to test). The DCU invalidate: 0x0810 = 1, then EVENT_STATUS2 b7, cleared
# through EVENT_HOST_CLEAR2. The TCU's: 0x0808 = 1, then EVENT_STATUS b26,
# cleared through EVENT_HOST_CLEAR. Then 0x0a08 = 1, with no done bit.
DCU_INVAL = (0x810, CR_EVENT_STATUS2, DCU_INVALID, CR_EVENT_HOST_CLEAR2)
TCU_INVAL = (0x808, CR_EVENT_STATUS, 0x04000000, CR_EVENT_HOST_CLEAR)
CACHE_INVAL_LAST = 0xa08
# With the DCU on (0x0814 = 0xffff, the driver's sgx544_dcu=1) the
# microkernel's loads go through it, and host-written words (the kernel CCB's
# offsets, the commands) read stale unless it is invalidated first: each event
# task invalidates it before its first load, and k_transfer invalidates DCU,
# TCU and 0x0a08 before the 3D kick. The waits are bounded (WAIT_BOUND), so
# with the DCU off and no done bit the task still goes on. UK_DCU_INVAL=0
# builds the image without either.
EVENT_DCU_INVAL = XFER_CACHE_INVAL = os.environ.get("UK_DCU_INVAL", "1") != "0"
# 0x0a74, a pixel/PDS-side configuration register (init 0x00208200, the
# driver's sgx544_init_a74=1): each transfer replaces its bits 22-25 with
# those of command word 101 (+0x194), the rest kept (G, to test; the fact
# sheet, "Cache units"). The SGX545's field is b22-26.
XFER_A74_FIELD = 0x03c00000
XFER_A74_MASK_CMD = True

# ---- init -------------------------------------------------------------------
# init writes nothing to the DPM here: the SGX545's load-select and slot-select
# registers are U on this core. The event timer init arms is above.
INIT_ZERO_REGS = []
INIT_DPM_CLEAR = []
# init_set's control-block zero stores are left out: the driver zeroes the
# whole block before every start (pvrsgx_fw.c, ta3dctl_fill()), so they are
# redundant. They were left out first because a task the event starts makes
# only ten memory operations; with EVENT_EMIT the handlers no longer run in
# that task, and the stores stay out because they do nothing.
INIT_SKIP_CB_ZERO = True

# ---- the event entry: two tasks ---------------------------------------------
# A task the event PDS starts may make only ten memory operations, loads and
# stores alike; the eleventh stalls it. A task started by `emit` with bit 24
# of the control word clear has no such limit (C 2026-12-11: 60 stores landed
# in order). The fact sheet, "Ten memory operations per event task", and
# usse2-isa.md (emit, the DOUTU entry unit, loads and the limit).
#
# So the event task makes no memory operation: r0 = EMIT_CTRL, r2 = the
# emitted PDS program's address >> 4 (loader-patched, `emitpds`), r4 = 0,
# `emit`, the word `00000000 fa440700` (without it the emitted task never
# starts; what it does is U), `nop [end]`. The PDS program (four data words DOUTU0 DOUTU1 0 0,
# then DOUTU and halt, 16-byte aligned; the loader writes it) starts the
# `worker` label, which is the SGX545's event entry unchanged: the control-
# block load, the init check, the dispatch and the handlers.
EVENT_EMIT = True
# Bit 24 clear (no limit); bits 8-12 nonzero, needed for a task to start at all
# (0x900 is what ran; their meaning is U); bit 23 changed nothing seen (C).
EMIT_CTRL = 0x00800900

# No USSE2 word is known for savl/setl; k_ta's call to do_ta doesn't need them
# (k_ta is never inside a call), so they are left out here.
SAVE_LINK = False

# Every task end gets 00000000 fa440700 before nop [end] (usse2.py; the fact
# sheet, "One event task per reset without fa440700"), and every ldr loads the
# pair r14/r15, then wdf, then a copy (usse2.py; usse2-isa.md, ldr (immediate)).

# ---- TA, 3D, DPM and transfers: U, the SGX545's (stages 6 and 7) ------------
CR_TA_KICK = _sgx545.CR_TA_KICK
CR_3D_KICK = _sgx545.CR_3D_KICK
CR_DPM_STATE = _sgx545.CR_DPM_STATE
CR_DPM_CONTROL = _sgx545.CR_DPM_CONTROL
CR_DPM_FL_MODE = _sgx545.CR_DPM_FL_MODE
CR_DPM_TA_FL = _sgx545.CR_DPM_TA_FL
CR_DPM_3D_FL = _sgx545.CR_DPM_3D_FL
CR_DPM_OOM = _sgx545.CR_DPM_OOM
CR_DPM_LOADSEL = _sgx545.CR_DPM_LOADSEL
CR_OTPM = _sgx545.CR_OTPM
CR_TPC = _sgx545.CR_TPC
TA_PB = _sgx545.TA_PB
TA_TE = _sgx545.TA_TE
TA_RT = _sgx545.TA_RT
TA_RD = _sgx545.TA_RD
D3_RD = _sgx545.D3_RD
D3_CONST = _sgx545.D3_CONST
T3_CMD = _sgx545.T3_CMD
T3_CONST = _sgx545.T3_CONST
# The SGX545's transfer writes 0x043c = 1 (T3_CONST); during a stock SGX544
# transfer 0x043c reads 0 throughout (O, sgx544-a31.md). UK_XFER_43C=v builds
# an image that writes v there instead, UK_XFER_43C=none one that leaves it
# alone (default 1, as the SGX545).
_x43c = os.environ.get("UK_XFER_43C", "1")
if _x43c == "none":
    T3_CONST = [t for t in T3_CONST if t[0] != 0x43c]
elif int(_x43c, 0) != 1:
    T3_CONST = [(r, int(_x43c, 0) if r == 0x43c else v) for r, v in T3_CONST]
# A stock render kick writes 0x063c = 2 and computes 0x0480; the SGX545's
# transfer writes both 0 (T3_CONST). UK_XFER_CONST_DROP="0x63c,0x480" builds an
# image that leaves the listed registers alone, so that the driver's
# probe_xfer_regs sets them (default none dropped, the image unchanged).
_xdrop = {int(r, 0) for r in os.environ.get("UK_XFER_CONST_DROP", "").split(",") if r}
T3_CONST = [t for t in T3_CONST if t[0] not in _xdrop]
# k_transfer programs the SGX545's T3_CMD registers here (G: the same offsets;
# 0x4c4 is an offset from BIF_3D_REQ_BASE as there, C), but not
# PDS_EXEC_BASE (0x0ab8), which the SGX544 header doesn't have (plan §1.2) and
# writing which changed nothing; 0xa5c takes a full device address (the fact
# sheet, "First transfers", C 2026-12-11). UK_XFER_PDS_EXEC_BASE=1 builds it
# back in, for the driver's probe_pds_event_offset=1.
XFER_PDS_EXEC_BASE = os.environ.get("UK_XFER_PDS_EXEC_BASE") == "1"
# BIF_BANK0's EDM index: the last directory list, 7 of 8 (the driver's reset
# writes the same, pvrsgx_dirlist_edm()); TA b4-7 and 3D b12-15 as the SGX545's
# (plan §1.2, K).
BANK0_EDM = 0x7
# k_transfer's 3D kick (0x0428), by default as the other registers: the plain
# index, whichever bank that reaches. UK_3D_KICK_BANKS="0,0x4000,0xc000" also
# writes it at those offsets added to 0x0428 (0x4428 the master's copy, 0x8428
# core 0's, 0xc428 core 1's), as str indexes 0x110a, 0x210a, 0x310a: str's
# index has 14 bits, so it spans the whole 64 KiB window, but whether an index
# past 0xfff reaches another bank or wraps into the same one is U.
XFER_3D_KICK_BANKS = [int(b, 0) for b in os.environ.get("UK_3D_KICK_BANKS", "0").split(",")]
for _b in XFER_3D_KICK_BANKS:
    if _b % 0x4000 or not 0 <= _b < 0x10000:
        raise ValueError(f"UK_3D_KICK_BANKS: {_b:#x} is not a bank (0, 0x4000, 0x8000, 0xc000)")
# EVENT_STATUS2 b3 (TRIG_3D) stays set through our transfer; a stock transfer
# never shows it at 27 us sampling (O, sgx544-a31.md). UK_XFER_ACK_TRIG3D=1
# builds an image whose k_transfer waits for it after the 3D kick and clears it
# through EVENT_HOST_CLEAR2 (default off).
XFER_ACK_TRIG3D = os.environ.get("UK_XFER_ACK_TRIG3D") == "1"
# k_transfer's 3D start is the SGX545's 0x0428 = 1 (U here). UK_3D_START=reg:word builds an
# image that, after the BIF routing, writes reg = transfer command word `word` (43 or 44,
# set by the driver's probe_xfer) as the last write, instead of the 0x0428 kick;
# UK_3D_START_KEEP=1 keeps the 0x0428 kick before it (default off, the image unchanged).
XFER_3D_START = None
if os.environ.get("UK_3D_START"):
    _r, _w = (int(x, 0) for x in os.environ["UK_3D_START"].split(":"))
    if _r % 4 or not 0 <= _r < 0x4000 or _w not in (43, 44):
        raise ValueError("UK_3D_START: reg:word, reg < 0x4000 4-aligned, word 43 or 44")
    XFER_3D_START = (_r, _w)
XFER_3D_START_KEEP = os.environ.get("UK_3D_START_KEEP") == "1"
# ta_finished follows the open scene's render details and TA command (SC_RD,
# SC_CMD); with no TA of the microkernel's in flight those are 0 and it writes
# and reads page 0. A TA the host runs itself before a job leaves TA_FINISHED
# set where the microkernel's dispatch reads it. UK_TA_FINISH_GUARD=1 builds an
# image whose ta_finished ignores a finish with SC_TAFLIGHT clear (default
# off, the image unchanged).
TA_FINISH_GUARD = os.environ.get("UK_TA_FINISH_GUARD") == "1"
# UK_HOST_TA_EVENTS=1: the events of the TA are the host's, which runs it: TA_FINISHED (b13),
# out of memory (b1, b2) and TA_TERMINATE (b12). The dispatcher neither acknowledges nor handles
# them, so that a timer task can't take one the host waits for. The driver has to keep them from
# starting the event program (FEATURE_HOST_TA_EVENTS): one left set would start it without end.
# Pages freed (b0) stays the microkernel's. For the host's TA only, not CMD_TA. Default off,
# the image unchanged.
HOST_TA_EVENTS = os.environ.get("UK_HOST_TA_EVENTS") == "1"
# k_transfer also writes command words 43 and 44 (+0xac, +0xb0; the driver's
# probe_xfer sets them) to registers, values to test. On the SGX545 those words
# are the shared part (syncs), no register's, and no doc names a register for
# them here (U). UK_XFER_EXTRA="reg:word,..." adds the pairs (default none).
# 0x41c:43,0x420:44 (ISP words a render's 3D start writes, UKERNEL.md §7) made
# no difference to the stopped transfer (C 2026-12-11), so it is off.
XFER_EXTRA = []
for _p in os.environ.get("UK_XFER_EXTRA", "").split(","):
    if not _p:
        continue
    _r, _w = (int(x, 0) for x in _p.split(":"))
    if _r % 4 or not 0 <= _r < 0x4000 or not 17 <= _w < 112:
        raise ValueError(f"UK_XFER_EXTRA: {_p} is not reg:word (reg < 0x4000, 4-aligned; word 17-111)")
    XFER_EXTRA.append((_r, _w))

# ---- the render form of the 3D kick (C 2026-12-15, round 20) -----------------
# A render job's 3D (a TA scene's, not a copy's) comes as its own kernel CCB
# command, CMD_RENDER_3D, with the same transfer command and context as
# CMD_TRANSFER; k_render3d runs it. It differs from k_transfer's in the order a
# working render's 3D kick has (O, sgx544-a31.md, rounds 18-20): the 3D's
# registers first (T3_CMD; never 0x063c, 0x0480 or 0x043c, which the host's
# DPM steps own), then the cache invalidates 0x0a08, 0x0ad4, 0x0ae0, then
# 0x043c = 1, a wait for 0x0138 & 5, acknowledged in 0x0140, then 0x050c from
# 0x0408, the BIF routing and the start. The render completes only when both
# EVENT_STATUS b18 (end of render) and b0 (the DPM's 3D memory freed) have come,
# in either order; then, if 0x063c is set, it is committed once more (0x06a4 = 1,
# EVENT_STATUS b0) and cleared, and 0x0658 is put back to 0 (ours: a copy runs
# with it 0). The host's DPM steps (move, 0x063c = 2 and its commit, 0x0658 = 1)
# stay in the driver, at the TA pass's hand-over. The image declares it with
# feature bit 7 (FEATURE_RENDER_3D), so a driver sends CMD_RENDER_3D only to
# an image that has it.
RENDER_3D_FORM = True
CMD_RENDER_3D = 8
# The control block's +0xac: the halves the render form still waits for
# (0: none in flight). A free word: no other use's.
SC_XFER_RENDER = 0x2b
XR_WAIT_END = 0x1            # EVENT_STATUS b18 still to come
XR_WAIT_FREE = 0x2           # EVENT_STATUS b0 still to come
XR_WAIT_BOTH = XR_WAIT_END | XR_WAIT_FREE
XR_KEEP_ALL = 0xffffffff      # a keep mask that clears no half
# The control block's +0xb0 and +0xb4, free words: the render form's count of
# EVENT_STATUS b0 acknowledged since the kick, and of those that came after b18.
# A render that frees each macrotile's pages as it finishes it would show one b0
# per macrotile (round 26).
SC_XR_FREE_ACKS = 0x2c
SC_XR_FREE_AFTER_END = 0x2d
# The control block's +0xf0, free: 0x063c as the render form's b18 handler read
# it, after the ISP poll's count in the high half (round 27).
SC_XR_END_LOG = 0x3c
XR_END_LOG_COUNT_SHIFT = 16
# UK_XR_FREE_AFTER_END=1: the render form completes only on a b0 that comes
# after b18 (b18 re-arms the wait for b0), not on both halves in either order.
XR_FREE_AFTER_END = os.environ.get("UK_XR_FREE_AFTER_END") == "1"
# UK_XR_RELEASE_AT_END=1: the 3D keeps its pages until the render has ended. The kick
# sets 0x063c to 0, the render form waits for b18 alone, and then writes 0x063c = 3 and
# commits it, which returns the pages all at once, the order the hardware's own
# microkernel has (O). Declared as a build variant (FEATURE_XR_RELEASE_AT_END).
# UK_TA_FINISH_CHAIN=1, with UK_TA_FINISH_GUARD=1: a TA_FINISHED of the host's own TA doesn't end
# the event task when the same snapshot has another event. The dispatcher has acknowledged a
# render's end with it, which was lost: with TA/3D overlap the two can come together, and the
# 3D then never completed.
TA_FINISH_CHAIN = os.environ.get("UK_TA_FINISH_CHAIN") == "1"
EV_AFTER_TA = 0x40000 | 0x800000 | 0x1 | 0x6 | 0x1000   # what the dispatcher tests after TA_FINISHED
# UK_HOST_EVENTS=1, with UK_XR_RELEASE_BY_HOST=1: the TA's and the DPM's events are the host's,
# which runs the TA and returns the 3D's pages: TA_FINISHED, pages freed (b0), out of memory
# (b1, b2), TA_TERMINATE (b12). The dispatcher neither acknowledges nor handles them; a timer
# task did, so that the host's wait for one never ended. The driver doesn't let them start the
# event program either (FEATURE_HOST_EVENTS).
HOST_EVENTS = os.environ.get("UK_HOST_EVENTS") == "1"
XR_RELEASE_AT_END = os.environ.get("UK_XR_RELEASE_AT_END") == "1"
# UK_XR_RELEASE_BY_HOST=1: as above, but the microkernel never returns them: the kernel
# driver does, before its next hand-over, with neither a TA nor a 3D running. The driver
# has to know it (FEATURE_XR_RELEASE_BY_HOST).
XR_RELEASE_BY_HOST = os.environ.get("UK_XR_RELEASE_BY_HOST") == "1"
assert not (XR_RELEASE_AT_END and XR_RELEASE_BY_HOST), "one release of the 3D's pages"
assert XR_RELEASE_BY_HOST or not HOST_EVENTS, "UK_HOST_EVENTS needs UK_XR_RELEASE_BY_HOST"
DPM_063C_KEEP = 0            # the 3D returns no page
DPM_063C_RELEASE = 3         # it returns them: at the commit, with no 3D running
EV_RENDER_END = 0x40000      # EVENT_STATUS b18, the end of a render
EV_DPM_3D_FREE = 0x1         # EVENT_STATUS b0, the DPM's 3D memory freed
CR_DPM_063C = 0x63c          # the render's DPM mode, committed through 0x06a4
CR_DPM_COMMIT = 0x6a4        # 1: commit 0x063c; EVENT_STATUS b0 when done
DPM_COMMIT_RUN = 1
# The end of a render on two cores: each core's CLKGATESTATUS, ORed, until b0
# (the ISP) is clear on every core (O, the hardware's end-of-render handler).
CR_CORE_CLKGATESTATUS = (0x8008, 0xc008)
CLKGATESTATUS_ISP = 0x1
ISP_IDLE_BOUND = 4096        # polls before going on anyway, as pixel_done's
# The master's event-program enable (the driver sets 0x0804300f at init). Its
# b0 lets EVENT_STATUS b0 start the event program, so a commit that polls for
# b0 itself clears it around the commit, as the hardware's microkernel does (O).
CR_MASTER_EVENT_PDS_ENABLE = 0x4a58
MASTER_EVENT_PDS_ENABLE_B0 = 0x1
CR_DPM_0658 = 0x658          # 1 for a render, 0 for a copy
DPM_0658_COPY = 0
CR_3D_HANDSHAKE = 0x43c      # 1 after the render's invalidates
HANDSHAKE_3D_RUN = 1
HANDSHAKE_DONE_3D = 0x5      # 0x0138's bits for it, acknowledged in 0x0140
CR_REGION_ARRAY = 0x50c      # set before the start: the frame word's value, else 0x0408
# The transfer command's +0xb4 (the driver's frame_3d): with per-core region
# arrays, the per-frame buffer each core's 0x050c names (O, the hardware's
# two-core render, round 27); 0 for one array, 0x050c = 0x0408 as before.
XFER_FRAME_3D_WORD = 0xb4 // 4
CR_REGION_HEADERS = 0x408
