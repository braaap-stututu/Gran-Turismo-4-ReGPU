#!/usr/bin/env python3
"""Variable arguments in the 64-bit build's game code (docs/X64.md).

The decompiled game walks variable arguments itself: as a pointer through 4-byte slots (8 bytes for long
long and double), the layout of the 32-bit build. System V passes them in registers instead. So in the
IR a function that reads its variable arguments gets one more parameter, the address of a block holding
them in the old layout, and every direct call to one builds the block:

    define i32 @f(ptr %fmt, ...)         ->  define i32 @f(ptr %fmt, ptr %gt4.va)
    call i32 (ptr, ...) @f(ptr %s, i32 1) ->  store i32 1, ptr %block; call i32 @f(ptr %s, ptr %block)

Callers need not agree with the definition (the decomp's prototypes often don't), so which functions read
variable arguments, and after how many parameters, comes from a table over the whole game: build/game/variadic.json.
"""
import json
import re
from pathlib import Path

# host functions with a GT4_VARARGS parameter (src/hal/packed_args.h): name -> parameters before it
HOST = {"gt4_dbg": 1, "gt4_trace_logf": 1, "gt4_host_sprintf": 2}

DEFINE = re.compile(r'^define [^@]*@("(?:[^"\\]|\\.)*"|[\w.$]+)\(')
CALL = re.compile(r'^(\s*(?:%[\w.]+ = )?)((?:tail |notail |musttail )?call [^@%\n]*?)(?:\(([^()]*(?:\([^()]*\)[^()]*)*)\) )?@("(?:[^"\\]|\\.)*"|[\w.$]+)\(')


def clean(name):
    """The assembly name of an IR name, without the 32-bit build's underscore."""
    name = name.strip('"')
    if name.startswith("\\01"):
        name = name[3:]
        return name[1:] if name.startswith("_") else name
    return name


def key(name, named):
    """What identifies the function: its PS2 address where the name gives one."""
    n = clean(name)
    m = re.match(r"^(?:_Z13)?func_([0-9A-Fa-f]{8})", n)
    if m:
        return m.group(1).upper()
    m = re.match(r"^_Z(\d+)(\w+)", n)
    if m and len(m.group(2)) > int(m.group(1)):
        n = m.group(2)[:int(m.group(1))]
    n = n.removeprefix("gt4libc_")
    hit = named.get(n)
    return f"{hit[0]:08X}" if hit and hit[1] == "func" else n


def close(s, i):
    """Index of the parenthesis closing the one before s[i]."""
    depth, quote = 1, False
    while i < len(s):
        c = s[i]
        if c == '"':
            quote = not quote
        elif not quote:
            if c in "([{<":
                depth += 1
            elif c in ")]}>":
                depth -= 1
                if depth == 0:
                    return i
        i += 1
    raise ValueError("unbalanced: " + s[:120])


def split(s):
    out, depth, quote, start = [], 0, False, 0
    for i, c in enumerate(s):
        if c == '"':
            quote = not quote
        elif not quote:
            if c in "([{<":
                depth += 1
            elif c in ")]}>":
                depth -= 1
            elif c == "," and not depth:
                out.append(s[start:i].strip())
                start = i + 1
    out.append(s[start:].strip())
    return [x for x in out if x]


def definitions(text, named):
    """key -> parameters before the `...`, of the module's functions that read variable arguments"""
    found, cur = {}, None
    for line in text.splitlines():
        m = DEFINE.match(line)
        if m:
            args = split(line[m.end():close(line, m.end())])
            cur = (key(m.group(1), named), len(args) - 1) if args and args[-1] == "..." else None
        elif cur and "@llvm.va_start" in line:
            found[cur[0]] = cur[1]
    return found


SIZES = {"i1": 4, "i8": 4, "i16": 4, "i32": 4, "float": 4, "ptr": 4, "i64": 8, "double": 8, "i128": 16}


def apply(text, table, named, log=None):
    """The module with its variable arguments packed."""
    if "..." not in text and not any(True for m in re.finditer(r"@(\"[^\"]*\"|[\w.$]+)\(", text) if key(m.group(1), named) in table):
        return text
    table = {**table, **definitions(text, named)}
    out, allocas, n, body, inside = [], [], 0, 0, False
    for line in text.splitlines():
        m = DEFINE.match(line)
        if m:
            k = key(m.group(1), named)
            end = close(line, m.end())
            args = split(line[m.end():end])
            inside = k in table and args and args[-1] == "..."
            if inside:
                # (unnamed parameters are numbered: the block after them must be named)
                line = line[:m.end()] + ", ".join([*args[:-1], "ptr %gt4.va"]) + line[end:]
            out.append(line)
            body, allocas = len(out), []
            continue
        if line == "}" and allocas:
            # at the top of the function, not where the call is: a call in a loop must not grow the stack
            at = body + (1 if re.match(r'^[\w."$-]+:', out[body]) else 0)
            out[at:at] = allocas
            allocas = []
        if "@llvm.va_" in line and not line.startswith("declare"):
            v = re.search(r"@llvm\.va_(start|end|copy)\w*(?:\.p0)?\(ptr (?:\w+ )*(%[\w.]+)(?:, ptr (?:\w+ )*(%[\w.]+))?\)", line)
            if not v:
                raise ValueError("va intrinsic: " + line.strip())
            if v.group(1) == "start":
                if not inside:
                    raise ValueError("va_start outside a variadic function")
                out.append(f"  store ptr %gt4.va, ptr {v.group(2)}, align 4")
            elif v.group(1) == "copy":
                n += 1
                out += [f"  %gt4.vc{n} = load ptr, ptr {v.group(3)}, align 4", f"  store ptr %gt4.vc{n}, ptr {v.group(2)}, align 4"]
            continue
        if " va_arg " in line:
            raise ValueError("va_arg instruction: " + line.strip())
        c = CALL.match(line) if "call " in line else None
        if c and "@llvm." not in c.group(0):
            k = key(c.group(4), named)
            if k in table:
                fixed = table[k]
                end = close(line, c.end())
                args = split(line[c.end():end])
                while len(args) < fixed:
                    args.append("i32 0")
                n += 1
                block, at, pre = f"%gt4.vb{n}", 0, []
                for a in args[fixed:]:
                    typ = re.match(r"^(\w+)", a).group(1)
                    if "byval(" in a or typ not in SIZES:
                        raise ValueError("variable argument: " + a)
                    value = a[len(typ):].strip()
                    while True:  # parameter attributes
                        w = re.match(r"^(?:noundef|signext|zeroext|inreg|nonnull|nocapture|align \d+|dereferenceable(?:_or_null)?\(\d+\)|captures\(\w+\)) ", value)
                        if not w:
                            break
                        value = value[w.end():]
                    n += 1
                    if typ in ("i1", "i8", "i16"):
                        pre.append(f"  %gt4.vx{n} = {'sext' if 'signext' in a else 'zext'} {typ} {value} to i32")
                        typ, value = "i32", f"%gt4.vx{n}"
                    pre += [f"  %gt4.vp{n} = getelementptr i8, ptr {block}, i32 {at}", f"  store {typ} {value}, ptr %gt4.vp{n}, align 4"]
                    at += SIZES[typ]
                allocas.append(f"  {block} = alloca [{max(at, 4)} x i8], align 16")
                out += pre
                # (the function type before the name goes: the call is not variadic any more)
                # (nor a tail call: that would promise the callee leaves this function's stack alone)
                kind = re.sub(r"^(?:tail|notail|musttail) ", "", c.group(2).rstrip())
                line = f"{c.group(1)}{kind} @{c.group(4)}(" + ", ".join([*args[:fixed], f"ptr {block}"]) + line[end:]
        elif log is not None and re.search(r"call [^@]*\.\.\.\) %", line):
            log.append(line.strip())
        out.append(line)
    text = "\n".join(out) + "\n"
    return re.sub(r"^declare [^\n]*@llvm\.va_\w+[^\n]*\n", "", text, flags=re.M)


def load(path):
    return {**json.loads(Path(path).read_text()), **HOST}
