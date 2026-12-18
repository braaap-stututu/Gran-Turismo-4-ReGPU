#!/usr/bin/env python3
"""Hardware-isolation inventory for the GT4 native port.

Goal (owner's rule 5): every SDK (sce*/Sif*/libkernl...) call, MIPS asm block and hardware poke is
routed through a clean boundary function BEFORE gameplay logic is touched. This tool lists them all
and, for each, how the port resolves it today.

Inputs (all read-only):
  third_party/gt4-decomp/src                  the pinned decomp sources (never edited)
  third_party/gt4-decomp/build/functions.csv  function start + max size
  third_party/gt4-decomp/config/*.txt         asm_functions, symbol_addrs, subsystems
  third_party/gt4-decomp/knowledge/attempts.jsonl   SDK names the decomp authors wrote down (hints)
  build/core/ram.bin                          the original executable image (identity mapped)
  build/game/{port_link.log,triage.json,nm_cache.json,gen/stubs.c,src}   what the port did with them
  src/game/{runtime,override}, src/hal, src/host
  src/hal/ps2_hw.h                            the cited hardware-address header (window sizes, families)
  ref_src/pcsx2/pcsx2/R5900OpcodeImpl.cpp     syscall number -> name table (R5900::bios[256])
  ref_src/ps2sdk/ee/kernel/include/syscallnr.h  syscall numbers (ps2sdk)
  port_arc4/gt4.log                           latest race run (stubs/syscalls reached)

Outputs: docs/audit/hw_isolation.md, docs/audit/hw_isolation.json (the .md keeps its SPOTCHECK section).

Usage:
  py -3 tools/check_hw_isolation.py                 write both outputs
  py -3 tools/check_hw_isolation.py --spot N [SEED] print N random entries with raw evidence, for hand checks
  py -3 tools/check_hw_isolation.py --verify N [SEED]  re-check N random entries against rabbitizer
                                                       (the same decoder tools/ee_dis.py uses); exit 1 under 90%
"""
import argparse
import bisect
import csv
import json
import random
import re
import struct
import subprocess
import sys
import time
from collections import Counter, defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEC = ROOT / "third_party" / "gt4-decomp"
SRC = DEC / "src"
GAME = ROOT / "build" / "game"
RUNTIME = ROOT / "src" / "game" / "runtime"
OVERRIDE = ROOT / "src" / "game" / "override"
OUT_MD = ROOT / "docs" / "audit" / "hw_isolation.md"
OUT_JSON = ROOT / "docs" / "audit" / "hw_isolation.json"
CODE_LO, CODE_HI = 0x00100000, 0x00617A80

RESOLUTIONS = ["hal-native", "runtime-native", "recompiled-from-asm", "override", "compiled-as-is",
               "compile-failed->stub", "link-stub", "unresolved"]
GROUPS = ["kernel", "dma", "gif_gs", "vif_vu", "ipu", "sif_iop", "pad", "mc", "cdvd", "sound", "unclassified"]
SUBSYS_ORDER = ["race", "engine", "ui", "gamedata", "startup", "media", "libstream", "runtime", "network", "online", "adhoc"]


def rd(p):
    return Path(p).read_text(encoding="utf-8", errors="replace")


# ---------------------------------------------------------------------------------------------
# reference tables
# ---------------------------------------------------------------------------------------------
def load_hw_header():
    """ps2_hw.h: cited register addresses (name -> value) and the memory-window sizes."""
    regs, sizes = {}, {}
    txt = rd(ROOT / "src" / "hal" / "ps2_hw.h")
    for m in re.finditer(r"PS2_HW_ADDR\((PS2_\w+),\s*(0x[0-9A-Fa-f]+)\)", txt):
        regs[m.group(1)] = int(m.group(2), 16)
    for m in re.finditer(r"PS2_HW_BITS\((PS2_\w+_SIZE),\s*(0x[0-9A-Fa-f]+)\)", txt):
        sizes[m.group(1)] = int(m.group(2), 16)
    return regs, sizes


HW_REGS, HW_SIZES = load_hw_header()


def build_windows():
    """(lo, hi, window name) from the header's cited bases and sizes."""
    w = []
    def add(base, size, name):
        w.append((HW_REGS[base], HW_REGS[base] + HW_SIZES[size], name))
    add("PS2_EE_IO_BASE", "PS2_EE_IO_SIZE", "ee_io")
    add("PS2_VU0_CODE_BASE", "PS2_VU0_CODE_SIZE", "vu_mem")
    add("PS2_VU0_DATA_BASE", "PS2_VU0_DATA_SIZE", "vu_mem")
    add("PS2_VU1_CODE_BASE", "PS2_VU1_CODE_SIZE", "vu_mem")
    add("PS2_VU1_DATA_BASE", "PS2_VU1_DATA_SIZE", "vu_mem")
    add("PS2_GS_PRIV_BASE", "PS2_GS_PRIV_SIZE", "gs_priv")
    add("PS2_SCRATCHPAD_BASE", "PS2_SCRATCHPAD_SIZE", "spr")
    w.append((HW_REGS["PS2_IOP_IO_BASE"], HW_REGS["PS2_IOP_IO_BASE"] + 0x10000, "iop_io"))  # 64 KB per ps2tek Memory Map (cited in ps2_hw.h)
    return sorted(w)


WINDOWS = build_windows()
FAMILY_REGS = sorted((v, k) for k, v in HW_REGS.items() if v >= HW_REGS["PS2_EE_IO_BASE"] and v < HW_REGS["PS2_EE_IO_BASE"] + HW_SIZES["PS2_EE_IO_SIZE"]
                     and not k.endswith(("_BASE", "_SIZE")) and "_" in k[4:])
FAMILY_KEYS = [v for v, _ in FAMILY_REGS]


def family_group(name):
    n = name[4:]
    if re.match(r"D\d*_", n) or n.startswith("DMA"):
        return "dma"
    if n.startswith(("GIF", "GS")):
        return "gif_gs"
    if n.startswith(("VIF", "VU")):
        return "vif_vu"
    if n.startswith("IPU"):
        return "ipu"
    if n.startswith(("SIF", "IOP", "SB")):
        return "sif_iop"
    return "kernel"  # timers, INTC, SIO, MCH, EE_*


def classify_addr(a):
    """Guest address -> (window, group, nearest_cited_register) or None when it is not a hardware window.
    KSEG0/KSEG1 aliases (0x8..-0xB..) are reduced to their physical address first (ps2tek Memory Map,
    cited in ps2_hw.h PS2_KSEG1)."""
    a &= 0xFFFFFFFF
    if 0x80000000 <= a < 0xC0000000:
        a &= 0x1FFFFFFF
    for lo, hi, name in WINDOWS:
        if lo <= a < hi:
            if name == "ee_io":
                i = bisect.bisect_right(FAMILY_KEYS, a) - 1
                reg = FAMILY_REGS[i][1] if i >= 0 else None
                exact = i >= 0 and FAMILY_REGS[i][0] == a
                return name, (family_group(reg) if reg else "kernel"), (reg if exact else (reg + "+" if reg else None))
            if name == "vu_mem":
                return name, "vif_vu", None
            if name == "gs_priv":
                return name, "gif_gs", None
            if name == "iop_io":
                return name, "sif_iop", None
            return name, "spr", None
    return None


def load_syscall_names():
    """R5900::bios[256] (pcsx2 R5900OpcodeImpl.cpp) by syscall number, plus ps2sdk syscallnr.h names."""
    names, cite = {}, ""
    p = ROOT / "ref_src" / "pcsx2" / "pcsx2" / "R5900OpcodeImpl.cpp"
    if p.exists():
        txt = rd(p)
        m = re.search(r"R5900::bios\[256\]\s*=\s*\{(.*?)\n\};", txt, re.S)
        if m:
            line0 = txt[:m.start()].count("\n") + 1
            cite = f"pcsx2/R5900OpcodeImpl.cpp:{line0}"
            body = re.sub(r"//[^\n]*", "", m.group(1))
            for i, s in enumerate(re.findall(r'"([^"]*)"', body)):
                names[i] = s
    # ps2sdk: syscallnr.h defines the i-variants with NEGATIVE numbers (iSetAlarm = -0xfd, iSignalSema = -0x43);
    # they are kept (by magnitude) in a separate table so that a positive number never picks up an i-variant name by accident.
    sdk, sdk_neg = {}, {}
    p = ROOT / "ref_src" / "ps2sdk" / "ee" / "kernel" / "include" / "syscallnr.h"
    if p.exists():
        for m in re.finditer(r"#define\s+__NR_(\w+)\s+\(?(-?0x[0-9a-fA-F]+|-?\d+)\)?", rd(p)):
            v = int(m.group(2), 0)
            if v > 0:
                sdk.setdefault(v, m.group(1))
            elif v < 0:
                sdk_neg.setdefault(-v, m.group(1))
    # ps2sdk ee/kernel/src/alarm.c SysEntry[]: "{0xFC, NULL}, // SetAlarm" names 0xFC..0xFF, which syscallnr.h only has as i-variants
    p = ROOT / "ref_src" / "ps2sdk" / "ee" / "kernel" / "src" / "alarm.c"
    if p.exists():
        for m in re.finditer(r"\{0x([0-9A-Fa-f]{2}),\s*[^}]*\},\s*//\s*(\w+)\s*$", rd(p), re.M):
            sdk.setdefault(int(m.group(1), 16), m.group(2))
    return names, sdk, sdk_neg, cite


SYS_NAMES, SYS_SDK, SYS_SDK_NEG, SYS_CITE = load_syscall_names()


def sys_names2(n):
    """[pcsx2 name, ps2sdk name] for syscall n (None where a table has no entry); RFUnnn_Name -> Name"""
    base = -n if n < 0 else n
    p = SYS_NAMES.get(base)
    if p:
        m = re.match(r"^(\w+?)_i\1$", p)  # "sceSifSetDma_isceSifSetDma": the one name plus its interrupt variant
        if m:
            p = m.group(1)
        m = re.match(r"^RFU\d+_(\w+)$", p)
        if m:
            p = m.group(1)
        elif re.match(r"^RFU\d+$", p):
            p = None
    if n < 0:
        s = SYS_SDK_NEG.get(base) or SYS_SDK.get(base)
        p = ("i" + p) if p and not p.startswith(("i", "_i")) else p
        s = ("i" + s) if s and not s.startswith(("i", "_i")) else s
    else:
        s = SYS_SDK.get(base) or SYS_SDK_NEG.get(base)  # e.g. 0xFD: only defined as iSetAlarm (-0xfd) and alarm.c SysEntry[]
    return p, s


def sys_name(n):
    if n is None:
        return None
    p, s = sys_names2(n)
    if p and s and p.lstrip("_i") != s.lstrip("_i"):
        return f"{p} (pcsx2) / {s} (ps2sdk)"
    return p or s or "UNVERIFIED (no name in pcsx2 bios[] or ps2sdk syscallnr.h)"


SYS_GROUP_RULES = [
    (r"Sif|Deci2", "sif_iop"), (r"Gs|Crt|VSync", "gif_gs"), (r"Dmac|Dma", "dma"),
    (r"Cache|Cop0|CpuConfig|KSeg|Intc|Alarm|Thread|Sema|Event|Handler|Exit|Reset|Exec|Osd|Print|print|PSMode|Machine|MemorySize|Heap|EndOfHeap|Timer|TimerHandler|Pgif|OsdConfig|SetSyscall|Syscall|FindAddress|DispatchThread|ResumeIntr|iSignal|Wakeup|Sleep|Terminate|Suspend|Resume|Rotate|Release|Cancel|Refer|Join|GetThreadId|ChangeThread|Start|Create|Delete|Wait|Poll|Signal", "kernel"),
]


def sys_group(n):
    s = sys_name(n) or ""
    for pat, g in SYS_GROUP_RULES:
        if re.search(pat, s):
            return g
    return "kernel"


def name_group(name):
    n = name.lstrip("_")
    pairs = [(r"^sceSif|^SifCmd|^sceFs|^sceErx|^sceDbc|^sceIo|^sceDev|^sceDev|^sceRpc|^sceTty|^sceLibnet|^sceInet", "sif_iop"),
             (r"^sceCd|^sceCdda", "cdvd"), (r"^sceMc", "mc"), (r"^scePad|^scePad2", "pad"),
             (r"^sceGs|^sceGif|^sceGraph|^sceDma", "gif_gs"), (r"^sceIpu|^sceMpeg", "ipu"), (r"^sceSd|^sceSnd", "sound"),
             (r"^sceVu|^sceVif|^sceVpu", "vif_vu")]
    for pat, g in pairs:
        if re.match(pat, n):
            return g
    return None


# ---------------------------------------------------------------------------------------------
# decomp inventory: functions, symbols, sources
# ---------------------------------------------------------------------------------------------
def load_functions():
    funcs = {}
    with open(DEC / "build" / "functions.csv", newline="") as f:
        r = csv.reader(f)
        next(r)
        for row in r:
            funcs[int(row[0], 16)] = int(row[1])
    return funcs


def load_symbols():
    by_name, by_addr = {}, defaultdict(list)
    for line in rd(DEC / "config" / "symbol_addrs.txt").splitlines():
        m = re.match(r"^(\S+)\s*=\s*0x([0-9A-Fa-f]+);\s*//\s*type:(\w+)", line)
        if m and m.group(3) == "func":
            a = int(m.group(2), 16)
            by_name[m.group(1)] = a
            by_addr[a].append(m.group(1))
    return by_name, by_addr


def load_asm_functions():
    out = {}
    for line in rd(DEC / "config" / "asm_functions.txt").splitlines():
        if line.startswith("#") or not line.strip():
            continue
        parts = line.split(None, 1)
        out[int(parts[0], 16)] = parts[1].strip() if len(parts) > 1 else ""
    return out


def load_subsystems():
    rows = []
    for line in rd(DEC / "config" / "subsystems.txt").splitlines():
        if line.startswith("#") or not line.strip():
            continue
        p = line.split()
        rows.append((int(p[0], 16), p[1]))
    rows.sort()
    return rows


def subsys_of(addr, rows):
    i = bisect.bisect_right([a for a, _ in rows], addr) - 1
    return rows[i][1] if i >= 0 else "unknown"


def sym_addr_from_obj_symbol(sym, by_name):
    """An object-file symbol -> PS2 function address (func_XXXXXXXX, C++ mangled func_X, or a decomp name)."""
    s = sym[1:] if sym.startswith("_") and not sym.startswith("__Z") else sym
    m = re.match(r"^func_([0-9A-F]{8})$", s)
    if m:
        return int(m.group(1), 16)
    m = re.match(r"^_Z(\d+)(.*)$", s) or re.match(r"^_?_Z(\d+)(.*)$", sym)
    if m:
        n = int(m.group(1))
        nm = m.group(2)[:n]
        m2 = re.match(r"^func_([0-9A-F]{8})$", nm)
        if m2:
            return int(m2.group(1), 16)
        return by_name.get(nm)
    return by_name.get(s)


# ---------------------------------------------------------------------------------------------
# MIPS scan (own decoder; --verify re-checks a sample with rabbitizer)
# ---------------------------------------------------------------------------------------------
LOADS = {0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x1A, 0x1B, 0x37, 0x1E, 0x31, 0x36}
STORES = {0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x3F, 0x1F, 0x39, 0x3E}
LOAD_GPR = {0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x1A, 0x1B, 0x37, 0x1E}
ALU_IMM = {0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x18, 0x19}
RD_NODEST = {0x08, 0x0C, 0x0D, 0x0F, 0x11, 0x13, 0x18, 0x19, 0x1A, 0x1B}


def scan_function(ram, addr, size):
    """Direct (own-instruction) hardware facts of one function. Linear constant tracking of lui/ori/addiu
    chains; the tracking resets at jal/jalr/jr, it ignores branch joins (documented limit)."""
    n = max(1, min(size, 0x4000)) // 4
    words = struct.unpack_from("<%dI" % n, ram, addr)
    r = {"syscall": [], "kcall_nums": [], "cop0": set(), "irq": 0, "sync": 0, "cache": 0, "cop2": 0, "mmi": 0,
         "accesses": [], "const_hw": [], "calls": set(), "indirect_calls": 0, "tail": set()}
    val = {}
    lo, hi = addr, addr + n * 4
    for i, w in enumerate(words):
        op = w >> 26
        rs, rt, rd_ = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        imm = w & 0xFFFF
        simm = imm - 0x10000 if imm & 0x8000 else imm
        pc = addr + 4 * i
        if op == 0:
            f = w & 63
            if f == 0x0C:
                v3 = val.get(3)
                num = v3 if v3 is not None and v3 < 0x10000 else None
                if num is not None and num >= 0x8000:
                    num -= 0x10000
                r["syscall"].append(num)
            elif f == 0x0F:
                r["sync"] += 1
            elif f == 0x08:
                if rs == 31:
                    val = {}
                continue
            elif f == 0x09:
                r["indirect_calls"] += 1
                val = {}
                continue
            if f in (0x25, 0x21, 0x2D, 0x2D) and rt == 0 and rs in val:
                val[rd_] = val[rs]
            elif f in (0x21, 0x25, 0x2D) and rs in val and rt in val and f != 0x25:
                val[rd_] = (val[rs] + val[rt]) & 0xFFFFFFFF
            elif f not in RD_NODEST and rd_:
                val.pop(rd_, None)
        elif op in (2, 3):
            t = ((w & 0x3FFFFFF) << 2) | (pc & 0xF0000000)
            if op == 3:
                r["calls"].add(t)
                val = {}
            elif not (lo <= t < hi):
                r["tail"].add(t)
                val = {}
        elif op == 0x0F:
            v = (imm << 16) & 0xFFFFFFFF
            if rt:
                val[rt] = v
            if classify_addr(v) and classify_addr(v)[0] != "spr" and (0x80000000 <= v or True):
                pass
        elif op in (0x0D, 0x09, 0x19, 0x08):
            if rt:
                if rs in val and rs:
                    v = (val[rs] | imm) if op == 0x0D else (val[rs] + simm)
                    val[rt] = v & 0xFFFFFFFF
                    c = classify_addr(val[rt])
                    if c:
                        r["const_hw"].append((pc, val[rt]))
                elif op == 0x09 and rs == 0:
                    val[rt] = simm & 0xFFFFFFFF
                elif op == 0x0D and rs == 0:
                    val[rt] = imm
                else:
                    val.pop(rt, None)
        elif op in ALU_IMM:
            if rt:
                val.pop(rt, None)
        elif op == 0x10:
            if rs == 0:
                r["cop0"].add(("mfc0", rd_)); val.pop(rt, None)
            elif rs == 4:
                r["cop0"].add(("mtc0", rd_))
            elif rs == 0x10:
                f = w & 63
                if f == 0x38 or f == 0x39:
                    r["irq"] += 1
                else:
                    r["cop0"].add(("cop0op", f))
            else:
                r["cop0"].add(("bc0", 0))
        elif op == 0x12:
            r["cop2"] += 1
            if rs in (1, 2):
                val.pop(rt, None)
        elif op == 0x1C:
            r["mmi"] += 1
            val.pop(rd_, None)
        elif op == 0x2F:
            r["cache"] += 1
        if op in LOADS or op in STORES:
            if rs in val and rs:
                eff = (val[rs] + simm) & 0xFFFFFFFF
                c = classify_addr(eff)
                if c:
                    r["accesses"].append((pc, eff, "r" if op in LOADS else "w"))
            if op in LOAD_GPR and rt:
                val.pop(rt, None)
    # kernel-call stub tables: pairs of (break|syscall word, addiu $zero,$zero,N)
    for i in range(len(words) - 1):
        if (words[i] == 0x0000004D or words[i] == 0x0000000C) and words[i + 1] >> 16 == 0x2400:
            r["kcall_nums"].append(words[i + 1] & 0xFFFF)
    return r


# ---------------------------------------------------------------------------------------------
# source scan
# ---------------------------------------------------------------------------------------------
ASM_START = re.compile(r"\b(?:__asm__|__asm|asm)\b(\s*(?:volatile|__volatile__|__volatile)?\s*)\(")
STRIP = re.compile(r"//[^\n]*|/\*.*?\*/|\"(?:[^\"\\\n]|\\.)*\"|'(?:[^'\\\n]|\\.)*'", re.S)
STRING = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
HEXLIT = re.compile(r"\b0[xX]([0-9A-Fa-f]{7,8})(?:[uUlL]{0,3})\b")

MN_COP0 = {"mfc0", "mtc0", "bc0f", "bc0t", "bc0fl", "bc0tl", "eret", "tlbr", "tlbwi", "tlbwr", "tlbp", "mfsa", "mtsa-"}
MN_IRQ = {"ei", "di"}
MN_SYNC = {"sync", "sync.l", "sync.p"}
MN_SYS = {"syscall", "break"}
MN_PERF = {"mfpc", "mtpc", "mfps", "mtps"}
MN_VU0 = {"lqc2", "sqc2", "qmfc2", "qmtc2", "cfc2", "ctc2", "mfc2", "mtc2", "vcallms", "vcallmsr", "vnop", "vwaitq", "vrnext", "vrget", "vrinit", "vrxor",
          "vsqrt", "vrsqrt", "vdiv", "viadd", "viaddi", "vilwr", "viswr", "vlqi", "vsqi", "vlqd", "vsqd", "vmtir", "vmfir", "vclipw", "vclip"}
MN_FPU_EXTRA = {"rsqrt.s", "sqrt.s", "min.s", "max.s", "abs.s"}


def mn_category(m):
    m = m.lower()
    if m in MN_COP0:
        return "cop0"
    if m in MN_IRQ:
        return "irq"
    if m in MN_SYNC:
        return "sync"
    if m in MN_SYS:
        return "syscall"
    if m == "cache":
        return "cache"
    if m in MN_PERF:
        return "perf"
    if m in MN_VU0 or (m.startswith("v") and re.match(r"^v[a-z0-9]+(\.[xyzw]+)?$", m) and m not in ("vnop",)) or m == "vnop":
        return "cop2"
    if m.endswith(".s") or m in MN_FPU_EXTRA:
        return "fpu"
    if m in ("daddu", "dsll", "dsrl", "dsra", "dsll32", "dsrl32", "dsra32", "ld", "sd", "lq", "sq", "movz", "movn", "nop", "move", "addu", "subu", "or", "and", "xor", "sll", "srl", "sra"):
        return "alu64"  # plain R5900 integer ALU / load-store: not hardware, not MMI
    if m.startswith("p") or m in ("mult", "multu", "mult1", "multu1", "madd", "maddu", "div1", "divu1", "mfhi1", "mflo1", "mfhi", "mflo", "mthi", "mtlo"):
        return "mmi"
    return "other"


HW_CATS = {"cop0", "irq", "sync", "syscall", "cache", "perf", "cop2"}


def balanced(text, i):
    """index after the paren matching text[i]=='(' (string/char aware), or -1"""
    depth, j, n = 0, i, len(text)
    while j < n:
        c = text[j]
        if c == '"':
            j += 1
            while j < n and text[j] != '"':
                j += 2 if text[j] == "\\" else 1
        elif c == "'":
            j += 1
            while j < n and text[j] != "'":
                j += 2 if text[j] == "\\" else 1
        elif c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return j + 1
        j += 1
    return -1


def strip_comments_only(text):
    def blank(m):
        s = m.group(0)
        if s[0] in "\"'":
            return s
        return re.sub(r"[^\n]", " ", s)
    return STRIP.sub(blank, text)


def asm_statements(text):
    """[(line, volatile, template, outputs_present, category list)] for every non-label asm statement."""
    clean = strip_comments_only(text)
    out = []
    for m in ASM_START.finditer(clean):
        o = m.end() - 1
        e = balanced(clean, o)
        if e < 0:
            continue
        body = clean[o + 1:e - 1]
        first = body
        # first top-level section (before ':') is the template
        depth, cut = 0, len(body)
        j = 0
        instr = False
        while j < len(body):
            c = body[j]
            if c == '"':
                j += 1
                while j < len(body) and body[j] != '"':
                    j += 2 if body[j] == "\\" else 1
            elif c in "([":
                depth += 1
            elif c in ")]":
                depth -= 1
            elif c == ":" and depth == 0:
                cut = j
                break
            j += 1
        tmpl = "".join(STRING.findall(body[:cut]))
        tmpl = re.sub(r"\s+", " ", tmpl.replace("\\n", ";").replace("\\t", " ")).strip(" ;")
        vol = bool(m.group(1).strip())
        lbl = re.match(r"^[A-Za-z_][A-Za-z0-9_$.]*$", tmpl)
        if lbl and not vol and mn_category(tmpl) in ("other",) and tmpl.lower() not in ("nop",):
            continue  # symbol-name label (__asm__("func_X")), not an instruction
        if not tmpl or tmpl.startswith(("_ZTV", "func_", "D_", "_func_", "_D_")) and " " not in tmpl:
            continue
        mns = []
        for ins in tmpl.split(";"):
            ins = ins.strip()
            if ins:
                mns.append(ins.split()[0].lower())
        cats = sorted({mn_category(x) for x in mns})
        if re.search(r"\$(28|gp)\b", tmpl) and set(cats) <= {"alu64", "other"}:
            cats = ["abi_gp"]  # e.g. func_005861D0 daddu old,$28,$0 / daddu $28,next,$0: swaps the ABI global pointer between threads (ee_dis.py 005861EC-005861F0)
        out.append((clean.count("\n", 0, m.start()) + 1, vol, tmpl, mns, cats))
    return out


def source_literals(text):
    clean = strip_comments_only_all(text)
    out = []
    for m in HEXLIT.finditer(clean):
        v = int(m.group(1), 16)
        c = classify_addr(v)
        if not c:
            continue
        pre = clean[max(0, m.start() - 48):m.start()]
        ctx = "deref" if re.search(r"(\*\s*\)\s*\(?\s*$|REG\w*\s*\(\s*$|\*\s*\(\s*(?:volatile\s+)?[\w\s]*\*\s*\)\s*\(?\s*$|\[\s*$|volatile[^;]*$)", pre) else "bare"
        out.append((clean.count("\n", 0, m.start()) + 1, v, c[0], c[1], ctx))
    return out


STRIP_ALL = re.compile(r"//[^\n]*|/\*.*?\*/|\"(?:[^\"\\\n]|\\.)*\"|'(?:[^'\\\n]|\\.)*'", re.S)


def strip_comments_only_all(text):
    return STRIP_ALL.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


# ---------------------------------------------------------------------------------------------
# port state
# ---------------------------------------------------------------------------------------------
class PortState:
    def __init__(self, by_name):
        self.by_name = by_name
        self.native_log = set()          # decomp objects dropped for a native (port_link.log)
        log = GAME / "port_link.log"
        if log.exists():
            for m in re.finditer(r"native override replaces (\S+)\.o", rd(log)):
                self.native_log.add(m.group(1))
        self.triage = {}
        t = GAME / "triage.json"
        if t.exists():
            self.triage = json.loads(rd(t)).get("failures", {})
        self.nm = {}
        nmf = GAME / "nm_cache.json"
        if nmf.exists():
            self.nm = json.loads(rd(nmf))
        self.obj_defs = {}      # rel source (no suffix) -> set of defined symbols
        self.rt_defs = {}       # rt object stem -> (defined, undefined)
        for k, v in self.nm.items():
            p = k.replace("\\", "/")
            if "/build/game/obj/" in p:
                rel = p.split("/build/game/obj/")[1]
                self.obj_defs[rel[:-2] if rel.endswith(".o") else rel] = set(v[1])
            elif "/build/game/gen/rt_" in p:
                stem = p.rsplit("/rt_", 1)[1][:-2]
                self.rt_defs[stem] = (set(v[1]), set(v[2]))
        self.native_def = {}    # addr -> rt stem
        for stem, (d, u) in self.rt_defs.items():
            if stem == "unimplemented":
                continue
            for s in d:
                a = sym_addr_from_obj_symbol(s, by_name) if re.match(r"^_?(func_|_Z)", s) else None
                if a is not None:
                    self.native_def.setdefault(a, stem)
        self.stubs = {}         # addr -> {"kind":..., "name":..., "syscall":N}
        self.parse_stubs()
        self.override_rel = set()
        for p in OVERRIDE.rglob("*"):
            if p.is_file() and p.suffix in (".c", ".cpp"):
                self.override_rel.add(p.relative_to(OVERRIDE).as_posix())
        self.hostmap = {}
        pl = rd(ROOT / "tools" / "port_link.py")
        m = re.search(r"HOST_EQUIV\s*=\s*\{(.*?)\}", pl, re.S)
        if m:
            for a, nme in re.findall(r"0x([0-9A-Fa-f]+):\s*\"(\w+)\"", m.group(1)):
                self.hostmap[int(a, 16)] = nme
        m = re.search(r"NOOPS\s*=\s*\{(.*?)\}", pl, re.S)
        self.noops = {}
        if m:
            for a, c in re.findall(r"0x([0-9A-Fa-f]+),?\s*(?:#\s*(.*))?", m.group(1)):
                self.noops[int(a, 16)] = (c or "").strip()
        self.functable = set()
        ft = GAME / "gen" / "functable.c"
        if ft.exists():
            self.functable = {int(x, 16) for x in re.findall(r"\{\s*0x([0-9A-F]{8})u,", rd(ft))}
        self.hal_names = self.compute_hal_names()
        self.rt_funcs = {}      # addr -> {"file":..., "hal":[...]} per-function native details
        self.parse_runtime()

    def parse_stubs(self):
        p = GAME / "gen" / "stubs.c"
        if not p.exists():
            return
        for line in rd(p).splitlines():
            m = re.search(r'gt4_unimplemented\(0x([0-9A-F]{8})u, "(\w+)"\)', line)
            if m:
                self.stubs[int(m.group(1), 16)] = {"kind": "unimplemented", "name": m.group(2)}
                continue
            m = re.match(r"^\w[\w\s\*]*?\b(func_([0-9A-F]{8}))\(.*\)\s*\{\s*return gt4_syscall\((-?\d+),", line)
            if m:
                self.stubs[int(m.group(2), 16)] = {"kind": "syscall", "name": m.group(1), "syscall": int(m.group(3))}
                continue
            m = re.match(r"^\w[\w\s\*]*?\b(func_([0-9A-F]{8}))\(void\)\s*\{\s*\}", line)
            if m:
                self.stubs[int(m.group(2), 16)] = {"kind": "noop", "name": m.group(1)}

    def compute_hal_names(self):
        ids = set()
        for d in ("hal", "host"):
            for p in (ROOT / "src" / d).glob("*"):
                if p.suffix in (".cpp", ".h", ".c"):
                    ids |= set(re.findall(r"\b(gt4_\w+)\b", rd(p)))
        und = set()
        for stem, (d, u) in self.rt_defs.items():
            und |= {x.lstrip("_") for x in u}
        defd = set()
        for stem, (d, u) in self.rt_defs.items():
            defd |= {x.lstrip("_") for x in d}
        return {x for x in ids if x in und and x not in defd}

    def parse_runtime(self):
        """per-function HAL calls of natives and the recompiled blocks"""
        for p in sorted(RUNTIME.glob("*.c")):
            txt = rd(p)
            if p.name.startswith("recomp_gen"):
                marks = [(m.start(), int(m.group(2), 16)) for m in re.finditer(r"^/\* (\w+) \(0x([0-9A-F]{8})\) \*/$", txt, re.M)]
                for k, (st, a) in enumerate(marks):
                    en = marks[k + 1][0] if k + 1 < len(marks) else len(txt)
                    body = txt[st:en]
                    hal = sorted(set(re.findall(r"\b(gt4_\w+)\b", body)) & self.hal_names)
                    self.rt_funcs[a] = {"file": p.name, "hal": hal, "gen": "gen_recomp.py"}
                continue
            clean = strip_comments_only_all(txt)
            for m in re.finditer(r"(\w+)\s*\([^;{}]*\)\s*__asm__\s*\(\s*\"_?func_([0-9A-F]{8})\"\s*\)\s*;", clean):
                ident, a = m.group(1), int(m.group(2), 16)
                d = re.search(r"\b" + re.escape(ident) + r"\s*\([^;{}]*\)\s*\{", clean[m.end():])
                body = ""
                if d:
                    s = m.end() + d.end() - 1
                    depth, j = 0, s
                    while j < len(clean):
                        if clean[j] == "{":
                            depth += 1
                        elif clean[j] == "}":
                            depth -= 1
                            if depth == 0:
                                break
                        j += 1
                    body = clean[s:j]
                hal = sorted(set(re.findall(r"\b(gt4_\w+)\b", body)) & self.hal_names) if d else None
                self.rt_funcs.setdefault(a, {"file": p.name, "hal": hal, "gen": None, "defined": bool(d)})
            for m in re.finditer(r"\bfunc_([0-9A-F]{8})\s*\([^;{}]*\)\s*\{", clean):
                a = int(m.group(1), 16)
                self.rt_funcs.setdefault(a, {"file": p.name, "hal": None, "gen": None, "defined": True})

    def resolve(self, addr, rel_src):
        """-> (resolution, detail dict)"""
        nat = self.native_def.get(addr)
        rtf = self.rt_funcs.get(addr)
        if nat:
            file = (rtf or {}).get("file") or f"rt_{nat}"
            if nat.startswith("recomp_gen") or nat in ("straight_gen", "trivial_gen"):
                return "recompiled-from-asm", {"by": file, "hal_calls": (rtf or {}).get("hal") or []}
            hal = (rtf or {}).get("hal")
            if hal is None:
                hal = sorted(self.hal_names & {x.lstrip("_") for x in self.rt_defs[nat][1]})
                scope = "file"
            else:
                scope = "function"
            if hal:
                return "hal-native", {"by": file, "hal_calls": hal, "hal_scope": scope}
            return "runtime-native", {"by": file}
        st = self.stubs.get(addr)
        if st:
            if st["kind"] == "syscall":
                return "hal-native", {"by": "gen/stubs.c -> gt4_syscall -> src/hal/kernel.cpp", "syscall": st["syscall"]}
            if st["kind"] == "noop":
                return "link-stub", {"by": "gen/stubs.c (empty body)", "note": self.noops.get(addr, "no-op")}
            if rel_src and rel_src in self.triage:
                return "compile-failed->stub", {"error": self.triage[rel_src].get("category"), "msg": self.triage[rel_src].get("error"), "stub_in_link": True}
            return "link-stub", {"by": "gen/stubs.c gt4_unimplemented"}
        if addr in self.hostmap:
            return "runtime-native", {"by": "host libc " + self.hostmap[addr]}
        if rel_src and rel_src in self.triage:
            return "compile-failed->stub", {"error": self.triage[rel_src].get("category"), "msg": self.triage[rel_src].get("error"),
                                            "stub_in_link": False, "note": "no object and no generated stub: nothing in the link references it"}
        if rel_src and rel_src in self.override_rel:
            return "override", {"by": "src/game/override/" + rel_src}
        if rel_src:
            return "compiled-as-is", {"by": "build/game/obj/" + rel_src}
        return "unresolved", {"in_functable": addr in self.functable,
                              "why": "no source object, no native, no generated stub (nothing in the link references it)" if addr not in self.functable else "in functable but undefined"}


# ---------------------------------------------------------------------------------------------
# main inventory
# ---------------------------------------------------------------------------------------------
def collect_sources(by_name):
    """Walk the decomp src tree. -> list of dicts {rel, subsystem, addrs, asm, lits, text_names}"""
    files = []
    for p in SRC.rglob("*"):
        if p.suffix not in (".c", ".cpp", ".h"):
            continue
        rel = p.relative_to(SRC).as_posix()
        text = rd(p)
        rec = {"rel": rel, "subsystem": rel.split("/")[0], "asm": [], "lits": [], "sce": []}
        if re.search(r"\basm\b|__asm", text):
            rec["asm"] = asm_statements(text)
        if HEXLIT.search(text):
            rec["lits"] = source_literals(text)
        names = re.findall(r"^\s*(?:/\*+|//|\*)\s*(_?sce[A-Z][A-Za-z0-9_]*)\b[^\n]{0,24}$", text, re.M)
        if names:
            rec["sce"] = sorted(set(names))
        files.append(rec)
    return files


def source_addrs(rel, state, by_name):
    """PS2 function addresses a source defines (via its compiled object, else its file name)."""
    stem = rel.rsplit(".", 1)[0]
    addrs = []
    d = state.obj_defs.get(stem)
    if d:
        for s in sorted(d):
            a = sym_addr_from_obj_symbol(s, by_name) if re.match(r"^_?(func_|_?_Z|[A-Za-z])", s) else None
            if a is not None and CODE_LO <= a < CODE_HI and a not in addrs:
                addrs.append(a)
    if not addrs:
        base = stem.rsplit("/", 1)[-1]
        m = re.match(r"^func_([0-9A-F]{8})$", base)
        if m:
            addrs.append(int(m.group(1), 16))
        elif base in by_name:
            addrs.append(by_name[base])
    return addrs


def load_name_hints(state):
    """addr -> [(name, source)] of SDK names the decomp authors or the port wrote down"""
    hints = defaultdict(list)
    p = DEC / "knowledge" / "attempts.jsonl"
    if p.exists():
        for l in rd(p).splitlines():
            try:
                d = json.loads(l)
            except ValueError:
                continue
            h = d.get("hypothesis", "")
            a = d.get("addr")
            if not a or not isinstance(a, str):
                continue
            m = re.search(r"(?<![=\w])(_?sce[A-Z][a-z0-9]+[A-Z][a-z0-9]\w*)(?!\w*\()", h[:45])
            if m and not re.search(r"(=|calls?|using|via)\s*$", h[:m.start()]):
                try:
                    hints[int(a, 16)].append((m.group(1), "decomp attempts.jsonl"))
                except ValueError:
                    pass
            for mm in re.finditer(r"\bfunc_([0-9A-F]{8})\s*=\s*(sce[A-Z]\w+)", h):
                hints[int(mm.group(1), 16)].append((mm.group(2), "decomp attempts.jsonl"))
    for f in ("sdk_native.c", "sif_native.c"):
        p = RUNTIME / f
        if p.exists():
            for m in re.finditer(r"0x0*([0-9A-Fa-f]{6,8})\s+(_?sce[A-Z]\w+)", rd(p)):
                hints[int(m.group(1), 16)].append((m.group(2), "src/game/runtime/" + f))
    return hints


def main_inventory():
    t0 = time.time()
    if not (ROOT / "build" / "core" / "ram.bin").exists():
        sys.exit("build/core/ram.bin missing (tools/core_dump.py)")
    ram = (ROOT / "build" / "core" / "ram.bin").read_bytes()
    funcs = load_functions()
    by_name, by_addr = load_symbols()
    asmf = load_asm_functions()
    subs = load_subsystems()
    state = PortState(by_name)
    hints = load_name_hints(state)
    files = collect_sources(by_name)

    # address -> source(s)
    addr_src = {}
    for f in files:
        f["addrs"] = [] if f["rel"].endswith(".h") else source_addrs(f["rel"], state, by_name)
        for a in f["addrs"]:
            addr_src.setdefault(a, f["rel"])
    # triage failures name sources with no object: map them too
    for rel in state.triage:
        stem = rel.rsplit(".", 1)[0]
        base = stem.rsplit("/", 1)[-1]
        a = None
        m = re.match(r"^func_([0-9A-F]{8})$", base)
        if m:
            a = int(m.group(1), 16)
        elif base in by_name:
            a = by_name[base]
        if a is not None:
            addr_src.setdefault(a, rel)
    src_by_rel = {f["rel"]: f for f in files}
    for rel in state.triage:
        if rel not in src_by_rel:
            continue
        f = src_by_rel[rel]
        if not f["addrs"]:
            stem = rel.rsplit(".", 1)[0].rsplit("/", 1)[-1]
            m = re.match(r"^func_([0-9A-F]{8})$", stem)
            if m:
                f["addrs"] = [int(m.group(1), 16)]
            elif stem in by_name:
                f["addrs"] = [by_name[stem]]

    # function universe
    universe = set(funcs) | set(asmf) | set(state.stubs)
    universe = {a for a in universe if CODE_LO <= a < CODE_HI}
    # MIPS instructions are 4-byte aligned: a 'function' symbol at an unaligned address (e.g. func_0053D3F7, a link stub) is data, and decoding it yields garbage hits
    UNALIGNED[:] = sorted(a for a in universe if a & 3)
    universe = {a for a in universe if not a & 3}
    scans = {}
    for a in sorted(universe):
        scans[a] = scan_function(ram, a, funcs.get(a, 0x40) or 0x40)

    # ---------- SDK identification ----------
    sdk = {}  # addr -> dict
    def mark(a, ev, **kw):
        d = sdk.setdefault(a, {"evidence": [], "names": [], "syscalls": []})
        if ev not in d["evidence"]:
            d["evidence"].append(ev)
        for k, v in kw.items():
            if k == "name" and v and v not in d["names"]:
                d["names"].append(v)
            elif k == "syscalls":
                for x in v:
                    if x not in d["syscalls"]:
                        d["syscalls"].append(x)
    for a, note in asmf.items():
        if a not in universe:
            continue
        sc = scans[a]
        nums = list(sc["kcall_nums"]) + [x for x in sc["syscall"] if x is not None]
        st = state.stubs.get(a)
        if st and st["kind"] == "syscall":
            nums.append(st["syscall"])
        if re.search(r"kernel-call|SDK (hand )?assembly|VU0 helper library|libvu0|^sceSif|exception handler|kernel-mode", note):
            mark(a, "asm_functions.txt: " + note, syscalls=nums)
            mm = re.match(r"^(sce[A-Z]\w+)", note)
            if mm:
                mark(a, "sce name in asm_functions.txt", name=mm.group(1))
    # SDK band start: derived, not chosen. third_party/gt4-decomp/knowledge/architecture.md:215 says the Sony SDK (sce* wrappers,
    # kernel-call stubs) is "built by another compiler build" and lives inside the libstream/runtime subsystems
    # (config/subsystems.txt: libstream 0x0054DBB8 'streams, sockets, libc', runtime 0x00596FA0 'STL, libstdc++, Sony SDK').
    # The band starts at the lowest address in those subsystems that config/asm_functions.txt itself notes as an SDK
    # kernel-call/sce function (the decomp's own classification); the 0x0057F000 start used earlier is no longer a free choice.
    LIBSTREAM_LO = next((int(l.split()[0], 16) for l in rd(DEC / "config" / "subsystems.txt").splitlines() if l.strip() and not l.startswith("#") and l.split()[1] == "libstream"), 0x0054DBB8)
    _sdk_notes = [a for a, nt in asmf.items() if a >= LIBSTREAM_LO and re.search(r"kernel-call|SDK (hand )?assembly|^sce[A-Z]|exception handler|kernel-mode", nt)]
    # ... or at the lowest function whose own decomp source comment names an sce* function (the same rule as the 'sce name in own source comment' evidence)
    _sdk_notes += [a for f in files if f["sce"] and any(not re.match(r"^_?sce(Sif)?(Cmd)?(Data|Hdr|Handler)$", n) for n in f["sce"]) for a in f["addrs"] if a >= LIBSTREAM_LO and a in universe]
    BAND_LO = min(_sdk_notes) if _sdk_notes else 0x0057F000
    global BAND_LO_USED
    BAND_LO_USED = BAND_LO
    print(f"note: derived SDK band start {BAND_LO:08X}")
    for a, sc in scans.items():
        if sc["syscall"] and a >= BAND_LO:
            mark(a, "direct syscall instruction", syscalls=[x for x in sc["syscall"] if x is not None])
    for a, st in state.stubs.items():
        if st["kind"] == "syscall" and a in universe:
            mark(a, "link stub -> gt4_syscall", syscalls=[st["syscall"]])
    for a, hs in hints.items():
        if a in universe:
            for nme, srcname in hs:
                mark(a, f"sce name in {srcname}", name=nme)
    for f in files:
        if f["sce"]:
            for a in f["addrs"]:
                if a in universe:
                    own = [n for n in f["sce"] if not re.match(r"^_?sce(Sif)?(Cmd)?(Data|Hdr|Handler)$", n)]
                    if own and a >= BAND_LO:
                        mark(a, "sce name in own source comment", name=own[0])
    # sdk-core set before widening
    core = set(sdk)
    # wrappers: any function whose direct callee set is entirely/partly within the SDK address cluster
    band_core = [a for a in core if a >= BAND_LO]
    lo_core = min(band_core) if band_core else 0
    hi_core = max(band_core) if band_core else 0
    callers_of = defaultdict(set)
    for a, sc in scans.items():
        for t in sc["calls"] | sc["tail"]:
            if t in universe:
                callers_of[t].add(a)
    # hw-leaf functions inside the SDK band: touch EE hw windows and sit between core SDK evidence.
    for a, sc in scans.items():
        if a in sdk:
            continue
        reg_acc = [x for x in sc["accesses"] if classify_addr(x[1])[0] in ("ee_io", "gs_priv", "vu_mem", "iop_io")]
        if (reg_acc or sc["cop0"] or sc["irq"] or sc["cache"]) and lo_core <= a <= hi_core and subsys_of(a, subs) == "runtime":
            mark(a, "SDK band (0x%08X-0x%08X) function touching hardware directly" % (lo_core, hi_core))

    # ---------- resolution, group ----------
    def group_of(a, sc, d):
        for n in d.get("names", []):
            g = name_group(n)
            if g:
                return g
        if d.get("syscalls"):
            gs = Counter(sys_group(x) for x in d["syscalls"])
            return gs.most_common(1)[0][0]
        c = Counter()
        for _, eff, _k in sc["accesses"]:
            cl = classify_addr(eff)
            if cl:
                c[cl[1]] += 1
        for _, v in sc["const_hw"]:
            cl = classify_addr(v)
            if cl and cl[0] != "spr":
                c[cl[1]] += 1
        if sc["cop2"]:
            c["vif_vu"] += 1
        if sc["cop0"] or sc["irq"] or sc["cache"]:
            c["kernel"] += 1
        c.pop("spr", None)
        return c.most_common(1)[0][0] if c else "unclassified"

    records = {}
    for a in sorted(universe):
        rel = addr_src.get(a)
        res, det = state.resolve(a, rel)
        sc = scans[a]
        acc = [x for x in sc["accesses"] if classify_addr(x[1])[0] != "spr"]
        spr = [x for x in sc["accesses"] if classify_addr(x[1])[0] == "spr"]
        rec = {"addr": "%08X" % a, "name": (by_addr.get(a) or [None])[0], "subsystem": subsys_of(a, subs), "source": rel,
               "resolution": res, "detail": det}
        rec["hw"] = {}
        if acc:
            rec["hw"]["registers"] = sorted({"%08X" % x[1] for x in acc})[:12]
            rec["hw"]["register_windows"] = sorted({classify_addr(x[1])[0] for x in acc})
            rec["hw"]["groups"] = sorted({classify_addr(x[1])[1] for x in acc})
            rec["hw"]["cited_registers"] = sorted({classify_addr(x[1])[2] for x in acc if classify_addr(x[1])[2]})[:10]
        if spr:
            rec["hw"]["scratchpad"] = len(spr)
        if sc["cop2"]:
            rec["hw"]["cop2_instructions"] = sc["cop2"]
        if sc["cop0"]:
            rec["hw"]["cop0"] = sorted("%s%s" % (k, ("$%d" % v) if k in ("mfc0", "mtc0") else "") for k, v in sc["cop0"])
        for k in ("irq", "sync", "cache"):
            if sc[k]:
                rec["hw"][k] = sc[k]
        if sc["syscall"]:
            rec["hw"]["syscall_insns"] = len(sc["syscall"])
        if a in asmf:
            rec["asm_function"] = asmf[a]
        if a in sdk:
            d = sdk[a]
            nums = sorted(set(d["syscalls"]))
            rec["sdk"] = {"evidence": d["evidence"], "names": d["names"], "syscalls": nums,
                          "syscall_names": [sys_name(x) for x in nums],
                          "kernel_handled": [x for x in nums if (x if x >= 0 else -x) in HANDLED] if HANDLED else []}
            rec["sdk"]["group"] = group_of(a, sc, d)
        if not rec["hw"] and a not in sdk and a not in asmf:
            # keep only functions that matter
            pass
        records[a] = rec

    # game callers of SDK functions
    sdk_set = set(sdk)
    callers = defaultdict(lambda: {"sdk_targets": set()})
    for a, sc in scans.items():
        if a in sdk_set:
            continue
        tg = (sc["calls"] | sc["tail"]) & sdk_set
        if tg:
            callers[a]["sdk_targets"] = tg
    for a, c in callers.items():
        groups = Counter(records[t]["sdk"]["group"] for t in c["sdk_targets"])
        records[a]["calls_sdk"] = {"count": len(c["sdk_targets"]), "targets": ["%08X" % t for t in sorted(c["sdk_targets"])][:12],
                                   "groups": sorted(groups)}

    # (b) asm inventory and (c) hardware literals by source
    asm_files, lit_files = [], []
    for f in files:
        if f["asm"]:
            rel = f["rel"]
            res = det = None
            a0 = f["addrs"][0] if f["addrs"] else None
            if a0 in records:
                res, det = records[a0]["resolution"], records[a0]["detail"]
            else:
                res, det = state.resolve(a0, rel) if a0 else ("unresolved", {})
            built = None
            bp = GAME / "src" / rel
            if bp.exists():
                built = asm_statements(rd(bp))
            remaining = None
            if built is not None:
                cnt = Counter(x[2] for x in built)
                rem = 0
                for st in f["asm"]:
                    if cnt.get(st[2], 0) > 0:
                        cnt[st[2]] -= 1
                        rem += 1
                remaining = rem
            cats = Counter(c for st in f["asm"] for c in st[4])
            mns = Counter(m for st in f["asm"] for m in st[3])
            asm_files.append({"source": rel, "subsystem": f["subsystem"], "addrs": ["%08X" % a for a in f["addrs"]],
                              "statements": len(f["asm"]), "categories": dict(cats), "mnemonics": dict(mns),
                              "hw_bound": any(c in HW_CATS for c in cats), "port_remaining": remaining,
                              "in_decomp_asm_grandfathered": any(a in () for a in f["addrs"]),
                              "resolution": res, "detail": det})
        if f["lits"]:
            a0 = f["addrs"][0] if f["addrs"] else None
            if a0 in records:
                res, det = records[a0]["resolution"], records[a0]["detail"]
            else:
                res, det = state.resolve(a0, f["rel"]) if a0 else ("unresolved", {})
            tiers = Counter(l[4] for l in f["lits"])
            lit_files.append({"source": f["rel"], "subsystem": f["subsystem"], "addrs": ["%08X" % a for a in f["addrs"]],
                              "resolution": res, "detail": det, "deref": tiers.get("deref", 0), "bare": tiers.get("bare", 0),
                              "literals": [{"line": l[0], "value": "%08X" % l[1], "window": l[2], "group": l[3], "ctx": l[4]} for l in f["lits"][:20]]})
    return {"t0": t0, "funcs": funcs, "universe": universe, "records": records, "sdk": sdk, "files": files, "asm_files": asm_files,
            "lit_files": lit_files, "state": state, "asmf": asmf, "subs": subs, "scans": scans, "ram": ram, "by_addr": by_addr, "addr_src": addr_src}


def kernel_handled():
    """syscall numbers with a `case 0xNN` at switch level in hal::Dispatch (src/hal/kernel.cpp)"""
    p = ROOT / "src" / "hal" / "kernel.cpp"
    if not p.exists():
        return set()
    out, inside = set(), False
    for line in rd(p).splitlines():
        if line.startswith("int Dispatch("):
            inside = True
        elif inside and line.startswith("}"):
            break
        elif inside and line.startswith("    case "):
            out |= {int(x, 16) for x in re.findall(r"case 0x([0-9A-Fa-f]+)", line)}
    return out


HANDLED = kernel_handled()
BAND_LO_USED = 0
UNALIGNED = []  # symbols at non-4-aligned addresses, excluded from the code scan


# ---------------------------------------------------------------------------------------------
# report
# ---------------------------------------------------------------------------------------------
def stub_syscall_numbers():
    """signed syscall numbers the generated link stubs pass to gt4_syscall (build/game/gen/stubs.c)"""
    p = GAME / "gen" / "stubs.c"
    return {int(x) for x in re.findall(r"gt4_syscall\((-?\d+),", rd(p))} if p.exists() else set()


def logged_to_signed(n, known):
    """gt4_syscall counts g_syscallCount[number & 0xFF] (src/hal/kernel.cpp), so the hot-syscall log prints number&0xFF:
    an i-variant (negative number, folded by Dispatch to c = -n) shows as 256+n. A logged value >= 128 is taken as
    the negative number when the link stubs call gt4_syscall with exactly that negative number and not the positive one."""
    if n >= 128 and n not in known and (n - 256) in known:
        return n - 256
    return n


BOOT_T = 0.1  # s: 'game: -> main' is at 0.0286 s and the first SetGsCrt at 0.0396 s in port_arc4/gt4.log; later lines are menu/movie/race with no marker


def phase_of(ts):
    """ts = every log time of the event; boot/init (< BOOT_T s) and post-boot are reported separately"""
    if not ts:
        return "unknown"
    boot = [x for x in ts if x < BOOT_T]
    late = [x for x in ts if x >= BOOT_T]
    out = []
    if boot:
        out.append("boot/init (first t=%.2fs)" % boot[0])
    if late:
        out.append("post-boot (%d line%s, t=%.2fs..%.2fs; menu/movie/race, log has no race marker)" % (len(late), "" if len(late) == 1 else "s", late[0], late[-1]))
    return "; ".join(out)


def race_log():
    p = ROOT / "port_arc4" / "gt4.log"
    out = {"stubs": {}, "syscalls_unimpl": {}, "syscalls_hot": {}, "file": "port_arc4/gt4.log", "present": p.exists()}
    if not p.exists():
        return out
    txt = rd(p)
    known = stub_syscall_numbers()
    out["stub_t"], out["unimpl_t"] = {}, {}
    # first log time of each event: the log has no race-start marker, so reach is split by time only (BOOT_T)
    for m in re.finditer(r"\[\s*([\d.]+)\] game: unimplemented PS2 function (\S+) \(0x([0-9A-F]{8})\)", txt, re.M):
        out["stubs"][int(m.group(3), 16)] = m.group(2)
        out["stub_t"].setdefault(int(m.group(3), 16), []).append(float(m.group(1)))
    for m in re.finditer(r"\[\s*([\d.]+)\] kernel: syscall (-?\d+) \(0x([0-9A-F]{2})[^)]*\) not implemented", txt, re.M):
        out["syscalls_unimpl"][int(m.group(2))] = int(m.group(3), 16)
        out["unimpl_t"].setdefault(int(m.group(2)), []).append(float(m.group(1)))
    for m in re.finditer(r"syscall (-?\d+) \(0x([0-9A-F]{2})\) called (\d+) times", txt):
        out["syscalls_hot"][logged_to_signed(int(m.group(1)), known)] = int(m.group(3))
    return out


def hal_register_refs():
    """hardware-register address literals (0x10000000-0x1200FFFF) in src/hal/*.cpp|h: {addr: ["file:line", ...]}.
    The HAL files that name an address are the evidence that something native acts on a game poke to it."""
    out = {}
    hal = ROOT / "src" / "hal"
    for f in sorted(hal.glob("*.cpp")) + sorted(hal.glob("*.h")):
        if f.name in ("ps2_hw.h", "memory.h", "memory.cpp"):  # the address table and the window mapping, not accesses
            continue
        for ln, line in enumerate(rd(f).splitlines(), 1):
            line = line.split("//")[0]
            for m in re.finditer(r"\b0x(1[0-2][0-9A-Fa-f]{6})\b", line):
                a = int(m.group(1), 16)
                if 0x10000000 <= a <= 0x1200FFFF:
                    out.setdefault(a, []).append(f"src/hal/{f.name}:{ln}")
    return out


PROPOSALS = {
    "kernel": ("src/hal/kernel.cpp (+ kernel.h)", "hal::kernel::*: threads, semaphores, intc/dmac handlers, alarms, cache ops, cop0 Status/Count, di/ei, syscall dispatch (already gt4_syscall)",
               "ps2sdk ee/kernel/include/kernel.h; pcsx2 R5900OpcodeImpl.cpp bios[] table"),
    "dma": ("src/hal/dmac.cpp (+ dmac.h)", "hal::dmac::{Start(ch, tag/madr, qwc, chcr), Wait(ch), Stat(), Enable/Disable} replacing REG(0x1000Bxxx)-style pokes and the sceDma* wrappers",
            "ps2tek 'DMAC I/O'; pcsx2 Dmac.h"),
    "gif_gs": ("src/hal/gif.cpp, src/hal/gs.cpp", "hal::gif::SendPacket(qwc, data), hal::gs::{SetCrt, ReadCsr, WriteImr, SyncV, Reset} replacing GS-privileged (0x1200xxxx) and GIF (0x1000300x) register pokes and libgraph/libdma GIF wrappers",
               "ps2tek 'GIF I/O', 'Privileged GS registers'; ps2sdk ee/libgraph"),
    "vif_vu": ("src/hal/vu0.cpp, src/hal/vu1.cpp (+ src/vumath for the math core)", "hal::vu0::{Run(microprogram pc), LoadRegs/StoreRegs} for COP2 macro mode, hal::vif::{UploadMicro, Mscal, Flush, Direct} for VIF1; the 119 COP2-using functions call these, never raw lqc2/sqc2",
               "ps2tek 'VIF Commands', 'VU0 macro mode'; pcsx2 VUops.cpp"),
    "ipu": ("src/hal/ipu.cpp (+ ipu_core.cpp)", "hal::ipu::{Reset, SetOutput, Command(cmd), ReadStatus, FeedBits(buf, n)} replacing gt4_ipu_rd/wr/rd64/wr128 in the movie decoders",
            "ps2tek 'IPU I/O Registers'; pcsx2 IPU/IPU.h"),
    "sif_iop": ("src/hal/iop.cpp", "hal::iop::{Bind(client, sid), Call(client, fno, send, recv), SifDma*, SifReg} (sceSif*/sceFs*/sceErx*/sceDbc* wrappers all reduce to RPC)",
                "ps2sdk ee/kernel/src/sifrpc.c, sifcmd.c; ps2tek 'SIF Registers'"),
    "pad": ("src/hal/iop_pad.cpp", "hal::pad::{Open, Read, SetActuator, State} (scePad/scePad2/libpad over SIF RPC)", "ps2sdk iop/ and ee/libpad (RPC ids)"),
    "mc": ("src/hal/iop_mc.cpp", "hal::mc::{Init, Open, Read, Write, GetDir, Format, ...} (sceMc*)", "ps2sdk ee/libmc"),
    "cdvd": ("src/hal/iop_cdvd.cpp", "hal::cdvd::{Init, Read(lsn, n, buf), SearchFile, Sync, StRead*, Clock} (sceCd*)", "ps2sdk ee/cdvd; pcsx2 CDVD/"),
    "sound": ("src/hal/ (new iop_sd.cpp; none exists yet)", "hal::sd::{Init, SetParam, TransMem, KeyOn, ...} (libsd/sceSd* over SIF RPC); stub to silence first (no sound yet)", "ps2sdk iop/sound/sd"),
    "unclassified": ("(decide per function)", "SDK functions with no name/syscall/hw evidence; classify from disassembly before routing", "n/a"),
}


def md_table(headers, rows):
    out = ["| " + " | ".join(headers) + " |", "|" + "|".join("---" for _ in headers) + "|"]
    for r in rows:
        out.append("| " + " | ".join(str(x) for x in r) + " |")
    return "\n".join(out)


def build_json_and_md(inv):
    records, sdk, asm_files, lit_files, state = inv["records"], inv["sdk"], inv["asm_files"], inv["lit_files"], inv["state"]
    asmf = inv["asmf"]
    race = race_log()
    now = time.strftime("%Y-%m-%d %H:%M")
    # item classes
    classes = {}  # name -> list of records / entries with 'resolution'
    sdk_funcs = [records[a] for a in sorted(sdk) if a in records]
    callers = [r for r in records.values() if "calls_sdk" in r]
    asm_only = [records[a] for a in sorted(asmf) if a in records]
    reg_touch = [r for r in records.values() if r["hw"].get("register_windows") and r["addr"] not in {x["addr"] for x in sdk_funcs}]
    spr_touch = [r for r in records.values() if r["hw"].get("scratchpad")]
    cop2_funcs = [r for r in records.values() if r["hw"].get("cop2_instructions")]
    cpu_ctl = [r for r in records.values() if r["hw"].get("cop0") or r["hw"].get("irq") or r["hw"].get("cache") or r["hw"].get("sync") or r["hw"].get("syscall_insns")]
    totals = {
        "functions_scanned": len(inv["universe"]),
        "sdk_functions": len(sdk_funcs),
        "sdk_by_confidence": {"named (sce name)": sum(1 for r in sdk_funcs if r["sdk"]["names"]),
                              "kernel-call (syscall stub/insn)": sum(1 for r in sdk_funcs if r["sdk"]["syscalls"]),
                              "hw band only": sum(1 for r in sdk_funcs if not r["sdk"]["names"] and not r["sdk"]["syscalls"])},
        "game_functions_calling_sdk": len(callers),
        "asm_only_functions": len(asm_only),
        "asm_sources": len(asm_files),
        "asm_statements": sum(f["statements"] for f in asm_files),
        "asm_sources_hw_bound": sum(1 for f in asm_files if f["hw_bound"]),
        "hw_literal_sources": len(lit_files),
        "hw_literal_sources_deref": sum(1 for f in lit_files if f["deref"]),
        "functions_touching_hw_windows_by_disasm": len(reg_touch) + sum(1 for r in sdk_funcs if r["hw"].get("register_windows")),
        "functions_touching_scratchpad": len(spr_touch),
        "functions_using_cop2": len(cop2_funcs),
        "functions_with_cpu_control": len(cpu_ctl),
    }

    def res_count(items):
        c = Counter(i["resolution"] for i in items)
        return [c.get(k, 0) for k in RESOLUTIONS]

    # per-class resolution matrix
    cls_rows = [
        ("(a) SDK functions", sdk_funcs),
        ("(a) game functions calling an SDK function", callers),
        ("(b) asm-only functions (asm_functions.txt)", asm_only),
        ("(b) sources with inline MIPS asm (non-label)", asm_files),
        ("(b) functions using COP2/VU0 macro mode (disasm)", cop2_funcs),
        ("(b) functions with cop0/ei/di/cache/sync/syscall (disasm)", cpu_ctl),
        ("(c) sources with hardware-window address literals", lit_files),
        ("(c) non-SDK functions loading/storing a register window (disasm)", reg_touch),
        ("(c) functions touching scratchpad 0x70000000 (disasm)", spr_touch),
    ]
    md = []
    A = md.append
    A("# Hardware isolation inventory")
    A("")
    A(f"Generated {now} by `py -3 tools/check_hw_isolation.py`. Do not edit outside the SPOTCHECK block; fix the tool instead.")
    A("")
    A("Goal (owner's rule 5): SDK (`sce*`) calls, MIPS asm blocks and hardware register pokes get routed through clean boundary functions "
      "before gameplay logic is touched. This page lists every one found and how the port resolves it today.")
    A("")
    A("## Method and limits (read before trusting a number)")
    A("")
    A("- The decomp has NO `sce*` symbol names (the SDK was stripped; names exist only in comments and in `knowledge/attempts.jsonl`). An SDK function is therefore "
      "recognised by evidence, never by name alone: (1) listed in `config/asm_functions.txt` as a kernel-call stub or SDK hand asm, (2) executes `syscall` itself or is a "
      "`gt4_syscall` link stub, (3) a `sce*` name appears in its own source / the decomp attempt log / the port's native-file comments, (4) it sits in the SDK address band and touches hardware directly. "
      "The `sdk_by_confidence` totals below show how many have which evidence. SDK wrappers with none of these (pure RPC wrappers such as the sceDbc calls) are NOT found and are UNVERIFIED as a class.")
    A(f"- The SDK address band starts at {BAND_LO_USED:08X}. It is derived, not chosen: `third_party/gt4-decomp/knowledge/architecture.md:215` says the Sony SDK is built by another compiler and sits in the libstream/runtime subsystems "
      "(`config/subsystems.txt`), and the band starts at the lowest function in them that `config/asm_functions.txt` notes as an SDK kernel-call/sce function or whose own source comment names an `sce*` function. "
      "Its upper end is the last such function, so an SDK function outside it (or any wrapper with no name, syscall or direct-hardware evidence, e.g. RPC-only ones) is not found: the SDK list is a LOWER BOUND, "
      f"{sum(1 for r in sdk_funcs if r['resolution'] == 'unresolved')} of the {len(sdk_funcs)} listed SDK entries are `unresolved` (nothing in the link references them). "
      "Each routed group below carries the registers game code touches, with the `ps2_hw.h` line that holds the ps2tek/ps2sdk/pcsx2 citation, or UNVERIFIED where no register is cited at that exact address.")
    A("- `syscall` numbers in `port_arc4/gt4.log`'s hot list are `number & 0xFF` (`kernel.cpp` `g_syscallCount[number & 0xFF]`); negative (i-variant) numbers are recovered from the link stubs (`build/game/gen/stubs.c`).")
    A(f"- Syscall names: PCSX2 `R5900::bios[256]` ({SYS_CITE or 'UNVERIFIED: table not found'}), falling back to ps2sdk `ee/kernel/include/syscallnr.h` (negative defines are the i-variants, kept by magnitude) and `ee/kernel/src/alarm.c` SysEntry[]. "
      "Kernel-call stub tables (`break`/`addiu $zero,$zero,N` pairs) are decoded by the `addiu` immediate.")
    A("- Hardware windows and the register-family names come from `src/hal/ps2_hw.h` (every constant there is cited to ps2tek + ps2sdk/PCSX2; window sizes included). "
      "KSEG0/KSEG1 aliases are reduced to the physical address (ps2tek Memory Map, as cited at `PS2_KSEG1` in ps2_hw.h). The IOP I/O window size (64 KB) is the ps2tek Memory Map row cited in ps2_hw.h; "
      "the `family` is the nearest cited register at or below the address, so a gap address can be mislabelled (the exact register is in the JSON).")
    A("- Disassembly facts come from a linear constant-propagation pass over `build/core/ram.bin` (lui/ori/addiu chains, reset at calls/returns, branch joins ignored). It finds loads and stores through "
      "a constant-built base register; it does not see addresses passed in as arguments. `--verify` re-checks a sample against rabbitizer, the decoder `tools/ee_dis.py` uses.")
    A("- `compiled-as-is` means the decomp source (after `port_import.py` rewrites) is compiled unchanged. The EE register, VU memory and GS-privileged windows are plain mapped host memory "
      "(`src/hal/memory.cpp:110`), so a poke there compiles and runs; whether anything acts on it depends on the page: `src/hal/memory.cpp:107-109` says a device thread acts on the writes, but its `devices.cpp` does not exist; see the 'Which register pages the HAL itself reads or writes' table for the pages dmac/gif/gs/ipu/kernel name.")
    A("- `hal-native` = a hand-written runtime native whose body calls a HAL `gt4_*` function (per function when the body could be parsed, else per file), or a `gt4_syscall` link stub that `src/hal/kernel.cpp` serves. "
      "`runtime-native` = a runtime native with no HAL call. `recompiled-from-asm` = `tools/gen_recomp.py`/`gen_straight`/`gen_trivial` output.")
    A("- Calls are found as `jal`/`j` targets; calls through registers (`jalr`, vtables, callback tables) are invisible, so the caller lists are a lower bound.")
    A("- `unresolved` = no source object, no native and no generated stub: `tools/port_link.py` only stubs functions something references or `config/symbol_addrs.txt` names, so an unreferenced, unnamed function simply has no native (it is absent from the functable); `compile-failed->stub` with `stub_in_link: false` is the same situation for a source that failed to compile.")
    A(f"- {len(UNALIGNED)} function symbol(s) at a non-4-aligned address are excluded from the code scan (not instructions): " + (", ".join("%08X" % a for a in UNALIGNED) or "none") + ".")
    A("- Multi-entry kernel-call stub tables (several `syscall N` in one function entry) are grouped by their most common syscall group; the names list shows every number.")
    A("- Reach evidence (not a race-path trace): the only runtime evidence is `port_arc4/gt4.log` (stubs that logged a call, syscalls logged hot or unimplemented). There is no per-function coverage, so 'reached' is exact only for those, and the log has no race-start marker: events are split into boot/init (before 0.1 s) and post-boot only.")
    A("")
    A("## Totals per class and resolution")
    A("")
    rows = []
    for name, items in cls_rows:
        rows.append([name, len(items)] + res_count(items))
    A(md_table(["class", "items"] + RESOLUTIONS, rows))
    A("")
    A("Inputs: " + f"{totals['functions_scanned']} functions scanned; port_link.log lists {len(state.native_log)} decomp objects replaced by natives; "
      f"{len(state.stubs)} generated stub definitions ({sum(1 for s in state.stubs.values() if s['kind']=='unimplemented')} unimplemented, "
      f"{sum(1 for s in state.stubs.values() if s['kind']=='syscall')} syscall, {sum(1 for s in state.stubs.values() if s['kind']=='noop')} no-op); "
      f"{len(state.triage)} sources fail to compile.")
    A("")
    A("```json")
    A(json.dumps(totals, indent=1))
    A("```")
    A("")

    # ---- (a)
    A("## (a) SDK functions and their callers")
    A("")
    grp_rows = []
    for g in GROUPS:
        items = [r for r in sdk_funcs if r["sdk"]["group"] == g]
        cs = [r for r in callers if g in r["calls_sdk"]["groups"]]
        grp_rows.append([g, len(items), len(cs)] + res_count(items))
    A(md_table(["group", "sdk fns", "game callers"] + RESOLUTIONS, grp_rows))
    A("")
    A("All SDK functions (address, evidence, resolution):")
    A("")
    rows = []
    for r in sdk_funcs:
        s = r["sdk"]
        nm = ", ".join(s["names"]) or ", ".join(x for x in s["syscall_names"] if x) or (r["name"] or "")
        ev = "; ".join(e.split(":")[0] if e.startswith("asm_functions") else e for e in s["evidence"])[:70]
        res = r["resolution"]
        det = r["detail"]
        extra = ""
        if det.get("syscall") is not None:
            extra = f" (syscall {det['syscall']}{' handled' if abs(det['syscall']) in HANDLED else ' NOT handled'})"
        rows.append([r["addr"], r["subsystem"], s["group"], nm[:44], ev, res + extra])
    A(md_table(["addr", "subsys", "group", "name / syscall", "evidence", "resolution"], rows))
    A("")
    A("Game functions that call an SDK function (top 40 by SDK targets; all in JSON `callers`):")
    A("")
    top = sorted(callers, key=lambda r: -r["calls_sdk"]["count"])[:40]
    A(md_table(["addr", "subsys", "source", "sdk callees", "groups", "resolution"],
               [[r["addr"], r["subsystem"], (r["source"] or "")[-52:], r["calls_sdk"]["count"], ",".join(r["calls_sdk"]["groups"]), r["resolution"]] for r in top]))
    A("")

    # ---- (b)
    A("## (b) MIPS assembly")
    A("")
    A("### Asm-only functions (`config/asm_functions.txt`)")
    A("")
    c = Counter()
    for r in asm_only:
        k = re.sub(r"\d+ asm statements|\(was [^)]*\)|\d+ entries.*", "...", r["asm_function"])[:60]
        c[(k, r["resolution"])] += 1
    A(md_table(["note", "resolution", "count"], [[k[0], k[1], v] for k, v in sorted(c.items())]))
    A("")
    A("### Inline asm in sources (excluding `__asm__(\"symbol\")` labels)")
    A("")
    cat_by_sub = defaultdict(Counter)
    for f in asm_files:
        for cat, n in f["categories"].items():
            cat_by_sub[f["subsystem"]][cat] += n
    allcats = sorted({c for v in cat_by_sub.values() for c in v})
    A(md_table(["subsystem", "sources"] + allcats,
               [[s, sum(1 for f in asm_files if f["subsystem"] == s)] + [cat_by_sub[s].get(c, 0) for c in allcats] for s in SUBSYS_ORDER if s in cat_by_sub]))
    A("")
    A("Categories: cop0 (mfc0/mtc0/eret...), irq (ei/di), sync, syscall, cache, perf (mfpc...), cop2 (VU0 macro mode), fpu (min.s/sqrt.s...), alu64 (daddu/ld/sd...: plain integer ALU, not hardware), mmi (plzcw, mult1...), abi_gp (reads/writes $gp: the compiler ABI's global pointer, not hardware), other. "
      "Hardware-bound = cop0, irq, sync, syscall, cache, perf, cop2.")
    A("")
    rows = []
    for res in RESOLUTIONS:
        sel = [f for f in asm_files if f["resolution"] == res]
        if sel:
            rows.append([res, len(sel), sum(f["statements"] for f in sel), sum(1 for f in sel if f["hw_bound"]),
                         sum(f["port_remaining"] or 0 for f in sel)])
    A(md_table(["resolution", "sources", "asm statements", "hw-bound sources", "statements still present in the built source"], rows))
    A("")
    A("`port_remaining` counts statements that `port_import.py` left in the compiled source (everything else it rewrote to C or dropped, e.g. `sync`/`ei` become nothing, `min.s` becomes C). "
      "A rewritten hardware-bound statement is a silent no-op, not a routed boundary call: that is the work this audit exists to find.")
    A("")
    A("Hardware-bound asm sources whose statements are rewritten away or still failing (first 60; all in JSON `asm_sources`):")
    A("")
    hb = sorted([f for f in asm_files if f["hw_bound"]], key=lambda f: (SUBSYS_ORDER.index(f["subsystem"]) if f["subsystem"] in SUBSYS_ORDER else 99, f["source"]))
    A(md_table(["source", "stmts", "categories", "left in built src", "resolution"],
               [[f["source"][-58:], f["statements"], ",".join(sorted(f["categories"])), f["port_remaining"], f["resolution"]] for f in hb[:60]]))
    A("")
    A("### COP2 (VU0 macro mode) and CPU-control functions found by disassembly")
    A("")
    rows = []
    for subs_name in SUBSYS_ORDER:
        a = [r for r in cop2_funcs if r["subsystem"] == subs_name]
        b = [r for r in cpu_ctl if r["subsystem"] == subs_name]
        if a or b:
            rows.append([subs_name, len(a), len(b)] + res_count(a + b))
    A(md_table(["subsystem", "cop2 fns", "cpu-ctl fns"] + RESOLUTIONS, rows))
    A("")

    # ---- (c)
    A("## (c) Hardware-window addresses dereferenced")
    A("")
    A("### From decomp source literals")
    A("")
    wc = Counter()
    for f in lit_files:
        for l in f["literals"]:
            wc[(l["window"], l["group"], l["ctx"])] += 1
    A(md_table(["window", "group", "context", "literals (first 20 per file)"], [[k[0], k[1], k[2], v] for k, v in sorted(wc.items())]))
    A("")
    A("`deref` = the literal is cast to a pointer / wrapped in `REG(...)` (a real poke); `bare` = a hardware-range constant that may be data. Files with at least one `deref` literal:")
    A("")
    dl = sorted([f for f in lit_files if f["deref"]], key=lambda f: (SUBSYS_ORDER.index(f["subsystem"]) if f["subsystem"] in SUBSYS_ORDER else 99, f["source"]))
    A(md_table(["source", "deref", "bare", "groups", "resolution"],
               [[f["source"][-62:], f["deref"], f["bare"], ",".join(sorted({l["group"] for l in f["literals"]})), f["resolution"]] for f in dl]))
    A("")
    A("### From disassembly (constant-built base register)")
    A("")
    rows = []
    for g in GROUPS:
        a = [r for r in reg_touch + [x for x in sdk_funcs if x["hw"].get("register_windows")] if g in r["hw"].get("groups", [])]
        if a:
            rows.append([g, len(a)] + res_count(a))
    A(md_table(["group", "functions"] + RESOLUTIONS, rows))
    A("")

    HREF = hal_register_refs()
    HPAGES = {}
    for a, locs in HREF.items():
        HPAGES.setdefault(a >> 12, set()).update(locs)
    A("### Which register pages the HAL itself reads or writes")
    A("")
    A("`src/hal/memory.cpp:107-109` says the EE-register, VU and GS-privileged windows are plain mapped memory and that a native device thread "
      "acts on what the game writes there. The file it names, `src/hal/devices.cpp`,  does NOT exist in this checkout (`ls src/hal`): the HAL "
      "device code is dmac.cpp, gif.cpp, gs.cpp, ipu.cpp and kernel.cpp. So whether a compiled-as-is poke does anything must be checked per register page. "
      "Below, every 4 KB page of a hardware window that some `src/hal` file names with an address literal (grep of `0x10xxxxxx`-`0x1200xxxx`, `ps2_hw.h` excluded); "
      "a compiled-as-is toucher whose register lies in one of these pages MAY be acted on by that HAL code (UNVERIFIED which registers and whether polled or trapped: read the listed lines).")
    A("")
    A(md_table(["page", "HAL references (first 4)"], [["%08X" % (pg << 12), ", ".join(sorted(locs)[:4])] for pg, locs in sorted(HPAGES.items())]))
    A("")
    cai_regs = [r for r in records.values() if r["resolution"] == "compiled-as-is" and r["hw"].get("registers")]
    hit_pg = [r for r in cai_regs if any((int(x, 16) >> 12) in HPAGES for x in r["hw"]["registers"] if int(x, 16) >= 0x10000000)]
    A(f"Compiled-as-is functions that touch a register window by disassembly: {len(cai_regs)}; of those, {len(hit_pg)} touch a register in a page the HAL names (list in JSON `compiled_as_is_hal_page_hits`), "
      f"{len(cai_regs) - len(hit_pg)} touch only pages no HAL file names (those pokes reach nothing). Functions reaching a page by a pointer passed in as an argument are not seen.")
    A("")

    # ---- per subsystem
    A("## Per-subsystem tables")
    A("")
    rows = []
    for s in SUBSYS_ORDER + ["unknown"]:
        sd = [r for r in sdk_funcs if r["subsystem"] == s]
        cl = [r for r in callers if r["subsystem"] == s]
        af = [f for f in asm_files if f["subsystem"] == s]
        lf = [f for f in lit_files if f["subsystem"] == s]
        rg = [r for r in records.values() if r["subsystem"] == s and r["hw"].get("register_windows")]
        sp = [r for r in records.values() if r["subsystem"] == s and r["hw"].get("scratchpad")]
        c2 = [r for r in cop2_funcs if r["subsystem"] == s]
        if sd or cl or af or lf or rg or sp or c2:
            rows.append([s, len(sd), len(cl), len(af), sum(f["statements"] for f in af), len(lf), len(rg), len(sp), len(c2)])
    A(md_table(["subsystem", "SDK fns", "callers", "asm sources", "asm stmts", "hw-literal sources", "reg-window fns", "scratchpad fns", "cop2 fns"], rows))
    A("")
    for s in SUBSYS_ORDER:
        rs = [r for r in records.values() if r["subsystem"] == s and (r["hw"] or "sdk" in r or "calls_sdk" in r or r.get("asm_function"))]
        if not rs:
            continue
        A(f"### {s}")
        A("")
        A(md_table(["class"] + RESOLUTIONS, [
            ["SDK functions"] + res_count([r for r in rs if "sdk" in r]),
            ["callers of SDK"] + res_count([r for r in rs if "calls_sdk" in r]),
            ["register-window touchers"] + res_count([r for r in rs if r["hw"].get("register_windows")]),
            ["scratchpad touchers"] + res_count([r for r in rs if r["hw"].get("scratchpad")]),
            ["cop2 users"] + res_count([r for r in rs if r["hw"].get("cop2_instructions")]),
            ["cpu control (cop0/ei/di/cache/sync/syscall)"] + res_count([r for r in rs if r["hw"].get("cop0") or r["hw"].get("irq") or r["hw"].get("cache") or r["hw"].get("sync") or r["hw"].get("syscall_insns")]),
        ]))
        A("")

    # ---- compiled-as-is touchers
    A("## Compiled-as-is hardware touchers (race-relevant subsystems first)")
    A("")
    order = {s: i for i, s in enumerate(SUBSYS_ORDER)}
    cai = []
    seen = set()
    for r in records.values():
        if r["resolution"] != "compiled-as-is":
            continue
        kinds = []
        if r["hw"].get("register_windows"):
            kinds.append("reg:" + "/".join(r["hw"]["groups"]))
        if r["hw"].get("cop2_instructions"):
            kinds.append("cop2")
        if r["hw"].get("cop0") or r["hw"].get("irq") or r["hw"].get("cache") or r["hw"].get("syscall_insns"):
            kinds.append("cpu-ctl")
        if r["hw"].get("scratchpad"):
            kinds.append("spr")
        if kinds:
            cai.append((order.get(r["subsystem"], 99), r["addr"], r, ",".join(kinds)))
            seen.add(r["addr"])
    for f in asm_files + lit_files:
        if f["resolution"] == "compiled-as-is" and f.get("addrs") and f["addrs"][0] not in seen:
            kind = "asm:" + ",".join(sorted(f.get("categories", {}))) if "categories" in f else "src-literal"
            hwb = f.get("hw_bound", True) if "categories" in f else f.get("deref", 0) > 0
            if hwb:
                r = records.get(int(f["addrs"][0], 16))
                if r:
                    cai.append((order.get(r["subsystem"], 99), r["addr"], r, kind))
                    seen.add(r["addr"])
    cai.sort(key=lambda x: (x[0], x[1]))
    A(f"{len(cai)} functions. Kinds: reg:<group> (register-window load/store by disassembly), cop2, cpu-ctl, spr (scratchpad, mapped by memory.cpp so harmless on PC but a 32-bit-pointer assumption), asm:<categories>, src-literal (deref literal in source).")
    A("")
    non_spr = [x for x in cai if x[3] != "spr"]
    A(md_table(["addr", "subsys", "source", "kind"], [[x[1], x[2]["subsystem"], (x[2]["source"] or "")[-56:], x[3]] for x in non_spr[:400]]))
    if len(non_spr) > 400:
        A(f"\n(... {len(non_spr) - 400} more in JSON `compiled_as_is_touchers`)")
    spr_only = [x for x in cai if x[3] == "spr"]
    A("")
    A(f"Scratchpad-only compiled-as-is functions: {len(spr_only)} (listed in JSON).")
    A("")

    # ---- stubs reached
    A("## Stubs and syscalls logged in the run, then every other stub")
    A("")
    A(f"Source of reach evidence: `{race['file']}` ({'present' if race['present'] else 'MISSING'}).")
    A("")
    stub_recs = [records[a] for a in sorted(state.stubs) if a in records and state.stubs[a]["kind"] == "unimplemented"]
    hit = [r for r in stub_recs if int(r["addr"], 16) in race["stubs"]]
    rest = [r for r in stub_recs if int(r["addr"], 16) not in race["stubs"]]
    def stub_row(r):
        asmn = r.get("asm_function", "")
        hw = ",".join(sorted(set(r["hw"].get("groups", []) + (["cop2"] if r["hw"].get("cop2_instructions") else []) + (["cpu-ctl"] if r["hw"].get("syscall_insns") or r["hw"].get("cop0") else []))))
        return [r["addr"], r["name"] or state.stubs[int(r["addr"], 16)]["name"], r["subsystem"], r["resolution"], "yes" if "sdk" in r else "", hw, asmn[:40]]
    A("Logged `unimplemented PS2 function` (time = first log line; under %.1f s is boot/init, not the race):" % BOOT_T)
    A("")
    A(md_table(["addr", "name", "subsys", "resolution", "sdk", "hw touch", "asm note", "first logged"], [stub_row(r) + [phase_of(race["stub_t"].get(int(r["addr"], 16)))] for r in hit]) if hit else "(none logged)")
    A("")
    A("Syscalls the kernel HAL does not implement, as logged in the same run, with the log time of the first occurrence "
      "(a time under %.1f s is boot/init, before `main` ran; the log has no race-start marker, so later ones are only 'post-boot'):" % BOOT_T)
    A("")
    if race["syscalls_unimpl"]:
        A(md_table(["syscall", "name (pcsx2 bios[] / ps2sdk)", "hal case present in kernel.cpp", "first logged"], [[n, sys_name(n), "no case 0x%02X in hal::Dispatch (logged not implemented)" % (abs(n) & 0xFF), phase_of(race["unimpl_t"].get(n))] for n in sorted(race["syscalls_unimpl"])]))
    else:
        A("(none logged)")
    A("")
    A("Syscalls logged hot (more than 1000 calls) in the same run. The log prints `number & 0xFF` (kernel.cpp `g_syscallCount[number & 0xFF]`), so an i-variant "
      "(negative number, folded by `Dispatch` to `c = -n`) is logged as 256+n; a logged value is shown as the negative number when the link stubs (`build/game/gen/stubs.c`) call `gt4_syscall` with that negative number:")
    A("")
    A(md_table(["syscall", "name", "calls", "case in hal::Dispatch"], [[n, sys_name(n), c, "yes" if abs(n) in HANDLED else "NO"] for n, c in sorted(race["syscalls_hot"].items())]) if race["syscalls_hot"] else "(none logged)")
    A("")
    A(f"All other link-stubs ({len(rest)}; `link-stub` and `compile-failed->stub`), hardware-touching first:")
    A("")
    rest.sort(key=lambda r: (0 if (r["hw"] or "sdk" in r) else 1, order.get(r["subsystem"], 99), r["addr"]))
    A(md_table(["addr", "name", "subsys", "resolution", "sdk", "hw touch", "asm note"], [stub_row(r) for r in rest]))
    A("")
    noop = [records[a] for a in sorted(state.stubs) if a in records and state.stubs[a]["kind"] == "noop"]
    if noop:
        A("No-op stubs (port_link.py NOOPS; an SDK call silently dropped):")
        A("")
        A(md_table(["addr", "note"], [[r["addr"], state.noops.get(int(r["addr"], 16), "")] for r in noop]))
        A("")

    # ---- boundary API
    A("## Proposed boundary API grouping")
    A("")
    A("Each group names where its routed functions should live. The group of an SDK function is decided by (1) its sce name prefix, (2) the syscall name, (3) the hardware family it touches, else `unclassified`. "
      "Counts are the functions of the inventory per group (SDK functions / callers / register-window touchers / cop2 users).")
    A("")
    rows = []
    for g in GROUPS:
        sd = [r for r in sdk_funcs if r["sdk"]["group"] == g]
        cl = [r for r in callers if g in r["calls_sdk"]["groups"]]
        rg = [r for r in records.values() if r["hw"].get("register_windows") and g in r["hw"].get("groups", [])]
        c2 = len(cop2_funcs) if g == "vif_vu" else 0
        loc, api, cite = PROPOSALS[g]
        rows.append([g, len(sd), len(cl), len(rg), c2, loc, cite])
    A(md_table(["group", "sdk fns", "callers", "reg-window fns", "cop2 fns", "lives in", "spec to follow"], rows))
    A("")
    for g in GROUPS:
        loc, api, cite = PROPOSALS[g]
        sd = [r for r in sdk_funcs if r["sdk"]["group"] == g]
        nm = sorted({(x or "") for r in sd for x in (r["sdk"]["names"] + [y for y in r["sdk"]["syscall_names"] if y])})
        A(f"**{g}** -> `{loc}`. {api}.")
        if nm:
            A(f"  Known SDK entry points to route: {', '.join(nm[:40])}{' ...' if len(nm) > 40 else ''}.")
        # registers game code touches in this group, each with the ps2_hw.h line that carries its ps2tek/ps2sdk/pcsx2 citation
        hdr = rd(ROOT / "src" / "hal" / "ps2_hw.h").splitlines()
        rev = {v: k for k, v in HW_REGS.items() if not k.endswith(("_BASE", "_SIZE"))}
        touched = Counter()
        for r in records.values():
            for x in r["hw"].get("registers", []):
                c = classify_addr(int(x, 16))
                if c and c[1] == g and c[0] != "spr":
                    touched[int(x, 16)] += 1
        if touched:
            items = []
            for ad, n_ in sorted(touched.items())[:24]:
                nm_ = rev.get(ad)
                ln = next((i + 1 for i, l in enumerate(hdr) if nm_ and ("(" + nm_ + ",") in l), None)
                items.append(f"{ad:08X} {nm_ + ' (src/hal/ps2_hw.h:%d)' % ln if nm_ else 'UNVERIFIED: no cited register at this exact address'} x{n_}")
            A(f"  Registers touched by game functions (disasm, exact addresses): {'; '.join(items)}{' ...' if len(touched) > 24 else ''}.")
        A("")
    A("Scratchpad (`0x70000000`): not a boundary group; it is ordinary memory on PC (`src/hal/memory.h`). The 32-bit assumption, not the hardware, is what needs fixing there.")
    A("")
    A("Ordering suggestion: kernel and sif_iop first (every other group sits on them), then dma + gif_gs + vif_vu (the render path and the black 3D world), then ipu/cdvd/pad/mc/sound.")
    A("")
    A("## SPOTCHECK")
    A("<!-- BEGIN SPOTCHECK -->")
    A("(no spot-check recorded yet)")
    A("<!-- END SPOTCHECK -->")
    A("")
    A("## Reproduce")
    A("")
    A("```")
    A("py -3 tools/check_hw_isolation.py            # writes docs/audit/hw_isolation.md and .json")
    A("py -3 tools/check_hw_isolation.py --spot 25 7   # 25 random entries with raw evidence for hand checks")
    A("py -3 tools/check_hw_isolation.py --verify 40 1 # automatic re-check against rabbitizer")
    A("```")

    js = {"generated": now, "totals": totals, "resolutions": RESOLUTIONS,
          "sdk_functions": sdk_funcs,
          "callers": sorted(callers, key=lambda r: r["addr"]),
          "asm_only_functions": asm_only,
          "asm_sources": asm_files,
          "hw_literal_sources": lit_files,
          "register_window_touchers": sorted(reg_touch, key=lambda r: r["addr"]),
          "hal_register_references": {"%08X" % a: v for a, v in sorted(HREF.items())},
          "compiled_as_is_hal_page_hits": sorted(r["addr"] for r in hit_pg),
          "scratchpad_touchers": [r["addr"] for r in spr_touch],
          "cop2_functions": [r["addr"] for r in cop2_funcs],
          "cpu_control_functions": [r["addr"] for r in cpu_ctl],
          "compiled_as_is_touchers": [{"addr": x[1], "subsystem": x[2]["subsystem"], "source": x[2]["source"], "kind": x[3]} for x in cai],
          "stubs": {"reached_race": [r["addr"] for r in hit], "all": [r["addr"] for r in stub_recs]},
          "race_log": {"stubs": {"%08X" % k: v for k, v in race["stubs"].items()}, "stub_first_logged_s": {"%08X" % k: v for k, v in race["stub_t"].items()}, "syscalls_unimplemented_first_logged_s": race["unimpl_t"], "syscalls_unimplemented": race["syscalls_unimpl"], "syscalls_hot": race["syscalls_hot"]},
          "boundary_proposal": {g: {"lives_in": PROPOSALS[g][0], "api": PROPOSALS[g][1], "spec": PROPOSALS[g][2]} for g in GROUPS}}
    return "\n".join(md) + "\n", js


def clean_json(o):
    if isinstance(o, dict):
        return {k: clean_json(v) for k, v in o.items()}
    if isinstance(o, (list, tuple)):
        return [clean_json(v) for v in o]
    if isinstance(o, set):
        return sorted(clean_json(v) for v in o)
    return o


def write_outputs(md, js):
    OUT_MD.parent.mkdir(parents=True, exist_ok=True)
    spot = None
    if OUT_MD.exists():
        m = re.search(r"<!-- BEGIN SPOTCHECK -->\n(.*?)<!-- END SPOTCHECK -->", rd(OUT_MD), re.S)
        if m and "no spot-check recorded yet" not in m.group(1):
            spot = m.group(1)
    if spot:
        md = re.sub(r"<!-- BEGIN SPOTCHECK -->\n.*?<!-- END SPOTCHECK -->", lambda _m: "<!-- BEGIN SPOTCHECK -->\n" + spot + "<!-- END SPOTCHECK -->", md, flags=re.S)
    OUT_MD.write_text(md, encoding="utf-8")
    OUT_JSON.write_text(json.dumps(clean_json(js), indent=1), encoding="utf-8")


# ---------------------------------------------------------------------------------------------
# spot / verify
# ---------------------------------------------------------------------------------------------
def pick_sample(inv, n, seed):
    rnd = random.Random(seed)
    recs = inv["records"]
    pool = []
    for a, r in recs.items():
        if "sdk" in r:
            pool.append(("sdk", a))
        if "calls_sdk" in r:
            pool.append(("caller", a))
        if r["hw"].get("register_windows"):
            pool.append(("regwin", a))
        if r["hw"].get("cop2_instructions"):
            pool.append(("cop2", a))
        if r["hw"].get("cop0") or r["hw"].get("irq") or r["hw"].get("cache"):
            pool.append(("cpuctl", a))
    pool += [("asmsrc", f["source"]) for f in inv["asm_files"]]
    pool += [("litsrc", f["source"]) for f in inv["lit_files"]]
    kinds = sorted({k for k, _ in pool})
    out = []
    byk = defaultdict(list)
    for k, v in pool:
        byk[k].append(v)
    i = 0
    while len(out) < n:
        k = kinds[i % len(kinds)]
        i += 1
        out.append((k, rnd.choice(byk[k])))
    return out


def rabbit_facts(ram, a, size):
    """Independent re-decode of a function with rabbitizer (R5900), sharing no state with scan_function():
    counts, jal targets, the syscall numbers (the v1 = addiu/ori $zero immediate preceding each `syscall`) and the
    hardware windows named by `lui` upper halves."""
    import rabbitizer
    n = max(1, min(size, 0x4000)) // 4
    f = {"sync": 0, "syscall": 0, "cop2": 0, "cop0": 0, "irq": 0, "cache": 0, "jal": set(), "sysnums": set(), "lui_windows": set()}
    v1 = None
    for i in range(n):
        w = struct.unpack_from("<I", ram, a + 4 * i)[0]
        ins = rabbitizer.Instruction(w, vram=a + 4 * i, category=rabbitizer.InstrCategory.R5900)
        t = ins.disassemble().split()
        mn = t[0].split(".")[0] if t else ""
        op, rs, rt, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
        if op in (0x09, 0x0D) and rs == 0 and rt == 3:  # addiu/ori $v1, $zero, imm
            v1 = imm - 0x10000 if (op == 0x09 and imm & 0x8000) else imm
        elif rt == 3 and op in (0x0F, 0x23, 0x21, 0x25, 0x20, 0x24):
            v1 = None
        if mn == "syscall":
            f["syscall"] += 1
            if v1 is not None:
                f["sysnums"].add(v1)
        # rabbitizer prints mfc0/mtc0 of the R5900 performance-counter registers (cop0 $25) as `.word`: also decode the encoding (COP0 major opcode, rs = MF 0 / MT 4)
        if mn in ("mfc0", "mtc0") or (bool(t) and t[0] == ".word" and op == 0x10 and rs in (0, 4)):
            f["cop0"] += 1
        if mn in ("ei", "di"):
            f["irq"] += 1
        if mn == "cache":
            f["cache"] += 1
        if mn == "sync":
            f["sync"] += 1
        if mn in ("lqc2", "sqc2", "qmfc2", "qmtc2", "cfc2", "ctc2") or (mn.startswith("v") and mn != "vnop"):
            f["cop2"] += 1
        if mn == "jal":
            f["jal"].add(ins.getInstrIndexAsVram())
        if op == 0x0F:  # lui
            c = classify_addr(imm << 16)
            if c:
                f["lui_windows"].add(c[0])
    return f


def decomp_text(rel):
    """the decomp source behind a record's `source` (built .cpp -> decomp .c/.cpp)"""
    stem = rel.rsplit(".", 1)[0]
    for ext in (".c", ".cpp", ".h"):
        p = SRC / (stem + ext)
        if p.exists():
            return rd(p)
    return None


def verify(inv, n, seed):
    """Checks that can FAIL: each recomputes a recorded claim from the primary source (rabbitizer re-decode of
    build/core/ram.bin, the decomp source text, the stub/kernel tables) and compares it with the record."""
    ram = inv["ram"]
    sample = pick_sample(inv, n, seed)
    ok = 0
    bad = []
    kinds = Counter()
    for kind, a in sample:
        good = True
        why = []
        if kind in ("asmsrc", "litsrc"):
            lst = inv["asm_files"] if kind == "asmsrc" else inv["lit_files"]
            f = next(x for x in lst if x["source"] == a)
            txt = decomp_text(f["source"])
            if txt is None:
                good, why = False, ["decomp source not found"]
            elif kind == "asmsrc":
                n_asm = len(re.findall(r"\b(?:__asm__|__asm|asm)\b", txt))
                if f["statements"] > n_asm:
                    good = False
                    why.append(f"records {f['statements']} asm statements but the source has {n_asm} asm keywords")
                for mn in f["mnemonics"]:
                    if not re.search(r"\b" + re.escape(mn) + r"\b", txt):
                        good = False
                        why.append(f"mnemonic {mn} not in source")
            else:
                lines = txt.splitlines()
                for l in f["literals"][:20]:
                    s = lines[l["line"] - 1] if 0 < l["line"] <= len(lines) else ""
                    if not re.search(r"0x0*" + l["value"].lstrip("0") + r"\b", s, re.I):
                        good = False
                        why.append(f"literal {l['value']} not on source line {l['line']}")
                    c = classify_addr(int(l["value"], 16))
                    if not c or c[0] != l["window"] or c[1] != l["group"]:
                        good = False
                        why.append(f"{l['value']} classifies as {c}, record says {l['window']}/{l['group']}")
            kinds[kind] += 1
            ok += good
            if not good:
                bad.append((kind, a, why))
            continue
        r = inv["records"][a]
        sz = inv["funcs"].get(a, 0x40) or 0x40
        f = rabbit_facts(ram, a, sz)
        if kind == "sdk":
            s = r["sdk"]
            # 1. recorded syscall numbers == the numbers rabbitizer finds feeding `syscall` (kernel-call stubs / insns)
            if s["syscalls"]:
                rec = set(s["syscalls"])
                if f["syscall"] and f["sysnums"] and rec != f["sysnums"] and {abs(x) for x in rec} != {abs(x) for x in f["sysnums"]}:
                    good = False
                    why.append(f"recorded syscalls {sorted(rec)} != rabbitizer {sorted(f['sysnums'])}")
                # 2. names/handled flags recomputed from the tables
                for sn, nm in zip(s["syscalls"], s["syscall_names"]):
                    if nm != sys_name(sn):
                        good = False
                        why.append(f"syscall {sn} name {nm!r} != table {sys_name(sn)!r}")
                if sorted(s["kernel_handled"]) != sorted(x for x in s["syscalls"] if abs(x) in HANDLED):
                    good = False
                    why.append("kernel_handled disagrees with the case labels in hal::Dispatch")
                # 3. resolution recomputed: link stub with gt4_syscall <=> the generated stub table
                if "link stub -> gt4_syscall" in s["evidence"] and r["detail"].get("syscall") not in stub_syscall_numbers():
                    good = False
                    why.append("link stub syscall number not in build/game/gen/stubs.c")
            elif any(e.startswith("sce name") for e in s["evidence"]):
                nm = (s["names"] or [None])[0]
                if nm is None:
                    good = False
                    why.append("sce evidence without a name")
            elif any(e.startswith("asm_functions.txt") for e in s["evidence"]):
                # evidence is the decomp's own note: re-read the config line for this address (raw text search, not load_asm_functions)
                cfg = rd(DEC / "config" / "asm_functions.txt")
                m = re.search(r"^0*%08x\b[ \t]*(.*)$" % a, cfg, re.M | re.I)
                note = r["asm_function"] if isinstance(r.get("asm_function"), str) else ""
                if not m:
                    good = False
                    why.append("address not in config/asm_functions.txt")
                elif note and note.strip() != m.group(1).strip():
                    good = False
                    why.append("asm_functions note differs from the config line")
            else:  # hardware-band-only claim: needs a hardware instruction or window in the re-decode
                hw = f["cop0"] + f["irq"] + f["cache"] + f["syscall"] > 0 or bool(f["lui_windows"])
                good &= hw
                if not hw:
                    why.append("band-only SDK claim without hw evidence")
        elif kind == "caller":
            tg = {int(x, 16) for x in r["calls_sdk"]["targets"]}
            ok2 = bool(tg & f["jal"]) or bool(tg & inv["scans"][a]["tail"])
            good &= ok2
            if not ok2:
                why.append("no jal to an SDK target")
            for t_ in tg:  # every target must itself be an SDK record
                if t_ in inv["records"] and "sdk" not in inv["records"][t_]:
                    good = False
                    why.append(f"target {t_:08X} is not an SDK record")
        elif kind == "regwin":
            # window names recorded for the function must each be named by a lui upper half in the re-decode
            want = set(r["hw"].get("register_windows", []))
            miss = want - f["lui_windows"]
            if miss and not (want & {"spr"}):
                good = False
                why.append(f"windows {sorted(miss)} recorded but no lui into them")
            for reg in r["hw"].get("registers", []):
                c = classify_addr(int(reg, 16))
                if not c or c[0] not in want:
                    good = False
                    why.append(f"register {reg} classifies as {c}, not in recorded windows")
        elif kind == "cop2":
            good &= f["cop2"] > 0
            if f["cop2"] == 0:
                why.append("no cop2 instruction")
        elif kind == "cpuctl":
            # presence per kind (the two decoders count differently: scan_function counts distinct mfc0/mtc0 registers, bc0 is not a register access)
            if any(str(x).startswith(("mfc0", "mtc0")) for x in r["hw"].get("cop0", [])) and f["cop0"] == 0:
                good = False
                why.append("records mfc0/mtc0 but rabbitizer finds none")
            if r["hw"].get("irq") and f["irq"] == 0:
                good = False
                why.append("records ei/di but rabbitizer finds none")
            if r["hw"].get("cache") and f["cache"] == 0:
                good = False
                why.append("records cache but rabbitizer finds none")
            if f["cop0"] + f["irq"] + f["cache"] + f["sync"] + f["syscall"] == 0:
                good = False
                why.append("no cop0/ei/di/cache/sync/syscall")
        kinds[kind] += 1
        ok += good
        if not good:
            bad.append((kind, "%08X" % a, why))
    pct = 100.0 * ok / max(1, len(sample))
    print(f"verify: {ok}/{len(sample)} entries confirmed by an independent recomputation ({pct:.0f}%); kinds {dict(kinds)}")
    for b in bad:
        print("  MISMATCH", b)
    return pct


def spot(inv, n, seed):
    ram = inv["ram"]
    for kind, key in pick_sample(inv, n, seed):
        print("=" * 78)
        if kind in ("asmsrc", "litsrc"):
            lst = inv["asm_files"] if kind == "asmsrc" else inv["lit_files"]
            f = next(x for x in lst if x["source"] == key)
            print(kind, key, "subsystem", f["subsystem"], "addrs", f["addrs"], "resolution", f["resolution"])
            if kind == "asmsrc":
                print("  statements", f["statements"], "categories", f["categories"], "port_remaining", f["port_remaining"])
            else:
                print("  deref", f["deref"], "bare", f["bare"], f["literals"][:3])
            continue
        r = inv["records"][key]
        print(kind, r["addr"], r["name"], r["subsystem"], "src", r["source"], "->", r["resolution"], r["detail"])
        for k in ("sdk", "calls_sdk", "hw", "asm_function"):
            if k in r:
                print("  ", k, json.dumps(r[k]))
        print("   check: py -3 tools/ee_dis.py %s +40" % r["addr"])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--spot", nargs="+", metavar=("N", "SEED"))
    ap.add_argument("--verify", nargs="+", metavar=("N", "SEED"))
    args = ap.parse_args()
    inv = main_inventory()
    if args.spot:
        spot(inv, int(args.spot[0]), int(args.spot[1]) if len(args.spot) > 1 else 1)
        return 0
    if args.verify:
        pct = verify(inv, int(args.verify[0]), int(args.verify[1]) if len(args.verify) > 1 else 1)
        return 0 if pct >= 90 else 1
    md, js = build_json_and_md(inv)
    write_outputs(md, js)
    t = md.split("## Totals per class and resolution")[1].split("Inputs:")[0]
    print(t.strip())
    print(json.dumps(js["totals"], indent=1))
    print(f"wrote {OUT_MD.relative_to(ROOT)} ({len(md.splitlines())} lines) and {OUT_JSON.relative_to(ROOT)} in {time.time() - inv['t0']:.0f}s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
