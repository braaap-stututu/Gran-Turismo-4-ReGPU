"""How smooth an uncapped race is: reads GT4_FRAMELOG's csv (src/host/presenter.cpp).
  py -3 tools/framelog.py frames.csv [...] [--from s] [--to s] [--dump s]
Shown = when the GPU finished a picture (vsync off: on screen from then). Judder = how far the race's time
moved between two pictures against how far the clock did: what the eye sees as choppiness.
--dump s: the pictures of 0.1 s from there, line by line."""
import sys, csv, math
def q(v, p): v = sorted(v); return v[min(len(v) - 1, int(p * len(v)))] if v else 0
args = sys.argv[1:]; opt = {'--from': 0.0, '--to': 1e9, '--dump': None}
for k in list(opt):
    if k in args: i = args.index(k); opt[k] = float(args[i + 1]); del args[i:i + 2]
print('%-26s %6s %7s %7s %7s %7s %7s %6s %6s | %7s %7s | %6s %6s %6s' % ('', 'fps', 'med', 'p95', 'p99', 'p99.9', 'max', '>2xmed', 'sd', 'judder', 'jud p99', 'gpu', 'ee', 'lag'))
for f in args:
    r = [{k: float(v) for k, v in x.items() if v} for x in csv.DictReader(open(f))]
    r = [x for x in r if len(x) == 13]
    if r and r[0]['gpuend'] > 1e6: # (Spec II's clock is the PC's: count from the first picture)
        z = r[0]['gpuend']
        for x in r:
            for k in ('start', 'end', 'world', 'closed', 'taken', 'present', 'gpustart', 'gpuend'): x[k] -= z
    r = [x for x in r if opt['--from'] * 1000 <= x['gpuend'] < opt['--to'] * 1000]
    dt, dw = [], []
    for a, b in zip(r, r[1:]):
        g, w = b['gpuend'] - a['gpuend'], b['world'] - a['world']
        if g < 200: dt.append(g); dw.append(w - g)
    if not dt: print(f, 'nothing'); continue
    m = sum(dt) / len(dt); med = q(dt, .5)
    print('%-26s %6.0f %7.2f %7.2f %7.2f %7.2f %7.1f %5.1f%% %6.2f | %7.2f %7.2f | %6.2f %6.2f %6.1f' % (f.replace('\\', '/').split('/')[-2][:26] if '/' in f.replace('\\', '/') else f, 1000 / m, med, q(dt, .95), q(dt, .99), q(dt, .999), max(dt),
        100 * sum(g > 2 * med for g in dt) / len(dt), math.sqrt(sum((g - m) ** 2 for g in dt) / len(dt)), math.sqrt(sum(x * x for x in dw) / len(dw)), q([abs(x) for x in dw], .99),
        q([x['gpuend'] - x['gpustart'] for x in r], .5), q([x['end'] - x['start'] for x in r if not x['first']], .5), q([x['gpuend'] - x['world'] for x in r], .5)))
    if opt['--dump']:
        p = None
        print('    n 1st mrg prims   start  ee   world close taken present gpu0  gpuend | gap  moved')
        for x in r:
            if opt['--dump'] * 1000 <= x['start'] < opt['--dump'] * 1000 + 100:
                o = opt['--dump'] * 1000
                print('%6d %d %d %6d %6.1f %5.1f %6.1f %6.1f %6.1f %6.1f %6.1f %6.1f | %5.1f %5.1f' % (x['n'], x['first'], x['merged'], x['prims'], x['start'] - o, x['end'] - x['start'], x['world'] - o, x['closed'] - o, x['taken'] - o, x['present'] - o, x['gpustart'] - o, x['gpuend'] - o, x['gpuend'] - p['gpuend'] if p else 0, x['world'] - p['world'] if p else 0))
            p = x
