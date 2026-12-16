#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (C) 2026 Mathias Menzel-Nielsen <bonkzwonil@gmail.com>
"""
gen370.py - hand-assembler for the panel370 S/370 test workload.

Produces  ipltape.aws : an IPL-able AWS tape image (3420 at 0580) holding
                        the complete core image.
          core.bin    : the same core image (load address 0), for reference
          listing.txt : assembler listing (address, hex, mnemonic)

No S/370 assembler is available, so this file contains a tiny two-pass
assembler (explicit base/displacement via USING-like resolution) and the
program written as Python calls whose names are the S/370 mnemonics.

Memory map (real storage, no DAT, S/370 EC mode)
  000000-0001FF  PSA: new PSWs, CAW, CSW, interrupt codes
  000200-0003FF  interrupt handlers (I/O, external, program), base 0
  000400-0009FF  data: counters, tables, 6 device blocks (CCW chains)
  001000-0013FF  main dispatcher loop (base R12 = X'1000')
  002000-002FFF  I/O buffers (tape read buffers, DASD read buffers)
  003000-0030FF  worker routine "source" (copied at init, relocatable)
  0A5000         worker copy #1
  55AA00         worker copy #2
  F00F00         worker copy #3
"""
import struct, sys, os

# --------------------------------------------------------------------------
# mini assembler
# --------------------------------------------------------------------------
class Asm:
    def __init__(self):
        self.mem = bytearray(0x3200)
        self.labels = {}       # name -> (abs addr, section)
        self.listing = []
        self.pass_no = 1

    def start(self, pass_no):
        self.pass_no = pass_no
        self.mem = bytearray(len(self.mem))
        self.listing = []

    # section: org = assembled address, base = (reg, value) for resolution
    def section(self, name, org, basereg=0, baseval=0, reloc=False):
        self.sect = name
        self.loc = org
        self.basereg = basereg
        self.baseval = baseval
        self.reloc = reloc

    def label(self, name):
        if self.pass_no == 1:
            if name in self.labels:
                raise SystemExit("duplicate label " + name)
            self.labels[name] = (self.loc, self.sect)
        else:
            assert self.labels[name] == (self.loc, self.sect), name

    def addr(self, name):
        if isinstance(name, int):
            return name
        if self.pass_no == 1:
            return self.labels.get(name, (0, None))[0]
        return self.labels[name][0]

    # resolve a storage operand -> (base, disp)
    #   int          : absolute address, must be < 4096 (base 0)
    #   'label'      : label of low-core (base 0) or of current section
    #   ('label',n)  : label + n
    #   (d, 'Rb')    : explicit disp + base register given as int tuple (d,b)
    def bd(self, op):
        if isinstance(op, tuple) and len(op) == 2 and isinstance(op[1], int) \
                and isinstance(op[0], int):
            d, b = op
            assert 0 <= d < 4096, op
            return b, d
        off = 0
        if isinstance(op, tuple):
            op, off = op
        if isinstance(op, int):
            a = op + off
            assert 0 <= a < 4096, hex(a)
            return 0, a
        a = self.addr(op) + off
        sect = self.labels.get(op, (0, None))[1]
        if sect is not None and sect == self.sect and self.basereg:
            d = a - self.baseval
            if not (0 <= d < 4096):
                if self.pass_no == 2:
                    raise SystemExit("addressability %s" % op)
                d = 0
            return self.basereg, d
        if self.pass_no == 2:
            assert a < 4096, "label %s not addressable from base 0" % op
        return 0, a & 0xFFF

    def emit(self, data, text):
        a = self.loc
        if self.pass_no == 2 and any(self.mem[a:a + len(data)]):
            raise SystemExit("overlap at %06X (%s)" % (a, text))
        self.mem[a:a + len(data)] = data
        self.listing.append((a, bytes(data), text, self.sect))
        self.loc += len(data)

    def align(self, n):
        while self.loc % n:
            self.loc += 1

    # ---- instruction formats --------------------------------------------
    def rr(self, op, r1, r2, mn):
        self.emit(bytes([op, (r1 << 4) | r2]), "%-5s %d,%d" % (mn, r1, r2))

    def rx(self, op, r1, opnd, mn, x=0):
        b, d = self.bd(opnd)
        self.emit(bytes([op, (r1 << 4) | x, (b << 4) | (d >> 8), d & 0xFF]),
                  "%-5s %d,%s" % (mn, r1, fmt(opnd, x)))

    def rs(self, op, r1, r3, opnd, mn):
        b, d = self.bd(opnd)
        self.emit(bytes([op, (r1 << 4) | r3, (b << 4) | (d >> 8), d & 0xFF]),
                  "%-5s %d,%d,%s" % (mn, r1, r3, fmt(opnd)))

    def si(self, op, opnd, i2, mn):
        b, d = self.bd(opnd)
        self.emit(bytes([op, i2, (b << 4) | (d >> 8), d & 0xFF]),
                  "%-5s %s,X'%02X'" % (mn, fmt(opnd), i2))

    def s(self, op16, opnd, mn):
        b, d = self.bd(opnd)
        self.emit(bytes([op16 >> 8, op16 & 0xFF, (b << 4) | (d >> 8), d & 0xFF]),
                  "%-5s %s" % (mn, fmt(opnd)))

    def ss(self, op, l, o1, o2, mn):
        b1, d1 = self.bd(o1)
        b2, d2 = self.bd(o2)
        self.emit(bytes([op, l - 1, (b1 << 4) | (d1 >> 8), d1 & 0xFF,
                         (b2 << 4) | (d2 >> 8), d2 & 0xFF]),
                  "%-5s %s(%d),%s" % (mn, fmt(o1), l, fmt(o2)))

    # ---- data ------------------------------------------------------------
    def dc(self, data, text):
        self.emit(bytes(data), "DC    " + text)

    def fw(self, v, text=""):
        self.align(4)
        self.dc(struct.pack(">I", v & 0xFFFFFFFF), "F'%d' %s" % (v, text))

    def dw(self, v, text=""):
        self.align(8)
        self.dc(struct.pack(">Q", v), "XL8'%016X' %s" % (v, text))

    def ccw(self, cmd, addr, flags, count, text):
        self.align(8)
        self.dc(bytes([cmd]) + struct.pack(">I", addr)[1:] +
                bytes([flags, 0]) + struct.pack(">H", count),
                "CCW X'%02X',X'%06X',X'%02X',%d  %s" % (cmd, addr, flags, count, text))

    def psw(self, b0, b1, b2, ia, text):
        self.align(8)
        self.dc(bytes([b0, b1, b2, 0, 0]) + struct.pack(">I", ia)[1:],
                "PSW %02X%02X%02X00 00%06X  %s" % (b0, b1, b2, ia, text))


def fmt(o, x=0):
    if isinstance(o, tuple) and isinstance(o[0], int) and isinstance(o[1], int):
        return "%d(%s%d)" % (o[0], ("%d," % x) if x else "", o[1])
    if isinstance(o, tuple):
        o = "%s+%d" % o
    if isinstance(o, int):
        o = "X'%03X'" % o
    return o + ("(%d)" % x if x else "")


# --------------------------------------------------------------------------
# mnemonics bound to the assembler instance
# --------------------------------------------------------------------------
A = Asm()
def LR(a, b):   A.rr(0x18, a, b, "LR")
def LTR(a, b):  A.rr(0x12, a, b, "LTR")
def SR(a, b):   A.rr(0x1B, a, b, "SR")
def ALR(a, b):  A.rr(0x1E, a, b, "ALR")
def XR(a, b):   A.rr(0x17, a, b, "XR")
def CLR(a, b):  A.rr(0x15, a, b, "CLR")
def BALR(a, b): A.rr(0x05, a, b, "BALR")
def BCR(m, b):  A.rr(0x07, m, b, "BCR")
def BR(b):      A.rr(0x07, 15, b, "BR")
def BCTR(a, b): A.rr(0x06, a, b, "BCTR")
def D(r, o, x=0):  A.rx(0x5D, r, o, "D", x)
def SPM(a):     A.rr(0x04, a, 0, "SPM")
def MVCL(a, b): A.rr(0x0E, a, b, "MVCL")
def L(r, o, x=0):  A.rx(0x58, r, o, "L", x)
def ST(r, o, x=0): A.rx(0x50, r, o, "ST", x)
def LA(r, o, x=0): A.rx(0x41, r, o, "LA", x)
def AL(r, o, x=0): A.rx(0x5E, r, o, "AL", x)
def N(r, o, x=0):  A.rx(0x54, r, o, "N", x)
def X(r, o, x=0):  A.rx(0x57, r, o, "X", x)
def CL(r, o, x=0): A.rx(0x55, r, o, "CL", x)
def CH(r, o, x=0): A.rx(0x49, r, o, "CH", x)
def LH(r, o, x=0): A.rx(0x48, r, o, "LH", x)
def STH(r, o, x=0): A.rx(0x40, r, o, "STH", x)
def IC(r, o, x=0): A.rx(0x43, r, o, "IC", x)
def STC(r, o, x=0): A.rx(0x42, r, o, "STC", x)
def BC(m, o, x=0): A.rx(0x47, m, o, "BC", x)
def BAL(r, o, x=0): A.rx(0x45, r, o, "BAL", x)
def BCT(r, o, x=0): A.rx(0x46, r, o, "BCT", x)
def B(o):   BC(15, o)
def BE(o):  BC(8, o)
def BNE(o): BC(7, o)
def BZ(o):  BC(8, o)
def BNZ(o): BC(7, o)
def STM(a, b, o): A.rs(0x90, a, b, o, "STM")
def LM(a, b, o):  A.rs(0x98, a, b, o, "LM")
def LCTL(a, b, o): A.rs(0xB7, a, b, o, "LCTL")
def SLL(r, n): A.rs(0x89, r, 0, (n, 0), "SLL")
def SRL(r, n): A.rs(0x88, r, 0, (n, 0), "SRL")
def MVI(o, i): A.si(0x92, o, i, "MVI")
def CLI(o, i): A.si(0x95, o, i, "CLI")
def NI(o, i):  A.si(0x94, o, i, "NI")
def OI(o, i):  A.si(0x96, o, i, "OI")
def TM(o, i):  A.si(0x91, o, i, "TM")
def LPSW(o):   A.si(0x82, o, 0, "LPSW")
def SIO(o):    A.s(0x9C00, o, "SIO")
def TIO(o):    A.s(0x9D00, o, "TIO")
def STCK(o):   A.s(0xB205, o, "STCK")
def SCKC(o):   A.s(0xB206, o, "SCKC")
def MVC(l, a, b): A.ss(0xD2, l, a, b, "MVC")
def lab(n): A.label(n)

# --------------------------------------------------------------------------
# configuration of the workload
# --------------------------------------------------------------------------
# (devaddr, type 0=DASD 1=tape, round mask: I/O when (round & mask)==0)
DEVICES = [
    (0x0130, 0, 0x00),   # every round           -> busiest DASD
    (0x0131, 0, 0x01),   # every 2nd round
    (0x0132, 0, 0x03),   # every 4th round
    (0x0133, 0, 0x0F),   # every 16th round      -> rarely
    (0x0480, 1, 0x01),   # every 2nd round       -> busy tape
    (0x0481, 1, 0x1F),   # every 32nd round      -> rare tape
]
WORKERS = [0x0A5000, 0x55AA00, 0xF00F00]
# worker loop iterations per call (indexed by round & 7)
LOOPS = [10000, 40000, 3000, 20000, 60000, 5000, 30000, 12000]
# timed enabled-wait length in milliseconds (indexed by (round>>1) & 7)
DELAY_MS = [3, 8, 1, 15, 5, 2, 12, 4]
TOD_MS = 1000 << 12          # TOD bit 51 = 1 microsecond

DEVBLK = 0x400               # 6 blocks of 0x100 bytes
DEVBLK_LEN = 0x100
BUFS = 0x2000
WORKSRC = 0x3000

# device block layout (offsets)
D_ADDR, D_TYPE, D_BUSY, D_MASK = 0, 2, 3, 4
D_SIOS, D_INTS, D_STEP, D_STAT, D_SKIPS = 8, 12, 16, 20, 24
D_SEEK, D_ID0, D_ID1, D_CCW = 0x20, 0x28, 0x30, 0x40
D_COUNT = 0x80               # DASD: count field (8) + data (64) for WRITE CKD
RECLEN = 64
TAPELEN = 800

def devblock(i):
    return DEVBLK + i * DEVBLK_LEN
def dasd_rbuf(i):
    return BUFS + 0x400 + i * 0x80
def tape_rbuf(i):
    return BUFS + 0x800 + i * 0x400

PSW_EC = 0x08                # byte 1: EC mode, key 0
PSW_WAIT = 0x02
PSW_IO_EXT = 0x03            # byte 0: I/O mask + external mask


def program():
    # ======================================================================
    # low core, base 0
    # ======================================================================
    A.section("low", 0x000)
    # IPL PSW + IPL CCW chain. The IPL tape's first block is exactly these
    # 24 bytes; CCW1 then re-reads the whole core image (block 2) to 0,
    # rewriting these same bytes with identical content.
    A.psw(0x00, PSW_EC, 0x00, 0x001000, "IPL PSW: EC, disabled, IA=001000")
    A.ccw(0x02, 0x000000, 0x60, 0, "READ core image to 0 (CC+SLI), count patched")
    A.ccw(0x03, 0x000000, 0x20, 1, "NOP (SLI)")
    # new PSWs
    A.loc = 0x58
    A.psw(0x00, PSW_EC, 0x00, A.addr("EXTH"), "external new PSW")
    A.psw(0x00, PSW_EC | PSW_WAIT, 0x00, 0x0005C0, "SVC new: disabled wait 5C0")
    A.psw(0x00, PSW_EC, 0x00, A.addr("PGMH"), "program new PSW")
    A.psw(0x00, PSW_EC | PSW_WAIT, 0x00, 0x000C4C, "machine check new: wait C4C")
    A.psw(0x00, PSW_EC, 0x00, A.addr("IOH"), "I/O new PSW")

    # ---------------- I/O interrupt handler -------------------------------
    A.loc = 0x200
    lab("IOH")
    STM(1, 5, "IOSAVE")
    LH(1, 0xBA)                      # I/O device address (EC mode, PSA+BA)
    LA(2, DEVBLK)
    LA(3, len(DEVICES))
    lab("IOH_LP")
    CH(1, (D_ADDR, 2))
    BE("IOH_FND")
    LA(2, (DEVBLK_LEN, 2))
    BCT(3, "IOH_LP")
    B("IOH_X")                       # unknown device: ignore
    lab("IOH_FND")
    MVC(2, (D_STAT, 2), 0x44)        # keep unit+channel status from CSW
    TM(0x44, 0x06)                   # device end or unit check?
    BZ("IOH_X")                      #  no (e.g. CE only): keep busy
    CLI((D_BUSY, 2), 0)
    BE("IOH_X")
    MVI((D_BUSY, 2), 0)
    L(4, (D_INTS, 2)); LA(4, (1, 4)); ST(4, (D_INTS, 2))
    L(4, "OUTST"); BCTR(4, 0)        # OUTST - 1
    ST(4, "OUTST")
    L(4, "IOINTS"); LA(4, (1, 4)); ST(4, "IOINTS")
    lab("IOH_X")
    NI(0x38, 0xFC)                   # old PSW: I/O + ext masks off
    NI(0x39, 0xFD)                   # old PSW: wait bit off
    LM(1, 5, "IOSAVE")
    LPSW(0x38)                       # resume at wait-loop IA, disabled

    # ---------------- external interrupt handler ---------------------------
    A.align(8)
    lab("EXTH")
    MVI("TFLAG", 1)                  # timed wait expired
    SCKC("FARFUT")                   # clock comparator far in the future
    NI(0x18, 0xFC)
    NI(0x19, 0xFD)
    LPSW(0x18)

    # ---------------- program check: stop in disabled wait ----------------
    A.align(8)
    lab("PGMH")
    LPSW("PGMWAIT")                  # IA X'0BAD00' -> look at PSA+28 / +8E

    # ======================================================================
    # data area
    # ======================================================================
    A.loc = 0xA00                    # after the 6 device blocks
    lab("IOSAVE");  A.dc(bytes(20), "5F save area (I/O handler)")
    A.align(8)
    lab("FARFUT");  A.dw(0xFFFFFFFFFFFFFFFF, "clock comparator: never (unsigned compare)")
    lab("CCVAL");   A.dw(0, "clock comparator value")
    lab("TODNOW");  A.dw(0, "STCK result")
    lab("PGMWAIT"); A.psw(0x00, PSW_EC | PSW_WAIT, 0x00, 0x000BAD, "program check stop")
    lab("IOWPSW");  A.psw(PSW_IO_EXT, PSW_EC | PSW_WAIT, 0x00, A.addr("IOWLP"),
                          "I/O wait PSW (byte 2 patched)")
    lab("TWPSW");   A.psw(PSW_IO_EXT, PSW_EC | PSW_WAIT, 0x00, A.addr("TWLP"),
                          "timed wait PSW (byte 2 patched)")
    lab("CR0VAL");  A.fw(0x00000800, "CR0: clock comparator subclass mask only")
    lab("ROUND");   A.fw(0, "round counter")
    lab("OUTST");   A.fw(0, "outstanding I/O count")
    lab("IOINTS");  A.fw(0, "total I/O interrupts")
    lab("WRESULT"); A.fw(0, "worker result")
    lab("TFLAG");   A.dc(b"\0", "timed-wait flag")
    A.align(4)
    lab("F1");      A.fw(1)
    lab("F3");      A.fw(3)
    lab("F7");      A.fw(7)
    lab("X3FB");    A.fw(0x3F, "valid PSW byte-2 bits (CC + program mask)")
    lab("F10");     A.fw(10)
    lab("X1C");     A.fw(0x1C)
    lab("XF");      A.fw(0x0F)
    lab("F8");      A.fw(8)
    lab("X3F");     A.fw(0x3F000000, "program-mask/cc flip")
    lab("WSRCADR"); A.fw(WORKSRC)
    lab("WLEN");    A.fw(0x100)
    lab("WTAB")
    for w in WORKERS:
        A.fw(w, "worker copy address")
    lab("LOOPTAB")
    for n in LOOPS:
        A.fw(n, "worker loop count")
    lab("DLYTAB")
    for ms in DELAY_MS:
        A.fw(ms * TOD_MS, "%d ms in TOD units" % ms)
    # tape operation sequence: offset of CCW within the device's chain area
    #   0 = WRITE, 8 = REWIND, 16 = READ
    lab("TAPEOPS")
    # indexed by step after increment+wrap, i.e. 1,2,..,9,0
    A.dc(bytes([8, 0, 0, 0, 0, 8, 16, 16, 16, 16]), "[0]=REW, [1..9]= W W W W REW R R R R")

    # ---------------- device blocks + CCW programs ------------------------
    for i, (devno, typ, mask) in enumerate(DEVICES):
        base = devblock(i)
        A.loc = base
        lab("DEV%d" % i)
        A.dc(struct.pack(">HBB", devno, typ, 0), "devno %04X type %d busy" % (devno, typ))
        A.fw(mask, "round mask")
        A.fw(0, "SIO count"); A.fw(0, "interrupt count"); A.fw(0, "step")
        A.fw(0, "last status"); A.fw(0, "skips (TIO/SIO cc!=0)")
        A.loc = base + D_SEEK
        A.dc(bytes([0, 0, 0, 1, 0, 0, 0, 0]), "seek arg 0000 CCCC HHHH")
        A.dc(bytes([0, 1, 0, 0, 0, 0, 0, 0]), "ID0  CCHH R=0")
        A.dc(bytes([0, 1, 0, 0, 1, 0, 0, 0]), "ID1  CCHH R=1")
        A.loc = base + D_CCW
        if typ == 0:
            c = base + D_CCW
            A.ccw(0x07, base + D_SEEK, 0x40, 6, "SEEK")
            A.ccw(0x31, base + D_ID0, 0x40, 5, "SEARCH ID EQ R0")
            A.ccw(0x08, c + 8, 0x00, 0, "TIC *-8")
            A.ccw(0x1D, base + D_COUNT, 0x40, 8 + RECLEN, "WRITE CKD R1")
            A.ccw(0x31, base + D_ID1, 0x40, 5, "SEARCH ID EQ R1")
            A.ccw(0x08, c + 32, 0x00, 0, "TIC *-8")
            A.ccw(0x06, dasd_rbuf(i), 0x20, RECLEN, "READ DATA (SLI)")
            A.loc = base + D_COUNT
            A.dc(bytes([0, 1, 0, 0, 1, 0]) + struct.pack(">H", RECLEN),
                 "count field CCHH R=1 KL=0 DL=%d" % RECLEN)
            A.dc(("PANEL370 DASD %04X RECORD " % devno).encode("cp500").ljust(RECLEN, b"\x40"),
                 "record data (EBCDIC)")
        else:
            A.ccw(0x01, 0x001000, 0x00, TAPELEN, "WRITE 800 bytes (from main code)")
            A.ccw(0x07, 0x000000, 0x20, 1, "REWIND")
            A.ccw(0x02, tape_rbuf(i - 4), 0x20, TAPELEN, "READ (SLI)")

    # ======================================================================
    # main dispatcher at X'001000', base R12
    # ======================================================================
    A.section("main", 0x1000, 12, 0x1000)
    lab("MAIN")
    BALR(12, 0)                      # R12 = X'001002'
    A.baseval = 0x1002               # USING *,12
    LCTL(0, 0, "CR0VAL")             # only clock comparator ext. interrupts
    SCKC("FARFUT")
    # copy worker source to its three locations (MVCL)
    LA(9, "WTAB")
    LA(8, len(WORKERS))
    lab("CPYLP")
    L(2, (0, 9))                     # target
    L(3, "WLEN")
    L(4, "WSRCADR")                  # source
    LR(5, 3)
    MVCL(2, 4)
    LA(9, (4, 9))
    BCT(8, "CPYLP")

    lab("ROUNDLP")
    L(11, "ROUND"); LA(11, (1, 11)); ST(11, "ROUND")
    # --- I/O phase: start I/O on every device due this round ---
    LA(10, DEVBLK)
    LA(13, len(DEVICES))
    lab("IOLP")
    L(1, (D_MASK, 10))
    LR(2, 11)
    A.rr(0x14, 2, 1, "NR")           # NR 2,1 : round & mask
    BNZ("IONEXT")
    BAL(14, "STARTIO")
    lab("IONEXT")
    LA(10, (DEVBLK_LEN, 10))
    BCT(13, "IOLP")

    # --- compute in worker (round % 3) ---
    BAL(14, "CALLW")
    # --- every 2nd round: enabled wait until all I/O has completed ---
    LR(1, 11); N(1, "F1")
    BNZ("NOIOW")
    LR(1, 11); SLL(1, 4); N(1, "X3FB"); STC(1, ("IOWPSW", 2))   # vary CC/prog mask in wait PSW
    lab("IOWLP")
    L(1, "OUTST")
    LTR(1, 1)
    BZ("NOIOW")
    LPSW("IOWPSW")                   # enabled wait; I/O int resumes at IOWLP
    lab("NOIOW")
    # --- compute in next worker ---
    LA(11, (1, 11))
    BAL(14, "CALLW")
    L(11, "ROUND")
    # --- timed enabled wait (clock comparator) ---
    STCK("TODNOW")
    LM(2, 3, "TODNOW")
    LR(1, 11); SRL(1, 1); N(1, "F7"); SLL(1, 2)
    L(4, "DLYTAB", 1)
    ALR(3, 4)
    BC(12, "NOCARRY")                # cc 0/1: no carry
    AL(2, "F1")
    lab("NOCARRY")
    STM(2, 3, "CCVAL")
    MVI("TFLAG", 0)
    LR(1, 11); SLL(1, 2); N(1, "X3FB"); STC(1, ("TWPSW", 2))
    SCKC("CCVAL")
    lab("TWLP")
    CLI("TFLAG", 0)
    BNE("TWDONE")
    LPSW("TWPSW")                    # enabled wait; ext/I/O int resumes at TWLP
    lab("TWDONE")
    B("ROUNDLP")

    # --- CALLW: call worker number (R11 mod 3); R14 return -----------------
    lab("CALLW")
    LR(3, 11)
    SR(2, 2)
    D(2, "F3")                       # R2:R3 / 3 -> R2 = remainder, R3 = quotient
    SLL(2, 2)
    L(15, "WTAB", 2)
    BCR(15, 15)                      # tail-call worker; it returns via R14

    # --- STARTIO: R10 -> device block, R14 return --------------------------
    lab("STARTIO")
    CLI((D_BUSY, 10), 0)
    BCR(7, 14)                       # still busy: return
    L(1, (D_STEP, 10)); LA(1, (1, 1)); ST(1, (D_STEP, 10))
    CLI((D_TYPE, 10), 1)
    BE("SIOTAPE")
    # DASD: cyl = 1 + (step & 7), head = (step >> 3) & 15
    LR(2, 1); N(2, "F7"); LA(2, (1, 2))
    LR(3, 1); SRL(3, 3); N(3, "XF")
    STH(2, (D_SEEK + 2, 10))
    STH(3, (D_SEEK + 4, 10))
    MVC(4, (D_ID0, 10), (D_SEEK + 2, 10))
    MVC(4, (D_ID1, 10), (D_SEEK + 2, 10))
    MVC(4, (D_COUNT, 10), (D_SEEK + 2, 10))
    ST(1, (D_COUNT + 8 + 60, 10))     # step number into record
    LA(2, (D_CCW, 10))
    B("DOSIO")
    lab("SIOTAPE")
    CL(1, "F10")
    BC(4, "TSTEPOK")
    SR(1, 1); ST(1, (D_STEP, 10))
    lab("TSTEPOK")
    SR(3, 3)
    IC(3, "TAPEOPS", 1)
    LA(2, (D_CCW, 10))
    ALR(2, 3)
    lab("DOSIO")
    ST(2, 0x48)                      # CAW: key 0, CCW address
    LH(4, (D_ADDR, 10))
    TIO((0, 4))
    BC(7, "SIOSKIP")                 # cc 1 (CSW stored), 2 busy, 3 not oper
    SIO((0, 4))
    BC(7, "SIOSKIP")
    MVI((D_BUSY, 10), 1)
    L(5, (D_SIOS, 10)); LA(5, (1, 5)); ST(5, (D_SIOS, 10))
    L(5, "OUTST"); LA(5, (1, 5)); ST(5, "OUTST")
    BR(14)
    lab("SIOSKIP")
    L(5, (D_SKIPS, 10)); LA(5, (1, 5)); ST(5, (D_SKIPS, 10))
    BR(14)

    # ======================================================================
    # worker, relocatable, base R15 = entry; copied to WORKERS[]
    # ======================================================================
    A.section("worker", WORKSRC, 15, WORKSRC)
    lab("WORKER")
    L(1, "ROUND")
    LR(2, 1); SLL(2, 24)             # bits 2-7 <- round & X'3F'
    SPM(2)                           # set CC + program mask (no overflow ops below)
    LR(3, 1); N(3, "F7"); SLL(3, 2)
    L(3, "LOOPTAB", 3)               # iterations
    SR(5, 5)
    lab("WLOOP")
    ALR(5, 3)                        # logical add: never overflows
    LR(6, 5); N(6, "XF")
    CL(6, "F8")
    BC(2, "WSKIP")
    XR(5, 3)
    lab("WSKIP")
    BCT(3, "WLOOP")
    ST(5, "WRESULT")
    X(2, "X3F")                      # flip CC/mask bits for the way out
    SPM(2)
    BR(14)


def main():
    out = os.path.dirname(os.path.abspath(__file__))
    for p in (1, 2):
        A.start(p)
        program()
    mem = A.mem
    img_len = WORKSRC + 0x100
    img = bytearray(mem[:img_len])
    # patch IPL CCW1 count = image length
    img[8 + 6:8 + 8] = struct.pack(">H", img_len)
    with open(os.path.join(out, "core.bin"), "wb") as f:
        f.write(img)
    # AWS tape: block 1 = 24 byte IPL record, block 2 = core image, 2 tapemarks
    def awsblk(data, prev):
        return struct.pack("<HHBB", len(data), prev, 0xA0, 0) + data
    tm = lambda prev: struct.pack("<HHBB", 0, prev, 0x40, 0)
    t = awsblk(bytes(img[:24]), 0) + awsblk(bytes(img), 24) + tm(img_len) + tm(0)
    with open(os.path.join(out, "ipltape.aws"), "wb") as f:
        f.write(t)
    with open(os.path.join(out, "listing.txt"), "w") as f:
        rev = {}
        for n, (a, s) in A.labels.items():
            rev.setdefault((a, s), []).append(n)
        for a, data, text, sect in A.listing:
            names = ",".join(rev.get((a, sect), []))
            hx = data.hex().upper()
            for k in range(0, max(len(hx), 1), 16):
                f.write("%06X  %-16s  %-10s %s\n" % (a + k // 2, hx[k:k + 16],
                        names if k == 0 else "", text if k == 0 else ""))
        f.write("\nworker copies at: %s\n" % ", ".join("%06X" % w for w in WORKERS))
    print("core image %d bytes, IPL tape written" % img_len)


if __name__ == "__main__":
    main()
