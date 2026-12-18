#!/usr/bin/env python3
"""Compile the imported game sources (build/game/src, from tools/port_import.py) for x86-32 and
triage the failures.

Every source compiles on its own with clang (target i686-w64-windows-gnu: GCC struct and bitfield
layout and Itanium C++ names like ee-gcc's, COFF objects that lld-link combines with the MSVC-ABI
host code). Results go to build/game/triage.json and a summary to build/game/triage.md: per file
ok or the first error, bucketed into categories, so the work can be picked off a class at a time.

Usage: py -3 tools/port_build.py [--jobs N] [--only SUBSTRING] [--force]
"""
import functools
import argparse
import json
import os
import re
import subprocess
import sys
import time
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))  # ee_float

ROOT = Path(__file__).resolve().parent.parent
GAME = ROOT / "build" / "game"
SRC = GAME / "src"
OBJ = GAME / "obj"
INC = GAME / "include"
import host_toolchain  # noqa: E402
CLANG = host_toolchain.llvm("clang")

COMMON = [
    # i686-pc-windows-itanium: COFF objects, Itanium C++ names, GCC struct and bitfield layout with
    # 8-byte long long (like the EE); cdecl member functions (MinGW makes them thiscall, which breaks
    # calls between the decomp's C and C++ halves, which call each other by asm names) and no
    # callee-popped struct-return pointer (Cygwin pops it, which breaks the many callers that declare
    # such a function as taking the buffer as a plain first argument). MinGW also lays out
    # bitfields the MSVC way, which the EE's structs do not.
    "--target=i686-pc-windows-itanium", "-c", "-O2", "-g0", "-w",
    "-nostdlibinc",                 # no host libc: the game's own shim headers stand in
    "-fno-strict-aliasing",         # m2c output type-puns freely
    "-fwrapv",                      # MIPS integer arithmetic wraps
    "-fno-exceptions", "-fno-rtti", # the game's own RTTI/EH tables are data, not the compiler's
    "-ffunction-sections", "-fdata-sections",
    # (no -fno-auto-import: windows-itanium has no MinGW auto-import, so no .refptr indirection)
    "-Xclang", "-fwchar-type=int", "-Xclang", "-fsigned-wchar",  # EE wchar_t is a 4-byte int (MinGW's is 2)
    # libc functions the game needs with EE semantics, kept apart from the host C runtime's
    # (src/game/runtime/rt.c): wcslen over 4-byte wchar_t.
    "-Dwcslen=gt4rt_wcslen", "-Dsqrtf=gt4rt_sqrtf",
    # The game also carries its own libc (malloc/free over its heap, file I/O on the PS2 kernel):
    # renamed so they never replace the host C runtime's under /FORCE:MULTIPLE (tools/port_link.py
    # refuses a clash).
    *[f"-D{n}=gt4libc_{n}" for n in ("malloc", "free", "calloc", "realloc", "abort", "fclose", "fflush", "fseek", "fwrite",
                                     "fread", "fopen", "memcpy", "memmove", "memset", "strlen", "close", "putc", "__mb_cur_max")],
    "-fno-builtin-wcslen", "-fno-math-errno", "-fno-strict-return", "-fwrapv", "-fno-delete-null-pointer-checks",  # m2c/C++ functions that fall off the end return whatever is in eax, as on the EE
     # clang would otherwise emit calls to the CRT names (wide-strlen loops, __builtin_sqrtf)
    "-msse2", "-mfpmath=sse",       # IEEE single precision in registers, no x87 excess precision
    "-include", str(INC / "gt4port_prelude.h"),
    f"-I{INC}", f"-I{INC / 'stl'}", f"-I{INC / 'shim'}",  # merged tree (tools/port_import.py)
]
# GT4_STACK_PROTECTOR=1 (with --force): canaries on every frame with an array, so a decomp
# function that overruns a local (a stack object drafted smaller than the callee writes) reports
# itself through __stack_chk_fail (src/game/runtime/stack_check.c) instead of returning to garbage
if os.environ.get("GT4_STACK_PROTECTOR") == "1":
    COMMON.append("-fstack-protector-strong")
C_FLAGS = ["-x", "c", "-std=gnu89", "-Wno-error=implicit-function-declaration", "-Wno-error=implicit-int",
           "-Wno-error=int-conversion", "-Wno-error=incompatible-pointer-types", "-Wno-error=return-type"]
CXX_FLAGS = ["-x", "c++", "-std=gnu++14", "-fno-threadsafe-statics", "-Wno-error=register",
             "-Wno-error=c++11-narrowing", "-Wno-error=address-of-temporary", "-fno-delayed-template-parsing"]

CATEGORIES = [
    ("mips-asm", r"invalid instruction mnemonic|unknown use of instruction mnemonic|invalid operand for instruction|unknown token in expression|unexpected token|invalid register|couldn't allocate output register|impossible constraint|invalid output constraint|invalid input constraint|unsupported inline asm"),
    ("mode-TI", r"unable to emulate|mode\(TI\)|machine mode|mode attribute"),
    ("missing-header", r"file not found"),
    ("redefinition", r"redefinition of|conflicting types|redeclared|different language linkage|functions that differ only in their return type"),
    ("narrowing", r"cannot be narrowed|non-constant-expression cannot"),
    ("int-pointer", r"cast from pointer to smaller type|cannot initialize .* with an rvalue of type|incompatible (integer|pointer) to|reinterpret_cast from"),
    ("template", r"template|typename"),
    ("goto-init", r"jump bypasses|cannot jump from"),
    ("gnu-ext", r"__builtin|statement expression|zero size array|flexible array"),
    ("undeclared", r"use of undeclared identifier|unknown type name|no member named|no matching function|incomplete type"),
    ("access", r"is a private member|is a protected member|inaccessible"),
    ("other", r"."),
]
CATEGORY_RE = [(name, re.compile(pat)) for name, pat in CATEGORIES]


def first_error(stderr):
    for line in stderr.splitlines():
        if ": error:" in line or ": fatal error:" in line:
            return line.split("error:", 1)[1].strip()
    return stderr.strip().splitlines()[-1] if stderr.strip() else "unknown failure"


def categorize(message):
    for name, rx in CATEGORY_RE:
        if rx.search(message):
            return name
    return "other"


# The 64-bit build (docs/X64.md): GT4_ARCH=x86 makes the 32-bit one. Objects of the two can't be mixed.
X64 = os.environ.get("GT4_ARCH", "x64") == "x64"
sys.path.insert(0, str(Path(__file__).resolve().parent))
import x64_obj  # noqa: E402
import x64_slots  # noqa: E402
import x64_varargs  # noqa: E402

VARIADIC = GAME / "variadic.json"
NAMED = {}


def to_x64(text):
    """The game's i686 IR -> x32 IR, variable arguments packed, the others as 4-byte slots."""
    text = x64_varargs.apply(text, x64_varargs.load(VARIADIC), names(), INDIRECT_VA)
    return x64_obj.retarget(x64_slots.apply(text, host_functions()))


@functools.cache
def host_functions():
    import port_link
    return port_link.host_names()


INDIRECT_VA = []  # calls through pointers to a variadic type: left as they are, listed for review


def names():
    if not NAMED:
        import port_link
        NAMED.update(port_link.symbol_addrs())
    return NAMED


def scan_variadic():
    """build/game/variadic.json: the game's functions that read variable arguments (tools/x64_varargs.py)."""
    names()
    sources = [s for d in (SRC, ROOT / "src" / "game" / "runtime") for s in d.rglob("*") if s.suffix in (".c", ".cpp")]
    reads = re.compile(r"va_start|stdarg|__builtin_next_arg|\bva_list\b|\.\.\.\s*\)[^;{]*\{", re.I)

    def scan(src):
        text = src.read_text(errors="replace")
        if not reads.search(text) or "..." not in text:
            return {}
        lang = CXX_FLAGS if src.suffix == ".cpp" else C_FLAGS
        rt = src.parent.name == "runtime" and SRC not in src.parents
        if rt:
            import port_link
            args = port_link.rt_args(src)
        else:
            args = [*COMMON, *lang]
        r = subprocess.run([str(CLANG), *args, "-Xclang", "-disable-llvm-passes", "-S", "-emit-llvm", str(src), "-o", "-"],
                           capture_output=True, text=True, errors="replace")
        return x64_varargs.definitions(r.stdout, NAMED) if r.returncode == 0 else {}
    table = {}
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        for d in pool.map(scan, sources):
            table.update(d)
    VARIADIC.parent.mkdir(parents=True, exist_ok=True)
    VARIADIC.write_text(json.dumps(table, indent=1, sort_keys=True))
    print(f"{len(table)} functions read variable arguments")


# EE-exact float arithmetic (src/game/runtime/ee_float.c): GT4's replays store only inputs and run
# the physics again, so the car code must round like the EE, bit for bit. Sources under these
# prefixes are compiled to LLVM IR and their scalar float add/sub/mul/div, int-to-float and sqrtf
# become calls on raw bits (no a*b+c fusing, no vectorizing, which would merge or reorder them).
# runtime/ too: its vector helpers (func_005F5268 subtracts two, for the car code) ran on the same FPU.
# A ".ee" file beside the object marks it, so changing the list rebuilds just what moved.
EE_FLOAT_DIRS = tuple(x for x in os.environ.get("GT4_EE_FLOAT_DIRS", "race/,engine/,libstream/unit_0057A128/,runtime/").split(",") if x)
# no LLVM passes before the rewrite: -O2 would reorder fmul operands (constants to the right), and
# the EE multiplier is not commutative (the Booth tree recodes ft); the IR is optimised after it
# -frounding-math: clang folds constant float expressions (180.0f * (1.0f / 3.6f)) with IEEE rounding,
# where the PS2's compiler folded them the EE's way (0x4247FFFF, not 50.0f); with it they stay as
# constrained operations, which ee_unconstrain turns back into plain ones for the rewrite
EE_FLAGS = ["-ffp-contract=off", "-fno-vectorize", "-fno-slp-vectorize", "-frounding-math", "-Xclang", "-disable-llvm-passes"]
EE_CONSTRAINED_RE = re.compile(r"^(\s*)(%[-\w.$]+) = (?:tail )?call (\w+) @llvm\.experimental\.constrained\.(\w+)\.([\w.]+)\((.*?)\)(?: #\d+)?(, !.*)?$")
EE_CAST = {"fptosi", "fptoui", "sitofp", "uitofp", "fpext", "fptrunc"}


def ee_unconstrain(text):
    """llvm.experimental.constrained.* (from -frounding-math) back to plain instructions and intrinsics"""
    out = []
    for line in text.splitlines():
        m = EE_CONSTRAINED_RE.match(line)
        if m:
            ind, res, rty, op, types, args, md = m.groups()
            vals = [x.strip() for x in args.split(", ") if not x.strip().startswith("metadata")]
            preds = re.findall(r'metadata !"(\w+)"', args)
            if op in ("fadd", "fsub", "fmul", "fdiv", "frem"):
                ty, a = vals[0].split(" ", 1)
                line = f"{ind}{res} = {op} {ty} {a}, {vals[1].split(' ', 1)[1]}"
            elif op in ("fcmp", "fcmps"):
                ty, a = vals[0].split(" ", 1)
                line = f"{ind}{res} = fcmp {preds[0]} {ty} {a}, {vals[1].split(' ', 1)[1]}"
            elif op in EE_CAST:
                line = f"{ind}{res} = {op} {vals[0]} to {rty}"
            else:
                line = f"{ind}{res} = call {rty} @llvm.{op}.{types}({', '.join(vals)})"
        elif line.startswith("attributes #"):
            line = line.replace(" strictfp", "").replace("{ }", "{ nounwind }")
        elif line.startswith("declare") and "@llvm.experimental.constrained." in line:
            continue
        out.append(line)
    return "\n".join(out) + "\n"


EE_OPS ={"fadd": "gt4_ee_add", "fsub": "gt4_ee_sub", "fmul": "gt4_ee_mul", "fdiv": "gt4_ee_div"}
EE_BIN_RE = re.compile(r"^(\s*)(%[-\w.$]+) = (fadd|fsub|fmul|fdiv)((?: [a-z]+)*) float (.+?), (.+?)(, !.*)?$")
EE_CVT_RE = re.compile(r"^(\s*)(%[-\w.$]+) = sitofp i32 (.+?) to float(, !.*)?$")
EE_TOI_RE = re.compile(r"^(\s*)(%[-\w.$]+) = fptosi float (.+?) to i32(, !.*)?$")
# compares: the EE has no NaN (0x7FFFFFFF, what an overflow saturates to, is a number) and exponent 0
# is zero, so c.lt.s/c.le.s/c.eq.s order every bit pattern; gt4_ee_cmp gives -1/0/1
EE_CMP_RE = re.compile(r"^(\s*)(%[-\w.$]+) = fcmp((?: [a-z]+)*) (oeq|ogt|oge|olt|ole|one|ord|ueq|ugt|uge|ult|ule|une|uno) float (.+?), (.+?)(, !.*)?$")
EE_CMP_PRED = {"oeq": "eq", "ueq": "eq", "one": "ne", "une": "ne", "olt": "slt", "ult": "slt", "ole": "sle",
               "ule": "sle", "ogt": "sgt", "ugt": "sgt", "oge": "sge", "uge": "sge"}
EE_LEFT_RE = re.compile(r"= (fadd|fsub|fmul|fdiv)[^=]*<\d+ x float>|@llvm\.(sqrt|fmuladd|fma)\.v?\d*f32")


def ee_const(tok, known):
    """raw bits of an IR float constant (or of a value folded earlier), else None"""
    import struct
    tok = tok.strip()
    if tok in known:
        return known[tok]
    try:
        if tok.startswith("f0x"):
            return int(tok[3:], 16)
        if tok.startswith("0x") and len(tok) == 18:
            return struct.unpack("<I", struct.pack("<f", struct.unpack("<d", struct.pack("<Q", int(tok[2:], 16)))[0]))[0]
        if tok[:1].isdigit() or tok[:1] in "-+":
            return struct.unpack("<I", struct.pack("<f", float(tok)))[0]
    except (ValueError, OverflowError):
        pass
    return None


def ee_inline_bitcode(target="i686-pc-windows-itanium"):
    """src/game/runtime/ee_float.c's short operations (add, sub, mul, compares, conversions) as LLVM
    bitcode, linked into each EE-exact source (-mlink-builtin-bitcode: only what it calls, made
    internal) so they inline instead of being a call per float operation: most of the game thread's
    time in races. The same integer code either way, so the same bits. div and sqrt stay calls.
    GT4_EE_INLINE=0: plain calls (rebuild with --force). None when off."""
    if os.environ.get("GT4_EE_INLINE") == "0":
        return None
    src = ROOT / "src" / "game" / "runtime" / "ee_float.c"
    bc = GAME / f"ee_inline_{target.split('-')[2]}.bc"
    if not bc.exists() or bc.stat().st_mtime < src.stat().st_mtime:
        bc.parent.mkdir(parents=True, exist_ok=True)
        tmp = bc.with_name(bc.name + f".{os.getpid()}.tmp")
        args = [str(CLANG), f"--target={target}", "-emit-llvm", "-O2", "-g0", "-w", "-fwrapv", "-msse2", "-mfpmath=sse",
                "-DGT4_EE_INLINE_ONLY", "-x", "c", str(src)]
        r = subprocess.run([*args, *(["-S", "-Xclang", "-disable-llvm-passes"] if X64 else ["-c"]), "-o", str(tmp)],
                           capture_output=True, text=True, errors="replace")
        if X64 and r.returncode == 0:
            ll = tmp.with_suffix(".ll")
            ll.write_text(to_x64(tmp.read_text()))
            r = subprocess.run([str(CLANG), f"--target={x64_obj.TRIPLE}", "-c", "-emit-llvm", "-O2", "-w", "-x", "ir", str(ll), "-o", str(tmp)],
                               capture_output=True, text=True, errors="replace")
            ll.unlink()
        if r.returncode:
            sys.exit(f"ee_float.c bitcode: {r.stderr}")
        os.replace(tmp, bc)
    return bc


EE_INLINE_ARGS, EE_INLINE_TIME = [], 0.0  # main() sets them (ee_inline_bitcode)


def ee_inline_args(target="i686-pc-windows-itanium"):
    bc = ee_inline_bitcode(target)
    return ["-Xclang", "-mlink-builtin-bitcode", "-Xclang", str(bc)] if bc else []


EE_INLINE_DEF_RE = re.compile(r"^define linkonce_odr (.*?@(\"[^\"]+\"|[-\w.$]+)\(.*?) comdat(?:\(\$[-\w.$\"]+\))?( .*)?$", re.M)


def ee_internal_inlines(text):
    """Inline functions (members defined in their class, templates) leave the unoptimised IR as
    linkonce_odr comdats, and the link keeps one copy per mangled name for every object. The decomp
    files each declare their own small V, Q or Vec whose members share names but not meaning: the
    2-D V::operator*= of func_0040DA48 scaled the 3-D vectors of func_00420510 too (the z of the
    driver's arm axes stayed unscaled, the arms bent off the wheel), and which copy won changed with
    the link order. Each object keeps its own as an internal function; comdat data (allocator free
    lists, static members) stays shared, and so does a function another comdat member keys on."""
    keyed = set(re.findall(r"^@[-\w.$\"]+ = [^\n]*\bcomdat\(\$([-\w.$\"]+)\)", text, re.M))

    def one(m):
        if m.group(2) in keyed:
            return m.group(0)
        return f"define internal {m.group(1).replace('dso_local ', '', 1)}{m.group(3) or ''}"

    text = EE_INLINE_DEF_RE.sub(one, text)
    used = set(re.findall(r"\bcomdat\(\$([-\w.$\"]+)\)", text))
    for line in text.splitlines():
        if re.search(r" comdat(?![(\w])", line):  # a bare comdat is named after its own global
            m = re.match(r"@(\"[^\"]+\"|[-\w.$]+)", line) if line.startswith("@") else re.search(r"@(\"[^\"]+\"|[-\w.$]+)\(", line)
            if m:
                used.add(m.group(1))
    return re.sub(r"^\$(\"[^\"]+\"|[-\w.$]+) = comdat any\n", lambda m: m.group(0) if m.group(1) in used else "", text, flags=re.M)


def ee_rewrite(text):
    import ee_float  # tools/ee_float.py: constant expressions fold as the PS2's compiler did
    out, n, known = [], 0, {}
    text = ee_unconstrain(text)
    for line in text.splitlines():
        m = EE_BIN_RE.match(line)
        if m:
            ind, res, op, _flags, a, b, md = m.groups()
            n += 1
            ca, cb = ee_const(a, known), ee_const(b, known)
            v = ee_float.fold(op, ca, cb) if ca is not None and cb is not None else None
            if v is not None:
                known[res] = v
                out.append(f"{ind}{res} = bitcast i32 {v - (1 << 32) if v >> 31 else v} to float")
                continue
            # x * 2.0f: the PS2's compiler emits add.s x, x, and the EE multiplier would not give
            # the same bits (func_00360980, func_0035A678)
            if op == "fmul" and (ca == 0x40000000) != (cb == 0x40000000) and (ca is None or cb is None):
                op, a, b = "fadd", *((b, b) if ca == 0x40000000 else (a, a))
            out += [f"{ind}%ee.{n}.a = bitcast float {a} to i32", f"{ind}%ee.{n}.b = bitcast float {b} to i32",
                    f"{ind}%ee.{n}.r = call i32 @{EE_OPS[op]}(i32 %ee.{n}.a, i32 %ee.{n}.b)",
                    f"{ind}{res} = bitcast i32 %ee.{n}.r to float"]
            continue
        m = EE_CVT_RE.match(line)
        if m:
            ind, res, a, md = m.groups()
            n += 1
            out += [f"{ind}%ee.{n}.r = call i32 @gt4_ee_cvtsw(i32 {a})", f"{ind}{res} = bitcast i32 %ee.{n}.r to float"]
            continue
        m = EE_TOI_RE.match(line)
        if m:
            ind, res, a, md = m.groups()
            n += 1
            out += [f"{ind}%ee.{n}.a = bitcast float {a} to i32", f"{ind}{res} = call i32 @gt4_ee_cvtws(i32 %ee.{n}.a)"]
            continue
        m = EE_CMP_RE.match(line)
        if m:
            ind, res, _flags, pred, a, b, md = m.groups()
            n += 1
            if pred in ("ord", "uno"):
                out.append(f"{ind}{res} = icmp {'eq' if pred == 'ord' else 'ne'} i32 0, 0")
                continue
            out += [f"{ind}%ee.{n}.a = bitcast float {a} to i32", f"{ind}%ee.{n}.b = bitcast float {b} to i32",
                    f"{ind}%ee.{n}.r = call i32 @gt4_ee_cmp(i32 %ee.{n}.a, i32 %ee.{n}.b)",
                    f"{ind}{res} = icmp {EE_CMP_PRED[pred]} i32 %ee.{n}.r, 0"]
            continue
        if not line.startswith(("define", "declare")):  # calls (a source may define its own sqrtf)
            line = line.replace("@gt4rt_sqrtf(", "@gt4_ee_sqrtf(").replace("@llvm.sqrt.f32(", "@gt4_ee_sqrtf(").replace("@sqrtf(", "@gt4_ee_sqrtf(")  # msvc: errno sqrtf
        out.append(line)
    text = "\n".join(out) + "\n"
    text = re.sub(r"^declare [^\n]*@llvm\.sqrt\.f32\([^\n]*\n", "", text, flags=re.M)
    text = ee_internal_inlines(text)
    if EE_LEFT_RE.search(text):
        raise ValueError("vector or fused float arithmetic left: " + EE_LEFT_RE.search(text).group(0))
    decls = [f"declare i32 @{f}(i32, i32)" for f in EE_OPS.values()] + ["declare i32 @gt4_ee_cvtsw(i32)", "declare i32 @gt4_ee_cvtws(i32)", "declare i32 @gt4_ee_cmp(i32, i32)"]
    if "@gt4_ee_sqrtf(" in text:
        decls.append("declare float @gt4_ee_sqrtf(float)")
    return text + "\n".join(decls) + "\n"


# float literals as the PS2's compiler read them, where the binary shows it: it truncated decimals
# (0.1f is 0x3DCCCCCC there), but most decomp literals are m2c's round-trip decimals of the binary's
# constants (0.099999994f), which truncating would move one ulp, so a literal is truncated only where
# its function's MIPS holds the truncated value and not the nearest (ee_float.checked_literals).
# GT4_EE_LITERALS=0: leave them all as written.
def LITERALS(src, text):
    if os.environ.get("GT4_EE_LITERALS") == "0":
        return text
    import ee_float
    return ee_float.checked_literals(text, ee_float.source_addrs(src.stem, text))[0]


def compile_one(src):
    rel = src.relative_to(SRC).as_posix()
    obj = OBJ / (rel.rsplit(".", 1)[0] + ".o")
    ee = rel.startswith(EE_FLOAT_DIRS)
    mark = obj.with_suffix(".ee")
    # (an EE-exact object is also out of date when the inlined operations changed)
    newer = max(src.stat().st_mtime, EE_INLINE_TIME) if ee else src.stat().st_mtime
    if obj.exists() and obj.stat().st_mtime >= newer and not ARGS.force and mark.exists() == ee:
        return rel, None
    obj.parent.mkdir(parents=True, exist_ok=True)
    if mark.exists():
        mark.unlink()
    lang = CXX_FLAGS if src.suffix == ".cpp" else C_FLAGS
    if ee:
        ll = obj.with_suffix(".ll")
        tsrc = obj.with_name(obj.stem + ".ee" + src.suffix)
        tsrc.write_text(LITERALS(src, src.read_text(errors="replace")), errors="replace")
        r = subprocess.run([str(CLANG), *COMMON, *lang, *EE_FLAGS, "-iquote", str(src.parent), "-S", "-emit-llvm", str(tsrc), "-o", str(ll)],
                           capture_output=True, text=True, errors="replace")
        tsrc.unlink()
        if r.returncode == 0:
            try:
                ir = ee_rewrite(ll.read_text(errors="replace"))
                ll.write_text(to_x64(ir) if X64 else ir)
                r = x64_obj.backend(CLANG, ll, obj, EE_INLINE_ARGS) if X64 else subprocess.run([str(CLANG), "--target=i686-pc-windows-itanium", "-c", "-O2", "-w", *EE_INLINE_ARGS, "-x", "ir", str(ll), "-o", str(obj)],
                                   capture_output=True, text=True, errors="replace")
            except ValueError as e:
                r = subprocess.CompletedProcess([], 1, "", f"{src}: error: {e}")
        if ll.exists():
            ll.unlink()
        if r.returncode == 0:
            mark.write_text("")
            return rel, None
    elif X64:
        ll = obj.with_suffix(".ll")
        r = subprocess.run([str(CLANG), *COMMON, *lang, "-Xclang", "-disable-llvm-passes", "-S", "-emit-llvm", str(src), "-o", str(ll)],
                           capture_output=True, text=True, errors="replace")
        if r.returncode == 0:
            try:
                ll.write_text(to_x64(ll.read_text(errors="replace")))
                r = x64_obj.backend(CLANG, ll, obj)
            except ValueError as e:
                r = subprocess.CompletedProcess([], 1, "", f"{src}: error: {e}")
        if ll.exists():
            ll.unlink()
    else:
        cmd = [str(CLANG), *COMMON, *lang, str(src), "-o", str(obj)]
        r = subprocess.run(cmd, capture_output=True, text=True, errors="replace")
    if r.returncode == 0:
        return rel, None
    if obj.exists():
        obj.unlink()
    msg = first_error(r.stderr)
    return rel, {"error": msg, "category": categorize(msg)}


def main():
    global ARGS
    p = argparse.ArgumentParser()
    p.add_argument("--jobs", type=int, default=os.cpu_count())
    p.add_argument("--only", default="")
    p.add_argument("--force", action="store_true")
    p.add_argument("--pending", action="store_true",
                   help="compile only what tools/port_import.py wrote since the last clean build (build/game/pending.txt) "
                        "and what failed before, without walking the 30000 sources")
    ARGS = p.parse_args()
    global EE_INLINE_ARGS, EE_INLINE_TIME
    if not CLANG.exists():
        sys.exit(f"{CLANG} missing (README: Build)")
    # before the EE-exact bitcode: the 64-bit build makes it through to_x64, which reads the table
    if X64 and (ARGS.force or not VARIADIC.exists()):
        scan_variadic()
    EE_INLINE_ARGS = ee_inline_args()
    EE_INLINE_TIME = ee_inline_bitcode().stat().st_mtime if EE_INLINE_ARGS else 0.0
    names()
    triage_path = GAME / "triage.json"
    previous = json.loads(triage_path.read_text()) if triage_path.exists() and not ARGS.only else {}
    pending_path = GAME / "pending.txt"
    if ARGS.pending and previous.get("total"):
        rels = set(pending_path.read_text().split()) if pending_path.exists() else set()
        rels |= set(previous.get("failures", {}))
        sources = [SRC / x for x in sorted(rels) if (SRC / x).is_file()]
        failures = dict(previous.get("failures", {}))
        start = time.time()
        with ThreadPoolExecutor(ARGS.jobs) as pool:
            for rel, failure in pool.map(compile_one, sources):
                if failure:
                    failures[rel] = failure
                else:
                    failures.pop(rel, None)
        previous["failures"] = failures
        previous["categories"] = Counter(f["category"] for f in failures.values())
        triage_path.write_text(json.dumps(previous, indent=1, sort_keys=True))
        pending_path.write_text("")
        print(f"{len(sources)} pending sources compiled in {time.time() - start:.0f} s; {len(failures)} failing")
        return
    sources = [s for s in sorted(SRC.rglob("*")) if s.suffix in (".c", ".cpp") and ARGS.only in s.as_posix()]
    failures = {k: v for k, v in previous.get("failures", {}).items()}
    start = time.time()
    done = 0
    with ThreadPoolExecutor(ARGS.jobs) as pool:
        for rel, failure in pool.map(compile_one, sources):
            done += 1
            if failure:
                failures[rel] = failure
            else:
                failures.pop(rel, None)
            if done % 2000 == 0:
                print(f"  {done}/{len(sources)} ({time.time() - start:.0f} s)", flush=True)
    all_sources = [s.relative_to(SRC).as_posix() for s in SRC.rglob("*") if s.suffix in (".c", ".cpp")]
    failures = {k: v for k, v in failures.items() if k in set(all_sources)}
    total = len(all_sources)
    ok = sum(1 for rel in all_sources if (OBJ / (rel.rsplit(".", 1)[0] + ".o")).exists())  # never-compiled files don't count
    cats = Counter(f["category"] for f in failures.values())
    triage_path.write_text(json.dumps({"total": total, "ok": ok, "categories": cats, "failures": failures}, indent=1, sort_keys=True))

    by_cat = defaultdict(Counter)
    for f in failures.values():
        by_cat[f["category"]][re.sub(r"'[^']*'", "'…'", f["error"])[:140]] += 1
    lines = [f"# Compile triage\n", f"{ok} of {total} sources compile for {"x64" if X64 else "x86-32"} ({100 * ok / total:.1f}%).\n",
             "| category | files |", "|---|---|"]
    lines += [f"| {c} | {n} |" for c, n in cats.most_common()]
    for c, _ in cats.most_common():
        lines.append(f"\n## {c}\n")
        lines += [f"- {n} x `{msg}`" for msg, n in by_cat[c].most_common(12)]
    (GAME / "triage.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"{ok}/{total} compile ({100 * ok / total:.1f}%) in {time.time() - start:.0f} s; " +
          ", ".join(f"{c} {n}" for c, n in cats.most_common()))
    if not ARGS.only:
        pending_path.write_text("")


if __name__ == "__main__":
    main()
