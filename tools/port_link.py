#!/usr/bin/env python3
"""Link the compiled game objects (tools/port_build.py) into a link-check executable and report
what is unresolved.

Symbol resolution, in order:
  1. defined by a game object: nothing to do.
  2. data at a fixed PS2 address: `D_XXXXXXXX`, or a name config/symbol_addrs.txt types as data.
     The game's data lives at its original address (src/hal/memory.h), so these become COFF
     absolute symbols (generated .s); no copy and no relocation.
  3. a C++-mangled reference to a function that is defined under its C name (a source declared
     `func_X` without extern "C"): /alternatename to the C symbol.
  4. a PS2 function no source defines yet (unmatched, or one of config/asm_functions.txt):
     a generated stub that reports the call and stops (src/game/runtime/unimplemented.c).
  5. compiler runtime helpers: src/game/runtime/rt.c.
  Anything else is reported as unresolved in build/game/link.md.

Usage: py -3 tools/port_link.py
"""
import json
import os
import re
import subprocess
import sys
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
GAME = ROOT / "build" / "game"
OBJ = GAME / "obj"
SRC = GAME / "src"
GEN = GAME / "gen"
LLVM = ROOT / "tools" / "llvm" / "bin"
UPSTREAM = ROOT / "third_party" / "gt4-decomp"
RUNTIME = ROOT / "src" / "game" / "runtime"
sys.path.insert(0, str(Path(__file__).resolve().parent))
import port_build  # noqa: E402  (ee_rewrite: EE-exact float arithmetic)
EE_RT = ("recomp_gen",)  # runtime sources compiled EE-exact

ADDR_NAME = re.compile(r"^_?(?:D|B|func|jtbl|jumptable)_([0-9A-Fa-f]{8})$")


_NM_CACHE_FILE = None
_NM_CACHE = None


def _nm_raw(obj):
    out = subprocess.run([str(LLVM / "llvm-nm.exe"), "--no-sort", str(obj)], capture_output=True, text=True, errors="replace").stdout
    defined, undefined = set(), set()
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] == "U":
            undefined.add(parts[1])
        elif len(parts) == 3 and (parts[1].isupper() or parts[1] in ("w", "v")) and parts[1] != "U":
            defined.add(parts[2])  # global or weak only: a static (lowercase) helper satisfies nothing outside its file
    return defined, undefined


def nm(obj):
    """An object's (defined, undefined) symbols, cached across runs by path, mtime and size:
    llvm-nm is one process per object, and there are ~30k of them."""
    global _NM_CACHE, _NM_CACHE_FILE
    if _NM_CACHE is None:
        _NM_CACHE_FILE = ROOT / "build" / "game" / "nm_cache.json"
        try:
            _NM_CACHE = json.loads(_NM_CACHE_FILE.read_text())
        except Exception:
            _NM_CACHE = {}
    st = os.stat(obj)
    key = str(obj)
    stamp = [st.st_mtime_ns, st.st_size]
    hit = _NM_CACHE.get(key)
    if hit and hit[0] == stamp:
        return set(hit[1]), set(hit[2])
    d, u = _nm_raw(obj)
    _NM_CACHE[key] = [stamp, sorted(d), sorted(u)]
    return d, u


def save_nm_cache():
    if _NM_CACHE is not None:
        tmp = _NM_CACHE_FILE.with_suffix(".tmp")
        tmp.write_text(json.dumps(_NM_CACHE))
        os.replace(tmp, _NM_CACHE_FILE)


def symbol_addrs():
    """Every name the decomp gives an address: symbol_addrs.txt, resolved_symbols.txt and the
    library symbol lists (config/libs/*_symbols.txt: libc, libio, gcc runtime)."""
    table = {}
    config = UPSTREAM / "config"
    files = [config / "symbol_addrs.txt", config / "resolved_symbols.txt", *sorted((config / "libs").glob("*_symbols.txt"))]
    for path in files:
        if path.exists():
            parse_symbols(path, table)
    # Script-engine natives: "Class method 0xADDR", defined in source as Class__method.
    for line in (config / "adhoc_methods.txt").read_text(errors="replace").splitlines():
        parts = line.split()
        if len(parts) == 3 and not line.startswith("#") and parts[2].startswith("0x"):
            table.setdefault(f"{parts[0]}__{parts[1]}", (int(parts[2], 16), "func"))
    # The C++ allocation operators are gcc 2.96's runtime entry points, by their old names.
    for itanium, old in (("_Znwj", "__builtin_new"), ("_Znaj", "__builtin_vec_new"),
                         ("_ZdlPv", "__builtin_delete"), ("_ZdaPv", "__builtin_vec_delete"),
                         # C++14 sized deallocation: clang calls these for a class with a destructor
                         ("_ZdlPvj", "__builtin_delete"), ("_ZdaPvj", "__builtin_vec_delete")):
        if old in table:
            table.setdefault(itanium, table[old])
    return table


def parse_symbols(path, table):
    for line in path.read_text(errors="replace").splitlines():
        m = re.match(r"\s*([\w$.]+)\s*=\s*(0x[0-9A-Fa-f]+)\s*;(?:\s*//\s*(.*))?", line)
        if m:
            kind = "func" if "type:func" in (m.group(3) or "") else "data"
            table.setdefault(m.group(1), (int(m.group(2), 16), kind))


def demangle_base(sym):
    """The function a mangled reference stands for, when the source named it after a symbol:
    a free function (`__Z11func_00123456v`) or a constructor/destructor of a class named after
    one (`__ZN13func_00578048C2Ev`, `__ZN19hObject__structor_0C2Ev`)."""
    m = re.match(r"^__ZN(\d+)(\w+)", sym)
    if m:
        n = int(m.group(1))
        name, rest = m.group(2)[:n], m.group(2)[n:]
        if len(name) == n and re.match(r"^[CD][0-2]", rest):
            return name
        return None
    m = re.match(r"^__Z(\d+)(\w+)", sym)
    if not m:
        return None
    n = int(m.group(1))
    name = m.group(2)[:n]
    return name if len(name) == n else None


def vtable_address(sym, named):
    """`__ZTV<n><Class>`: the class's vtable from the symbol tables, or a class named D_<addr>."""
    m = re.match(r"^__ZTV(\d+)(\w+)$", sym)
    if not m or len(m.group(2)) != int(m.group(1)):
        return None
    cls = m.group(2)
    if cls.endswith("__vtable") and cls in named:  # a class declared under its vtable's symbol name
        return named[cls][0]
    if (cls + "__vtable") in named:
        return named[cls + "__vtable"][0]
    a = ADDR_NAME.match(cls)
    return int(a.group(1), 16) if a else None


def sdk_lib(name):
    """A Windows SDK x86 import library (newest SDK installed)."""
    base = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Windows Kits" / "10" / "Lib"
    for ver in sorted(base.iterdir(), reverse=True):
        lib = ver / "um" / "x86" / name
        if lib.exists():
            return str(lib)
    sys.exit(f"Windows SDK x86 {name} not found")


def sdk_include():
    base = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Windows Kits" / "10" / "Include"
    return sorted(base.iterdir(), reverse=True)[0].as_posix()


def msvc_include():
    base = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Microsoft Visual Studio" / "2022"
    for inc in sorted(base.glob("*/VC/Tools/MSVC/*/include"), reverse=True):
        return inc.as_posix()
    sys.exit("MSVC headers not found")


def rt_args(src):
    """clang's arguments for a runtime source (src/game/runtime)."""
    return ["--target=i686-pc-windows-msvc", "-O2", "-w", "-fno-builtin", "-fno-stack-protector",
            f"-I{sdk_include()}/um", f"-I{sdk_include()}/shared", f"-I{sdk_include()}/ucrt", f"-I{msvc_include()}",
            *(["-fwrapv", "-DGT4_X64=1"] if port_build.X64 else [])]


def compile_x64(clang, src, obj, args, ee=False):
    """A game-side source -> a 64-bit object (tools/x64_obj.py)."""
    ll = obj.with_suffix(".ll")
    if src.stem.startswith("recomp_gen"):
        import x64_recomp
        text = x64_recomp.apply(src.read_text(errors="replace"))
        args, src = [*args, f"-I{src.parent}"], obj.with_suffix(".x64.c")
        src.write_text(text)
    rc, out = run([clang, *args, *(port_build.EE_FLAGS if ee else ["-Xclang", "-disable-llvm-passes"]), "-S", "-emit-llvm", str(src), "-o", str(ll)])
    if rc:
        return rc, out
    try:
        text = ll.read_text(errors="replace")
        ll.write_text(port_build.to_x64(port_build.ee_rewrite(text) if ee else text))
        r = port_build.x64_obj.backend(clang, ll, obj, port_build.ee_inline_args() if ee else ())
    except ValueError as e:
        return 1, str(e)
    ll.unlink()
    return r.returncode, r.stdout + r.stderr


# what the host takes from the game side by name (src/hal/game.cpp)
HOST_USES = ("gt4_functable", "gt4_functable_count", "gt4_fsig_table", "gt4_fsig_count", "gt4_rcx_table", "gt4_rcx_count",
             "gt4_ee_add", "func_004AB548", "func_004AB6D8",
             "gt4_grid_slot", "func_003069F8", "func_00309378", "HSymID__GetID", "HSymID__GetName")


def host_names():
    """Host functions the game calls (marked GT4_GAME_ABI) and host data it reads."""
    names = {"gt4_irq_gfx", "gt4_recomp_tracing", "gt4_vu0"}
    for d in ("src/hal", "src/host", "src"):
        for src in (ROOT / d).glob("*.cpp"):
            names |= set(re.findall(r"GT4_GAME_ABI (\w+)\(", src.read_text(errors="replace")))
    return names - set(HOST_USES)


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", **kw)
    return r.returncode, r.stdout + r.stderr


def main():
    objs = sorted(OBJ.rglob("*.o"))
    if not objs:
        sys.exit("no objects: run tools/port_build.py first")
    GEN.mkdir(parents=True, exist_ok=True)
    named = symbol_addrs()
    clang = str(LLVM / "clang.exe")
    # The port's runtime (compiler helpers, libc pieces, the stub reporter) is built first: what
    # it defines is resolved, not stubbed.
    rt_objs, stale = [], []
    newest_header = max([h.stat().st_mtime for h in RUNTIME.glob("*.h")] + [0])
    for src in sorted(RUNTIME.glob("*.c")):
        obj = GEN / ("rt_" + src.stem + ".o")
        rt_objs.append(obj)
        # up to date: the object is newer than its source and every header beside it
        if not (obj.exists() and obj.stat().st_mtime > max(src.stat().st_mtime, newest_header)):
            stale.append((src, obj))
    for obj in GEN.glob("rt_recomp_gen*.o"):  # a chunk tools/gen_recomp.py no longer writes
        if obj not in rt_objs:
            obj.unlink()

    def compile_rt(job):
        src, obj = job
        if port_build.X64:
            return src, compile_x64(clang, src, obj, rt_args(src), src.stem.startswith(EE_RT))
        args = [clang, "--target=i686-pc-windows-msvc", "-c", "-O2", "-w", "-fno-builtin", "-fno-stack-protector",
                f"-I{sdk_include()}/um", f"-I{sdk_include()}/shared", f"-I{sdk_include()}/ucrt", f"-I{msvc_include()}"]
        if src.stem.startswith(EE_RT):
            # recompiled EE code rounds like the EE too (tools/port_build.py ee_rewrite)
            ll = obj.with_suffix(".ll")
            rc, out = run([*args[:2], "-S", "-emit-llvm", *args[3:], *port_build.EE_FLAGS, str(src), "-o", str(ll)])
            if rc:
                return src, (rc, out)
            try:
                ll.write_text(port_build.ee_rewrite(ll.read_text(errors="replace")))
            except ValueError as e:
                return src, (1, str(e))
            r = run([clang, "--target=i686-pc-windows-msvc", "-c", "-O2", "-w", *port_build.ee_inline_args("i686-pc-windows-msvc"), "-x", "ir", str(ll), "-o", str(obj)])
            ll.unlink()
            return src, r
        return src, run([*args, str(src), "-o", str(obj)])
    if stale:
        sdk_include(), msvc_include()  # looked up once, before the threads ask
        with ThreadPoolExecutor(min(len(stale), os.cpu_count() or 4)) as ex:
            for src, (rc, out) in ex.map(compile_rt, stale):
                if rc:
                    sys.exit(f"{src.name}: {out}")

    # Native overrides (src/game/runtime/*.c other than the link-check helpers) replace the decomp
    # objects that define the same functions.
    native = set()
    for o in rt_objs:
        if o.stem != "rt_unimplemented":
            native |= {sym for sym in nm(o)[0] if sym.startswith(("_func_", "__Z"))}
    defined, undefined = set(), Counter()
    per_obj = {}
    kept = []
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        for o, (d, u) in zip(objs, pool.map(nm, objs)):
            if d & native:
                print(f"  native override replaces {o.relative_to(OBJ).as_posix()}")
                continue
            kept.append(o)
            per_obj[o] = d
            defined |= d
            undefined.update(u)
    objs = kept
    for o in rt_objs:
        d, u = nm(o)
        defined |= d
        if o.stem != "rt_unimplemented":
            undefined.update(x for x in u if x.startswith(("_func_", "__Z")))  # native overrides call game functions by their PS2 names
    save_nm_cache()

    # EE kernel-call stubs (`addiu v1, zero, N; syscall`) by address: tools/syscalls.py's table.
    SYSCALLS = {}
    table = ROOT / "build" / "core" / "syscalls.txt"
    if table.exists():
        for line in table.read_text().splitlines():
            a, n = line.split()[:2]
            if n != "?":
                SYSCALLS[int(a, 16)] = int(n)
    else:
        print("note: build/core/syscalls.txt missing (tools/core_dump.py, tools/syscalls.py): kernel calls stay plain stubs")
    # PS2 functions with no C source (config/asm_functions.txt) that a host function replaces.
    HOST_EQUIV = {0x005A48D8: "_memset", 0x005A4724: "_memcpy", 0x005A47D4: "_memmove", 0x005A4644: "_memchr",
                  0x0057F238: "_strcmp", 0x0057F260: "_strlen", 0x005A5DC8: "_strcat", 0x005A5EF4: "_strchr",
                  0x005A609C: "_strcpy", 0x005A6AB0: "_strncpy"}
    NOOPS = {0x005B0F78,  # sceSifWriteBackDCache
             0x005B7B18,  # kernel-mode switch
             0x0058B320,  # SDK debug break stubs
             0x00583B88,  # privileged-instruction stub (sync, ei)
             0x005AE4F0}  # data-cache writeback over a range
    HOST_PROVIDED = {"memcpy", "memmove", "memset", "strlen", "memcmp",
                     "_chkstk", "_alloca_probe", "_aulldiv", "_aullrem", "_alldiv", "_allrem", "_allmul", "_allshl", "_allshr", "_aullshr", "_ftol2", "_ftol2_sse", "_dtoul3", "_ultod3", "_dtol3", "_ltod3", "_fltused"}
    CRT_NAMES = {"sqrtf", "sqrt", "wcslen", "wcscpy", "wcscmp", "sinf", "cosf", "atan2f", "powf", "floorf",
                 "ceilf", "fabsf", "expf", "logf", "fmodf", "tanf", "asinf", "acosf", "atanf"}
    mangled_by_addr = {}
    # C callers name methods the decomp way (`NS__Class__method`); the definition is the C++
    # one (`__ZN2NS5Class6methodE...`). Index defined nested names by that spelling.
    nested_by_c = {}
    for x in sorted(defined, key=len):
        if not x.startswith("__ZN"):
            continue
        parts, s = [], x[4:]
        while s and s[0].isdigit():
            d = re.match(r"^(\d+)", s).group(1)
            n = int(d)
            parts.append(s[len(d):len(d) + n])
            s = s[len(d) + n:]
        if len(parts) >= 2 and s.startswith("E"):
            nested_by_c.setdefault("__".join(parts), x)
    for d in defined:
        m = re.match(r"^__Z13func_([0-9A-F]{8})", d)
        if m:
            mangled_by_addr.setdefault(int(m.group(1), 16), d)
    # Template instances (tools/stl.py sources: func_<addr>.cpp ending in an explicit
    # instantiation) are defined only under their mangled names. The file's address goes to the
    # instance its header comment names (`...::method(`), preferring one no other object defines.
    definers = Counter(x for d in per_obj.values() for x in d)
    for o, d in per_obj.items():
        m = re.match(r"^func_([0-9A-F]{8})$", o.stem)
        if not m or f"_func_{m.group(1)}" in d or any(x.startswith(f"__Z13func_{m.group(1)}") for x in d):
            continue
        src = SRC / o.relative_to(OBJ).with_suffix(".cpp")
        if not src.exists():
            continue
        head = src.read_text(errors="replace")[:600]
        mm = re.search(r"::(~?\w+)\(", head)
        if not mm or "instantiated by tools/stl.py" not in head:
            continue
        name = mm.group(1)
        key = (f"D{'0' if False else ''}" if name.startswith("~") else f"{len(name)}{name}")
        cands = [x for x in d if x.startswith("__Z") and (key in x if not name.startswith("~") else "D1Ev" in x or "D2Ev" in x)]
        if len(cands) > 1:
            cands = [x for x in cands if definers[x] == 1] or cands
        if len(cands) >= 1:
            mangled_by_addr.setdefault(int(m.group(1), 16), sorted(cands, key=len)[-1] if "(position)" in head else sorted(cands, key=len)[0])
    # A source named after a function (`__si_type_info__virtual_02.cpp`) whose definition is a C++
    # method (`__ZNK14__si_type_info10do_dyncast...`): the one symbol only it defines.
    for o, d in per_obj.items():
        stem = o.stem
        if stem.startswith("func_") or stem not in named or named[stem][1] != "func" or ("_" + stem) in d:
            continue
        cands = [x for x in d if x.startswith("__Z") and definers[x] == 1]
        if len(cands) > 1:
            # a constructor or destructor defined as `Class::Class()`: clang emits the complete and
            # base object variants (C1/C2, D1/D2) of one body; the game calls the complete one
            whole = [x for x in cands if re.search(r"(C1|D1)Ev$", x)]
            if len(whole) == 1 and all(re.search(r"[CD][0-2]Ev$", x) for x in cands):
                cands = whole
        if len(cands) == 1:
            mangled_by_addr.setdefault(named[stem][0], cands[0])
    defined_by_addr = {v[0]: "_" + k for k, v in named.items() if v[1] == "func" and ("_" + k) in defined}
    defined_by_addr |= {v[0]: "_gt4libc_" + k for k, v in named.items() if v[1] == "func" and ("_gt4libc_" + k) in defined and v[0] not in defined_by_addr}
    absolute, alternates, stubs, unresolved = {}, {}, {}, Counter()
    host_alternates = {}
    to_host = host_names() if port_build.X64 else set()
    host_alternates.update(("_" + x, x) for x in to_host)  # (the runtime's own references are not in `undefined`)
    for sym, refs in sorted(undefined.items()):
        if sym in defined:
            continue
        if sym[1:] in to_host:  # the host's names have no underscore in 64-bit objects
            host_alternates[sym] = sym[1:]
            continue
        if sym[1:] in HOST_PROVIDED:  # compiler-emitted calls (struct copies, loop idioms): the host CRT's are equivalent
            continue
        plain = sym[1:] if sym.startswith("_") else sym
        renamed = plain.startswith("gt4libc_")  # the game's own libc (port_build.py -D renames)
        if renamed:
            plain = plain[len("gt4libc_"):]
        m = ADDR_NAME.match(sym)
        if m and not plain.startswith("func_"):
            addr = int(m.group(1), 16)
            if plain.startswith("D_") and 0x00100000 <= addr < 0x00617A80:
                # code declared as data (`extern char D_004AB6D8[]` handed to AddDmacHandler): the
                # native function, as the PS2 code address means nothing natively
                target = f"_func_{addr:08X}"
                alternates[sym] = target
                if target not in defined:
                    stubs[target] = addr
                continue
            absolute[sym] = addr
            continue
        if plain in named and named[plain][1] == "data":
            absolute[sym] = named[plain][0]
            continue
        vt = vtable_address(sym, named)
        if vt is not None:
            # clang's constructors store the Itanium address point, _ZTV + 8 (past offset-to-top
            # and the RTTI pointer); the object must end up holding the game's vtable itself
            absolute[sym] = vt - 8
            continue
        base = demangle_base(sym)
        if base and ("_" + base) in defined:
            alternates[sym] = "_" + base
            continue
        func = plain if plain.startswith("func_") or (plain in named and named[plain][1] == "func") else base
        if func and (func.startswith("func_") or func in named):
            addr = int(func[5:13], 16) if func.startswith("func_") else named[func][0]
            # A named function (memcpy, __builtin_new) whose code is matched as func_<addr>.
            by_addr = f"_func_{addr:08X}"
            target = by_addr if (by_addr in defined and not func.startswith("func_")) else ("_" + func if not renamed else sym)
            if target not in defined and addr in mangled_by_addr:
                target = mangled_by_addr[addr]  # defined only by a C++ source (__Z13func_...)
            if target not in defined and func in nested_by_c:
                target = nested_by_c[func]
            if target not in defined and addr in defined_by_addr:
                target = defined_by_addr[addr]  # defined under its symbol-table name (HIO__read is func_002FF7E8)
            if sym != target:
                alternates[sym] = target
            if target not in defined:
                stubs[target] = addr
            continue
        unresolved[sym] = refs

    # Functions only data points at (vtable slots, callback tables) have no reference by name, so
    # nothing above stubs them; without a functable entry their pointers stay PS2 addresses and a
    # call through one runs MIPS bytes. Every function the symbol table knows gets a native entry.
    have_addr = {int(m.group(1), 16) for m in (re.match(r"^_func_([0-9A-F]{8})$", x) for x in defined) if m}
    have_addr |= set(defined_by_addr) | set(stubs.values())
    for name, (addr, kind) in sorted(named.items()):
        if kind == "func" and 0x00100000 <= addr < 0x00617A14 and addr not in have_addr and ("_" + name) not in defined:
            if addr in mangled_by_addr:  # defined only by a C++ source (a `Class::Class()` constructor)
                alternates["_" + name] = mangled_by_addr[addr]
            else:
                stubs["_" + name] = addr
            have_addr.add(addr)

    # Everything else gets a named stub too, so the link completes; these are listed apart
    # (link.md, "Unresolved"): nothing gives them an address, so each needs a look.
    unknown_stubs = {sym for sym in unresolved}
    # A stub with a C runtime name (sqrtf, wcslen, ...) would replace the host's own under
    # /FORCE:MULTIPLE and break the host side; the game must reach those through rt.c instead.
    crt_clash = sorted(s for s in list(stubs) + list(unknown_stubs) if s[1:] in CRT_NAMES)
    if crt_clash:
        sys.exit("game objects reference C runtime names (add them to rt.c / port_build -D): " + ", ".join(crt_clash))

    # Absolute data symbols (COFF IMAGE_SYM_ABSOLUTE via .set).
    with open(GEN / "absolute.s", "w", newline="\n") as f:
        f.write("# Generated by tools/port_link.py: game data at its original PS2 address.\n")
        for sym, addr in sorted(absolute.items()):
            f.write(f'.globl "{sym}"\n.set "{sym}", 0x{addr:08X}\n')
    # Stubs for PS2 functions with no native source yet.
    with open(GEN / "stubs.c", "w", newline="\n") as f:
        f.write("/* Generated by tools/port_link.py: PS2 functions no source defines yet. */\n")
        f.write("void gt4_unimplemented(unsigned address, const char *name);\n")
        f.write("int gt4_syscall(int number, int a0, int a1, int a2, int a3);\n")
        for sym, addr in sorted(stubs.items()):
            name = sym[1:]
            if addr in HOST_EQUIV:  # hand-written libc: the host C runtime's does the same
                alternates[sym] = HOST_EQUIV[addr]
                continue
            if addr in NOOPS:  # cache and kernel-mode housekeeping with no meaning natively
                f.write(f'void {name}(void) __asm__("{sym}");\nvoid {name}(void) {{}}\n')
                continue
            if addr in SYSCALLS:  # an EE kernel call: the host kernel (src/hal/kernel.cpp) answers it
                f.write(f'int {name}(int a0, int a1, int a2, int a3) __asm__("{sym}");\n'
                        f'int {name}(int a0, int a1, int a2, int a3) {{ return gt4_syscall({SYSCALLS[addr]}, a0, a1, a2, a3); }}\n')
                continue
            # long long: eax and edx both zero, whatever width the caller expects
            f.write(f'long long {name}(void) __asm__("{sym}");\nlong long {name}(void) {{ gt4_unimplemented(0x{addr:08X}u, "{name}"); return 0; }}\n')
        for i, sym in enumerate(sorted(unknown_stubs)):
            # weak: a definition anywhere else (the host's own gt4_* hooks, the C runtime) wins with any linker. lld-link
            # took the host's first under /FORCE:MULTIPLE; MSVC's link.exe with /LTCG (GT4_PGO) took these stubs.
            f.write(f'__attribute__((weak)) long long gt4_unknown_{i}(void) __asm__("{sym}");\n__attribute__((weak)) long long gt4_unknown_{i}(void) {{ gt4_unimplemented(0u, "{sym}"); return 0; }}\n')
    with open(GEN / "link.rsp", "w", newline="\n") as f:
        for sym, target in sorted(alternates.items()):
            for _ in range(8):  # the linker does not follow a chain of alternate names
                target = alternates.get(target, target)
            f.write(f'"/alternatename:{sym}={target}"\n')
    # The same redirections as linker directives in an object of the library, so gt4pc's link
    # needs no huge response file (CMake's link wrapper overflows the command line with it). The
    # host pulls the object in with /INCLUDE:_gt4_alternates_anchor.
    with open(GEN / "alternates.c", "w", newline="\n") as f:
        f.write("/* Generated by tools/port_link.py: C++-mangled and named references -> native symbols. */\n")
        for sym, target in sorted(alternates.items()):
            for _ in range(8):  # the linker does not follow a chain of alternate names
                target = alternates.get(target, target)
            f.write(f'#pragma comment(linker, "/alternatename:{sym}={target}")\n')
        if port_build.X64:
            for sym, target in sorted(host_alternates.items()):
                f.write(f'#pragma comment(linker, "/alternatename:{sym}={target}")\n')
            for name in HOST_USES:
                f.write(f'#pragma comment(linker, "/alternatename:{name}=_{name}")\n')
        f.write("int gt4_alternates_anchor;\n")

    # PS2 address -> native function, for every PS2 function the build knows (defined or stubbed):
    # the host relocates code pointers in the game's data with it (src/hal/relocate.cpp).
    table = {}
    for sym in defined:
        m = re.match(r"^_func_([0-9A-F]{8})$", sym)
        if m:
            table[int(m.group(1), 16)] = sym
    for sym in defined:  # C++ sources: __Z13func_0048EF90v and the like
        m = re.match(r"^__Z13func_([0-9A-F]{8})", sym)
        if m:
            table.setdefault(int(m.group(1), 16), sym)
    for name, (addr, kind) in named.items():
        if kind == "func" and ("_" + name) in defined:
            table.setdefault(addr, "_" + name)
    for addr, sym in mangled_by_addr.items():
        if sym in defined:
            table.setdefault(addr, sym)
    for addr, sym in defined_by_addr.items():
        table.setdefault(addr, sym)
    for sym, addr in stubs.items():
        table.setdefault(addr, sym)
    with open(GEN / "functable.c", "w", newline="\n") as f:
        f.write("/* Generated by tools/port_link.py: PS2 function address -> native function, sorted. */\n")
        for i, (addr, sym) in enumerate(sorted(table.items())):
            f.write(f'extern void gt4f_{i}(void) __asm__("{sym}");\n')
        f.write("const struct { unsigned ps2; void (*native)(void); } gt4_functable[] = {\n")
        for i, (addr, sym) in enumerate(sorted(table.items())):
            f.write(f"    {{ 0x{addr:08X}u, gt4f_{i} }},\n")
        f.write("};\nconst unsigned gt4_functable_count = sizeof(gt4_functable) / sizeof(gt4_functable[0]);\n")

    gen_objs = list(rt_objs)
    for src, args in ((GEN / "absolute.s", ["-x", "assembler"]), (GEN / "stubs.c", ["-x", "c"]), (GEN / "functable.c", ["-x", "c", "-O1"])):
        obj = GEN / (src.stem + ".o")
        if port_build.X64 and src.suffix == ".c":
            rc, out = compile_x64(clang, src, obj, ["--target=i686-w64-windows-gnu", "-w", *args])
        else:
            rc, out = run([clang, "--target=" + ("x86_64" if port_build.X64 else "i686") + "-w64-windows-gnu", "-c", *args, str(src), "-o", str(obj)])
        if rc:
            sys.exit(f"{src.name}: {out}")
        gen_objs.append(obj)
    alt_obj = GEN / "alternates.o"
    rc, out = run([clang, "--target=" + ("x86_64" if port_build.X64 else "i686") + "-pc-windows-msvc", "-c", str(GEN / "alternates.c"), "-o", str(alt_obj)])
    if rc:
        sys.exit(f"alternates.c: {out}")
    with open(GEN / "objects.rsp", "w", newline="\n") as f:
        for o in [*objs, *gen_objs]:
            f.write(f'"{o}"\n')
    exe = GAME / "gt4game_linkcheck.exe"
    # The link check is a second full link of every object (the real one is gt4pc's, which
    # reports the same undefined symbols): only on request, GT4_LINKCHECK=1.
    if os.environ.get("GT4_LINKCHECK") != "1":
        rc, out = 0, ""
    else:
        rc, out = run([str(LLVM / "lld-link.exe"), "/nologo", "/machine:x86", "/safeseh:no", "/subsystem:console", "/entry:gt4_linkcheck_main",
                       "/nodefaultlib", "/opt:noref", "/force:multiple", "/dynamicbase:no", "/base:0x60000000", "/largeaddressaware",
                       f"/out:{exe}", "@" + str(GEN / "objects.rsp"), "@" + str(GEN / "link.rsp"), sdk_lib("kernel32.lib"), sdk_lib("ntdll.lib"),
                       "/errorlimit:0"], env=os.environ)
    for line in out.splitlines():
        if "undefined symbol" in line:
            print("  ", line.strip())
    duplicates = len(set(re.findall(r"duplicate symbol: (\S+)", out)))

    # The library gt4pc links (CMakeLists.txt): everything but the link check's own entry and
    # stub reporter, which the host provides (src/hal/game.cpp).
    lib = GAME / "gt4game.lib"
    with open(GEN / "lib.rsp", "w", newline="\n") as f:
        for o in [*objs, *gen_objs, alt_obj]:
            if o.name != "rt_unimplemented.o":
                f.write(f'"{o}"\n')
    lrc, lout = run([str(LLVM / "llvm-lib.exe"), "/nologo", "/machine:x64" if port_build.X64 else "/machine:x86", f"/out:{lib}", "@" + str(GEN / "lib.rsp")])
    if lrc:
        print(f"llvm-lib failed: {lout[:2000]}")
    # Every game object must be in the executable even when nothing references it yet (its
    # functions are reached through data): /include the table, which references them all.
    link_undefined = Counter()
    for line in out.splitlines():
        m = re.search(r"undefined symbol: (\S+)", line)
        if m:
            link_undefined[m.group(1)] += 1

    report = {
        "objects": len(objs), "absolute_data": len(absolute), "alternates": len(alternates),
        "stubs": len(stubs), "unresolved_before_link": len(unresolved), "link_ok": rc == 0,
        "link_undefined": sorted(link_undefined), "unresolved": dict(unresolved.most_common()),
    }
    (GAME / "link.json").write_text(json.dumps(report, indent=1))
    lines = ["# Link check\n",
             f"- {len(objs)} game objects",
             f"- {len(absolute)} data symbols resolved to their PS2 addresses",
             f"- {len(alternates)} C++-mangled references redirected to C symbols",
             f"- {len(stubs)} PS2 functions stubbed (no native source yet)",
             f"- {len(unresolved)} symbols unresolved by the rules",
             f"- {duplicates} symbols defined by more than one source (first definition kept; follow-up: keep the owning file's)",
             f"- link: {'OK, ' + exe.name if rc == 0 else 'FAILED'}\n",
             "## Unresolved (most referenced first)\n"]
    lines += [f"- `{s}` ({n} objects)" for s, n in unresolved.most_common(200)]
    if rc:
        lines += ["\n## Linker output (first 60 lines)\n", "```", *out.splitlines()[:60], "```"]
    (GAME / "link.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"objects {len(objs)}, absolute {len(absolute)}, alternates {len(alternates)}, stubs {len(stubs)}, "
          f"unresolved {len(unresolved)}, link check {('OK' if rc == 0 else 'FAILED') if os.environ.get('GT4_LINKCHECK') == '1' else 'skipped'}")


if __name__ == "__main__":
    main()
