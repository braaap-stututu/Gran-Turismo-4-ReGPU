#!/usr/bin/env python3
"""The recompiled EE code (src/game/runtime/recomp_gen*.c) for the 64-bit build.

tools/gen_recomp.py passes each EE register to libgcc's double arithmetic as one argument, though a double's
halves are in a0 and h_a0: the callee, which takes doubles, finds the second operand's low half where the first
one's high half belongs. Here each operand goes as its two halves (argument slots, tools/x64_slots.py).
"""
import re

DOUBLES = {"0057F578": 2, "0057FA38": 2, "0057F8B8": 2, "0057F768": 2, "0057FA98": 1}
CALL = re.compile(r"(cf_(" + "|".join(DOUBLES) + r")\)?)\(a0, a1, [^()]*\)")


def apply(text):
    out, wide = [], set()
    for line in text.splitlines():
        if line == "{":
            wide = set()
        elif line.startswith("    int h_"):
            wide |= set(re.findall(r"\bh_a\d", line))
        m = CALL.search(line)
        if m and {f"h_a{i}" for i in range(DOUBLES[m.group(2)])} <= wide:
            halves = ", ".join(f"a{i}, h_a{i}" for i in range(DOUBLES[m.group(2)]))
            line = f"{line[:m.start()]}{m.group(1)}({halves}){line[m.end():]}"
        out.append(line)
    return "\n".join(out) + "\n"
