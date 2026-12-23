# fixcheck.py <ip> <outfile>: six GPU prompts from low clocks, then watch the EMC fall and count failed restores
import sys, time, re
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as pr
s = pr.Shell(sys.argv[1]); f = open(sys.argv[2], 'w')
def c(cmd, t=60):
    o = s.cmd(cmd, t); f.write(f'=== {cmd} {time.time():.2f}\n{o}\n'); f.flush(); return o
for i in range(6):
    c('slm reset 0'); o = c(f'@prompt:{pr.P1}:128', 60); m = pr.STATS.search(o); print(m and m.group(0)[:90], flush=True); time.sleep(2.2)
t0 = time.time(); print(c('clocks')); 
c('slm reset 0'); c(f'@prompt:{pr.P1}:128', 60); t0 = time.time()
while time.time() - t0 < 6:
    o = c('clocks'); print(f'{time.time()-t0:.1f}s', ' | '.join(l.strip() for l in o.splitlines() if re.search(r'emc |EMC|mode|clocks l|fail', l))[:330], flush=True); time.sleep(0.7)
print(c('clocks'))
