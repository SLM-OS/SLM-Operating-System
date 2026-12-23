"""pi_check.py <ip> <out.txt> <sha>: Pi 5: bench context x6, then the CPU clock before, during and after a CPU prompt and after `slm stop` (#39)"""
import os, re, sys, time
H = os.path.abspath('docs/evidence/cpu-clock-1544/tools')
g = {'__file__': f'{H}/pi_decode.py', '__name__': 'pi_decode'}
exec(compile(open(f'{H}/pi_decode.py').read().rsplit('\nmain()', 1)[0], 'pi_decode.py', 'exec'), g)
p, ip, f, sha = g['p'], sys.argv[1], open(sys.argv[2], 'w'), sys.argv[3]
g['wait_shell'](ip); time.sleep(3); b = p.Shell(ip); T = time.time()
def c(cmd, t=60, sh=None):
    o = (sh or b).cmd(cmd, t); f.write(f'=== {cmd} {time.time():.2f}\n{o}\n'); f.flush(); return o
print('sha ok' if sha in c('kernel status') else 'WRONG SHA', '| governor tasks', len(re.findall(r'\bcpu_boost\b', c('tasks'))))
print('context', [int(re.search(r'Mean:\s+(\d+) ns', c('bench context 1 1000'))[1]) for _ in range(6)])
def clk(tag):
    o = c('thermal'); print(f'  {tag:22s}', ' | '.join(l.strip() for l in o.splitlines() if re.search(r'MHz|boost|raised|throttl', l))[:330])
clk('idle'); t = time.time(); g['upload'](ip); print(f'uploaded in {time.time()-t:.0f} s'); c('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu'); clk('launched')
def start():
    a = p.Shell(ip); a.cmd('slm reset 0'); a.s.sendall(p.slmos_shell.expand(f'@prompt:{p.P1}:256')[0].encode() + b'\r\n'); time.sleep(2); return a
a = start(); clk('during a prompt'); c('slm stop 0'); time.sleep(1.5); clk('1.5 s after stop'); a.s.close()
for i in range(2):
    c('slm reset 0'); m = p.STATS.search(c(f'@prompt:{p.P1}:128', 120)); print('  prompt', m and m.group(0)[:70])
clk('right after a prompt'); time.sleep(1.5); clk('1.5 s later'); print(f'done in {time.time()-T:.0f} s')
