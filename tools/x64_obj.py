#!/usr/bin/env python3
"""64-bit code with 4-byte pointers for the game side (docs/X64.md).

The decompiled game keeps its PS2 structures: every pointer in them, and in the game's data, is 4
bytes. clang has no 64-bit Windows target with 4-byte pointers, so the game side is built in steps:

  1. clang's front end for i686 Windows writes LLVM IR, as in the 32-bit build (same layouts, same
     small structs passed as their members, same names);
  2. retarget() moves that IR to x32, Linux's 64-bit ABI with 4-byte pointers;
  3. clang's back end makes an x32 ELF object;
  4. elf_to_coff() rewrites it as a 64-bit Windows object lld-link takes.

Calls inside the game follow the System V convention: integers in six registers, floats in eight
others, each counted on its own, as on the EE. Host functions the game calls, and calls from the
host into the game, carry it too (GT4_GAME_ABI, src/hal/game_abi.h).
Every address the game sees has to be below 2 GB.
"""
import math
import re
import struct
import subprocess

TRIPLE = "x86_64-unknown-linux-gnux32"
LAYOUT = "e-m:e-p:32:32-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"


VOID_DEF = re.compile(r'^(define [^@]*?)\bvoid (@(?:"[^"]*"|[\w.$]+)\()')
ANY_CALL = re.compile(r'^(\s*)(%[\w.]+ = )?((?:tail |notail )?call )([^@%]*?)(\([^@%]*\) )?(@(?:"[^"]*"|[\w.$]+)|%[\w.]+)\(')
LABEL = re.compile(r'^(?:[\w.$-]+|"[^"]*"):')


def keep_returns(text):
    """Functions without a return value hand on their last call's.

    The decomp has many a function as `void f() { g(); }` whose callers do use the result: v0 still holds
    g's on the PS2, and so did eax in the 32-bit build. The x64 back end clears the stack with `pop rax`.
    """
    text_lines = text.splitlines()
    changed = {m.group(2) for m in map(VOID_DEF.match, text_lines) if m}
    changed -= {m.group(2) for m in (VOID_DEF.match(x) for x in text_lines) if m and " sret(" in m.string}
    if not changed:
        return text
    out, inside, last, k = [], False, None, 0
    for line in text_lines:
        if line.startswith("define "):
            m = VOID_DEF.match(line)
            inside, last = bool(m) and m.group(2) in changed, None
            if inside:
                line = line[:m.end(1)] + "i64 " + line[m.start(2):]
            out.append(line)
            continue
        if LABEL.match(line):
            last = None
        elif inside and line.strip().startswith("ret void"):
            value = "undef"
            if last is not None:
                at, name, typ = last
                if typ == "void":  # read what the call leaves in eax
                    k += 1
                    name = f"%gt4.r{k}"
                    c = ANY_CALL.match(out[at])
                    out[at] = f"{c.group(1)}{name} = {c.group(3)}{c.group(4).replace('void', 'i64', 1)}{out[at][c.end(4):]}"
                    value = name
                elif typ == "i64":
                    value = name
                elif name:
                    k += 1
                    out.append(f"  %gt4.r{k} = {'ptrtoint' if typ == 'ptr' else 'zext'} {typ} {name} to i64")
                    value = f"%gt4.r{k}"
            line = line.replace("ret void", "ret i64 " + value, 1)
        else:
            c = ANY_CALL.match(line) if "call " in line else None
            if c and not c.group(6).startswith("@llvm."):
                words = re.sub(r"\([^()]*\)", "", c.group(4)).split()
                typ = words[-1] if words else ""
                if typ == "void" and c.group(6) + "(" in changed:
                    k += 1
                    line = f"{c.group(1)}%gt4.r{k} = {c.group(3)}{c.group(4).replace('void', 'i64', 1)}{line[c.end(4):]}"
                    last = (len(out), f"%gt4.r{k}", "i64")
                elif " sret(" in line or " asm " in line or typ not in ("void", "i64", "i32", "ptr"):
                    last = None
                else:
                    last = (len(out), (c.group(2) or "")[:-3], typ)
        out.append(line)
    return "\n".join(out) + "\n"


def retarget(text):
    """i686 Windows IR as x32 IR"""
    text = keep_returns(text)
    text = re.sub(r'^target datalayout = ".*"$', f'target datalayout = "{LAYOUT}"', text, flags=re.M)
    text = re.sub(r'^target triple = ".*"$', f'target triple = "{TRIPLE}"', text, flags=re.M)
    text = re.sub(r'"target-cpu"="[^"]*"', '"target-cpu"="x86-64"', text)
    text = re.sub(r' "tune-cpu"="[^"]*"', "", text)
    text = re.sub(r"^!llvm\.linker\.options = .*\n", "", text, flags=re.M)  # #pragma comment(lib) in Windows headers
    # noredzone: Windows writes below the stack pointer when it reports an exception
    return re.sub(r"^(attributes #\d+ = \{)", r"\1 noredzone", text, flags=re.M)


def backend(clang, ll, obj, extra=()):
    """The retargeted IR file -> a COFF object. Returns a CompletedProcess."""
    elf = obj.with_suffix(".elf")
    # names spelled out in full (asm labels): the others get the leading underscore they have in the
    # 32-bit build, so that tools/port_link.py's rules hold unchanged and no game symbol can meet one of the host's
    literal = {m.encode() for m in re.findall(r'@"\\01([^"]+)"', ll.read_text(errors="replace"))}
    r = subprocess.run([str(clang), f"--target={TRIPLE}", "-c", "-O2", "-w", "-fno-pic", "-mcmodel=small", "-mno-red-zone",
                        "-ffunction-sections", "-fdata-sections", "-fno-asynchronous-unwind-tables", "-fwrapv", *extra,
                        "-x", "ir", str(ll), "-o", str(elf)], capture_output=True, text=True, errors="replace")
    if r.returncode == 0:
        try:
            obj.write_bytes(elf_to_coff(elf.read_bytes(), literal))
        except ValueError as e:
            r = subprocess.CompletedProcess([], 1, "", f"{obj}: error: {e}")
    if elf.exists():
        elf.unlink()
    return r


# the game's own file calls have the names of Microsoft's (_open, ...): as with its memcpy (port_build.py -D)
RENAME = {b"_" + n: b"_gt4libc_" + n for n in (b"open", b"close", b"read", b"write", b"lseek", b"isatty", b"fstat", b"fileno")}

# x86-64 ELF relocation -> COFF type and what to add: COFF's REL32 counts from the end of the field
RELOCS = {1: (1, 0), 2: (4, 4), 4: (4, 4), 10: (2, 0), 11: (2, 0)}


def section_name(name):
    """.text.f and the like by the name lld-link collects them under: each would get its own pages"""
    for prefix, coff in ((b".text", b".text"), (b".rodata", b".rdata"), (b".data.rel.ro", b".rdata"), (b".data", b".data"), (b".bss", b".bss")):
        if name == prefix or name.startswith(prefix + b"."):
            return coff
    return name


def elf_to_coff(d, literal=frozenset()):
    if d[:5] != b"\x7fELF\x01":
        raise ValueError("not a 32-bit ELF object")
    shoff, = struct.unpack_from("<I", d, 32)
    shnum, shstr = struct.unpack_from("<HH", d, 48)
    S = [struct.unpack_from("<10I", d, shoff + 40 * i) for i in range(shnum)]

    def cstr(base, off):
        return d[base + off:d.index(b"\0", base + off)]

    symsec = next(i for i, s in enumerate(S) if s[1] == 2)
    sy, names = S[symsec], S[S[symsec][6]][4]
    nsym = sy[5] // 16
    syms = [struct.unpack_from("<IIIBBH", d, sy[4] + 16 * i) for i in range(nsym)]
    keep = [i for i, s in enumerate(S) if s[2] & 2 and s[1] in (1, 8, 14, 15, 16) and not cstr(S[shstr][4], s[0]).startswith(b".note")]
    for i in keep:
        if S[i][1] in (14, 15, 16):
            raise ValueError("start-up function list (" + cstr(S[shstr][4], S[i][0]).decode() + ")")
    number = {i: k + 1 for k, i in enumerate(keep)}
    # COMDAT groups: the section the signature names leads, the rest go with it
    select = {}
    for s in S:
        if s[1] == 17 and struct.unpack_from("<I", d, s[4])[0] & 1:
            members = [m for m in struct.unpack_from(f"<{s[5] // 4 - 1}I", d, s[4] + 4) if m in number]
            if not members:
                continue
            lead = syms[s[7]][5]
            lead = lead if lead in members else members[0]
            for m in members:
                select[m] = (2, 0) if m == lead else (5, number[lead])
    relocs = {}
    for s in S:
        if s[1] == 4 and s[7] in number:
            relocs[s[7]] = [struct.unpack_from("<IIi", d, s[4] + 12 * k) for k in range(s[5] // 12)]
        elif s[1] == 9 and s[7] in number:
            raise ValueError("REL relocations")

    strings = bytearray()

    def longname(b):
        o = len(strings) + 4
        strings.extend(b + b"\0")
        return o

    table, index, count = bytearray(), {}, 0

    def add(name, value, sec, typ, cls, aux=b""):
        nonlocal count
        table.extend(name.ljust(8, b"\0") if len(name) <= 8 else struct.pack("<II", 0, longname(name)))
        table.extend(struct.pack("<IhHBB", value, sec, typ, cls, len(aux) // 18))
        table.extend(aux)
        count += 1 + len(aux) // 18
        return count - 1 - len(aux) // 18

    secsym = {}
    for i in keep:
        sel, assoc = select.get(i, (0, 0))
        secsym[i] = add(b"." + str(number[i]).encode(), 0, number[i], 0, 3,
                        struct.pack("<IHHIHBBH", S[i][5], min(len(relocs.get(i, ())), 0xFFFF), 0, 0, assoc, sel, 0, 0))
    for i, (nm, value, size, info, other, shx) in enumerate(syms):
        typ, bind = info & 15, info >> 4
        if i == 0 or typ == 4:
            continue
        if typ == 3:
            if shx in secsym:
                index[i] = secsym[shx]
            continue
        if shx == 0xFFF1:
            sec = -1
        elif shx == 0xFFF2:
            sec, value = 0, size
        elif shx == 0:
            sec, value = 0, 0
        elif shx in number:
            sec = number[shx]
        else:
            continue
        name = cstr(names, nm)
        if name not in literal and bind:
            name = b"_" + name
        index[i] = add(RENAME.get(name, name), value, sec, 0x20 if typ == 2 else 0, 3 if bind == 0 else 2)

    head, body, base = bytearray(), bytearray(), 20 + 40 * len(keep)
    for i in keep:
        s = S[i]
        name = section_name(cstr(S[shstr][4], s[0]))
        rel = relocs.get(i, ())
        if s[1] == 8:
            raw, flags = b"", 0xC0000080
        else:
            raw = bytearray(d[s[4]:s[4] + s[5]])
            flags = 0x60000020 if s[2] & 4 else 0xC0000040 if s[2] & 1 else 0x40000040
        out = bytearray()
        over = len(rel) >= 0xFFFF
        if over:
            flags |= 0x01000000
            out += struct.pack("<IIH", len(rel) + 1, 0, 0)
        for off, inf, addend in rel:
            t = inf & 0xFF
            if t not in RELOCS:
                raise ValueError(f"relocation type {t}")
            typ, plus = RELOCS[t]
            struct.pack_into("<q" if t == 1 else "<i", raw, off, addend + plus)
            out += struct.pack("<IIH", off, index[inf >> 8], typ)
        if i in select:
            flags |= 0x1000
        flags |= (int(math.log2(max(1, s[8]))) + 1) << 20
        field = name.ljust(8, b"\0") if len(name) <= 8 else (b"/%d" % longname(name)).ljust(8, b"\0")
        at = base + len(body)
        body += raw
        head += field + struct.pack("<IIIIIIHHI", 0, 0, s[5], at if raw else 0, base + len(body) if rel else 0, 0,
                                    0xFFFF if over else len(rel), 0, flags)
        body += out
    return (struct.pack("<HHIIIHH", 0x8664, len(keep), 0, base + len(body), count, 0, 0) + head + body + table +
            struct.pack("<I", len(strings) + 4) + strings)
