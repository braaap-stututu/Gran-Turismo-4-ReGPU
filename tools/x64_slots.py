#!/usr/bin/env python3
"""Arguments as 4-byte slots in the 64-bit build's game code (docs/X64.md).

The decompiled game disagrees with itself about types: one file passes a { pointer, float }, the one that
receives it has declared { int, int }; a virtual call passes a float's bits as an int. On the EE, and in the
32-bit build's stack, the bits arrive all the same. System V sends integers and floats through different
registers and a 64-bit integer through one instead of two. So inside the game every argument is made of i32:

    define void @f(float %x, i64 %y)  ->  define void @f(i32, i32, i32)   put back together at the top
    call void @f(float %a, i64 %b)    ->  call void @f(i32, i32, i32)     taken apart before the call

and a bool, char or short as a whole i32 that the callee cuts down itself, as the 32-bit build's did when it
loaded the byte from the stack (a caller that thinks it passes an int leaves the upper bits set). Together this
makes the n-th argument register (then stack entry) hold exactly the 32-bit build's n-th stack slot, for
direct and indirect calls alike. Results are left alone. Calls to host functions (GT4_GAME_ABI) keep their
types; host code that calls into the game with floats has to pass their bits (gt4_fcall, src/hal/game.cpp).
"""
import re

import x64_varargs
from x64_varargs import close, split

NAME = r'(?:"(?:[^"\\]|\\.)*"|[\w.$-]+)'
DEFINE = re.compile(rf'^(define|declare) [^@]*@({NAME})\(')
CALLEE = re.compile(rf'(?:([@%])({NAME})|inttoptr \([^()]*\))\(')
TYPE = re.compile(r'^%("[^"]*"|[\w.$:-]+) = type (.*)$', re.M)
ATTRIBUTE = re.compile(r'^(?:noundef|signext|zeroext|inreg|nonnull|noalias|nocapture|returned|readonly|readnone|writeonly|nofree|immarg|noext|'
                       r'writable|dead_on_unwind|dead_on_return|nest|sret\((?:[^()]*)\)|initializes\((?:\([^()]*\),? ?)*\)|elementtype\([^()]*\)|'
                       r'align \d+|align\(\d+\)|dereferenceable(?:_or_null)?\(\d+\)|captures\([^()]*\)|nofpclass\([^()]*\)|range\([^()]*\)|byval\((?:[^()]*)\)) ?')
NARROW = ("i1", "i8", "i16")
SIMPLE = {"i1": 1, "i8": 1, "i16": 2, "i32": 4, "float": 4, "ptr": 4, "i64": 8, "double": 8, "i128": 16}


class Types:
    def __init__(self, text):
        self.named = {m.group(1): m.group(2) for m in TYPE.finditer(text)}

    def layout(self, t):
        """(size, alignment)"""
        t = t.strip()
        if t in SIMPLE:
            return SIMPLE[t], SIMPLE[t]
        if t.startswith("%"):
            return self.layout(self.named[t[1:]])
        m = re.match(r"^\[(\d+) x (.*)\]$", t)
        if m:
            size, align = self.layout(m.group(2))
            return int(m.group(1)) * size, align
        packed = t.startswith("<{")
        body = t[2:-2] if packed else t[1:-1]
        if not packed and not t.startswith("{"):
            raise ValueError("type " + t)
        at, most = 0, 1
        for member in split(body):
            size, align = self.layout(member)
            align = 1 if packed else align
            at = (at + align - 1) // align * align + size
            most = max(most, align)
        return (at + most - 1) // most * most, most


def parts(arg):
    """'float noundef %x' -> type, the struct passed by value if any, value"""
    m = re.match(r'^(<[^>]*>|\{[^}]*\}|\[[^\]]*\]|%"[^"]*"|%[\w.$]+|\w+) ?', arg)
    typ, rest, byval = m.group(1), arg[m.end():], None
    while True:
        a = ATTRIBUTE.match(rest)
        if not a:
            return typ, byval, rest.strip()
        if a.group(0).startswith("byval("):
            byval = a.group(0).strip()[6:-1]
        rest = rest[a.end():]


def apply(text, natural):
    """natural: assembly names (no leading underscore) of the functions that keep their arguments' types"""
    types = Types(text)
    out, n, body, allocas, rename, memcpy = [], 0, 0, [], [], False
    host = {}

    def keeps(name):
        if name not in host:
            host[name] = name.strip('"').startswith("llvm.") or x64_varargs.clean(name) in natural
        return host[name]

    for line in text.splitlines():
        m = DEFINE.match(line) if line.startswith("de") else None
        if m:
            end = close(line, m.end())
            args = split(line[m.end():end])
            rename, allocas, top, new = [], [], [], []
            if m.group(1) == "declare" and keeps(m.group(2)):
                out.append(line)
                continue
            for a in args:
                if a == "...":  # nothing reads them: tools/x64_varargs.py has been here
                    continue
                typ, byval, value = parts(a)
                if typ in NARROW and byval is None:
                    if m.group(1) == "declare":
                        new.append("i32")
                        continue
                    if not value:
                        raise ValueError("unnamed parameter: " + line[:200])
                    k, n = n, n + 1
                    if re.match(r"^%\d+$", value):
                        rename.append((re.compile(re.escape(value) + r"(?![\w.$-])"), f"%gt4.n{k}"))
                        value = f"%gt4.n{k}"
                    new.append(f"i32 %gt4.s{k}")
                    top.append(f"  {value} = trunc i32 %gt4.s{k} to {typ}")
                    continue
                if typ not in ("float", "double", "i64", "i128") and byval is None:
                    if typ not in SIMPLE and not typ.startswith("<"):
                        raise ValueError("parameter: " + a)
                    new.append(a)
                    continue
                size = types.layout(byval)[0] if byval is not None else SIMPLE[typ]
                count = (size + 3) // 4
                if m.group(1) == "declare":
                    new += ["i32"] * count
                    continue
                if not value:
                    raise ValueError("unnamed parameter: " + line[:200])
                names = [f"%gt4.s{n + k}" for k in range(count)]
                n += count
                new += [f"i32 {x}" for x in names]
                if re.match(r"^%\d+$", value):  # the numbering has no hole for it any more
                    rename.append((re.compile(re.escape(value) + r"(?![\w.$-])"), f"%gt4.p{n}"))
                    value = f"%gt4.p{n}"
                if byval is not None:
                    top.append(f"  {value} = alloca [{count * 4} x i8], align 16")
                    for k, x in enumerate(names):
                        top += [f"  {x}.p = getelementptr i8, ptr {value}, i32 {k * 4}", f"  store i32 {x}, ptr {x}.p, align 4"]
                elif typ == "float":
                    top.append(f"  {value} = bitcast i32 {names[0]} to float")
                elif typ == "i128":
                    whole = "0"
                    for k, x in enumerate(names):
                        top += [f"  {x}.x = zext i32 {x} to i128", f"  {x}.t = shl i128 {x}.x, {32 * k}",
                                f"  {value if k == 3 else x + '.o'} = or i128 {whole}, {x}.t"]
                        whole = f"{x}.o"
                else:
                    lo, hi = names
                    top += [f"  {lo}.l = zext i32 {lo} to i64", f"  {lo}.h = zext i32 {hi} to i64", f"  {lo}.t = shl i64 {lo}.h, 32"]
                    top += [f"  {value} = or i64 {lo}.t, {lo}.l"] if typ == "i64" else \
                           [f"  {lo}.w = or i64 {lo}.t, {lo}.l", f"  {value} = bitcast i64 {lo}.w to double"]
            out.append(line[:m.end()] + ", ".join(new) + line[end:])
            body, allocas = len(out), top
            if rename and m.group(1) == "define":  # the first block has the number after the parameters'
                numbers = [int(v[1:]) for v in (parts(a)[2] for a in args if a != "...") if re.match(r"^%\d+$", v)]
                rename.append((re.compile(rf"%{max(numbers) + 1}(?![\w.$-])"), "%gt4.entry"))
                out.append("gt4.entry:")
            continue
        for old, name in rename:
            line = old.sub(name, line)
        if line == "}":
            if allocas:
                at = body + (1 if re.match(r'^[\w."$-]+:', out[body]) else 0)
                out[at:at] = allocas
            rename, allocas = [], []
        at = re.match(r'^\s*(?:%[^ ]+ = )?(?:(?:tail|notail|musttail) )?call ', line)
        c = CALLEE.search(line, at.end()) if at and " asm " not in line else None
        if c and not (c.group(1) == "@" and keeps(c.group(2))):
            end = close(line, c.end())
            new, pre = [], []
            for a in split(line[c.end():end]):
                typ, byval, value = parts(a)
                if typ in NARROW and byval is None:
                    n += 1
                    pre.append(f"  %gt4.c{n} = {'sext' if 'signext' in a else 'zext'} {typ} {value} to i32")
                    new.append(f"i32 %gt4.c{n}")
                    continue
                if typ not in ("float", "double", "i64", "i128") and byval is None:
                    if typ not in SIMPLE and not typ.startswith("<"):
                        raise ValueError("argument: " + a)
                    new.append(a)
                    continue
                n += 1
                x = f"%gt4.c{n}"
                if typ == "float":
                    pre.append(f"  {x} = bitcast float {value} to i32")
                    new.append(f"i32 {x}")
                elif typ == "i128":
                    for k in range(4):
                        pre += [f"  {x}.s{k} = lshr i128 {value}, {32 * k}", f"  {x}.v{k} = trunc i128 {x}.s{k} to i32"]
                        new.append(f"i32 {x}.v{k}")
                elif byval is None:
                    if typ == "double":
                        pre.append(f"  {x} = bitcast double {value} to i64")
                        value = x
                    pre += [f"  {x}.l = trunc i64 {value} to i32", f"  {x}.s = lshr i64 {value}, 32", f"  {x}.h = trunc i64 {x}.s to i32"]
                    new += [f"i32 {x}.l", f"i32 {x}.h"]
                else:
                    size = types.layout(byval)[0]
                    count = (size + 3) // 4
                    if size % 4:
                        allocas.append(f"  {x} = alloca [{count * 4} x i8], align 4")
                        pre.append(f"  call void @llvm.memcpy.p0.p0.i32(ptr align 4 {x}, ptr align 1 {value}, i32 {size}, i1 false)")
                        value, memcpy = x, True
                    for k in range(count):
                        pre += [f"  {x}.p{k} = getelementptr i8, ptr {value}, i32 {k * 4}", f"  {x}.v{k} = load i32, ptr {x}.p{k}, align 4"]
                        new.append(f"i32 {x}.v{k}")
            # (the type before the callee is there for a variadic one only: none is, any more)
            head = re.sub(r"\([^()]*\.\.\.\) $", "", line[:c.start()])
            out += pre
            line = head + line[c.start():c.end()] + ", ".join(new) + line[end:]
        out.append(line)
    text = "\n".join(out) + "\n"
    if memcpy and not re.search(r"^declare [^\n]*@llvm\.memcpy\.p0\.p0\.i32\(", text, re.M):
        text += "declare void @llvm.memcpy.p0.p0.i32(ptr, ptr, i32, i1)\n"
    return text
