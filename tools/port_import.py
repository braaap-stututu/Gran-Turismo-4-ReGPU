#!/usr/bin/env python3
"""Import the pinned gt4-decomp sources into build/game/src, rewritten for a native x86 build.

The decomp checkout (third_party/gt4-decomp) is never edited. Every source is copied through a
set of mechanical rewrites (below), and a file under src/game/override/<same relative path>
replaces the upstream file outright. The result plus a manifest (upstream commit, per-file SHA-1,
which rewrites applied) goes to build/game/.

Rewrites:
  label   asm symbol labels (`__asm__("func_X")`) get the i686 C symbol prefix `_`, so they name
          the same symbol as `extern "C" func_X` in other files.
  mips    known one-instruction MIPS idioms (min.s, max.s, abs.s, sqrt.s, rsqrt.s, plzcw, sync*,
          ei, di, vnop, mfc0 Status) become portable C. Anything else is left in place and fails
          to compile, which the triage reports as `mips-asm`.

Usage: py -3 tools/port_import.py [--check] [--full]   (--check: verify the pin only; --full: rewrite every
       source, not only those whose bytes or rewriting code changed)
"""
import fix_dtor_virtuals
import fix_pmf
import fix_free
import fix_out_locals
import fix_narrow_returns
import fix_ctor_struct_returns
import fix_bool_members
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
UPSTREAM = ROOT / "third_party" / "gt4-decomp"
LOCK = ROOT / "src" / "game" / "decomp.lock"
OVERRIDES = ROOT / "src" / "game" / "override"
OUT = ROOT / "build" / "game"


def pinned_commit():
    for line in LOCK.read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if line.startswith("commit"):
            return line.split("=", 1)[1].strip()
    sys.exit(f"{LOCK}: no commit = line")


def held_sources():
    """Upstream sources not imported (src/game/decomp_hold.txt, paths under upstream src/): their
    functions stay as they were before the pin moved, recompiled from the MIPS."""
    hold = LOCK.with_name("decomp_hold.txt")
    if not hold.exists():
        return set()
    return {line.split("#", 1)[0].strip() for line in hold.read_text().splitlines()} - {""}


def upstream_commit():
    return subprocess.check_output(["git", "-C", str(UPSTREAM), "rev-parse", "HEAD"], text=True).strip()


# --- asm statement parsing -------------------------------------------------------------------

ASM_START = re.compile(r"\b(?:__asm__|__asm|asm)\b(\s*(?:volatile|__volatile__|__volatile)?\s*)\(")
STRING = re.compile(r'"(?:[^"\\]|\\.)*"')


def balanced(text, open_at):
    """Index just past the ')' matching text[open_at] == '(' (strings and chars skipped)."""
    depth, i, n = 0, open_at, len(text)
    while i < n:
        c = text[i]
        if c in "\"'":
            q = c
            i += 1
            while i < n and text[i] != q:
                i += 2 if text[i] == "\\" else 1
        elif c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return i + 1
        i += 1
    return -1


def split_top(s, sep):
    """Split s at sep characters that are outside parentheses and strings."""
    parts, depth, cur, i = [], 0, [], 0
    while i < len(s):
        c = s[i]
        if c == '"':
            m = STRING.match(s, i)
            if m:
                cur.append(m.group(0))
                i = m.end()
                continue
        if c in "([":
            depth += 1
        elif c in ")]":
            depth -= 1
        if c == sep and depth == 0:
            parts.append("".join(cur))
            cur = []
        else:
            cur.append(c)
        i += 1
    parts.append("".join(cur))
    return parts


def operands(section):
    """[expr, ...] of an asm operand list like `"=f"(r)`, `"f"(a)`."""
    out = []
    for op in split_top(section, ","):
        op = op.strip()
        m = re.match(r'(?:\[\w+\]\s*)?"[^"]*"\s*\((.*)\)\s*$', op, re.S)
        if m:
            out.append(m.group(1).strip())
    return out


SYMBOL_LABEL = re.compile(r'^\s*"([A-Za-z_$.][\w$.]*)"\s*$')

# One-instruction idioms. A rule is (mnemonic, arity, C template); `{0}`... in the template are the
# instruction's operands in order, each one a `%N` asm operand (outputs first, then inputs, GCC's
# numbering). Templates are statements, so `+f` read-write operands work the same as `=f` ones.
MIPS_RULES = {
    "min.s": (3, "({0}) = (({1}) < ({2}) ? ({1}) : ({2}))"),
    "max.s": (3, "({0}) = (({1}) > ({2}) ? ({1}) : ({2}))"),
    "abs.s": (2, "({0}) = __builtin_fabsf({1})"),
    "neg.s": (2, "({0}) = -({1})"),
    "sqrt.s": (2, "({0}) = __builtin_sqrtf({1})"),
    "rsqrt.s": (3, "({0}) = ({1}) / __builtin_sqrtf({2})"),  # fd = fs / sqrt(ft)
    "add.s": (3, "({0}) = ({1}) + ({2})"),
    "sub.s": (3, "({0}) = ({1}) - ({2})"),
    "mul.s": (3, "({0}) = ({1}) * ({2})"),
    "div.s": (3, "({0}) = ({1}) / ({2})"),
    "mov.s": (2, "({0}) = ({1})"),
    "plzcw": (2, "({0}) = __gt4_plzcw({1})"),               # leading sign bits minus one
    "mtc1": (2, "__builtin_memcpy(&({1}), &({0}), 4)"),      # mtc1 rt, fs: fs = bits of rt
    "mfc1": (2, "__builtin_memcpy(&({0}), &({1}), 4)"),      # mfc1 rt, fs: rt = bits of fs
    "pref": (None, "((void)0)"),                             # cache prefetch hint
    # pcpyud rd, rs, rt: rd = { rs.hi, rt.hi } (128-bit; the races' start-position vectors)
    "pcpyud": (3, "(__builtin_memcpy(&({0}), (char *)&({1}) + 8, 8), __builtin_memcpy((char *)&({0}) + 8, (char *)&({2}) + 8, 8))"),
}
NO_OPS = re.compile(r"^(sync(\.[lp])?|ei|di|vnop|nop|sync\.[lp]; ?ei)$")


def mips_replacement(tmpl, outs, ins):
    if NO_OPS.match(tmpl):
        return "((void)0)"
    if re.sub(r",\s*", ", ", tmpl) == "mfc0 %0, $12" and outs:
        return f"({outs[0]}) = gt4_cop0_status()"  # COP0 Status: IE | EIE in a thread, 0 in a handler
    m = re.match(r"^([a-z0-9.]+)\s+(.*)$", tmpl)
    if not m or m.group(1) not in MIPS_RULES:
        return None
    arity, template = MIPS_RULES[m.group(1)]
    if arity is None:
        return template
    args = [a.strip() for a in m.group(2).split(",")]
    ops = outs + ins
    if len(args) != arity:
        return None
    exprs = []
    for a in args:
        n = re.fullmatch(r"%(\d+)", a)
        if not n or int(n.group(1)) >= len(ops):
            return None
        exprs.append(ops[int(n.group(1))])
    return template.format(*exprs)


def rewrite_asm(text, stats):
    out, pos = [], 0
    for m in ASM_START.finditer(text):
        if m.start() < pos:
            continue
        open_at = m.end() - 1
        end = balanced(text, open_at)
        if end < 0:
            continue
        body = text[open_at + 1:end - 1]
        replacement = None
        label = SYMBOL_LABEL.match(body)
        if label and not m.group(1).strip():
            # An asm label (declarator suffix): add the C symbol prefix.
            replacement = f'__asm__("_{label.group(1)}")'
            stats["label"] += 1
        elif body.lstrip().startswith('"_ZTV"') or body.lstrip().startswith("_G_VTABLE_LABEL_PREFIX"):
            replacement = f'__asm__("_" {body.strip()})'
            stats["label"] += 1
        else:
            sections = split_top(body, ":")
            tmpl = "".join(s[1:-1] for s in STRING.findall(sections[0]))
            tmpl = re.sub(r"\s+", " ", tmpl.replace("\\n", ";").replace("\\t", " ")).strip(" ;")
            outs = operands(sections[1]) if len(sections) > 1 else []
            ins = operands(sections[2]) if len(sections) > 2 else []
            replacement = mips_replacement(tmpl, outs, ins)
            if replacement:
                stats["mips"] += 1
        if replacement is None:
            continue
        out.append(text[pos:m.start()])
        out.append(replacement)
        pos = end
    out.append(text[pos:])
    return "".join(out)


LIBC = ("memcpy|memset|memmove|memcmp|memchr|strlen|strcpy|strncpy|strcmp|strncmp|strcat|strncat|strchr|"
        "strrchr|strstr|sprintf|snprintf|vsprintf|printf|malloc|free|calloc|realloc|atoi|atof|strtol|strtoul|"
        "abs|labs|qsort|bsearch|rand|srand|sqrtf|sinf|cosf|atan2f|fabsf|floorf|ceilf|powf|expf|logf")
# m2c's guessed declarations of C library functions (`s32 memcpy(s32, s32, s32); /* extern */`)
# conflict with the real declarations from the shim headers. The calls stay; C converts the args.
M2C_LIBC_DECL = re.compile(r"^[^\n;{}()]*\b(?:" + LIBC + r")\s*\([^;\n]*\);[ \t]*/\* extern \*/[ \t]*\r?$", re.M)


CODE_SKIP = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'', re.S)
LONG_WORD = re.compile(r"\blong\b")


def rewrite_long(text):
    """`long` is 64-bit on the EE (ee-gcc: sizeof(long) == 8) but 32-bit here: every `long` that
    is not already part of `long long` or `long double` becomes `long long`, in code only
    (comments, strings and character literals are left alone). Returns (text, count)."""
    out, pos, count = [], 0, 0

    def fix(code):
        nonlocal count
        def one(m):
            nonlocal count
            before = code[:m.start()].rstrip()
            after = code[m.end():].lstrip()
            if before.endswith("long") and (len(before) == 4 or not (before[-5].isalnum() or before[-5] == "_")):
                return m.group(0)  # second word of `long long`
            if re.match(r"(long|double)\b", after):
                return m.group(0)  # first word of `long long`, or `long double`
            count += 1
            return "long long"
        return LONG_WORD.sub(one, code)

    for m in CODE_SKIP.finditer(text):
        out.append(fix(text[pos:m.start()]))
        out.append(m.group(0))
        pos = m.end()
    out.append(fix(text[pos:]))
    return "".join(out), count


HOST_LIBC = ("malloc", "free", "calloc", "realloc", "abort", "fclose", "fflush", "fseek", "fwrite", "fread", "fopen",
             "memcpy", "memmove", "memset", "strlen", "close", "__mb_cur_max")  # keep in sync with port_build.py
SELF_DEFINE = re.compile(r"^#define (" + "|".join(HOST_LIBC) + r") \1[ \t\r]*$", re.M)


# m2c writes a function that tail-calls another as `void f(...) { g(...); }`: on the EE the callee's
# $v0 passes through untouched, natively the value is lost. When the file declares g with a
# return type, f returns it.
TAIL_WRAPPER = re.compile(r"^void (\w+)\(([^)\n]*)\) \{(\r?\n)(\s+)(\w+)\(([^;\n]*)\);\r?\n\}", re.M)


def fix_tail_wrappers(text, stats):
    def repl(m):
        callee = m.group(5)
        d = re.search(r"^(?:extern\s+)?((?:unsigned\s+|signed\s+)?(?:s8|u8|s16|u16|s32|u32|s64|u64|f32|f64|int|long long|long|short|char|float|double|void\s*\*|[A-Za-z_]\w*\s*\*))\s*" + re.escape(callee) + r"\s*\(", text, re.M)
        if not d or d.group(1).strip() == "void":
            return m.group(0)
        stats["tail"] = stats.get("tail", 0) + 1
        nl = m.group(3)
        return f"{d.group(1)} {m.group(1)}({m.group(2)}) {{{nl}{m.group(4)}return {callee}({m.group(6)});{nl}}}"
    return TAIL_WRAPPER.sub(repl, text)


UNPROTO_DECL = re.compile(r"^(?![ \t]*(?:return|else|case|do|goto)\b)[ \t]*(?:extern[ \t]+(?:\"C\"[ \t]+)?)?[A-Za-z_][\w \t\*]*?\b(func_[0-9A-Fa-f]{8}|[A-Za-z]\w*?__\w+)[ \t]*\([ \t]*(?:void[ \t]*)?\)[ \t]*;", re.M)
FUNC_DEF = re.compile(r"^(?!\s*(?:if|while|for|switch|return)\b)(?:extern[ \t]+\"C\"[ \t]+)?[A-Za-z_][\w \t\*]*?\b(\w+)[ \t]*\(([^;{}()]*)\)\s*\{", re.M)
PASS_TYPE = re.compile(r"^(?:const\s+)?(?:unsigned\s+|signed\s+)?(?:s32|u32|int|unsigned|long|s16|u16|s8|u8|short|char|void\s*\*|[A-Za-z_]\w*\s*\*+|struct\s+\w+\s*\*+|char\s*\*+|[su](?:8|16|32)\s*\*+)\s*\**\s*(\w+)$")


def fix_passthrough(text, stats, is_c=True):
    """m2c writes a call whose arguments it did not see set as `f()` against an unprototyped
    `T f();`. On the EE the callee still gets the caller's $a0-$a3; natively it gets nothing.
    Such calls now forward the enclosing function's leading 32-bit parameters (registers a call
    since entry has clobbered are undefined on the EE anyway)."""
    unproto = set(UNPROTO_DECL.findall(text))
    unproto -= {m.group(1) for m in FUNC_DEF.finditer(text)}  # defined here: keeps its signature
    if not is_c:  # C++: one whose address is taken keeps its type
        unproto = {n for n in unproto if not re.search(r"\b" + n + r"\b(?!\s*\()", UNPROTO_DECL.sub("", text))}
    if not unproto:
        return text
    call = re.compile(r"\b(" + "|".join(sorted(unproto)) + r")\(\s*\)")
    out, pos = [], 0
    for m in FUNC_DEF.finditer(text):
        if m.start() < pos:
            continue
        names = []
        wrapper = m.group(2).strip() in ("", "void") and m.group(1).startswith("func_")
        cxx_plain = not is_c and not text[m.start():m.end()].lstrip().startswith('extern "C"')
        for prm in [x.strip() for x in m.group(2).split(",")]:
            if not prm or prm == "void":
                break
            t = PASS_TYPE.match(prm)
            if not t or "long long" in prm or "s64" in prm or "u64" in prm or "float" in prm or "double" in prm:
                break
            names.append(t.group(1))
            if len(names) == 4:
                break
        # body: brace matching from the opening brace
        depth, i = 0, m.end() - 1
        while i < len(text):
            c = text[i]
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
                if depth == 0:
                    break
            i += 1
        body = text[m.end():i]
        head = text[pos:m.end()]
        if not names and wrapper and call.search(body):
            # a parameterless function calling on with $a0-$a3 untouched: it receives them too
            names = ["gt4_a0", "gt4_a1", "gt4_a2", "gt4_a3"]
            k = m.start(2) - pos
            head = head[:k] + "int gt4_a0, int gt4_a1, int gt4_a2, int gt4_a3" + head[k + len(m.group(2)):]
            if cxx_plain:  # new parameters would change its mangled name: give it the C one (port_link maps the mangled references)
                s = m.start() - pos + (len(head[m.start() - pos:]) - len(head[m.start() - pos:].lstrip()))
                head = head[:s] + 'extern "C" ' + head[s:]
        if names:
            new, n = call.subn(lambda c: f"{c.group(1)}({', '.join(names)})", body)
            if n:
                stats["passthrough"] = stats.get("passthrough", 0) + n
                out.append(head); out.append(new)
                pos = i
    out.append(text[pos:])
    text = "".join(out)
    # `T f(void);` (in C++ also `T f();`) declares no parameters: `T f();` in C and `T f(...)` in
    # C++ take the forwarded ones (cdecl).
    used = {n for n in unproto if re.search(r"\b" + n + r"\((?!\s*\))", text)}
    if used:
        text = UNPROTO_DECL.sub(lambda d: d.group(0) if d.group(1) not in used
                                else re.sub(r"\(\s*(?:void\s*)?\)\s*;$", "();" if is_c else "(...);", d.group(0)), text)
    return text


STRUCT_HEAD = re.compile(r"^(struct|class)\s+(\w+)\s*(?::\s*(?:public\s+)?(\w+)\s*)?\{", re.M)
VIRT = re.compile(r"^\s*virtual\s+(.+?)\b(~?\w+)\s*\(([^)]*)\)\s*(const)?\s*(?:=\s*0\s*)?;\s*$")


def match_brace(text, i):
    depth = 0
    while i < len(text):
        c = text[i]
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def match_paren(text, i):
    depth = 0
    while i < len(text):
        c = text[i]
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


# a member function defined in the class (`f() {`, `f() const {`, a constructor's `: m(x) {`); a
# nested union or struct of data members has braces too and is fine (func_0039EC40's flags union
# kept its class on clang's vtable layout: refresh() called a null pointer)
INLINE_BODY = re.compile(r"\)\s*(?:const\s*)?(?::[^{};]*)?\{")


def fix_gcc2_virtuals(text, stats):
    """gcc 2.9 lays a class's virtual table pointer after its data members and its table entries
    out as 8-byte {short delta, short index, void *fn}; clang uses the Itanium layout. For a
    struct with no base class (or only a plain data base) that only declares its virtual functions, the virtuals become an
    explicit `gt4_vptr` member and its calls explicit table calls."""
    out_text = text
    for m in list(STRUCT_HEAD.finditer(text)):
        name = m.group(2)
        base = m.group(3)
        if base:
            # a plain data base (no virtuals, no base of its own) keeps gcc 2.9's layout: its
            # fields, the derived fields, then the vptr, which is where gt4_vptr goes
            bm = re.search(r"^(?:struct|class)\s+" + base + r"\s*\{([^{}]*)\}", text, re.M)
            if not bm or "virtual" in bm.group(1):
                continue
        start = m.end() - 1
        end = match_brace(text, start)
        if end < 0:
            continue
        body = text[start + 1:end]
        if "{" in body:
            continue  # inline member functions: out of scope
        derived = list(re.finditer(r"\b(?:struct|class)\s+\w+\s*:\s*(?:public\s+|private\s+|protected\s+)?" + name + r"\s*\{", text))
        if re.search(r":\s*(?:public\s+|private\s+|protected\s+)?" + name + r"\b", text) and (
                len(derived) != len(re.findall(r":\s*(?:public\s+|private\s+|protected\s+)?" + name + r"\b", text))
                or any("virtual" in text[d.end():max(d.end(), match_brace(text, d.end() - 1))]
                       or INLINE_BODY.search(text[d.end():max(d.end(), match_brace(text, d.end() - 1))])
                       for d in derived)):
            continue  # a class derives from it and adds virtuals (or members we cannot see through)
        lines = re.split(r"(?<=;)", body)  # statements: several declarations can share a line
        slots, kept = [], []
        for ln in lines:
            v = VIRT.match(re.sub(r"/\*.*?\*/|//[^\n]*|\b(?:public|private|protected)\s*:", "", ln, flags=re.S))
            if v:
                slots.append((v.group(1).strip(), v.group(2), v.group(3).strip()))
            else:
                kept.append(ln)
        if not slots:
            continue
        names = [s[1] for s in slots]
        if len(set(names)) != len(names):
            continue  # overloads
        new_body = "\npublic:" + "".join(kept).rstrip() + "\n    void *gt4_vptr; /* GT4 port: gcc 2.9 virtual table pointer */\n"
        # The virtual destructor stays reachable: `delete p` (and a scope's end) runs the game's
        # destructor through the table, with gcc 2.9's in-charge flag (2: destroy, the native
        # delete frees). Without it a delete only freed the object, and everything its destructor
        # releases stayed in the game heap (the voice streams' Speex decoders and the engine's
        # shared objects: 0.9 MB a race, the third race entry waited for memory for good).
        for k, (ret, meth, params) in enumerate(slots, 1):
            if (meth.startswith("~") and meth[1:] == name) or (ret.strip() == "~" and meth == name):  # (VIRT reads `~X` as "~", "X")
                new_body += (f"    ~{name}() {{ const char *gt4_e = (const char *)gt4_vptr + {8 * k}; "
                             f"((void (*)(void *, int))*(void *const *)(gt4_e + 4))((char *)this + *(const short *)gt4_e, 2); }}"
                             " /* GT4 port: the game's virtual destructor */\n")
                stats["vdtor"] = stats.get("vdtor", 0) + 1
        out_text = out_text.replace(text[m.start():end + 1], text[m.start():start + 1] + new_body + "}", 1)
        for k, (ret, meth, params) in enumerate(slots, 1):
            if meth.startswith("~") or ret.strip() == "~":
                continue
            ptypes = "void *" + ("" if params in ("", "void") else ", " + params)
            # receivers may end in zero-argument calls (frames.back()->isCatch()); they are evaluated
            # more than once, which only getters tolerate
            pat = re.compile(r"(?<![\w.>])([A-Za-z_]\w*(?:\[[^\]]*\]|\s*(?:->|\.)\s*[A-Za-z_]\w*(?:\(\))?)*)\s*(->|\.)\s*" + meth + r"\s*\(")
            pos, res = 0, []
            for c in pat.finditer(out_text):
                if c.start() < pos:
                    continue
                close = match_paren(out_text, c.end() - 1)
                if close < 0:
                    continue
                args = out_text[c.end():close].strip()
                recv = c.group(1) if c.group(2) == "->" else "(&" + c.group(1) + ")"
                ent = f"((const char *)({recv})->gt4_vptr + {8 * k})"
                call = (f"(({ret} (*)({ptypes}))(*(void *const *)({ent} + 4)))"
                        f"((char *)({recv}) + *(const short *){ent}{', ' + args if args else ''})")
                res.append(out_text[pos:c.start()]); res.append(call)
                pos = close + 1
                stats["vcall"] = stats.get("vcall", 0) + 1
            res.append(out_text[pos:])
            out_text = "".join(res)
        stats["vstruct"] = stats.get("vstruct", 0) + 1
    return out_text


NATIVE_WRAPPER = re.compile(
    r'struct\s+(\w+)\s*:\s*hObject\s*\{\s*void\s*\*\s*const\s+data;\s*\1\s*\(\s*void\s*\*\s*\)\s*__asm__\s*\(\s*"_?(func_[0-9A-Fa-f]{8})"\s*\)\s*;'
    r'\s*virtual\s*~\1\s*\(\s*\)\s*;\s*\}\s*;\s*\1\s*::\s*\1\s*\(\s*void\s*\*\s*(\w+)\s*\)\s*:\s*data\s*\(\s*\3\s*\)\s*\{\s*\}')


def fix_native_wrapper(text, stats):
    """`struct M : hObject { void *const data; M(void *); virtual ~M(); }; M::M(void *v) : data(v) {}`
    over a RefCounter declared `{ int unknown0; virtual ~RefCounter(); }`: clang puts the vptr at +0,
    over the reference count, and leaves hObject's table at +4. The constructor becomes the C of
    its asm: hObject(), data at +0x10, the class's gcc 2.9 table at +4."""
    if "object wrapper" not in text:
        return text
    m = NATIVE_WRAPPER.search(text)
    if not m:
        return text
    cls, fn = m.group(1), m.group(2)
    if (cls + "__vtable") not in asm_args().SYMS:
        return text
    stats["native-wrapper"] = 1
    return "\n".join([
        f"/* GT4 port: {cls}::{cls}(void *): gcc 2.9 layout (reference count +0, vptr +4, hObject +8/+C,",
        " * data +0x10); upstream's clang class would put the vptr at +0 over the reference count. */",
        'extern "C" void func_0030A678(void *self);',
        f'extern "C" char {cls}__vtable[];',
        f'extern "C" void {fn}(char *self, void *value) {{',
        "    func_0030A678(self);",
        "    *(void **)(self + 0x10) = value;",
        f"    *(void **)(self + 4) = {cls}__vtable;",
        "}",
        "",
    ])


def name_lone_function(text, rel, stats):
    """A func_<addr>.cpp that defines its one function under another name (`void f(S *s, ...)`):
    callers name it func_<addr>, so that name becomes func_<addr> too (port_link maps the
    mangled __Z13func_<addr>... to the address)."""
    stem = Path(rel).stem
    if not re.fullmatch(r"func_[0-9A-F]{8}", stem) or stem in text:
        return text
    names, depth, last = set(), 0, 0
    for i, c in enumerate(text):
        if c == "{":
            if depth == 0:
                seg = re.sub(r"#[^\n]*|//[^\n]*|/\*.*?\*/", " ", text[last:i], flags=re.S)
                m = re.search(r"\b(\w+)\s*\(", seg)
                if ("::" not in seg and m and not re.search(r"\b(struct|class|union|namespace|enum)\b|extern\s+\"C\"\s*$", seg)
                        and m.group(1) not in ("if", "for", "while", "switch", "operator", "__attribute__")):
                    names.add(m.group(1))
            depth += 1
        elif c == "}":
            depth = max(0, depth - 1)
            if depth == 0:
                last = i + 1
        elif c == ";" and depth == 0:
            last = i + 1
    if len(names) != 1 or next(iter(names)).isupper():
        return text
    stats["lone-name"] = 1
    return f"#define {names.pop()} {stem}\n" + text


# The files under libstream/ that are not the iostream library: their `long` is the EE's 64-bit one.
# Cut to 32 bits, the clock -> date conversion gave wrong dates, strtod lost digits past the ninth, and
# the sound and movie structs below had every field after the `long` in the wrong place.
LIBSTREAM_LONG64 = {
    "func_00579BA0", "func_00579BD8",                   # date <-> seconds
    "func_0057ADE0",                                    # bit writer (replay control records)
    "func_0057ECD0",                                    # strtod
    "func_00553E38", "func_0055A748", "func_0055A790",  # movie and sound structs
}


def transform(text, is_c, rel=""):
    stats = {"label": 0, "mips": 0, "libc-decl": 0, "long": 0}
    # libstream (gcc's iostream library) overloads on long and long long separately: on the EE
    # they are distinct 64-bit types with distinct functions, which one x86 type cannot keep
    # apart. Its sources keep a 32-bit `long`; the struct typedefs come from the rewritten headers.
    if not rel.startswith("libstream/") or rel.split("/")[-1].split(".")[0] in LIBSTREAM_LONG64:
        text, stats["long"] = rewrite_long(text)
    else:
        # libstream's own 64-bit names (the inflate bit buffer) still need 64 bits
        text = re.sub(r"\btypedef (unsigned |signed )?long (U64|u64|s64|S64);",
                      r"typedef \1long long \2;", text)
        # the inflate stream's bit buffer (its first member) is 64-bit here too
        if rel.endswith("unit_005676B0/func_00572D48.cpp"):
            text = text.replace("struct S{unsigned long n;", "struct S{unsigned long long n;")
    if is_c:
        text, stats["libc-decl"] = M2C_LIBC_DECL.subn(lambda m: "/* GT4 port: dropped m2c libc decl: " + m.group(0).replace("*/", "* /") + " */", text)
    text = rewrite_asm(text, stats)
    if is_c:
        text = fix_tail_wrappers(text, stats)
    text = fix_passthrough(text, stats, is_c)
    import fix_float_wrappers
    text = fix_float_wrappers.fix(text, stats, is_c)
    # The game's setjmp (0x5A58D8) saves MIPS registers; natively it is the compiler's own
    # (paired with the native longjmp at 0x5A5930, src/game/runtime/gfx_dma.c), which has to be
    # expanded in the calling function, so the declaration becomes a macro.
    if re.search(r'__asm__\("_?func_005A58D8"\)', text):
        text = re.sub(r'[^;\n]*\bsetjmp\s*\([^;]*\)\s*__asm__\("_?func_005A58D8"\)\s*;',
                      "#define setjmp(b) __builtin_setjmp((void **)(b))", text)
        stats["setjmp"] = 1
    # The sin/cos routine 0x57D8A0 (f12 in, sin to a0, cos to a1) is declared half the time as
    # (float, float *, float *) and half as (float *, float *, float). Natively the float's slot
    # differs, so one spelling is the native's (pointers first, tools/gen_recomp.py SIG_EXTRA)
    # and the other's calls go through a shim that reorders them.
    m = re.search(r"\bvoid\s+func_0057D8A0\s*\(\s*(?:const\s+)?(?:float|f32)\s*\w*\s*,[^;()]*\)\s*;", text)
    if m:
        shim = ("\nstatic inline void gt4_sincos_fpp(float a, void *s, void *c) "
                "{ ((void (*)(void *, void *, float))func_0057D8A0)(s, c, a); }\n"
                "#define func_0057D8A0(a, s, c) gt4_sincos_fpp(a, s, c)\n")
        text = text[:m.end()] + shim + text[m.end():]
        stats["sincos-order"] = 1
    # `func_231508` (a disassembler-style short name some lifts call): the function is func_00231508
    text, n = re.subn(r"\bfunc_([0-9A-Fa-f]{6})\b", lambda m: "func_00" + m.group(1).upper(), text)
    if n:
        stats["short-names"] = stats.get("short-names", 0) + n
    if not is_c:
        text = name_lone_function(text, rel, stats)
        text = fix_native_wrapper(text, stats)
        text = fix_dtor_virtuals.fix(text, asm_args().SYMS, stats)
        text = fix_dtor_virtuals.fix_asm_dtors(text, stats)
        text = fix_dtor_virtuals.fix_handle_copy(text, stats)
        text = fix_dtor_virtuals.fix_bool_returns(text, stats)
        text = fix_pmf.fix(text, stats)
        text = fix_free.fix(text, stats)
        text = fix_out_locals.fix(text, stats, True)
        text = fix_out_locals.fix_structs(text, stats, ee_frame(rel))
        text = fix_gcc2_virtuals(text, stats)
        text = fix_ctor_struct_returns.fix(text, stats)
        text = fix_bool_members.fix(text, stats)
        # gcc's cxxabi.h (flattened into the tinfo sources): a const array member with no
        # initializer in the constructor, which g++ 2.96 accepted and clang rejects
        text = text.replace("__base_class_info const __base_info[1];", "__base_class_info __base_info[1];")
        # tinfo2.cc's __is_pointer is a clang type-trait keyword
        text = re.sub(r"\b__is_pointer\b(?=\s*\()", "gt4_tinfo_is_pointer", text)
        # g++ 2.96 used the old C++ ABI (its runtime's `__GXX_ABI_VERSION < 100` branches); clang
        # defines 1002, which would compile the new-ABI tinfo instead of the game's
        text = re.sub(r"\b__GXX_ABI_VERSION\b", "GT4_GXX_OLD_ABI_UNDEFINED", text)
        # old-ABI tinfo.h: a non-constant in-class initializer (null + 1 element)
        text = re.sub(r"static const type_info \*const nonvirtual_base_type\s*=\s*static_cast <const type_info \*> \(0\) \+ 1;",
                      "inline static const type_info *const nonvirtual_base_type = (const type_info *)sizeof(type_info);", text)
    text = fix_narrow_returns.fix(text, stats)
    # func_004AA0D0 (RGBA from floats) takes five float registers; a few sources declare the two
    # integer registers before them too, which cdecl would put first on the stack
    if re.search(r"func_004AA0D0\s*\(\s*void\s*\*", text):
        text = re.sub(r"\bfunc_004AA0D0\b", "gt4_func_004AA0D0_after_2_ptrs", text)
    # `#define free free` (newlib sources) would undo port_build.py's -Dfree=gt4libc_free.
    text = SELF_DEFINE.sub(lambda m: f"#define {m.group(1)} gt4libc_{m.group(1)}", text)
    return text, {k: v for k, v in stats.items() if v}


PORT_INCLUDE = ROOT / "src" / "game" / "include"

# Small textual fixes to upstream headers, applied after the `long` rewrite (rel path -> [(old, new)]).
HEADER_PATCHES = {
    # With `long` already 64-bit, the separate long long specialisations duplicate the long ones.
    "stl/stl_config.h": [("#     define __STL_LONG_LONG", "/* GT4 port: no __STL_LONG_LONG (long is long long) */"),
                         # `friend bool operator== <>(...)` names templates declared only after the
                         # class, which clang rejects: plain friend declarations instead
                         ("#   define __STL_NULL_TMPL_ARGS <>", "#   define __STL_NULL_TMPL_ARGS /* GT4 port: was <> */")],
}


GT4_VIRT = re.compile(r"^(\s*)virtual\s+(.+?)\b(~?\w+)\s*\((.*)\)\s*(const)?\s*;\s*/\*\s*(\d+):(.*)$")


def split_params(params):
    out, depth, cur = [], 0, ""
    for ch in params:
        if ch in "<(":
            depth += 1
        elif ch in ">)":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip()); cur = ""
        else:
            cur += ch
    if cur.strip() and cur.strip() != "void":
        out.append(cur.strip())
    return out


def gcc2_class_header(text):
    """tools/gen_headers.py's GT4_CXX classes declare the game's virtuals as C++ virtuals, which
    would give them clang's vtable pointer at +0. gcc 2.9 keeps it after the introducing class's
    fields (the header's "vptr at 0xN") with 8-byte entries { delta, index, function } after a
    first type_info entry. Each virtual becomes an inline call through that table, the class
    introducing the pointer gets it as a member, and the virtual destructors go."""
    m = re.search(r"vptr at 0x([0-9A-Fa-f]+)( \(introduced here\))?", text)
    a = text.find("#if defined(__cplusplus) && defined(GT4_CXX)")
    b = text.find("#else", a)
    if not m or a < 0 or b < 0:
        return text
    voff, intro = int(m.group(1), 16), bool(m.group(2))
    lines, out, added = text[a:b].split("\n"), [], False
    for ln in lines:
        v = GT4_VIRT.match(ln)
        if not v:
            out.append(ln)
            continue
        ind, ret, name, params, const, slot, note = v.groups()
        if intro and not added:
            out.append(f"{ind}void *gt4_vptr; /* GT4 port: gcc 2.9 vtable pointer (+0x{voff:X}) */")
            added = True
        if name.startswith("~") or ret.strip().endswith("~"):
            out.append(f"{ind}/* GT4 port: virtual {name}() (slot {slot}) dropped */")
            continue
        ps = split_params(params)
        named = ", ".join(f"{t} gt4_p{i}" for i, t in enumerate(ps))
        types = "".join(f", {t}" for t in ps)
        args = "".join(f", gt4_p{i}" for i in range(len(ps)))
        ret = ret.strip()
        call = (f"((({ret} (*)(void *{types}))*(void **)(gt4_e + 4))((char *)this + *(const short *)gt4_e{args}))")
        body = (f"{{ const char *gt4_e = *(char *const *)((const char *)this + 0x{voff:X}) + {8 * (int(slot) + 1)}; "
                f"{'return ' if ret != 'void' else ''}{call}; }}")
        out.append(f"{ind}{ret} {name}({named}){' const' if const else ''} {body}  /* {slot}:{note.rstrip()}")
    return text[:a] + "\n".join(out) + text[b:]


def build_include_tree():
    """build/game/include = upstream include/ with src/game/include laid over it. One merged tree,
    because upstream headers include their siblings by quoted relative path, which a separate
    override directory earlier on the -I list would not catch."""
    dest_root = OUT / "include"
    wanted = {}
    for base in (UPSTREAM / "include", PORT_INCLUDE):
        for path in base.rglob("*"):
            if path.is_file():
                wanted[path.relative_to(base).as_posix()] = path
    for rel, path in wanted.items():
        dest = dest_root / rel
        data = path.read_bytes()
        if path.is_relative_to(UPSTREAM) and path.suffix in (".h", ".hpp", ".inc", ""):
            text = rewrite_long(data.decode("utf-8", errors="replace"))[0]
            for old, new in HEADER_PATCHES.get(rel, ()):
                if old not in text:
                    sys.exit(f"header patch for {rel} no longer applies: {old!r}")
                text = text.replace(old, new)
            if rel.startswith("gt4/") and "GT4_CXX" in text:
                text = gcc2_class_header(text)
            data = text.encode("utf-8")
        if not dest.exists() or dest.read_bytes() != data:
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
    for dest in list(dest_root.rglob("*")):
        if dest.is_file() and dest.relative_to(dest_root).as_posix() not in wanted:
            dest.unlink()
    return len(wanted)


_asm_args = None


def ee_frame(rel):
    """The EE stack frame size of the function a source file is named after (its first
    `addiu sp, sp, -N`), 64 when it has none or is not known."""
    ca = asm_args()
    a = ca.addr_of(Path(rel).stem, rel)
    if a:
        for k in range(12):
            i = ca.w(a + k * 4)
            if i >> 16 in (0x27BD, 0x67BD) and i & 0x8000:  # addiu / daddiu sp, sp, -N
                return 0x10000 - (i & 0xFFFF)
    return 64


def asm_args():
    """tools/check_passthrough.py: argument registers each function reads, from the original asm."""
    global _asm_args
    if _asm_args is None:
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        sys.setrecursionlimit(20000)
        import check_passthrough
        _asm_args = check_passthrough
    return _asm_args


_tool_modules_cache = (0, set())


def _tool_modules():
    """tools/ modules loaded so far (cached per module count: resolving paths is slow, and a
    worker asks after every file)."""
    global _tool_modules_cache
    if _tool_modules_cache[0] != len(sys.modules):
        tools_dir = os.path.normcase(os.path.dirname(os.path.abspath(__file__)))
        found = set()
        for m in list(sys.modules.values()):
            f = getattr(m, "__file__", None)
            if f and os.path.normcase(os.path.dirname(os.path.abspath(f))) == tools_dir:
                found.add(str(Path(f).resolve()))
        _tool_modules_cache = (len(sys.modules), found)
    return _tool_modules_cache[1]


def _import_one(job):
    """Rewrite one source into build/game/src (a worker process, or inline for a few files)."""
    rel, is_c, is_override = job
    stats = {}
    if is_override:
        text = (OVERRIDES / rel).read_text(encoding="utf-8", errors="replace")
    else:
        raw = (UPSTREAM / "src" / rel).read_bytes()
        text, stats = transform(raw.decode("utf-8", errors="replace"), is_c, rel)
        if "--no-asm-args" not in sys.argv:
            text, n = asm_args().fix_text(text, is_c, rel)
            if n:
                stats["asm-args"] = n
            text, n = asm_args().fix_wide_protos(text, is_c, rel)
            if n:
                stats["wide-protos"] = n
            import float_order
            ap = asm_args()
            text = float_order.fix(text, is_c, ap.wide_defs(), ap.declarations, ap.split_params,
                                   ap.strip_comments, stats)
    dest = OUT / "src" / rel
    dest.parent.mkdir(parents=True, exist_ok=True)
    data = text.encode("utf-8")
    # Bytes, not text: a text-mode read folds CRLF and never matches, rewriting (and so
    # recompiling) every file on every import.
    wrote = not dest.exists() or dest.read_bytes() != data
    if wrote:
        dest.write_bytes(data)
    wide = sorted(asm_args().WIDE_CONFLICTS) if _asm_args is not None else []
    return rel, stats, sorted(_tool_modules()), wide, wrote


def main():
    pin, head = pinned_commit(), upstream_commit()
    if pin != head:
        sys.exit(f"third_party/gt4-decomp is at {head}, decomp.lock pins {pin}\n"
                 f"  git -C third_party/gt4-decomp fetch --depth 1 origin {pin} && git -C third_party/gt4-decomp checkout {pin}")
    if "--check" in sys.argv:
        print(f"pinned gt4-decomp {pin}: ok")
        return
    headers = build_include_tree()
    print(f"include tree: {headers} headers")
    src_out = OUT / "src"
    files, totals = {}, {"label": 0, "mips": 0, "libc-decl": 0, "long": 0, "override": 0}
    seen = set()
    # Incremental: a source's rewrite depends only on its own bytes and on the rewriting code (the
    # tables it consults come from the pinned upstream tree, never from overrides). While neither
    # changed since the last import, the previous output stands; --full redoes everything. The
    # rewriting code is every tools/ module a rewrite loaded (recorded at the end of each run).
    def file_sha(p):
        return hashlib.sha1(Path(p).read_bytes()).hexdigest() if Path(p).is_file() else None
    try:
        prev = json.loads((OUT / "manifest.json").read_text())
    except Exception:
        prev = {}
    code = prev.get("code", {})
    same_code = bool(code) and all(file_sha(f) == h for f, h in code.items())
    prev_files = prev.get("files", {}) if same_code and "--full" not in sys.argv else {}
    prev_stat = prev.get("files", {})  # hashes stand while a source's size and mtime do (no read)
    reused = 0
    jobs = []
    def walk(root, prefix=""):
        """(relative posix path, DirEntry) of every file under root: one directory listing each,
        and on Windows the entry's stat comes with it (30000 separate stats took 6 s)."""
        try:
            entries = list(os.scandir(root))
        except FileNotFoundError:
            return
        for e in entries:
            if e.is_dir(follow_symlinks=False):
                yield from walk(e.path, prefix + e.name + "/")
            else:
                yield prefix + e.name, e
    overrides = {rel for rel, _ in walk(str(OVERRIDES))}
    have_out = {rel: e.path for rel, e in walk(str(src_out))}
    held = held_sources()
    listing = [(rel, e) for rel, e in walk(str(UPSTREAM / "src"))
               if rel.endswith((".c", ".cpp")) and (rel not in held or rel in overrides)]
    for rel, dirent in sorted(listing, key=lambda x: x[0]):
        path = Path(dirent.path)
        seen.add(rel)
        st = dirent.stat()
        was = prev_stat.get(rel, {})
        if was.get("mt") == st.st_mtime_ns and was.get("sz") == st.st_size and was.get("sha1"):
            entry = {"sha1": was["sha1"]}
        else:
            entry = {"sha1": hashlib.sha1(path.read_bytes()).hexdigest()}
        entry["mt"], entry["sz"] = st.st_mtime_ns, st.st_size
        if rel in overrides:
            entry["override"] = True
            totals["override"] += 1
        elif (prev_files.get(rel, {}).get("sha1") == entry["sha1"] and not prev_files[rel].get("override")
              and rel in have_out):
            files[rel] = dict(prev_files[rel], mt=entry["mt"], sz=entry["sz"])
            for k, v in prev_files[rel].get("rewrites", {}).items():
                totals[k] = totals.get(k, 0) + v
            reused += 1
            continue
        files[rel] = entry
        jobs.append((rel, path.suffix == ".c", bool(entry.get("override"))))
    # The rewrites are per file and independent: a full re-import (any tools/ change) runs them
    # on every core. Each worker builds its own lookup tables once.
    worker_code, conflicts = set(), set()
    if len(jobs) > 400 and "--serial" not in sys.argv:
        import multiprocessing
        with multiprocessing.Pool(min(os.cpu_count() or 4, 12)) as pool:
            results = pool.imap_unordered(_import_one, jobs, chunksize=48)
            results = list(results)
    else:
        results = [_import_one(j) for j in jobs]
    # what this run (re)wrote, for tools/port_build.py --pending: it compiles just these
    written = [rel for rel, _, _, _, wrote in results if wrote]
    if written:
        with open(OUT / "pending.txt", "a", newline="\n") as f:
            f.write("".join(x + "\n" for x in written))
    for rel, stats, loaded, wide, _ in results:
        worker_code |= set(loaded)
        conflicts |= set(wide)
        if stats:
            files[rel]["rewrites"] = stats
            for k, v in stats.items():
                totals[k] = totals.get(k, 0) + v
    # Generated files whose upstream source is gone (or held back), with their objects: the link
    # takes every object under build/game/obj
    for rel, full in have_out.items():
        if rel not in seen:
            os.unlink(full)
            obj = OUT / "obj" / (rel.rsplit(".", 1)[0] + ".o")
            if obj.exists():
                obj.unlink()
    manifest = {"upstream": "https://github.com/gustavocanepa/gt4-decomp", "commit": pin, "files": files}
    # the code the rewrites ran: this script, the decomp pin and every tools/ module now loaded
    # (a run that reused everything loaded few: keep what the last run recorded)
    loaded = _tool_modules() | worker_code
    manifest["code"] = {f: file_sha(f) for f in sorted(set(code if same_code else {}) | loaded | {str(LOCK)})}
    (OUT / "manifest.json").write_text(json.dumps(manifest, indent=1, sort_keys=True))
    if _asm_args is not None:
        conflicts |= set(asm_args().WIDE_CONFLICTS)
    if conflicts:
        (OUT / "wide_conflicts.txt").write_text("\n".join(sorted(conflicts)) + "\n")
        print(f"  {len(conflicts)} functions take 64 bits where callers pass pointers: build/game/wide_conflicts.txt")
    print(f"imported {len(files)} sources from gt4-decomp {pin[:12]} ({reused} unchanged, reused): "
          f"{totals['label']} asm labels, {totals['mips']} MIPS idioms, {totals['libc-decl']} m2c libc decls, "
          f"{totals['long']} longs rewritten, "
          f"{totals['override']} overrides, {totals.get('tail', 0)} tail-call wrappers returning, {totals.get('passthrough', 0)} pass-through arguments, {totals.get('asm-args', 0)} asm argument fixes, {totals.get('native-wrapper', 0)} native wrapper ctors, {totals.get('dtor-virtuals', 0)} dtor-only virtual classes, {totals.get('asm-dtors', 0)} gcc 2.96 dtor flags, {totals.get('handle-copy', 0)} handle copy ctors, {totals.get('bool-returns', 0)} bool returns widened, {totals.get('pmf', 0)} gcc 2.96 member pointer calls, {totals.get('wide-protos', 0)} 64-bit prototype widths, {totals.get('vstruct', 0)} gcc 2.9 virtual classes ({totals.get('vcall', 0)} calls)")


if __name__ == "__main__":
    main()
