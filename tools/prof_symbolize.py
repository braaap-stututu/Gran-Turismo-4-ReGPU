import re, sys, bisect, collections
# GT4_PROF=<game seconds> samples every thread's EIP (src/main.cpp ProfDump, cumulative dumps every
# 10 s). This turns two dumps into per-function totals:
#   py -3 tools/prof_symbolize.py port_arc4/gt4.log build/Release/gt4pc.map T0 T1 [THREAD_ID]
# T0/T1: game seconds (the first dump at or after each); THREAD_ID from the "prof: thread N used"
# lines (the busiest are the GS thread and the DMA/VIF/VU1 thread; the EE game thread is lighter).
log, mp, t0, t1 = sys.argv[1], sys.argv[2], float(sys.argv[3]), float(sys.argv[4])
syms = []
for line in open(mp, errors='replace'):
    m = re.match(r'\s+[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+[0-9a-f]{8}([0-9a-f]{8})\s', line)
    if m:
        syms.append((int(m.group(2), 16), m.group(1)))
syms.sort()
addrs = [a for a, _ in syms]
# the dumps are cumulative: the window is the first dump at/after t1 minus the first at/after t0
dumps = []
for line in open(log, errors='replace'):
    h = re.match(r'\[\s*([\d.]+)\] prof: \d+ samples', line)
    if h:
        dumps.append((float(h.group(1)), collections.Counter()))
        continue
    m = re.match(r'\[\s*([\d.]+)\] prof:\s+(\d+) (w )?\s*([0-9A-F]{8})(?: t(\d+))?$', line.rstrip())
    if m and dumps:
        dumps[-1][1][(int(m.group(4), 16), m.group(5), m.group(3))] += int(m.group(2))
pick = lambda t: next(d for tt, d in dumps if tt >= t)
if not dumps or dumps[-1][0] < t1:
    sys.exit('no prof dump at or after %g s in %s (run with GT4_PROF set)' % (t1, log))
win = pick(t1) - pick(t0)
tot = collections.Counter(); n = 0
for (a, tid, w), c in win.items():
    if len(sys.argv) > 5 and tid != sys.argv[5]:
        continue
    i = bisect.bisect_right(addrs, a) - 1
    tot[('waiting in ' if w else '') + (syms[i][1] if i >= 0 else '?')] += c; n += c
for s, c in tot.most_common(40):
    print('%6d %5.1f%% %s' % (c, 100.0 * c / n, s))
