#!/usr/bin/env python3
"""Second heat test, one boot. usage: heat2_run.py <ip> <log>   (model uploaded, no request made before)
1 cold: copy bench and first-level-cache bench, 5 each. 2 warm WITHOUT the model: work-stealing load on the CPUs until
the chip reads 47 C twice, at most 15 loads of 20 s. 3 three requests, both benches, one request. 4 idle 120 s, both
benches, three requests. Base for "slow": 3687 ms (the four O boots of this run: 3688 3687 3686 3687), more than 10 above."""
import re, sys, time
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as p
ip, path = sys.argv[1:3]
L = open(path, 'a')
def say(t):
    print(t, flush=True); L.write(t.replace(ip, '<board>') + '\n'); L.flush()
sh = p.Shell(ip)
def cmd(c, limit=300):
    out = sh.cmd(c, limit)
    L.write(f'>>> {p.iso(time.time())} {c}\n{out}\n'.replace(ip, '<board>')); L.flush()
    return out
def temp():
    t = cmd('thermal'); w = re.search(r'Throttling: *(0x[0-9a-f]+)', t)[1]
    if w != '0x0':
        say(f'REPORT throttle word {w}')
    return float(re.search(r'temperature: *([0-9.]+)', t)[1])
n, t0, texts = 0, time.time(), set()
def request(phase):
    global n
    n += 1; a = temp()
    cmd('slm reset 0'); out = cmd(f'@prompt:{p.P1}:256', 600); m = p.STATS.search(out)
    if not m or m[4] != '256':
        sys.exit(f'request {n}: {out[-300:]}')
    texts.add(out.split('[slm] ttft')[0]); raw = d = int(m[3]) - int(m[1])
    while d > 3687 + 90: d -= 101
    cmd('poke'); say(f'REQ {n} {phase} t={time.time() - t0:.0f} before={a} after={temp()} decode={d} raw={raw} over={d - 3687:+d}')
def benches(phase):
    a = temp()
    copy = [' '.join(x.strip() for x in cmd('bench eviction-decide --iters 200').splitlines() if re.search(r'fill|copy', x, re.I)) for _ in range(5)]
    l1 = [' '.join(x.strip() for x in cmd('bench shared 4096 20000').splitlines() if 'MiB/s' in x) for _ in range(5)]
    say(f'BENCH {phase} t={time.time() - t0:.0f} before={a} after={temp()}')
    for x in copy + l1: say('   ' + x[:200])
time.sleep(5); cmd('kernel status'); cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu')
benches('cold')
hot = 0
for i in range(15):
    out = cmd('bench stealing --sustain 20000 --depth 32 --work 64', 60); t = temp()
    say(f'WARM {i + 1} t={time.time() - t0:.0f} {t}' + ('' if i else ' | ' + ' '.join(out.split())[:200]))
    hot = hot + 1 if t >= 47 else 0
    if hot == 2: break
say(f'warm ends: readings from 47 C on in a row {hot}')
for i in range(3): request('warmed')
benches('hot'); request('hot')
time.sleep(120); benches('cooled')
for i in range(3): request('cooled')
say(f'texts {len(texts)}')
sh.s.sendall(b'shutdown\r\n'); time.sleep(5); say('done')
