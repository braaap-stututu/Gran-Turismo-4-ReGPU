#!/usr/bin/env python3
r"""Whole-program MIPS (R5900) -> C translator for gt4pc-specii.exe (milestone A2, build time only).

The image is the GT4 Online beta's own game (its CORE.GT4 unpacked by tools/core_beta_unpack.py), not
Spec II: the exe holds nothing of the mod.  Spec II's game is that code plus a start-up hook that
rewrites some code words; those functions, and the hook itself, are interpreted at run time from the
player's disc (src/specii/rt/interp.c, "Code that differs" below).

Every function of the flattened image becomes `void f_XXXXXXXX(EeCtx *restrict c)`: the guest
registers live in the context struct of src/specii/ee_ctx.h, a call is `f_X(c)`, there are no per-function
C signatures.  The semantics of each instruction are the E_* macros of ee_ctx.h; this tool only decodes,
finds the control flow and prints macro calls, so the instruction meanings are reviewable in one C header.
(tools/gen_recomp.py is the retail twin: per-function C signatures, integer/FPU subset.  Its delay-slot
and branch-likely rules, MMI semantics and VU0 macro semantics are reused here.)

Inputs  (build/specii/, from tools/core_beta_unpack.py and tools/specii_funcs.py)
    image.bin         the beta's flat 32 MB image (ram.bin), address == offset
    functions.csv     addr,size,name
    jumptables.json   recovered `jr` tables ("tables") and unresolved `jr` ("unresolved")
Outputs (build/specii/gen/)
    recomp_NNN.c      ~1.5 MB each: the translated functions, in address order
    functable.c       sorted (guest address -> function) table, gt4s_call / gt4s_jump dispatcher, and the
                      per-function code ranges and hashes (gt4s_fnrange)
    report.txt        counts: functions, instructions, unhandled opcodes, jump tables, unresolved jumps
    flags.csv         per function: hardware-touching flags (syscall, cop0, cache, sync.p, vcallms, hw base, ...)

Usage
    py -3 tools/recomp_full.py [--out DIR] [--annotate] [--only ADDR ...] [--compile [--jobs N] [-O1]]
    --only prints the C of the given function(s) to stdout (no files); --compile builds every generated
    file with tools/llvm/bin/clang.exe (i686-w64-windows-gnu) into build/specii/obj and reports errors.

Translation scheme
    * Control flow.  Each function is flooded from its entry along branches, jump tables and fall
      through; the instructions reached are emitted in address order, branch targets become labels.
      A branch with its delay slot is one unit.  Branch-likely executes the slot only when taken.
      jal/jalr: link register written, slot executed, then the call (the callee reads its arguments from c).
      Branches / jumps / fall-through that leave the function become guaranteed tail calls (E_TAIL).
      A target in the middle of another function (shared tails, EH landing pads, a `jal` into a function
      body) makes that function a multi-entry function: it gets `c->entry` dispatch code and an entry stub
      `f_<addr>` that sets c->entry and tail calls it.
    * Jump tables (jumptables.json) become `switch` over the guest target address.  Unresolved jumps
      through registers go to gt4s_jump (run-time dispatch); `jr` of a copy of $ra is a return.
    * Anything without semantics here becomes gt4s_unhandled(c, pc, word), counted per opcode.
    * Memory is not special-cased: guest address == host address.

Code that differs: every function records the range [lo, hi) its instructions span and a hash of the
image's words there (gt4s_fnrange).  The runtime hashes the same range of the code loaded from the
disc, and again after interpreted code stores into it; a function that no longer matches is dirty and
its translation starts with E_DIRTY, a hand-over to the interpreter.  Calls and jumps to addresses
with no translation (code the image does not have) are interpreted as well.
"""
import argparse
import bisect
import csv
import json
import os
import re
import struct
import subprocess
import sys
import time
from array import array
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from specii_decode import decode, mnemonic  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build", "specii")
CLANG = os.environ.get("GT4_CLANG", os.path.join(ROOT, "tools", "llvm", "bin", "clang.exe"))
EXE = os.environ.get("GT4_TOOL_EXE", ".exe")
INCDIR = os.path.join(ROOT, "src", "specii")

# data ranges scanned for code pointers (EH landing pads); code ranges come from functions.csv
DATA_RANGES = [(0x65D5E0, 0x7341FC)]
CODE_LO, CODE_HI = 0x100000, 0x65FBBC
CODE_RANGES = [(0x100000, 0x65FBBC)]
# setjmp in the image (retail 0x005A58D8). A call to it also takes a host __builtin_setjmp on a buffer
# keyed by the guest jmp_buf, so the host override of longjmp (rt/sdk.c) unwinds the host stack to the
# call site too: the translated longjmp alone only restores the registers and returns to its caller.
SETJMP_ADDRS = {0x005D6E98}

M32 = 0xFFFFFFFF

# ---------------------------------------------------------------------------------------- mnemonic classes
BRANCH_COND = {
    "beq": "GP({s}) == GP({t})", "bne": "GP({s}) != GP({t})",
    "blez": "S64({s}) <= 0", "bgtz": "S64({s}) > 0", "bltz": "S64({s}) < 0", "bgez": "S64({s}) >= 0",
    "bc1f": "!c->fpcond", "bc1t": "c->fpcond", "bc2f": "!c->vu0_busy", "bc2t": "c->vu0_busy",
}
for _m in ("beq", "bne", "blez", "bgtz", "bltz", "bgez", "bc1f", "bc1t", "bc2f", "bc2t"):
    BRANCH_COND[_m + "l"] = BRANCH_COND[_m]
for _m in ("bltz", "bgez"):
    BRANCH_COND[_m + "al"] = BRANCH_COND[_m]
    BRANCH_COND[_m + "all"] = BRANCH_COND[_m]
LIKELY = {"beql", "bnel", "blezl", "bgtzl", "bltzl", "bgezl", "bltzall", "bgezall", "bc1fl", "bc1tl", "bc2fl", "bc2tl"}
LINK = {"bltzal", "bgezal", "bltzall", "bgezall"}
# traps that do not return are ends of flow; conditional traps fall through
TRAP_COND = {"tge": ("S64({s}) >= S64({t})",), "tgeu": ("GP({s}) >= GP({t})",), "tlt": ("S64({s}) < S64({t})",),
             "tltu": ("GP({s}) < GP({t})",), "teq": ("GP({s}) == GP({t})",), "tne": ("GP({s}) != GP({t})",),
             "tgei": ("S64({s}) >= {i}",), "tgeiu": ("GP({s}) >= (uint64_t)(int64_t){i}",), "tlti": ("S64({s}) < {i}",),
             "tltiu": ("GP({s}) < (uint64_t)(int64_t){i}",), "teqi": ("GP({s}) == (uint64_t)(int64_t){i}",),
             "tnei": ("GP({s}) != (uint64_t)(int64_t){i}",)}

R3 = {"addu": "E_ADDU", "add": "E_ADDU", "subu": "E_SUBU", "sub": "E_SUBU", "daddu": "E_DADDU", "dadd": "E_DADDU",
      "dsubu": "E_DSUBU", "dsub": "E_DSUBU", "and": "E_AND", "or": "E_OR", "xor": "E_XOR", "nor": "E_NOR",
      "slt": "E_SLT", "sltu": "E_SLTU"}
IMM_S = {"addiu": "E_ADDIU", "addi": "E_ADDIU", "daddiu": "E_DADDIU", "daddi": "E_DADDIU", "slti": "E_SLTI", "sltiu": "E_SLTIU"}
IMM_U = {"andi": "E_ANDI", "ori": "E_ORI", "xori": "E_XORI"}
SHIFT_I = {"sll": "E_SLL", "srl": "E_SRL", "sra": "E_SRA", "dsll": "E_DSLL", "dsrl": "E_DSRL", "dsra": "E_DSRA"}
SHIFT_I32 = {"dsll32": "E_DSLL", "dsrl32": "E_DSRL", "dsra32": "E_DSRA"}
SHIFT_V = {"sllv": "E_SLLV", "srlv": "E_SRLV", "srav": "E_SRAV", "dsllv": "E_DSLLV", "dsrlv": "E_DSRLV", "dsrav": "E_DSRAV"}
LOADS = {"lb": ("E_LB", "int8_t"), "lbu": ("E_LBU", "uint8_t"), "lh": ("E_LH", "int16_t"), "lhu": ("E_LHU", "uint16_t"),
         "lw": ("E_LW", "int32_t"), "lwu": ("E_LWU", "uint32_t"), "ld": ("E_LD", "uint64_t")}
STORES = {"sb": "E_SB", "sh": "E_SH", "sw": "E_SW", "sd": "E_SD"}
UNALIGNED = {"lwl": "E_LWL", "lwr": "E_LWR", "ldl": "E_LDL", "ldr": "E_LDR",
             "swl": "E_SWL", "swr": "E_SWR", "sdl": "E_SDL", "sdr": "E_SDR"}
UNALIGNED_LOAD = {"lwl", "lwr", "ldl", "ldr"}
QBIN = set("""paddw psubw pcgtw pmaxw paddh psubh pcgth pmaxh paddb psubb pcgtb paddsw psubsw paddsh psubsh paddsb psubsb
padduw psubuw padduh psubuh paddub psubub pceqw pceqh pceqb pminw pminh padsbh pabsw pabsh pextlw pextuw pextlh pextuh
pextlb pextub ppacw ppach ppacb pext5 ppac5 pinth pinteh pcpyld pcpyud pand por pxor pnor pexeh pexch prevh pexew pexcw
prot3w pcpyh psllvw psrlvw psravw""".split())
QSHIFT = {"psllh", "psrlh", "psrah", "psllw", "psrlw", "psraw"}
QMUL3 = {"pmultw": "E_PMULTW", "pmaddw": "E_PMADDW", "pmsubw": "E_PMSUBW", "pmultuw": "E_PMULTUW", "pmadduw": "E_PMADDUW",
         "pmulth": "E_PMULTH", "pmaddh": "E_PMADDH", "pmsubh": "E_PMSUBH"}
HILO = {"mfhi": "E_MFHI", "mflo": "E_MFLO", "mfhi1": "E_MFHI1", "mflo1": "E_MFLO1", "pmfhi": "E_PMFHI", "pmflo": "E_PMFLO"}
HILO_W = {"mthi": "E_MTHI", "mtlo": "E_MTLO", "mthi1": "E_MTHI1", "mtlo1": "E_MTLO1", "pmthi": "E_PMTHI", "pmtlo": "E_PMTLO"}
MULDIV = {"mult": ("E_MULT", "E_MFLO"), "multu": ("E_MULTU", "E_MFLO"), "madd": ("E_MADD", "E_MFLO"), "maddu": ("E_MADDU", "E_MFLO"),
          "mult1": ("E_MULT1", "E_MFLO1"), "multu1": ("E_MULTU1", "E_MFLO1"), "madd1": ("E_MADD1", "E_MFLO1"),
          "maddu1": ("E_MADDU1", "E_MFLO1"), "div": ("E_DIV", None), "divu": ("E_DIVU", None), "div1": ("E_DIV1", None),
          "divu1": ("E_DIVU1", None)}
FPU3 = {"add.s": "E_ADD_S", "sub.s": "E_SUB_S", "mul.s": "E_MUL_S", "div.s": "E_DIV_S", "madd.s": "E_MADD_S",
        "msub.s": "E_MSUB_S", "max.s": "E_MAX_S", "min.s": "E_MIN_S"}   # fd=sa, fs=rd, ft=rt
FPU2 = {"abs.s": "E_ABS_S", "neg.s": "E_NEG_S", "mov.s": "E_MOV_S", "cvt.w.s": "E_CVT_W_S", "cvt.s.w": "E_CVT_S_W"}  # fd=sa, fs=rd
FPUACC = {"adda.s": "E_ADDA_S", "suba.s": "E_SUBA_S", "mula.s": "E_MULA_S", "madda.s": "E_MADDA_S", "msuba.s": "E_MSUBA_S"}
FPUCMP = {"c.f.s": "E_C_F_S", "c.eq.s": "E_C_EQ_S", "c.lt.s": "E_C_LT_S", "c.le.s": "E_C_LE_S"}
# instructions that are no-ops here
NOPS = {"sync", "pref", "cache", "vnop", "vwaitq"}
COP0_PRIV = {"ei", "di", "eret", "tlbr", "tlbwi", "tlbwr", "tlbp", "bc0f", "bc0t", "bc0fl", "bc0tl"}
VU_BC = "xyzw"


def s16(x):
    return x - 0x10000 if x & 0x8000 else x


def hx(v):
    return f"0x{v & M32:08X}"


class Prog:
    """The image, the function list (ranges clipped to the next function) and the lookup helpers."""

    def __init__(self, build=BUILD):
        self.build = build
        self.raw = open(os.path.join(build, "image.bin"), "rb").read()
        self.mv = memoryview(self.raw).cast("I")
        fs = []
        with open(os.path.join(build, "functions.csv")) as f:
            for r in csv.DictReader(f):
                fs.append((int(r["addr"], 16), int(r["size"]), r["name"]))
        fs.sort()
        self.starts = [a for a, _, _ in fs]
        self.names = {a: n for a, _, n in fs}
        self.ends = []
        for i, (a, sz, _) in enumerate(fs):
            e = a + sz
            if i + 1 < len(fs):
                e = min(e, fs[i + 1][0])
            self.ends.append(e)
        self.start_set = set(self.starts)
        # owner[a >> 2] = start of the function whose csv range contains a (0 = none); analyse() adds the
        # addresses only a function's flood reaches (code beyond its clipped range)
        self.owner_map = array("I", bytes(4 * (len(self.mv))))
        for (a, sz, _), e in zip(fs, self.ends):
            n = (e - a) >> 2
            if n > 0:
                self.owner_map[a >> 2:(a >> 2) + n] = array("I", [a]) * n
        jt = json.load(open(os.path.join(build, "jumptables.json")))
        self.tables = {int(t["jr"], 16): [int(x, 16) for x in t["targets"]] for t in jt["tables"]}
        self.table_words = set()
        for t in jt["tables"]:
            base = int(t["base"], 16)
            self.table_words.update(range(base, base + 4 * t["count"], 4))
        self.ra_copies = {int(u["jr"], 16) for u in jt["unresolved"] if "copy of ra" in u["kind"]}
        self.unresolved = {int(u["jr"], 16) for u in jt["unresolved"] if "copy of ra" not in u["kind"]}

    def w(self, a):
        return self.mv[a >> 2]

    def owner(self, a):
        """start of the function that contains the instruction at a (its csv range, else a flood that reaches it)"""
        o = self.owner_map[a >> 2] if 0 <= a < len(self.raw) else 0
        return o or None

    def in_code(self, a):
        return any(lo <= a < hi for lo, hi in CODE_RANGES)

    def end_of(self, start):
        return self.ends[bisect.bisect_left(self.starts, start)]


# ---------------------------------------------------------------------------------------- flow classification
class Flow:
    """Control-flow facts of one instruction.  kind: seq | br | j | jal | jr | jalr | end"""
    __slots__ = ("kind", "target", "likely", "const", "link", "mn", "rs", "rd")

    def __init__(self, kind, mn, target=None, likely=False, const=None, link=False, rs=0, rd=0):
        self.kind, self.mn, self.target, self.likely, self.const, self.link, self.rs, self.rd = kind, mn, target, likely, const, link, rs, rd


BASE = {"beql": "beq", "bnel": "bne", "blezl": "blez", "bgtzl": "bgtz", "bltzl": "bltz", "bgezl": "bgez",
        "bltzal": "bltz", "bgezal": "bgez", "bltzall": "bltz", "bgezall": "bgez"}
# with rs == $zero these compare 0 with 0: always taken, or never
ZERO_COND = {"bgez": True, "blez": True, "bltz": False, "bgtz": False}


def classify(a, w):
    mn = mnemonic(w)
    rs, rt = (w >> 21) & 31, (w >> 16) & 31
    if mn in BRANCH_COND:
        tgt = (a + 4 + (s16(w & 0xFFFF) << 2)) & M32
        base = BASE.get(mn, mn)
        const = None
        if base == "beq" and rs == rt:
            const = True
        elif base == "bne" and rs == rt:
            const = False
        elif base in ZERO_COND and rs == 0:
            const = ZERO_COND[base]
        return Flow("br", mn, tgt, mn in LIKELY, const, mn in LINK)
    if mn == "j":
        return Flow("j", mn, ((a + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2))
    if mn == "jal":
        return Flow("jal", mn, ((a + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2))
    if mn == "jr":
        return Flow("jr", mn, rs=rs)
    if mn == "jalr":
        return Flow("jalr", mn, rs=rs, rd=(w >> 11) & 31)
    if mn in ("break", "eret", "?"):
        return Flow("end", mn)
    return Flow("seq", mn)


class Stats:
    def __init__(self):
        self.functions = 0
        self.stubs = 0
        self.instrs = 0
        self.unhandled = Counter()
        self.unhandled_sites = defaultdict(list)
        self.tables_used = 0
        self.table_entries = 0
        self.unresolved_jr = []
        self.ra_copy_jr = []
        self.bad_targets = []          # (pc, target, kind)
        self.slot_branches = []        # branch/jump in a delay slot
        self.dyn_calls = 0
        self.direct_calls = 0
        self.tail_edges = 0
        self.spin_loops = 0
        self.fallthrough_edges = 0
        self.mnemonics = Counter()
        self.entries_extra = 0


class Xlat:
    """Statement generation for one program."""

    def __init__(self, prog, stats, annotate=False):
        self.p = prog
        self.st = stats
        self.annotate = annotate
        self.flags = set()   # of the function being emitted

    # ---- unhandled / counters -------------------------------------------------------------------
    def unhandled(self, a, w, mn):
        self.st.unhandled[mn] += 1
        if len(self.st.unhandled_sites[mn]) < 5:
            self.st.unhandled_sites[mn].append(a)
        return [f"gt4s_unhandled(c, 0x{a:08X}, 0x{w:08X});"]

    # ---- one non-control instruction -------------------------------------------------------------
    def stmt(self, a, w):
        """C statements for a non-control instruction at a (list of strings, maybe empty)."""
        if w == 0:
            return []
        op, rs, rt, rd, sa, fn = w >> 26, (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31, w & 63
        imm = w & 0xFFFF
        simm = s16(imm)
        mn = mnemonic(w)
        self.st.mnemonics[mn] += 1
        if mn in R3:
            return [f"{R3[mn]}({rd}, {rs}, {rt});"] if rd else []
        if mn in IMM_S:
            return [f"{IMM_S[mn]}({rt}, {rs}, {simm});"] if rt else []
        if mn in IMM_U:
            return [f"{IMM_U[mn]}({rt}, {rs}, 0x{imm:X});"] if rt else []
        if mn == "lui":
            v = (imm << 16) | (0xFFFFFFFF00000000 if imm & 0x8000 else 0)
            if rt:
                if rt == 28 or (imm in (0x1000, 0x1100, 0x1200)):
                    pass
                if imm in (0x1000, 0x1100, 0x1200):
                    self.flags.add("hwbase")
                if imm == 0x7000:
                    self.flags.add("scratchpad")
                return [f"E_LI({rt}, 0x{v:X}ull);"]
            return []
        if mn in SHIFT_I:
            return [f"{SHIFT_I[mn]}({rd}, {rt}, {sa});"] if rd else []
        if mn in SHIFT_I32:
            return [f"{SHIFT_I32[mn]}({rd}, {rt}, {sa + 32});"] if rd else []
        if mn in SHIFT_V:
            return [f"{SHIFT_V[mn]}({rd}, {rt}, {rs});"] if rd else []
        if mn == "movz":
            return [f"E_MOVZ({rd}, {rs}, {rt});"] if rd else []
        if mn == "movn":
            return [f"E_MOVN({rd}, {rs}, {rt});"] if rd else []
        if mn in HILO:
            return [f"{HILO[mn]}({rd});"] if rd else []
        if mn in HILO_W:
            return [f"{HILO_W[mn]}({rs});"]
        if mn in MULDIV:
            m, mf = MULDIV[mn]
            out = [f"{m}({rs}, {rt});"]
            if rd and mf:
                out.append(f"{mf}({rd});")
            return out
        if mn == "mfsa":
            return [f"E_MFSA({rd});"] if rd else []
        if mn == "mtsa":
            return [f"E_MTSA({rs});"]
        if mn == "mtsab":
            return [f"E_MTSAB({rs}, {imm});"]
        if mn == "mtsah":
            return [f"E_MTSAH({rs}, {imm});"]
        hw = getattr(self, "hw_stores", False)
        if mn in LOADS:
            m, ty = LOADS[mn]
            if hw and mn in ("lw", "lwu", "ld"):  # the IPU's pages go to hal/ipu.cpp directly (ee_ctx.h)
                return [f"{m}_IO({rt}, {rs}, {simm});"] if rt else [f"E_LOAD0_IO({ty}, {rs}, {simm});"]
            return [f"{m}({rt}, {rs}, {simm});"] if rt else [f"E_LOAD0({ty}, {rs}, {simm});"]
        if mn in STORES:
            if mn in ("sw", "sd") and hw:
                return [f"{STORES[mn]}_IO({rt}, {rs}, {simm});"]
            return [f"{STORES[mn]}({rt}, {rs}, {simm});"]
        if mn in UNALIGNED:
            if mn in UNALIGNED_LOAD and not rt:
                return []
            return [f"{UNALIGNED[mn]}({rt}, {rs}, {simm});"]
        if mn == "lq":
            return [f"E_LQ{'_IO' if hw else ''}({rt}, {rs}, {simm});"] if rt else []
        if mn == "sq":
            return [f"E_SQ{'_IO' if hw else ''}({rt}, {rs}, {simm});"]
        if mn == "lqc2":
            self.flags.add("vu0")
            return [f"E_LQC2({rt}, {rs}, {simm});"] if rt else []
        if mn == "sqc2":
            self.flags.add("vu0")
            return [f"E_SQC2({rt}, {rs}, {simm});"]
        if mn == "lwc1":
            return [f"E_LWC1({rt}, {rs}, {simm});"]
        if mn == "swc1":
            return [f"E_SWC1({rt}, {rs}, {simm});"]
        if mn in NOPS:
            if mn == "cache":
                self.flags.add("cache")
            if mn == "sync" and (w >> 6) & 0x1F == 0x10:
                self.flags.add("sync.p")
            return []
        if mn == "syscall":
            self.flags.add("syscall")
            return [f"gt4s_syscall(c, 0x{(w >> 6) & 0xFFFFF:X});"]
        if mn in TRAP_COND:
            cond = TRAP_COND[mn][0].format(s=rs, t=rt, i=simm)
            return [f"if ({cond}) gt4s_trap(c, 0x{a:08X}, 0x{w:08X});"]
        if mn == "mfc0":
            self.flags.add("cop0")
            return [f"E_MFC0({rt}, {rd});"] if rt else [f"(void)gt4s_mfc0(c, {rd});"]
        if mn == "mtc0":
            self.flags.add("cop0")
            return [f"E_MTC0({rt}, {rd});"]
        if mn in COP0_PRIV:
            self.flags.add("cop0")
            return [f"gt4s_cop0(c, 0x{a:08X}, 0x{w:08X});"]
        # ---- FPU
        if mn in FPU3:
            return [f"{FPU3[mn]}({sa}, {rd}, {rt});"]
        if mn in FPU2:
            return [f"{FPU2[mn]}({sa}, {rd});"]
        if mn == "sqrt.s":
            return [f"E_SQRT_S({sa}, {rt});"]
        if mn == "rsqrt.s":
            return [f"E_RSQRT_S({sa}, {rd}, {rt});"]
        if mn in FPUACC:
            return [f"{FPUACC[mn]}({rd}, {rt});"]
        if mn in FPUCMP:
            return [f"{FPUCMP[mn]}();" if mn == "c.f.s" else f"{FPUCMP[mn]}({rd}, {rt});"]
        if mn == "mfc1":
            return [f"E_MFC1({rt}, {rd});"] if rt else []
        if mn == "mtc1":
            return [f"E_MTC1({rt}, {rd});"]
        if mn == "cfc1":
            return [f"E_CFC1({rt}, {rd});"] if rt else []
        if mn == "ctc1":
            return [f"E_CTC1({rt}, {rd});"]
        # ---- MMI
        if mn in QBIN:
            return [f"E_Q3({rd}, {rs}, {rt}, q_{mn});"] if rd else []
        if mn in QSHIFT:
            return [f"E_QSH({rd}, {rt}, {sa}, q_{mn});"] if rd else []
        if mn == "qfsrv":
            return [f"E_QFSRV({rd}, {rs}, {rt});"] if rd else []
        if mn == "plzcw":
            return [f"E_PLZCW({rd}, {rs});"] if rd else []
        if mn in QMUL3:
            return [f"{QMUL3[mn]}({rd}, {rs}, {rt});"]
        if mn in ("pdivw", "pdivuw"):
            return [f"E_{mn.upper()}({rs}, {rt});"]
        if mn == "pmfhl":
            return [f"E_PMFHL({rd}, {sa});"]
        if mn == "pmthl":
            return [f"E_PMTHL({rs});"]
        # ---- COP2 (VU0 macro mode)
        if op == 0x12:
            self.flags.add("vu0")
            r = self.vu0(a, w, mn)
            if r is not None:
                return r
        return self.unhandled(a, w, mn)

    # ---- VU0 macro-mode instructions ---------------------------------------------------------------
    def vu0(self, a, w, mn):
        rs, rt, rd, sa, fn = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31, w & 63
        ft, fs, fd = rt, rd, sa
        dest = (w >> 21) & 15
        fsf, ftf = (w >> 21) & 3, (w >> 23) & 3
        if mn == "qmfc2":
            return [f"E_QMFC2({rt}, {rd});"] if rt else []
        if mn == "qmtc2":
            return [f"E_QMTC2({rt}, {rd});"] if rd else []
        if mn == "cfc2":
            return [f"E_CFC2({rt}, {rd});"] if rt else []
        if mn == "ctc2":
            return [f"E_CTC2({rt}, {rd});"]
        if not rs & 0x10:
            return None
        S, T, A = "c->vf[%d].f[k]" % fs, "c->vf[%d].f[k]" % ft, "c->vacc.f[k]"
        Q, I = "c->vq", "c->vi_i"
        bc = fn & 3 if fn < 0x3C else w & 3
        Bc = "c->vf[%d].f[%d]" % (ft, bc)

        def vf(d, expr):
            return [f"E_VU({dest}, &c->vf[{d}], {expr});"] if d else []

        def acc(expr):
            return [f"E_VU({dest}, &c->vacc, {expr});"]
        arith = {0: "{S} + {B}", 1: "{S} - {B}", 2: "{A} + {S} * {B}", 3: "{A} - {S} * {B}",
                 4: "vu_max({S}, {B})", 5: "vu_min({S}, {B})", 6: "{S} * {B}"}
        qops = {0x1C: "{S} * {X}", 0x1D: "vu_max({S}, {X})", 0x1E: "{S} * {X}", 0x1F: "vu_min({S}, {X})",
                0x20: "{S} + {X}", 0x21: "{A} + {S} * {X}", 0x22: "{S} + {X}", 0x23: "{A} + {S} * {X}",
                0x24: "{S} - {X}", 0x25: "{A} - {S} * {X}", 0x26: "{S} - {X}", 0x27: "{A} - {S} * {X}"}
        tops = {0x28: "{S} + {T}", 0x29: "{A} + {S} * {T}", 0x2A: "{S} * {T}", 0x2B: "vu_max({S}, {T})",
                0x2C: "{S} - {T}", 0x2D: "{A} - {S} * {T}", 0x2F: "vu_min({S}, {T})"}

        def fmt(t, X=None):
            return t.format(S=S, T=T, A=A, B=Bc, X=X)
        if fn < 0x3C:
            if fn < 0x1C:
                return vf(fd, fmt(arith[fn >> 2]))
            if fn in qops:
                x = I if fn in (0x1D, 0x1E, 0x1F, 0x22, 0x23, 0x26, 0x27) else Q
                return vf(fd, fmt(qops[fn], x))
            if fn in tops:
                return vf(fd, fmt(tops[fn]))
            if fn == 0x2E:   # vopmsub: fd.xyz = ACC - fs.yzx * ft.zxy
                if not fd:
                    return []
                return [f"E_VU({dest & 14}, &c->vf[{fd}], c->vacc.f[k] - c->vf[{fs}].f[(k + 1) % 3] * c->vf[{ft}].f[(k + 2) % 3]);"]
            if fn == 0x30:
                return [f"E_VIADD({sa}, {rd}, {rt});"] if sa else []
            if fn == 0x31:
                return [f"E_VISUB({sa}, {rd}, {rt});"] if sa else []
            if fn == 0x32:
                imm5 = sa - 32 if sa & 16 else sa
                return [f"E_VIADDI({rt}, {rd}, {imm5});"] if rt else []
            if fn == 0x34:
                return [f"E_VIAND({sa}, {rd}, {rt});"] if sa else []
            if fn == 0x35:
                return [f"E_VIOR({sa}, {rd}, {rt});"] if sa else []
            if fn == 0x38:
                self.flags.add("vcallms")
                return [f"gt4s_vcallms(c, 0x{((w >> 6) & 0x7FFF) * 8:X});"]
            if fn == 0x39:
                self.flags.add("vcallms")
                return ["gt4s_vcallms(c, c->vi[27] * 8);"]
            return None
        o2 = (sa << 2) | (w & 3)
        if o2 < 0x10:
            return acc(fmt(["{S} + {B}", "{S} - {B}", "{A} + {S} * {B}", "{A} - {S} * {B}"][o2 >> 2]))
        if 0x10 <= o2 <= 0x13:
            sc = ("1.0f", "16.0f", "4096.0f", "32768.0f")[o2 - 0x10]
            return [f"E_VU({dest}, &c->vf[{ft}], (float)c->vf[{fs}].s[k] / {sc});"] if ft else []
        if 0x14 <= o2 <= 0x17:
            sc = ("1.0f", "16.0f", "4096.0f", "32768.0f")[o2 - 0x14]
            return [f"E_VUI({dest}, &c->vf[{ft}], vu_cvtw(c->vf[{fs}].f[k] * {sc}));"] if ft else []
        if 0x18 <= o2 <= 0x1B:
            return acc(fmt("{S} * {B}"))
        acc_q = {0x1C: "{S} * {X}", 0x1E: "{S} * {X}", 0x20: "{S} + {X}", 0x21: "{A} + {S} * {X}", 0x22: "{S} + {X}",
                 0x23: "{A} + {S} * {X}", 0x24: "{S} - {X}", 0x25: "{A} - {S} * {X}", 0x26: "{S} - {X}", 0x27: "{A} - {S} * {X}"}
        if o2 in acc_q:
            x = I if o2 in (0x1E, 0x22, 0x23, 0x26, 0x27) else Q
            return acc(fmt(acc_q[o2], x))
        acc_t = {0x28: "{S} + {T}", 0x29: "{A} + {S} * {T}", 0x2A: "{S} * {T}", 0x2C: "{S} - {T}", 0x2D: "{A} - {S} * {T}"}
        if o2 in acc_t:
            return acc(fmt(acc_t[o2]))
        if o2 == 0x1D:
            return [f"E_VU({dest}, &c->vf[{ft}], __builtin_fabsf({S}));"] if ft else []
        if o2 == 0x1F:
            return [f"E_VCLIPW({fs}, {ft});"]
        if o2 == 0x2E:   # vopmula: ACC.xyz = fs.yzx * ft.zxy
            return [f"E_VU({dest & 14}, &c->vacc, c->vf[{fs}].f[(k + 1) % 3] * c->vf[{ft}].f[(k + 2) % 3]);"]
        if o2 == 0x2F:
            return []
        if o2 == 0x30:
            return [f"E_VMOVE({dest}, {ft}, {fs});"] if ft else []
        if o2 == 0x31:
            return [f"E_VMR32({dest}, {ft}, {fs});"] if ft else []
        if o2 == 0x34:
            return [f"E_VLQI({dest if ft else 0}, {ft}, {fs});"]     # into vf0: no lane is written, the pointer still moves
        if o2 == 0x35:
            return [f"E_VSQI({dest}, {fs}, {ft});"]
        if o2 == 0x36:
            return [f"E_VLQD({dest if ft else 0}, {ft}, {fs});"]
        if o2 == 0x37:
            return [f"E_VSQD({dest}, {fs}, {ft});"]
        if o2 == 0x38:
            return [f"E_VQSET(vu_div(c->vf[{fs}].f[{fsf}], c->vf[{ft}].f[{ftf}]));"]
        if o2 == 0x39:
            return [f"E_VQSET(vu_sqrt(c->vf[{ft}].f[{ftf}]));"]
        if o2 == 0x3A:
            return [f"E_VQSET(vu_div(c->vf[{fs}].f[{fsf}], vu_sqrt(c->vf[{ft}].f[{ftf}])));"]
        if o2 == 0x3B:
            return []
        if o2 == 0x3C:
            return [f"E_VMTIR({ft}, {fs}, {fsf});"] if ft else []
        if o2 == 0x3D:
            return [f"E_VMFIR({dest}, {ft}, {fs});"] if ft else []
        if o2 in (0x3E, 0x3F):
            if dest not in (8, 4, 2, 1):
                return None
            lane = {8: 0, 4: 1, 2: 2, 1: 3}[dest]
            if o2 == 0x3E:
                return [f"E_VILWR({dest}, {ft}, {fs}, {lane});"] if ft else []
            return [f"E_VISWR({dest}, {ft}, {fs}, {lane});"]
        if o2 == 0x40:
            return [f"E_VRNEXT({dest if ft else 0}, {ft});"]     # into vf0 the generator still advances R
        if o2 == 0x41:
            return [f"E_VRGET({dest}, {ft});"] if ft else []
        if o2 == 0x42:
            return [f"E_VRINIT({fs}, {fsf});"]
        if o2 == 0x43:
            return [f"E_VRXOR({fs}, {fsf});"]
        return None


# ---------------------------------------------------------------------------------------- function analysis
class Fn:
    """One function: its range, entry points and the result of the flood."""
    __slots__ = ("start", "end", "roots", "F", "labels", "edges", "calls", "slots", "bad")

    def __init__(self, start, end):
        self.start, self.end = start, end
        self.roots = {start}
        self.F = set()        # flow items: addresses control can arrive at (instructions that start a unit)
        self.labels = set()   # branch / jump-table targets and entries inside the range
        self.edges = []       # (pc, target): branches, jumps, fall-through leaving the range
        self.calls = []       # (pc, target) of jal / bal
        self.slots = set()    # addresses executed as delay slots
        self.bad = []         # invalid instruction words reached


class Translator:
    def __init__(self, prog, annotate=False):
        self.p = prog
        self.st = Stats()
        self.x = Xlat(prog, self.st, annotate)
        self.annotate = annotate
        self.fns = {s: Fn(s, e) for s, e in zip(prog.starts, prog.ends)}
        self.entries = set(prog.starts)        # callable names f_XXXXXXXX
        self.extra = defaultdict(set)          # function start -> mid-function entry addresses
        self.host = set()                      # starts whose f_X the host supplies (the translation is f_X_t)
        self.patches = {}                      # start -> [(lines, code)] added to its translation (gen_patches.txt)
        self.tick_dt = set()                   # starts whose 1/60 step becomes a physics tick (tick_dt.txt)
        self.index = {s: i for i, s in enumerate(prog.starts)}   # function -> gt4s_fnrange / gt4s_dirty index

    # ---- pass 1: flood ------------------------------------------------------------------------------
    def flood(self, fn, roots=None):
        """Find the instructions reachable from the entries of fn (or from `roots`).  The flood is not
        confined to fn's csv range (a function's code can run past a function that starts inside it); it
        stops at the start of any other function (a tail edge), at addresses outside the code ranges, and
        at invalid words.  Code two functions share is translated in both."""
        p = self.p
        F, labels, edges, calls, slots, bad = set(), set(), [], [], set(), []
        work = list(fn.roots if roots is None else roots)
        labels.update(work)
        start_set, in_code, me = p.start_set, p.in_code, fn.start

        def go(src, tgt, label=True):
            if (tgt in start_set and tgt != me) or not in_code(tgt):
                edges.append((src, tgt))
            else:
                if label:
                    labels.add(tgt)
                work.append(tgt)
        while work:
            a = work.pop()
            if a in F:
                continue
            F.add(a)
            w = p.w(a)
            fl = classify(a, w)
            k = fl.kind
            if k == "seq":
                if fl.mn == "?":
                    bad.append(a)
                go(a, a + 4, label=False)
            elif k == "end":
                if fl.mn == "?":
                    bad.append(a)
            elif k == "br":
                slots.add(a + 4)
                if fl.link:
                    calls.append((a, fl.target))
                    go(a, a + 8, label=False)
                    continue
                if fl.const is not False:
                    go(a, fl.target)
                if fl.const is not True:
                    go(a, a + 8, label=False)
            elif k == "j":
                slots.add(a + 4)
                go(a, fl.target)
            elif k in ("jal", "jalr"):
                slots.add(a + 4)
                if k == "jal":
                    calls.append((a, fl.target))
                go(a, a + 8, label=False)
            elif k == "jr":
                slots.add(a + 4)
                if fl.rs != 31 and a not in p.ra_copies and a in p.tables:
                    for t in p.tables[a]:
                        go(a, t)
        fn.F, fn.labels, fn.edges, fn.calls, fn.slots, fn.bad = F, labels, edges, calls, slots, bad

    def code_constants(self):
        """32-bit values formed in code by lui rX + addiu/ori rY, rX (within 12 instructions, rX unchanged)"""
        p = self.p
        out = set()
        for s0, e0 in zip(p.starts, p.ends):
            hi = {}
            for a in range(s0, e0, 4):
                w = p.w(a)
                op, rs, rt, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
                if op == 0x0F:                              # lui
                    hi[rt] = (imm << 16, a)
                    continue
                if op in (0x09, 0x0D) and rs in hi and a - hi[rs][1] <= 48:   # addiu / ori
                    base = hi[rs][0]
                    out.add((base + (imm - 0x10000 if op == 0x09 and imm & 0x8000 else imm)) & 0xFFFFFFFF if op == 0x09 else base | imm)
                # a write to a register ends what lui put there
                if op in (0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x18, 0x19, 0x20, 0x21, 0x23, 0x24, 0x25, 0x27, 0x37):
                    hi.pop(rt, None)
                elif op == 0:
                    hi.pop((w >> 11) & 31, None)
        return out

    def analyse(self, log=print):
        """Flood every function, then register the mid-function entries other code needs."""
        p = self.p
        for fn in self.fns.values():
            self.flood(fn)
        om = p.owner_map
        for s, fn in self.fns.items():          # addresses only a flood reaches belong to that function
            for a in fn.F:
                if not om[a >> 2]:
                    om[a >> 2] = s
        # Code pointers in data that land inside a function: EH landing pads and labels the unwinder jumps
        # to.  An entry stub makes each callable; ones nothing reaches are translated if they flow like code.
        from_data = 0
        for lo, hi in DATA_RANGES:
            for a in range(lo, hi, 4):
                v = p.w(a)
                if v & 3 or not p.in_code(v) or a in p.table_words or v in p.start_set:
                    continue
                o = p.owner(v)
                if o is None or v in self.extra[o]:
                    continue
                fn = self.fns[o]
                if v not in fn.F:
                    probe = Fn(fn.start, fn.end)
                    self.flood(probe, roots=[v])
                    if probe.bad or len(probe.F) > 4000:
                        continue
                self.extra[o].add(v)
                self.entries.add(v)
                from_data += 1
        # Code addresses the code itself forms (lui + addiu/ori) that land inside a function: thread
        # entries and callbacks after a call that never returns (0x004654C0 follows a jal to an abort,
        # so the flood swallowed it into the function before).
        from_code = 0
        for v in sorted(self.code_constants()):
            if v & 3 or not p.in_code(v) or v in p.start_set:
                continue
            o = p.owner(v)
            if o is None or v in self.extra[o]:
                continue
            fn = self.fns[o]
            if v not in fn.F:
                probe = Fn(fn.start, fn.end)
                self.flood(probe, roots=[v])
                if probe.bad or len(probe.F) > 4000:
                    continue
            self.extra[o].add(v)
            self.entries.add(v)
            from_code += 1
        self.st.entries_from_code = from_code
        for o, ts in list(self.extra.items()):
            if ts:
                self.fns[o].roots |= ts
                self.flood(self.fns[o])
        # calls into the middle of a function (and edges to non-start addresses) need an entry there
        dirty = set(self.fns)
        rounds = 0
        while dirty:
            rounds += 1
            nxt = set()
            for s in dirty:
                fn = self.fns[s]
                for _, t in fn.edges + fn.calls:
                    if t in self.entries:
                        continue
                    o = p.owner(t)
                    if o is None:
                        continue
                    self.entries.add(t)
                    self.extra[o].add(t)
                    self.fns[o].roots.add(t)
                    nxt.add(o)
            for o in nxt:
                self.flood(self.fns[o])
                for a in self.fns[o].F:
                    if not om[a >> 2]:
                        om[a >> 2] = o
            dirty = nxt
        self.st.entries_extra = sum(len(s) for s in self.extra.values())
        log(f"analysis: {len(self.fns)} functions, {self.st.entries_extra} mid-function entries "
            f"({from_data} from code pointers in data, {self.st.entries_from_code} from code constants), {rounds} flood rounds")

    # ---- pass 2: emission ---------------------------------------------------------------------------
    def jump_to(self, fn, pc, tgt, labels):
        """the statement that continues execution at tgt"""
        if tgt in fn.F:
            labels.add(tgt)
            if tgt <= pc and self.spin_loop(tgt, pc):
                self.st.spin_loops += 1
                return f"{{ E_SPIN(); goto L_{tgt:08X}; }}"
            return f"goto L_{tgt:08X};"
        if tgt in self.entries:
            self.st.tail_edges += 1
            return f"E_TAIL(f_{tgt:08X});"
        self.st.bad_targets.append((pc, tgt, "jump"))
        return f"{{ gt4s_bad_jump(c, 0x{pc:08X}, 0x{tgt:08X}); return; }}"

    STORES = {"sb", "sh", "sw", "sd", "sq", "swl", "swr", "sdl", "sdr", "swc1", "sdc1", "sqc2"}

    def spin_loop(self, tgt, pc):
        """A backward branch at pc to tgt whose body stores nothing: a poll of a device register or of a
        flag an interrupt handler or another thread sets. Its loads must be redone every time round (clang
        otherwise hoists them and makes `jmp .` of the loop), and interrupts must get their chance to run
        (here they run only at a thread's kernel calls)."""
        for a in range(tgt, pc + 8, 4):
            w = self.p.w(a)
            if w and mnemonic(w) in self.STORES:
                return False
        return True

    def call_stmt(self, pc, tgt):
        if tgt in SETJMP_ADDRS and tgt in self.entries:
            self.st.direct_calls += 1
            return (f"{{ const uint32_t jb_ = G32(4); f_{tgt:08X}(c); "
                    f"if (__builtin_setjmp(gt4s_sj_buf(jb_))) __asm__ volatile(\"\" ::: \"memory\"); }}")
        if tgt in self.entries:
            self.st.direct_calls += 1
            return f"f_{tgt:08X}(c);"
        self.st.dyn_calls += 1
        self.st.bad_targets.append((pc, tgt, "call"))
        return f"gt4s_call(c, 0x{tgt:08X});"

    def slot_lines(self, a):
        """statements of the delay slot instruction after the control transfer at a"""
        s = a + 4
        w = self.p.w(s)
        if w and mnemonic(w) == "break":   # `beql rX, $zero, +1; break`: the divide-by-zero trap, taken when rX == 0
            return [f"gt4s_trap(c, 0x{s:08X}, 0x{w:08X});", "return;"]
        if w and classify(s, w).kind != "seq":
            self.st.slot_branches.append(s)
            return self.x.unhandled(s, w, "slot-branch")
        self.st.instrs += 1 if w else 0
        return self.x.stmt(s, w)

    def unit(self, fn, a, labels):
        """(lines, falls_to) for the flow item at a: one instruction, or a control transfer with its slot"""
        p = self.p
        w = p.w(a)
        fl = classify(a, w)
        k = fl.kind
        self.st.instrs += 1 if w else 0
        if k == "seq":
            return self.x.stmt(a, w), a + 4
        if k == "end":
            if fl.mn == "break":
                return [f"gt4s_trap(c, 0x{a:08X}, 0x{w:08X});", "return;"], None
            if fl.mn == "eret":
                self.x.flags.add("cop0")
                return [f"gt4s_cop0(c, 0x{a:08X}, 0x{w:08X});", "return;"], None
            return self.x.unhandled(a, w, "?") + ["return;"], None
        slot = self.slot_lines(a)
        if k == "br":
            tgt = fl.target
            cond = BRANCH_COND[fl.mn].format(s=(w >> 21) & 31, t=(w >> 16) & 31)
            if fl.link:     # bltzal/bgezal(l): the link is written either way; taken = a call
                call = self.call_stmt(a, tgt)
                lines = [f"{{ int b_ = ({cond});", f"GP(31) = 0x{a + 8:X};"]
                if fl.likely:
                    lines += ["if (b_) {"] + slot + [call, "}"]
                else:
                    lines += slot + [f"if (b_) {call}"]
                return lines + ["}"], a + 8
            if fl.const is True:
                return slot + [self.jump_to(fn, a, tgt, labels)], None
            if fl.const is False:
                return ([] if fl.likely else slot), a + 8
            jump = self.jump_to(fn, a, tgt, labels)
            if fl.likely:     # the slot runs only when taken
                return [f"if ({cond}) {{"] + slot + [jump, "}"], a + 8
            if not slot:
                return [f"if ({cond}) {jump}"], a + 8
            return [f"{{ int b_ = ({cond});"] + slot + [f"if (b_) {jump}", "}"], a + 8
        if k == "j":
            return slot + [self.jump_to(fn, a, fl.target, labels)], None
        if k == "jal":
            return [f"GP(31) = 0x{a + 8:X};"] + slot + [self.call_stmt(a, fl.target)], a + 8
        if k == "jalr":
            self.st.dyn_calls += 1
            lines = [f"{{ uint32_t t_ = G32({fl.rs});"]
            if fl.rd:
                lines.append(f"GP({fl.rd}) = 0x{a + 8:X};")
            return lines + slot + ["gt4s_call(c, t_);", "}"], a + 8
        if k == "jr":
            if fl.rs == 31 or a in p.ra_copies:
                if a in p.ra_copies:
                    self.st.ra_copy_jr.append(a)
                return slot + ["return;"], None
            if a in p.tables:
                tg = sorted(set(p.tables[a]))
                self.st.tables_used += 1
                self.st.table_entries += len(tg)
                labels.update(tg)
                lines = [f"{{ uint32_t t_ = G32({fl.rs});"] + slot + ["switch (t_) {"]
                lines += [f"case 0x{t:08X}u: goto L_{t:08X};" for t in tg]
                lines.append(f"default: gt4s_bad_jump(c, 0x{a:08X}, t_); return; }}")
                return lines + ["}"], None
            self.st.unresolved_jr.append(a)
            # a jump to one of this function's own mid-function entries (a label address kept in data:
            # the Adhoc interpreter's computed gotos at 0x00505A40) stays a local goto; through
            # gt4s_jump it re-enters the function as a host call per jump and overflows the host stack
            own = sorted(self.extra.get(fn.start, ()))
            if own:
                lines = [f"{{ uint32_t t_ = G32({fl.rs});"] + slot + ["switch (t_) {"]
                lines += [f"case 0x{t:08X}u: goto L_{t:08X};" for t in own]
                lines.append("default: gt4s_jump(c, t_); return; }")
                return lines + ["}"], None
            return [f"{{ uint32_t t_ = G32({fl.rs});"] + slot + ["gt4s_jump(c, t_);", "return;", "}"], None
        raise AssertionError(k)

    def code_range(self, fn):
        """[lo, hi) of the words fn's translation was made from: its flow items and their delay slots"""
        lo, hi = fn.start, fn.start + 4
        for a in fn.F:
            k = classify(a, self.p.w(a)).kind
            lo = min(lo, a)
            hi = max(hi, a + (4 if k in ("seq", "end") else 8))
        return lo, min(hi, CODE_HI)

    def function_text(self, fn):
        """C source (list of lines) of one function and its entry stubs; leaves the flags in self.x.flags"""
        self.x.flags = set()
        # a function that makes a 0x1000xxxx base (delay slots included) addresses the device registers:
        # its loads and stores go through the *_IO macros (ee_ctx.h): the IPU's pages to hal/ipu.cpp
        # directly, and a sw the hardware acts on at once (VIF0 FBRST) reported to the runtime
        self.x.hw_stores = any((self.p.w(a) >> 16) in (0x3C00 | r for r in range(32)) and (self.p.w(a) & 0xFFFF) == 0x1000
                               and (self.p.w(a) >> 26) == 0x0F for a in set(fn.F) | set(fn.slots) if self.p.w(a))
        extra = sorted(self.extra.get(fn.start, ()))
        labels = set(fn.labels) | set(extra)
        units = []
        for a in sorted(fn.F):
            lines, falls = self.unit(fn, a, labels)
            units.append((a, lines, falls))
        # a unit that does not fall into the next item in address order says where it goes
        tails = {}
        for i, (a, lines, falls) in enumerate(units):
            if falls is not None and (units[i + 1][0] if i + 1 < len(units) else None) != falls:
                if falls not in fn.F:
                    self.st.fallthrough_edges += 1
                tails[i] = self.jump_to(fn, a, falls, labels)
        text = []
        # the flood can reach code below the entry (a backward branch out of the entry's block): the text
        # is in address order, so the entry must be jumped to when it is not the first unit
        if units and units[0][0] != fn.start:
            labels.add(fn.start)
            text.append(f"  goto L_{fn.start:08X};")
        for i, (a, lines, falls) in enumerate(units):
            if a in labels:
                text.append(f"L_{a:08X}:;")
            ann = f"/*{a:08X}*/ " if self.annotate else ""
            text += ["  " + ann + ln for ln in lines]
            if i in tails:
                text.append("  " + tails[i])
        own = f"f_{fn.start:08X}" + ("_t" if fn.start in self.host else "")
        idx = self.index[fn.start]
        out = [f"void {own}(EeCtx *restrict c)", "{"]
        if extra:   # (an entry stub checks first, so c->entry is set only when the code is unchanged)
            out += [f"  if (__builtin_expect(gt4s_dirty[{idx}], 0)) {{ const uint32_t e_ = c->entry ? c->entry : 0x{fn.start:08X}u;",
                    "    c->entry = 0; gt4s_interp(c, e_); return; }"]
        else:
            out.append(f"  E_DIRTY({idx}, 0x{fn.start:08X}u);")
        if extra:
            out += ["  if (c->entry) {", "    uint32_t e_ = c->entry;", "    c->entry = 0;", "    switch (e_) {"]
            out += [f"    case 0x{t:08X}u: goto L_{t:08X};" for t in extra]
            out += ["    default: break;", "    }", "  }"]
        if fn.start in self.tick_dt:
            text = tick_dt_patch(text, fn.start)
        for match, insert in self.patches.get(fn.start, ()):
            text = line_patch(text, fn.start, match, insert)
        out += text
        out.append("}")
        for t in extra:
            out.append(f"void f_{t:08X}(EeCtx *restrict c) {{ E_DIRTY({idx}, 0x{t:08X}u); c->entry = 0x{t:08X}u; E_TAIL({own}); }}")
            self.st.stubs += 1
        self.st.functions += 1
        return out


# Springs written with a 1/60 s step (src/specii/tick_dt.txt): with the car physics in n ticks a frame
# (rt/physics.c) their step is a tick. The constant 0x3C888888 the code builds (lui 0x3C88; ori 0x8888) is
# replaced by gt4s_phys_tick_dt(), which is that constant except inside a tick loop of n > 1.
TICK_DT_ORI = re.compile(r"^(\s*(?:/\*[0-9A-F]{8}\*/ )?)E_ORI\((\d+), \2, 0x8888\);$")
TICK_DT_LI = re.compile(r"E_LI\((\d+), 0x3C880000ull\);$")


def tick_dt_patch(text, start):
    out, hits, prev = [], 0, None
    for ln in text:
        m = TICK_DT_ORI.match(ln)
        if m and prev and TICK_DT_LI.search(prev) and TICK_DT_LI.search(prev).group(1) == m.group(2):
            ln = f"{ln} GP({m.group(2)}) = gt4s_phys_tick_dt();"
            hits += 1
        out.append(ln)
        prev = ln
    if hits != 1:
        raise SystemExit(f"tick_dt.txt: {start:08X} builds 1/60 {hits} times (expected once)")
    return out


# Lines added to a translation (src/specii/gen_patches.txt): "ADDR | lines | code" puts code after the
# lines (one or more in a row, separated by " ; "), which must occur exactly once in the function.
def line_patch(text, start, match, insert):
    want = [m.strip() for m in match.split(" ; ")]
    hits = [i for i in range(len(text) - len(want) + 1)
            if all(text[i + k].strip() == want[k] for k in range(len(want)))]
    if len(hits) != 1:
        raise SystemExit(f"gen_patches.txt: {start:08X} has {len(hits)} matches of {match!r} (expected one)")
    at = hits[0] + len(want)
    return text[:at] + ["  " + insert] + text[at:]


# ---------------------------------------------------------------------------------------- output
FN_DEF = re.compile(r"^void f_([0-9A-F]{8})\(", re.M)
FN_REF = re.compile(r"\bf_([0-9A-F]{8})\b")
PROTO = "void f_%s(EeCtx *restrict c);"


def write_chunks(tr, outdir, chunk_bytes, log):
    """Translate every function and write recomp_NNN.c files.  Returns (files, flags dict)."""
    files, flags = [], {}
    buf, size, idx = [], 0, 0

    def flush():
        nonlocal buf, size, idx
        if not buf:
            return
        body = "\n".join(buf)
        refs = set(FN_REF.findall(body))      # (prototypes for local functions too: they may be defined later)
        name = os.path.join(outdir, f"recomp_{idx:03d}.c")
        with open(name, "w", newline="\n") as f:
            f.write("/* Generated by tools/recomp_full.py from build/specii/image.bin: do not edit. */\n")
            f.write('#include "ee_ctx.h"\n')
            f.write("\n".join(PROTO % r for r in sorted(refs)))
            f.write("\n\n" + body + "\n")
        files.append(name)
        buf, size, idx = [], 0, idx + 1
    for s in tr.p.starts:
        lines = tr.function_text(tr.fns[s])
        flags[s] = set(tr.x.flags)
        text = "\n".join(lines) + "\n"
        buf.append(text)
        size += len(text)
        if size >= chunk_bytes:
            flush()
    flush()
    return files, flags


def code_hash(prog, lo, hi):
    """FNV-1a over the 16-bit halves of the words in [lo, hi): rt/interp.c range_hash"""
    h = 0x811C9DC5
    for a in range(lo, hi, 4):
        w = prog.w(a)
        h = ((h ^ (w & 0xFFFF)) * 0x01000193) & M32
        h = ((h ^ (w >> 16)) * 0x01000193) & M32
    return h


def write_functable(tr, outdir):
    addrs = sorted(tr.entries)
    name = os.path.join(outdir, "functable.c")
    with open(name, "w", newline="\n") as f:
        f.write("/* Generated by tools/recomp_full.py: guest address -> translated function, and the dispatcher. */\n")
        f.write('#include "ee_ctx.h"\n')
        f.write("\n".join(PROTO % ("%08X" % a) for a in addrs))
        f.write("\n\nconst gt4s_fn_entry gt4s_functable[] = {\n")
        f.write("".join("{0x%08Xu, f_%08X},\n" % (a, a) for a in addrs))
        f.write("};\n")
        f.write(f"const uint32_t gt4s_functable_count = {len(addrs)};\n")
        f.write("\n/* per function (gt4s_dirty index): start, code range, hash of the image's words there, flags */\n")
        f.write("const gt4s_fn_range gt4s_fnrange[] = {\n")
        for s in tr.p.starts:
            lo, hi = tr.code_range(tr.fns[s])
            f.write("{0x%08Xu, 0x%08Xu, 0x%08Xu, 0x%08Xu, %d},\n" % (s, lo, hi, code_hash(tr.p, lo, hi), int(s in tr.host)))
        f.write("};\n")
        f.write(f"const uint32_t gt4s_fnrange_count = {len(tr.p.starts)};\n")
        f.write(f"uint8_t gt4s_dirty[{len(tr.p.starts)}];\n")
        f.write(f"const uint32_t gt4s_code_hi = 0x{CODE_HI:08X}u;\n")
        f.write("const uint32_t gt4s_setjmp_addr = 0x%08Xu;\n" % min(SETJMP_ADDRS))
        f.write(r"""
/* the translation of the function or entry at guest address `a`, or 0 */
gt4s_fn gt4s_find(uint32_t a)
{
    uint32_t lo = 0, hi = gt4s_functable_count;
    while (lo < hi) {
        uint32_t m = (lo + hi) >> 1;
        if (gt4s_functable[m].addr < a) lo = m + 1; else hi = m;
    }
    return lo < gt4s_functable_count && gt4s_functable[lo].addr == a ? gt4s_functable[lo].fn : 0;
}

void gt4s_call(EeCtx *c, uint32_t target)
{
    gt4s_fn f = gt4s_find(target);
    if (f) f(c); else gt4s_call_miss(c, target);
}

void gt4s_jump(EeCtx *c, uint32_t target) { gt4s_call(c, target); }
""")
    return name


def write_report(tr, outdir, files, flags, t_translate):
    st = tr.st
    L = []
    L.append("# recomp_full.py report")
    L.append(f"functions emitted            : {st.functions}")
    L.append(f"mid-function entry stubs     : {st.stubs}")
    L.append(f"function table entries       : {len(tr.entries)}")
    L.append(f"instruction words translated : {st.instrs} (non-nop, delay slots included; a slot reached by a jump counts twice)")
    L.append(f"direct calls f_X(c)          : {st.direct_calls}")
    L.append(f"calls through gt4s_call      : {st.dyn_calls} (jalr and calls to addresses without an entry)")
    L.append(f"tail edges (E_TAIL)          : {st.tail_edges} jumps + {st.fallthrough_edges} fall-through")
    L.append(f"spin loops (E_SPIN)          : {st.spin_loops}")
    L.append(f"jump tables used             : {st.tables_used} ({st.table_entries} distinct targets)")
    L.append(f"jr through register, run-time dispatch (gt4s_jump): {len(st.unresolved_jr)} at {' '.join('%08X' % a for a in sorted(st.unresolved_jr))}")
    L.append(f"jr of a copy of $ra (returns): {len(st.ra_copy_jr)} at {' '.join('%08X' % a for a in sorted(st.ra_copy_jr))}")
    L.append(f"instructions routed to gt4s_unhandled: {sum(st.unhandled.values())}")
    for mn, n in st.unhandled.most_common():
        L.append(f"    {mn:12s} {n:6d}  e.g. " + " ".join("%08X" % a for a in st.unhandled_sites[mn]))
    L.append(f"branches/jumps in delay slots: {len(st.slot_branches)} " + " ".join("%08X" % a for a in st.slot_branches[:20]))
    L.append(f"jump/call targets with no function table entry: {len(st.bad_targets)}")
    for pc, t, k in st.bad_targets[:40]:
        L.append(f"    {k} at {pc:08X} -> {t:08X}")
    L.append(f"output files: {len(files)} recomp_NNN.c, {sum(os.path.getsize(f) for f in files) / 1e6:.1f} MB")
    L.append(f"translation time: {t_translate:.1f} s")
    census = Counter()
    for s, fl in flags.items():
        for x in fl:
            census[x] += 1
    L.append("hardware-touching functions (flags.csv): " + ", ".join(f"{k} {v}" for k, v in sorted(census.items())))
    L.append("mnemonics translated (count of instruction words): %d distinct" % len(st.mnemonics))
    L.append("    " + ", ".join(f"{k} {v}" for k, v in st.mnemonics.most_common()))
    path = os.path.join(outdir, "report.txt")
    open(path, "w").write("\n".join(L) + "\n")
    with open(os.path.join(outdir, "flags.csv"), "w") as f:
        f.write("addr,flags\n")
        for s in sorted(flags):
            if flags[s]:
                f.write("%08X,%s\n" % (s, " ".join(sorted(flags[s]))))
    return L


# ---------------------------------------------------------------------------------------- compile check
CLANG_TARGET = "i686-w64-windows-gnu"


def clang_cmd(src, obj, opt):
    return [CLANG, f"--target={CLANG_TARGET}", "-msse2", "-mfpmath=sse", "-fwrapv", "-fno-strict-aliasing",
            "-ffp-contract=off", "-fno-math-errno", opt, "-w", f"-I{INCDIR}", "-c", src, "-o", obj]


def compile_all(srcs, objdir, jobs, opt, log):
    os.makedirs(objdir, exist_ok=True)
    errors, times = [], {}

    def one(src):
        t0 = time.time()
        obj = os.path.join(objdir, os.path.splitext(os.path.basename(src))[0] + ".o")
        r = subprocess.run(clang_cmd(src, obj, opt), capture_output=True, text=True)
        times[src] = time.time() - t0
        if r.returncode != 0 or "error:" in r.stderr:
            errors.append((src, r.stderr))
    t0 = time.time()
    with ThreadPoolExecutor(max_workers=jobs or os.cpu_count() or 4) as ex:
        list(ex.map(one, srcs))
    wall = time.time() - t0
    nerr = sum(e.count("error:") for _, e in errors)
    log(f"compile: {len(srcs)} files, {nerr} errors in {len(errors)} files, wall {wall:.0f} s, cpu {sum(times.values()):.0f} s ({opt})")
    for src, e in errors[:6]:
        log(f"--- {os.path.basename(src)}")
        log("\n".join(e.splitlines()[:30]))
    return nerr, wall, sum(times.values())


def link_check(build, log):
    """Pack the objects into a static library and link it stand-alone (no CRT) to list the undefined symbols
    the host must provide.  Returns the undefined symbol names."""
    objdir = os.path.join(build, "obj")
    lib = os.path.join(build, "libspecii_gen.lib")
    objs = sorted(os.path.join(objdir, f) for f in os.listdir(objdir) if f.endswith(".o"))
    llvm = os.path.dirname(CLANG)
    r = subprocess.run([os.path.join(llvm, "llvm-lib" + EXE), "/nologo", "/machine:x86", f"/out:{lib}"] + objs, capture_output=True, text=True)
    if r.returncode:
        log("llvm-lib failed: " + r.stderr[:2000])
        return None
    exe = os.path.join(build, "link_check.exe")
    r = subprocess.run([os.path.join(llvm, "lld-link" + EXE), "/nologo", "/machine:x86", "/safeseh:no", "/subsystem:console",
                        "/entry:gt4s_link_entry", "/nodefaultlib", "/opt:ref", f"/out:{exe}", lib, "/errorlimit:0"],
                       capture_output=True, text=True)
    undef = sorted(set(re.findall(r"undefined symbol: (\S+)", r.stderr + r.stdout)))
    log(f"link check: {len(objs)} objects -> {os.path.getsize(lib) / 1e6:.0f} MB library; undefined symbols: {len(undef)}"
        + (": " + ", ".join(undef[:20]) if undef else ""))
    if r.returncode and not undef:
        log((r.stderr + r.stdout)[:1500])
    return undef


def run(args):
    t0 = time.time()
    prog = Prog(args.build)
    tr = Translator(prog, annotate=args.annotate)
    if args.host_overrides and os.path.exists(args.host_overrides):
        for ln in open(args.host_overrides):
            ln = ln.split("#")[0].strip()
            if ln:
                tr.host.add(int(ln.split()[0], 16))
        missing = sorted(a for a in tr.host if a not in tr.fns)
        if missing:
            print("host overrides that are not function starts: " + " ".join("%08X" % a for a in missing))
            return 1
    patches = os.path.join(INCDIR, "gen_patches.txt")
    if os.path.exists(patches):
        for ln in open(patches):
            if not ln.strip() or ln.lstrip().startswith("#"):
                continue
            a, match, insert = (x.strip() for x in ln.strip().split(" | ", 2))
            tr.patches.setdefault(int(a, 16), []).append((match, insert))
    tick_dt = os.path.join(INCDIR, "tick_dt.txt")
    if os.path.exists(tick_dt):
        for ln in open(tick_dt):
            ln = ln.split("#")[0].strip()
            if ln:
                tr.tick_dt.add(int(ln.split()[0], 16))
    tr.analyse()
    if args.only:
        for a in args.only:
            s = int(a, 16)
            o = prog.owner(s)
            if o is None:
                print(f"{s:08X}: not in a function")
                continue
            print("\n".join(tr.function_text(tr.fns[o])))
        print("// unhandled:", dict(tr.st.unhandled), file=sys.stderr)
        return 0
    outdir = args.out or os.path.join(args.build, "gen")
    os.makedirs(outdir, exist_ok=True)
    for f in os.listdir(outdir):
        if f.startswith("recomp_") and f.endswith(".c"):
            os.remove(os.path.join(outdir, f))
    files, flags = write_chunks(tr, outdir, args.chunk, print)
    ft = write_functable(tr, outdir)
    t_tr = time.time() - t0
    L = write_report(tr, outdir, files, flags, t_tr)
    print("\n".join(L[:22]))
    print(f"wrote {len(files)} files + functable.c to {outdir} in {t_tr:.1f} s")
    if args.hostlib:
        # the library gt4pc-specii.exe links (CMakeLists.txt): MSVC ABI, the runtime (src/specii/rt/*.c) in, no stubs
        global CLANG_TARGET
        CLANG_TARGET = "i686-pc-windows-msvc"
        objdir = os.path.join(args.build, "obj_host")
        rt = os.path.join(INCDIR, "rt")
        srcs = files + [ft, os.path.join(INCDIR, "ee_fpu.c")] + sorted(
            os.path.join(rt, f) for f in os.listdir(rt) if f.endswith(".c"))
        os.makedirs(objdir, exist_ok=True)
        for f in os.listdir(objdir):
            os.remove(os.path.join(objdir, f))
        nerr, wall, cpu = compile_all(srcs, objdir, args.jobs, args.opt, print)
        if nerr:
            return 1
        lib = os.path.join(args.build, "gt4specii_gen.lib")
        objs = sorted(os.path.join(objdir, f) for f in os.listdir(objdir) if f.endswith(".o"))
        r = subprocess.run([os.path.join(os.path.dirname(CLANG), "llvm-lib" + EXE), "/nologo", "/machine:x86", f"/out:{lib}"] + objs,
                           capture_output=True, text=True)
        print(f"host library: {lib} ({len(objs)} objects)" if not r.returncode else "llvm-lib failed: " + r.stderr[:2000])
        return r.returncode
    if args.compile:
        objdir = os.path.join(args.build, "obj")
        srcs = files + [ft, os.path.join(INCDIR, "ee_fpu.c")]
        stub = os.path.join(INCDIR, "specii_rt_stub.c")
        if os.path.exists(stub):
            srcs.append(stub)
        for f in os.listdir(objdir) if os.path.isdir(objdir) else []:
            os.remove(os.path.join(objdir, f))
        nerr, wall, cpu = compile_all(srcs, objdir, args.jobs, args.opt, print)
        with open(os.path.join(outdir, "report.txt"), "a") as f:
            f.write(f"compile check: {len(srcs)} files, {nerr} errors, wall {wall:.0f} s, cpu {cpu:.0f} s, clang {args.opt}\n")
        if not nerr:
            undef = link_check(args.build, print)
            with open(os.path.join(outdir, "report.txt"), "a") as f:
                f.write(f"link check: undefined symbols {None if undef is None else len(undef)} {undef or ''}\n")
        return 1 if nerr else 0
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--build", default=BUILD)
    ap.add_argument("--out", default=None, help="output dir (default <build>/gen)")
    ap.add_argument("--annotate", action="store_true", help="prefix every statement with /*pc*/")
    ap.add_argument("--only", nargs="*", help="print the C of the functions containing these addresses and exit")
    ap.add_argument("--chunk", type=int, default=1_500_000, help="approximate bytes per recomp_NNN.c")
    ap.add_argument("--compile", action="store_true", help="compile every generated file (clang, i686) into <build>/obj")
    ap.add_argument("--jobs", type=int, default=0)
    ap.add_argument("-O", dest="opt", default="-O1")
    ap.add_argument("--host-overrides", default=os.path.join(INCDIR, "host_overrides.txt"),
                    help="addresses whose f_X the host supplies (the translation becomes f_X_t)")
    ap.add_argument("--hostlib", action="store_true", help="compile for gt4pc-specii.exe (MSVC ABI, runtime included) into <build>/gt4specii_gen.lib")
    return run(ap.parse_args())


if __name__ == "__main__":
    sys.exit(main())
