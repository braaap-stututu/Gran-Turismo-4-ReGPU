#!/usr/bin/env python3
r"""Spec II build, milestone A3: the HAL boundary census.

What it answers (docs/SPEC-II-STAGE2.md section 2): which Spec II functions touch hardware, which of those
retail already replaces with a HAL native (so a bridge can be generated), and which are new.

Inputs (all read-only; nothing from any third-party Spec II source is used):
  D:/GT4_specii/specii/ram.bin            flattened Spec II ELF (address == offset); hook module at 0x68A480
  build/specii/functions.csv (optional)   the A1 function list ("address[,size]" rows). Without it, function starts
                                          come from tools/elf_diff.py discover() (jal targets + code after returns)
  D:/GT4_specii/measure/remap.csv         retail_addr -> beta_addr (beta code == Spec II code) and match class
  build/core/ram.bin, third_party/gt4-decomp/build/functions.csv, config/symbol_addrs.txt   retail side
  src/game/override/**, src/game/runtime/*.c, src/hal/*.cpp, src/host/*.cpp, build/game/gen/stubs.c   the port

Method
  1. scan(): one linear pass over each function's MIPS with a register constant tracker (lui/ori/addiu/addu/or/sll,
     calls clobber the caller-saved registers).  Hardware evidence per function, by kind:
       hard (the translator needs a HAL entry or a native):
         syscall, cop0 (mfc0/mtc0/eret/tlb/bc0), ei_di, vcall (vcallms/vcallmsr), vu0ctrl (ctc2/cfc2 of TPC, CMSAR0,
         FBRST, VPU_STAT, CMSAR1), hw:<window> (an address in an EE register / VU memory / GS window, built by
         lui+ori/addiu and loaded, stored or passed on), hwptr (a load of a hardware address from initialised data)
       soft (plain memory or a no-op on the PC):
         cache, sync (sync.l/sync.p), spr (scratchpad 0x70000000), umirror (0x2xxxxxxx/0x3xxxxxxx/kseg RAM mirrors,
         counted only when used as a load/store base), vu0macro (COP2 macro-mode maths, lqc2/sqc2)
  2. Retail natives: every retail function whose port implementation is not the decomp C: syscall stubs (stubs.c ->
     gt4_syscall), runtime natives (src/game/runtime/*.c), overrides (src/game/override/**), recompiled-from-MIPS
     (recomp_gen*.c), trivial_gen.c, port stubs.  A native "implements hardware" when the retail MIPS it replaces
     touches hardware (hard kinds, same scanner) or its body calls a HAL entry (a gt4_* defined under src/hal).
  3. Map through remap.csv, write the CSVs and print the summary.

Outputs (build/specii/):
  boundary.csv       one row per Spec II function that matches a retail hardware native, or touches hard hardware
  hw_scan.csv        every Spec II function with any hardware evidence (hard or soft) and its kinds
  retail_natives.csv every retail native (hardware or not) with its C signature and Spec II match
  syscalls.csv       syscall numbers: Spec II users, retail users, handled by src/hal/kernel.cpp Dispatch()
  netpaths.csv       Spec II functions on the DNAS / network / ERX / LGAUD paths (seed = direct evidence, caller = jal to a seed)
  boundary_summary.txt  the printed summary

Usage: py -3 tools/specii_boundary.py [--out build/specii]   (run from D:/GT4)"""
import os, sys
# a script here named like a stdlib module would shadow it (tools/dis.py did: numpy -> inspect imports dis): drop this script dir from the path first
_here = os.path.dirname(os.path.abspath(__file__))
sys.path = [p for p in sys.path if os.path.abspath(p or ".") != _here]
import re, csv, bisect, struct, importlib.util, argparse, json
from collections import defaultdict, Counter
from pathlib import Path
import numpy as np

ROOT = Path(__file__).resolve().parent.parent
GT4 = str(ROOT)
SPEC_RAM = "D:/GT4_specii/specii/ram.bin"
REMAP = "D:/GT4_specii/measure/remap.csv"
RETAIL_RAM = ROOT / "build/core/ram.bin"
DECOMP = ROOT / "third_party/gt4-decomp"
RETAIL_FUNCS = DECOMP / "build/functions.csv"
SYMS = DECOMP / "config/symbol_addrs.txt"
ASMF = DECOMP / "config/asm_functions.txt"
STUBS_C = ROOT / "build/game/gen/stubs.c"
OVERRIDE = ROOT / "src/game/override"
RUNTIME = ROOT / "src/game/runtime"
HALDIRS = [ROOT / "src/hal", ROOT / "src/host", ROOT / "src/main.cpp"]
KERNEL = ROOT / "src/hal/kernel.cpp"

# The text segment runs to 0x65FBBC, but the last 0x65D600-0x65FBBC is read-only data (switch tables, float constants):
# tools/elf_diff.py uses 0x65D600 as the end of code (BETA_HI), and the words at 0x65D5E4 disassemble as data.
SPEC_CODE_LO, SPEC_CODE_HI = 0x100000, 0x65D600
HOOK_LO, HOOK_HI = 0x68A480, 0x68D14C
SPEC_DATA_LO, SPEC_DATA_HI = 0x65FC00, 0x8D0FAC
RET_CODE_LO, RET_CODE_HI = 0x100000, 0x6163D0
RET_DATA_LO, RET_DATA_HI = 0x617A80, 0x800000

HARD = {"syscall", "cop0", "vcall", "vu0ctrl", "hwptr"}  # plus every "hw:*"
SOFT = {"cache", "sync", "spr", "umirror", "vu0macro", "ei_di", "cop0_status"}


def is_hard(k):
    return k in HARD or k.startswith("hw:")


# ------------------------------------------------------------------------------------------------ hardware windows
def region(a, ref=False):
    """name of the hardware window an address falls in, or None.  kseg0/1 aliases fold to the physical address.
    ref=True: the address was only built into a register (not loaded or stored through): only real register
    addresses count (an aligned offset inside a known block), so magic constants such as 0x12345678 do not."""
    top = a >> 28
    if 0x70000000 <= a < 0x70004000:
        return "spr"
    p = a & 0x1FFFFFFF if top in (8, 9, 0xA, 0xB) else a
    if not (0x10000000 <= p < 0x20000000):
        return None
    if ref:
        if p & 0xF:  # every register block's registers sit on 16-byte boundaries (VIFcodes like 0x10000004 are not addresses)
            return None
        o = p & 0xFFFF
        hi = p >> 16
        if hi == 0x1000:
            if o < 0x1840 and (o & 0x7FF) <= 0x40:
                return "hw:timer"
            if 0x2000 <= o < 0x2040:
                return "hw:ipu"
            if 0x3000 <= o < 0x30A0:
                return "hw:gif"
            if 0x3800 <= o < 0x3900:
                return "hw:vif0"
            if 0x3C00 <= o < 0x3D00:
                return "hw:vif1"
            if 0x4000 <= o < 0x8000 and (o & 0xFFF) <= 0x10:
                return "hw:fifo"
            if 0x8000 <= o < 0xD500 and (o & 0x3FF) <= 0x80 and not (o & 0xF):
                return "hw:dmac"
            if 0xE000 <= o < 0xE070 and not (o & 0xF):
                return "hw:dmac_ctrl"
            if 0xF000 <= o < 0xF5A0 and not (o & 0xF):
                return "hw:intc_sif"
            return None
        if hi == 0x1100:
            if o == 0 or o == 0x8000:  # 0x11000000 is also the VIF FLUSH code in packet-building constants
                return None
            return "hw:vu0mem" if o < 0x8000 else "hw:vu1mem"
        if hi == 0x1200 and o < 0x1090 and not (o & 7):
            return "hw:gs"
        return None
    if p < 0x10001800 + 0x80:
        return "hw:timer"
    if 0x10002000 <= p < 0x10002100:
        return "hw:ipu"
    if 0x10003000 <= p < 0x10003100:
        return "hw:gif"
    if 0x10003800 <= p < 0x10003900:
        return "hw:vif0"
    if 0x10003C00 <= p < 0x10003D00:
        return "hw:vif1"
    if 0x10004000 <= p < 0x10008000:
        return "hw:fifo"
    if 0x10008000 <= p < 0x1000E000:
        return "hw:dmac"
    if 0x1000E000 <= p < 0x1000F000:
        return "hw:dmac_ctrl"
    if 0x1000F000 <= p < 0x10010000:
        return "hw:intc_sif"
    if 0x11000000 <= p < 0x11008000:
        return "hw:vu0mem"
    if 0x11008000 <= p < 0x11010000:
        return "hw:vu1mem"
    if 0x12000000 <= p < 0x12002000:
        return "hw:gs"
    if 0x1F800000 <= p < 0x20000000 or 0x1E000000 <= p < 0x1F000000 or 0x14000000 <= p < 0x1E000000:
        return "hw:iop_io"
    return "hw:other"


def mirror(a):
    """a RAM alias: uncached 0x2xxxxxxx, uncached-accelerated 0x3xxxxxxx, or kseg0/1"""
    top = a >> 28
    if top in (2, 3):
        return (a & 0x0FFFFFFF) < 0x2000000
    if top in (8, 9, 0xA, 0xB):
        return (a & 0x1FFFFFFF) < 0x2000000
    return False


VU0_CTRL = {26: "TPC", 27: "CMSAR0", 28: "FBRST", 29: "VPU_STAT", 31: "CMSAR1"}
VU0_FLAGS = {16: "STATUS", 17: "MAC", 18: "CLIP", 20: "R", 21: "I", 22: "Q"}

LOADS = {0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x1A, 0x1B, 0x1E, 0x37, 0x30, 0x31, 0x36}
STORES = {0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x1F, 0x3F, 0x38, 0x39, 0x3E}
LOAD_RT = {0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x1A, 0x1B, 0x1E, 0x37, 0x30}  # the ones writing an integer rt
CALLER_SAVED = [2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 24, 25, 31]


def s16(x):
    x &= 0xFFFF
    return x - 0x10000 if x & 0x8000 else x


class Scan:
    """per-function evidence: kinds -> set of detail strings; tags -> set; calls -> set of jal/j targets"""
    __slots__ = ("kinds", "tags", "calls", "syscalls", "consts")

    def __init__(self):
        self.kinds = defaultdict(set)
        self.tags = set()
        self.calls = set()
        self.syscalls = set()
        self.consts = set()


def scan_function(words, base, data_hw=None, tag_find=None, mem_word=None, refs=True, drange=(0x65FC00, 0x8D0FAC)):
    """words: list of ints (uint32) starting at address base.  Returns Scan.
    data_hw: sorted list of data addresses holding a hardware address (for hwptr);  tag_find(addr) -> tag or None
    (strings of interest);  mem_word(addr) -> int for initialised data reads."""
    s = Scan()
    K = s.kinds
    regs = [None] * 32
    regs[0] = 0
    pending_clobber = -1
    n = len(words)
    for i in range(n):
        x = words[i]
        pc = base + 4 * i
        op = x >> 26
        rs = (x >> 21) & 31
        rt = (x >> 16) & 31
        rd = (x >> 11) & 31
        sh = (x >> 6) & 31
        imm = x & 0xFFFF
        dest = -1
        lui_only = False
        val = None  # constant written to dest
        if op == 0:
            f = x & 63
            if f == 0x0C:
                K["syscall"].add("")
                v1 = regs[3]
                # the SDK stubs: addiu v1,zero,N just before
                k = i - 1
                num = None
                while k >= 0 and k >= i - 3:
                    y = words[k]
                    if (y >> 26) == 9 and ((y >> 16) & 31) == 3 and ((y >> 21) & 31) == 0:
                        num = s16(y)
                        break
                    k -= 1
                if num is None and v1 is not None:
                    num = v1 - (1 << 32) if v1 & 0x80000000 else v1
                if num is not None:
                    s.syscalls.add(num)
                    K["syscall"].add(str(num))
            elif f == 0x0F:
                K["sync"].add("p" if sh == 0x10 else "l")
            elif f == 0x0D:
                pass
            elif f == 0x09:
                s.calls.add(-1)  # indirect call
                dest = rd
                pending_clobber = i + 1
            elif f in (0x08, 0x11, 0x13, 0x1A, 0x1B):
                pass
            else:
                dest = rd
                a, b = regs[rs], regs[rt]
                if f in (0x21, 0x2D, 0x20, 0x2C, 0x25) and rt == 0:
                    val = a
                elif f in (0x21, 0x2D, 0x20, 0x2C) and rs == 0:
                    val = b
                elif f in (0x21, 0x2D, 0x20, 0x2C) and a is not None and b is not None:
                    val = (a + b) & 0xFFFFFFFF
                elif f == 0x25 and a is not None and b is not None:
                    val = a | b
                elif f == 0x23 and a is not None and b is not None:
                    val = (a - b) & 0xFFFFFFFF
                elif f == 0x00 and a is None and regs[rt] is not None and rd != 0:
                    val = (regs[rt] << sh) & 0xFFFFFFFF
        elif op == 1:
            if rt in (0x10, 0x11, 0x12, 0x13):  # bltzal/bgezal: calls
                pending_clobber = i + 1
        elif op == 2 or op == 3:
            tgt = ((x & 0x3FFFFFF) << 2) | (pc & 0xF0000000)
            s.calls.add(tgt)
            if op == 3:
                pending_clobber = i + 1
        elif op in (4, 5, 6, 7, 0x14, 0x15, 0x16, 0x17):
            pass
        elif op in (8, 9, 0x18, 0x19):
            dest = rt
            a = regs[rs]
            if a is not None:
                val = (a + s16(imm)) & 0xFFFFFFFF
        elif op in (0xA, 0xB, 0xE):
            dest = rt
        elif op == 0xC:
            dest = rt
            a = regs[rs]
            if a is not None:
                val = a & imm
        elif op == 0xD:
            dest = rt
            a = regs[rs]
            if a is not None:
                val = a | imm
        elif op == 0xF:
            dest = rt
            val = (imm << 16) & 0xFFFFFFFF
            lui_only = True
        elif op == 0x10:  # COP0
            if rs == 0:
                (K["cop0_status"] if rd == 12 else K["cop0"]).add("mfc0 r%d" % rd)
                dest = rt
            elif rs == 4:
                K["cop0"].add("mtc0 r%d" % rd)
            elif rs == 8:
                K["cop0"].add("bc0")
            elif rs >= 0x10:
                f = x & 63
                if f == 0x38:
                    K["ei_di"].add("ei")
                elif f == 0x39:
                    K["ei_di"].add("di")
                elif f == 0x18:
                    K["cop0"].add("eret")
                else:
                    K["cop0"].add("tlb/co %02x" % f)
            else:
                K["cop0"].add("cop0 rs=%d" % rs)
        elif op == 0x11:  # COP1
            if rs in (0, 2):
                dest = rt
        elif op == 0x12:  # COP2 (VU0 macro mode)
            if rs in (2, 6):  # cfc2 / ctc2
                if rd in VU0_CTRL:
                    K["vu0ctrl"].add(("cfc2 " if rs == 2 else "ctc2 ") + VU0_CTRL[rd])
                else:
                    K["vu0macro"].add("")
                if rs == 2:
                    dest = rt
            elif rs >= 0x10:
                f = x & 63
                if f == 0x38:
                    K["vcall"].add("vcallms %d" % ((x >> 6) & 0x7FFF))
                elif f == 0x39:
                    K["vcall"].add("vcallmsr")
                else:
                    K["vu0macro"].add("")
            else:
                K["vu0macro"].add("")
                if rs == 1:
                    dest = rt
        elif op == 0x1C:
            dest = rd
        elif op == 0x2F:
            K["cache"].add("")
        elif op in LOADS or op in STORES:
            base_c = regs[rs]
            if base_c is not None:
                ea = (base_c + s16(imm)) & 0xFFFFFFFF
                r = region(ea)
                if r is not None and r.startswith("hw:other") and ea < 0x10010000 and False:
                    r = None
                if r is not None:
                    K[r].add("%08X" % ea)
                elif mirror(ea) and (ea >> 28) != 0:
                    K["umirror"].add("%08X" % ea)
                elif data_hw is not None and op in LOADS and drange[0] <= ea < drange[1]:
                    j = bisect.bisect_left(data_hw, ea)
                    if j < len(data_hw) and data_hw[j] == ea:
                        K["hwptr"].add("%08X" % ea)
                if tag_find is not None and 0x600000 <= ea < 0x900000:
                    t = tag_find(ea)
                    if t:
                        s.tags.add(t)
                if op in (0x32,):
                    pass
            if op in LOAD_RT:
                dest = rt
        if dest > 0:
            regs[dest] = val
            if val is not None and not lui_only and refs:
                r = region(val, True) if (val >> 24) in (0x10, 0x11, 0x12, 0x1E, 0x1F, 0x14, 0x70, 0xB0, 0xA0, 0x90, 0x80) else None
                if r is not None and not (r == "spr" and val < 0x70000000):
                    K[r].add("%08X" % val)
                if tag_find is not None and 0x600000 <= val < 0x900000:
                    t = tag_find(val)
                    if t:
                        s.tags.add(t)
                if data_hw is not None and drange[0] <= val < drange[1]:
                    s.consts.add(val)
        if pending_clobber == i:  # the delay slot of a call has run
            for c in CALLER_SAVED:
                regs[c] = None
            pending_clobber = -1
        elif pending_clobber == i + 1 and False:
            pass
        regs[0] = 0
    return s


# ------------------------------------------------------------------------------------------------ elf_diff reuse
def load_elf_diff():
    sp = importlib.util.spec_from_file_location("elf_diff", str(ROOT / "tools/elf_diff.py"))
    mod = importlib.util.module_from_spec(sp)
    sp.loader.exec_module(mod)
    return mod


def discover_spec(ram_path):
    """function starts of the Spec II image (code range + the hook module)"""
    ed = load_elf_diff()
    img = ed.Image("specii", ram_path, SPEC_CODE_HI)
    ed.prep(img) if False else None
    starts, jalt = ed.discover(img)
    # jal/j targets into the hook module, discovery inside it
    hook = ed.Image("hook", ram_path, HOOK_HI)
    hook.lo = HOOK_LO
    hook.w = hook.ram[HOOK_LO // 4:HOOK_HI // 4]
    hs, hj = ed.discover(hook)
    hs = [a for a in hs if a != HOOK_LO + 8]
    allw = img.ram
    ext = set()
    for a in range(SPEC_CODE_LO, SPEC_CODE_HI, 4):
        pass
    # jal/j from the main code into the hook range
    w = img.w
    op = w >> 26
    for m in ((op == 3) | (op == 2)).nonzero()[0]:
        t = int(w[m] & 0x3FFFFFF) << 2
        if HOOK_LO <= t < HOOK_HI:
            ext.add(t)
    # and from within the hook (jal targets are covered by discover(); add j targets inside)
    hs = sorted(set(hs) | ext | {HOOK_LO})
    return starts, hs


def read_function_list(path, ram_path):
    """build/specii/functions.csv: a header row or none; the first column is the address (hex), an optional size column
    (max_size/size, bytes) follows.  Returns [(addr, size)] sorted."""
    out = []
    with open(path) as f:
        rows = list(csv.reader(f))
    if rows and not re.match(r"^(0x)?[0-9A-Fa-f]{6,8}$", rows[0][0]):
        hdr = [h.strip().lower() for h in rows[0]]
        rows = rows[1:]
    else:
        hdr = []
    sz_col = next((hdr.index(c) for c in ("max_size", "size", "bytes") if c in hdr), None)
    for r in rows:
        if not r or not r[0].strip():
            continue
        a = int(r[0], 16)
        sz = int(r[sz_col], 0) if sz_col is not None and len(r) > sz_col and r[sz_col] else 0
        out.append((a, sz))
    out.sort()
    return out


def trim(words):
    L = len(words)
    while L > 0 and words[L - 1] == 0:
        L -= 1
    if L > 0:
        x = words[L - 1]
        if x == 0x03E00008 or (x >> 26) == 2 or (x & 0xFC1FFFFF) == 8:
            L += 1
    return min(L, len(words))


# ------------------------------------------------------------------------------------------------ retail side
def load_syms():
    names, a2n = {}, defaultdict(list)
    for line in open(SYMS, errors="replace"):
        m = re.match(r"^(\S+)\s*=\s*0x([0-9A-Fa-f]+);\s*(?://\s*(.*))?", line)
        if m:
            a = int(m.group(2), 16)
            names[m.group(1)] = a
            a2n[a].append(m.group(1))
    return names, a2n


SUBSYS = [(0x100000, "startup"), (0x124208, "gamedata"), (0x1B6890, "media"), (0x1D6FB0, "online"), (0x1FC4D8, "ui"),
          (0x2EA548, "adhoc"), (0x32F028, "race"), (0x44D410, "engine"), (0x494500, "network"), (0x54DBB8, "libstream"),
          (0x596FA0, "runtime"), (0x616400, "end")]


def subsys_of(a):
    return SUBSYS[bisect.bisect_right([s[0] for s in SUBSYS], a) - 1][1]


def strip_comments(t, keep_strings=False):
    """remove comments, string and char literals (replaced by blanks of the same length class)"""
    out = []
    i, n = 0, len(t)
    while i < n:
        c = t[i]
        if c == "/" and i + 1 < n and t[i + 1] == "/":
            j = t.find("\n", i)
            j = n if j < 0 else j
            i = j
        elif c == "/" and i + 1 < n and t[i + 1] == "*":
            j = t.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(" " * 0 + "\n" * t.count("\n", i, j))
            i = j
        elif c == '"' or c == "'":
            q = c
            j = i + 1
            while j < n and t[j] != q:
                if t[j] == "\\":
                    j += 1
                j += 1
            out.append('""' if q == '"' else "0")
            i = j + 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


KW_NOT_FUNC = ("struct", "class", "union", "enum", "namespace", "typedef")


def split_params(p):
    out, d, cur = [], 0, []
    for ch in p:
        if ch in "(<[":
            d += 1
        elif ch in ")>]":
            d -= 1
        if ch == "," and d == 0:
            out.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    last = "".join(cur).strip()
    if last:
        out.append(last)
    return out


def kind_of_type(t):
    """one letter: i 32-bit integer or pointer, f float, d double, L 64-bit integer, Q 128-bit, v void, . varargs"""
    t = t.strip()
    if t == "...":
        return "."
    if "*" in t or "&" in t or "[" in t or "(" in t:
        return "i"
    t = re.sub(r"\b(const|volatile|register|struct|class|unsigned|signed|extern|static|inline|restrict|throw)\b", " ", t)
    toks = re.findall(r"[A-Za-z_]\w*", t)
    if not toks:
        return "i"
    if toks[0] == "void" and len(toks) == 1:
        return "v"
    low = [x.lower() for x in toks]
    if "float" in low or "f32" in low:
        return "f"
    if "double" in low or "f64" in low:
        return "d"
    if low.count("long") >= 2 or any(x in ("s64", "u64", "int64_t", "uint64_t", "int64", "uint64", "i64", "longlong") for x in low):
        return "L"
    if any(x in ("u128", "s128", "__int128", "m128", "int128", "uint128") for x in low):
        return "Q"
    return "i"


def kinds_of_params(ptxt):
    ps = split_params(ptxt)
    if len(ps) == 1 and ps[0].strip() in ("void", ""):
        return ""
    out = ""
    for p in ps:
        # drop the parameter name: kind comes from the type part
        out += kind_of_type(p)
    return out


def kinds_of_ret(head):
    h = re.sub(r'extern\s*"C"|extern\s*""|\bstatic\b|\binline\b|\bthrow\s*\(\s*\)|__attribute__\s*\(\(.*?\)\)', " ", head)
    h = h.strip()
    h = re.sub(r"[A-Za-z_]\w*::$", "", h)
    if not h:
        return "i"  # constructor-like
    return kind_of_type(h)


def parse_defs(raw):
    """function definitions at brace depth 0: [(name, head_text, params_text, body_text, qualified)]"""
    t = strip_comments(raw)
    # drop preprocessor lines
    t = "\n".join("" if l.lstrip().startswith("#") else l for l in t.split("\n"))
    defs = []
    depth = 0
    tdepth = 0
    last = 0
    i, n = 0, len(t)
    ext_c = re.compile(r'extern\s*""\s*$')
    while i < n:
        c = t[i]
        if c == "{":
            if depth == 0:
                header = t[last:i]
                hs = header.strip()
                if ext_c.search(hs) or re.search(r"\bnamespace\b[^=]*$", hs) and "(" not in hs:
                    tdepth += 1
                    last = i + 1
                    i += 1
                    continue
                # a function header ends in ) possibly followed by qualifiers
                m = re.search(r"\)\s*(?:const\s*)?(?:throw\s*\(\s*\)\s*)?(?:volatile\s*)?(?::[^{;]*)?$", hs)
                if m and "(" in hs and not re.match(r"^(typedef|struct|class|union|enum)\b[^(]*$", hs) and "=" not in hs.split("(")[0]:
                    # matching paren of the last ')' before qualifiers
                    close = hs.rfind(")", 0, m.end())
                    d, j = 0, close
                    while j >= 0:
                        if hs[j] == ")":
                            d += 1
                        elif hs[j] == "(":
                            d -= 1
                            if d == 0:
                                break
                        j -= 1
                    # constructors with init lists: `Name(args) : a(1) {` -> use the first '(' group instead
                    if ":" in m.group(0):
                        j = hs.find("(")
                        d = 0
                        k = j
                        while k < len(hs):
                            if hs[k] == "(":
                                d += 1
                            elif hs[k] == ")":
                                d -= 1
                                if d == 0:
                                    close = k
                                    break
                            k += 1
                    pre = hs[:j]
                    mm = re.search(r"((?:[A-Za-z_~]\w*\s*::\s*)*(?:operator\s*[^\s(]+|~?[A-Za-z_]\w*))\s*$", pre)
                    if mm:
                        name = re.sub(r"\s+", "", mm.group(1))
                        head = pre[:mm.start()]
                        ptxt = hs[j + 1:close]
                        # body
                        d2, k = 1, i + 1
                        while k < n and d2:
                            if t[k] == "{":
                                d2 += 1
                            elif t[k] == "}":
                                d2 -= 1
                            k += 1
                        defs.append((name, head, ptxt, t[i:k], "::" in name))
                        i = k
                        last = k
                        continue
                # not a function: skip the block
                d2, k = 1, i + 1
                while k < n and d2:
                    if t[k] == "{":
                        d2 += 1
                    elif t[k] == "}":
                        d2 -= 1
                    k += 1
                i = k
                last = k
                continue
            depth += 1
        elif c == "}":
            if depth == 0 and tdepth > 0:
                tdepth -= 1
                last = i + 1
            else:
                depth -= 1
        elif c == ";" and depth == 0:
            last = i + 1
        i += 1
    return defs


LABEL_RE = re.compile(r"(~?[A-Za-z_][\w:]*)\s*\([^;{}]*\)\s*(?:const\s*)?(?:throw\s*\(\s*\)\s*)?__asm__\s*\(\s*\"(_?[^\"]+)\"\s*\)")
FUNC_NAME_RE = re.compile(r"^_?func_([0-9A-Fa-f]{8})$")


def resolve_name(name, labels, names):
    lab = labels.get(name, name)
    lab = lab.lstrip("_") if lab.startswith("_") and not lab.startswith("__") else lab
    m = FUNC_NAME_RE.match(lab) or FUNC_NAME_RE.match(name)
    if m:
        return int(m.group(1), 16)
    for cand in (lab, name, name.replace("::", "__")):
        if cand in names:
            return names[cand]
    if "::" in name:
        c = name.replace("::", "__")
        if c in names:
            return names[c]
    return None


def hal_symbols():
    """gt4_* entry points defined under src/hal, src/host, src/main.cpp -> defining file"""
    out = {}
    for d in HALDIRS:
        files = [d] if d.is_file() else sorted(list(d.glob("*.cpp")) + list(d.glob("*.c")))
        for fp in files:
            try:
                raw = fp.read_text(errors="replace")
            except Exception:
                continue
            for name, head, ptxt, body, q in parse_defs(raw):
                nm = name.split("::")[-1]
                if nm.startswith("gt4_"):
                    out.setdefault(nm, fp.name)
    return out


HW_HAL_FILES = {"dmac.cpp": "dma", "gif.cpp": "gif", "gs.cpp": "gs", "ipu.cpp": "ipu", "ipu_core.cpp": "ipu", "kernel.cpp": "kernel",
                "iop.cpp": "iop", "iop_cdvd.cpp": "cdvd", "iop_pad.cpp": "pad", "iop_mc.cpp": "mc", "iop_sound.cpp": "sound",
                "iop_bgm.cpp": "sound", "iop_lgdev.cpp": "lgdev", "spu2.cpp": "spu", "vu0.cpp": "vu0", "vu1.cpp": "vu1"}


def classify_calls(body, halsym):
    """HAL entry points a native body calls: (set of names, set of hardware groups)"""
    names = set(re.findall(r"\bgt4_[A-Za-z0-9_]+", body))
    names |= {"hal::" + x for x in re.findall(r"\bhal::([A-Za-z_]\w*)", body)}
    grp = set()
    for nme in names:
        f = halsym.get(nme)
        if nme == "gt4_syscall":
            grp.add("kernel")
        elif nme == "gt4_vu0" or nme.startswith("gt4_vu0"):
            grp.add("vu0")
        elif nme.startswith("gt4_ipu"):
            grp.add("ipu")
        elif nme.startswith("gt4_dmac") or nme.startswith("gt4_sif"):
            grp.add("dma" if "dmac" in nme else "sif")
        elif nme.startswith("gt4_cd_"):
            grp.add("cdvd")
        elif nme == "gt4_cop0_status":
            grp.add("cop0")
        elif f in HW_HAL_FILES:
            grp.add(HW_HAL_FILES[f])
    return names, grp


def build_retail_natives(names, a2n, halsym, log):
    """addr -> list of records {cls, name, src, sig, csig, hal, grp}"""
    recs = defaultdict(list)

    def add(addr, **kw):
        recs[addr].append(kw)

    # (a) stubs.c: syscall stubs, unimplemented, no-ops
    if STUBS_C.exists():
        txt = STUBS_C.read_text(errors="replace")
        for m in re.finditer(r"^(\w[\w \*]*?)\b(\w+)\(([^)]*)\)\s*\{\s*return gt4_syscall\((-?\d+),", txt, re.M):
            nm = m.group(2)
            mm = FUNC_NAME_RE.match(nm)
            addr = int(mm.group(1), 16) if mm else names.get(nm)
            if addr is not None:
                add(addr, cls="syscall-stub", name=nm, src="build/game/gen/stubs.c (tools/port_link.py)", sig="i(iiii)",
                    csig=m.group(1).strip() + " " + nm + "(" + m.group(3) + ")", hal={"gt4_syscall"}, grp={"kernel"}, syscall=int(m.group(4)))
        for m in re.finditer(r'gt4_unimplemented\(0x([0-9A-F]{8})u, "(\w+)"\)', txt):
            add(int(m.group(1), 16), cls="port-stub", name=m.group(2), src="build/game/gen/stubs.c", sig="", csig="", hal=set(), grp=set())
        for m in re.finditer(r"^void (func_([0-9A-F]{8}))\(void\) \{\}", txt, re.M):
            add(int(m.group(2), 16), cls="noop-stub", name=m.group(1), src="build/game/gen/stubs.c", sig="v()", csig="void " + m.group(1) + "(void)",
                hal=set(), grp=set())
    else:  # fall back to asm_functions.txt kernel-call stubs read from the image
        ram = RETAIL_RAM.read_bytes()
        for line in ASMF.read_text().splitlines():
            if "kernel-call" in line and not line.startswith("#"):
                a = int(line.split()[0], 16)
                w = struct.unpack_from("<4I", ram, a)
                num = None
                for x in w:
                    if x >> 16 == 0x2403:
                        num = struct.unpack("<h", struct.pack("<H", x & 0xFFFF))[0]
                add(a, cls="syscall-stub", name="func_%08X" % a, src="(asm_functions.txt)", sig="i(iiii)", csig="", hal={"gt4_syscall"}, grp={"kernel"},
                    syscall=num)

    # (b) runtime natives
    for fp in sorted(RUNTIME.glob("*.c")):
        raw = fp.read_text(errors="replace")
        rel = "src/game/runtime/" + fp.name
        if fp.name.startswith("recomp_gen"):
            for m in re.finditer(r"^/\* (\S+) \(0x([0-9A-F]{8})\) \*/$", raw, re.M):
                add(int(m.group(2), 16), cls="recompiled", name=m.group(1), src="src/game/runtime/recomp_gen*.c", sig="", csig="", hal=set(), grp=set())
            continue
        labels = {m.group(1): m.group(2) for m in LABEL_RE.finditer(raw)}
        for name, head, ptxt, body, q in parse_defs(raw):
            addr = resolve_name(name, labels, names)
            if addr is None:
                continue
            hn, hg = classify_calls(body, halsym)
            cls = "trivial" if fp.name == "trivial_gen.c" else "runtime-native"
            sig = kinds_of_ret(head) + "(" + kinds_of_params(ptxt) + ")"
            add(addr, cls=cls, name=labels.get(name, name).lstrip("_") if labels.get(name) else name, src=rel, sig=sig,
                csig=re.sub(r"\s+", " ", head.strip() + " " + name + "(" + ptxt + ")").strip(), hal=hn, grp=hg)

    # (c) overrides
    unresolved = []
    for fp in sorted(OVERRIDE.rglob("*")):
        if fp.suffix not in (".c", ".cpp"):
            continue
        raw = fp.read_text(errors="replace")
        rel = "src/game/override/" + str(fp.relative_to(OVERRIDE)).replace("\\", "/")
        labels = {m.group(1): m.group(2) for m in LABEL_RE.finditer(raw)}
        defs = parse_defs(raw)
        hn_all, hg_all = classify_calls(strip_comments(raw), halsym)
        found = {}
        stem = fp.stem
        sa = None
        mm = FUNC_NAME_RE.match(stem)
        if mm:
            sa = int(mm.group(1), 16)
        elif stem in names:
            sa = names[stem]
        for name, head, ptxt, body, q in defs:
            if re.match(r"^\s*static\b", head):
                continue
            addr = resolve_name(name, labels, names)
            if addr is None:
                continue
            sig = kinds_of_ret(head) + "(" + ("i" if q else "") + kinds_of_params(ptxt) + ")"
            found[addr] = (name, sig, re.sub(r"\s+", " ", head.strip() + " " + name + "(" + ptxt + ")").strip(), body)
        if sa is not None and sa not in found:
            # the file's own function, defined under a name the resolver did not know (class method etc.)
            cand = [d for d in defs if not re.match(r"^\s*static\b", d[1])
                    and (d[0].replace("::", "__") == stem or d[0].split("::")[-1] == stem.split("__")[-1])]
            if cand:
                name, head, ptxt, body, q = cand[0]
                found[sa] = (name, kinds_of_ret(head) + "(" + ("i" if q else "") + kinds_of_params(ptxt) + ")",
                             re.sub(r"\s+", " ", head.strip() + " " + name + "(" + ptxt + ")").strip(), body)
            else:
                found[sa] = (stem, "", "", "")
        if not found:
            unresolved.append(rel)
        for addr, (name, sig, csig, body) in found.items():
            if body:
                hn, hg = classify_calls(body, halsym)
            else:
                hn, hg = hn_all, hg_all
            # a native whose own body is a thin wrapper may call its HAL through a static helper in the same file
            if not hn:
                hn, hg = hn_all, hg_all
            add(addr, cls="override", name=name, src=rel, sig=sig, csig=csig, hal=hn, grp=hg)
    log("retail natives: %d addresses (%d override files define no resolvable function)" % (len(recs), len(unresolved)))
    return recs, unresolved


PRIO = {"syscall-stub": 0, "runtime-native": 1, "override": 2, "trivial": 3, "noop-stub": 4, "recompiled": 5, "port-stub": 6}


# ------------------------------------------------------------------------------------------------ kernel.cpp dispatch
def load_linked(names):
    """retail addresses some compiled object of the port defines (build/game/nm_cache.json: symbols per object)"""
    out = set()
    p = ROOT / "build/game/nm_cache.json"
    if not p.exists():
        return out
    for v in json.load(open(p)).values():
        for s in v[1]:
            for m in re.finditer(r"func_([0-9A-Fa-f]{8})", s):
                out.add(int(m.group(1), 16))
            if s.startswith("_") and s[1:] in names:
                out.add(names[s[1:]])
    return out


def hw_register_names():
    """address -> name from src/hal/ps2_hw.h (every constant there is cited to ps2tek/ps2sdk/PCSX2)"""
    out = {}
    p = ROOT / "src/hal/ps2_hw.h"
    if p.exists():
        for m in re.finditer(r"PS2_HW_ADDR\((PS2_\w+),\s*(0x[0-9A-Fa-f]+)\)", p.read_text(errors="replace")):
            a = int(m.group(2), 16)
            if a >= 0x10000000:
                out.setdefault(a, m.group(1)[4:])
    return out


def kernel_cases():
    """syscall numbers Dispatch() handles: {n: (comment name, [hal:: callees])}"""
    txt = KERNEL.read_text(errors="replace").replace("\r", "")
    a = txt.find("int Dispatch(")
    b = txt.find('\nextern "C" int gt4_syscall', a)
    groups = []
    cur = None
    for line in txt[a:b].split("\n"):
        labels = re.findall(r"\bcase\s+(0x[0-9A-Fa-f]+|\d+)\s*:", line)
        rest = re.sub(r"\bcase\s+(0x[0-9A-Fa-f]+|\d+)\s*:", "", line)
        cm = re.search(r"//\s*(.*)$", rest)
        code = re.sub(r"//.*$", "", rest).strip()
        if re.match(r"default\s*:", code):
            cur = None
            continue
        if labels:
            if cur is None or cur["body"]:
                cur = {"nums": [], "name": "", "hal": set(), "body": False}
                groups.append(cur)
            cur["nums"] += [int(x, 0) for x in labels]
        if cur is None:
            continue
        if cm and not cur["name"]:
            cur["name"] = cm.group(1).strip()
        if code and code != "{":
            cur["body"] = True
        for h in re.findall(r"\bhal::(\w+)", code):
            cur["hal"].add("hal::" + h)
    cases = {}
    for g in groups:
        for n in g["nums"]:
            cases[n] = (g["name"], sorted(g["hal"]))
    return cases


# ------------------------------------------------------------------------------------------------ net paths
NET_PATS = [
    ("dnas", re.compile(rb"(?i)dnas|ntg_isck")),
    ("erx", re.compile(rb"(?i)erx(?:lib|stub)|liberx|sceerx|\.erx|elo?adp|epspdrv")),
    ("lgaud", re.compile(rb"(?i)lgaud|lgaudio|liblgdev|lgdev")),
    ("net", re.compile(rb"(?i)\binet|\bnetcnf|\bppp|pppoe|\bsmap|\bdev9|ethernet|libnet|libpdi|pdicomm|pdinet|gethostbyname|medius|mgcl|mbill|rtinet|upnp|"
                       rb"network|socket|\bdhcp|msifrpc|ps2ip")),
]


def find_net_strings(ram):
    """sorted [(start, end, category, text)] of printable strings in the data window that match a net pattern"""
    b = ram[SPEC_DATA_LO:SPEC_DATA_HI]
    out = []
    for m in re.finditer(rb"[\x20-\x7e]{4,}", b):
        s = m.group()
        for cat, pat in NET_PATS:
            if pat.search(s):
                out.append((SPEC_DATA_LO + m.start(), SPEC_DATA_LO + m.end(), cat, s[:60].decode("ascii", "replace")))
                break
    return out


# ------------------------------------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=str(ROOT / "build/specii"))
    ap.add_argument("--functions", default=str(ROOT / "build/specii/functions.csv"))
    ap.add_argument("--image", default="", help="Spec II RAM image (default build/specii/image.bin, else the flattened ELF)")
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    summ = []

    def log(s=""):
        print(s)
        summ.append(s)

    names, a2n = load_syms()
    halsym = hal_symbols()
    log("HAL entry points (gt4_* defined under src/hal, src/host, src/main.cpp): %d" % len(halsym))

    # ---- Spec II image + function list
    image = a.image or (str(ROOT / "build/specii/image.bin") if (ROOT / "build/specii/image.bin").exists() else SPEC_RAM)
    spec = np.fromfile(image, dtype="<u4")
    specb = spec.view(np.uint8)
    log("Spec II image: %s%s" % (image, " (hook installer patches applied by tools/specii_image.py)" if image.endswith("image.bin") else " (as flattened from the ELF)"))
    bounds = []
    if os.path.exists(a.functions):
        fl = read_function_list(a.functions, SPEC_RAM)
        log("Spec II functions: %d from %s" % (len(fl), a.functions))
        for k, (s, sz) in enumerate(fl):
            e = s + sz if sz else (fl[k + 1][0] if k + 1 < len(fl) else s + 4)
            if s < HOOK_LO:  # 0x65D600-0x65FBBC is read-only data (tables) that flow-based discovery can run into: not scanned
                if s >= SPEC_CODE_HI:
                    continue
                e = min(e, SPEC_CODE_HI)
            w = spec[s // 4:e // 4].tolist()
            L = trim(w)
            bounds.append((s, 4 * L, w[:L]))
    else:
        s1, s2 = discover_spec(SPEC_RAM)
        starts = sorted(set(s1) | set(s2))
        log("Spec II functions: %d from elf_diff discover() (%d in 0x%X-0x%X, %d in the hook module)" % (
            len(starts), len(s1), SPEC_CODE_LO, SPEC_CODE_HI, len(s2)))
        for k, s in enumerate(starts):
            hi = SPEC_CODE_HI if s < SPEC_CODE_HI else HOOK_HI
            e = starts[k + 1] if k + 1 < len(starts) and starts[k + 1] <= hi else hi
            if s < SPEC_CODE_HI < e:
                e = SPEC_CODE_HI
            w = spec[s // 4:e // 4].tolist()
            L = trim(w)
            if s >= HOOK_LO:  # the module's strings and tables follow its last function: stop after its last return
                for k2 in range(L - 2, -1, -1):
                    if w[k2] == 0x03E00008:
                        L = min(L, k2 + 2)
                        break
            bounds.append((s, 4 * L, w[:L]))

    # data words that are hardware addresses (hwptr)
    dw = spec[SPEC_DATA_LO // 4:SPEC_DATA_HI // 4]
    cand = np.nonzero(((dw >> 24) >= 0x10) & ((dw >> 24) <= 0x12) | ((dw >> 14) == (0x70000000 >> 14)))[0]
    data_hw = []
    for i in cand:
        v = int(dw[i])
        r = region(v)
        if r and (r.startswith("hw:") or r == "spr") and not r.startswith("hw:other"):
            data_hw.append(SPEC_DATA_LO + 4 * int(i))
    data_hw.sort()
    log("initialised data words that are hardware addresses: %d" % len(data_hw))

    # string tags for the net paths
    nets = find_net_strings(specb)
    nstarts = [x[0] for x in nets]

    def tag_find(addr):
        j = bisect.bisect_right(nstarts, addr) - 1
        if j >= 0 and nets[j][0] <= addr < nets[j][1]:
            return nets[j][2] + ":" + str(j)
        return None

    # ---- scan Spec II
    scans = {}
    for s, sz, w in bounds:
        scans[s] = scan_function(w, s, data_hw=data_hw, tag_find=tag_find, refs=s < HOOK_LO)
    # hwptr tables: a constant that points at a data table of hardware addresses
    for s, sc in scans.items():
        if s >= HOOK_LO:  # the hook builds instruction encodings as constants (0x1000xxxx is a branch)
            continue
        for c in sc.consts:
            j = bisect.bisect_left(data_hw, c)
            if j < len(data_hw) and data_hw[j] < c + 0x40 and "hwptr" not in sc.kinds:
                sc.kinds["hwptr"].add("table@%08X" % c)

    # ---- retail side
    rflist = []
    with open(RETAIL_FUNCS) as f:
        next(f)
        for line in f:
            p = line.strip().split(",")
            rflist.append((int(p[0], 16), int(p[1])))
    rflist.sort()
    rram = np.fromfile(str(RETAIL_RAM), dtype="<u4")
    rscan = {}
    rdw = rram[RET_DATA_LO // 4:RET_DATA_HI // 4]
    rdata_hw = []
    for i in np.nonzero(((rdw >> 24) >= 0x10) & ((rdw >> 24) <= 0x12) | ((rdw >> 14) == (0x70000000 >> 14)))[0]:
        r = region(int(rdw[i]))
        if r and (r.startswith("hw:") or r == "spr") and not r.startswith("hw:other"):
            rdata_hw.append(RET_DATA_LO + 4 * int(i))
    rdata_hw.sort()
    for a_, sz in rflist:
        if a_ >= RET_CODE_HI or a_ % 4:
            continue
        w = rram[a_ // 4:(a_ + sz) // 4].tolist()
        w = w[:trim(w)]
        rscan[a_] = scan_function(w, a_, data_hw=rdata_hw, tag_find=None, drange=(RET_DATA_LO, RET_DATA_HI))
    for a_, sc in rscan.items():
        for c in sc.consts:
            j = bisect.bisect_left(rdata_hw, c)
            if j < len(rdata_hw) and rdata_hw[j] < c + 0x40 and "hwptr" not in sc.kinds:
                sc.kinds["hwptr"].add("table@%08X" % c)
    log("retail functions scanned: %d" % len(rscan))
    natives, unresolved_ov = build_retail_natives(names, a2n, halsym, log)

    def best(addr):
        l = natives.get(addr)
        if not l:
            return None
        return sorted(l, key=lambda r: PRIO.get(r["cls"], 9))[0]

    # a retail address that has no function-level scan (not in functions.csv): scan its words to the next function
    def rscan_of(addr):
        if addr in rscan:
            return rscan[addr]
        # find containing function
        k = bisect.bisect_right([x for x, _ in rflist], addr) - 1
        if k >= 0:
            return rscan.get(rflist[k][0])
        return None

    def hard_kinds(sc):
        return sorted(k for k in sc.kinds if is_hard(k)) if sc else []

    # retail natives table
    remap = defaultdict(list)
    with open(REMAP) as f:
        for r in csv.DictReader(f):
            remap[int(r["retail_addr"], 16)].append(r)
    beta_to_retail = defaultdict(list)
    for ra_, rows in remap.items():
        for r in rows:
            beta_to_retail[int(r["beta_addr"], 16)].append((ra_, r))

    hw_native = {}  # retail addr -> record (best)
    rows_rn = []
    for addr in sorted(natives):
        rec = best(addr)
        sc = rscan_of(addr)
        hk = hard_kinds(sc)
        rec_hal_hw = set()
        for r in natives[addr]:
            rec_hal_hw |= r["grp"]
        why = []
        if hk:
            why.append("mips:" + "+".join(hk))
        if rec_hal_hw:
            why.append("hal:" + "+".join(sorted(rec_hal_hw)))
        isnative = rec["cls"] in ("syscall-stub", "runtime-native", "override", "trivial")
        ishw = isnative and bool(why) and rec["cls"] != "trivial"
        if ishw:
            hw_native[addr] = rec
        mp = remap.get(addr, [])
        rows_rn.append(dict(retail_addr="%08X" % addr, name=rec["name"], cls=rec["cls"], source=rec["src"], signature=rec["sig"],
                            c_signature=rec["csig"], hw="yes" if ishw else "no", hw_why=";".join(why),
                            hal_calls=" ".join(sorted(rec["hal"]))[:300], subsys=subsys_of(addr),
                            spec2_addr=";".join(r["beta_addr"] for r in mp), match_class=";".join(r["class"] for r in mp)))
    with open(out / "retail_natives.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows_rn[0].keys()))
        w.writeheader()
        w.writerows(rows_rn)

    with open(out / "retail_hw_natives.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows_rn[0].keys()))
        w.writeheader()
        w.writerows([r for r in rows_rn if r["hw"] == "yes"])

    # retail resolution of any retail address
    linked = load_linked(names)

    def retail_resolution(addr):
        rec = best(addr)
        if rec is None:
            if addr in linked or a2n.get(addr):
                return "decomp-C"
            return "not-linked"
        return rec["cls"]

    # ---- boundary.csv
    cases = kernel_cases()
    regnames = hw_register_names()
    spec_str_cache = {}

    def spec_string(addr):
        if addr in spec_str_cache:
            return spec_str_cache[addr]
        b = specb[addr:addr + 80].tobytes()
        k = b.find(b"\0")
        s = None
        if k >= 5 and all(32 <= c < 127 for c in b[:k]):
            s = b[:k].decode("ascii")
        spec_str_cache[addr] = s
        return s

    def describe(s, sc, rec=None, mc="", rr="", ra0=None):
        """one line: what the function touches"""
        parts = []
        K = sc.kinds
        if K.get("syscall"):
            ns = sorted(sc.syscalls)
            nm = []
            for n in ns[:4]:
                c = cases.get(abs(n))
                lab = c[0].split("(")[0].split(",")[0].strip() if c and c[0] else "0x%02X" % abs(n)
                nm.append("%d %s" % (n, lab))
            parts.append("syscall " + "; ".join(nm) + ("" if len(ns) <= 4 else " +%d" % (len(ns) - 4)))
        for k in sorted(K):
            if k.startswith("hw:") or k == "spr":
                names = []
                for d in sorted(K[k]):
                    a = int(d, 16)
                    nme = regnames.get(a) or regnames.get(a & 0x1FFFFFFF)
                    if nme is None:
                        cand = [x for x in regnames if x <= (a & 0x1FFFFFFF) and (a & 0x1FFFFFFF) - x < 0x100]
                        if cand:
                            x = max(cand)
                            nme = "%s+%X" % (regnames[x], (a & 0x1FFFFFFF) - x)
                    names.append(nme or d)
                if k == "spr":
                    parts.append("scratchpad")
                else:
                    parts.append("%s %s%s" % (k[3:], ",".join(names[:4]), "" if len(names) <= 4 else "+%d" % (len(names) - 4)))
        if K.get("vcall"):
            parts.append("VU0 micro " + ",".join(sorted(K["vcall"])[:3]))
        if K.get("vu0ctrl"):
            parts.append("VU0 ctrl " + ",".join(sorted(K["vu0ctrl"])))
        if K.get("cop0"):
            cn = {0: "Index", 1: "Random", 6: "Wired", 8: "BadVAddr", 9: "Count", 11: "Compare", 12: "Status", 13: "Cause", 14: "EPC", 15: "PRId",
                  16: "Config", 23: "BadPAddr", 24: "Debug", 25: "PerfCtl", 28: "TagLo", 30: "ErrorEPC"}
            ds = []
            for d in sorted(K["cop0"]):
                m = re.match(r"(mfc0|mtc0) r(\d+)", d)
                ds.append("%s %s" % (m.group(1), cn.get(int(m.group(2)), "r" + m.group(2))) if m else d)
            parts.append("cop0 " + ",".join(ds[:4]))
        if K.get("hwptr"):
            parts.append("loads hardware-register pointers from a data table")
        soft = sorted(k for k in K if k in SOFT)
        if soft:
            parts.append("(+" + ",".join(soft) + ")")
        strs = []
        for c in sorted(sc.consts):
            st = spec_string(c)
            if st and len(strs) < 2:
                strs.append(st[:36])
        if strs:
            parts.append("refs " + " | ".join('"%s"' % x for x in strs))
        d = "; ".join(parts)
        if ra0 is not None:
            nm = a2n.get(ra0)
            d += "; retail %08X %s (%s, %s)" % (ra0, nm[0] if nm else "func", mc, rr)
        return d[:300]

    bound_rows = []
    seen = set()
    bmap = {b[0]: (b[1], scans[b[0]]) for b in bounds}
    for ra_, rec in hw_native.items():
        for r in remap.get(ra_, []):
            bz = int(r["beta_addr"], 16)
            cls = r["class"]
            status = "bridge-ok" if cls in ("identical", "imm-only") else "needs-review"
            sz, sc = bmap.get(bz, (0, None))
            hk = sorted(sc.kinds) if sc else []
            why = "hal:" + "+".join(sorted(rec["grp"])) if rec["grp"] else ""
            bound_rows.append(dict(specii_addr="%08X" % bz, retail_addr="%08X" % ra_, retail_native=rec["name"], source=rec["src"],
                                   signature=rec["sig"], match_class=cls, status=status, subclass=rec["cls"],
                                   hw_kinds=" ".join(hk), retail_resolution=rec["cls"], syscall=rec.get("syscall", ""),
                                   description=("retail native %s%s; %s" % (rec["cls"], " " + why if why else "", describe(bz, sc))) if sc else ""))
            seen.add(bz)
    # Spec II hardware functions with no retail hardware native
    for s, (sz, sc) in sorted(bmap.items()):
        hk = hard_kinds(sc)
        if not hk or s in seen:
            continue
        m = beta_to_retail.get(s, [])
        ra_ = rr = ""
        sub = "unmatched"
        mc = ""
        rname = rsrc = rsig = ""
        ra0 = None
        if m:
            ra0, r0 = m[0]
            ra_ = "%08X" % ra0
            mc = r0["class"]
            rr = retail_resolution(ra0)
            rec = best(ra0)
            if rec:
                rname, rsrc, rsig = rec["name"], rec["src"], rec["sig"]
            sub = "matched-" + rr + ("" if mc in ("identical", "imm-only") else "-" + mc)
        sysn = ""
        if len(sc.syscalls) == 1 and sz <= 24:
            n = next(iter(sc.syscalls))
            sysn = n
            sub = "syscall-stub-" + ("handled" if abs(n) in cases else "unhandled") + ("" if not m else "(retail:" + rr + ")")
        bound_rows.append(dict(specii_addr="%08X" % s, retail_addr=ra_, retail_native=rname, source=rsrc, signature=rsig, match_class=mc,
                               status="new-hw", subclass=sub, hw_kinds=" ".join(sorted(sc.kinds)), retail_resolution=rr, syscall=sysn,
                               description=("size %d; " % sz) + describe(s, sc, None, mc, rr, ra0)))
    bound_rows.sort(key=lambda r: (r["status"], r["specii_addr"]))
    cols = ["specii_addr", "retail_addr", "retail_native", "source", "signature", "match_class", "status", "subclass", "hw_kinds",
            "retail_resolution", "syscall", "description"]
    with open(out / "boundary.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=cols)
        w.writeheader()
        w.writerows(bound_rows)

    # new_hw.txt: the readable list
    with open(out / "new_hw.txt", "w") as f:
        stubs_h = [r for r in bound_rows if r["status"] == "new-hw" and r["subclass"].startswith("syscall-stub-handled")]
        stubs_u = [r for r in bound_rows if r["status"] == "new-hw" and r["subclass"].startswith("syscall-stub-unhandled")]
        f.write("# new-hw: Spec II functions that touch hard hardware and have no retail hardware native\n")
        f.write("# addr subclass | what it touches\n")
        for r in bound_rows:
            if r["status"] == "new-hw" and not r["subclass"].startswith("syscall-stub"):
                f.write("%s %s | %s\n" % (r["specii_addr"], r["subclass"], r["description"]))
        f.write("# pure syscall stubs, number handled by kernel.cpp Dispatch(): %d\n" % len(stubs_h))
        f.write(" ".join("%s:%s" % (r["specii_addr"], r["syscall"]) for r in stubs_h) + "\n")
        f.write("# pure syscall stubs, number NOT handled by kernel.cpp Dispatch(): %d\n" % len(stubs_u))
        f.write(" ".join("%s:%s" % (r["specii_addr"], r["syscall"]) for r in stubs_u) + "\n")

    # hw_scan.csv
    with open(out / "hw_scan.csv", "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["specii_addr", "size", "hard", "kinds", "detail", "retail_addr", "match_class", "retail_resolution", "calls"])
        for s, (sz, sc) in sorted(bmap.items()):
            if not sc.kinds:
                continue
            m = beta_to_retail.get(s, [])
            det = []
            for k in sorted(sc.kinds):
                d = sorted(x for x in sc.kinds[k] if x)
                det.append(k + ("[" + ",".join(d[:6]) + ("..." if len(d) > 6 else "") + "]" if d else ""))
            w.writerow(["%08X" % s, sz, "1" if hard_kinds(sc) else "0", " ".join(sorted(sc.kinds)), " ".join(det),
                        "%08X" % m[0][0] if m else "", m[0][1]["class"] if m else "", retail_resolution(m[0][0]) if m else "",
                        len([c for c in sc.calls if c > 0])])

    # ---- call graph (jal / j to a function start)
    calls_of = {s: {c for c in sc.calls if c > 0} for s, (sz, sc) in bmap.items()}
    startset = set(bmap)
    callers = defaultdict(set)
    for s, cs in calls_of.items():
        for c in cs:
            if c in startset and c != s:
                callers[c].add(s)
    rcallers = defaultdict(set)
    for ra_, sc in rscan.items():
        for c in sc.calls:
            if c > 0 and c != ra_:
                rcallers[c].add(ra_)

    # ---- syscalls
    used_spec = defaultdict(set)   # number -> Spec II functions that contain a syscall with that number
    stubs_spec = defaultdict(list)  # number -> pure stubs
    for s, (sz, sc) in bmap.items():
        for n in sc.syscalls:
            used_spec[n].add(s)
        if len(sc.syscalls) == 1 and sz <= 24:
            stubs_spec[next(iter(sc.syscalls))].append(s)
    used_ret = defaultdict(set)
    for ra_, sc in rscan.items():
        for n in sc.syscalls:
            used_ret[n].add(ra_)
    for ra_, l in natives.items():
        for r in l:
            if r.get("syscall") is not None:
                used_ret[r["syscall"]].add(ra_)
    allnums = sorted(set(used_spec) | set(used_ret) | set(cases) | {-n for n in cases}, key=lambda n: (abs(n), n))
    sys_rows = []
    for n in allnums:
        c = abs(n)
        hc = cases.get(c)
        sp = stubs_spec.get(n, [])
        rt = [x for x in used_ret.get(n, ()) if len(rscan[x].words_hint if False else [0]) or True]
        sp_callers = sum(len(callers.get(x, ())) for x in sp)
        rt_callers = sum(len(rcallers.get(x, ())) for x in used_ret.get(n, ()))
        sys_rows.append(dict(number=n, abs="0x%02X" % c, interrupt_variant="yes" if n < 0 else "no",
                             handled="yes" if hc else "NO", kernel_cpp_comment=hc[0] if hc else "",
                             kernel_cpp_hal=" ".join(hc[1]) if hc else "", specii_fns=len(used_spec.get(n, ())),
                             specii_stub=" ".join("%08X" % x for x in sp[:3]), specii_stub_callers=sp_callers,
                             retail_fns=len(used_ret.get(n, ())), retail_stub_callers=rt_callers))
    with open(out / "syscalls.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(sys_rows[0].keys()))
        w.writeheader()
        w.writerows(sys_rows)
    unhandled = sorted(n for n in used_spec if abs(n) not in cases)
    unh_called = [r["number"] for r in sys_rows if r["handled"] == "NO" and r["specii_fns"] and r["specii_stub_callers"] > 0]
    unh_called_new = [r["number"] for r in sys_rows if r["number"] in unh_called and r["retail_stub_callers"] == 0]  # no retail caller either
    stub_nums = set(stubs_spec)
    log("")

    # ---- net paths
    # lgaud rpc id 0x50494C42 as a constant is found through the scan of consts: do a second pass cheaply
    seeds = {}
    for s, (sz, sc) in bmap.items():
        cats = {t.split(":")[0] for t in sc.tags}
        ev = sorted({nets[int(t.split(":")[1])][3] for t in sc.tags})
        # retail online subsystem membership through the remap
        for ra0, r0 in beta_to_retail.get(s, []):
            if subsys_of(ra0) == "online":
                cats.add("online(mDnas/mHttp/mNetwork)")
        if cats:
            seeds[s] = (sorted(cats), ev[:3])
    # the LGAUD RPC id constant
    for s, w in [(b[0], b[2]) for b in bounds]:
        for i in range(len(w) - 1):
            if (w[i] >> 16) == 0x3C02 + 0 and False:
                pass
        # lui rX,0x5049 followed by ori rX,rX,0x4C42
        for i in range(len(w) - 1):
            x, y = w[i], w[i + 1]
            if (x >> 26) == 0xF and (x & 0xFFFF) == 0x5049 and (y >> 26) == 0xD and (y & 0xFFFF) == 0x4C42:
                e = seeds.setdefault(s, ([], []))
                if "lgaud" not in e[0]:
                    e[0].append("lgaud")
                e[1].append("RPC id 0x50494C42")
    rows_net = []
    for s, (cats, ev) in sorted(seeds.items()):
        rows_net.append(["%08X" % s, "seed", "+".join(cats), "; ".join(ev), len(callers.get(s, ()))])
    cs_seen = set()
    for s, (cats, ev) in seeds.items():
        for c in callers.get(s, ()):
            if c not in seeds and (c, "+".join(cats)) not in cs_seen:
                cs_seen.add((c, "+".join(cats)))
                rows_net.append(["%08X" % c, "caller", "+".join(cats), "calls %08X" % s, len(callers.get(c, ()))])
    with open(out / "netpaths.csv", "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["specii_addr", "role", "category", "evidence", "n_callers"])
        w.writerows(rows_net)
    # transitive reach
    reach = set(seeds)
    frontier = list(seeds)
    while frontier:
        nxt = []
        for f_ in frontier:
            for c in callers.get(f_, ()):
                if c not in reach:
                    reach.add(c)
                    nxt.append(c)
        frontier = nxt

    # ================================================================ summary
    def cnt(rows, key):
        return Counter(r[key] for r in rows)

    log("== Spec II functions: %d (code %d, hook module %d)" % (len(bounds), sum(1 for b in bounds if b[0] < HOOK_LO),
                                                               sum(1 for b in bounds if b[0] >= HOOK_LO)))
    kc = Counter()
    kc_hard = Counter()
    nh = ns = 0
    for s, (sz, sc) in bmap.items():
        for k in sc.kinds:
            kc[k] += 1
        if hard_kinds(sc):
            nh += 1
        elif sc.kinds:
            ns += 1
    log("functions with hard hardware evidence: %d;  soft only: %d;  none: %d" % (nh, ns, len(bmap) - nh - ns))
    log("per hardware kind (functions; a function counts once per kind):")
    for k, n in sorted(kc.items(), key=lambda kv: (not is_hard(kv[0]), -kv[1])):
        log("  %-14s %6d  %s" % (k, n, "hard" if is_hard(k) else "soft"))
    log("")
    sc_ = Counter(r["status"] for r in bound_rows)
    log("boundary.csv: %d rows: %s" % (len(bound_rows), ", ".join("%s %d" % (k, v) for k, v in sorted(sc_.items()))))
    mc_ = Counter((r["status"], r["match_class"]) for r in bound_rows)
    for k, v in sorted(mc_.items()):
        log("   %-13s %-10s %5d" % (k[0], k[1] or "-", v))
    log("new-hw by subclass:")
    for k, v in sorted(Counter(r["subclass"] for r in bound_rows if r["status"] == "new-hw").items(), key=lambda kv: -kv[1]):
        log("   %-34s %5d" % (k, v))
    log("hardware kinds by status (functions):")
    kst = defaultdict(Counter)
    for r in bound_rows:
        for k in set(r["hw_kinds"].split()):
            kst[r["status"]][k] += 1
    for st in sorted(kst):
        log("   %-12s %s" % (st, ", ".join("%s %d" % (k, v) for k, v in sorted(kst[st].items(), key=lambda kv: -kv[1]))))
    log("")
    rk = Counter()
    for ra_, sc in rscan.items():
        for k in sc.kinds:
            rk[k] += 1
    log("== Retail natives")
    log("retail functions with each hardware kind: " + ", ".join("%s %d" % kv for kv in sorted(rk.items(), key=lambda kv: (not is_hard(kv[0]), -kv[1]))))
    cc = Counter(r["cls"] for r in rows_rn)
    log("retail replaced functions by class: " + ", ".join("%s %d" % kv for kv in sorted(cc.items(), key=lambda kv: -kv[1])))
    nhw = Counter(r["cls"] for r in rows_rn if r["hw"] == "yes")
    log("  of which implement hardware: %d  (%s)" % (sum(nhw.values()), ", ".join("%s %d" % kv for kv in nhw.items())))
    um = [r for r in rows_rn if r["hw"] == "yes" and not r["spec2_addr"]]
    log("  hardware natives with no Spec II counterpart in remap.csv: %d (retail-only code)" % len(um))
    rh = Counter()
    for ra_, sc in rscan.items():
        if hard_kinds(sc):
            rh[retail_resolution(ra_)] += 1
    log("retail functions with hard hardware evidence by how the port resolves them (total %d): %s" % (
        sum(rh.values()), ", ".join("%s %d" % kv for kv in rh.most_common())))
    log("")
    log("== Syscalls")
    log("Spec II functions containing syscall: %d; distinct numbers: %d; pure kernel stubs (single syscall, <=6 words): %d functions / %d numbers" % (
        sum(1 for s, (sz, sc) in bmap.items() if sc.syscalls), len(used_spec), sum(len(v) for v in stubs_spec.values()), len(stubs_spec)))
    log("kernel.cpp Dispatch() handles %d numbers (decimal list in syscalls.csv)" % len(cases))
    log("numbers Spec II uses that Dispatch() does not handle: %d: %s" % (len(unhandled), ", ".join(str(n) for n in unhandled)))
    log("  of those, with at least one direct jal caller of the Spec II stub: %d: %s" % (len(unh_called), ", ".join(str(n) for n in unh_called) or "none"))
    log("  of those, whose retail twin has no static caller (a new dependency): %d: %s" % (len(unh_called_new), ", ".join(str(n) for n in unh_called_new) or "none"))
    log("")
    log("== DNAS / network / ERX / LGAUD")
    cat_c = Counter()
    for s, (cats, ev) in seeds.items():
        for c in cats:
            cat_c[c] += 1
    log("seed functions (direct evidence): %d  %s" % (len(seeds), dict(cat_c)))
    log("direct callers of a seed (not seeds themselves): %d;  transitive reach (callers of callers...): %d of %d functions" % (
        sum(1 for r in rows_net if r[1] == "caller"), len(reach), len(bmap)))
    (out / "boundary_summary.txt").write_text("\n".join(summ) + "\n")


if __name__ == "__main__":
    main()
