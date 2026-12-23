# ctx_cold.py <ip> <outfile> <rounds>: bench context right after eviction-decide (cold caches), then again at once (warm); auto and fixed alternate
import sys, re, time
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as pr
s = pr.Shell(sys.argv[1]); f = open(sys.argv[2], 'w')
def c(cmd, t=60):
    o = s.cmd(cmd, t); f.write(f'=== {cmd} {time.time():.2f}\n{o}\n'); f.flush(); return o
def ctx():
    o = c('bench context 1 1000'); return tuple(int(re.search(p, o)[1]) for p in (r'Mean:\s+(\d+)', r'p95:\s+(\d+)', r'Max:\s+(\d+)'))
r = {}
for i in range(int(sys.argv[3])):
    for m in (('auto', 'fixed') if i % 2 == 0 else ('fixed', 'auto')):
        c('clocks ' + m); time.sleep(1.6)
        c('bench eviction-decide --cands 16 --iters 200')
        for tag in ('first', 'again', 'third'): r.setdefault((m, tag), []).append(ctx())
        c('clocks')
c('clocks auto')
for k, v in r.items(): print(k, 'mean/p95/max ns', v, 'avg of means %.1f' % (sum(x[0] for x in v) / len(v)))
