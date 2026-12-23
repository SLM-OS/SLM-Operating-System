# ctx.py <ip> <outfile> <runs> [fixed]: kernel status, then N runs of bench context 1 1000
import sys, re, time
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as pr
ip, out, n = sys.argv[1], sys.argv[2], int(sys.argv[3])
for i in range(60):
    try: s = pr.Shell(ip); break
    except OSError: time.sleep(1)
with open(out, 'w') as f:
    def c(cmd, t=60):
        o = s.cmd(cmd, t); f.write(f'=== {cmd} {time.time():.2f}\n{o}\n'); return o
    print(c('kernel status').splitlines()[1]); c('cpu')
    if 'fixed' in sys.argv: print(c('clocks fixed'))
    c('clocks'); v = []
    for _ in range(n): v.append(int(re.search(r'Mean:\s+(\d+) ns', c('bench context 1 1000'))[1]))
    c('clocks')
print(v, 'mean', sum(v)/len(v))
