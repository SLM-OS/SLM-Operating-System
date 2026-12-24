#!/usr/bin/env python3
"""Is the slower decode heat? One boot. usage: heat_run.py <ip> <log>   (model uploaded before)
A: requests until 5 in a row are slow. B: idle in steps of 60 s, one request after each, at most 12 steps, until fast
twice. C: requests until slow again. `slow` = more than 10 ms above the median of the first 5, slow replies taken off."""
import re, sys, time, statistics as st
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
n, t0, dec, texts = 0, time.time(), [], set()
def request(phase):
    global n
    n += 1; a = temp()
    cmd('slm reset 0'); out = cmd(f'@prompt:{p.P1}:256', 600); m = p.STATS.search(out)
    if not m or m[4] != '256':
        sys.exit(f'request {n}: {out[-300:]}')
    texts.add(out.split('[slm] ttft')[0]); d = int(m[3]) - int(m[1])
    while dec and d > min(dec) + 90: d -= 101      # slow mailbox reply; the first request can carry one, see the log
    dec.append(d); b = st.median(dec[:5]); cmd('poke')
    say(f'REQ {n} {phase} t={time.time() - t0:.0f} before={a} after={temp()} decode={d} raw={int(m[3]) - int(m[1])} over={d - b:+.0f}')
    return len(dec) >= 5 and d - b > 10
time.sleep(5); cmd('kernel status'); cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu')
run = 0
while run < 5 and n < 25: run = run + 1 if request('A') else 0
say(f'A ends: slow in a row {run}')
fast = 0
for i in range(12):
    time.sleep(60); fast = 0 if request('B') else fast + 1
    if fast == 2: break
say(f'B ends: fast in a row {fast}')
run = 0
for i in range(15):
    run = run + 1 if request('C') else 0
    if run == 3: break
say(f'C ends: slow in a row {run}; texts {len(texts)}')
sh.s.sendall(b'shutdown\r\n'); time.sleep(5); say('done')
