# idlebench.py <ip> <out> <runs>: bench context, ipc cross, irq in fixed mode; raw output saved
import sys, time
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as pr
s = pr.Shell(sys.argv[1]); f = open(sys.argv[2], 'w'); end = time.time() + 75
def c(x, show=False):
    o = s.cmd(x, 30); f.write(f'=== {time.time():.2f} {x}\n{o}\n'); f.flush()
    if show: print(o, flush=True)
c('kernel status', True); c('clocks fixed'); c('clocks')
for i in range(int(sys.argv[3])):
    for b in ('bench context 1 1000', 'bench ipc cross', 'bench irq'):
        if time.time() < end: c(b, i == 0)
c('clocks auto'); print('done')
