#!/usr/bin/env python3
"""#1693 decode, one boot on pi-5-2. usage: board.py <ip> <log>
Upload SmolLM2 (paced), launch as D1, one request discarded, five timed (p1, 256 out), bench context x6."""
import os, statistics, sys, time
S = os.path.expanduser(os.environ.get('SCRATCH', '.'))
REPO = os.environ.setdefault('REPO', '.')     # a checkout of this repository
sys.path.insert(0, f'{REPO}/docs/evidence/d1-power/tools')
import power_run as p
ip, path = sys.argv[1:3]
L = open(path, 'a')


def say(t):
    t = t.replace(ip, '<board>')
    print(t[-600:], flush=True); L.write(t + '\n'); L.flush()


def cmd(c, limit=300):
    out = sh.cmd(c, limit)
    L.write(f'>>> {p.iso(time.time())} {c}\n{out}\n'.replace(ip, '<board>')); L.flush()
    return out


src = open(f'{REPO}/docs/evidence/cpu-clock-1544/tools/pi_decode.py').read().rsplit('\nmain()', 1)[0]
ns = {'__file__': f'{REPO}/docs/evidence/cpu-clock-1544/tools/pi_decode.py', '__name__': 'pi_decode'}
exec(compile(src, 'pi_decode', 'exec'), ns)
ns['wait_shell'](ip); time.sleep(2); t = time.time()
ns['upload'](ip); say(f'uploaded in {time.time() - t:.0f} s')
sh = p.Shell(ip)
for c in ('kernel status', 'cpu', 'mem', 'thermal'):
    cmd(c)
cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu')
rates, ttft, texts = [], [], []
for i in range(6):
    cmd('slm reset 0')
    out = cmd(f'@prompt:{p.P1}:256', 600)
    m = p.STATS.search(out)
    if i:
        rates.append(float(m[2])); ttft.append(int(m[1]))
    texts.append(out.split('[slm] ttft')[0])
th = cmd('thermal')
bc = [cmd('bench context 1 1000') for _ in range(6)]
import hashlib
say(f'DECODE tok/s {rates} mean {statistics.mean(rates):.3f} ttft {ttft} texts {len(set(texts))} '
    f'sha {hashlib.sha256(texts[0].encode()).hexdigest()[:12]}')
say(th); say(bc[0]); say('DONE')
