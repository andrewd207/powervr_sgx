"""A model of the USSE instructions the open compiler emits for integer and
conversion code, run on one instance, from the disassembler's text.

    python3 -I tools/usc/usse_sim.py PROGRAM.code pa0=1 pa4=0x10 ... [-o o4,o5]

The semantics are docs/ISA.md's: what is tagged hardware there is modelled as
measured, the rest as documented (oracle) or as the compiler assumes it
(flagged ASSUMED below). This checks that emitted sequences compute what
they should under those semantics; it is no substitute for hwt tests on the
hardware, which check the semantics themselves.

Covered: mov, limm, movc (z/nz/ltz/gez, i32/f32), fmad, fsubflr, fminmax,
fmaxmin, frcp, pck (f32/f16-free pairs: s16, u16, f32; USSE2's colour pack),
test/testmask with fsub/fadd and the bitwise ALU ops, and/or/xor/shl/shr/asr
(immediates with rot, inv), ima32 (hi, src2 negate), predicates, br to an
offset, and USSE2's float classes (fmul, fadd, fsub, fmax, fmin, ffrc, fma,
frcp, flog2, fexp2, frsq; testmask's dword true value 1.0 at h12_15=8,
hardware), and class 0x08's conversion move from a U8 byte or an F16 half.
ima32's src1 is its low 16 bits zero-extended and a testmask with an integer
or bitwise ALU writes nothing (hardware).
Not covered: F16/C10 operands, repeats of anything but the float classes'
inc/moe, efo, fdual, smp, ld/st, phases.
"""
import math
import re
import struct
import subprocess
import sys

M32 = 0xffffffff
HWC = {4: 0x40000000, 5: 0x40800000, 6: 0x41000000, 7: 0x41800000, 8: 0x42000000,
       9: 0x42800000, 10: 0x43000000, 11: 0x43800000, 12: 0x44000000, 13: 0x44800000,
       14: 0x3f000000, 15: 0x3e800000, 16: 0x3e000000, 17: 0x3d800000, 18: 0x3d000000,
       19: 0x3c800000, 20: 0x3c000000, 21: 0x3b800000, 22: 0x3b000000, 23: 0x3a800000,
       24: 0x3a000000, 25: 0x39800000, 26: 0x39000000, 27: 0x38800000, 39: 0x37800000,
       45: 0x3c003c00, 48: 0, 49: 0, 50: 0, 51: 0, 52: 0x3f800000, 53: 0x3f800000,
       54: 0x3f800000, 55: 0x3f800000, 56: M32}


def f(b):
    """f32 bits to a float, denormals as zero (ISA.md: movc z is true for one)"""
    b &= M32
    if (b >> 23) & 0xff == 0:
        return -0.0 if b >> 31 else 0.0
    return struct.unpack("<f", struct.pack("<I", b))[0]


def b(x):
    """a float to f32 bits, rounded to nearest; denormals flush to zero"""
    try:
        r = struct.unpack("<I", struct.pack("<f", x))[0]
    except OverflowError:
        r = 0xff800000 if x < 0 else 0x7f800000
    if (r >> 23) & 0xff == 0:
        r &= 0x80000000
    return r


def s32(v):
    v &= M32
    return v - (1 << 32) if v >> 31 else v


class Sim:
    def __init__(self, regs):
        self.r = {}
        for bank, n in (("r", 128), ("pa", 128), ("o", 128), ("sa", 128), ("i", 4)):
            for k in range(n):
                self.r[(bank, k)] = 0
        self.r.update(regs)
        self.p = [False] * 4

    def rd(self, o, step=0):
        neg = absf = False
        o = o.strip()
        if o.startswith("-"):
            neg, o = True, o[1:]
        if o.startswith("|"):
            absf, o = True, o.strip("|")
        lane = 0
        m = re.match(r"(.*)\.l(\d)$", o)
        if m:
            o, lane = m.group(1), int(m.group(2))
        if o.startswith("#"):
            v = int(o[1:], 0) & M32
            return v, neg, absf, lane, True
        m = re.match(r"([a-z]+)(\d+)$", o)
        bank, n = m.group(1), int(m.group(2)) + step
        if bank == "c":
            v = HWC[n]
        else:
            v = self.r.get((bank, n))
            if v is None:
                raise KeyError(f"read of {bank}{n} before a write")
        return v, neg, absf, lane, False

    def fv(self, o, step=0):
        v, neg, absf, _, _ = self.rd(o, step)
        x = f(v)
        if absf:
            x = abs(x)
        return -x if neg else x

    def wr(self, o, v, step=0):
        m = re.match(r"([a-z]+)(\d+)$", o.strip())
        self.r[(m.group(1), int(m.group(2)) + step)] = v & M32

    def run(self, lines):
        pc = 0
        n = 0
        while pc < len(lines):
            n += 1
            if n > 100000:
                raise RuntimeError("runaway")
            pc = self.step(lines[pc], pc)

    def step(self, line, pc):
        m = re.match(r"(?:\((!?)p(\d)\)\s+)?(\S+)\s*(.*?)\s*(?:\[(.*)\])?\s*$", line)
        inv_p, pn, op, args, flags = m.groups()
        flags = flags or ""
        fl = dict((k, v) for k, _, v in (x.partition("=") for x in flags.split()))
        if pn is not None and self.p[int(pn)] == bool(inv_p):
            return pc + 1
        a = [x for x in re.split(r",\s*", args) if x] if args else []
        base = op.split(".")[0]
        if base == "br":
            return pc + int(a[0].lstrip('#'), 0)
        rpt = int(fl.get("rpt", 1))
        for k in range(rpt):
            st = [0, 0, 0, 0]
            if "moe" in fl or "rcnt" in fl:
                st = [k] * 4
            else:
                st[0] = k
                for j in range(3):
                    if f"inc{j}" in fl:
                        st[1 + j] = k
            self.one(op, base, a, fl, st)
        return pc + 1

    def one(self, op, base, a, fl, st):
        parts = op.split(".")
        if base == "fa440700":
            return
        if base == "mov":
            self.wr(a[0], self.rd(a[1], st[1])[0], st[0])
        elif base == "limm":
            self.wr(a[0], int(a[1][1:], 0))
        elif base == "movc":
            cond, ty = parts[1], parts[2]
            v = self.rd(a[1], st[1])[0]
            if ty == "i32":
                t = {"z": v == 0, "nz": v != 0, "ltz": s32(v) < 0, "gez": s32(v) >= 0}[cond]
            elif ty == "f32":
                x = f(v)
                nan = (v >> 23) & 0xff == 0xff and v & 0x7fffff
                t = {"z": x == 0 and not nan, "nz": x != 0 or nan, "ltz": x < 0 and not nan,
                     "gez": x >= 0 and not nan}[cond]
            else:
                raise NotImplementedError(op)
            self.wr(a[0], self.rd(a[2] if t else a[3], st[2 if t else 3])[0], st[0])
        elif base in ("fmad", "fsubflr", "fminmax", "fmaxmin"):
            x, y = self.fv(a[1], st[1]), self.fv(a[2], st[2])
            if base == "fsubflr":
                r = x - math.floor(y)
            else:
                z = self.fv(a[3], st[3])
                if base == "fmad":
                    r = f(b(x * y)) + z
                elif base == "fminmax":
                    r = max(min(x, y), z)
                else:
                    r = min(max(x, y), z)
            self.wr(a[0], b(r), st[0])
        elif base == "pck":
            if len(parts) == 1:
                if "." in a[0]:
                    self.conv_pck(a, fl)
                else:
                    self.colour_pck(a)
            else:
                self.pck(parts[1], parts[2], a, fl)
        elif base in ("flog2", "fexp2", "frsq"):
            self.scalar_math(base, a)
        elif base in ("fmul", "fadd", "fsub", "fmax", "fmin", "ffrc", "frcp"):
            self.falu2(base, a, fl, st)
        elif base == "fma":
            self.fma_op(a, fl, st)
        elif base in ("and", "or", "xor", "shl", "shr", "asr"):
            x = self.rd(a[1])[0]
            y, _, _, _, imm = self.rd(a[2])
            if imm:
                r = int(fl.get("rot", 0))
                y = ((y << r) | (y >> (32 - r))) & M32 if r else y
            if "inv" in parts:
                y = ~y & M32
            if base == "and":
                v = x & y
            elif base == "or":
                v = x | y
            elif base == "xor":
                v = x ^ y
            elif base == "shl":
                v = (x << y) & M32 if y < 32 else 0  # hardware: 33 gives 0
            elif base == "shr":
                v = x >> y if y < 32 else 0
            else:
                v = (s32(x) >> min(y, 31)) & M32
            self.wr(a[0], v)
        elif base == "ima32":
            x = self.rd(a[1])[0]
            y = self.rd(a[2])
            e = self.rd(a[3])
            sgn = "sgn" in parts
            # hardware: src0 and src2 are full 32-bit values; src1 is only its
            # low 16 bits, zero-extended (.sgn does not sign-extend it)
            yv = y[0] & 0xffff
            ev = e[0]
            if e[4] and sgn and ev & 0x40:
                ev -= 0x80
            xv = x
            ev = -ev if e[1] else ev
            full = xv * yv + ev
            self.wr(a[0], full)
            hi = fl.get("hi")
            if hi:
                self.r[("i", int(hi[1]))] = (full >> 32) & M32
        elif base in ("test", "testmask"):
            alu, cond = parts[1], parts[2]
            pd, x, y = a[0], a[1], a[2]
            # hardware: a testmask with an integer or bitwise ALU writes
            # nothing; only the float group writes its 1.0 / 0.0
            if base == "testmask" and alu not in ("fsub", "fadd"):
                return
            r = self.alu(alu, x, y)
            t = self.cond(cond, r)
            if base == "test":
                self.p[int(pd[1])] = t
            else:
                if parts[3] == "dword" and fl.get("h12_15") == "8":
                    w = 0x3f800000  # hardware: this word gives 1.0, not ~0
                else:
                    w = {"byte": 0xff, "word": 0xffff, "dword": M32}[parts[3]]
                self.wr(pd, w if t else 0)
        elif base == "nop":
            pass
        else:
            raise NotImplementedError(op)

    def alu(self, alu, x, y):
        """(sign, zero) of the test's ALU result"""
        if alu in ("fsub", "fadd"):
            r = self.fv(x) - self.fv(y) if alu == "fsub" else self.fv(x) + self.fv(y)
            return (r < 0 or (r == 0 and math.copysign(1, r) < 0 and False), r == 0)
        xv = self.rd(x)[0]
        yv = self.rd(y)[0]
        v = {"and": xv & yv, "or": xv | yv, "xor": xv ^ yv}[alu]
        return (v >> 31 == 1, v == 0)

    def pair_lane(self, o, l):
        o = o.strip()
        neg = absf = False
        while o.startswith("-") or o.startswith("|"):
            if o.startswith("-"):
                neg, o = not neg, o[1:]
            else:
                absf, o = True, o[1:]
        m = re.match(r"([a-z]+)(\d+)(?:\.(x|y|z|w|vy))?$", o)
        if not m:
            raise NotImplementedError("pair operand " + o)
        bank, n, sfx = m.group(1), int(m.group(2)), m.group(3)
        if sfx == "x":
            pass
        elif sfx == "y":
            n = n + 1
        elif sfx == "vy":
            n = n + l
        elif sfx in ("z", "w"):
            raise NotImplementedError("pair suffix " + sfx)
        else:
            n = n + l
        v = self.r.get((bank, n))
        if v is None:
            raise KeyError(f"read of {bank}{n} before a write")
        x = f(v)
        if absf:
            x = abs(x)
        if neg:
            x = -x
        return x

    def pair_dst(self, o, l, v, mask=False):
        m = re.match(r"([a-z]+)(\d+)(?:\.(x|y|_))?$", o.strip())
        if not m:
            raise NotImplementedError("pair dst " + o)
        bank, n, sfx = m.group(1), int(m.group(2)), m.group(3)
        if mask:
            if sfx == "x" and l != 0:
                return
            if sfx == "y" and l != 1:
                return
            if sfx == "_":
                return
        self.r[(bank, n + l)] = v & M32

    def conv_pck(self, a, fl):
        """class 0x08's format conversion move: a U8 byte (h9_11 = 0) or an
        F16 half (h9_11 = 5) of a pair register to one F32 lane."""
        m = re.match(r"([a-z]+)(\d+)(?:\.(x|y))?$", a[0].strip())
        if not m:
            raise NotImplementedError("conv pck dst " + a[0])
        dbank, dn, dlane = m.group(1), int(m.group(2)), m.group(3)
        if dlane == "y":
            dn += 1
        m = re.match(r"([a-z]+)(\d+)(?:\.([xyzw]{4}))?$", a[1].strip())
        if not m:
            raise NotImplementedError("conv pck src " + a[1])
        sbank, sn, swz = m.group(1), int(m.group(2)), m.group(3) or "xxxx"
        ch = "xyzw".index(swz[0])
        v = self.r.get((sbank, sn), 0)
        fmt = fl.get("h9_11", "0")
        if fmt == "0":
            x = ((v >> (8 * ch)) & 0xff) / 255.0
        elif fmt == "5":
            h = (v >> (16 * (ch % 2))) & 0xffff
            x = struct.unpack("<e", struct.pack("<H", h))[0]
        else:
            raise NotImplementedError("conv pck format h9_11=" + fmt)
        self.r[(dbank, dn)] = b(x)

    def scalar_math(self, base, a):
        """class 0x06's one scalar lane to the lanes its mask names."""
        m = re.match(r"([a-z]+)(\d+)\.(x|y)$", a[0].strip())
        if not m:
            raise NotImplementedError(base + " dst " + a[0])
        dbank, dn, dlane = m.group(1), int(m.group(2)), m.group(3)
        if dlane == "y":
            dn += 1
        m = re.match(r"([a-z]+)(\d+)\.(x|y)$", a[1].strip())
        if not m:
            raise NotImplementedError(base + " src " + a[1])
        sbank, sn, slane = m.group(1), int(m.group(2)), m.group(3)
        if slane == "y":
            sn += 1
        x = f(self.r.get((sbank, sn), 0))
        if base == "flog2":
            r = math.log2(x) if x > 0 else (float("-inf") if x == 0 else float("nan"))
        elif base == "fexp2":
            r = math.pow(2.0, x)
        else:
            r = math.inf if x == 0 else 1.0 / math.sqrt(x) if x > 0 else float("nan")
        self.r[(dbank, dn)] = b(r)

    def falu2(self, base, a, fl, st):
        dst, sa = a[0], a[1]
        sb = a[2] if len(a) > 2 else None
        for l in range(2):
            x = self.pair_lane(sa, l)
            if base == "frcp":
                self.pair_dst(dst, l, b(math.inf if x == 0 else 1.0 / x), mask=True)
                continue
            y = self.pair_lane(sb, l)
            if base == "fmul":
                r = x * y
            elif base == "fadd":
                r = x + y
            elif base == "fsub":
                r = x - y
            elif base == "fmax":
                r = max(x, y)
            elif base == "fmin":
                r = min(x, y)
            elif base == "ffrc":
                r = x - math.floor(x) if math.isfinite(x) else x
            self.pair_dst(dst, l, b(r), mask=True)

    def fma_op(self, a, fl, st):
        dst, sa, sb, sc = a[0], a[1], a[2], a[3]
        for l in range(2):
            x = self.pair_lane(sa, l)
            y = self.pair_lane(sb, l)
            z = self.pair_lane(sc, l)
            r = f(b(x * y)) + z
            self.pair_dst(dst, l, b(r), mask=True)

    def colour_pck(self, a):
        dst, s1, s2 = a[0], a[1], a[2]
        m = re.match(r"([a-z]+)(\d+)(?:\.([xyzw]{4}))?$", s1.strip())
        if not m:
            raise NotImplementedError("colour pck src " + s1)
        bank1, n1, swz = m.group(1), int(m.group(2)), m.group(3) or "xyzw"
        m2 = re.match(r"([a-z]+)(\d+)$", s2.strip())
        if not m2:
            raise NotImplementedError("colour pck src2 " + s2)
        bank2, n2 = m2.group(1), int(m2.group(2))
        lanes = [self.r.get((bank1, n1)), self.r.get((bank1, n1 + 1)),
                 self.r.get((bank2, n2)), self.r.get((bank2, n2 + 1))]
        out = 0
        for k, ch in enumerate(swz):
            v = lanes["xyzw".index(ch)]
            if v is None:
                raise KeyError("colour pck uninit lane")
            x = f(v)
            if not math.isfinite(x):
                u = 0
            else:
                u = int(math.floor(x * 255.0 + 0.5))
                u = max(0, min(255, u))
            out |= u << (8 * k)
        dm = re.match(r"([a-z]+)(\d+)$", dst.strip())
        self.r[(dm.group(1), int(dm.group(2)))] = out & M32

    @staticmethod
    def cond(c, r):
        sgn, zero = r
        return {"lt": sgn and not zero, "le": sgn or zero, "eq": zero, "ne": not zero,
                "gt": not sgn and not zero, "ge": not sgn or zero, "neg": sgn,
                "pos": not sgn}[c]

    def pck(self, dst, src, a, fl):
        vals = []
        for o in a[1:3]:
            v, neg, absf, lane, imm = self.rd(o)
            if src == "f32":
                vals.append(f(v))
            elif src in ("u16", "s16"):
                h = (v >> (16 * (lane // 2))) & 0xffff
                if src == "s16" and h >> 15:
                    h -= 0x10000
                vals.append(float(h))
            else:
                raise NotImplementedError(src)
        if dst == "f32":
            x = vals[0]
            if src == "f32" and "rint" in fl:
                rnd = fl.get("rnd", "nearest")
                x = {"zero": math.trunc, "down": math.floor, "up": math.ceil,
                     "nearest": lambda v: round(v)}[rnd](x) if math.isfinite(x) else x
            self.wr(a[0], b(float(x)))
        elif dst in ("u16", "s16"):
            out = 0
            for i, x in enumerate(vals):
                x = round(x)  # nearest-even (hardware, hwt_p4, s16)
                if dst == "u16":
                    x = min(max(x, 0), 0xffff)
                else:
                    x = min(max(x, -0x8000), 0x7fff) & 0xffff
                out |= x << (16 * i)
            self.wr(a[0], out)
        else:
            raise NotImplementedError(dst)


def disasm(code, disasm_tool):
    words = b""
    for line in open(code):
        hi, lo = line.split()
        words += struct.pack("<II", int(lo, 16), int(hi, 16))
    out = subprocess.run([disasm_tool, "/dev/stdin"], input=words, capture_output=True, check=True)
    return [l for l in out.stdout.decode().splitlines() if l.strip()]


def main():
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("code")
    ap.add_argument("regs", nargs="*", help="reg=value (pa0=1, sa9=0x10, pa1=f:2.5)")
    ap.add_argument("--disasm", default="sgx-disasm")
    ap.add_argument("-o", default="o4,o5,o6,o7")
    args = ap.parse_args()
    regs = {}
    for r in args.regs:
        k, v = r.split("=")
        m = re.match(r"([a-z]+)(\d+)$", k)
        regs[(m.group(1), int(m.group(2)))] = b(float(v[2:])) if v.startswith("f:") else int(v, 0) & M32
    s = Sim(regs)
    s.run(disasm(args.code, args.disasm))
    for o in args.o.split(","):
        print(o, hex(s.rd(o)[0]))


if __name__ == "__main__":
    main()
