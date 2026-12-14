#!/usr/bin/env python3
"""The recompiled EE code (src/game/runtime/recomp_gen*.c) for the 64-bit build (docs/X64.md).

tools/gen_recomp.py keeps float registers as their bits in ints and passes them so: in the 32-bit build an
argument is a stack slot whatever its type. System V passes floats in registers of their own, and a 64-bit
integer in one register instead of two slots. So, in the C source before it is compiled:

    v0 = cf_0049A080(a0, f12, a1)            ->  ((int (*)(int, float, int))cf_0049A080)(a0, FL(f12), a1)
    int gr_X(int a0, int f12_in, ...)        ->  int gr_X(int a0, float f12_p, ...) { int f12_in = FI(f12_p);
    int gr_X(int a1, int h_a1_in, ...)       ->  int gr_X(long long a1_w, ...) { int a1 = .., h_a1_in = ..;
"""
import re
from pathlib import Path

SIG = re.compile(r'\{ 0x([0-9A-F]{8})u, "([ifw]+)" \}')
DEF = re.compile(r"^((?:int|float|long long) gr_\w+)\(([^()]*)\)( __asm__\([^)]*\);)?$")
CALL = re.compile(r"(?:\(\((int|float|double|long long) \(\*\)\(\)\)(cff?_([0-9A-F]{8}))\)|\b(cff?_([0-9A-F]{8})))\(")
FREG = re.compile(r"^f1[2-9]$")
# libgcc's double arithmetic: each operand is one EE register, its halves a0 and h_a0 here
DOUBLES = {"0057F578": 2, "0057FA38": 2, "0057F8B8": 2, "0057F768": 2, "0057FA98": 1}
_sigs = {}


def signatures(folder):
    """PS2 address -> result and parameter kinds (gt4_fsig_table, in the first chunk)"""
    if not _sigs:
        _sigs.update({a: s for a, s in SIG.findall((Path(folder) / "recomp_gen.c").read_text(errors="replace"))})
    return _sigs


def split(s):
    out, depth, start = [], 0, 0
    for i, c in enumerate(s):
        depth += (c in "([") - (c in ")]")
        if c == "," and not depth:
            out.append(s[start:i].strip())
            start = i + 1
    return [x for x in (*out, s[start:].strip()) if x]


def end_of(s, i):
    depth = 1
    while depth:
        depth += (s[i] == "(") - (s[i] == ")")
        i += 1
    return i - 1


def definition(line, m):
    params, setup, names = [], [], split(m.group(2))
    k = 0
    while k < len(names):
        n = names[k].split()[-1]
        if re.match(r"^f\d+_in$", n):
            params.append(f"float {n[:-3]}_p")
            setup.append(f"int {n} = FI({n[:-3]}_p);")
        elif k + 1 < len(names) and names[k + 1].split()[-1] == f"h_{n}_in":
            params.append(f"long long {n}_w")
            setup.append(f"int {n} = (int){n}_w, h_{n}_in = (int)({n}_w >> 32);")
            k += 1
        else:
            params.append(names[k])
        k += 1
    return f"{m.group(1)}({', '.join(params)}){m.group(3) or ''}", setup


def calls(line, sigs, wide):
    pos = 0
    while True:
        m = CALL.search(line, pos)
        if not m:
            return line
        ret, name, addr = (m.group(1), m.group(2), m.group(3)) if m.group(2) else ("float" if m.group(4).startswith("cff_") else "int", m.group(4), m.group(5))
        end = end_of(line, m.end())
        args = split(line[m.end():end])
        sig = sigs.get(addr, "")[1:]
        if addr in DOUBLES and wide:
            args = [f"__builtin_bit_cast(double, ((long long)h_a{i} << 32 | (unsigned)a{i}))" for i in range(DOUBLES[addr])]
            kinds = ["double"] * len(args)
        else:
            kinds = ["float" if FREG.match(a) or (a.startswith("*(int *)(sp") and sig[i:i + 1] == "f") else "int" for i, a in enumerate(args)]
            args = [f"FL({a})" if k == "float" else a for a, k in zip(args, kinds)]
        if "float" not in kinds and "double" not in kinds and not m.group(2):
            pos = m.end()
            continue
        new = f"(({ret} (*)({', '.join(kinds)})){name})({', '.join(args)})"
        line = line[:m.start()] + new + line[end + 1:]
        pos = m.start() + len(new)


def apply(text, folder):
    sigs = signatures(folder)
    out, setup = [], []
    lines = text.splitlines()
    wide = False
    for i, line in enumerate(lines):
        m = DEF.match(line)
        if m:
            line, s = definition(line, m)
            if not m.group(3):
                setup = s
                wide = False
        elif line == "{" and setup:
            line = "{\n    " + " ".join(setup)
            setup = []
        elif "cf" in line:
            line = calls(line, sigs, wide)
        elif line.startswith("    int h_") and "h_a0 " in line:
            wide = "h_a1 " in line
        out.append(line)
    return "\n".join(out) + "\n"
