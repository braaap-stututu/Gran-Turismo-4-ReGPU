#!/usr/bin/env python3
"""Second pass over the translated VU1 code: src/hal/vu1_gen.cpp (tools/vu1_translate.py) -> src/hal/vu1_fast.cpp.

Usage: py -3 tools/vu1_optimize.py [in.cpp out.cpp]

The translator's pairs each wait for their registers (VuStall: cyc = max(cyc, vfReady[r])), note when their
result is ready and put their MAC flags into a history. Run one after the other, those are a chain the CPU has to
follow step by step, whatever else it could do at once: it was most of the VU1 thread's time. Nearly none of them
can matter, and the control flow says which:
 - a pair takes a cycle at least and a result is ready 4 cycles after its pair, so a stall on r waits only when one
   of the 3 pairs before wrote r;
 - noting a result's time is for such a stall (or for code not known: see below) within the next 3 pairs;
 - a MAC result is read only where a path leads from it to a flag read with no other MAC result written 4 pairs or
   more before that read (which would be the one read).
Where control goes is known but for jr, a program's start and its end. So there are two copies: the fast one, made
for the paths known, and the translator's own (slow), which starts every program and every jr's target and hands over
to the fast one at the first branch target 3 pairs or more on: whatever was pending before is done by then, and what
those pairs left pending the fast copy knows of. The fast copy needs labels at branch targets only, so the compiler
sees whole stretches of pairs.
Same results bit for bit: tools/vu1_replay.cmd compares recorded programs."""
import re
import sys
from collections import defaultdict

SRC, OUT = (sys.argv[1], sys.argv[2]) if len(sys.argv) > 2 else ('src/hal/vu1_gen.cpp', 'src/hal/vu1_fast.cpp')
text = open(SRC).read()
NAME = 'Vu1Exec'

LABEL = re.compile(r'^L_([0-9A-F]{4}):$')
GOTO = re.compile(r'goto L_([0-9A-F]{4});|\{ jt = 0x([0-9A-F]{4}); return 0; \}')

# ---- the chunks: their labels in order, each label's lines
chunks = []
for m in re.finditer(r'^uint32_t %s_(\d+)\(Vu1& v, uint32_t& jt\)\n\{\n(.*?)\n\}$' % NAME, text, re.S | re.M):
    labels, cur = [], None
    for line in m.group(2).split('\n'):
        lm = LABEL.match(line)
        if lm:
            cur = []
            labels.append((int(lm.group(1), 16), cur))
        elif cur is not None:
            cur.append(line.strip())
    while labels[-1][1] and labels[-1][1][-1] == '':
        labels[-1][1].pop()
    chunks.append(labels)
body = {pc: lines for labels in chunks for pc, lines in labels}
nextpc = {}
for labels in chunks:
    for (pc, _), (n, _) in zip(labels, labels[1:]):
        nextpc[pc] = n


class Pair:
    def __init__(self, pc, k, code):
        self.pc, self.k, self.code = pc, k, code
        self.out, self.open = [], False  # successors (Pair keys); open: it can also go where nothing is known
        self.reads = set(int(r) for r in re.findall(r'VuStall\(v, cyc, (\d+)\)', code)) - {0}
        self.writes = set(int(r) for r in re.findall(r'v\.vfReady\[(\d+)\] = cyc \+ 4;', code))
        for r in re.findall(r'VuWrite(?:D<[^>]*>|OpmT<[^>]*>|Raw)\(v, cyc, &v\.(?:vf\[\d+\]|acc), (-?\d+)', code):
            if int(r) > 0:
                self.writes.add(int(r))
        self.push = bool(re.search(r'VuWrite(?:D|OpmT)<true', code))
        self.opm = bool(re.search(r'VuWriteOpmT<true', code))
        self.macread = 'v.mac.Read' in code
        rest = re.sub(r'v\.vfReady\[\d+\] = cyc \+ 4;', '', code)
        assert 'vfReady' not in rest, code
        assert code.count('cyc++') == 1, code


pairs, shape = {}, {}
for pc, lines in body.items():
    pairs[pc, 0] = p = Pair(pc, 0, lines[0])
    if len(lines) == 1:
        shape[pc] = 'fall'
        p.out = [(nextpc[pc], 0)]
    elif len(lines) == 2:
        shape[pc] = 'go'
        g = GOTO.fullmatch(lines[1])
        p.out = [(int(g.group(1) or g.group(2), 16), 0)]
    elif re.fullmatch(r'\{ jt = 0x[0-9A-F]{4}; return 1; \}', lines[2]):
        shape[pc] = 'end'
        pairs[pc, 1] = q = Pair(pc, 1, lines[1])
        p.out, q.open = [(pc, 1)], True
    else:
        assert len(lines) == 4, (hex(pc), lines)
        pairs[pc, 1] = q = Pair(pc, 1, lines[2])
        p.out = [(pc, 1)]
        if 'return 0; }' in lines[3] and 'jt = tj;' in lines[3]:
            shape[pc] = 'jr'
            q.open = True
        else:
            shape[pc] = 'branch'
            q.out = [(int(a or b, 16), 0) for a, b in GOTO.findall(lines[3])]
            assert q.out, lines[3]
for p in pairs.values():
    for s in p.out:
        assert s in pairs, (hex(p.pc), s)
preds = defaultdict(list)
for key, p in pairs.items():
    for s in p.out:
        preds[s].append(key)

# ---- registers written in the last 3 pairs on any known path, as of each pair's start: r -> pairs ago (least)
recent = {k: {} for k in pairs}
work = list(pairs)
while work:
    key = work.pop()
    p = pairs[key]
    after = {r: a + 1 for r, a in recent[key].items() if a < 3}
    for r in p.writes:
        after[r] = 1
    for s in p.out:
        st, ch = recent[s], False
        for r, a in after.items():
            if st.get(r, 99) > a:
                st[r], ch = a, True
        if ch:
            work.append(s)
stall = {k: p.reads & set(recent[k]) for k, p in pairs.items()}


# ---- results whose time is looked at: by a stall kept, or by code not known, within 3 pairs
def noted(key, r):
    seen, front = set(), [(key, 0)]
    while front:
        k, n = front.pop()
        p = pairs[k]
        if p.open:
            return True  # (n pairs after it: fewer than 3, or it would not be in front)
        if n == 3:
            continue
        for s in p.out:
            if r in stall[s]:
                return True
            if r in pairs[s].writes and not pairs[s].open:
                continue  # (written again: that one's time counts)
            if (s, n + 1) not in seen:
                seen.add((s, n + 1))
                front.append((s, n + 1))
    return False


note = {(k, r) for k, p in pairs.items() for r in p.writes if noted(k, r)}


# ---- MAC results that can be read: forward from each, d = pairs since the first later one (None: none yet)
def macread(key):
    seen, front = set(), [(key, None)]
    while front:
        k, d = front.pop()
        p = pairs[k]
        if p.open:
            return True
        for s in p.out:
            q = pairs[s]
            e = None if d is None else d + 1
            if e is not None and e >= 4:
                continue
            if q.macread or q.opm:
                return True
            if e is None and q.push:
                e = 0
            if (s, e) not in seen:
                seen.add((s, e))
                front.append((s, e))
    return False


mac = {k for k, p in pairs.items() if p.push and macread(k)}

targets = set()
for pc, lines in body.items():
    for a, b in GOTO.findall(lines[-1] if len(lines) > 1 else ''):
        targets.add(int(a or b, 16))


def fast(key):
    p = pairs[key]
    c = p.code
    kept = stall[key]
    c = re.sub(r'VuStall\(v, cyc, (\d+)\); ?', lambda m: m.group(0) if int(m.group(1)) in kept else '', c)
    # two waits on end: one step of the count
    c = re.sub(r'VuStall\(v, cyc, (\d+)\); VuStall\(v, cyc, (\d+)\);', lambda m: 'VuStall2(v, cyc, %s, %s);' % m.groups() if m.group(1) != m.group(2) else 'VuStall(v, cyc, %s);' % m.group(1), c)
    if key not in mac:
        c = re.sub(r'VuWrite(D|OpmT)<true', r'VuWrite\1<false', c)
    for r in p.writes:
        if (key, r) not in note:
            c = c.replace(' v.vfReady[%d] = cyc + 4;' % r, '')
            c = re.sub(r'(VuWrite(?:D<[^>]*>|OpmT<[^>]*>|Raw)\(v, cyc, &v\.vf\[%d\], )%d\b' % (r, r), r'\1-1', c)
    return c


L = ['// Generated by tools/vu1_optimize.py from %s: do not edit.' % SRC.replace('\\', '/'),
     '#define VU_DAZ 1', '#define VU_LOCAL_CYC 1', '#include "hal/vu1_rt.h"', '',
     '#ifdef _MSC_VER', '#pragma warning(disable : 4102) // unreferenced label', '#else',
     '#pragma clang diagnostic ignored "-Wunused-label"', '#endif', 'namespace hal', '{', 'namespace', '{',
     '// returns: 0 on at jt (not known how: the slow copy), 3 on at jt in the fast copy, 1 the end (jt after it), 2 no code at jt']
BACK = ['    uint32_t cyc = v.cyc;', '    struct CycBack', '    {', '        Vu1& v;', '        const uint32_t& c;', '        ~CycBack() { v.cyc = c; }', '    } cycBack{ v, cyc };']
for c, labels in enumerate(chunks):
    mine = [pc for pc, _ in labels]
    # the fast copy
    L += ['uint32_t Fast_%d(Vu1& __restrict v, uint32_t& __restrict jt)' % c, '{'] + BACK + ['    switch (jt)', '    {']
    L += ['    case 0x%04X: goto L_%04X;' % (pc, pc) for pc in mine if pc in targets]
    L += ['    default: return 2;', '    }']
    reachable = False
    for pc, lines in labels:
        if pc in targets:
            L.append('L_%04X:' % pc)
            reachable = True
        if not reachable:
            continue  # (only entered from outside: the slow copy's)
        out = [fast((pc, 0))] + lines[1:]
        if (pc, 1) in pairs:
            out[1 if shape[pc] == 'end' else 2] = fast((pc, 1))
        if shape[pc] != 'jr':
            out[1:] = [re.sub(r'(\{ jt = 0x[0-9A-F]{4}; )return 0; \}', r'\1return 3; }', x) for x in out[1:]]
        L += ['    ' + x for x in out]
        reachable = shape[pc] == 'fall'
    if reachable:
        L.append('    return 2;')
    L.append('}')
    # the slow one: the translator's code, counting its pairs
    L += ['__declspec(noinline) uint32_t Slow_%d(Vu1& v, uint32_t& jt)' % c, '{', '    uint32_t n = 0;'] + BACK + ['    switch (jt)', '    {']
    L += ['    case 0x%04X: goto L_%04X;' % (pc, pc) for pc in mine]
    L += ['    default: return 2;', '    }']
    for pc, lines in labels:
        L.append('L_%04X:' % pc)
        if pc in targets:
            L.append('    if (n >= 3) { jt = 0x%04X; return 3; }' % pc)
        L.append('    n += %d;' % (2 if (pc, 1) in pairs else 1))
        L += ['    ' + x for x in lines]
    L.append('}')
tab = re.search(r'^const uint8_t kChunkOf\[0x800\] = \{.*?^\};$', text, re.S | re.M).group(0)
L += [tab, '}', '', 'uint32_t %s(Vu1& v, uint32_t pc)' % NAME, '{', '    uint32_t jt = pc, r = 0;', '    for (;;)', '    {',
      '        const uint32_t c = jt < 0x4000 && !(jt & 7) ? kChunkOf[jt >> 3] : 255;', '        if (r == 3)', '            switch (c)', '            {']
L += ['            case %d: r = Fast_%d(v, jt); break;' % (c, c) for c in range(len(chunks))]
L += ['            default: r = 2; break;', '            }', '        else', '            switch (c)', '            {']
L += ['            case %d: r = Slow_%d(v, jt); break;' % (c, c) for c in range(len(chunks))]
L += ['            default: r = 2; break;', '            }', '        if (r == 1)', '            return jt;', '        if (r == 2)', '        {',
      '            v.bad = jt;', '            return 0xFFFFFFFFu;', '        }', '    }', '}', '}', '']
open(OUT, 'w', newline='\n').write('\n'.join(L))
print('%d pairs; stalls %d -> %d, times noted %d -> %d, MAC results %d -> %d; %d of %d labels are branch targets' % (
    len(pairs), sum(len(p.reads) for p in pairs.values()), sum(map(len, stall.values())), sum(len(p.writes) for p in pairs.values()), len(note),
    sum(p.push for p in pairs.values()), len(mac), len(targets), len(body)))
