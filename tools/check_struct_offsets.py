#!/usr/bin/env python3
"""Prove that the struct field offsets a decomp/override function uses match the original MIPS code.

For every function defined in a source (the imported build/game/src/<rel> when it exists, else
src/game/override/<rel>) whose PS2 address is known (func_XXXXXXXX, or a name in the decomp's
config/symbol_addrs.txt), three views are built and compared:

  ASM  the original R5900 code from build/core/ram.bin (rabbitizer, as tools/ee_dis.py): every memory
       access `op rt, OFF(base)` whose base register provably holds an integer parameter (a0..a7)
       plus a constant: (param, offset, width, load/store).  Provenance is a forward dataflow over
       the function's instructions (delay slots, branch-likely, meet = intersection): copies
       (`addu/daddu/or rd, rs, zero`), `addiu/daddiu` with a constant, and spills to / reloads from
       sp-relative slots are followed; everything else kills the register; a call kills the
       caller-saved registers.
  C    what the source does, taken from clang itself: the file is compiled to LLVM IR with exactly
       the flags of tools/port_build.py (-O1 -g instead of -O2 -g0, -emit-llvm instead of -c) and
       every load/store through a pointer that is `parameter + constant` is collected the same
       way.  Casts, locals that alias a parameter, nested members and inlined static helpers are
       therefore handled by the compiler, not re-implemented here.
  LAYOUT  the pointee record of each parameter (clang's debug info of the same compile: member
       offsets and sizes under the 32-bit EE ABI the port compiles for: 4-byte pointers, 8-byte
       long long aligned 8, 16-byte u128 aligned 16), cross-checked against
       `-Xclang -fdump-record-layouts` of the same invocation (sizeof and every named top-level
       field offset must agree, else LAYOUT-XCHECK is reported as a tool error).

Mismatch classes (a "mismatch" line is one (class, function, parameter, offset)):
  WIDTH-C      the original and the C both access parameter+OFF but with no width in common
               (e.g. asm `ld`, C 32-bit load: a 64-bit-safety hazard; or asm `lbu`, C `s32`).
  WIDTH-DECL   the original accesses parameter+OFF with a width the declared field at OFF does not
               have, and the C never touches OFF (declared layout is wrong or coarser).
  ASM-NOFIELD  the original accesses parameter+OFF, the parameter's struct is fully declared, and
               no field starts there: BEYOND (past sizeof), HOLE (padding) or INSIDE (in the middle
               of a field).  Suppressed when the C performs the identical access anyway.
  C-ONLY       the C accesses parameter+OFF and the original never touches any byte of it through
               that parameter (in this function).  Wrong offset, wrong parameter, or logic the
               original keeps elsewhere.
Informational, not counted as mismatches: UNDECLARED (the original accesses a `char pad/unk[]`
region of the struct), COPY (a load whose value only feeds a store, i.e. a block copy that
ee-gcc does 8 or 16 bytes at a time), SPAN (an access that exactly covers whole adjacent fields).

Limits (kept conservative so reports are worth reading):
  * Only integer-class parameters in a0..a7 are tracked, mapped by the IR signature (floats go to
    $f12.. on the EE and do not consume an integer register; a 64-bit integer takes one register).
    Mapping stops at the first double, by-value aggregate or vector parameter.
  * Only `parameter + constant` bases.  Pointers loaded from memory, `parameter + index` (arrays
    with a variable subscript) and pointers merged by a phi/select are not followed; a parameter
    that is indexed that way in the original is excluded from C-ONLY.
  * Stack slots are followed only relative to the entry sp (prologue `addiu sp, sp, -N`); a copy of
    it into $fp stays valid across alloca (`subu sp, sp, reg`); stores through unknown pointers are
    assumed not to hit a spill slot.
  * Function extent: up to the `jr ra` (plus delay slot) after which no forward branch target is
    pending.  Jump tables (`jr` other than ra): code reached only through one is analysed with an
    empty state (no tracking), so it produces no asm accesses; such functions are tagged `jumptable`,
    and a C-ONLY candidate is downgraded to an informational JT-UNTRACKED line when the function
    touches that offset through any non-sp base register (so only offsets nothing touches remain).
  * An override may legitimately be a different implementation (a native replacement for a
    hardware function).  C-ONLY then reports a true difference that is not a layout bug.
  * Signed/unsigned (lb vs lbu) and int/float (lw vs lwc1) agreement is not checked, only width.
  * Bit-fields are compared by offset only (storage-unit width differs between compilers).
  * unaligned lwl/lwr/ldl/ldr/swl/swr/sdl/sdr and llvm.memcpy/memset are treated as block
    accesses: they satisfy C-ONLY/ASM coverage but take part in no width comparison.
  * --runtime (src/game/runtime natives and recomp_gen*.c) is out of scope.

Usage (from the repository root):
  py -3 tools/check_struct_offsets.py hArray__setElement            one function by name
  py -3 tools/check_struct_offsets.py 002EFB58                      ... by PS2 address
  py -3 tools/check_struct_offsets.py adhoc/hArray/hArray__setElement.c   ... by source path
  py -3 tools/check_struct_offsets.py --list FILE                   one name/address/path per line
  py -3 tools/check_struct_offsets.py --all-overrides [--jobs N] [--json OUT] [-v]
  py -3 tools/check_struct_offsets.py --selftest                    known-good set + unit checks
Exit status: 0 when the tool ran (mismatches are findings, not failures; --strict makes them 1),
2 on a tool error (selftest failure, nothing resolvable).
"""
import argparse
import importlib.util
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "build" / "game" / "src"
OVERRIDE = ROOT / "src" / "game" / "override"
RAM = ROOT / "build" / "core" / "ram.bin"
SYMS = ROOT / "third_party" / "gt4-decomp" / "config" / "symbol_addrs.txt"

# ----------------------------------------------------------------------------------------------
# original code: R5900 disassembly + parameter provenance
# ----------------------------------------------------------------------------------------------
LOADS = {"lb": 1, "lbu": 1, "lh": 2, "lhu": 2, "lw": 4, "lwu": 4, "ld": 8, "lq": 16,
         "lwc1": 4, "lqc2": 16, "lwl": 0, "lwr": 0, "ldl": 0, "ldr": 0}
STORES = {"sb": 1, "sh": 2, "sw": 4, "sd": 8, "sq": 16, "swc1": 4, "sqc2": 16,
          "swl": 0, "swr": 0, "sdl": 0, "sdr": 0}
NON_GPR = {"lwc1", "lqc2", "swc1", "sqc2"}          # rt is an FPU/VU register, not a GPR
CALLER_SAVED = (1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 24, 25, 31)
SP = 29
_ram = None


def ram():
    global _ram
    if _ram is None:
        _ram = RAM.read_bytes()
    return _ram


class Ins:
    __slots__ = ("pc", "w", "name", "rs", "rt", "rd", "imm", "ri", "text")

    def __init__(self, pc):
        import rabbitizer
        self.pc = pc
        self.w = w = struct.unpack_from("<I", ram(), pc)[0]
        self.ri = ri = rabbitizer.Instruction(w, vram=pc, category=rabbitizer.InstrCategory.R5900)
        self.name = ri.getOpcodeName()
        self.rs, self.rt, self.rd = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        self.imm = (w & 0xFFFF) - 0x10000 if w & 0x8000 else w & 0xFFFF
        self.text = None

    def disasm(self):
        if self.text is None:
            self.text = self.ri.disassemble()
        return self.text


def function_extent(start, limit=0x40000):
    """Instructions of the function at `start`: to the `jr ra` (+ delay slot) after which no forward
    branch target is pending, or a `j` leaving the function (tail call; gcc uses `j` only for those)."""
    out, pc, far = [], start, start
    size = len(ram())
    while pc < start + limit and pc + 4 <= size:
        i = Ins(pc)
        out.append(i)
        ri = i.ri
        if ri.isBranch():
            t = ri.getBranchVramGeneric()
            if t > far:
                far = t
        elif i.name == "j":
            t = ri.getInstrIndexAsVram()
            if not (start <= t <= pc):
                # gcc emits `j` only for tail calls (intra-function control flow uses `b`/branches):
                # a `j` that leaves [start, pc] is a tail call and ends the function when no
                # branch target beyond it is pending
                if pc >= far:
                    out.append(Ins(pc + 4))
                    break
        elif ri.isJrRa() and pc >= far:
            out.append(Ins(pc + 4))
            break
        pc += 4
    return out


def meet(a, b):
    if a is None:
        return dict(b)
    return {k: v for k, v in a.items() if b.get(k) == v}


class AsmResult:
    def __init__(self):
        self.acc = {}            # (pc) -> dict(k, off, w, kind, name, copy)
        self.indexed = set()     # params used as `param + register`
        self.escaped = set()     # params whose pointer is stored to non-stack memory
        self.jumptable = False
        self.taken = set()       # (param, offset) whose address the original computes (addiu)
        self.untracked = []      # (imm, width) of every non-sp access, jump-table functions only
        self.ninstr = 0


def kill_slots(st, off, width):
    for k in [k for k in st if isinstance(k, tuple) and k[1] < off + width and off < k[1] + 16]:
        del st[k]


def transfer(i, st, res, record):
    """Apply instruction i to state st (in place).  st: reg -> ('p', k, addend) | ('sp', delta) |
    ('ld', pc);  ('s', entry_sp_offset) -> same values for spill slots."""
    n = i.name
    if n in LOADS or n in STORES:
        base = st.get(i.rs)
        gpr = n not in NON_GPR
        width = LOADS.get(n, STORES.get(n))
        is_load = n in LOADS
        if record and base and base[0] == "p":
            res.acc[i.pc] = dict(k=base[1], off=base[2] + i.imm, w=width, kind="load" if is_load else "store",
                                 name=n, copy=False, pc=i.pc)
        if is_load:
            val = None
            if base and base[0] == "sp" and width in (4, 8):
                val = st.get(("s", base[1] + i.imm))
            if gpr and i.rt:
                if val is not None:
                    st[i.rt] = val
                elif n in ("lwl", "lwr", "ldl", "ldr"):
                    st.pop(i.rt, None)
                else:
                    st[i.rt] = ("ld", i.pc)
        else:
            val = st.get(i.rt) if gpr else None
            if val and val[0] == "ld" and record:
                if val[1] in res.acc:
                    res.acc[val[1]]["copy"] = True
                if i.pc in res.acc:
                    res.acc[i.pc]["copy"] = True
            if base and base[0] == "sp":
                kill_slots(st, base[1] + i.imm, max(width, 1))
                if val and val[0] in ("p", "ld") and width in (4, 8):
                    st[("s", base[1] + i.imm)] = val
            elif val and val[0] == "p" and record:
                res.escaped.add(val[1])
        return
    if n in ("addu", "daddu", "or") and (i.rs == 0 or i.rt == 0):
        src = i.rt if i.rs == 0 else i.rs
        v = st.get(src) if src else None
        if i.rd:
            if v is not None:
                st[i.rd] = v
            else:
                st.pop(i.rd, None)
        return
    if n in ("addiu", "daddiu"):
        v = st.get(i.rs)
        if i.rt:
            if v and v[0] == "p":
                st[i.rt] = ("p", v[1], v[2] + i.imm)
                if record and i.imm:
                    res.taken.add((v[1], v[2] + i.imm))     # &param->field
            elif v and v[0] == "sp":
                st[i.rt] = ("sp", v[1] + i.imm)
            else:
                st.pop(i.rt, None)
        return
    ri = i.ri
    if ri.isBranch() or n in ("j", "jr", "nop"):
        return
    # anything else: note parameters used in address arithmetic, then kill what it writes
    if record and n in ("addu", "daddu", "subu", "dsubu", "movn", "movz", "add", "dadd"):
        for r in (i.rs, i.rt):
            v = st.get(r)
            if v and v[0] == "p":
                res.indexed.add(v[1])
    dests = set()
    try:
        if ri.modifiesRd():
            dests.add(i.rd)
        if ri.modifiesRt():
            dests.add(i.rt)
        if ri.modifiesRs():
            dests.add(i.rs)
    except Exception:
        dests.update((i.rd, i.rt))
    if (i.w >> 26) == 0x1C:              # MMI: three-operand forms write rd
        dests.add(i.rd)
    if ri.doesLink():
        dests.add(31)
    if not ri.isValid():
        dests.update((i.rd, i.rt))
    for d in dests:
        st.pop(d, None)
    # a non-constant write to sp (alloca: `subu sp, sp, v0`) leaves the entry frame where it is, so
    # its spill slots stay valid and a frame-pointer copy of the entry sp keeps addressing them


def analyse_asm(start, nint):
    """Dataflow over the function at `start`; registers a0.. hold integer params 0..nint-1."""
    ins = function_extent(start)
    res = AsmResult()
    res.ninstr = len(ins)
    n = len(ins)
    index = {i.pc: x for x, i in enumerate(ins)}
    instate = [None] * n
    init = {4 + k: ("p", k, 0) for k in range(min(nint, 8))}
    init[SP] = ("sp", 0)
    instate[0] = init
    has_delay = [False] * n
    is_delay = [False] * n
    for x, i in enumerate(ins):
        ri = i.ri
        if ri.isBranch() or i.name in ("j", "jal", "jr", "jalr") or ri.hasDelaySlot():
            has_delay[x] = True
            if x + 1 < n:
                is_delay[x + 1] = True
        if i.name == "jr" and not ri.isJrRa():
            res.jumptable = True

    def flow(x, st, work):
        if x is None or x >= n:
            return
        new = meet(instate[x], st)
        if instate[x] is None or new != instate[x]:
            instate[x] = new
            work.append(x)

    def step(x, work, record=False):
        i = ins[x]
        st = dict(instate[x])
        if not has_delay[x]:
            transfer(i, st, res, record)
            if not is_delay[x]:
                flow(x + 1, st, work)
            return
        ri = i.ri
        before = dict(st)
        transfer(i, st, res, record)                 # link register of a branch-and-link
        if x + 1 < n:
            instate[x + 1] = dict(st)                # the delay slot runs with the branch's out state
            transfer(ins[x + 1], st, res, record)
        if ri.doesLink() or i.name in ("jal", "jalr"):
            for r in CALLER_SAVED:
                st.pop(r, None)
            flow(x + 2, st, work)
            return
        if i.name == "jr":
            return
        if i.name == "j":
            flow(index.get(ri.getInstrIndexAsVram()), st, work)
            return
        flow(index.get(ri.getBranchVramGeneric()), st, work)
        if not ri.isUnconditionalBranch():
            flow(x + 2, before if ri.isBranchLikely() else st, work)

    def run(work):
        guard = 0
        while work:
            x = work.pop()
            guard += 1
            if guard > 400 * n + 1000:
                raise RuntimeError("dataflow did not converge")
            if is_delay[x] and x and instate[x - 1] is not None:
                continue                              # handled with its branch
            step(x, work)

    run([0])
    # code reached only through a jump table (or not at all): analyse with nothing known
    # (never an unreached nop: that is alignment padding after an unconditional branch, and letting
    # it fall through with an empty state would wipe the state of the label that follows it)
    if res.jumptable:
        seeds = [x for x in range(n) if instate[x] is None and not is_delay[x] and ins[x].w != 0]
        for x in seeds:
            instate[x] = {}
        run(seeds)
    for x in range(n):
        if instate[x] is None or (is_delay[x] and x and has_delay[x - 1]):
            continue
        step(x, [], record=True)
    # a jump-table function has code whose registers are unknown: remember every non-sp access so
    # compare() does not call a C access "never touched by the original" when it is merely untracked
    res.untracked = [(i.imm, LOADS.get(i.name, STORES.get(i.name)) or 8) for i in ins
                     if (i.name in LOADS or i.name in STORES or i.name in ("addiu", "daddiu")) and i.rs != SP
                     and i.imm > 0] if res.jumptable else []
    return res, ins


# ----------------------------------------------------------------------------------------------
# C side: clang -> LLVM IR + debug info + record layouts
# ----------------------------------------------------------------------------------------------
_pb = None


def port_build():
    global _pb
    if _pb is None:
        spec = importlib.util.spec_from_file_location("gt4_port_build", ROOT / "tools" / "port_build.py")
        _pb = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(_pb)
    return _pb


def compile_ir(src, tmpdir):
    pb = port_build()
    lang = pb.CXX_FLAGS if src.suffix == ".cpp" else pb.C_FLAGS
    common = [x for x in pb.COMMON if x not in ("-c", "-g0", "-O2")]
    out = Path(tmpdir) / (re.sub(r"[^\w]", "_", str(src))[-120:] + ".ll")
    cmd = [str(pb.CLANG), *common, *lang, "-O1", "-g", "-fno-vectorize", "-fno-slp-vectorize",
           "-S", "-emit-llvm", "-Xclang", "-fdump-record-layouts", str(src), "-o", str(out)]
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", cwd=str(ROOT))
    if r.returncode != 0 or not out.exists():
        return None, None, pb.first_error(r.stderr)
    ir = out.read_text(errors="replace")
    out.unlink()
    return ir, r.stdout, None


def split_top(s, sep=","):
    out, depth, cur, q = [], 0, [], False
    for ch in s:
        if q:
            cur.append(ch)
            if ch == '"':
                q = False
            continue
        if ch == '"':
            q = True
        elif ch in "([{<":
            depth += 1
        elif ch in ")]}>":
            depth -= 1
        elif ch == sep and depth == 0:
            out.append("".join(cur).strip())
            cur = []
            continue
        cur.append(ch)
    if "".join(cur).strip():
        out.append("".join(cur).strip())
    return out


SCALAR = {"i1": 1, "i8": 1, "i16": 2, "i32": 4, "i64": 8, "i128": 16, "float": 4, "double": 8, "ptr": 4}


def ir_sizeof(t):
    t = t.strip()
    if t in SCALAR:
        return SCALAR[t]
    m = re.match(r"<(\d+) x (.+)>$", t) or re.match(r"\[(\d+) x (.+)\]$", t)
    if m:
        e = ir_sizeof(m.group(2))
        return int(m.group(1)) * e if e else None
    return None


class DI:
    """The !N metadata nodes of one module."""

    def __init__(self, ir):
        self.nodes = {}
        for m in re.finditer(r"^!(\d+) = (?:distinct )?!(\w*)([({])(.*)[)}]\s*$", ir, re.M):
            nid, kind, br, body = int(m.group(1)), m.group(2), m.group(3), m.group(4)
            if br == "{":
                self.nodes[nid] = ("tuple", [int(x[1:]) if x.startswith("!") and x[1:].isdigit() else None
                                             for x in split_top(body)])
            else:
                d = {}
                for part in split_top(body):
                    if ":" in part:
                        k, v = part.split(":", 1)
                        d[k.strip()] = v.strip()
                self.nodes[nid] = (kind, d)

    def get(self, ref):
        if ref is None:
            return None, {}
        if isinstance(ref, str):
            if not (ref.startswith("!") and ref[1:].isdigit()):
                return None, {}
            ref = int(ref[1:])
        return self.nodes.get(ref, (None, {}))

    @staticmethod
    def s(v):
        return v[1:-1] if v and v.startswith('"') else v

    def strip(self, ref):
        """Through typedefs and cv-qualifiers."""
        for _ in range(64):
            kind, d = self.get(ref)
            if kind == "DIDerivedType" and d.get("tag") in ("DW_TAG_typedef", "DW_TAG_const_type",
                                                             "DW_TAG_volatile_type", "DW_TAG_restrict_type"):
                ref = d.get("baseType")
                continue
            return ref, kind, d
        return ref, None, {}

    def pointee_record(self, ref):
        ref, kind, d = self.strip(ref)
        if kind != "DIDerivedType" or d.get("tag") not in ("DW_TAG_pointer_type", "DW_TAG_reference_type"):
            return None
        ref, kind, d = self.strip(d.get("baseType"))
        if kind == "DICompositeType" and d.get("tag") in ("DW_TAG_structure_type", "DW_TAG_class_type",
                                                          "DW_TAG_union_type"):
            return ref
        return None

    def flatten(self, ref, base=0, path="", out=None, depth=0):
        """Leaves [(offset, size, name, kind)] of record `ref`; None when it cannot be laid out
        (forward declaration, virtual base).  kind: scalar | bitfield | pad | opaque."""
        if out is None:
            out = []
        kind, d = self.get(ref)
        if kind != "DICompositeType" or "DIFlagFwdDecl" in d.get("flags", "") or "elements" not in d or depth > 12:
            return None
        ek, elems = self.get(d["elements"])
        if ek != "tuple":
            return None
        for e in elems:
            k, m = self.get(e)
            if k != "DIDerivedType":
                continue
            tag = m.get("tag")
            flags = m.get("flags", "")
            if tag == "DW_TAG_inheritance":
                if "DIFlagVirtual" in flags:
                    return None
                if self.flatten(m.get("baseType"), base + int(m.get("offset", "0")) // 8, path, out, depth + 1) is None:
                    return None
                continue
            if tag != "DW_TAG_member" or "DIFlagStaticMember" in flags:
                continue
            off_bits = int(m.get("offset", "0"))
            name = path + (self.s(m.get("name")) or "<anon>")
            if "DIFlagBitField" in flags:
                out.append((base + off_bits // 8, max(1, (int(m.get("size", "8")) + off_bits % 8 + 7) // 8), name, "bitfield"))
                continue
            if self.member(m.get("baseType"), base + off_bits // 8, name, out, depth) is None:
                return None
        return out

    def member(self, tref, off, name, out, depth):
        tref, k, t = self.strip(tref)
        tag = t.get("tag")
        size = int(t.get("size", "0")) // 8
        if k == "DIBasicType" or (k == "DIDerivedType" and tag in ("DW_TAG_pointer_type", "DW_TAG_reference_type",
                                                                    "DW_TAG_ptr_to_member_type", "DW_TAG_rvalue_reference_type")):
            out.append((off, size or 4, name, "scalar"))
        elif k == "DICompositeType" and tag == "DW_TAG_enumeration_type":
            out.append((off, size or 4, name, "scalar"))
        elif k == "DICompositeType" and tag in ("DW_TAG_structure_type", "DW_TAG_class_type", "DW_TAG_union_type"):
            if size == 0 and "elements" in t:
                return out                                    # empty record
            sub = self.flatten(tref, off, name + ".", [], depth + 1)
            if sub is None:
                out.append((off, size, name, "opaque"))
            else:
                out.extend(sub)
        elif k == "DICompositeType" and tag == "DW_TAG_array_type":
            eref, ek, et = self.strip(t.get("baseType"))
            esize = int(et.get("size", "0")) // 8
            if size == 0 or esize == 0:
                out.append((off, max(size, 1 << 20), name, "opaque"))     # flexible / unknown
                return out
            count = size // esize
            scalar = ek == "DIBasicType" or (ek == "DIDerivedType" and et.get("tag") != "DW_TAG_member") or \
                et.get("tag") == "DW_TAG_enumeration_type"
            base_name = name.rsplit(".", 1)[-1]
            if scalar and esize == 1 and count >= 2 and re.match(r"(?i)_*(pad|unk|gap|fill|reserved|dummy|x[0-9a-f]+$|_)", base_name):
                out.append((off, size, name, "pad"))
            elif scalar:
                if count > 4096:
                    out.append((off, size, name, "opaque"))
                else:
                    for x in range(count):
                        out.append((off + x * esize, esize, f"{name}[{x}]", "scalar"))
            else:
                one = []
                if self.member(eref, 0, "", one, depth + 1) is None or count * max(len(one), 1) > 8192:
                    out.append((off, size, name, "opaque"))
                else:
                    for x in range(count):
                        for (o, s, nm, kd) in one:
                            out.append((off + x * esize + o, s, f"{name}[{x}]{'.' if nm and not nm.startswith('[') else ''}{nm}", kd))
        elif k == "DICompositeType" and tag == "DW_TAG_vector_type" if False else False:
            pass
        else:
            out.append((off, size, name, "opaque" if size else "scalar"))
        return out

    def record_info(self, ref):
        kind, d = self.get(ref)
        return self.s(d.get("name")) or "<anon>", int(d.get("size", "0")) // 8


def parse_layout_dump(text):
    """-fdump-record-layouts: record name -> (sizeof, {top-level field name: offset})."""
    recs = {}
    for block in text.split("*** Dumping AST Record Layout")[1:]:
        block = block.split("*** Dumping", 1)[0]
        lines = block.strip("\n").splitlines()
        if not lines:
            continue
        m = re.match(r"\s*0 \| (?:struct|class|union) (.+?)\s*$", lines[0])
        sz = re.search(r"\[sizeof=(\d+)", block)
        if not m or not sz:
            continue
        fields = {}
        for ln in lines[1:]:
            f = re.match(r"\s*(\d+)(:\S+)? \|   (\S.*?)\s*$", ln)
            if f and not f.group(3).endswith(")") and " " in f.group(3):
                fields.setdefault(f.group(3).rsplit(" ", 1)[1], int(f.group(1)))
        recs[m.group(1)] = (int(sz.group(1)), fields)
    return recs


VAL = r'%(?:[\w.$-]+|"[^"]+")'


class CFunc:
    def __init__(self):
        self.symbol = self.name = self.linkage = None
        self.params = []         # dict(ir, type, name, di_type, record, int_index)
        self.nint = 0
        self.acc = []            # dict(k (int index), off, w (0 = block), kind, len)
        self.indexed = set()
        self.passed = defaultdict(int)
        self.file = None
        self.mapping_stopped = None


def parse_functions(ir, di):
    """Every `define` of the module with its tracked accesses."""
    funcs = []
    lines = ir.splitlines()
    x = 0
    while x < len(lines):
        ln = lines[x]
        x += 1
        if not ln.startswith("define "):
            continue
        m = re.match(r'define (.*?)@("(?:[^"\\]|\\.)*"|[\w.$?@]+)\((.*)\)([^()]*)\{\s*$', ln)
        if not m:
            continue
        f = CFunc()
        f.linkage = m.group(1)
        sym = m.group(2).strip('"')
        f.symbol = sym[4:] if sym.startswith("\\01_") else sym[3:] if sym.startswith("\\01") else sym
        dbg = re.search(r"!dbg !(\d+)", m.group(4))
        sp = int(dbg.group(1)) if dbg else None
        spk, spd = di.get(sp)
        f.name = DI.s(spd.get("name")) or f.symbol
        fk, fd = di.get(spd.get("file"))
        f.file = DI.s(fd.get("filename")) if fd else None
        # DI arguments of this subprogram
        args = {}
        if sp is not None:
            for nid, (k, d) in di.nodes.items():
                if k == "DILocalVariable" and "arg" in d and d.get("scope") == f"!{sp}":
                    args[int(d["arg"])] = d
        val = {}                 # ssa name -> (int_index, addend)
        nint = 0
        stopped = None
        irparams = [p for p in split_top(m.group(3)) if p != "..."]
        src_index = 0
        for p in irparams:
            toks = p.split()
            pname = toks[-1] if toks and toks[-1].startswith("%") else None
            # type = leading tokens up to the first attribute
            ptype = p
            for t in ("ptr", "float", "double", "i1", "i8", "i16", "i32", "i64", "i128"):
                if p == t or p.startswith(t + " "):
                    ptype = t
                    break
            is_sret = " sret(" in p
            agg = any(a in p for a in (" byval(", " inalloca(", " preallocated(")) or ptype == p and ptype not in SCALAR
            d = None
            if not is_sret:
                src_index += 1
                d = args.get(src_index)
            entry = dict(ir=pname, type=ptype, name=DI.s(d.get("name")) if d else ("<sret>" if is_sret else f"arg{src_index - 1}"),
                         record=di.pointee_record(d.get("type")) if d else None, int_index=None)
            if stopped is None:
                if agg or ptype in ("double", "i128"):
                    stopped = entry["name"]
                elif ptype == "float":
                    pass
                else:
                    if nint < 8:
                        entry["int_index"] = nint
                        if pname:
                            val[pname] = (nint, 0)
                    nint += 1
            f.params.append(entry)
        if len(args) != src_index:
            for e in f.params:                       # DI and IR disagree: no type information
                e["record"] = None
        f.nint = min(nint, 8)
        f.mapping_stopped = stopped
        # body
        while x < len(lines) and lines[x] != "}":
            s = lines[x].strip()
            x += 1
            if not s or s.startswith(("#dbg", ";")) or s.endswith(":") and not s.startswith(("%", "store", "call", "tail")):
                continue
            g = re.match(rf"({VAL}) = getelementptr (?:inbounds |nuw |nusw |nsw )*([^,]+), ptr ({VAL})((?:, i(?:32|64) [^,]+)*)", s)
            if g:
                b = val.get(g.group(3))
                if b:
                    idx = [t.split()[-1] for t in split_top(g.group(4)) if t]
                    es = ir_sizeof(g.group(2))
                    if all(re.match(r"-?\d+$", t) for t in idx) and es and len(idx) == 1:
                        val[g.group(1)] = (b[0], b[1] + int(idx[0]) * es)
                    elif all(re.match(r"-?\d+$", t) for t in idx) and all(int(t) == 0 for t in idx):
                        val[g.group(1)] = b
                    else:
                        f.indexed.add(b[0])
                continue
            g = re.match(rf"({VAL}) = load (?:volatile )?([^,]+), ptr ({VAL})", s)
            if g:
                b = val.get(g.group(3))
                if b:
                    w = ir_sizeof(g.group(2))
                    f.acc.append(dict(k=b[0], off=b[1], w=w or 0, kind="load", len=w or 0))
                continue
            g = re.match(rf"store (?:volatile )?(.*), ptr ({VAL})(?:,|$)", s)
            if g:
                b = val.get(g.group(2))
                tv = g.group(1).rsplit(" ", 1)
                if b:
                    w = ir_sizeof(tv[0]) if len(tv) == 2 else None
                    f.acc.append(dict(k=b[0], off=b[1], w=w or 0, kind="store", len=w or 0))
                continue
            g = re.match(rf"({VAL}) = (?:ptrtoint|inttoptr|bitcast|freeze) (?:ptr|i32) ({VAL})(?: to (?:i32|ptr))?\s*(?:,|$)", s)
            if g:
                if g.group(2) in val:
                    val[g.group(1)] = val[g.group(2)]
                continue
            g = re.match(rf"({VAL}) = (add|sub) (?:nuw |nsw )*i32 ({VAL}), (-?\d+)\s*(?:,|$)", s)
            if g:
                b = val.get(g.group(3))
                if b:
                    c = int(g.group(4))
                    val[g.group(1)] = (b[0], b[1] + (c if g.group(2) == "add" else -c))
                continue
            g = re.search(r"call .*@llvm\.(memcpy|memmove|memset)[\w.]*\((.*)\)", s)
            if g:
                a = split_top(g.group(2))
                ln_ = re.match(r"i(?:32|64) (\d+)$", a[2]) if len(a) > 2 else None
                for which, arg in enumerate(a[:2]):
                    t = arg.split()
                    if t and t[0] == "ptr" and t[-1] in val:
                        b = val[t[-1]]
                        kind = "store" if which == 0 else "load"
                        if ln_:
                            f.acc.append(dict(k=b[0], off=b[1], w=0, kind=kind, len=int(ln_.group(1))))
                        else:
                            f.indexed.add(b[0])
                continue
            used = [v for v in re.findall(VAL, s.split(" = ", 1)[-1]) if v in val]
            if used:
                if re.search(r"\b(call|invoke)\b", s):
                    for v in used:
                        f.passed[val[v][0]] += 1
                elif re.search(r"= (phi|select|add|sub|getelementptr|or|and|xor|mul|shl) ", s):
                    for v in used:
                        f.indexed.add(val[v][0])
        funcs.append(f)
    return funcs


# ----------------------------------------------------------------------------------------------
# name -> PS2 address
# ----------------------------------------------------------------------------------------------
_symaddr = None


def symbol_addrs():
    global _symaddr
    if _symaddr is None:
        _symaddr = {}
        if SYMS.exists():
            for m in re.finditer(r"^(\S+) = 0x([0-9A-Fa-f]+); // type:func", SYMS.read_text(errors="replace"), re.M):
                _symaddr[m.group(1)] = int(m.group(2), 16)
    return _symaddr


def address_of(f):
    for n in (f.symbol, f.name):
        if not n:
            continue
        m = re.match(r"_?func_([0-9A-Fa-f]{8})$", n)
        if m:
            return int(m.group(1), 16)
        if n in symbol_addrs():
            return symbol_addrs()[n]
        if n.startswith("_") and n[1:] in symbol_addrs():
            return symbol_addrs()[n[1:]]
    m = re.match(r"_?_Z(\d+)", f.symbol or "")
    if m:                                       # _Z<len><name>...: a free C++ function
        ln = int(m.group(1))
        n = f.symbol[m.end():m.end() + ln]
        g = re.match(r"func_([0-9A-Fa-f]{8})$", n)
        if g:
            return int(g.group(1), 16)
        return symbol_addrs().get(n)
    return None


# ----------------------------------------------------------------------------------------------
# comparison
# ----------------------------------------------------------------------------------------------
def classify(leaves, size, off, w):
    """How an access [off, off+w) sits in a flattened record."""
    if off < 0:
        return "NEG", None
    if size and off >= size:
        return "BEYOND", None
    best = None
    rank = {"OK": 0, "UNDECLARED": 1, "BITFIELD": 1, "SPAN": 2, "WIDTH": 3, "INSIDE": 4}
    starts = {}
    for lf in leaves:
        starts.setdefault(lf[0], []).append(lf)
    for (o, s, name, kind) in leaves:
        if not (o <= off < o + s):
            continue
        if kind in ("pad", "opaque"):
            r = "UNDECLARED"
        elif kind == "bitfield":
            r = "BITFIELD"
        elif o == off and s == w:
            r = "OK"
        elif o == off and w > s:
            # does the access cover whole adjacent fields exactly?
            end, cur, ok = off + w, off, True
            while cur < end and ok:
                nxt = [l for l in starts.get(cur, []) if l[3] in ("scalar", "pad", "bitfield") and cur + l[1] <= end]
                if not nxt:
                    ok = False
                else:
                    cur += max(l[1] for l in nxt)
            r = "SPAN" if ok and cur == end else "WIDTH"
        elif o == off:
            r = "WIDTH"
        else:
            r = "INSIDE"
        if best is None or rank[r] < rank[best[0]]:
            best = (r, (o, s, name, kind))
    return best if best else ("HOLE", None)


def compare(f, addr, di, layouts):
    """-> dict for one function."""
    res, ins = analyse_asm(addr, f.nint)
    out = dict(name=f.name, addr=addr, mismatches=[], info=[], errors=[], jumptable=res.jumptable,
               asm_accesses=len(res.acc), c_accesses=len(f.acc), ninstr=res.ninstr, params=[])
    pname = {p["int_index"]: p["name"] for p in f.params if p["int_index"] is not None}
    recs = {}
    for p in f.params:
        k = p["int_index"]
        if k is None:
            continue
        desc = dict(index=k, name=p["name"], record=None)
        if p["record"] is not None:
            rname, rsize = di.record_info(p["record"])
            leaves = di.flatten(p["record"])
            if leaves is not None:
                recs[k] = (rname, rsize, leaves)
                desc["record"] = f"{rname} (sizeof 0x{rsize:X}, {len(leaves)} leaves)"
                dump = layouts.get(rname)
                if dump:
                    if dump[0] != rsize:
                        out["errors"].append(f"LAYOUT-XCHECK {rname}: sizeof {dump[0]} (record layout) vs {rsize} (debug info)")
                    top = {n: o for (o, s, n, kd) in leaves if "." not in n and "[" not in n}
                    for n, o in dump[1].items():
                        if n in top and top[n] != o:
                            out["errors"].append(f"LAYOUT-XCHECK {rname}.{n}: offset {o} (record layout) vs {top[n]} (debug info)")
                    desc["xcheck"] = True
        out["params"].append(desc)
    asm_by = defaultdict(list)
    for a in res.acc.values():
        asm_by[(a["k"], a["off"])].append(a)
    c_by = defaultdict(list)
    for c in f.acc:
        c_by[(c["k"], c["off"])].append(c)

    def reg(k):
        return f"a{k}" if k < 4 else f"t{k - 4}(a{k})"

    def where(k, off):
        return f"{pname.get(k, '?')}[{reg(k)}]{'+' if off >= 0 else '-'}0x{abs(off):X}"

    def asm_desc(lst):
        return ", ".join(sorted({f"{a['name']}@{a['pc']:08X}" for a in lst})[:4])

    seen = set()
    for (k, off), lst in sorted(asm_by.items()):
        wa = {a["w"] for a in lst if a["w"]}
        cw = {c["w"] for c in c_by.get((k, off), []) if c["w"]}
        cblock = any(c["w"] == 0 for c in c_by.get((k, off), []))
        if not wa:
            continue
        copy = all(a["copy"] for a in lst if a["w"])
        rec = recs.get(k)
        cls = classify(rec[2], rec[1], off, max(wa)) if rec else (None, None)
        if cw:
            if wa & cw:
                continue                                   # original and C agree
            if cls[0] == "BITFIELD":
                continue
            if copy and max(wa) > max(cw):
                out["info"].append(f"COPY   {where(k, off)}: asm copies {max(wa)} bytes ({asm_desc(lst)}), C accesses {sorted(cw)}")
                continue
            hazard = " [64-bit hazard: asm wider than C]" if max(wa) > max(cw) else ""
            out["mismatches"].append(dict(cls="WIDTH-C", k=k, off=off, text=(
                f"WIDTH-C     {where(k, off)}: asm width {sorted(wa)} ({asm_desc(lst)}) vs C width {sorted(cw)}{hazard}")))
            continue
        if cblock or not rec:
            continue
        c, lf = cls
        if c in ("OK", "BITFIELD", "NEG"):
            continue
        fld = f"{rec[0]}.{lf[2]} (+0x{lf[0]:X}, {lf[1]} bytes)" if lf else rec[0]
        if c == "UNDECLARED":
            out["info"].append(f"UNDECLARED {where(k, off)}: asm {asm_desc(lst)} inside {fld}")
        elif c == "SPAN" or copy:
            out["info"].append(f"{'COPY' if copy else 'SPAN':6} {where(k, off)}: asm {max(wa)} bytes ({asm_desc(lst)}) over {fld}")
        elif c == "WIDTH":
            hazard = " [64-bit hazard: asm wider than field]" if max(wa) > lf[1] else ""
            out["mismatches"].append(dict(cls="WIDTH-DECL", k=k, off=off, text=(
                f"WIDTH-DECL  {where(k, off)}: asm width {sorted(wa)} ({asm_desc(lst)}) vs field {fld}{hazard}")))
        else:
            out["mismatches"].append(dict(cls="ASM-NOFIELD", k=k, off=off, text=(
                f"ASM-NOFIELD {where(k, off)}: asm {asm_desc(lst)} width {sorted(wa)}: {c} "
                f"{'in ' + fld if lf else 'of ' + rec[0] + f' (sizeof 0x{rec[1]:X})'}")))
    # C accesses the original never makes
    cover = defaultdict(list)
    for a in res.acc.values():
        cover[a["k"]].append((a["off"], a["off"] + (a["w"] or 8)))
    for (k, off), lst in sorted(c_by.items()):
        if k in res.indexed or (k, off) in seen:
            continue
        ln = max(c["len"] for c in lst)
        if ln == 0 or all(c["w"] == 0 for c in lst):
            continue
        if any(s < off + ln and off < e for (s, e) in cover[k]):
            continue
        if (k, off) in res.taken:
            out["info"].append(f"ADDR-TAKEN {where(k, off)}: C accesses it; the original computes its address only")
            continue
        if any(s < off + ln and off < s + w for (s, w) in res.untracked):
            out["info"].append(f"JT-UNTRACKED {where(k, off)}: C accesses it; the jump-table function touches that "
                               f"offset through a register the tool does not track")
            continue
        rec = recs.get(k)
        lf = classify(rec[2], rec[1], off, ln)[1] if rec else None
        fld = f" = {rec[0]}.{lf[2]}" if lf else ""
        note = "" if cover[k] else " (asm makes no tracked access through this parameter)"
        out["mismatches"].append(dict(cls="C-ONLY", k=k, off=off, text=(
            f"C-ONLY      {where(k, off)}{fld}: C {'/'.join(sorted({c['kind'] for c in lst}))} width "
            f"{sorted({c['w'] for c in lst if c['w']})}, asm never touches it{note}")))
    return out


# ----------------------------------------------------------------------------------------------
# driver
# ----------------------------------------------------------------------------------------------
def source_for(rel):
    rel = Path(rel)
    for base in (SRC, OVERRIDE):
        if (base / rel).is_file():
            return base / rel
    return None


def check_source(src, tmpdir, want=None):
    """All address-resolvable functions the source itself defines (or only names/addresses in
    `want`).  -> (results, skipped reason or None)."""
    ir, layout_text, err = compile_ir(src, tmpdir)
    if ir is None:
        return [], f"compile failed: {err}"
    di = DI(ir)
    layouts = parse_layout_dump(layout_text or "")
    results = []
    stem = src.name.lower()
    for f in parse_functions(ir, di):
        addr = address_of(f)
        if addr is None:
            continue
        if want is not None:
            if not ({f.name, f.symbol, f"{addr:08X}"} & want):
                continue
        elif f.file and Path(f.file.replace("\\", "/")).name.lower() != stem:
            continue                                   # an inline function from a header
        if addr + 8 > len(ram()):
            continue
        try:
            r = compare(f, addr, di, layouts)
        except Exception as e:                         # report, never hide
            r = dict(name=f.name, addr=addr, mismatches=[], info=[], errors=[f"TOOL-ERROR {type(e).__name__}: {e}"],
                     params=[], asm_accesses=0, c_accesses=0, jumptable=False, ninstr=0)
        try:
            r["source"] = src.relative_to(ROOT).as_posix()
        except ValueError:
            r["source"] = src.as_posix()
        if f.mapping_stopped:
            r["info"].append(f"NOTE   parameter mapping stops at '{f.mapping_stopped}' (double/aggregate/vector by value)")
        results.append(r)
    return results, None


_index = None


def find_source_by_name(name):
    """A function name -> source path: build/game/src/**/<name>.c|cpp (then overrides)."""
    global _index
    if _index is None:
        _index = {}
        for base in (OVERRIDE, SRC):                   # SRC last: it wins
            for dp, _, fns in os.walk(base):
                for fn in fns:
                    if fn.endswith((".c", ".cpp")):
                        _index[fn.rsplit(".", 1)[0]] = Path(dp) / fn
    return _index.get(name)


def resolve_item(item):
    """name | address | path -> (source path, want-set or None)."""
    item = item.strip()
    p = Path(item)
    if p.suffix in (".c", ".cpp"):
        for cand in (p, ROOT / p, SRC / p, OVERRIDE / p):
            if cand.is_file():
                rel = None
                for base in (SRC, OVERRIDE):
                    try:
                        rel = cand.resolve().relative_to(base)
                    except ValueError:
                        pass
                return (source_for(rel) if rel else cand.resolve()), None
        return None, None
    if re.match(r"(0x)?[0-9A-Fa-f]{6,8}$", item):
        addr = int(item, 16)
        names = [f"func_{addr:08X}"] + [n for n, a in symbol_addrs().items() if a == addr]
        for n in names:
            s = find_source_by_name(n)
            if s:
                return s, {f"{addr:08X}"}
        return None, None
    s = find_source_by_name(item)
    return (s, {item}) if s else (None, None)


def print_result(r, verbose):
    tags = []
    if r.get("jumptable"):
        tags.append("jumptable")
    head = f"{r['addr']:08X} {r['name']}  [{r['source']}]  asm:{r['asm_accesses']} C:{r['c_accesses']}" + \
           (f"  ({', '.join(tags)})" if tags else "")
    lines = [m["text"] for m in r["mismatches"]] + r["errors"]
    if verbose:
        lines += r["info"]
        for p in r["params"]:
            if p["record"]:
                lines.append(f"PARAM  a{p['index']} {p['name']}: {p['record']}")
    if lines or verbose:
        print(head)
        for ln in lines:
            print("    " + ln)


def run(items, jobs, verbose, json_out, quiet_ok=False):
    """items: [(source, want)].  -> (results, skipped)."""
    results, skipped = [], []
    port_build(), ram(), symbol_addrs()              # load shared state before the worker threads
    with tempfile.TemporaryDirectory(prefix="gt4_structoff_") as tmp:
        with ThreadPoolExecutor(jobs) as pool:
            for (src, want), (res, err) in zip(items, pool.map(lambda it: check_source(it[0], tmp, it[1]), items)):
                if err:
                    skipped.append((src.relative_to(ROOT).as_posix(), err))
                elif not res:
                    skipped.append((src.relative_to(ROOT).as_posix(), "no function with a known PS2 address"))
                results.extend(res)
    results.sort(key=lambda r: r["addr"])
    for r in results:
        print_result(r, verbose)
    by = defaultdict(int)
    for r in results:
        for m in r["mismatches"]:
            by[m["cls"]] += 1
    errs = sum(len(r["errors"]) for r in results)
    info = defaultdict(int)
    for r in results:
        for ln in r["info"]:
            info[ln.split()[0]] += 1
    xchecked = sum(1 for r in results for p in r["params"] if p.get("xcheck"))
    print("-" * 78)
    print(f"sources: {len(items)}  functions checked: {len(results)}  skipped sources: {len(skipped)}")
    print(f"functions with asm-tracked accesses: {sum(1 for r in results if r['asm_accesses'])}  "
          f"with C-tracked accesses: {sum(1 for r in results if r['c_accesses'])}  "
          f"clean: {sum(1 for r in results if not r['mismatches'] and not r['errors'])}")
    print(f"asm accesses tracked: {sum(r['asm_accesses'] for r in results)}  C accesses tracked: {sum(r['c_accesses'] for r in results)}  "
          f"parameter records cross-checked against -fdump-record-layouts: {xchecked}")
    print("mismatches: " + (", ".join(f"{k}={v}" for k, v in sorted(by.items())) or "none") +
          f"  (total {sum(by.values())} in {sum(1 for r in results if r['mismatches'])} functions)")
    print("informational: " + (", ".join(f"{k}={v}" for k, v in sorted(info.items())) or "none"))
    print(f"tool errors: {errs}")
    if skipped and verbose:
        for s, e in skipped:
            print(f"  skipped {s}: {e}")
    elif skipped:
        reasons = defaultdict(int)
        for s, e in skipped:
            reasons[e.split(":")[0]] += 1
        print("skipped: " + ", ".join(f"{k}={v}" for k, v in sorted(reasons.items())))
    if json_out:
        Path(json_out).write_text(json.dumps(dict(results=results, skipped=skipped), indent=1))
    return results, skipped, errs


# Known-good functions: decomp sources that already link and run in the port (boot/menus), with
# struct-typed parameters.  The selftest requires the exact asm access set of the first one and
# zero mismatches and zero tool errors on all of them.
KNOWN_GOOD = [
    "hArray__setElement",
    "func_00104B68", "func_00105C48", "func_00109080", "func_00145B20", "func_001CC098",
    "func_001FD6E0", "func_001C85E0", "func_00272880", "hObject__structor_1", "RacePS2Base__initialize",
]


def selftest(jobs):
    ok = True

    def check(cond, what):
        nonlocal ok
        print(("  ok   " if cond else "  FAIL ") + what)
        ok &= bool(cond)

    print("unit checks")
    res, ins = analyse_asm(0x002EFB58, 3)              # hArray__setElement(hArray *, u32, s32 *)
    got = sorted((a["k"], a["off"], a["w"], a["kind"]) for a in res.acc.values())
    check(got == [(0, 0x14, 4, "load"), (2, 0, 4, "load")], f"asm provenance of 002EFB58: {got}")
    check(len(ins) == 37, f"extent of 002EFB58: {len(ins)} instructions")
    leaves = [(0, 4, "a", "scalar"), (4, 4, "b", "scalar"), (8, 8, "pad8", "pad"), (16, 8, "q", "scalar")]
    check(classify(leaves, 24, 0, 4)[0] == "OK", "classify: exact field")
    check(classify(leaves, 24, 0, 8)[0] == "SPAN", "classify: 8-byte access over two 4-byte fields")
    check(classify(leaves, 24, 16, 4)[0] == "WIDTH", "classify: 4-byte access to an 8-byte field")
    check(classify(leaves, 24, 2, 2)[0] == "INSIDE", "classify: inside a field")
    check(classify(leaves, 24, 10, 4)[0] == "UNDECLARED", "classify: pad array")
    check(classify(leaves, 24, 24, 4)[0] == "BEYOND", "classify: past sizeof")
    print("known-good functions")
    items = []
    for n in KNOWN_GOOD:
        s, want = resolve_item(n)
        check(s is not None, f"source of {n}")
        if s:
            items.append((s, want))
    results, skipped, errs = run(items, jobs, True, None)
    check(len(results) == len(KNOWN_GOOD), f"{len(results)}/{len(KNOWN_GOOD)} known-good functions analysed")
    check(not skipped, "no source skipped")
    check(errs == 0, "no tool errors / layout cross-check failures")
    bad = [r["name"] for r in results if r["mismatches"]]
    check(not bad, f"no mismatches in known-good set {bad if bad else ''}")
    check(all(r["asm_accesses"] and r["c_accesses"] for r in results), "every known-good function has asm and C accesses")
    print("mutation checks (a deliberately broken copy of func_00104B68 must be caught)")
    orig = SRC / "startup/unit_00101400/func_00104B68.cpp"
    text = orig.read_text(errors="replace")
    muts = [("char pad0[0x30];", "char pad0[0x34];", "C-ONLY", "fields moved by 4"),
            ("s32 f48;", "long long f48;", "WIDTH-C", "4-byte field widened to 8")]
    with tempfile.TemporaryDirectory() as td:
        for old, new, want_cls, what in muts:
            if old not in text:
                check(False, f"mutation anchor '{old}' present in {orig.name}")
                continue
            mp = Path(td) / orig.name
            mp.write_text(text.replace(old, new, 1))
            rs, why = check_source(mp, td)
            got = {m["cls"] for r in rs for m in r["mismatches"]}
            check(want_cls in got, f"mutation '{what}' reported as {want_cls} (got {sorted(got)}{'; ' + why if why else ''})")
    print("SELFTEST " + ("PASSED" if ok else "FAILED"))
    return 0 if ok else 2


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("items", nargs="*", help="function name, PS2 address (hex) or source path")
    ap.add_argument("--list", help="file with one name/address/path per line (# comments)")
    ap.add_argument("--all-overrides", action="store_true", help="every .c/.cpp under src/game/override")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1))
    ap.add_argument("--json", help="write full results here")
    ap.add_argument("-v", "--verbose", action="store_true", help="also print informational lines and clean functions")
    ap.add_argument("--strict", action="store_true", help="exit 1 when any mismatch is reported")
    a = ap.parse_args()
    if not RAM.exists():
        sys.exit(f"{RAM} missing (tools/core_dump.py)")
    if a.selftest:
        sys.exit(selftest(a.jobs))
    items, unresolved = [], []
    todo = list(a.items)
    if a.list:
        todo += [ln.split("#")[0].strip() for ln in Path(a.list).read_text().splitlines() if ln.split("#")[0].strip()]
    for it in todo:
        s, want = resolve_item(it)
        if s is None:
            unresolved.append(it)
        else:
            items.append((s, want))
    if a.all_overrides:
        for p in sorted(OVERRIDE.rglob("*")):
            if p.suffix in (".c", ".cpp"):
                items.append((source_for(p.relative_to(OVERRIDE)), None))
    for u in unresolved:
        print(f"unresolved: {u}")
    if not items:
        ap.print_usage()
        sys.exit(2)
    results, skipped, errs = run(items, a.jobs, a.verbose, a.json)
    if unresolved or errs:
        sys.exit(2)
    sys.exit(1 if a.strict and any(r["mismatches"] for r in results) else 0)


if __name__ == "__main__":
    main()
