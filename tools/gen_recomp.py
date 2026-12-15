#!/usr/bin/env python3
"""Natives for stubbed PS2 functions, recompiled instruction by instruction from the executable
into C: each MIPS register is a C local, each instruction a labelled statement, branches are
gotos with the R5900's delay-slot rules (branch-likely annuls the slot when not taken), `jal`
and `jalr` are calls, an outside `j` a tail call. Covers integer code: loads and stores,
ALU ops, multiply/divide, the FPU (registers hold the float's bits; arithmetic, the
accumulator ops, compares and bc1 branches, conversions), no MMI, no jump tables, no $gp.
Float parameters and results take the function's and its callees' declared signatures (a float
travels in its own 4-byte argument slot natively; a float result comes back in st(0), so a
float-returning callee is called through a float prototype).
Anything outside that subset skips the function, which stays a stub.

Writes src/game/runtime/recomp_gen.c. Re-run after port_link.py when the stub list changes.
Usage: py -3 tools/gen_recomp.py [NAME_OR_ADDR ...]   (default: every stub)"""
import os, re, struct, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
ram = (ROOT / "build" / "core" / "ram.bin").read_bytes()
stubs = re.findall(r'gt4_unimplemented\(0x([0-9A-F]{8})u, "(\w+)"\)', (ROOT / "build" / "game" / "gen" / "stubs.c").read_text())
OUT = ROOT / "src" / "game" / "runtime" / "recomp_gen.c"
# The output is split into CHUNKS files (recomp_gen.c, recomp_gen_1.c, ...) so tools/port_link.py
# compiles them side by side: one 4 MB file took 12 s of every rebuild.
CHUNKS = 12


def is_out(f):
    return f.name.startswith("recomp_gen")


def prev_output():
    return "".join(f.read_text() for f in sorted(OUT.parent.glob("recomp_gen*.c")))


# the link drops a stub once a native exists: keep recompiling the ones this file already holds
if OUT.exists():
    have_ = {n for _, n in stubs}
    stubs += [(x, n) for n, x in re.findall(r"^/\* (\w+) \(0x([0-9A-F]{8})\) \*/$", prev_output(), re.M) if n not in have_]
CODE_LO, CODE_HI = 0x00100000, 0x00617A80  # function addresses stored as data need the native one
R = ["zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
     "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"]
ARGS = ["a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3"]
JR_RA = 0x03E00008
DATA_HI = 0x006D5E00  # end of the initialised data that holds code pointers


# natives that take floats: parameter kinds in declaration order
FSIG = {"cf_004A7844": "fff", "cf_004A7890": "fff", "cf_004A7988": "f", "cf_004A79B0": "f", "cf_004A79D8": "f"}


# indirect calls (vtable slots) that take floats, by call site: parameter kinds in declaration
# order. The callee is unknown statically, so its signature is read off the game by hand.
JALR_SIG = {
    0x0038861C: "if",  # RaceBase__initialize: a display object's vtable+0x48 (this, 200.0f)
}


_SRC = None


def fsig(name):
    """Parameter kinds of a callee: the table above, else read from its decompiled definition."""
    global _SRC
    if name in FSIG:
        return FSIG[name]
    if name[:3] == "cf_" and int(name[3:], 16) in SIG_EXTRA:
        return SIG_EXTRA[int(name[3:], 16)][1]
    if _SRC is None:
        _SRC = {p.stem: p for p in (ROOT / "build" / "game" / "src").rglob("func_*.cpp")}
    p = _SRC.get("func_" + name[3:])
    m = p and re.search(r"\b%s\s*\(([^)]*)\)\s*\{" % p.stem, p.read_text(errors="replace"))
    if not m:  # a runtime native, a .c definition, or only declarations
        k = sig(int(name[-8:], 16))
        return k[1] if k else None
    ps = [x.strip() for x in m.group(1).split(",") if x.strip() and x.strip() != "void"]
    k = "".join("f" if re.match(r"(const\s+)?(float|f32)\b[^*&]*$", x) else "i" for x in ps)
    text = m.string
    ret = text[max(text.rfind("\n", 0, m.start()), text.rfind(";", 0, m.start()), text.rfind("}", 0, m.start())) + 1:m.start()]
    ret = re.sub(r'\bextern\s*"C"|\bstatic\b|\binline\b', "", ret).strip()
    return ("i" + k) if ret and memory_return(text, ret) else k


_SIGS = None
_NATURAL = {}


def memory_return(text, ret):
    """Whether a C++ function returning `ret` returns through a hidden pointer in a0: a class
    with a constructor, defined in this source, of more than one word (g++ 2.96 returns any
    class with a constructor in memory; tools/fix_ctor_struct_returns.py gives those a
    destructor so the native ABI agrees). The caller's a0 is then that pointer and the
    declared parameters start at a1."""
    m = re.search(r"(\w+)\s*$", ret)
    if not m or "*" in ret or "&" in ret:
        return False
    name = m.group(1)
    if name in ("void", "int", "char", "short", "long", "unsigned", "signed", "float", "double", "bool"):
        return False
    import fix_ctor_struct_returns as fc
    from fix_narrow_returns import body_end
    for h in re.finditer(r"\b(?:struct|class|union)[ \t]+" + name + r"\b[^;{(]*\{", text):
        end = body_end(text, h.end() - 1)
        body = text[h.end():end - 1] if end > 0 else ""
        if re.search(r"(?<![\w~:])" + name + r"[ \t]*\(", body) and not fc._one_word(body):
            return True
    return False


def sig(addr):
    """(return kind, parameter kinds) of func_<addr>, 'f' for float and 'i' for anything else:
    a runtime native's definition, else the decomp's definition, else its most common
    declaration; None when nothing declares it."""
    global _SIGS
    if _SIGS is None:
        _SIGS = {}
        decl = re.compile(r"^([^\n;{}()#=]*?)\bfunc_([0-9A-F]{8})\s*\(([^()]*)\)\s*(?:throw\s*\(\)\s*)?([;{])", re.M)
        nat = re.compile(r"^([^\n;{}()#=]*?)\b\w+\s*\(([^()]*)\)\s*__asm__\(\"_func_([0-9A-F]{8})\"\)\s*;", re.M)

        def kinds(ret, ps):
            ret = ret.strip()
            if re.search(r"\breturn\b", ret):
                return None
            rk = "f" if re.search(r"\b(float|f32)\b", ret) and "*" not in ret and "&" not in ret else "i"
            ps = [x.strip() for x in ps.split(",") if x.strip() and x.strip() != "void"]
            if "..." in ps:
                return None
            return rk, "".join("f" if re.match(r"(const\s+)?(float|f32)\b[^*&]*$", x) else "i" for x in ps)

        def wkinds(ret, ps, alias=None):
            """kinds() with 64-bit integers as 'w': the return kind, then the parameters
            (alias: a file's own typedef names for 64-bit integers, as U64 or DItype)"""
            k = kinds(ret, ps)
            if not k:
                return None
            ps = [x.strip() for x in ps.split(",") if x.strip() and x.strip() != "void"]
            wide = lambda x: bool(WIDE_T.search(x.split("=")[0]) or (alias and alias.search(x.split("=")[0]))) and "*" not in x
            return ("w" if wide(ret.strip()) else k[0]) + "".join("w" if c == "i" and wide(x) else c for c, x in zip(k[1], ps))
        votes, wvotes = {}, {}
        for f in (ROOT / "src" / "game" / "runtime").glob("*.c"):
            if is_out(f):
                continue  # this generator's own prototypes say nothing about the callee
            for ret, ps, a in nat.findall(f.read_text(errors="replace")):
                k = kinds(ret, ps)
                if k:
                    _SIGS[int(a, 16)] = k
                    _WSIGS[int(a, 16)] = wkinds(ret, ps)
        wide_td = re.compile(r"typedef\s+(?:unsigned\s+|signed\s+)?long\s+long(?:\s+int)?\s+(\w+)\s*;")
        for f in (ROOT / "build" / "game" / "src").rglob("*.c*"):
            text = f.read_text(errors="replace")
            td = [n for n in wide_td.findall(text) if not WIDE_T.search(n)]
            alias = re.compile(r"\b(%s)\b" % "|".join(td)) if td else None
            for ret, a, ps, end in decl.findall(text):
                if not ret.strip():
                    continue  # a call statement
                if re.search(r"\bstatic\b", ret):
                    continue  # a file's own wrapper (port_import's float-order ones take the EE order), not the function
                k = kinds(ret, ps)
                if not k:
                    continue
                a = int(a, 16)
                wk = wkinds(ret, ps, alias)
                if f.suffix == ".cpp" and memory_return(text, ret):
                    k, wk = (k[0], "i" + k[1]), wk and wk[0] + "i" + wk[1:]
                if end == "{":
                    _SIGS.setdefault(a, k)
                    if f.stem == f"func_{a:08X}":
                        _WSIGS[a] = wk  # the function's own file, not a caller's inline wrapper of it
                    else:
                        _WSIGS.setdefault(a, wk)
                else:
                    votes.setdefault(a, {}).setdefault(k, 0)
                    votes[a][k] += 1
                    wvotes.setdefault(a, {}).setdefault(wk, 0)
                    wvotes[a][wk] += 1
        # named functions (SPEC_DATABASE__RaceSpec__setCourse): their 64-bit parameters only
        try:
            import port_link
            names = {k: v[0] for k, v in port_link.symbol_addrs().items() if v[1] == "func"}
        except Exception:
            names = {}
        named = re.compile(r"^([^\n;{}()#=]*?)\b([A-Za-z]\w*__\w+)\s*\(([^()]*)\)\s*(?:throw\s*\(\)\s*)?(?:__asm__\([^)]*\)\s*)?([;{])", re.M)
        nwvotes, nfvotes = {}, {}
        for f in (ROOT / "build" / "game" / "src").rglob("*.c*"):
            for ret, n, ps, end in named.findall(f.read_text(errors="replace")):
                if not ret.strip() or n not in names:
                    continue
                if re.search(r"\bstatic\b", ret):
                    continue  # a file's own wrapper (SePlayer__Play's in SystemSoundPlay.cpp), not the function
                wk = wkinds(ret, ps)
                if wk:
                    v = nwvotes.setdefault(names[n], {})
                    v[wk] = v.get(wk, 0) + (100 if end == "{" else 1)
                # and their float parameters (AutomaticFader__fadein(float): RaceDisplay::initialize
                # loads f12 for it), when only named declarations exist
                k = kinds(ret, ps)
                if k and "f" in k[0] + k[1]:
                    if f.suffix == ".cpp" and memory_return(f.read_text(errors="replace"), ret):
                        k = (k[0], "i" + k[1])
                    v = nfvotes.setdefault(names[n], {})
                    v[k] = v.get(k, 0) + (100 if end == "{" else 1)
        for a, v in votes.items():
            _SIGS.setdefault(a, max(v.items(), key=lambda x: x[1])[0])
        for a, v in wvotes.items():
            _WSIGS.setdefault(a, max(v.items(), key=lambda x: x[1])[0])
        for a, v in nwvotes.items():
            _WSIGS.setdefault(a, max(v.items(), key=lambda x: x[1])[0])
        for a, v in nfvotes.items():
            _SIGS.setdefault(a, max(v.items(), key=lambda x: x[1])[0])
        _WSIGS.update(WSIG_EXTRA)
        _NATURAL.update(_SIGS)  # what the sources say, before the tables below override it
        _SIGS.update(SIG_EXTRA)
    return _SIGS.get(addr)


# float signatures (return kind, parameter kinds in declaration order) that no declaration gives
# correctly, read off the MIPS: which of a0.. / f12.. the function reads, and its C callers' order
SIG_EXTRA = {
    # vertex-stream unpackers func_0049DA60 (game_native.c) tail-calls with a scale read from the
    # stream header in f12: (target, data, count, count2, scale)
    0x0049DCB0: ("i", "iiiif"), 0x0049DB08: ("i", "iiiif"),
    # the VU0 sin/cos family (asm): the angle in f12 goes down to func_004A7350, the results come back in vf1
    0x004A7350: ("i", "f"), 0x004A7438: ("i", "f"), 0x004A5ED8: ("f", "f"),
    # GT4_Motion__PlayList__getElement (a .c override by that name, which sig() cannot see): the time
    # in f12 goes straight on to find_segment_const_2; func_0042C348 must pass it or every motion
    # past its first segment (the licence-result camera after 5 s) is evaluated off its curves' ends
    0x0042A3D8: ("i", "if"),
    # func_0042C348 (motion evaluation by time t and frame position p): its C callers pass
    # (motion, index, target, t, p); t in f12 goes on to getElement untouched
    0x0042C348: ("i", "iiiff"),
    # RaceCarModel__virtual_34 (car slot 0x118, the reflected car's placement): (self, t); t in f12
    # goes on to func_004596A8 and the state getter. Called from render_reflection_cars.
    0x003905B0: ("i", "if"),
    # CarGeometry's getters forward to the NormalCarGeometry virtual with f12 untouched: it is
    # an angle argument where that implementation (or what it calls first) reads f12
    0x0038DCD8: ("i", "i"),  # CarGeometry__GetNumCrew
    0x0038DD08: ("f", "if"),  # CarGeometry__GetSeatPosition_X
    0x0038DD38: ("f", "if"),  # CarGeometry__GetSeatPosition_Y
    0x0038DD68: ("f", "if"),  # CarGeometry__GetSeatPosition_Z
    0x0038DD98: ("f", "if"),  # CarGeometry__GetOppositeSeatPosition_X
    0x0038DDC8: ("f", "if"),  # CarGeometry__GetOppositeSeatPosition_Y
    0x0038DDF8: ("f", "if"),  # CarGeometry__GetOppositeSeatPosition_Z
    0x0038DE28: ("f", "if"),  # CarGeometry__GetStepPosition_X
    0x0038DE58: ("f", "if"),  # CarGeometry__GetStepPosition_Y
    0x0038DE88: ("f", "if"),  # CarGeometry__GetStepPosition_Z
    0x0038DEB8: ("f", "if"),  # CarGeometry__GetSteeringWheelCenter_X
    0x0038DEE8: ("f", "if"),  # CarGeometry__GetSteeringWheelCenter_Y
    0x0038DF18: ("f", "if"),  # CarGeometry__GetSteeringWheelCenter_Z
    0x0038DF48: ("f", "i"),  # CarGeometry__GetSteeringWheelNormal_X
    0x0038DF78: ("f", "i"),  # CarGeometry__GetSteeringWheelNormal_Y
    0x0038DFA8: ("f", "i"),  # CarGeometry__GetSteeringWheelNormal_Z
    0x0038DFD8: ("f", "i"),  # CarGeometry__GetSteeringWheelRadius
    0x0038E008: ("f", "i"),  # CarGeometry__GetShiftPosition_X
    0x0038E038: ("f", "i"),  # CarGeometry__GetShiftPosition_Y
    0x0038E068: ("f", "i"),  # CarGeometry__GetShiftPosition_Z
    0x0038E098: ("f", "i"),  # CarGeometry__GetSideBrakePosition_X
    0x0038E0C8: ("f", "i"),  # CarGeometry__GetSideBrakePosition_Y
    0x0038E0F8: ("f", "i"),  # CarGeometry__GetSideBrakePosition_Z
    0x0038E158: ("f", "i"),  # CarGeometry__GetBackmirrorPosition_X
    0x0038E228: ("f", "i"),  # CarGeometry__GetBackmirrorPosition_Y
    0x0038E300: ("f", "i"),  # CarGeometry__GetBackmirrorPosition_Z
    0x0038E3D8: ("f", "i"),  # CarGeometry__GetChairAngle
    0x0038E468: ("f", "i"),  # CarGeometry__GetShiftLength
    0x0038E498: ("f", "i"),  # CarGeometry__GetSideBrakeLength
    0x0038E4F8: ("f", "i"),  # CarGeometry__GetFixedLeftHandlePosition_X
    0x0038E528: ("f", "i"),  # CarGeometry__GetFixedLeftHandlePosition_Y
    0x0038E558: ("f", "i"),  # CarGeometry__GetFixedLeftHandlePosition_Z
    0x0038E588: ("f", "i"),  # CarGeometry__GetFixedRightHandlePosition_X
    0x0038E5B8: ("f", "i"),  # CarGeometry__GetFixedRightHandlePosition_Y
    0x0038E5E8: ("f", "i"),  # CarGeometry__GetFixedRightHandlePosition_Z
    0x0038E618: ("f", "i"),  # CarGeometry__GetFixedLeftHandleVector_X
    0x0038E648: ("f", "i"),  # CarGeometry__GetFixedLeftHandleVector_Y
    0x0038E678: ("f", "i"),  # CarGeometry__GetFixedLeftHandleVector_Z
    0x0038E6A8: ("f", "i"),  # CarGeometry__GetFixedRightHandleVector_X
    0x0038E6D8: ("f", "i"),  # CarGeometry__GetFixedRightHandleVector_Y
    0x0038E708: ("f", "i"),  # CarGeometry__GetFixedRightHandleVector_Z
    0x00498F88: ("i", "ifii"),      # (grid cell, t in f12, a1, a2): func_00454C58's order
    0x003CD188: ("i", "iiiiiif"),   # Pitmen::initCamera: a0..a3, t0, t1 and f12
    0x0057D8A0: ("i", "iif"),       # sin/cos(s *, c *, angle): port_import shims the other spelling
    0x00344C08: ("f", "ii"),        # never reads f12 (callers leave one there)
    # Vec func_00421DF8(m, x, y, z): Vec has a copy constructor, so the result goes through a
    # hidden pointer in a0 (the EE callers read it back from there) and m comes in a1
    0x00421DF8: ("i", "iifff"),
    0x003CFA98: ("i", "iiif"),
    0x003934A0: ("i", "iiiff"),     # RaceSoundPlay(SePlayer&, SystemSoundEffect, int, float, float) (GT HD)      # Pitmen::update(int, DynamicsConductor*, float) (GT HD)
    0x003D6D30: ("i", "if"),        # data-only (a vtable slot): RaceCarModel::virtual_02 calls it fn(this, dt)
    # RacePS2Base::render_cars(buf, aux, view, car, t): reads t0 (only cars with that index, -1 all)
    # and f12 (the frame time); func_0033EAB8 calls it through the vtable in this order
    0x00340950: ("i", "iiiiif"),
    # Worked out from the code alone these got eight integer slots before their floats, while
    # their C callers declare exactly the integers the code reads: the floats came in from the
    # wrong stack slots (check_synth_callers.py)
    0x00121DD0: ("i", "iiiiff"),    # func_001226C8: (obj, i, callback, entry, f12, f13)
    0x0038E7F8: ("i", "iiif"),      # RacePS2Base::render_reflection_cars: (ctx, env, tex, f12)
    0x0049F658: ("i", "fff"),       # func_0049F7A0: (x, y, z)
    # Leaf float(float) functions whose result is f0: worked out from the code alone they returned
    # v0 (an int), and their callers lost the result. 4A8AD0 / 4A8BB0 are a fast log / exp: the
    # race's colour LUT (a gamma 0.82 curve) came out as an identity and the race drew too dark
    0x004A8AD0: ("f", "f"),         # ln(x)
    0x004A8BB0: ("f", "f"),         # exp(x)
    0x004729D0: ("f", "f"),         # x * 0.98618
    0x004729E8: ("f", "f"),         # x * 0.73550
    # ComputeSlowEnemyBoost / ComputeFastEnemyRestrain (fade, car, laps, distance): the rival's speed
    # factor, a float in f0. Returned as an int it left their caller a NaN, so the pace car's step
    # went to -8e36: licences B-5, B-10 and B-15 failed at once, then hung
    0x00365688: ("f", "iiif"), 0x00365718: ("f", "iiif"),
    # (owner, position, index): a weight, exp()'s f0 handed straight on. func_00451AB0 multiplies by it
    0x004522D8: ("f", "iii"),
}
# Signatures this generator worked out itself (tools/recomp_synth_sigs.json, rewritten by each
# run): a function whose code reads f12.. while no declaration gives it float parameters (the
# decomp dropped a float that passes through a wrapper: func_0039CDA8(self, on) hands f12, the
# fade time, to AutomaticFader::fadein). Such a function is recompiled from the EE code with
# its declared integers first and the floats after them, and its callers here pass them so.
# soft-float routines whose native version returns a double: dpadd, dpsub, dpmul, dpdiv, fptodp, litodp
DP_DOUBLE_RET = {0x0057F578, 0x0057FA38, 0x0057F8B8, 0x0057F768, 0x0057FB50, 0x0057FB88}
SYNTH_FILE = Path(__file__).resolve().parent / "recomp_synth_sigs.json"
try:
    SYNTH = {int(k, 16): tuple(v) for k, v in __import__("json").loads(SYNTH_FILE.read_text()).items()}
except Exception:
    SYNTH = {}
def _synth_still_needed(a):
    # a definition that now takes floats itself (tools/fix_float_wrappers.py gave func_00421D30
    # func_004875B0's (q, out, tx, ty, tz)) says it better than a signature worked out earlier
    d = fsig(f"cf_{a:08X}")
    return not (d and "f" in d)


def load_synth():
    """SYNTH's rows into SIG_EXTRA. Called from main(), once the module is fully defined: at import
    time the signature table build reached names defined further down (WSIG_EXTRA, _WSIGS), the
    exception was swallowed, and a half-built table stayed behind, so sinf / tanf read as
    unknown and a different set of functions translated on each run (240 / 173 stubs)."""
    sig(0)  # builds _NATURAL
    for a, v in list(SYNTH.items()):
        if a in SIG_EXTRA:
            continue
        # A row is only for a function nothing declares with floats. Once a declaration gives the
        # floats, native callers pass them in its order, so the row (floats after all eight integer
        # slots) would make the recompiled body read them from the wrong slots: atan's core
        # (0x57D008, float(float)) took a stack word as its argument and every atan2 was wrong.
        d = fsig(f"cf_{a:08X}")
        if d and "f" in d and d != v[1]:
            del SYNTH[a]
            continue
        # the return kind the decomp's declarations give wins over the one stored with the row: a
        # row made while no declaration was known says 'i' for a function that returns a float,
        # and its callers then took the call as returning an integer (the float left on the x87
        # stack at every call, which ends in a stack overflow and QNaNs, and f0 lost)
        nat = _NATURAL.get(a)
        rk = nat[0] if nat and nat[0] == "f" else v[0]
        SIG_EXTRA[a] = (rk, v[1])
        if _SIGS is not None:
            _SIGS[a] = (rk, v[1])


WANT = {}  # address -> float registers it needs, noted where a translation gave up for lack of a signature
# for these, float registers a caller leaves set beyond the signature's are not arguments


# functions nothing declares whose 64-bit parameters the code shows (return kind, parameters)
WSIG_EXTRA = {
    0x00395078: "iiw",  # (course, course code): RaceBase__initialize passes ld 0x78, handed on to setCourse
    # (info, course code) tail-called on to RaceSpec::setCourse: as int the code lost its table word
    # (0x22), IsExistID refused it and the race kept the default course (Swiss Alps raced Tsukuba)
    0x003BB4E8: "iiw",  # RaceInformation::setCourseCode
    0x003D5B88: "iiw",  # RaceNetRallyBattleInformation virtual 03 (the same forwarder, ICF-named)
    # the camera-cut snapshot (old frame's RGB into the buffers' alpha): t3 is the SCISSOR_2 value;
    # cut to 32 bits its SCY1 was 0, one row of pages got copied and the crossfade showed garbage
    0x004A9470: "iiiiiiiiw",
}


WIDE_T = re.compile(r"\b(long\s+long|s64|u64|__int64|int64_t|uint64_t)\b")
_WSIGS = {}


def wsig(addr):
    """The return kind, then the parameter kinds, of func_<addr> with 64-bit integers as 'w'
    (one EE register, two cdecl slots natively); None when nothing declares it."""
    sig(addr)
    return _WSIGS.get(addr)


class Skip(Exception):
    pass


def w(a):
    return struct.unpack_from("<I", ram, a)[0]


def s16(x):
    return x - 0x10000 if x & 0x8000 else x


def function_starts():
    """Every jal target in the code, plus the symbol table's functions: where a `j` leaves."""
    starts = set()
    for a in range(CODE_LO, CODE_HI, 4):
        i = w(a)
        if i >> 26 == 3:
            starts.add(((a + 4) & 0xF0000000) | ((i & 0x03FFFFFF) << 2))
    try:
        import port_link
        for k, v in port_link.symbol_addrs().items():
            if v[1] == "func":
                starts.add(v[0])
    except Exception:
        pass
    # functions only ever reached by a tail `j` are in neither: the decomp's own files name them
    for p in (ROOT / "build" / "game" / "src").rglob("func_????????.c*"):  # .c and .cpp alike
        try:
            starts.add(int(p.stem[5:], 16))
        except ValueError:
            pass
    return starts


STARTS = function_starts()

BRANCH = {  # op -> (likely, condition template)
    0x04: (False, "{s} == {t}"), 0x05: (False, "{s} != {t}"), 0x06: (False, "{s} <= 0"), 0x07: (False, "{s} > 0"),
    0x14: (True, "{s} == {t}"), 0x15: (True, "{s} != {t}"), 0x16: (True, "{s} <= 0"), 0x17: (True, "{s} > 0"),
}
REGIMM = {0x00: (False, "{s} < 0"), 0x01: (False, "{s} >= 0"), 0x02: (True, "{s} < 0"), 0x03: (True, "{s} >= 0")}


def branch_info(a):
    """(kind, target, likely, cond-template) for a control-transfer instruction, else None."""
    i = w(a)
    op, rs, rt = i >> 26, (i >> 21) & 31, (i >> 16) & 31
    if op in BRANCH:
        lk, c = BRANCH[op]
        return ("b", a + 4 + s16(i & 0xFFFF) * 4, lk, c)
    if op == 0x01 and rt in REGIMM:
        lk, c = REGIMM[rt]
        return ("b", a + 4 + s16(i & 0xFFFF) * 4, lk, c)
    if op == 0x01:
        raise Skip(f"regimm {rt:#x}")
    if op == 0x11 and rs == 8:  # bc1f / bc1t / bc1fl / bc1tl
        if rt > 3:
            raise Skip("fpu branch")
        return ("b", a + 4 + s16(i & 0xFFFF) * 4, bool(rt & 2), "fcc" if rt & 1 else "!fcc")
    if op in (0x02, 0x03):
        return ("j" if op == 2 else "jal", ((a + 4) & 0xF0000000) | ((i & 0x03FFFFFF) << 2), False, None)
    if op == 0 and (i & 63) == 0x08:
        return ("jr", 31 if rs == RA_ALIAS[0] else rs, False, None)
    if op == 0 and (i & 63) == 0x09:
        return ("jalr", rs, False, None)
    return None


def _fp_rw(i):
    """(float registers read, float registers written) by one instruction."""
    op, rs, rt, rd, sa, fn = i >> 26, (i >> 21) & 31, (i >> 16) & 31, (i >> 11) & 31, (i >> 6) & 31, i & 63
    if op == 0x31:
        return (), (rt,)
    if op == 0x39:
        return (rt,), ()
    if op != 0x11:
        return (), ()
    if rs == 0:
        return (rd,), ()
    if rs == 4:
        return (), (rd,)
    if rs == 0x14:
        return (rd,), (sa,)
    if rs != 0x10:
        return (), ()
    fs, ft, fd = rd, rt, sa
    if fn in (0, 1, 2, 3, 0x16, 0x1C, 0x1D, 0x28, 0x29):
        return (fs, ft), (fd,)
    if fn in (4, 5, 6, 7, 0x24):
        return (fs,), (fd,)
    if fn in (0x18, 0x19, 0x1A, 0x1E, 0x1F) or fn >= 0x30:
        return (fs, ft), ()
    return (fs, ft), (fd,)


def f0_read_after(call_addr):
    """Does the code after the call at call_addr read f0 before writing it (the callee returns a
    float)? Followed in a straight line to the next control transfer and its delay slot."""
    a = call_addr + 8
    for _ in range(64):
        try:
            bi = branch_info(a)
        except Skip:
            return False
        rd_, wr_ = _fp_rw(w(a + 4) if bi else w(a))
        if bi:
            return 0 in rd_
        if 0 in rd_:
            return True
        if 0 in wr_:
            return False
        a += 4
    return False


_FARGS = {}


def fargs_read(start, depth=0):
    """(argument float registers f12..f19 the function at `start` reads before writing them,
    certain): followed along every path, and into the functions it calls while a register is
    still as the caller left it. Not certain when such a register is still unwritten at a call
    through a pointer (the target may be what reads it) or the walk gives up."""
    if start in _FARGS:
        return _FARGS[start]
    _FARGS[start] = ((), True)  # recursion: nothing new on the way back in
    reads, certain = set(), True
    ARGF = frozenset(range(12, 20))
    seen, work = set(), [(start, frozenset())]

    def step(a, written):
        rd_, wr_ = _fp_rw(w(a))
        for f in rd_:
            if f in ARGF and f not in written:
                reads.add(f)
        return written | (frozenset(wr_) & ARGF)
    n = 0
    while work:
        a, written = work.pop()
        while True:
            if (a, written) in seen or not (CODE_LO <= a < CODE_HI):
                break
            seen.add((a, written))
            n += 1
            if n > 20000 or (a != start and a in STARTS and False):
                certain = False
                work = []
                break
            try:
                bi = branch_info(a)
            except Skip:
                bi = None
            if bi is None:
                written = step(a, written)
                a += 4
                continue
            kind, tgt = bi[0], bi[1]
            written = step(a + 4, written)  # the delay slot
            if kind == "b":
                work.append((tgt, written))
                a += 8
                continue
            if kind in ("jal", "j") and (kind == "jal" or tgt in STARTS):
                if written != ARGF and depth < 12:
                    sub, sc = fargs_read(tgt, depth + 1)
                    if len(sub) > 4:
                        sub = ()  # a variadic function spilling f12..f19: not parameters it was given
                    reads.update(f for f in sub if f not in written)
                    certain = certain and sc
                elif written != ARGF:
                    certain = False
                if kind == "j":
                    break
                written = ARGF  # caller-saved: not the caller's values after a call
                a += 8
                continue
            if kind == "j":
                a = tgt
                continue
            if kind == "jalr":
                if not ({12, 13} <= written):
                    certain = False
                written = ARGF
                a += 8
                continue
            break  # jr: a return (or a jump table: its cases are branch targets of nothing here)
    _FARGS[start] = (tuple(sorted(reads)), certain)
    return _FARGS[start]


# a hand-written leaf that keeps its return address in another register (`daddu t2, ra, zero` first,
# `jr t2` last, a jal between): that register's number while such a function is translated
RA_ALIAS = [None]


def ra_alias(start):
    i = w(start)
    if i >> 26 == 0 and (i & 63) in (0x21, 0x25, 0x2D) and (i >> 21) & 31 == 31 and (i >> 16) & 31 == 0:
        r = (i >> 11) & 31
        if r in range(8, 16) or r in (24, 25):  # a caller-saved temporary nothing else here may write
            for a in range(start + 4, start + 0x400, 4):
                j = w(a)
                op = j >> 26
                if op == 0 and (j & 63) == 0x08:
                    return r if (j >> 21) & 31 == r else None
                if op == 0 and (j >> 11) & 31 == r and (j & 63) not in (0x08, 0x18, 0x19, 0x1A, 0x1B):
                    return None
                if op in (0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x19, 0x20, 0x21, 0x23, 0x24, 0x25, 0x37) and (j >> 16) & 31 == r:
                    return None
    return None


def jump_table(a):
    """The targets of the `jr <reg>` at a, when it is a switch: `sltiu _, idx, N` ... `lui x, HI`
    ... `lw reg, LO(x)` in the instructions before it (N words of code addresses at HI:LO)."""
    reg = (w(a) >> 21) & 31
    lo = hi = n = None
    for b in range(a - 4, a - 60, -4):
        i = w(b)
        op = i >> 26
        if lo is None:
            if op == 0x23 and ((i >> 16) & 31) == reg:
                lo = s16(i & 0xFFFF)
        elif hi is None:
            if op == 0x0F:
                hi = i & 0xFFFF
        elif op == 0x0B:
            n = i & 0xFFFF
            break
    if hi is not None and lo is not None and n is None:
        # no bound in reach (the range check is further up): take entries while they are labels
        # inside this function, which case addresses are and the data after the table is not
        base = (hi << 16) + lo
        tbl = []
        fn_lo = max(x for x in STARTS if x <= a)
        fn_hi = min([x for x in STARTS if x > a] + [CODE_HI])
        while len(tbl) < 512:
            t = w(base + 4 * len(tbl))
            if t & 3 or not fn_lo <= t < fn_hi:
                break
            tbl.append(t)
        if len(tbl) >= 2:
            return tbl
    if n is None or not 0 < n <= 512:
        raise Skip("jump table")
    base = (hi << 16) + lo
    tbl = [w(base + 4 * k) for k in range(n)]
    if any(t & 3 or not CODE_LO <= t < CODE_HI for t in tbl):
        raise Skip("jump table")
    return tbl


def discover(start):
    """Addresses of the function's instructions (reachable from start) and its branch targets."""
    seen, targets, work = set(), set(), [start]
    while work:
        a = work.pop()
        while a not in seen:
            if len(seen) > 4000:
                raise Skip("too long")
            seen.add(a)
            b = branch_info(a)
            if b is None:
                a += 4
                continue
            kind, tgt = b[0], b[1]
            seen.add(a + 4)  # delay slot
            if kind == "b":
                targets.add(tgt)
                work.append(tgt)
                if b[2]:
                    targets.add(a + 8)
                a += 8
            elif kind == "j":
                if tgt not in STARTS or tgt == start:
                    targets.add(tgt)
                    work.append(tgt)
                break
            elif kind == "jr":
                if tgt != 31:
                    for t in jump_table(a):
                        targets.add(t)
                        work.append(t)
                break
            else:  # jal / jalr fall through after the call
                a += 8
    return seen, targets


STK64_LIST = []
# Only func_4A81A8 (the tile-pass header builder: its sd/ld of the packed scissor at sp+0x50 lost
# the row count) and func_4A9470 (the camera-cut snapshot: the same scissor at sp+0x38) for now:
# enabled for every function, the race hangs at ~50 s; bisect pending.
STK64_ON = {0x4A81A8, 0x4A9470}
STK64_LO, STK64_HI = [int(x, 16) for x in os.environ["GT4GEN_STK64"].split(",")] if "GT4GEN_STK64" in os.environ else (1, 0)


def stk64(start):
    """64-bit stack spills (sd/ld of a tracked register at sp): GT4GEN_STK64=lo,hi bisects by function."""
    if start not in STK64_LIST:
        STK64_LIST.append(start)
    return STK64_LO <= start <= STK64_HI or ("GT4GEN_STK64" not in os.environ and start in STK64_ON)


def translate(start):
    RA_ALIAS[0] = ra_alias(start)
    seen, targets = discover(start)
    lines, calls, codeptrs = [], set(), set()
    # registers whose 64-bit value can reach memory (sd/sdl off the stack): their high half is
    # tracked in h_<reg>, sign-extended by 32-bit writes and copied by 64-bit moves
    S64 = set()
    Q = set()
    wo = wsig(start)
    if wo and "f" not in wo:  # this function's own 64-bit parameters and result
        for n, c in enumerate(wo[1:9]):
            if c == "w":
                S64.add(R.index(ARGS[n]))
        if wo[0] == "w":
            S64.add(2)
    for a in seen:
        if (w(a) >> 26) == 3 and ((w(a) & 0x3FFFFFF) << 2) in DP_DOUBLE_RET:
            S64.add(2)  # a soft-float result is 64 bits in $v0
    for a in seen:
        i = w(a)
        if (i >> 26) in (0x3F, 0x2C, 0x2D) and ((i >> 21) & 31) != 29 and (i >> 16) & 31:
            S64.add((i >> 16) & 31)
        if (i >> 26) in (0x1A, 0x1B, 0x2C, 0x2D) and (i >> 16) & 31:  # ldl/ldr/sdl/sdr carry all 64 bits
            S64.add((i >> 16) & 31)
        if i >> 26 == 0 and (i & 63) in (0x3E, 0x3F) and (i >> 16) & 31:  # dsrl32/dsra32 read the high half
            S64.add((i >> 16) & 31)
        if i >> 26 == 0 and (i & 63) == 0x3C and (i >> 11) & 31:  # dsll32 writes it
            S64.add((i >> 11) & 31)
        if i >> 26 == 0 and (i & 63) in (0x38, 0x3A, 0x3B, 0x14, 0x16, 0x17):  # dsll/dsrl/dsra(v): all 64 bits of both
            for r in ((i >> 11) & 31, (i >> 16) & 31):
                if r:
                    S64.add(r)
        if i >> 26 == 0x37 and ((i >> 21) & 31) != 29 and (i >> 16) & 31:  # ld: a 64-bit value
            S64.add((i >> 16) & 31)
        if i >> 26 == 0x12 and ((i >> 21) & 31) in (1, 5) and (i >> 16) & 31:  # qmfc2 / qmtc2: 128-bit GPR
            S64.add((i >> 16) & 31)
            Q.add((i >> 16) & 31)
        if mmi_parallel(i):
            for r in ((i >> 21) & 31, (i >> 16) & 31, (i >> 11) & 31):
                if r and r != 29:
                    S64.add(r)
                    Q.add(r)
        if i >> 26 in (0x1E, 0x1F) and (i >> 16) & 31:  # lq / sq: all 128 bits (upper 64 in q_<reg>)
            S64.add((i >> 16) & 31)
            Q.add((i >> 16) & 31)
        if i >> 26 == 3:  # a callee's 64-bit parameters and result
            k = wsig((i & 0x3FFFFFF) << 2)
            if k and "f" not in k:
                for n, c in enumerate(k[1:9]):
                    if c == "w":
                        S64.add(R.index(ARGS[n]))
                if k[0] == "w":
                    S64.add(2)
    while True:
        n = len(S64)
        for a in seen:
            i = w(a)
            # a tracked destination's high half comes from its sources' high halves
            if i >> 26 == 0 and (i & 63) in (0x24, 0x25, 0x26, 0x27, 0x2C, 0x2D, 0x2E, 0x2F) and (i >> 11) & 31 in S64:
                for r in ((i >> 21) & 31, (i >> 16) & 31):
                    if r:
                        S64.add(r)
            if i >> 26 == 0 and (i & 63) in (0x0A, 0x0B) and (i >> 11) & 31 in S64 and (i >> 21) & 31:
                S64.add((i >> 21) & 31)
            if (i >> 26) in (0x0D, 0x0E, 0x18, 0x19) and (i >> 16) & 31 in S64 and (i >> 21) & 31:
                S64.add((i >> 21) & 31)
        if len(S64) == n:
            break
    S64.discard(29)

    def H_V0():
        return " h_v0 = v0 >> 31;" if 2 in S64 else ""

    def h(r):
        return "0" if r == 0 else (f"h_{R[r]}" if r in S64 else f"({R[r]} >> 31)")
    used_f, fw, fdirty = set(), set(), set()
    SA = set()  # EE stack-argument slots (8 bytes each above the frame): parameters sa0..
    vu = [False]  # VU0 macro mode used: vf[32][4], vacc, vq declared

    def vu0(i, A, off, rs_):
        """C for one COP2 (VU0 macro mode) instruction: vf registers are float[4] (x y z w),
        writes go through the dest mask, vf0 stays (0, 0, 0, 1)."""
        op = i >> 26
        ft, fs, fd = (i >> 16) & 31, (i >> 11) & 31, (i >> 6) & 31
        if op in (0x36, 0x3E):  # lqc2 / sqc2
            if rs_ == 29 and off >= frame[0]:
                raise Skip("stack argument")
            q = f"((char *)({A} + {off}))"  # unmasked, as lq/sq (a native caller's vector may be unaligned)
            if op == 0x36:
                return f"__builtin_memcpy(vf[{ft}], {q}, 16);" if ft else ""
            return f"__builtin_memcpy({q}, vf[{ft}], 16);"
        top = (i >> 21) & 31
        if not top & 0x10:  # transfers
            r = ft
            if top == 1:  # qmfc2 rt, vfs: the GPR gets all 128 bits
                if r == 0:
                    return ""
                return (f"__builtin_memcpy(&{R[r]}, &vf[{fs}][0], 4); __builtin_memcpy(&h_{R[r]}, &vf[{fs}][1], 4); "
                        f"__builtin_memcpy(q_{R[r]}, &vf[{fs}][2], 8);")
            if top == 5:  # qmtc2 rt, vfd
                if fs == 0:
                    return ""
                if r == 0:
                    return f"__builtin_memset(vf[{fs}], 0, 16);"
                return (f"__builtin_memcpy(&vf[{fs}][0], &{R[r]}, 4); __builtin_memcpy(&vf[{fs}][1], &h_{R[r]}, 4); "
                        f"__builtin_memcpy(&vf[{fs}][2], q_{R[r]}, 8);")
            if top in (2, 6) and fs == 18:  # cfc2 / ctc2 rt, vi18: the clip flag
                if top == 2:
                    return f"{R[r]} = (int)gt4_vu0_clip;" + (f" h_{R[r]} = 0;" if r in S64 else "") if r else ""
                return f"gt4_vu0_clip = (unsigned){rv(r)} & 0xFFFFFF;"
            raise Skip(f"cop2 transfer {top:#x}")
        mask = [(i >> (24 - k)) & 1 for k in range(4)]  # x y z w = bits 24..21
        fn = i & 63

        def put(dst, vals):
            """write lane values to dst under the mask (all computed first: dst may be a source)"""
            if dst == "vf[0]":
                return ""
            calc = " ".join(f"t[{k}] = {vals[k]};" for k in range(4) if mask[k])
            st = " ".join(f"{dst}[{k}] = t[{k}];" for k in range(4) if mask[k])
            return "{ float t[4]; " + calc + " " + st + " }"

        def S(k): return f"vf[{fs}][{k}]"
        def T(k): return f"vf[{ft}][{k}]"
        def ACC(k): return f"vacc[{k}]"
        D = f"vf[{fd}]"
        if fn < 0x3C:
            bc = fn & 3
            def TB(k): return f"vf[{ft}][{bc}]"
            grp = fn >> 2
            if grp <= 6:  # add sub madd msub max mini mul, broadcast
                o = [lambda k: f"{S(k)} + {TB(k)}", lambda k: f"{S(k)} - {TB(k)}",
                     lambda k: f"{ACC(k)} + {S(k)} * {TB(k)}", lambda k: f"{ACC(k)} - {S(k)} * {TB(k)}",
                     lambda k: f"VMAXF({S(k)}, {TB(k)})",
                     lambda k: f"VMINF({S(k)}, {TB(k)})",
                     lambda k: f"{S(k)} * {TB(k)}"][grp]
                return put(D, [o(k) for k in range(4)])
            full = {0x1C: lambda k: f"{S(k)} * vq", 0x20: lambda k: f"{S(k)} + vq",
                    0x21: lambda k: f"{ACC(k)} + {S(k)} * vq", 0x24: lambda k: f"{S(k)} - vq",
                    0x25: lambda k: f"{ACC(k)} - {S(k)} * vq",
                    0x28: lambda k: f"{S(k)} + {T(k)}", 0x29: lambda k: f"{ACC(k)} + {S(k)} * {T(k)}",
                    0x2A: lambda k: f"{S(k)} * {T(k)}", 0x2B: lambda k: f"VMAXF({S(k)}, {T(k)})",
                    0x2C: lambda k: f"{S(k)} - {T(k)}", 0x2D: lambda k: f"{ACC(k)} - {S(k)} * {T(k)}",
                    0x2F: lambda k: f"VMINF({S(k)}, {T(k)})"}
            if fn in full:
                return put(D, [full[fn](k) for k in range(4)])
            if fn == 0x38:  # vcallms imm15: run the VU0 micro program at imm * 8
                return f"gt4_vu0_callms({((i >> 6) & 0x7FFF) * 8});"
            if fn == 0x2E:  # vopmsub: fd.xyz = ACC - fs.yzx * ft.zxy
                return put(D, [f"{ACC(0)} - {S(1)} * {T(2)}", f"{ACC(1)} - {S(2)} * {T(0)}",
                               f"{ACC(2)} - {S(0)} * {T(1)}", "0"])
            raise Skip(f"vu0 fn {fn:#x}")
        o2 = (((i >> 6) & 31) << 2) | (i & 3)
        bc = i & 3
        def TB(k): return f"vf[{ft}][{bc}]"
        if o2 < 0x10:  # adda suba madda msuba, broadcast
            o = [lambda k: f"{S(k)} + {TB(k)}", lambda k: f"{S(k)} - {TB(k)}",
                 lambda k: f"{ACC(k)} + {S(k)} * {TB(k)}", lambda k: f"{ACC(k)} - {S(k)} * {TB(k)}"][o2 >> 2]
            return put("vacc", [o(k) for k in range(4)])
        if 0x18 <= o2 <= 0x1B:  # vmula broadcast
            return put("vacc", [f"{S(k)} * {TB(k)}" for k in range(4)])
        if 0x10 <= o2 <= 0x13:  # vitof0/4/12/15: fixed point (bits in the float slot) to float
            sc = [1, 16, 4096, 32768][o2 - 0x10]
            return put(f"vf[{ft}]", [f"(float)FI({S(k)}) / {sc}.0f" for k in range(4)])
        if 0x14 <= o2 <= 0x17:  # vftoi0/4/12/15: float to fixed point (bits kept in the float slot)
            sc = [1, 16, 4096, 32768][o2 - 0x14]
            return put(f"vf[{ft}]", [f"FL(CVTW({S(k)} * {sc}.0f))" for k in range(4)])
        acc2 = {0x1C: lambda k: f"{S(k)} * vq", 0x20: lambda k: f"{S(k)} + vq",
                0x21: lambda k: f"{ACC(k)} + {S(k)} * vq",
                0x28: lambda k: f"{S(k)} + {T(k)}", 0x29: lambda k: f"{ACC(k)} + {S(k)} * {T(k)}",
                0x2A: lambda k: f"{S(k)} * {T(k)}", 0x2C: lambda k: f"{S(k)} - {T(k)}",
                0x2D: lambda k: f"{ACC(k)} - {S(k)} * {T(k)}"}
        if o2 in acc2:
            return put("vacc", [acc2[o2](k) for k in range(4)])
        if o2 == 0x1D:  # vabs
            return put(f"vf[{ft}]", [f"__builtin_fabsf({S(k)})" for k in range(4)])
        if o2 == 0x2E:  # vopmula: ACC.xyz = fs.yzx * ft.zxy
            return put("vacc", [f"{S(1)} * {T(2)}", f"{S(2)} * {T(0)}", f"{S(0)} * {T(1)}", "0"])
        if o2 == 0x2F:  # vnop
            return ""
        if o2 == 0x30:  # vmove ft, fs
            return put(f"vf[{ft}]", [S(k) for k in range(4)])
        if o2 == 0x31:  # vmr32: rotate lanes
            return put(f"vf[{ft}]", [S(1), S(2), S(3), S(0)])
        fsf, ftf = (i >> 21) & 3, (i >> 23) & 3
        if o2 == 0x38:  # vdiv Q, fs.fsf, ft.ftf
            return f"VQSET(FDIV(vf[{fs}][{fsf}], vf[{ft}][{ftf}]));"
        if o2 == 0x39:  # vsqrt Q, ft.ftf
            return f"VQSET(FSQRT(vf[{ft}][{ftf}]));"
        if o2 == 0x3A:  # vrsqrt Q, fs.fsf, ft.ftf
            return f"VQSET(FDIV(vf[{fs}][{fsf}], FSQRT(vf[{ft}][{ftf}])));"
        if o2 == 0x3B:  # vwaitq: Q is ready at once here
            return ""
        # the random unit: R is 23 bits of mantissa under the exponent of 1.0
        if o2 == 0x40:  # vrnext ft: step the LFSR, ft gets R
            return ("VR = ((((VR << 1) | (((VR >> 4) ^ (VR >> 22)) & 1)) & 0x7FFFFF) | 0x3F800000); "
                    + put(f"vf[{ft}]", ["FL(VR)"] * 4))
        if o2 == 0x41:  # vrget ft
            return put(f"vf[{ft}]", ["FL(VR)"] * 4)
        if o2 == 0x42:  # vrinit R, fs.fsf
            return f"VR = 0x3F800000 | (FI(vf[{fs}][{fsf}]) & 0x7FFFFF);"
        if o2 == 0x43:  # vrxor R, fs.fsf
            return f"VR = 0x3F800000 | ((VR ^ FI(vf[{fs}][{fsf}])) & 0x7FFFFF);"
        if o2 == 0x1F:  # vclipw.xyz fs, ft.w: 6 judgement bits into the clip flag (vi18), older ones up
            return (f"{{ float w_ = __builtin_fabsf(vf[{ft}][3]); unsigned c_ = "
                    f"(vf[{fs}][0] > w_) | (vf[{fs}][0] < -w_) << 1 | (vf[{fs}][1] > w_) << 2 | "
                    f"(vf[{fs}][1] < -w_) << 3 | (vf[{fs}][2] > w_) << 4 | (vf[{fs}][2] < -w_) << 5; "
                    f"gt4_vu0_clip = ((gt4_vu0_clip << 6) | c_) & 0xFFFFFF; }}")
        raise Skip(f"vu0 op2 {o2:#x}")
    # float parameters a table entry (SIG_EXTRA) gives this function: f12.. on entry
    # (or its declaration gives: find_segment_const_2 (0x42A560, a declared (list, time)) hands its
    # untouched f12 to the binary search 0x42A510; without it the search compared against a3 and
    # every motion stayed in its first segment, the licence staff falling over after 13.5 s)
    _own = SIG_EXTRA[start] if start in SIG_EXTRA else sig(start)
    PTHRU = set(range(12, 12 + _own[1].count("f"))) if _own else set()
    fearly = set()  # float argument registers read before anything here wrote them: parameters

    class Reads(set):
        def add(self, f):
            if 12 <= f < 20 and f not in fw:
                fearly.add(f)
            set.add(self, f)

        def update(self, fs):
            for f in fs:
                self.add(f)
    fr_ = Reads()
    frame = [0]

    def rv(r, const=None):
        if r == 0:
            return "0"
        if r == 28:
            raise Skip("gp")
        return R[r]

    def store_val(r, consts):
        if r in consts and CODE_LO <= consts[r] < CODE_HI and not consts[r] & 3:  # code is word-aligned; 0x0053D3F7 is GIF register data, not code
            codeptrs.add(consts[r])
            return f"(int)cp_{consts[r]:08X}"
        return rv(r)

    def body(i, consts):
        d = body_(i, consts)
        if d and "gp__" in d:
            raise Skip("gp")
        return d

    def rvs(r):
        # rs / rt read before the opcode is known: the field may be an FPU register number
        # (swc1 $f28 is not a use of gp), so gp only counts if the text it lands in is emitted
        return "0" if r == 0 else "gp__" if r == 28 else R[r]

    def body_(i, consts):
        """C for one non-control instruction; updates consts (code-address tracking)."""
        op, rs, rt, rd, sa, fn, imm = i >> 26, (i >> 21) & 31, (i >> 16) & 31, (i >> 11) & 31, (i >> 6) & 31, i & 63, i & 0xFFFF
        if i == 0:
            return ""
        off = s16(imm)
        if (op in (0x09, 0x19) and rt == 29) or (op == 0 and rd == 29 and fn in (0x21, 0x2D, 0x23, 0x25)):
            if op in (0x09, 0x19) and rs == 29:
                if off < 0:
                    if frame[0] and frame[0] != -off:
                        raise Skip("second frame")
                    frame[0] = -off
                    return "sp = (int)fr;"
                return "sp = (int)fr + " + str(frame[0]) + ";" if False else ""
            raise Skip("sp write")

        def dst(r, expr, c=None):
            if r == 0:
                return ""
            if r == 28:
                raise Skip("gp write")
            if c is None:
                consts.pop(r, None)
            else:
                consts[r] = c & 0xFFFFFFFF
            return f"{R[r]} = {expr};" + (f" h_{R[r]} = {R[r]} >> 31;" if r in S64 else "")
        A, B = rvs(rs), rvs(rt)
        cs, ct = (consts.get(rs) if rs else 0), (consts.get(rt) if rt else 0)
        if op == 0 and fn in (0x2D, 0x25) and rd in S64 and (rs == 0 or rt == 0):
            src = rs or rt
            c = consts.get(src) if src else 0
            out = dst(rd, R[src] if src else "0", c)
            return out.split(" h_")[0] + f" h_{R[rd]} = {h(src)};"
        def q64(r):
            return "0ull" if r == 0 else f"((unsigned long long)(unsigned){h(r)} << 32 | (unsigned){R[r]})"

        def dst64(r, expr, hexpr, c=None):
            # a write whose high half is not the low half's sign: bitwise ops, conditional moves
            out = dst(r, expr, c)
            return out.split(" h_")[0] + f" h_{R[r]} = {hexpr};" if r in S64 else out

        def add64(r, a_, b_, c=None):
            dst(r, "0", c)
            return f"{{ unsigned long long q_ = {a_} {b_}; {R[r]} = (int)q_; h_{R[r]} = (int)(q_ >> 32); }}"
        if op == 0x1C:  # MMI: the scalar ones (the second hi/lo pair, multiply-add, leading zeros)
            if fn in (0x18, 0x19, 0x00, 0x01, 0x20, 0x21):
                t = "long long" if fn in (0x18, 0x00, 0x20) else "unsigned long long"
                cast = "" if fn in (0x18, 0x00, 0x20) else "(unsigned)"
                one = "1" if fn in (0x18, 0x19, 0x20, 0x21) else ""
                acc_ = "" if fn in (0x18, 0x19) else f" + ({t})((unsigned long long)(unsigned)hi{one} << 32 | (unsigned)lo{one})"
                out = f"{{ {t} m = ({t}){cast}{A} * ({t}){cast}{B}{acc_}; lo{one} = (int)m; hi{one} = (int)(m >> 32); }}"
                return out + (" " + dst(rd, f"lo{one}") if rd else "")
            if fn == 0x1A: return f"if ({B}) {{ lo1 = {A} / {B}; hi1 = {A} % {B}; }}"
            if fn == 0x1B: return f"if ({B}) {{ lo1 = (int)((unsigned){A} / (unsigned){B}); hi1 = (int)((unsigned){A} % (unsigned){B}); }}"
            if fn == 0x10: return dst(rd, "hi1")
            if fn == 0x12: return dst(rd, "lo1")
            if fn == 0x11: return f"hi1 = {A};"
            if fn == 0x13: return f"lo1 = {A};"
            if fn == 0x04:  # plzcw: leading sign bits minus one
                return dst(rd, f"(__builtin_clz((unsigned)({A} ^ ({A} >> 31)) | 1) - 1 + !({A} ^ ({A} >> 31)))")
            body = mmi_parallel(i)
            if body and 29 not in (rs, rt, rd) and rd != 28:
                def qv(r):
                    if r == 0:
                        return "{{0, 0, 0, 0}}"
                    return f"{{{{(unsigned){R[r]}, (unsigned)h_{R[r]}, (unsigned)q_{R[r]}[0], (unsigned)q_{R[r]}[1]}}}}"
                if rd == 0:
                    return ""
                consts.pop(rd, None)
                return (f"{{ gt4_q a_ = {qv(rs)}, b_ = {qv(rt)}, d_; {body} {R[rd]} = (int)d_.w[0]; "
                        f"h_{R[rd]} = (int)d_.w[1]; q_{R[rd]}[0] = (int)d_.w[2]; q_{R[rd]}[1] = (int)d_.w[3]; }}")
            raise Skip(f"mmi {fn:#x} sa {(i >> 6) & 31:#x}")
        if op == 0 and rd in S64:
            if fn == 0x24: return dst64(rd, f"{A} & {B}", f"{h(rs)} & {h(rt)}")
            if fn == 0x25: return dst64(rd, f"{A} | {B}", f"{h(rs)} | {h(rt)}", (cs | ct) if cs is not None and ct is not None else None)
            if fn == 0x26: return dst64(rd, f"{A} ^ {B}", f"{h(rs)} ^ {h(rt)}")
            if fn == 0x27: return dst64(rd, f"~({A} | {B})", f"~({h(rs)} | {h(rt)})")
            if fn in (0x2C, 0x2D): return add64(rd, q64(rs), f"+ {q64(rt)}", (cs + ct) if cs is not None and ct is not None else None)
            if fn in (0x2E, 0x2F): return add64(rd, q64(rs), f"- {q64(rt)}")
            if fn == 0x0A: consts.pop(rd, None); return f"if (!{B}) {{ {R[rd]} = {A}; h_{R[rd]} = {h(rs)}; }}"
            if fn == 0x0B: consts.pop(rd, None); return f"if ({B}) {{ {R[rd]} = {A}; h_{R[rd]} = {h(rs)}; }}"
        if op in (0x18, 0x19) and rt in S64 and rt != 29 and rs != 29:
            c = consts.get(rs) if rs else 0
            return add64(rt, q64(rs), f"+ (unsigned long long)(long long){off}", (c + off) if c is not None else None)
        if op == 0x0D and rt in S64: return dst64(rt, f"{A} | {imm}", h(rs), (cs | imm) if cs is not None else None)
        if op == 0x0E and rt in S64: return dst64(rt, f"{A} ^ {imm}", h(rs))
        if op == 0:
            if fn == 0x00: return dst(rd, f"(int)((unsigned){B} << {sa})", (ct << sa) if ct is not None else None)
            if fn == 0x02: return dst(rd, f"(int)((unsigned){B} >> {sa})")
            if fn == 0x03: return dst(rd, f"{B} >> {sa}")
            if fn == 0x04: return dst(rd, f"(int)((unsigned){B} << ({A} & 31))")
            if fn == 0x06: return dst(rd, f"(int)((unsigned){B} >> ({A} & 31))")
            if fn == 0x07: return dst(rd, f"{B} >> ({A} & 31)")
            if fn in (0x21, 0x2D, 0x20):
                c = (cs + ct) if cs is not None and ct is not None else None
                return dst(rd, f"{A} + {B}" if rs and rt else (A if rs else B), c)
            if fn in (0x23, 0x2F, 0x22): return dst(rd, f"{A} - {B}")
            if fn == 0x24: return dst(rd, f"{A} & {B}")
            if fn == 0x25:
                c = (cs | ct) if cs is not None and ct is not None else None
                return dst(rd, f"{A} | {B}", c)
            if fn == 0x26: return dst(rd, f"{A} ^ {B}")
            if fn == 0x27: return dst(rd, f"~({A} | {B})")
            if fn == 0x2A: return dst(rd, f"{A} < {B}")
            if fn == 0x2B: return dst(rd, f"(unsigned){A} < (unsigned){B}")
            if fn == 0x0A: consts.pop(rd, None); return f"if (!{B}) {R[rd]} = {A};" if rd else ""
            if fn == 0x0B: consts.pop(rd, None); return f"if ({B}) {R[rd]} = {A};" if rd else ""
            if fn in (0x18, 0x19):  # mult/multu (R5900: also rd = lo)
                t = "long long" if fn == 0x18 else "unsigned long long"
                cast = "" if fn == 0x18 else "(unsigned)"
                s = f"{{ {t} m = ({t}){cast}{A} * ({t}){cast}{B}; lo = (int)m; hi = (int)(m >> 32); }}"
                if rd:
                    consts.pop(rd, None)
                    s += f" {R[rd]} = lo;"
                return s
            if fn in (0x1A, 0x1B):
                if fn == 0x1A:
                    return f"if ({B}) {{ lo = {A} / {B}; hi = {A} % {B}; }}"
                return f"if ({B}) {{ lo = (int)((unsigned){A} / (unsigned){B}); hi = (int)((unsigned){A} % (unsigned){B}); }}"
            if fn == 0x10: return dst(rd, "hi")
            if fn == 0x12: return dst(rd, "lo")
            if fn == 0x11: return f"hi = {A};"
            if fn == 0x13: return f"lo = {A};"
            if fn in (0x0D, 0x0F):  # break (after a divide-by-zero check), sync
                return ""
            if fn in (0x3E, 0x3F) and rd:  # dsrl32/dsra32: the high half, shifted
                consts.pop(rd, None)
                src = h(rt)
                val = f"(int)((unsigned){src} >> {sa})" if fn == 0x3E else f"{src} >> {sa}"
                hi_ = "0" if fn == 0x3E else f"{R[rd]} >> 31"
                return f"{R[rd]} = {val};" + (f" h_{R[rd]} = {hi_};" if rd in S64 else "")
            if fn in (0x38, 0x3A, 0x3B) and rd:  # dsll/dsrl/dsra by 0..31
                consts.pop(rd, None)
                q = f"((unsigned long long)(unsigned){h(rt)} << 32 | (unsigned){B})"
                sh = {0x38: f"{q} << {sa}", 0x3A: f"{q} >> {sa}", 0x3B: f"(unsigned long long)((long long){q} >> {sa})"}[fn]
                return f"{{ unsigned long long q_ = {sh}; {R[rd]} = (int)q_; h_{R[rd]} = (int)(q_ >> 32); }}"
            if fn == 0x3C and rd:  # dsll32: the low half moves up
                consts.pop(rd, None)
                return f"h_{R[rd]} = (int)((unsigned){B} << {sa}); {R[rd]} = 0;"
            if fn in (0x14, 0x16, 0x17) and rd:  # dsllv/dsrlv/dsrav: by rs & 63
                consts.pop(rd, None)
                q = f"((unsigned long long)(unsigned){h(rt)} << 32 | (unsigned){B})"
                n_ = f"((unsigned){A} & 63)"
                sh = {0x14: f"{q} << {n_}", 0x16: f"{q} >> {n_}", 0x17: f"(unsigned long long)((long long){q} >> {n_})"}[fn]
                return f"{{ unsigned long long q_ = {sh}; {R[rd]} = (int)q_; h_{R[rd]} = (int)(q_ >> 32); }}"
            raise Skip(f"special {fn:#x}")
        if op in (0x09, 0x19):
            c = consts.get(rs) if rs else 0
            return dst(rt, f"{A} + {off}" if rs else str(off), (c + off) if c is not None else None)
        if op == 0x0C: return dst(rt, f"{A} & {imm}", (cs & imm) if cs is not None else None)
        if op == 0x0D: return dst(rt, f"{A} | {imm}", (cs | imm) if cs is not None else None)
        if op == 0x0E: return dst(rt, f"{A} ^ {imm}")
        if op == 0x0F: return dst(rt, f"0x{imm << 16:08X}", imm << 16)
        if op == 0x0A: return dst(rt, f"{A} < {off}")
        if op == 0x0B: return dst(rt, f"(unsigned){A} < (unsigned){off}")
        if op in (0x20, 0x21, 0x23, 0x24, 0x25, 0x27, 0x37):
            if op == 0x37 and (rs != 29 or (rt in S64 and off < frame[0] and stk64(start))):
                # off the stack, or a 64-bit local spilled to the frame (sd/ld of a tracked register)
                lo_ = dst(rt, f"*(int *)({A} + {off})").split(" h_")[0]
                # the upper word first: `ld $v0, 0($v0)` must not read it through the new v0
                return (f"h_{R[rt]} = *(int *)({A} + {off + 4}); " if rt in S64 else "") + lo_
            if rs == 29 and off >= frame[0]:
                # a stack argument: the 9th.. integer the caller passed (8-byte slots)
                if op in (0x23, 0x27, 0x37) and (off - frame[0]) % 8 == 0:
                    SA.add((off - frame[0]) // 8)
                    return dst(rt, f"sa{(off - frame[0]) // 8}")
                raise Skip("stack argument")
            ty = {0x20: "signed char", 0x21: "short", 0x23: "int", 0x24: "unsigned char", 0x25: "unsigned short", 0x27: "int", 0x37: "int"}[op]
            return dst(rt, f"*({ty} *)({A} + {off})")
        if op in (0x28, 0x29, 0x2B, 0x3F):
            if op == 0x3F and rt != 0 and (rs != 29 or (rt in S64 and off < frame[0] and stk64(start))):
                return f"*(int *)({A} + {off}) = {store_val(rt, consts)}; *(int *)({A} + {off + 4}) = {h(rt)};"
            if rs == 29 and off >= frame[0]:
                if op in (0x2B, 0x3F) and (off - frame[0]) % 8 == 0:
                    SA.add((off - frame[0]) // 8)
                    return f"sa{(off - frame[0]) // 8} = {store_val(rt, consts)};"
                raise Skip("stack argument")
            if op == 0x3F and rt == 0 and rs != 29:
                return f"*(int *)({A} + {off}) = 0; *(int *)({A} + {off + 4}) = 0;"
            ty = {0x28: "char", 0x29: "short", 0x2B: "int", 0x3F: "int"}[op]
            return f"*({ty} *)({A} + {off}) = {store_val(rt, consts)};"
        if op in (0x1E, 0x1F):  # lq / sq: 16-byte aligned (the low 4 address bits are ignored)
            if rs == 29 and off >= frame[0]:
                raise Skip("stack argument")
            # The EE ignores the low four address bits, but no PS2 code here hands lq/sq an unaligned
            # address. Native callers can: i686 keeps 4-byte stack alignment, so a vector local of a
            # native function may sit off a 16-byte boundary, and the masked access read (or wrote)
            # the quadword before it. The driver posture's cross product 0x48D4C0 took garbage from
            # its native callers, and an open-top car's driver became a spike across the screen.
            # The address is used as given.
            q = f"((char *)({A} + {off}))"
            if op == 0x1E:
                if rt == 0:
                    return ""
                # the low word last: `lq $v0, 0($v0)` must not read the rest through the new v0
                return (f"__builtin_memcpy(q_{R[rt]}, {q} + 8, 8); h_{R[rt]} = *(int *)({q} + 4); "
                        f"{R[rt]} = *(int *){q};")
            if rt == 0:
                return f"__builtin_memset({q}, 0, 16);"
            return (f"*(int *){q} = {R[rt]}; *(int *)({q} + 4) = h_{R[rt]}; "
                    f"__builtin_memcpy({q} + 8, q_{R[rt]}, 8);")
        if op in (0x1A, 0x1B, 0x2C, 0x2D, 0x22, 0x26, 0x2A, 0x2E):
            raise Skip("unpaired unaligned access")
        if op == 0x33:  # pref: a cache hint, nothing to do
            return ""
        if op == 0x31:  # lwc1
            used_f.add(rt); fw.add(rt); fdirty.add(rt)
            return f"f{rt} = *(int *)({A} + {off});"
        if op == 0x39:  # swc1
            used_f.add(rt); fr_.add(rt)
            return f"*(int *)({A} + {off}) = f{rt};"
        if op == 0x11 and rs == 0x04:  # mtc1
            used_f.add(rd); fw.add(rd); fdirty.add(rd)
            return f"f{rd} = {rv(rt)};"
        if op == 0x11 and rs == 0x00:  # mfc1
            used_f.add(rd); fr_.add(rd)
            return dst(rt, f"f{rd}")
        if op == 0x11 and rs == 0x10 and fn == 0x06:  # mov.s
            used_f.update((sa, rd)); fw.add(sa); fr_.add(rd); fdirty.add(sa)
            return f"f{sa} = f{rd};"
        if op == 0x11 and rs in (0x10, 0x14):
            fs_, ft_, fd_ = f"f{rd}", f"f{rt}", f"f{sa}"
            S_, T_ = f"FL(f{rd})", f"FL(f{rt})"

            def fset(expr, reads):
                used_f.update(reads + [sa]); fr_.update(reads); fw.add(sa); fdirty.add(sa)
                return f"f{sa} = {expr};"

            def facc(expr, reads):
                used_f.update(reads); fr_.update(reads)
                return f"acc = {expr};"
            if rs == 0x14:
                if fn == 0x20: return fset(f"FI((float){fs_})", [rd])  # cvt.s.w
                raise Skip(f"op {op:#x}")
            ops = {0x00: f"{S_} + {T_}", 0x01: f"{S_} - {T_}", 0x02: f"{S_} * {T_}", 0x03: f"FDIV({S_}, {T_})"}
            if fn in ops: return fset(f"FI({ops[fn]})", [rd, rt])
            if fn == 0x04: return fset(f"FI(FSQRT({T_}))", [rt])
            if fn == 0x05: return fset(f"{fs_} & 0x7FFFFFFF", [rd])
            if fn == 0x07: return fset(f"{fs_} ^ (int)0x80000000", [rd])
            if fn == 0x16: return fset(f"FI(FDIV({S_}, FSQRT({T_})))", [rd, rt])  # rsqrt.s
            if fn == 0x18: return facc(f"{S_} + {T_}", [rd, rt])  # adda
            if fn == 0x19: return facc(f"{S_} - {T_}", [rd, rt])  # suba
            if fn == 0x1A: return facc(f"{S_} * {T_}", [rd, rt])  # mula
            if fn == 0x1C: return fset(f"FI(acc + {S_} * {T_})", [rd, rt])  # madd
            if fn == 0x1D: return fset(f"FI(acc - {S_} * {T_})", [rd, rt])  # msub
            if fn == 0x1E: return facc(f"acc + {S_} * {T_}", [rd, rt])  # madda
            if fn == 0x1F: return facc(f"acc - {S_} * {T_}", [rd, rt])  # msuba
            if fn == 0x24: return fset(f"CVTW({S_})", [rd])  # cvt.w.s
            if fn == 0x28: return fset(f"FI({S_} > {T_} ? {S_} : {T_})", [rd, rt])  # max
            if fn == 0x29: return fset(f"FI({S_} < {T_} ? {S_} : {T_})", [rd, rt])  # min
            if fn in (0x30, 0x32, 0x34, 0x36):  # c.f / c.eq / c.lt / c.le
                used_f.update((rd, rt)); fr_.update((rd, rt))
                return "fcc = " + {0x30: "0", 0x32: f"{S_} == {T_}", 0x34: f"{S_} < {T_}", 0x36: f"{S_} <= {T_}"}[fn] + ";"
            raise Skip(f"op {op:#x} fn {fn:#x}")
        if op == 0x11 and rs == 0x02:  # cfc1: the condition bit of FCR31
            return dst(rt, "fcc << 23")
        if op == 0x11 and rs == 0x06:  # ctc1: rounding/flags, nothing to keep
            return ""
        if op in (0x12, 0x36, 0x3E):
            vu[0] = True
            return vu0(i, A, off, rs)
        raise Skip(f"op {op:#x}")

    def call(target_expr, kind):
        # a code address built in an argument register (a type_info getter for dynamic_cast,
        # a callback) must reach the callee as the native function's address
        # float arguments travel in f12.. on the PS2 and in declaration order natively, so a
        # call with any loaded needs the callee's signature (FSIG); without one, no native
        fa = sorted(f for f in fdirty if 12 <= f < 20)
        fdirty.clear()
        ints = [store_val(R.index(r), consts) for r in ARGS]
        if not fa and PTHRU and not (PTHRU & fw):
            # this function's own float parameters, untouched so far, are the callee's (a wrapper)
            sig = fsig(target_expr)
            if sig is not None and sig.count("f") == len(PTHRU):
                fa = sorted(PTHRU)
                fr_.update(fa)
                used_f.update(fa)
            elif target_expr[:3] == "cf_" and (sig is None or "f" not in sig):
                need, certain = fargs_read(int(target_expr[3:], 16))
                if certain and need and set(need) <= PTHRU and list(need) == list(range(12, 12 + len(need))):
                    WANT[int(target_expr[3:], 16)] = need
                    raise Skip("float pass-through to a callee declared without floats")
        if not fa and target_expr[:3] == "cf_":
            # none loaded since the last call in listing order, but the callee is declared with
            # floats: they were loaded on another path, in a branch delay slot (func_0036D818
            # sets f12 in the slot of the branch to 0x36DA68 and calls func_003554A0(car, x))
            sig = fsig(target_expr)
            if sig is not None and "f" in sig:
                full = list(range(12, 12 + sig.count("f")))
                # or this function's own float parameters, untouched (func_0042C348 hands its time
                # in f12 on to getElement)
                if all(f in fw or f in PTHRU for f in full):
                    fa = full
        if fa:
            sig = fsig(target_expr)
            if sig is not None and target_expr[:3] == "cf_" and int(target_expr[3:], 16) in SIG_EXTRA:
                fa = fa[:sig.count("f")]
            if sig is not None and len(fa) < sig.count("f"):
                # the dirty set follows the listing, not the flow: an argument loaded before a
                # branch (its delay slot) is missing on the other arm. The callee's signature
                # says how many there are; take them when this function did write each one.
                full = list(range(12, 12 + sig.count("f")))
                if set(fa) <= set(full) and all(f in fw or f in PTHRU for f in full):
                    fa = full
            if (sig is None or sig.count("f") != len(fa) or fa != list(range(12, 12 + len(fa)))) and target_expr[:3] == "cf_":
                # floats this function computed before the call are not arguments unless the
                # callee reads them: its code says (temporaries left in f12.. are the usual case)
                need, certain = fargs_read(int(target_expr[3:], 16))
                if not need and (sig is None or "f" not in sig):
                    # (not certain: the callee leaves f12 alone up to a call through a pointer of
                    # its own. Its native definition takes no float either way.)
                    return f"{target_expr}({', '.join(ints[:8])})"
                if certain and sig is not None and len(need) == sig.count("f") and list(need) == list(range(12, 12 + len(need)))                         and all(f in fw or f in PTHRU for f in need):
                    fa = list(need)
            if sig is None or sig.count("f") != len(fa) or fa != list(range(12, 12 + len(fa))):
                if target_expr[:3] == "cf_":
                    need, certain = fargs_read(int(target_expr[3:], 16))
                    if need and (sig is None or "f" not in sig) and list(need) == list(range(12, 12 + len(need))):
                        WANT[int(target_expr[3:], 16)] = need
                    raise Skip(f"float call arguments 0x{target_expr[3:]} sig {sig and sig} fa {fa} callee reads {list(need)}{'' if certain else '?'}")
                raise Skip(f"float call arguments 0x{target_expr[3:]} sig {sig and sig} fa {fa}")
            fl = [f"f{f}" for f in fa if f < 20]
            used_f.update(f for f in fa if f < 20)  # a pass-through float (the callee's, never written here) is still declared
            # the ninth.. integer and the ninth.. float (f12..f19 are the EE's float argument
            # registers) are stack arguments: the EE caller stored them at sp+0, sp+8, .. in
            # argument order. (func_003B4040 stores 0.0f there for func_003B2508's ninth float;
            # f20 was passed instead, a stale chair angle.)
            nstack = max(0, sig.count("i") - len(ints)) + max(0, sig.count("f") - len(fl))
            if nstack > 4:
                raise Skip("stack call arguments")
            stack = iter(f"*(int *)(sp + {8 * k})" for k in range(nstack))
            ints = [(fl.pop(0) if fl else next(stack)) if c == "f" else (ints.pop(0) if ints else next(stack))
                    for c in sig] + ints
            if len(sig) > 8:
                # floats after all eight integer slots (a synthesized signature): its
                # declaration is unprototyped (one_pass), so the extra arguments pass
                return f"{target_expr}({', '.join(ints[:len(sig)])})"
            return f"{target_expr}({', '.join(ints[:8])})"
        # no floats: integers past the eighth come from the EE stack (sp+0, sp+8, ..)
        isig = fsig(target_expr) if target_expr[:3] == "cf_" else None
        if isig and "f" not in isig and 8 < isig.count("i") <= 12:
            ints = ints[:8] + [f"*(int *)(sp + {8 * k})" for k in range(isig.count("i") - 8)]
            return f"{target_expr}({', '.join(ints)})"
        return f"{target_expr}({', '.join(ints[:8])})"

    fret = set()

    def callstmt(tgt, kind):
        if tgt in DP_DOUBLE_RET:
            # libgcc's soft-float routines: the native definition returns a double (x87 st0 on x86)
            # where the EE returns its bits in $v0. Calling it as int left the value on the x87
            # stack at every call (a stack overflow and QNaNs after eight) and lost the result.
            expr = call(f"cf_{tgt:08X}", kind)
            inner = expr[len(f"cf_{tgt:08X}"):]
            return (f"    {{ double r_ = ((double (*)())cf_{tgt:08X}){inner}; long long b_; __builtin_memcpy(&b_, &r_, 8); v0 = (int)b_;"
                    " h_v0 = (int)(b_ >> 32); }")
        wk = wsig(tgt)
        if wk and "w" in wk and "f" not in wk and len(wk) <= 9 and not any(12 <= f < 20 for f in fdirty):
            # 64-bit integers: one EE register each, a long long natively (two cdecl slots)
            fdirty.clear()
            args, types = [], []
            for n, c in enumerate(wk[1:]):
                r = R.index(ARGS[n])
                if c == "w":
                    args.append(f"(long long)(unsigned){store_val(r, consts)} | ((long long){h(r)} << 32)")
                    types.append("long long")
                else:
                    args.append(store_val(r, consts))
                    types.append("int")
            rt = "long long" if wk[0] == "w" else "int"
            expr = f"(({rt} (*)({', '.join(types) or 'void'}))cf_{tgt:08X})({', '.join(args)})"
            if wk[0] == "w":
                return f"    {{ long long r_ = {expr}; v0 = (int)r_;" + (" h_v0 = (int)(r_ >> 32);" if 2 in S64 else "") + " }"
            return f"    v0 = {expr};" + H_V0()
        if wk and wk[0] == "w" and "f" in wk:
            # a 64-bit result from float arguments (float -> double, 0x57FB50): the float
            # ordering is call()'s, the result needs both halves of v0
            expr = call(f"cf_{tgt:08X}", kind)
            inner = expr[len(f"cf_{tgt:08X}"):]
            return (f"    {{ long long r_ = ((long long (*)())cf_{tgt:08X}){inner}; v0 = (int)r_;"
                    + (" h_v0 = (int)(r_ >> 32);" if 2 in S64 else "") + " }")
        expr = call(f"cf_{tgt:08X}", kind)
        k = sig(tgt)
        if (k and k[0] == "f") or (not k and (tgt in FRET_T or f0_read_after(a))):
            fret.add(tgt)
            used_f.add(0)
            fw.add(0)
            return "    f0 = FI(cff" + expr[2:] + ");"
        return f"    v0 = {expr};" + H_V0()

    order = sorted(seen)
    consts = {}
    a_iter = iter(order)
    skip_next = set()
    empty_slot = set()
    for a in order:
        if a in skip_next:
            continue
        if a in targets or a == start:
            lines.append(f"L_{a:08X}:;")
            consts = {}
        i0 = w(a)
        PAIRS = {0x1A: 0x1B, 0x1B: 0x1A, 0x2C: 0x2D, 0x2D: 0x2C, 0x22: 0x26, 0x26: 0x22, 0x2A: 0x2E, 0x2E: 0x2A}
        if i0 >> 26 in PAIRS:
            i1 = w(a + 4)
            o0, o1 = i0 >> 26, i1 >> 26
            split = False
            if (o1 == 3 or (o1 == 0 and (i1 & 63) in (8, 9))) and (w(a + 8) >> 26) == PAIRS[o0] and (a + 4) not in targets:
                # the pair's second half is in the delay slot of a call between them: it runs
                # before the callee either way, so the whole access is done here and the slot is empty
                i1 = w(a + 8)
                o1 = i1 >> 26
                split = True
            partner = a + 4
            if not split and o1 != PAIRS[o0]:
                # a large offset: the base ($at) is rebuilt between the halves by the very
                # instructions that built it before the first (`lui at; addu at, s1` again)
                for k_ in (1, 2, 3):
                    between = [w(a + 4 + 4 * j) for j in range(k_)]
                    # FPU arithmetic between the halves touches no GPR or memory
                    fpu_only = all(x >> 26 == 0x11 and (x >> 21) & 31 in (0x10, 0x14) for x in between)
                    same = all(w(a + 4 + 4 * j) == w(a - 4 * k_ + 4 * j) for j in range(k_))
                    if (w(a + 4 + 4 * k_) >> 26) == PAIRS[o0] and (fpu_only or same) and not any(a + 4 + 4 * j in targets for j in range(k_ + 1)):
                        i1, o1, partner = w(a + 4 + 4 * k_), w(a + 4 + 4 * k_) >> 26, a + 4 + 4 * k_
                        break
            if o1 != PAIRS[o0] or (i0 >> 16) & 0x3FF != (i1 >> 16) & 0x3FF or (a + 4) in targets:
                raise Skip("unpaired unaligned access")
            rt_, rs_ = (i0 >> 16) & 31, (i0 >> 21) & 31
            if rs_ == 28 or rt_ == 28:
                raise Skip("gp")
            wide = o0 in (0x1A, 0x1B, 0x2C, 0x2D)
            lo_off = min(s16(i0 & 0xFFFF), s16(i1 & 0xFFFF))
            if max(s16(i0 & 0xFFFF), s16(i1 & 0xFFFF)) - lo_off != (7 if wide else 3):
                raise Skip("unaligned offsets")
            B_ = rv(rs_)
            if rs_ == 29 and lo_off >= frame[0]:
                raise Skip("stack argument")
            if o0 in (0x1A, 0x1B, 0x22, 0x26):  # load
                if rt_:
                    st = f"{R[rt_]} = *(int *)({B_} + {lo_off});"
                    if wide and rt_ in S64:
                        st += f" h_{R[rt_]} = *(int *)({B_} + {lo_off + 4});"
                    elif rt_ in S64:
                        st += f" h_{R[rt_]} = {R[rt_]} >> 31;"
                    consts.pop(rt_, None)
                    lines.append("    " + st)
            else:  # store
                st = f"*(int *)({B_} + {lo_off}) = {store_val(rt_, consts)};"
                if wide:
                    st += f" *(int *)({B_} + {lo_off + 4}) = {h(rt_)};"
                lines.append("    " + st)
            if split:
                empty_slot.add(a + 8)
            else:
                skip_next.add(partner)  # (the rebuilt base between them is translated as usual)
            continue
        b = branch_info(a)
        if b is None:
            s = body(w(a), consts)
            if s:
                lines.append("    " + s)
            continue
        kind, tgt, likely, cond = b
        skip_next.add(a + 4)
        slot = 0 if (a + 4) in empty_slot else w(a + 4)
        if branch_info(a + 4) is not None:
            raise Skip("branch in delay slot")
        if kind == "b":
            i = w(a)
            c = cond.format(s=rv((i >> 21) & 31), t=rv((i >> 16) & 31))
            d = body(slot, dict(consts)) if likely else body(slot, consts)
            if likely:
                lines.append(f"    if ({c}) {{ {d} goto L_{tgt:08X}; }}")
                lines.append(f"    goto L_{a + 8:08X};")
                targets.add(a + 8)
            else:
                lines.append(f"    {{ int c_ = {c}; {d} if (c_) goto L_{tgt:08X}; }}")
                # the fall-through keeps the register state (labels reset it)
        elif kind == "jal":
            d = body(slot, consts)
            if d:
                lines.append("    " + d)
            # (a call to itself goes through its own label like any other: each native call
            # has its own frame `fr`, as each EE call has its own stack frame)
            calls.add(tgt)
            lines.append(callstmt(tgt, kind))
            consts = {k: v for k, v in consts.items() if k >= 16 and k != 24 and k != 25}
        elif kind == "jalr":
            reg = rv(tgt)
            known = consts.get(tgt)
            d = body(slot, consts)
            if d:
                lines.append("    " + d)
            if known is not None and CODE_LO <= known < CODE_HI:
                calls.add(known)
                lines.append(callstmt(known, kind))
                consts = {k: v for k, v in consts.items() if k >= 16 and k != 24 and k != 25}
                continue
            fa = sorted(f for f in fdirty if 12 <= f < 20)
            jsig = JALR_SIG.get(a)
            wants_f0 = jsig is None and f0_read_after(a)
            if jsig is None and ((fa and fa[-1] < 20) or wants_f0):
                # floats loaded for a target only known at run time: gt4_fcall (src/hal/game.cpp)
                # looks its signature up and orders the arguments
                fdirty.clear()
                used_f.update(range(12, 20)); used_f.add(0)
                if wants_f0:
                    fw.add(0)  # only a result read afterwards makes f0 this function's own write
                lines.append(f"    {{ int ia_[8] = {{{', '.join(store_val(R.index(r), consts) for r in ARGS)}}}; int fa_[8] = {{f12, f13, f14, f15, f16, f17, f18, f19}}; "
                             f"v0 = gt4_fcall({reg}, ia_, fa_, {len(fa) + (256 if wants_f0 else 0)}, &f0); }}" + H_V0())
                consts = {k: v for k, v in consts.items() if k >= 16 and k != 24 and k != 25}
                continue
            if fa and (jsig is None or jsig.count("f") != len(fa) or fa != list(range(12, 12 + len(fa)))):
                raise Skip("float call arguments")
            fdirty.clear()
            if fa:
                ints = [store_val(R.index(r), consts) for r in ARGS]
                fl = [f"f{f}" for f in fa]
                args = [fl.pop(0) if c == "f" else ints.pop(0) for c in jsig] + ints
                ptypes = ", ".join("float" if c == "f" else "int" for c in jsig) + ", int" * (8 - jsig.count("i"))
                lines.append(f"    v0 = ((int (*)({ptypes})){reg})({', '.join(args[:len(jsig) + 8 - jsig.count('i')])}); gt4_x87_drop();" + H_V0())
            else:
                lines.append(f"    v0 = ((int (*)(int, int, int, int, int, int, int, int)){reg})({', '.join(store_val(R.index(r), consts) for r in ARGS)}); gt4_x87_drop();" + H_V0())
            consts ={k: v for k, v in consts.items() if k >= 16 and k != 24 and k != 25}
        elif kind == "jr":
            if tgt != 31:  # a switch: the table holds PS2 addresses of labels in this function
                lines.append(f"    {{ unsigned j_ = {rv(tgt)}; {body(slot, consts) or ''}")
                lines.append("      switch (j_) {")
                for t in sorted(set(jump_table(a))):
                    lines.append(f"      case 0x{t:08X}u: goto L_{t:08X};")
                lines.append("      } }")
                lines.append("    return RET;")
                continue
            d = body(slot, consts)
            if d:
                lines.append("    " + d)
            lines.append("    return RET;")
        elif kind == "j":
            d = body(slot, consts)
            if d:
                lines.append("    " + d)
            if tgt in STARTS and tgt != start:
                calls.add(tgt)
                lines.append(callstmt(tgt, kind))
                lines.append("    return RET;")
            else:
                lines.append(f"    goto L_{tgt:08X};")
    # labels referenced but only introduced late (likely fall-through)
    text = "\n".join(lines)
    for t in targets:
        if f"L_{t:08X}:" not in text:
            raise Skip("target outside")
    if frame[0]:
        # 16-aligned like the EE's $sp: callees store 16-byte vectors (movaps) into frame buffers
        lines.insert(0, f"    char fr[{frame[0]}] __attribute__((aligned(16)));")
    own = sig(start)
    # 64-bit integer parameters (one EE register, a long long natively): the low half in the
    # register's own slot, the high half in the next one (cdecl's layout of a long long)
    wown = wsig(start) if not (own and "f" in own[1]) else None
    wide_in = [ARGS[n] for n, c in enumerate((wown or "i")[1:9]) if c == "w"]
    if Q:
        lines.insert(0, "    int " + ", ".join(f"q_{R[r]}[2] = {{0, 0}}" for r in sorted(Q)) + ";")
    # VU0's registers (vf, vacc, vq) are the hardware's, shared with micro programs and other
    # functions (a result is left in vf1 for the caller): macros over gt4_vu0 in the file header
    if S64:
        lines.insert(0, "    int " + ", ".join((f"h_{R[r]} = h_{R[r]}_in" if R[r] in wide_in else f"h_{R[r]} = {R[r]} >> 31") if R[r] in ARGS else f"h_{R[r]} = 0" for r in sorted(S64)) + ";")
    # the parameters: integers in a0..t3, floats in f12.. (each in its own native slot, in
    # declaration order)
    params = []
    for r in ARGS:
        params.append(f"int {r}")
        if r in wide_in:
            params.append(f"int h_{r}_in")
    params = params[:8 + len(wide_in)]
    own_i = own[1].count("i") if own else 0
    nsa = own_i - 8 if own_i > 8 else 0
    # (with a 64-bit register parameter its high half is already a slot of its own, h_<reg>_in,
    # so the stack slots still follow in the native caller's order)
    if SA and max(SA) >= nsa:
        raise Skip("stack argument")  # nothing declares that many parameters
    params += [f"int sa{k}" for k in range(nsa)]
    fold = sorted(f for f in range(32) if f in fr_ and f not in fw)
    fin = sorted(fearly | set(fold))
    if fin != fold and (not own or own[1].count("f") < len(fin) or fin != list(range(12, 12 + len(fin)))):
        fin = fold  # the declarations do not back the early read up: as before
    if fin:
        # (a declaration may list more floats than the code reads: the extra ones are unused)
        if not own or own[1].count("f") < len(fin) or fin != list(range(12, 12 + len(fin))):
            need, _c = fargs_read(start)  # the code's own answer, flow-sensitive (f12 rewritten later)
            if need and list(need) == list(range(12, 12 + len(need))) and set(fin) <= set(need) and len(need) <= 4:
                if own and own[1].count("f") >= len(need):
                    fin = list(need)
                elif not (own and "f" in own[1]):
                    WANT[start] = tuple(need)
            elif fin == list(range(12, 12 + len(fin))) and not (own and "f" in own[1]):
                WANT[start] = tuple(fin)
        if own and fin[0] >= 12 and fin[-1] < 12 + own[1].count("f"):
            # declared floats the code never reads still take their slots (func_00469918
            # reads only f14, f15 of four)
            fin = list(range(12, fin[-1] + 1))
        if not own or own[1].count("f") < len(fin) or fin != list(range(12, 12 + len(fin))):
            raise Skip("float arguments" + (f" {fin}" if WHY else ""))
        ints, fl = iter(ARGS + [f"sa{k}" for k in range(nsa)]), iter(fin)
        params = [f"int {next(ints)}" if c == "i" else f"int f{next(fl, 99 - k)}_in" for k, c in enumerate(own[1])]
        params += [f"int {r}" for r in ints]
        used_f.update(fin)
        lines.insert(0, "    " + " ".join(f"f{f} = f{f}_in;" for f in fin))
    ret = "i"
    if own and own[0] == "f":
        if 0 not in fw:
            raise Skip("float result unset")
        ret = "f"
    elif not own and start in FRET_T and 0 in fw:
        # no declaration, but its callers read f0 after the call (func_00463EA8's 1.0f scale):
        # it returns a float, as cff_ (st0) expects
        ret = "f"
    elif 0 in fw and 0 not in fr_ and not fret:
        raise Skip("float result")
    elif wown and wown[0] == "w":
        ret = "w"  # a 64-bit result: v0 and its high half
    return lines, calls, codeptrs, used_f, params, ret, fret


def data_only_functions():
    """Functions nothing calls by name: only a code pointer in the data section reaches them (a
    table of handlers, a vtable slot), so no stub exists and the pointer stays a PS2 address.
    A function start is a `jal` target or follows a `jr $ra` (and its padding)."""
    table = (ROOT / "build" / "game" / "gen" / "functable.c").read_text()
    have = {int(x, 16) for x in re.findall(r"\{ 0x([0-9A-F]{8})u,", table)}
    found = set()
    for a in range(CODE_HI, DATA_HI, 4):
        v = w(a)
        if v < CODE_LO or v >= CODE_HI or v & 7 or v in have:  # functions are 8-aligned
            continue
        if v in STARTS or w(v - 8) == JR_RA or (w(v - 4) == 0 and JR_RA in (w(v - 12), w(v - 16))):
            found.add(v)
        elif w(v - 8) >> 26 == 2 and (((w(v - 8) & 0x3FFFFFF) << 2) in STARTS):
            found.add(v)  # the function before it ends in a tail call (`j func`)
    return sorted(found)


def candidates():
    """The stub list plus this generator's own previous output (those are no longer stubs to
    port_link), minus anything another runtime source now defines natively."""
    seen = {}
    if OUT.exists():
        for name, addr_s in re.findall(r"^/\* (\w+) \(0x([0-9A-F]{8})\) \*/$", prev_output(), re.M):
            seen[name] = addr_s
    for addr_s, name in stubs:
        seen[name] = addr_s
    for a in data_only_functions():
        seen.setdefault(f"func_{a:08X}", f"{a:08X}")
    for a, v in SYNTH.items():
        seen.setdefault(v[2], f"{a:08X}")
    # every candidate any earlier run had: a function one pass failed to translate is no longer
    # in the output, and the stub list that would bring it back is only rewritten by the next
    # link, so without this list each run lost some and the next got them back (240 / 173 stubs)
    cache = ROOT / "build" / "game" / "recomp_candidates.txt"
    if cache.exists():
        for line in cache.read_text().splitlines():
            if line.strip():
                addr_s, name = line.split()
                seen.setdefault(name, addr_s)
    cache.parent.mkdir(parents=True, exist_ok=True)
    cache.write_text("".join(f"{a} {n}\n" for n, a in sorted(seen.items(), key=lambda x: x[1])))
    # GT4GEN_EXTRA=FILE ("ADDR name" lines): also recompile these, although the decomp has C for
    # them. With GT4GEN_SHADOW=1 they keep their own label (_rcx_<name>) beside the decomp copy and
    # gt4_rcx_table pairs the two: GT4_RCX (src/hal/game.cpp) patches chosen decomp copies to jump
    # to the recompiled ones, to bisect where the decomp and the MIPS part (replay desyncs).
    # Not written to the candidate cache: the next plain run drops them again.
    if os.environ.get("GT4GEN_EXTRA"):
        for line in open(os.environ["GT4GEN_EXTRA"]).read().splitlines():
            if line.strip():
                addr_s, name = line.split()
                if name not in seen:
                    seen[name] = addr_s
                    EXTRA.add(name)
    native = set()
    for f in OUT.parent.glob("*.c"):
        if not is_out(f):
            # only labels whose C function is defined there (not declarations of what it calls)
            text = f.read_text(errors="replace")
            for cname, label in re.findall(r'\b(\w+)\s*\([^;{)]*\)\s*__asm__\("_(\w+)"\)\s*;', text):
                if re.search(r'\b' + cname + r'\s*\([^;{)]*\)\s*\{', text):
                    native.add(label)
    # an override (src/game/override) is a deliberate native: it replaces the recompiled copy a
    # stale candidate would keep (func_00340550 needs its float time, which its recompiled
    # pointer call drops)
    for f in (ROOT / "src" / "game" / "override").rglob("*.c*"):
        for name in re.findall(r'^\s*extern\s+"C"\s+[\w\s\*]+?\b(func_[0-9A-F]{8}|\w+__\w+)\s*\([^;{]*\)\s*(?:throw\(\))?\s*\{',
                               f.read_text(errors="replace"), re.M):
            native.add(name)
    # a .c override defines its C name without extern "C" (GT4_Motion__PlayList__getElement, whose
    # recompiled copy kept winning the link and dropped the float time its callers pass through)
    for f in (ROOT / "src" / "game" / "override").rglob("*.c"):
        for name in re.findall(r'^[A-Za-z_][\w\s\*]*?\b(func_[0-9A-F]{8}|\w+__\w+)\s*\([^;{]*\)\s*\{',
                               f.read_text(errors="replace"), re.M):
            native.add(name)
    # functions the decomp has since been given C for (tools/recomp_to_decomp.txt): the link takes a
    # recompiled copy over the decomp object, so a candidate left here would hide the new source
    for line in (ROOT / "tools" / "recomp_to_decomp.txt").read_text().splitlines():
        if line.strip() and not line.startswith("#"):
            native.add(line.split()[1])
    # the PS2 newlib's fwrite/fclose/close/... must not take over the host C runtime's names
    crt = set((ROOT / "tools" / "crt_names.txt").read_text().split())
    # a shadow copy may stand beside an override too (GT4GEN_SHADOW: the override keeps its label)
    shadow = EXTRA if os.environ.get("GT4GEN_SHADOW") else set()
    return [(a, n) for n, a in sorted(seen.items(), key=lambda x: x[1])
            if (n not in native or n in shadow) and "_" + n not in crt]


def _each(n, f, e):
    return f"for (int k_ = 0; k_ < {n}; k_++) d_.{f}[k_] = {e};"


def _sat(n, f, t, lo, hi, op):
    return (f"for (int k_ = 0; k_ < {n}; k_++) {{ long long x_ = (long long)a_.{f}[k_] {op} b_.{f}[k_]; "
            f"d_.{f}[k_] = ({t})(x_ < {lo} ? {lo} : x_ > {hi} ? {hi} : x_); }}")


# the EE's 128-bit parallel instructions, keyed (function field, sa); a_ = rs, b_ = rt, d_ = rd
MMI_OPS = {
    # MMI0
    (0x08, 0x00): _each(4, "w", "a_.w[k_] + b_.w[k_]"), (0x08, 0x01): _each(4, "w", "a_.w[k_] - b_.w[k_]"),
    (0x08, 0x02): _each(4, "w", "a_.sw[k_] > b_.sw[k_] ? ~0u : 0"),
    (0x08, 0x03): _each(4, "sw", "a_.sw[k_] > b_.sw[k_] ? a_.sw[k_] : b_.sw[k_]"),
    (0x08, 0x04): _each(8, "h", "a_.h[k_] + b_.h[k_]"), (0x08, 0x05): _each(8, "h", "a_.h[k_] - b_.h[k_]"),
    (0x08, 0x06): _each(8, "h", "a_.sh[k_] > b_.sh[k_] ? 0xFFFF : 0"),
    (0x08, 0x07): _each(8, "sh", "a_.sh[k_] > b_.sh[k_] ? a_.sh[k_] : b_.sh[k_]"),
    (0x08, 0x08): _each(16, "b", "a_.b[k_] + b_.b[k_]"), (0x08, 0x09): _each(16, "b", "a_.b[k_] - b_.b[k_]"),
    (0x08, 0x0A): _each(16, "b", "a_.sb[k_] > b_.sb[k_] ? 0xFF : 0"),
    (0x08, 0x10): _sat(4, "sw", "int", "-2147483648LL", "2147483647LL", "+"),
    (0x08, 0x11): _sat(4, "sw", "int", "-2147483648LL", "2147483647LL", "-"),
    (0x08, 0x14): _sat(8, "sh", "short", "-32768", "32767", "+"), (0x08, 0x15): _sat(8, "sh", "short", "-32768", "32767", "-"),
    (0x08, 0x18): _sat(16, "sb", "signed char", "-128", "127", "+"), (0x08, 0x19): _sat(16, "sb", "signed char", "-128", "127", "-"),
    (0x08, 0x12): "d_.w[0] = b_.w[0]; d_.w[1] = a_.w[0]; d_.w[2] = b_.w[1]; d_.w[3] = a_.w[1];",  # pextlw
    (0x08, 0x16): "for (int k_ = 0; k_ < 4; k_++) { d_.h[2 * k_] = b_.h[k_]; d_.h[2 * k_ + 1] = a_.h[k_]; }",
    (0x08, 0x1A): "for (int k_ = 0; k_ < 8; k_++) { d_.b[2 * k_] = b_.b[k_]; d_.b[2 * k_ + 1] = a_.b[k_]; }",
    (0x08, 0x13): "d_.w[0] = b_.w[0]; d_.w[1] = b_.w[2]; d_.w[2] = a_.w[0]; d_.w[3] = a_.w[2];",  # ppacw
    (0x08, 0x17): "for (int k_ = 0; k_ < 4; k_++) { d_.h[k_] = b_.h[2 * k_]; d_.h[4 + k_] = a_.h[2 * k_]; }",
    (0x08, 0x1B): "for (int k_ = 0; k_ < 8; k_++) { d_.b[k_] = b_.b[2 * k_]; d_.b[8 + k_] = a_.b[2 * k_]; }",
    # MMI1
    (0x28, 0x01): _each(4, "sw", "b_.w[k_] == 0x80000000u ? 0x7FFFFFFF : b_.sw[k_] < 0 ? -b_.sw[k_] : b_.sw[k_]"),
    (0x28, 0x05): _each(8, "sh", "b_.h[k_] == 0x8000 ? 0x7FFF : b_.sh[k_] < 0 ? -b_.sh[k_] : b_.sh[k_]"),
    (0x28, 0x02): _each(4, "w", "a_.w[k_] == b_.w[k_] ? ~0u : 0"),
    (0x28, 0x06): _each(8, "h", "a_.h[k_] == b_.h[k_] ? 0xFFFF : 0"),
    (0x28, 0x0A): _each(16, "b", "a_.b[k_] == b_.b[k_] ? 0xFF : 0"),
    (0x28, 0x03): _each(4, "sw", "a_.sw[k_] < b_.sw[k_] ? a_.sw[k_] : b_.sw[k_]"),
    (0x28, 0x07): _each(8, "sh", "a_.sh[k_] < b_.sh[k_] ? a_.sh[k_] : b_.sh[k_]"),
    (0x28, 0x10): _sat(4, "w", "unsigned", "0", "4294967295LL", "+"), (0x28, 0x11): _sat(4, "w", "unsigned", "0", "4294967295LL", "-"),
    (0x28, 0x14): _sat(8, "h", "unsigned short", "0", "65535", "+"), (0x28, 0x15): _sat(8, "h", "unsigned short", "0", "65535", "-"),
    (0x28, 0x18): _sat(16, "b", "unsigned char", "0", "255", "+"), (0x28, 0x19): _sat(16, "b", "unsigned char", "0", "255", "-"),
    (0x28, 0x12): "d_.w[0] = b_.w[2]; d_.w[1] = a_.w[2]; d_.w[2] = b_.w[3]; d_.w[3] = a_.w[3];",  # pextuw
    (0x28, 0x16): "for (int k_ = 0; k_ < 4; k_++) { d_.h[2 * k_] = b_.h[4 + k_]; d_.h[2 * k_ + 1] = a_.h[4 + k_]; }",
    (0x28, 0x1A): "for (int k_ = 0; k_ < 8; k_++) { d_.b[2 * k_] = b_.b[8 + k_]; d_.b[2 * k_ + 1] = a_.b[8 + k_]; }",
    # MMI2
    (0x09, 0x0A): "for (int k_ = 0; k_ < 4; k_++) { d_.h[2 * k_] = b_.h[k_]; d_.h[2 * k_ + 1] = a_.h[4 + k_]; }",  # pinth
    (0x09, 0x0E): "d_.d[0] = b_.d[0]; d_.d[1] = a_.d[0];",  # pcpyld
    (0x09, 0x12): "d_.d[0] = a_.d[0] & b_.d[0]; d_.d[1] = a_.d[1] & b_.d[1];",
    (0x09, 0x13): "d_.d[0] = a_.d[0] ^ b_.d[0]; d_.d[1] = a_.d[1] ^ b_.d[1];",
    (0x09, 0x1A): "d_ = b_; d_.h[0] = b_.h[2]; d_.h[2] = b_.h[0]; d_.h[4] = b_.h[6]; d_.h[6] = b_.h[4];",  # pexeh
    (0x09, 0x1B): "for (int k_ = 0; k_ < 4; k_++) { d_.h[k_] = b_.h[3 - k_]; d_.h[4 + k_] = b_.h[7 - k_]; }",  # prevh
    (0x09, 0x1E): "d_ = b_; d_.w[0] = b_.w[2]; d_.w[2] = b_.w[0];",  # pexew
    (0x09, 0x1F): "d_.w[0] = b_.w[1]; d_.w[1] = b_.w[2]; d_.w[2] = b_.w[0]; d_.w[3] = b_.w[3];",  # prot3w
    # MMI3
    (0x29, 0x0A): "for (int k_ = 0; k_ < 4; k_++) { d_.h[2 * k_] = b_.h[2 * k_]; d_.h[2 * k_ + 1] = a_.h[2 * k_]; }",  # pinteh
    (0x29, 0x0E): "d_.d[0] = a_.d[1]; d_.d[1] = b_.d[1];",  # pcpyud
    (0x29, 0x12): "d_.d[0] = a_.d[0] | b_.d[0]; d_.d[1] = a_.d[1] | b_.d[1];",
    (0x29, 0x13): "d_.d[0] = ~(a_.d[0] | b_.d[0]); d_.d[1] = ~(a_.d[1] | b_.d[1]);",
    (0x29, 0x1A): "d_ = b_; d_.h[1] = b_.h[2]; d_.h[2] = b_.h[1]; d_.h[5] = b_.h[6]; d_.h[6] = b_.h[5];",  # pexch
    (0x29, 0x1B): "for (int k_ = 0; k_ < 4; k_++) { d_.h[k_] = b_.h[0]; d_.h[4 + k_] = b_.h[4]; }",  # pcpyh
    (0x29, 0x1E): "d_ = b_; d_.w[1] = b_.w[2]; d_.w[2] = b_.w[1];",  # pexcw
}
# the immediate shifts: function field -> (lanes, field, operator); source rt, count sa
MMI_SHIFTS = {0x34: (8, "h", "<<"), 0x36: (8, "h", ">>"), 0x37: (8, "sh", ">>"),
              0x3C: (4, "w", "<<"), 0x3E: (4, "w", ">>"), 0x3F: (4, "sw", ">>")}


def mmi_parallel(i):
    """The table entry of a parallel MMI instruction, or None."""
    if i >> 26 != 0x1C:
        return None
    fn, sa = i & 63, (i >> 6) & 31
    if fn in MMI_SHIFTS:
        n, f, o = MMI_SHIFTS[fn]
        return _each(n, f, f"b_.{f}[k_] {o} {sa & (15 if n == 8 else 31)}")
    return MMI_OPS.get((fn, sa))


WHY = set(__import__('os').environ.get('GT4_RECOMP_WHY', '').split())


def _cargeo_sigs():
    """CarGeometry's forwarding getters take what GT HD declares (GetStepPosition_X(int, float)):
    the same rows tools/gen_cargeo_wrappers.py builds their native overrides from."""
    try:
        import gen_cargeo_wrappers
        for a, (_, ret, ps) in gen_cargeo_wrappers.cargeo_sigs().items():
            SIG_EXTRA[a] = (ret, "i" + "".join(ps))
    except Exception as e:
        print("gen_recomp: CarGeometry signatures unavailable:", e)


_cargeo_sigs()


def fsig_table():
    """Every function with float parameters, for gt4_fcall: PS2 address -> return + parameters."""
    sig(0)
    rows = {}
    for a, k in _SIGS.items():
        if isinstance(a, int) and k and "f" in k[1] and set(k[0] + k[1]) <= set("if"):
            rows[a] = k[0] + k[1]
    for a, k in SIG_EXTRA.items():
        if "f" in k[1] and set(k[0] + k[1]) <= set("if"):
            rows[a] = k[0] + k[1]
    for a in list(rows):  # a decompiled definition's own order wins over the declarations' vote
        if a not in SIG_EXTRA:
            d = fsig(f"cf_{a:08X}")
            if d and "f" in d and set(d) <= set("if"):
                rows[a] = rows[a][0] + d
    out = ["/* float signatures for calls through pointers (gt4_fcall, src/hal/game.cpp) */",
           "const struct { unsigned ps2; const char *sig; } gt4_fsig_table[] = {"]
    out += [f'    {{ 0x{a:08X}u, "{k}" }},' for a, k in sorted(rows.items())]
    out += ["};", "const unsigned gt4_fsig_count = sizeof(gt4_fsig_table) / sizeof(gt4_fsig_table[0]);", "", ""]
    return chr(10).join(out)


def addr_names():
    names = {}
    try:
        import port_link
        for k, v in port_link.symbol_addrs().items():
            if v[1] == "func":
                names.setdefault(v[0], k)
    except Exception:
        pass
    return names


def main():
    load_synth()
    want = set(sys.argv[1:])
    names = addr_names()
    # feedback from runs: targets of calls through pointers that gt4_fcall had no float signature
    # for (logged once each in gt4.log). Their code says which floats they read.
    logged = set()
    for log in ROOT.glob("port_arc*/gt4.log"):
        logged |= {int(x, 16) for x in re.findall(r"PS2 0x([0-9A-F]{8})" + chr(92) + r"): no float signature", log.read_text(errors="replace"))}
    FEEDBACK.update(a for a in logged if CODE_LO <= a < CODE_HI)
    for n_ in range(8):
        for a in FEEDBACK:
            need = fargs_read(a)[0]
            if need and a not in SIG_EXTRA and a not in NOSYNTH and list(need) == list(range(12, 12 + len(need))):
                k = sig(a)
                if not (k and "f" in k[1]):
                    WANT[a] = need
        stubs = candidates()
        nfret = len(FRET_T)
        out, skipped, decls, okay = one_pass(stubs, want, quiet=True)
        changed = len(FRET_T) != nfret
        for a, v in list(SYNTH.items()):  # one that did not translate after all: forget it
            if v[2] not in okay:
                del SYNTH[a]
                SIG_EXTRA.pop(a, None)
                _SIGS.pop(a, None)
                if a in _NATURAL:  # back to what its declarations say (sinf's f(f)), not to nothing
                    _SIGS[a] = _NATURAL[a]
                NOSYNTH.add(a)
                changed = True
        for a, need in sorted(WANT.items()):
            if a in SYNTH or a in NOSYNTH or a in SIG_EXTRA:
                continue
            base = sig(a)
            if len(need) > 4:
                NOSYNTH.add(a)  # all of f12..f19: a variadic function's register spill, not parameters
                continue
            # no declaration with floats: C callers pass their integers first, so the floats go
            # after the last integer slot there is
            SYNTH[a] = ((base[0] if base else "i"), (base[1] if base else "iiiiiiii") + "f" * len(need), names.get(a, f"func_{a:08X}"))
            SIG_EXTRA[a] = SYNTH[a][:2]
            _SIGS[a] = SYNTH[a][:2]
            changed = True
        WANT.clear()
        if not changed:
            break
    out, skipped, decls, okay = one_pass(stubs, want, quiet=False)
    if not want:
        SYNTH_FILE.write_text(__import__("json").dumps({f"{a:08X}": list(v) for a, v in sorted(SYNTH.items())}, indent=1) + chr(10))
    write_out(out, skipped, decls, stubs, want)


NOSYNTH = set()
EXTRA = set()  # GT4GEN_EXTRA functions (candidates())
RCX = []  # (C name, PS2 name) of shadow copies: gt4_rcx_table
FEEDBACK = set()
FRET_T = set()  # targets some caller treats as float-returning (calls through cff_)


def one_pass(stubs, want, quiet):
    out, skipped, decls = [], {}, set()
    RCX.clear()
    done, okay = set(), set()
    for addr_s, name in stubs:
        if name in done:
            continue
        done.add(name)
        if want and name not in want and addr_s not in want and f"0x{addr_s}" not in want:
            continue
        a = int(addr_s, 16)
        try:
            lines, calls, codeptrs, used_f, params, ret, fret = translate(a)
        except Skip as e:
            k = re.sub(r" 0x\w+", "", str(e)) if not str(e).startswith(("op", "special")) else str(e)
            skipped[k] = skipped.get(k, 0) + 1
            if not quiet and WHY and ("all" in WHY or addr_s in WHY or name in WHY):
                chain, tb = [], e.__traceback__
                while tb:
                    loc = tb.tb_frame.f_locals
                    chain.append(f"{tb.tb_frame.f_code.co_name}:{tb.tb_lineno}" + (f"@{loc['a']:08X}" if isinstance(loc.get('a'), int) else "")
                                 + (f" i={loc['i']:08X}" if isinstance(loc.get('i'), int) else ""))
                    tb = tb.tb_next
                print(f"skip {name} 0x{addr_s}: {e} [{' > '.join(chain[1:])}]")
            continue
        for c in calls:
            # unprototyped: a signature with floats can run past eight arguments
            decls.add(f'int cf_{c:08X}() __asm__("_func_{c:08X}");')
        FRET_T.update(fret)
        for c in fret:
            # unprototyped: a signature with floats can run past eight arguments
            decls.add(f'float cff_{c:08X}() __asm__("_func_{c:08X}");')
        for c in codeptrs:
            decls.add(f'extern char cp_{c:08X}[] __asm__("_func_{c:08X}");')
        pnames = {q.split()[1] for q in params}
        regs = [r for r in R[1:] if r not in pnames] + ["hi", "lo", "hi1", "lo1", "fcc"]
        cid = f"gr_{addr_s}_{len(out)}"
        rt_, rv_ = ("float", "FL(f0)") if ret == "f" else ("long long", "((long long)h_v0 << 32 | (unsigned)v0)") if ret == "w" else ("int", "v0")
        shadow = name in EXTRA and os.environ.get("GT4GEN_SHADOW")
        if shadow:
            RCX.append((cid, name))
        fn = [f"{rt_} {cid}({', '.join(params)}) __asm__(\"_{'rcx_' if shadow else ''}{name}\");",
              f"{rt_} {cid}({', '.join(params)})",
              "{",
              "    int " + ", ".join(f"{r} = 0" for r in regs) + ";",
              "    float acc = 0;",
              f"    if (gt4_recomp_tracing) gt4_recomp_enter(\"{name}\");"]
        if used_f:
            fn.append("    int " + ", ".join(f"f{f} = 0" for f in sorted(used_f)) + ";")
        lines = apply_patches(name, lines)
        fn += [ln.replace("return RET;", f"return {rv_};") for ln in lines]
        fn.append(f"    return {rv_};")
        fn.append("}")
        out.append(f"/* {'shadow ' if shadow else ''}{name} (0x{addr_s}) */\n" + "\n".join(fn))
        okay.add(name)
    return out, skipped, decls, okay


_PATCHES = None


def load_patches():
    """src/game/recomp_patches.txt: line replacements in chosen recompiled functions. An entry is
    "@ NAME" (or "@ NAME xN": exactly N matches), then the lines to find ("- " + the line as generated,
    consecutive, compared without leading spaces) and their replacement ("+ " lines). Every match in
    the function is replaced; an entry that matches nothing (or not N times) stops the generator."""
    global _PATCHES
    if _PATCHES is not None:
        return _PATCHES
    _PATCHES = {}
    f = ROOT / "src" / "game" / "recomp_patches.txt"
    if not f.exists():
        return _PATCHES
    cur = None
    for raw in f.read_text(encoding="utf-8").splitlines():
        if raw.startswith("@ "):
            parts = raw[2:].split()
            cur = {"find": [], "repl": [], "n": int(parts[1][1:]) if len(parts) > 1 else None, "used": 0}
            _PATCHES.setdefault(parts[0], []).append(cur)
        elif raw.startswith("- ") and cur is not None:
            cur["find"].append(raw[2:].strip())
        elif raw.startswith("+ ") and cur is not None:
            cur["repl"].append(raw[2:])
    return _PATCHES


def apply_patches(name, lines):
    for e in load_patches().get(name, []):
        k, out, i, n = len(e["find"]), [], 0, 0
        while i < len(lines):
            if [ln.strip() for ln in lines[i:i + k]] == e["find"]:
                out += ["    " + r for r in e["repl"]]
                i += k
                n += 1
            else:
                out.append(lines[i])
                i += 1
        if n == 0 or (e["n"] is not None and n != e["n"]):
            sys.exit(f"recomp_patches.txt: {name}: {e['find'][0]!r}... matched {n} times")
        lines = out
    return lines


def rcx_table():
    """Shadow copies and the decomp functions they stand beside (GT4GEN_SHADOW, GT4_RCX)."""
    if not RCX:
        return "\nvoid *gt4_rcx_table[2];\nint gt4_rcx_count = 0;\n"
    s = "\n" + "".join(f'extern char rcx_{c}[] __asm__("_rcx_{n}"), dcx_{c}[] __asm__("_{n}");\n' for c, n in RCX)
    s += "void *gt4_rcx_table[] = {\n" + "".join(f"    rcx_{c}, dcx_{c},\n" for c, n in RCX) + "};\n"
    return s + f"int gt4_rcx_count = {len(RCX)};\n"


def write_out(out, skipped, decls, stubs, want):
    hdr = ("/* Generated by tools/gen_recomp.py: stubbed PS2 functions recompiled instruction by instruction\n"
           " * from the executable. Do not edit; fix the generator, or write a native and re-run it. */\n"
           "#pragma clang diagnostic ignored \"-Wunused-variable\"\n"
           "#pragma clang diagnostic ignored \"-Wunused-but-set-variable\"\n"
           "#pragma clang diagnostic ignored \"-Wunused-label\"\n"
           "#pragma clang diagnostic ignored \"-Wint-conversion\"\n"
           "extern int gt4_recomp_tracing; /* GT4_RECOMP_TRACE, src/hal/game.cpp */\n"
           "void gt4_recomp_enter(const char *name);\n"
           "int gt4_fcall(unsigned target, const int *ia, const int *fa, int nf, int *f0);\n"
           "/* after a call through a pointer typed int: drop a float the target left on the x87 stack */\n"
           "void gt4_x87_drop(void);\n"
           "static inline float FL(int x) { union { int i; float f; } u; u.i = x; return u.f; }\n"
           "static inline int FI(float f) { union { int i; float f; } u; u.f = f; return u.i; }\n"
           "/* the R5900 FPU: x/0 gives the largest float of the right sign, sqrt ignores the sign,\n"
           "   cvt.w.s truncates and saturates */\n"
           "static inline float FDIV(float a, float b) { return a / b; } /* EE-exact (tools/port_link.py): x/0 saturates */\n"
           "static inline float FSQRT(float a) { return __builtin_sqrtf(a); } /* EE-exact: the root of |a| */\n"
           "/* a 128-bit EE register for the parallel (MMI) instructions */\n"
           "typedef union { unsigned w[4]; int sw[4]; unsigned short h[8]; short sh[8]; unsigned char b[16]; signed char sb[16]; unsigned long long d[2]; } gt4_q;\n"
           "/* VU0 (src/hal/vu0.cpp): the register file shared with micro programs (hal::Vu1's layout) */\n"
           "struct gt4_vu0_regs { float vf[32][4]; float acc[4]; unsigned short vi[16]; float q, qnew, i; };\n"
           "extern struct gt4_vu0_regs *gt4_vu0;\n"
           "void gt4_vu0_callms(unsigned pc);\n"
           "#define vf (gt4_vu0->vf)\n"
           "#define vacc (gt4_vu0->acc)\n"
           "#define vq (gt4_vu0->q)\n"
           "#define VQSET(x) (gt4_vu0->q = gt4_vu0->qnew = (x))\n"
           "extern unsigned gt4_vu0_r; /* VU0 R (vrinit / vrnext), defined in the first chunk */\n"
           "extern unsigned gt4_vu0_clip; /* VU0 clip flag (vi18), defined in the first chunk */\n"
           "#define VR gt4_vu0_r\n"
           "static inline int CVTW(float a) { return a >= 2147483648.0f ? 0x7FFFFFFF : a <= -2147483648.0f ? (int)0x80000000 : (int)a; }\n"
           "/* VU vmax / vmini order the bit patterns as sign-magnitude numbers (no NaN on the VU: 0x7FFFFFFF, the\n"
           "   games' 'largest float', is a NaN to x86 and would win or lose every compare) */\n"
           "static inline int VKEY(float a) { int i; __builtin_memcpy(&i, &a, 4); return i >= 0 ? i : -(i & 0x7FFFFFFF); }\n"
           "static inline float VMAXF(float a, float b) { return VKEY(a) > VKEY(b) ? a : b; }\n"
           "static inline float VMINF(float a, float b) { return VKEY(a) < VKEY(b) ? a : b; }\n")
    if not want:
        head = hdr + "\n".join(sorted(decls)) + "\n\n"
        # contiguous runs of about equal size: a function stays in the same chunk from run to run
        # unless the set before it changes much, and an unchanged chunk is not rewritten (its
        # object stays up to date)
        total, parts, acc = sum(len(x) for x in out), [[] for _ in range(CHUNKS)], 0
        for x in out:
            parts[min(CHUNKS - 1, acc * CHUNKS // max(total, 1))].append(x)
            acc += len(x)
        for k, part in enumerate(parts):
            f = OUT if k == 0 else OUT.with_name(f"recomp_gen_{k}.c")
            text = head + ("unsigned gt4_vu0_r = 0x3F800000;\nunsigned gt4_vu0_clip;\n\n" + fsig_table() if k == 0 else "") + "\n\n".join(part) + "\n"
            if k == 0:
                text += rcx_table()
            if not f.exists() or f.read_text() != text:
                f.write_text(text, newline="\n")
        for f in OUT.parent.glob("recomp_gen_*.c"):
            if int(f.stem.rsplit("_", 1)[1]) >= CHUNKS:
                f.unlink()
    print(f"{len(out)} recompiled natives of {len(stubs)} stubs; skipped: " + ", ".join(f"{k} {v}" for k, v in sorted(skipped.items(), key=lambda x: -x[1])))


if __name__ == "__main__":
    main()
