"""CarGeometry__* forward to the inner geometry (at 0x1C) through one vtable slot. On the EE the
wrapper passes a1.. / f12.. on untouched and leaves the callee's v0 / f0 for its caller, so the
decomp writes most as `void w(Obj*, void*)`. Natively each one has to carry its real parameters
and result: the parameters come from GT HD's symbols (config/gthd_names.txt, e.g.
`CarGeometry::GetStepPosition_X(int, float) const`); Is* / Has* / Does* / GetNum* return int,
the rest float. Writes an override for each wrapper; tools/gen_recomp.py's SIG_EXTRA rows for
0x0038DCD8..0x0038E798 must agree (it reads the same file: see cargeo_sigs())."""
import re
from pathlib import Path
R = Path(__file__).resolve().parent.parent
SRC = R / "third_party/gt4-decomp/src/race/CarGeometry_NormalCarGeometry"
OUT = R / "src/game/override/race/CarGeometry_NormalCarGeometry"
NAMES = R / "third_party/gt4-decomp/config/gthd_names.txt"


def cargeo_sigs():
    """{ps2 address: (name, return kind, [param kinds])} for CarGeometry's forwarding getters."""
    out = {}
    for line in NAMES.read_text(errors="replace").splitlines():
        f = line.split("\t")
        if len(f) < 5 or not f[1].startswith("CarGeometry__"):
            continue
        m = re.match(r"CarGeometry::\w+\(([^)]*)\) const$", f[4].strip())
        if not m:
            continue
        ps = [p.strip() for p in m.group(1).split(",") if p.strip()]
        if any(p not in ("int", "float") for p in ps):
            continue
        meth = f[1][len("CarGeometry__"):]
        ret = "i" if re.match(r"(?:Is|Has|Does|GetNum)", meth) else "f"
        out[int(f[0], 16)] = (f[1], ret, ["f" if p == "float" else "i" for p in ps])
    return out


def main():
    n = 0
    for a, (name, ret, ps) in sorted(cargeo_sigs().items()):
        # the MIPS: `lw $aN, OFF($a0)` (the inner geometry; N is the first argument register
        # the getter does not use), `lw v, 0(aN)`, `addiu v, v, SLOT*8`, then lh / lw / jalr
        import subprocess, sys
        dis = subprocess.run([sys.executable, str(R / "tools/ee_dis.py"), f"{a:08X}"], capture_output=True, text=True).stdout
        m = re.search(r"lw\s+\$a(\d), (0x[0-9A-F]+)\(\$a0\)\n[^\n]*lw\s+\$(\w+), 0x0\(\$a\1\)\n"
                      r"[^\n]*addiu\s+\$\3, \$\3, (0x[0-9A-F]+)\n[^\n]*lh\s+\$a0, 0x0\(\$\3\)\n"
                      r"[^\n]*lw\s+\$(\w+), 0x4\(\$\3\)\n[^\n]*jalr\s+\$\5", dis)
        if not m or int(m.group(4), 16) % 8:
            print("skip (shape)", name)
            continue
        if int(m.group(1)) != 1 + ps.count("i"):
            print("skip (arity disagrees with the MIPS)", name)
            continue
        off, slot = m.group(2), int(m.group(4), 16) // 8
        rt = "f32" if ret == "f" else "s32"
        tys = ["f32" if k == "f" else "s32" for k in ps]
        plist = "".join(f", {ty} a{i}" for i, ty in enumerate(tys, 1))
        fnty = "".join(f", {ty}" for ty in tys)
        call = "".join(f", a{i}" for i in range(1, len(tys) + 1))
        body = f"""#include "types.h"

/* GT4 port: tools/gen_cargeo_wrappers.py. The EE wrapper passes its arguments and the callee's
 * result through in registers; natively they are carried explicitly, as GT HD declares
 * {name.replace("__", "::")}. */
struct VEntry {{ s16 delta; s16 index; {rt} (*fn)(void *{fnty}); }};
struct ObjInner {{ VEntry *vtbl; }};
struct Obj {{ char pad[{off}]; ObjInner *inner; }};

extern "C" {rt} {name}(Obj *arg0{plist}) {{
    ObjInner *in = arg0->inner;
    VEntry *e = &in->vtbl[{slot}];
    return e->fn((char *)in + e->delta{call});
}}
"""
        OUT.mkdir(parents=True, exist_ok=True)
        (OUT / (name + ".cpp")).write_text(body)
        n += 1
    print(n, "wrappers")


if __name__ == "__main__":
    main()
