"""The kernel-data layout the open microkernel's emulator runs use
(ukernel/run_ours.py, test_emu.py) and a model of the hardware's answers to the
registers it polls (install_hw_model)."""
import struct

from emu import USSE, Mem, Regs, M32

KCODE = 0x30000000
KDATA = 0x32000000

# srvinit's allocations (docs/SRVINIT.md, "Allocations"), at the addresses the
# CE5300 board gave
A = {
    "kccb": 0x32000000, "ccbctl": 0x32002000, "kicker": 0x32002010,
    "ta3d": 0x32003000, "hostctl": 0x32003100, "misc": 0x32003160,
    "hwperf": 0x32004000, "tasig": 0x3200a420, "sig3d": 0x3200b000,
    "ukernel": 0x30000000, "pds0": 0x3000cf70, "pds1": 0x3000cf90,
    "pds2": 0x3000cfd0, "pds3": 0x3000d000, "pds4": 0x3000d100,
}
PD_PHYS = 0x1F000000          # any value: the page directory srvinit is given

TASIG = [0x304, 0x26C, 0x270, 0x2A0, 0x2A4, 0x378]
SIG3D = ([0x438, 0x4CC, 0x4D0, 0x4D4, 0x4D8] + list(range(0x510, 0x520, 4)) +
         list(range(0x524, 0x548, 4)) + list(range(0x550, 0x560, 4)) +
         list(range(0x84C, 0x85C, 4)) + list(range(0x560, 0x570, 4)) + [0x308, 0x30C])


def install_hw_model(r):
    """install the register model a working GPU presents to the microkernel:
    the done bits each poll loop waits for appear when the request is written
    (docs/UKERNEL.md, "Register sequences"). Shared by the DDK machine and
    ukernel/run_ours.py."""
    r.v[0x138] = 0

    # DIR_LIST_BASE0 (0xc84) holds the kernel/host page directory on HW (CE5300 board
    # baseline 2026-11-03 = 0x01d77000), non-zero and != the ctx PD (PD_PHYS).
    # The DDK's dir-list slot allocator reads it to decide the slot: != ctx PD ->
    # take slot 1 (DIR_LIST_BASE1 0xc38 = ctx PD, BANK0 TA/3D -> 1). Seed it so
    # the DDK reference path models HW and run_ours checks ours matches.
    r.v[0xc84] = 0x01d77000

    # 0xa74 (TA/ISP control) powers up with srvinit's init bits 0x00208200
    # (b9/b15/b21). do_ta OR's the command's TA-flags into it; clearing it first
    # drops 0x208200 and stalls the 3D (HW 2026-11-03). Seed it so run_ours sees
    # the DDK's a74 = 0x50208200 (not 0x50000000) and checks ours preserves it.
    r.v[0xa74] = 0x00208200

    # CLKGATECTL (0x000) powers up 0xA6AA on this box (b0-1 = 2 = clock-on-demand), so
    # pixel_done's ISP-idle rendezvous runs; CLKGATESTATUS (0x008) bit 0 = the ISP clock
    # = 0 (idle), so the bounded wait exits at once. Seed both so run_ours/the tests
    # exercise the rendezvous spin instead of skipping it.
    r.v[0x000] = 0xA6AA
    r.v[0x008] = 0x0

    # cache invalidates report completion in 0x138, one bit group per unit:
    # PDS_INV0 -> 0x4, PDS_INV1 -> 0x8, PDS_INV_CSC -> 0x3, 0xa08 (USE) -> 0x60.
    # The TA side waits for 0x27, the 3D side for 0x4b.
    def inval(bits):
        def f(regs, v):
            if v & 1:
                regs.v[0x138] = regs.v.get(0x138, 0) | bits
        return f
    for a, bits in ((0xAD0, 0x4), (0xAD4, 0x8), (0xAE0, 0x3), (0xA08, 0x60)):
        r.on_write[a] = inval(bits)

    # 0x140 (written with the bits just polled) is modelled as no-op: the
    # microkernel waits for 0x20 again after one 0xa08 and two acks, so
    # the done bits behave as levels here (docs/UKERNEL.md, open questions)

    def cr804(regs, v):             # 0x804 bit 28: MADD cache invalidate -> EVENT_STATUS bit 26
        if v & 0x10000000:
            regs.v[0x12C] = regs.v.get(0x12C, 0) | 0x04000000
        return v & ~0x10000000
    r.on_write[0x804] = cr804

    def host_clear(regs, v):        # EVENT_HOST_CLEAR clears EVENT_STATUS bits
        regs.v[0x12C] = regs.v.get(0x12C, 0) & ~v
    r.on_write[0x134] = host_clear

    def dpm_load(bit):              # 0x684 / 0x680 = 1: DPM TA / 3D free-list load -> EVENT_STATUS2 bit 0 / 1
        def f(regs, v):
            if v & 1:
                regs.v[0x118] = regs.v.get(0x118, 0) | bit
        return f
    r.on_write[0x684] = dpm_load(1)
    r.on_write[0x680] = dpm_load(2)

    def dpm_op(store, clear, load):
        # 0x694 / 0x698 (DPM state / control): bits 0-2 = store / clear / load,
        # address >> 3 above; each reports its own EVENT_STATUS bit
        def f(regs, v):
            # the DPM state/control load only completes once the TE/command
            # registers are programmed — the DDK writes them (0x204..) before
            # 0x694/0x698. A microkernel that loads the DPM too early never sees
            # the 0x240 done event and hangs; model that so run_ours catches it
            # (CE5310 board HW 2026-11-02: do_ta stalled in dpm_load before the TE regs).
            if not regs.v.get(0x204):
                return
            b = 0
            if v & 1:
                b |= store
            if v & 2:
                b |= clear
            if v & 4:
                b |= load
            regs.v[0x12C] = regs.v.get(0x12C, 0) | b
        return f
    r.on_write[0x694] = dpm_op(0x10, 0x40, 0x20)
    r.on_write[0x698] = dpm_op(0x80, 0x200, 0x100)

    def otpm(regs, v):              # 0x24c = 9: OTPM invalidate + clear -> STATUS bit 20, STATUS2 bit 12
        if v & 1:
            regs.v[0x12C] = regs.v.get(0x12C, 0) | 0x100000
        if v & 8:
            regs.v[0x118] = regs.v.get(0x118, 0) | 0x1000
    r.on_write[0x24C] = otpm

    def tpc(regs, v):               # 0x224 bit 30: TPC flush -> EVENT_STATUS bit 10
        if v & 0x40000000:
            regs.v[0x12C] = regs.v.get(0x12C, 0) | 0x400
    r.on_write[0x224] = tpc
    # TODO (not modelled): the TPC flush never finishing on the SGX544. A
    # scene store (0x024c = 4 with the OTPM and TPC flushes) raised the
    # master's EVENT_STATUS b7 and b19 but not b10 (TPC flush done) when the
    # tail-pointer cache still held a previous scene's lines from another
    # address space whose pages are unmapped in this one; BIF_INT_STAT then
    # read 0x00090004 (requestor 0x4, type 1). Two scenes of the same size did
    # not do it, and a store after the closing kick cured it
    # (docs/porting/glmark2-resets.md §11.1, §12.1). This model raises b10 on
    # every flush: it has no TA run, no tail-pointer lines and no second
    # address space to stale them with, and the store is the host's (the
    # SGX544's host-driven TA), not the microkernel's. BIF_INT_STAT 0x00080000
    # (b19, flush complete, alone: requestor 0, address 0) is not a fault
    # (§12.2); a model that adds BIF faults must not count it as one.

    def host_clear2(regs, v):       # bank 0 only: a core's own copy is not touched
        regs.v[0x118] = regs.v.get(0x118, 0) & ~v      # (DcuInvalModel, below)
    r.on_write[0x114] = host_clear2


# ---- the cores' own banks and the host's DCU invalidate (SGX544 MP) --------
# docs/porting/glmark2-resets.md §12.2 and §12.5, observed on the SGX544MP2
# (hardware, 2026-12-17): the host writes 0x0810 = 1 and polls the master's
# EVENT_STATUS2 for the done bit. Every core of an MP keeps its own
# EVENT_STATUS2 copy. The microkernel's event dispatcher writes
# EVENT_HOST_CLEAR2 = the done bit in bank 0 at every event task, the 1 kHz
# timer's included, which clears the master's copy only; the cores' copies stay
# set (and go stale) until each core's own EVENT_HOST_CLEAR2 is written.
CR_EVENT_STATUS2 = 0x118
CR_EVENT_HOST_CLEAR2 = 0x114
CR_DCU_INVAL = 0x810            # SGX544_CR_0810 in the kernel driver
DCU_INVAL_RUN_VAL = 1
# the SGX544's DCU done bit (SGX544_TA_EVENT_STATUS2_0810_DONE_FLAG); the
# SGX545's is b10 (ukernel/cores/sgx545.py, DCU_INVALID), passed in by a test
SGX544_EVENT_STATUS2_DCU_INVAL_DONE_SHIFT = 7
SGX544_EVENT_STATUS2_DCU_INVAL_DONE_FLAG = 1 << SGX544_EVENT_STATUS2_DCU_INVAL_DONE_SHIFT
MP_CORES = 2                    # the A31's SGX544MP2
# the kernel's handshake wait (pvrsgx_ta.c): 10 ms, one read every 50 us. The
# TA finish wait is a separate sleeping poll of ta_wait_ms (2000 ms default)
# and is not modelled here.
SGX544_TA_HANDSHAKE_WAIT_US = 10000
SGX544_TA_HANDSHAKE_POLL_US = 50
HANDSHAKE_POLLS = SGX544_TA_HANDSHAKE_WAIT_US // SGX544_TA_HANDSHAKE_POLL_US


class DcuInvalModel:
    """the DCU invalidate as an MP presents it to the host: the cores' banks
    beside bank 0 (the emulator's Regs, the master, which the microkernel's
    ldr/str reach), and a done bit that lands `delay_polls` host reads after
    the 0x0810 write, in bank 0 and in every core's bank at once. Observed,
    not understood: the timing of the done bit and why the cores keep it are
    not known, only that the logs read so (glmark2-resets.md §12.5)."""

    def __init__(self, regs, done_flag, n_cores=MP_CORES, delay_polls=1):
        self.regs = regs
        self.done_flag = done_flag
        self.cores = [dict() for _ in range(n_cores)]
        self.delay_polls = delay_polls
        self.pending = None                 # host reads left before the done bit lands

    def core_rd(self, c, a):
        return self.cores[c].get(a, 0)

    def core_wr(self, c, a, v):
        """a host write to core c's own bank: its EVENT_HOST_CLEAR2 clears its
        own EVENT_STATUS2 only"""
        if a == CR_EVENT_HOST_CLEAR2:
            self.cores[c][CR_EVENT_STATUS2] = self.core_rd(c, CR_EVENT_STATUS2) & ~v
        else:
            self.cores[c][a] = v

    def _start(self, regs, v):
        if v & DCU_INVAL_RUN_VAL:
            self.pending = self.delay_polls
            self.tick()

    def tick(self):
        """the GPU side between two host reads: the done bit lands once its
        delay has run out"""
        if self.pending is None:
            return
        if self.pending > 0:
            self.pending -= 1
            return
        self.pending = None
        self.regs.v[CR_EVENT_STATUS2] = self.regs.v.get(CR_EVENT_STATUS2, 0) | self.done_flag
        for c in range(len(self.cores)):
            self.cores[c][CR_EVENT_STATUS2] = self.core_rd(c, CR_EVENT_STATUS2) | self.done_flag

    def cores_have(self):
        return all(self.core_rd(c, CR_EVENT_STATUS2) & self.done_flag
                   for c in range(len(self.cores)))

    def host_wait(self, between, wait_cores=True, clear_cores_first=True,
                  polls=HANDSHAKE_POLLS):
        """the kernel's scene_dcu_inval() (pvrsgx_ta.c): clear the cores' done
        bits first, write 0x0810, then poll the master's EVENT_STATUS2, taking
        the master's done or every core's. `between()` runs what the GPU side
        does between two reads (an event task, say). wait_cores=False is the
        old master-only wait; clear_cores_first=False the fallback without its
        first clear, which passes on stale bits. Returns 'master', 'cores' or
        None (timed out)."""
        if wait_cores and clear_cores_first:
            for c in range(len(self.cores)):
                self.core_wr(c, CR_EVENT_HOST_CLEAR2, self.done_flag)
        self.regs.wr(CR_DCU_INVAL, DCU_INVAL_RUN_VAL)
        for _ in range(polls):
            between()
            if self.regs.rd(CR_EVENT_STATUS2) & self.done_flag:
                return "master"
            if wait_cores and self.cores_have():
                return "cores"
            self.tick()
        return None


def install_dcu_inval_model(r, done_flag, n_cores=MP_CORES, delay_polls=1):
    """add the cores' banks and the host's DCU invalidate to a register model
    (after install_hw_model, whose EVENT_HOST_CLEAR2 hook clears bank 0 only,
    as the hardware's does); returns the DcuInvalModel"""
    m = DcuInvalModel(r, done_flag, n_cores, delay_polls)
    r.on_write[CR_DCU_INVAL] = m._start
    return m
