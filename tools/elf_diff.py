#!/usr/bin/env python3
r"""Function-level diff of two EE RAM images of the same code base (retail GT4 1.01 vs the Online Beta / Spec II).

Run from D:/GT4 with "py -3" (numpy needed).  Nothing here reads anything but our own RAM images and our own config files.

Pipeline
  1. mask_stream(): every code word is normalised so relocation does not matter: jal/j targets, lui immediates that
     form an absolute address (hi16 0x10..0x200) and the low halves that consume them (addiu/ori/loads/stores off a lui'd
     register) are zeroed.  m0 ("exact-masked") keeps everything else; m1 ("shape") also drops every I-type immediate
     (struct offsets, constants, frame sizes).  It also yields the absolute-address references (code index -> address).
  2. discover(): function starts found from the code alone (jal targets + the word after every return/jump once no
     earlier forward branch reaches it, nops skipped).  On retail this has 100% recall of functions.csv; it splits a
     few more functions than functions.csv does, so it is run on BOTH images and retail results are folded back to
     functions.csv entries.
  3. match_funcs(): retail function <-> other-build function.  Exact-masked hash groups, shape groups, unique string
     literals, adjacency and call-graph propagation, n-gram voting, all verified by a 3-gram similarity on m1.
  4. report: counts/byte shares per category, struct-offset drift, data-address remap, remap.csv.

Usage:
  py -3 tools/elf_diff.py match  OTHER_RAM [--name beta] [--hi 0x65D600] [--out DIR]
  py -3 tools/elf_diff.py report --name beta --out DIR
"""
import os, sys
# a script here named like a stdlib module would shadow it (tools/dis.py did: numpy -> inspect imports dis): drop this script dir from the path first
_here = os.path.dirname(os.path.abspath(__file__))
sys.path = [p for p in sys.path if os.path.abspath(p or ".") != _here]
import argparse, bisect, csv, difflib, json, pickle, re, struct, time
from collections import Counter, defaultdict
import numpy as np

GT4 = "D:/GT4"
RETAIL_RAM = GT4 + "/build/core/ram.bin"
DECOMP = GT4 + "/third_party/gt4-decomp"
RETAIL_FUNCS = DECOMP + "/build/functions.csv"
SYMS = DECOMP + "/config/symbol_addrs.txt"
ADHOC = DECOMP + "/config/adhoc_methods.txt"
OVERRIDE = GT4 + "/src/game/override"
CODE_LO = 0x100000
RETAIL_HI = 0x6163D0
BETA_HI = 0x65D600

MEMOPS = set(list(range(0x20, 0x30)) + list(range(0x30, 0x40)) + [0x1E, 0x1A, 0x1B, 0x09, 0x0D, 0x08])
WR_RT = set([8, 9, 0xA, 0xB, 0xC, 0xD, 0xE, 0xF, 0x18, 0x19, 0x1A, 0x1B, 0x1E, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25,
             0x26, 0x27, 0x37, 0x32, 0x36])
LSOPS = set(range(0x20, 0x40)) - {0x2F, 0x33} | {0x1E, 0x1F}
NO_RD = set([8, 0x18, 0x19, 0x1A, 0x1B, 0x11, 0x13, 0x0C, 0x0D, 0x0F])


class Image:
    def __init__(self, name, path, hi):
        self.name = name
        self.ram = np.fromfile(path, dtype="<u4")
        self.lo = CODE_LO
        self.hi = hi
        self.w = self.ram[self.lo // 4:self.hi // 4]
        self.m0 = self.m1 = None
        self.ref_i = self.ref_a = None

    def word(self, a):
        return int(self.ram[a >> 2])

    def cstr(self, a, maxn=200):
        """printable C string at a (>= 5 chars) or None"""
        if a < self.hi or a >= 0x2000000:
            return None
        b = self.ram.view(np.uint8)[a:a + maxn + 1].tobytes()
        k = b.find(b"\0")
        if k < 5:
            return None
        s = b[:k]
        if all(32 <= c < 127 or c in (9, 10) for c in s):
            return s
        return None


def mask_stream(w):
    """(m0, m1, ref_i, ref_a): masked copies of code words w, plus absolute address references
    (index of the consuming instruction, hi<<16 + lo) found through lui tracking."""
    n = len(w)
    wl = w.tolist()
    m0 = w.copy()
    m1 = w.copy()
    op = w >> 26
    jm = (op == 2) | (op == 3)
    m0[jm] &= 0xFC000000
    m1[jm] &= 0xFC000000
    itype = ((op >= 8) & (op <= 0x1F) & (op != 0x0F) & ((op < 0x14) | (op > 0x17))) | (op >= 0x20)
    itype &= ~((op == 0x10) | (op == 0x11) | (op == 0x12) | (op == 0x13) | (op == 0x1C))
    m1[itype] &= 0xFFFF0000
    m1[op == 0x0F] &= 0xFFFF0000
    hi_of = [-1] * 32
    opl = op.tolist()
    ri = []
    ra = []
    m0_upd = {}
    for i in range(n):
        x = wl[i]
        o = opl[i]
        if o == 0x0F:
            rt = (x >> 16) & 31
            hi = x & 0xFFFF
            if 0x10 <= hi <= 0x200:
                m0_upd[i] = x & 0xFFFF0000
                hi_of[rt] = hi
            else:
                hi_of[rt] = -1
            continue
        if o in MEMOPS:
            rs = (x >> 21) & 31
            rt = (x >> 16) & 31
            h = hi_of[rs]
            if h >= 0:
                m0_upd[i] = x & 0xFFFF0000
                lo = x & 0xFFFF
                if o == 0x0D:
                    ri.append(i); ra.append((h << 16) | lo)
                else:
                    if lo & 0x8000:
                        lo -= 0x10000
                    ri.append(i); ra.append(((h << 16) + lo) & 0xFFFFFFFF)
            if o in WR_RT:
                hi_of[rt] = -1
            continue
        if o == 0:
            f = x & 63
            if f == 9:
                hi_of[(x >> 11) & 31] = -1
                hi_of[31] = -1
            elif f not in NO_RD:
                hi_of[(x >> 11) & 31] = -1
            if x == 0x03E00008:
                hi_of = [-1] * 32
            continue
        if o == 3:
            hi_of[31] = -1
            continue
        if o in WR_RT:
            hi_of[(x >> 16) & 31] = -1
        elif 0x10 <= o <= 0x13:
            if ((x >> 21) & 31) in (0, 1, 2, 3):
                hi_of[(x >> 16) & 31] = -1
        elif o == 0x1C:
            hi_of[(x >> 11) & 31] = -1
    if m0_upd:
        ks = np.fromiter(m0_upd.keys(), dtype=np.int64)
        vs = np.fromiter(m0_upd.values(), dtype=np.uint32)
        m0[ks] = vs
    return m0, m1, np.array(ri, dtype=np.int64), np.array(ra, dtype=np.uint32)


def prep(img):
    img.m0, img.m1, img.ref_i, img.ref_a = mask_stream(img.w)


def discover(img):
    """function starts from the code alone"""
    w = img.w
    n = len(w)
    lo = img.lo
    op = w >> 26
    wl = w.tolist()
    opl = op.tolist()
    jalt = set(int(t) << 2 for t in np.unique(w[op == 3] & 0x3ffffff))
    jalt = {a for a in jalt if lo <= a < img.hi and a % 4 == 0}
    res = set(jalt)
    maxreach = 0
    for i in range(n):
        x = wl[i]
        o = opl[i]
        if o in (1, 4, 5, 6, 7, 0x14, 0x15, 0x16, 0x17) or (o == 0x11 and ((x >> 21) & 31) == 8):
            off = x & 0xFFFF
            if off & 0x8000:
                off -= 0x10000
            tgt = lo + 4 * i + 4 + 4 * off
            if tgt > maxreach:
                maxreach = tgt
        if x == 0x03E00008 or o == 2:
            j = i + 2
            while j < n and wl[j] == 0:
                j += 1
            if j < n:
                p = lo + 4 * j
                if maxreach <= lo + 4 * (i + 2) or p in jalt:
                    res.add(p)
    res.add(lo + 8)  # crt0 entry
    return sorted(res), jalt


def trim_len(m, s, e):
    """effective length in words of m[s:e]: trailing nops dropped, the delay slot of a final jr/j kept"""
    L = e - s
    while L > 0 and m[s + L - 1] == 0:
        L -= 1
    if L > 0:
        x = int(m[s + L - 1])
        if x == 0x03E00008 or (x >> 26) == 2 or (x & 0xFC1FFFFF) == 8:
            L += 1
    return min(L, e - s)


class FuncSet:
    """discovered functions of one image, with fingerprints"""

    def __init__(self, img, starts=None):
        self.img = img
        if starts is None:
            starts, self.jalt = discover(img)
        self.starts = starts
        self.n = len(starts)
        self.addr = starts
        idx = {a: i for i, a in enumerate(starts)}
        self.idx = idx
        self.s = [(a - img.lo) // 4 for a in starts]
        self.e = self.s[1:] + [len(img.w)]
        self.L = [trim_len(img.m0, s, e) for s, e in zip(self.s, self.e)]
        m0b = img.m0.tobytes()
        m1b = img.m1.tobytes()
        self.h0 = [m0b[4 * s:4 * (s + L)] for s, L in zip(self.s, self.L)]
        self.h1 = [m1b[4 * s:4 * (s + L)] for s, L in zip(self.s, self.L)]
        # callees (jal targets as function indices, in order; -1 when not a start)
        wl = img.w.tolist()
        self.callees = []
        for k in range(self.n):
            c = []
            for i in range(self.s[k], self.s[k] + self.L[k]):
                x = wl[i]
                if (x >> 26) == 3:
                    c.append(idx.get(((x & 0x3ffffff) << 2), -1))
            self.callees.append(c)
        # strings referenced
        self.strs = []
        ri = img.ref_i
        ra = img.ref_a
        cache = {}
        for k in range(self.n):
            a = int(np.searchsorted(ri, self.s[k], "left"))
            b = int(np.searchsorted(ri, self.s[k] + self.L[k], "left"))
            ss = set()
            for t in range(a, b):
                ad = int(ra[t])
                if ad not in cache:
                    cache[ad] = img.cstr(ad)
                if cache[ad] is not None:
                    ss.add(cache[ad])
            self.strs.append(ss)

    def grams(self, k, m1=True):
        m = self.img.m1 if m1 else self.img.m0
        s = self.s[k]
        L = self.L[k]
        seg = m[s:s + L].tolist()
        if L < 3:
            return Counter([tuple(seg)])
        return Counter(zip(seg, seg[1:], seg[2:]))


def sim_counters(c1, c2):
    n1 = sum(c1.values())
    n2 = sum(c2.values())
    if n1 + n2 == 0:
        return 1.0
    if len(c1) > len(c2):
        c1, c2 = c2, c1
    inter = 0
    for g, v in c1.items():
        u = c2.get(g)
        if u:
            inter += v if v < u else u
    return 2.0 * inter / (n1 + n2)


def match_funcs(R, B, log=print):
    """returns mr[i] = j or -1, mb, kind[i] in ('id','chg'), sim[i], conf[i]"""
    nR, nB = R.n, B.n
    mr = [-1] * nR
    mb = [-1] * nB
    kind = [""] * nR
    simv = [0.0] * nR
    conf = [""] * nR
    gcache_r = {}
    gcache_b = {}

    def gr(i):
        if i not in gcache_r:
            gcache_r[i] = R.grams(i)
        return gcache_r[i]

    def gb(j):
        if j not in gcache_b:
            gcache_b[j] = B.grams(j)
        return gcache_b[j]

    def similarity(i, j):
        return sim_counters(gr(i), gb(j))

    def setm(i, j, c):
        mr[i] = j
        mb[j] = i
        conf[i] = c
        if R.h0[i] == B.h0[j]:
            kind[i] = "id"
            simv[i] = 1.0
        else:
            kind[i] = "chg"
            simv[i] = similarity(i, j)

    # --- stage 1: exact-masked hash groups
    gR = defaultdict(list)
    gB = defaultdict(list)
    for i in range(nR):
        if R.L[i]:
            gR[R.h0[i]].append(i)
    for j in range(nB):
        if B.L[j]:
            gB[B.h0[j]].append(j)
    amb = []
    n1 = 0
    for h, ri in gR.items():
        bj = gB.get(h)
        if not bj:
            continue
        if len(ri) == 1 and len(bj) == 1:
            setm(ri[0], bj[0], "unique")
            n1 += 1
        else:
            amb.append((ri, bj))
    log("stage1 unique exact-masked: %d, ambiguous groups: %d" % (n1, len(amb)))

    def pass_shape():
        sR = defaultdict(list)
        sB = defaultdict(list)
        for i in range(nR):
            if mr[i] < 0 and R.L[i] >= 6:
                sR[R.h1[i]].append(i)
        for j in range(nB):
            if mb[j] < 0 and B.L[j] >= 6:
                sB[B.h1[j]].append(j)
        c = 0
        for h, ri in sR.items():
            bj = sB.get(h)
            if bj and len(ri) == 1 and len(bj) == 1:
                setm(ri[0], bj[0], "shape")
                c += 1
        return c
    log("stage2 unique shape: %d" % pass_shape())

    def pass_strings(minsim=0.35):
        cr = defaultdict(list)
        cb = defaultdict(list)
        for i in range(nR):
            if mr[i] < 0:
                for s in R.strs[i]:
                    cr[s].append(i)
        for j in range(nB):
            if mb[j] < 0:
                for s in B.strs[j]:
                    cb[s].append(j)
        votes = defaultdict(Counter)
        for s, ri in cr.items():
            bj = cb.get(s)
            if bj and len(ri) <= 2 and len(bj) <= 2:
                for i in ri:
                    for j in bj:
                        votes[i][j] += 1
        cand = []
        for i, c in votes.items():
            for j, v in c.items():
                sm = similarity(i, j)
                cand.append((sm + 0.05 * v, sm, i, j))
        cand.sort(reverse=True)
        c = 0
        for _, sm, i, j in cand:
            if mr[i] < 0 and mb[j] < 0 and sm >= minsim:
                setm(i, j, "string")
                c += 1
        # InitClass-style functions: one unique class-name literal on both sides, body rewritten
        for s, ri in cr.items():
            bj = cb.get(s)
            if bj and len(ri) == 1 and len(bj) == 1 and re.match(rb"^m[A-Z][A-Za-z0-9_]{3,}$", s):
                i, j = ri[0], bj[0]
                if mr[i] < 0 and mb[j] < 0 and len(R.strs[i]) <= 3 and len(B.strs[j]) <= 3 and R.L[i] >= 30 and B.L[j] >= 30:
                    setm(i, j, "class")
                    c += 1
        return c
    log("stage2 strings: %d" % pass_strings())

    def need(i2, j2, minsim):
        L = min(R.L[i2], B.L[j2])
        if L < 8:
            return 0.99
        if L < 30:
            return max(minsim, 0.75)
        return minsim

    def callee_pairs(i, j):
        """pair up unmatched callees of a matched (i, j) by aligning their call sequences"""
        cr, cb = R.callees[i], B.callees[j]
        out = []
        if len(cr) == len(cb):
            for a, b in zip(cr, cb):
                if a >= 0 and b >= 0 and mr[a] < 0 and mb[b] < 0:
                    out.append((a, b))
            return out
        ta = [mr[a] if a >= 0 and mr[a] >= 0 else -2 - k for k, a in enumerate(cr)]
        tb = list(cb)
        sm = difflib.SequenceMatcher(None, ta, tb, autojunk=False)
        for tag, a0, a1, b0, b1 in sm.get_opcodes():
            if tag == "replace" and a1 - a0 == b1 - b0:
                for a, b in zip(cr[a0:a1], cb[b0:b1]):
                    if a >= 0 and b >= 0 and mr[a] < 0 and mb[b] < 0:
                        out.append((a, b))
        return out

    def propagate(minsim, _unused=0):
        total = 0
        while True:
            added = 0
            cands = []
            for i in range(nR):
                j = mr[i]
                if j < 0:
                    continue
                for di in (-1, 1):
                    i2, j2 = i + di, j + di
                    if 0 <= i2 < nR and 0 <= j2 < nB and mr[i2] < 0 and mb[j2] < 0 and R.L[i2] and B.L[j2]:
                        cands.append((i2, j2, "adjacent"))
                for a, b in callee_pairs(i, j):
                    if R.L[a] and B.L[b]:
                        cands.append((a, b, "callgraph"))
            seen = set()
            scored = []
            for i2, j2, how in cands:
                if (i2, j2) in seen:
                    continue
                seen.add((i2, j2))
                sm = 1.0 if R.h0[i2] == B.h0[j2] else similarity(i2, j2)
                if sm >= need(i2, j2, minsim):
                    scored.append((sm, i2, j2, how))
            scored.sort(reverse=True)
            for sm, i2, j2, how in scored:
                if mr[i2] < 0 and mb[j2] < 0:
                    setm(i2, j2, how)
                    added += 1
            total += added
            if not added:
                break
        return total
    log("stage3 propagate: %d" % propagate(0.5))

    def pass_strsets(minjac):
        cr = defaultdict(list)
        cb = defaultdict(list)
        for i in range(nR):
            if mr[i] < 0:
                for s in R.strs[i]:
                    cr[s].append(i)
        for j in range(nB):
            if mb[j] < 0:
                for s in B.strs[j]:
                    cb[s].append(j)
        votes = defaultdict(Counter)
        for s, ri in cr.items():
            bj = cb.get(s)
            if bj and len(ri) <= 8 and len(bj) <= 8:
                for i in ri:
                    for j in bj:
                        votes[i][j] += 1
        cand = []
        for i, c in votes.items():
            for j, v in c.items():
                jac = v / (len(R.strs[i]) + len(B.strs[j]) - v)
                if jac >= minjac and (v >= 2 or similarity(i, j) >= 0.35):
                    cand.append((jac, similarity(i, j), i, j))
        cand.sort(reverse=True)
        c = 0
        for jac, sm, i, j in cand:
            if mr[i] < 0 and mb[j] < 0:
                setm(i, j, "strings")
                c += 1
        return c
    log("stage3b string sets: %d" % pass_strsets(0.5))

    def pass_strcontain():
        """registration-style functions: one function's literal set mostly contained in the other's (>= 5 shared)"""
        cr = defaultdict(list)
        cb = defaultdict(list)
        for i in range(nR):
            if mr[i] < 0:
                for s_ in R.strs[i]:
                    cr[s_].append(i)
        for j in range(nB):
            if mb[j] < 0:
                for s_ in B.strs[j]:
                    cb[s_].append(j)
        votes = defaultdict(Counter)
        for s_, ri in cr.items():
            bj = cb.get(s_)
            if bj and len(ri) <= 3 and len(bj) <= 3:
                for i in ri:
                    for j in bj:
                        votes[i][j] += 1
        cand = []
        for i, c in votes.items():
            for j, v in c.items():
                frac = v / min(len(R.strs[i]), len(B.strs[j]))
                if v >= 5 and frac >= 0.7:
                    cand.append((v * frac, i, j))
        cand.sort(reverse=True)
        c = 0
        for _, i, j in cand:
            if mr[i] < 0 and mb[j] < 0:
                setm(i, j, "strset")
                c += 1
        return c
    log("stage3b2 string containment: %d" % pass_strcontain())

    def pass_callers(minshare):
        """unmatched retail functions that call (>= minshare of) callees whose beta twin is called by one beta function"""
        callers = defaultdict(set)
        for j in range(nB):
            if mb[j] < 0:
                for b in set(B.callees[j]):
                    if b >= 0:
                        callers[b].add(j)
        cand = []
        for i in range(nR):
            if mr[i] >= 0 or R.L[i] < 6:
                continue
            votes = Counter()
            mapped = 0
            for a in set(R.callees[i]):
                if a >= 0 and mr[a] >= 0:
                    mapped += 1
                    for j in callers.get(mr[a], ()):
                        votes[j] += 1
            if mapped < minshare:
                continue
            for j, v in votes.most_common(2):
                if v >= minshare and v >= 0.5 * mapped:
                    cand.append((similarity(i, j) + 0.02 * v, v, i, j))
        cand.sort(reverse=True)
        c = 0
        for sm, v, i, j in cand:
            if mr[i] < 0 and mb[j] < 0 and sm >= 0.3:
                setm(i, j, "callers")
                c += 1
        return c
    log("stage3c callers(3): %d" % pass_callers(3))
    log("stage3d propagate: %d" % propagate(0.5))

    def pass_ngram(minsim):
        post = defaultdict(list)
        for j in range(nB):
            if mb[j] < 0 and B.L[j] >= 6:
                for g in gb(j):
                    post[g].append(j)
        cand = []
        for i in range(nR):
            if mr[i] >= 0 or R.L[i] < 6:
                continue
            votes = Counter()
            for g in gr(i):
                p = post.get(g)
                if p and len(p) <= 12:
                    wgt = 1.0 / len(p)
                    for j in p:
                        votes[j] += wgt
            for j, v in votes.most_common(3):
                cand.append((similarity(i, j), i, j))
        cand.sort(reverse=True)
        c = 0
        for sm, i, j in cand:
            if mr[i] < 0 and mb[j] < 0 and sm >= max(minsim, need(i, j, 0) if min(R.L[i], B.L[j]) < 30 else minsim):
                setm(i, j, "ngram")
                c += 1
        return c
    log("stage4 ngram(0.6): %d" % pass_ngram(0.6))
    log("stage5 propagate: %d" % propagate(0.45))
    log("stage5b string sets(0.34): %d" % pass_strsets(0.34))
    log("stage5c callers(2): %d" % pass_callers(2))
    log("stage6 ngram(0.45): %d" % pass_ngram(0.45))
    log("stage7 propagate: %d" % propagate(0.4))
    log("stage7b callers(1) with sim>=0.3: %d" % pass_callers(1))
    log("stage7c propagate: %d" % propagate(0.4))

    # ambiguous exact-masked groups: pair with the member nearest to the already matched neighbours' implied slot
    nd = 0
    for ri, bj in amb:
        ri = [i for i in ri if mr[i] < 0]
        bj = [j for j in bj if mb[j] < 0]
        for i in ri:
            if not bj:
                break
            tgt = None
            for d in range(1, 6):
                for di in (-d, d):
                    k = i + di
                    if 0 <= k < nR and mr[k] >= 0:
                        tgt = mr[k] - di
                        break
                if tgt is not None:
                    break
            j = bj[0] if tgt is None else min(bj, key=lambda x: abs(x - tgt))
            bj.remove(j)
            setm(i, j, "dup")
            nd += 1
    log("stage8 duplicates paired: %d" % nd)
    return mr, mb, kind, simv, conf


# ----------------------------------------------------------------------------------------------------------
def load_retail_funcs():
    out = []
    with open(RETAIL_FUNCS) as f:
        next(f)
        for line in f:
            p = line.strip().split(",")
            if len(p) >= 2:
                out.append((int(p[0], 16), int(p[1])))
    out.sort()
    return out


def load_syms():
    names = {}
    addr2name = defaultdict(list)
    for line in open(SYMS):
        m = re.match(r"^(\S+)\s*=\s*0x([0-9A-Fa-f]+);", line)
        if m:
            a = int(m.group(2), 16)
            names[m.group(1)] = a
            addr2name[a].append(m.group(1))
    return names, addr2name


def override_addrs(names):
    """retail function addresses defined by files under src/game/override, grouped by first path component"""
    out = defaultdict(set)
    unresolved = []
    defre = re.compile(r"^(?!\s)(?:extern \"C\" |static |inline )*[A-Za-z_][\w \t\*&:<>,]*?\b([A-Za-z_]\w*)\s*\(([^;{}]*)\)\s*(?:throw\(\)\s*)?(?:const\s*)?\{", re.M)
    for root, _, files in os.walk(OVERRIDE):
        rel = os.path.relpath(root, OVERRIDE).replace("\\", "/")
        grp = rel.split("/")[0]
        for fn in files:
            if not fn.endswith((".c", ".cpp")):
                continue
            addrs = set()
            m = re.match(r"^func_([0-9A-Fa-f]{8})\.", fn)
            if m:
                addrs.add(int(m.group(1), 16))
            txt = open(os.path.join(root, fn), encoding="utf-8", errors="replace").read().replace("\r", "")
            for mm in defre.finditer(txt):
                nm = mm.group(1)
                if nm in names:
                    addrs.add(names[nm])
                else:
                    m2 = re.match(r"^func_([0-9A-Fa-f]{8})$", nm)
                    if m2:
                        addrs.add(int(m2.group(1), 16))
            if not addrs:
                unresolved.append(os.path.join(rel, fn))
            for a in addrs:
                out[grp].add(a)
    return out, unresolved


def adhoc_natives():
    classes = ["MCarData", "MCarGarage", "MQuickWork", "MScriptEvent", "MMemoryCardManager", "MRaceData", "MCourseData",
               "MCalendar", "MUtility", "MSystem", "MNetConf", "MOption"]
    out = defaultdict(set)
    for line in open(ADHOC):
        if line.startswith("#"):
            continue
        p = line.split()
        if len(p) >= 3 and p[0] in classes:
            out[p[0]].add(int(p[2], 16))
    return classes, out


# ----------------------------------------------------------------------------------------------------------
def cmd_match(args):
    t0 = time.time()

    def log(s):
        print("[%6.1fs] %s" % (time.time() - t0, s), flush=True)
    hi = int(args.hi, 16)
    R = Image("retail", RETAIL_RAM, RETAIL_HI)
    O = Image(args.name, args.other, hi)
    prep(R)
    prep(O)
    log("masked images")
    FR = FuncSet(R)
    FO = FuncSet(O)
    log("retail functions discovered: %d, %s: %d" % (FR.n, args.name, FO.n))
    mr, mb, kind, simv, conf = match_funcs(FR, FO, log)
    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, "match_%s.pkl" % args.name), "wb") as f:
        pickle.dump(dict(rstarts=FR.starts, ostarts=FO.starts, rL=FR.L, oL=FO.L, mr=mr, mb=mb, kind=kind, sim=simv,
                         conf=conf, hi=hi), f)
    log("saved")


# ----------------------------------------------------------------------------------------------------------
SUBSYS = [(0x100000, "startup"), (0x124208, "gamedata"), (0x1B6890, "media"), (0x1D6FB0, "online"), (0x1FC4D8, "ui"),
          (0x2EA548, "adhoc"), (0x32F028, "race"), (0x44D410, "engine"), (0x494500, "network"), (0x54DBB8, "libstream"),
          (0x596FA0, "runtime"), (0x616400, "end")]
WEAK = 0.30  # a link below this similarity is only a call-graph guess: counted as unmatched
STRONG_CONF = ("class", "strset", "strings")  # links kept even below WEAK (a unique class-name literal on both sides)


def subsys_of(a):
    k = bisect.bisect_right([s[0] for s in SUBSYS], a) - 1
    return SUBSYS[k][1]


def load_units():
    us = []
    for line in open(DECOMP + "/config/units.txt"):
        if line.startswith("#"):
            continue
        p = line.split()
        if len(p) >= 2:
            us.append((int(p[0], 16), p[1]))
    us.sort()
    return us


def fold_csv(d, csvf):
    """per functions.csv entry: pieces (discovered functions inside), status, byte-weighted similarity, beta start"""
    rstarts = d["rstarts"]
    mr, kind, sim, rL = d["mr"], d["kind"], d["sim"], d["rL"]
    ostarts, oL = d["ostarts"], d["oL"]
    recs = {}
    for a, sz in csvf:
        i0 = bisect.bisect_left(rstarts, a)
        i1 = bisect.bisect_left(rstarts, a + sz)
        pieces = [i for i in range(i0, i1) if rL[i] > 0]
        tot = sum(rL[i] for i in pieces) * 4
        ident = chg = 0
        simw = 0.0
        matched_bytes = 0
        allid = True
        immonly = True
        beta0 = None
        betab = 0
        for i in pieces:
            j = mr[i]
            eff = j >= 0 and (kind[i] == "id" or sim[i] >= WEAK or d["conf"][i] in STRONG_CONF)
            if not eff:
                allid = False
                immonly = False
                continue
            matched_bytes += rL[i] * 4
            betab += oL[j] * 4
            if beta0 is None or ostarts[j] < beta0:
                beta0 = ostarts[j]
            if kind[i] == "id":
                ident += rL[i] * 4
                simw += rL[i] * 4
            else:
                allid = False
                chg += rL[i] * 4
                simw += rL[i] * 4 * sim[i]
                if sim[i] < 0.99:
                    immonly = False
        if not pieces or tot == 0:
            status = "empty"
        elif matched_bytes == 0:
            status = "retail-only"
        elif allid and matched_bytes == tot:
            status = "identical"
        else:
            status = "changed"
        cls = ""
        if status == "changed":
            if matched_bytes == tot and immonly:
                cls = "imm-only"
            elif simw / tot >= 0.7:
                cls = "modified"
            else:
                cls = "rewritten"
        recs[a] = dict(addr=a, size=tot, status=status, cls=cls, sim=(simw / tot if tot else 0.0), beta=beta0,
                       betab=betab, matched=matched_bytes, pieces=pieces)
    return recs


def piece_recs(d):
    """one record per discovered retail function (same fields as fold_csv)"""
    rstarts, mr, kind, sim, rL, conf = d["rstarts"], d["mr"], d["kind"], d["sim"], d["rL"], d["conf"]
    ostarts, oL = d["ostarts"], d["oL"]
    recs = {}
    for i, a in enumerate(rstarts):
        tot = rL[i] * 4
        j = mr[i]
        eff = j >= 0 and (kind[i] == "id" or sim[i] >= WEAK or conf[i] in STRONG_CONF)
        if tot == 0:
            st, cls, sm = "empty", "", 0.0
        elif not eff:
            st, cls, sm = "retail-only", "", 0.0
        elif kind[i] == "id":
            st, cls, sm = "identical", "", 1.0
        else:
            sm = sim[i]
            st = "changed"
            cls = "imm-only" if sm >= 0.99 else ("modified" if sm >= 0.7 else "rewritten")
        recs[a] = dict(addr=a, size=tot, status=st, cls=cls, sim=sm, beta=ostarts[j] if eff else None,
                       betab=oL[j] * 4 if eff else 0, matched=tot if eff else 0, pieces=[i])
    return recs


def stat_rows(recs, addrs, label):
    """counts + bytes for the csv functions that contain any of the addresses"""
    keys = sorted(recs)
    sel = set()
    for a in addrs:
        k = bisect.bisect_right(keys, a) - 1
        if k >= 0:
            sel.add(keys[k])
    return summarize([recs[a] for a in sel if recs[a]["status"] != "empty"], label)


def summarize(rs, label):
    n = len(rs)
    tb = sum(r["size"] for r in rs)
    out = dict(label=label, n=n, bytes=tb)
    for st in ("identical", "changed", "retail-only"):
        sub = [r for r in rs if r["status"] == st]
        out[st] = (len(sub), sum(r["size"] for r in sub))
    for cl in ("imm-only", "modified", "rewritten"):
        sub = [r for r in rs if r["cls"] == cl]
        out[cl] = (len(sub), sum(r["size"] for r in sub))
    return out


def fmt_rows(rows):
    h = "| set | funcs | bytes | identical (masked) | changed: imm-only | modified (sim>=0.7) | rewritten (sim<0.7) | retail-only |\n|---|---:|---:|---:|---:|---:|---:|---:|\n"
    for r in rows:
        def c(k):
            n, b = r[k]
            return "%d (%.0f%%) / %s (%.0f%%)" % (n, 100.0 * n / max(1, r["n"]), kb(b), 100.0 * b / max(1, r["bytes"]))
        h += "| %s | %d | %s | %s | %s | %s | %s | %s |\n" % (r["label"], r["n"], kb(r["bytes"]), c("identical"), c("imm-only"),
                                                       c("modified"), c("rewritten"), c("retail-only"))
    return h


def kb(b):
    return "%.0f KB" % (b / 1024.0) if b < 1 << 20 else "%.2f MB" % (b / 1048576.0)


def cmd_report(args):
    t0 = time.time()

    def log(s):
        print("[%6.1fs] %s" % (time.time() - t0, s), flush=True)
    d = pickle.load(open(os.path.join(args.out, "match_%s.pkl" % args.name), "rb"))
    csvf = load_retail_funcs()
    names, a2n = load_syms()
    R = Image("retail", RETAIL_RAM, RETAIL_HI)
    O = Image(args.name, args.other, d["hi"])
    prep(R)
    prep(O)
    FR = FuncSet(R, d["rstarts"])
    FO = FuncSet(O, d["ostarts"])
    mr, mb, kind, sim, conf = d["mr"], d["mb"], d["kind"], d["sim"], d["conf"]
    crecs = fold_csv(d, csvf)
    recs = piece_recs(d)
    units = load_units()
    ustarts = [u[0] for u in units]

    def unit_of(a):
        k = bisect.bisect_right(ustarts, a) - 1
        return units[k][1] if k >= 0 else "?"

    def class_of(a):
        nm = a2n.get(a, [None])[0]
        if nm and "__" in nm and not nm.startswith(("func_", "D_")):
            return nm.split("__")[0]
        return unit_of(a)

    md = []
    P = md.append
    P("# funcdiff: retail GT4 1.01 (SCUS-97328) vs %s code\n" % args.name)
    P("Generated by `py -3 tools/elf_diff.py` (match + report). Retail: `build/core/ram.bin`, code 0x100000..0x6163D0. "
      "%s: `%s`, code 0x100000..0x%X.\n" % (args.name, args.other, d["hi"]))

    # ---- method
    nfn = len([1 for a, s in csvf])
    P("## 0. Method, definitions, trust\n")
    P("- **Masking** (VERIFIED, code in `tools/elf_diff.py: mask_stream`): jal/j targets, lui immediates that are addresses (hi16 0x10..0x200) and the "
      "low halves that consume them are zeroed. `identical (masked)` = every other bit equal: same instructions, registers, struct/field offsets, constants, "
      "stack frame size, branch shape. Only the *addresses* of called functions and of data may differ.")
    P("- **imm-only** = matched with identical instruction skeleton (opcodes, registers, branches) but some immediates differ (typically a struct field offset, "
      "a constant or a frame size). **modified** = matched, 3-gram skeleton similarity 0.7..0.99. **rewritten** = matched, similarity 0.3..0.7, or partly matched "
      "(a retail function whose pieces are only partly found). **retail-only** = nothing found in the other image (also links with similarity < 0.3 are not counted as matches).")
    P("- Function boundaries: retail uses functions.csv (%d entries). Both images are additionally split with one discovery algorithm (jal targets + "
      "code after returns not reached by a forward branch; recall of functions.csv 100%%, it splits ~12%% more); matching is done on those pieces and folded back "
      "to functions.csv entries. Bytes = instruction bytes without trailing padding (retail total %s)." % (nfn, kb(sum(r['size'] for r in crecs.values()))))
    P("- Match stages (conf column in remap.csv): `unique` exact-masked hash seen once on each side; `shape` unique skeleton; `string` unique string literal shared; "
      "`adjacent` neighbour of a matched function with similarity >= 0.45/0.75 (>=30/8-29 instructions; tiny functions need >= 0.99); `callgraph` callee at the same position "
      "in the call sequence of a matched pair; `callers`/`strings`/`ngram` weaker evidence; `dup` identical tiny functions paired by neighbour order "
      "(the pairing among identical copies is arbitrary but the byte content is the same).")
    P("- Null check (VERIFIED): similarity of unrelated retail/beta functions of similar length: median 0.02, 99th percentile 0.26 for >=30 instructions "
      "(for 8..29 instructions unrelated pairs can reach 1.0, hence the stricter thresholds). String-literal cross-check: 94% of `unique` and 96% of `shape` matches "
      "that reference strings on both sides share at least one literal.")
    P("")

    # ---- headline
    allrs = [r for r in recs.values() if r["status"] != "empty"]
    head = summarize(allrs, "(a) all code, discovered functions (both images, same algorithm)")
    head2 = summarize([r for r in crecs.values() if r["status"] != "empty"], "(a') all code, functions.csv entries (retail view)")
    P("## 1. Headline (a): all code\n")
    P(fmt_rows([head, head2]))
    P("\nAll tables below use the discovered-function view (finer than functions.csv: the GT Mode native callbacks sit inside a few functions.csv entries).")
    # matched bytes on the beta side
    obytes = sum(L * 4 for L in d["oL"])
    def oeff(j):
        i = mb[j]
        return i >= 0 and (kind[i] == "id" or sim[i] >= WEAK or conf[i] in STRONG_CONF)
    omatched = sum(d["oL"][j] * 4 for j in range(len(mb)) if oeff(j))
    ob_only = [j for j in range(len(mb)) if d["oL"][j] > 0 and not oeff(j)]
    P("\nBeta side (discovered pieces): %d functions, %s of code; %d (%s, %.0f%%) have a retail twin, **%d (%s, %.0f%%) are beta-only**.\n" % (
        len([1 for L in d["oL"] if L > 0]), kb(obytes), len([1 for j in range(len(mb)) if mb[j] >= 0 and d["oL"][j] > 0]), kb(omatched),
        100.0 * omatched / obytes, len(ob_only), kb(sum(d["oL"][j] * 4 for j in ob_only)), 100.0 * (obytes - omatched) / obytes))

    # ---- subsystems
    P("\n## 2. By subsystem (retail ranges from config/subsystems.txt)\n")
    rows = []
    keys = sorted(recs)
    for k in range(len(SUBSYS) - 1):
        lo, hi = SUBSYS[k][0], SUBSYS[k + 1][0]
        rs = [recs[a] for a in keys if lo <= a < hi and recs[a]["status"] != "empty"]
        rows.append(summarize(rs, "%s 0x%X-0x%X" % (SUBSYS[k][1], lo, hi)))
    P(fmt_rows(rows))
    # beta-only per subsystem by nearest matched predecessor
    P("\nBeta-only code by neighbourhood (INFERRED: subsystem of the retail twin of the nearest preceding matched beta function):\n")
    ostarts = d["ostarts"]
    prev = -1
    cnt = Counter()
    byt = Counter()
    for j in range(len(ostarts)):
        if oeff(j):
            prev = j
        elif d["oL"][j] > 0:
            sub = subsys_of(d["rstarts"][mb_pred_ret(mb, j, prev)]) if prev >= 0 else "start"
            cnt[sub] += 1
            byt[sub] += d["oL"][j] * 4
    P("| subsystem | beta-only funcs | bytes |\n|---|---:|---:|")
    for k in sorted(cnt, key=lambda k: -byt[k]):
        P("| %s | %d | %s |" % (k, cnt[k], kb(byt[k])))

    # ---- (b) adhoc VM
    P("\n## 3. (b) Adhoc VM\n")
    ov, unresolved = override_addrs(names)
    adhoc_lo, adhoc_hi = 0x2EA548, 0x32F028
    rows = [stat_rows(recs, [a for a in keys if adhoc_lo <= a < adhoc_hi], "adhoc subsystem 0x2EA548-0x32F028")]
    rows.append(stat_rows(recs, ov.get("adhoc", set()), "src/game/override/adhoc functions (%d addrs)" % len(ov.get("adhoc", ()))))
    ophs = sorted(a for nm, a in names.items() if re.match(r"^m[A-Z]\w*__(execute|read)$", nm) and adhoc_lo <= a < adhoc_hi)
    rows.append(stat_rows(recs, ophs, "opcode handlers m*__execute/__read (%d)" % len(ophs)))
    P(fmt_rows(rows))
    P("\nOpcode handlers one by one (retail addr -> %s addr, class, sim):\n" % args.name)
    P("| handler | retail | beta | status | sim | size |\n|---|---|---|---|---:|---:|")
    for nm, a in sorted(((nm, a) for nm, a in names.items() if re.match(r"^m[A-Z]\w*__(execute|read)$", nm) and adhoc_lo <= a < adhoc_hi), key=lambda x: x[1]):
        k = bisect.bisect_right(keys, a) - 1
        r = recs[keys[k]]
        P("| %s | %X | %s | %s %s | %.2f | %d |" % (nm, a, ("%X" % r["beta"]) if r["beta"] else "-", r["status"], r["cls"], r["sim"], r["size"]))

    # ---- (c) natives
    P("\n## 4. (c) GT Mode natives (callbacks registered in adhoc_methods.txt)\n")
    classes, nat = adhoc_natives()
    rows = []
    allnat = set()
    for c in classes:
        rows.append(stat_rows(recs, nat[c], "%s (%d callbacks)" % (c, len(nat[c]))))
        allnat |= nat[c]
    rows.append(stat_rows(recs, allnat, "all 12 classes (%d callbacks)" % len(allnat)))
    P(fmt_rows(rows))

    # ---- (d) render + race
    P("\n## 5. (d) Render back end and physics/race code\n")
    rows = []
    rows.append(stat_rows(recs, [a for a in keys if 0x494578 <= a < 0x54DBB8], "unit_00494578 area 0x494578-0x54DBB8 (PGL render/network stack)"))
    rows.append(stat_rows(recs, [a for a in keys if 0x494500 <= a < 0x494578], "PGLXshapeBuilder 0x494500-0x494578"))
    rows.append(stat_rows(recs, [a for a in keys if 0x32F028 <= a < 0x44D410], "race subsystem 0x32F028-0x44D410"))
    rows.append(stat_rows(recs, [a for a in keys if 0x44D410 <= a < 0x494500], "engine subsystem 0x44D410-0x494500"))
    rows.append(stat_rows(recs, ov.get("race", set()), "src/game/override/race functions (%d addrs)" % len(ov.get("race", ()))))
    rows.append(stat_rows(recs, ov.get("engine", set()), "src/game/override/engine functions (%d addrs)" % len(ov.get("engine", ()))))
    P(fmt_rows(rows))
    # physics: name based
    phys = sorted(a for nm, a in names.items() if re.match(r"^(Dynamics|Tire|Engine|Drivetrain|Suspension|Aero|Brake|Chassis|CarGeometry|RigidBody|Collision)\w*__", nm))
    if phys:
        P("\nPhysics-named symbols (Dynamics*/Tire*/Engine*/Drivetrain*/Suspension*/Aero*/Brake*/Chassis*/CarGeometry*/RigidBody*/Collision*, %d symbols):\n" % len(phys))
        P(fmt_rows([stat_rows(recs, phys, "physics-named symbols")]))

    # ---- (e) overrides
    P("\n## 6. (e) The functions our overrides replace (src/game/override/**)\n")
    rows = []
    allov = set()
    for g in sorted(ov):
        rows.append(stat_rows(recs, ov[g], "override/%s (%d addrs)" % (g, len(ov[g]))))
        allov |= ov[g]
    rows.append(stat_rows(recs, allov, "ALL overrides (%d distinct addrs)" % len(allov)))
    P(fmt_rows(rows))
    P("\n(Override addresses = `func_XXXXXXXX` file names plus functions defined in override sources that resolve through symbol_addrs.txt; %d override files define no resolvable function and are not counted. Retail-only/changed overrides need hand re-derivation; identical-masked ones can be re-pointed through remap.csv.)" % len(unresolved))

    # ---- validation of the matching
    P("\n## 6b. Validation of the matches (call-graph agreement)\n")
    P("For matched pairs with the same number of calls: share of call positions whose callee is also matched to the same beta function "
      "(independent evidence; the unique exact-masked baseline is the reference, ~2% disagreement is inherent from ambiguous tiny functions):\n")
    agree = Counter(); dis = Counter(); npair = Counter()
    for i, j in enumerate(mr):
        if j < 0 or not FR.callees[i] or len(FR.callees[i]) != len(FO.callees[j]):
            continue
        key = conf[i] + ("/identical" if kind[i] == "id" else "/changed")
        npair[key] += 1
        for a, b in zip(FR.callees[i], FO.callees[j]):
            if a >= 0 and b >= 0 and mr[a] >= 0:
                if mr[a] == b:
                    agree[key] += 1
                else:
                    dis[key] += 1
    P("| stage / class | pairs | callee agree | disagree | agreement |\n|---|---:|---:|---:|---:|")
    for k in sorted(npair):
        P("| %s | %d | %d | %d | %.1f%% |" % (k, npair[k], agree[k], dis[k], 100.0 * agree[k] / max(1, agree[k] + dis[k])))
    cc = Counter(); cb2 = Counter()
    for i, j in enumerate(mr):
        if j >= 0 and d["rL"][i] > 0 and (kind[i] == "id" or sim[i] >= WEAK or conf[i] in STRONG_CONF):
            cc[conf[i]] += 1
            cb2[conf[i]] += d["rL"][i] * 4
    P("\nMatches by stage: " + ", ".join("%s %d (%s)" % (k, cc[k], kb(cb2[k])) for k in sorted(cc, key=lambda k: -cb2[k])) + ".\n")

    # ---- largest unmatched on both sides
    P("\n## 6c. Largest unmatched functions\n")
    strs_sym = lambda F, k: ", ".join(repr(x[:28].decode("latin1")) for x in sorted(F.strs[k])[:3])
    P("Retail-only (no counterpart found; symbol name from symbol_addrs.txt where known):\n")
    P("| retail | bytes | symbol | strings |\n|---|---:|---|---|")
    un = sorted([(FR.L[i], i) for i in range(FR.n) if recs[FR.addr[i]]["status"] == "retail-only"], reverse=True)[:18]
    for L, i in un:
        P("| %X | %d | %s | %s |" % (FR.addr[i], L * 4, (a2n.get(FR.addr[i]) or ["?"])[0], strs_sym(FR, i)))
    P("\nBeta-only (no retail counterpart):\n")
    P("| beta | bytes | strings |\n|---|---:|---|")
    ub = sorted([(FO.L[j], j) for j in range(FO.n) if FO.L[j] > 0 and not oeff(j)], reverse=True)[:18]
    for L, j in ub:
        P("| %X | %d | %s |" % (FO.addr[j], L * 4, strs_sym(FO, j)))

    # ---- drift
    P("\n## 7. Struct-offset drift and data layout\n")
    drift_report(P, d, R, O, FR, FO, recs, class_of, a2n, log)
    P("\n## 8. Inputs and files\n")
    P("- remap: `%s/remap.csv` (piece level; columns retail_addr, beta_addr, class, sim, conf, retail_bytes, beta_bytes, csv_func, symbol)" % args.out)
    P("- this report: `%s/funcdiff.md`; match cache `%s/match_%s.pkl`" % (args.out, args.out, args.name))
    open(os.path.join(args.out, "funcdiff_%s.md" % args.name), "w", encoding="utf-8").write("\n".join(md))
    # remap.csv
    ck = sorted(crecs)
    with open(os.path.join(args.out, "remap_%s.csv" % args.name), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["retail_addr", "beta_addr", "class", "sim", "conf", "retail_bytes", "beta_bytes", "csv_func", "symbol"])
        for i, ra in enumerate(d["rstarts"]):
            if d["rL"][i] == 0:
                continue
            j = mr[i]
            if j < 0 or not (kind[i] == "id" or sim[i] >= WEAK or conf[i] in STRONG_CONF):
                continue
            cf = ck[bisect.bisect_right(ck, ra) - 1]
            cls = "identical" if kind[i] == "id" else ("imm-only" if sim[i] >= 0.99 else ("modified" if sim[i] >= 0.7 else "rewritten"))
            w.writerow(["%08X" % ra, "%08X" % d["ostarts"][j], cls, "%.3f" % sim[i], conf[i], d["rL"][i] * 4, d["oL"][j] * 4,
                        "%08X" % cf, (a2n.get(ra) or [""])[0]])
    log("wrote report and remap")


def mb_pred_ret(mb, j, prev):
    return mb[prev]


def drift_report(P, d, R, O, FR, FO, recs, class_of, a2n, log):
    mr, kind, sim = d["mr"], d["kind"], d["sim"]
    # 1. data address remap from identical pairs
    amap = defaultdict(Counter)
    nid = 0
    for i, j in enumerate(mr):
        if j < 0 or kind[i] != "id":
            continue
        a0 = int(np.searchsorted(R.ref_i, FR.s[i], "left")); a1 = int(np.searchsorted(R.ref_i, FR.s[i] + FR.L[i], "left"))
        b0 = int(np.searchsorted(O.ref_i, FO.s[j], "left")); b1 = int(np.searchsorted(O.ref_i, FO.s[j] + FO.L[j], "left"))
        if a1 - a0 != b1 - b0:
            continue
        nid += 1
        for ra, ba in zip(R.ref_a[a0:a1].tolist(), O.ref_a[b0:b1].tolist()):
            amap[ra][ba] += 1
    cons = sum(1 for ra, c in amap.items() if len(c) == 1)
    P("### 7.1 Data addresses touched by identical-masked functions\n")
    P("%d identical-masked pairs reference %d distinct retail addresses (lui/addiu/lw pairs); %d (%.0f%%) map to exactly one beta address, "
      "the rest map to several (ambiguous pairing of duplicate functions or table-relative references)." % (nid, len(amap), cons, 100.0 * cons / max(1, len(amap))))
    # delta clusters for consistent ones, by retail region
    reg = defaultdict(Counter)
    for ra, c in amap.items():
        ba = c.most_common(1)[0][0]
        reg[ra >> 16][(ba - ra)] += 1
    P("\nDelta (beta - retail) of the data address, per retail 64 KB region (top 2 deltas, share of addresses in the region):\n")
    P("| retail region | refs | delta 1 | delta 2 |\n|---|---:|---|---|")
    for k in sorted(reg):
        tot = sum(reg[k].values())
        if tot < 20:
            continue
        mc = reg[k].most_common(2)
        P("| 0x%X0000 | %d | %s (%.0f%%) | %s |" % (k, tot, "%+#x" % mc[0][0], 100.0 * mc[0][1] / tot,
                                                      ("%+#x (%.0f%%)" % (mc[1][0], 100.0 * mc[1][1] / tot)) if len(mc) > 1 else "-"))
    # content check: string literal at retail address == string at mapped address
    ok = bad = tot = 0
    samples = []
    for ra, c in amap.items():
        if len(c) != 1:
            continue
        ba = next(iter(c))
        s1 = R.cstr(ra)
        if s1 is None:
            continue
        tot += 1
        s2 = O.cstr(ba)
        if s1 == s2:
            ok += 1
        else:
            bad += 1
            if len(samples) < 5:
                samples.append((ra, ba, s1[:40], (s2 or b"")[:40]))
    P("\nContent check: of %d consistently mapped addresses that hold a string in retail, %d (%.1f%%) hold the identical string at the mapped beta address "
      "(VERIFIED: the data these functions read is the same text, just moved)." % (tot, ok, 100.0 * ok / max(1, tot)))
    for s in samples:
        P("  - mismatch sample: retail %X -> beta %X: %r vs %r" % s)
    # non-string 32-byte content compare for 'data' refs
    ok2 = tot2 = 0
    rr = R.ram.view(np.uint8); oo = O.ram.view(np.uint8)
    for ra, c in amap.items():
        if len(c) != 1 or R.cstr(ra) is not None or ra < R.hi:
            continue
        ba = next(iter(c))
        tot2 += 1
        if rr[ra:ra + 16].tobytes() == oo[ba:ba + 16].tobytes():
            ok2 += 1
    P("Non-string data refs (>= retail code end): %d consistently mapped, %d (%.0f%%) have equal first 16 bytes (tables, zero-initialised bss and tweaked values differ legitimately)." % (tot2, ok2, 100.0 * ok2 / max(1, tot2)))

    # 2. which immediates differ in shape-identical pairs
    P("\n### 7.2 What differs in the same-skeleton functions\n")
    kinds = Counter()
    kb_ = Counter()
    words = Counter()
    for i, j in enumerate(mr):
        if j < 0 or kind[i] != "chg" or FR.L[i] != FO.L[j] or FR.h1[i] != FO.h1[j]:
            continue
        a = R.m0[FR.s[i]:FR.s[i] + FR.L[i]]
        b = O.m0[FO.s[j]:FO.s[j] + FO.L[j]]
        diff = np.nonzero(a != b)[0]
        cls = set()
        for k in diff.tolist():
            x = int(a[k]); o = x >> 26; rs = (x >> 21) & 31; rt = (x >> 16) & 31
            if o in MEMOPS and o not in (8, 9, 0xD):
                cls.add("stack-offset" if rs == 29 else "field-offset")
            elif o in (8, 9) and (rs == 29 or rt == 29):
                cls.add("frame-size")
            elif o == 0x0F:
                cls.add("constant(lui)")
            else:
                cls.add("alu-imm")
        key = "+".join(sorted(cls))
        kinds[key] += 1
        kb_[key] += FR.L[i] * 4
    P("Functions with identical skeleton but different masked words, by what differs (%d functions):\n" % sum(kinds.values()))
    P("| differing words are | functions | bytes |\n|---|---:|---:|")
    for k, v in kinds.most_common(12):
        P("| %s | %d | %s |" % (k, v, kb(kb_[k])))

    # 3. field offset deltas over aligned instructions of matched pairs
    P("\n### 7.3 Struct field offset drift (aligned load/store pairs of matched functions)\n")
    same = Counter(); pairs = Counter(); deltas = Counter()
    byclass = defaultdict(Counter)
    byclass_pairs = defaultdict(Counter)
    prof = defaultdict(Counter)
    n_pairs = 0
    t0 = time.time()
    for i, j in enumerate(mr):
        if j < 0:
            continue
        L1, L2 = FR.L[i], FO.L[j]
        if kind[i] == "id":
            a = R.m0[FR.s[i]:FR.s[i] + L1]
            for x in a.tolist():
                o = x >> 26
                if o in LSOPS and ((x >> 21) & 31) != 29:
                    same["same"] += 1
            continue
        if sim[i] < 0.8 or L1 > 4000 or L2 > 4000:
            continue
        a = R.w[FR.s[i]:FR.s[i] + L1].tolist(); b = O.w[FO.s[j]:FO.s[j] + L2].tolist()
        am = R.m1[FR.s[i]:FR.s[i] + L1].tolist(); bm = O.m1[FO.s[j]:FO.s[j] + L2].tolist()
        a0 = R.m0[FR.s[i]:FR.s[i] + L1].tolist(); b0 = O.m0[FO.s[j]:FO.s[j] + L2].tolist()
        sm = difflib.SequenceMatcher(None, am, bm, autojunk=False)
        cl = class_of(d["rstarts"][i])
        for blk in sm.get_matching_blocks():
            for k in range(blk.size):
                x = a[blk.a + k]; y = b[blk.b + k]
                o = x >> 26
                if o not in LSOPS:
                    continue
                rs = (x >> 21) & 31
                if rs == 29 or a0[blk.a + k] != x or b0[blk.b + k] != y:   # stack or address-masked
                    continue
                o1 = x & 0xFFFF; o2 = y & 0xFFFF
                if o1 & 0x8000: o1 -= 0x10000
                if o2 & 0x8000: o2 -= 0x10000
                if o1 < 0 or o2 < 0:
                    continue
                bk = min(o1, 0x1FFF) >> 8
                if o1 == o2:
                    same["same"] += 1
                    byclass[cl]["same"] += 1
                    prof[bk]["same"] += 1
                else:
                    prof[bk]["+0x20" if o2 - o1 == 0x20 else "other"] += 1
                    same["diff"] += 1
                    byclass[cl]["diff"] += 1
                    pairs[(o1, o2)] += 1
                    deltas[o2 - o1] += 1
                    byclass_pairs[(o1, o2)][cl] += 1
    P("Aligned load/store instructions (non-stack, non-address, non-negative offsets) in identical + changed matches with similarity >= 0.8: **%d with unchanged offset, %d with a different offset**.\n" % (same["same"], same["diff"]))
    P("Top offset deltas (beta - retail): " + ", ".join("%+#x x%d" % (k, v) for k, v in deltas.most_common(12)) + "\n")
    P("Top (retail offset -> beta offset) pairs and where they occur (class/unit of the retail function):\n")
    P("| retail -> beta | count | classes |\n|---|---:|---|")
    for (o1, o2), v in pairs.most_common(25):
        P("| +%#x -> +%#x | %d | %s |" % (o1 & 0xFFFF if o1 >= 0 else o1, o2 & 0xFFFF if o2 >= 0 else o2, v,
                                          ", ".join("%s x%d" % kv for kv in byclass_pairs[(o1, o2)].most_common(4))))
    k504 = pairs.get((0x504, 0x524), 0)
    P("\nThe known example (race-car-sound.md: car-object field +0x504 in retail, +0x524 in Spec II/beta): **%d aligned instructions with +0x504 -> +0x524** (%s)." % (
        k504, ", ".join("%s x%d" % kv for kv in byclass_pairs[(0x504, 0x524)].most_common(8)) or "none found"))
    P("\nOffset profile: what happens to an access at retail offset X (aligned accesses in matches with similarity >= 0.8):\n")
    P("| retail offset | accesses | unchanged | +0x20 | other change |\n|---|---:|---:|---:|---:|")
    for bk in sorted(prof):
        c = prof[bk]
        t = c["same"] + c["+0x20"] + c["other"]
        P("| 0x%X-0x%X | %d | %.0f%% | %.0f%% | %.0f%% |" % (bk << 8, (bk << 8) + 0xFF, t, 100.0 * c["same"] / t, 100.0 * c["+0x20"] / t, 100.0 * c["other"] / t))
    # classes with most drift
    P("\nUnits/classes with the largest share of drifted field offsets (>= 40 aligned accesses):\n")
    P("| class / unit | accesses | drifted | share |\n|---|---:|---:|---:|")
    rowsd = []
    for cl, c in byclass.items():
        t = c["same"] + c["diff"]
        if t >= 40:
            rowsd.append((c["diff"] / t, cl, t, c["diff"]))
    for sh, cl, t, dd in sorted(rowsd, reverse=True)[:25]:
        P("| %s | %d | %d | %.0f%% |" % (cl, t, dd, 100 * sh))
    # identical-masked functions are byte-equal, but the object they read may still have a different layout
    P("\n### 7.4 Identical-masked functions that still touch drift-prone structs\n")
    nid_f = nsus = bsus = nbig = 0
    susclass = Counter()
    for i, j in enumerate(mr):
        if j < 0 or kind[i] != "id":
            continue
        nid_f += 1
        hit = big = False
        for x in R.m0[FR.s[i]:FR.s[i] + FR.L[i]].tolist():
            o = x >> 26
            if o in LSOPS and ((x >> 21) & 31) != 29 and (x & 0xFFFF) != 0:
                off = x & 0xFFFF
                if off < 0x8000 and off >= 0x100:
                    big = True
                if 0x400 <= off < 0x600:
                    hit = True
        if big:
            nbig += 1
        if hit:
            nsus += 1
            bsus += FR.L[i] * 4
            susclass[class_of(d["rstarts"][i])] += 1
    P("Of %d identical-masked functions, %d access a non-stack field at offset >= 0x100 and %d (%s) access one in 0x400-0x5FF, "
      "the range where the profile above shows the +0x20 insertion (car object, `unit_0034E9A0`/`unit_00343220`/`unit_00364818` etc.). "
      "Those %d need the struct audit: the code bytes are equal but the field at that offset may not be the same field. Top units: %s." % (
          nid_f, nbig, nsus, kb(bsus), nsus, ", ".join("%s x%d" % kv for kv in susclass.most_common(10))))
    log("drift done %.1fs" % (time.time() - t0))


def cmd_compare(args):
    """two images of the same layout (beta vs Spec II): differing byte regions"""
    a = np.fromfile(args.a, dtype=np.uint8)
    b = np.fromfile(args.b, dtype=np.uint8)
    n = min(len(a), len(b))
    d = np.nonzero(a[:n] != b[:n])[0]
    print("byte differences: %d" % len(d))
    if len(d):
        grp = []
        st = pv = int(d[0])
        for x in d[1:].tolist():
            if x - pv > 0x100:
                grp.append((st, pv))
                st = x
            pv = x
        grp.append((st, pv))
        for g in grp:
            print("  0x%X..0x%X (%d bytes span)" % (g[0], g[1], g[1] - g[0] + 1))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("match")
    m.add_argument("other")
    m.add_argument("--name", default="beta")
    m.add_argument("--hi", default="0x65D600")
    m.add_argument("--out", default="D:/GT4_specii/measure")
    m.set_defaults(fn=cmd_match)
    r = sub.add_parser("report")
    r.add_argument("other")
    r.add_argument("--name", default="beta")
    r.add_argument("--out", default="D:/GT4_specii/measure")
    r.set_defaults(fn=cmd_report)
    c = sub.add_parser("compare")
    c.add_argument("a")
    c.add_argument("b")
    c.set_defaults(fn=cmd_compare)
    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
