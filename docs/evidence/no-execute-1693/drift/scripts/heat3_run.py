#!/usr/bin/env python3
"""Third heat test, one boot. usage: heat3_run.py <ip> <log>   (model uploaded before)
Every timed request runs with `slm stats 0 --profile on`; its per-class times are read after it. `watch` requests are not
timed: a second session reads `thermal` four times while they decode (measured core clock and temperature under load)."""
import re, sys, threading, time, statistics as st
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as p
ip, path = sys.argv[1:3]
L = open(path, 'a')
def say(t):
    print(t, flush=True); L.write(t.replace(ip, '<board>') + '\n'); L.flush()
sh, sh2 = p.Shell(ip), p.Shell(ip)
def cmd(c, limit=300, s=None):
    out = (s or sh).cmd(c, limit)
    L.write(f'>>> {p.iso(time.time())} {c}\n{out}\n'.replace(ip, '<board>')); L.flush()
    return out
def therm(s=None):
    t = cmd('thermal', s=s); w = re.search(r'Throttling: *(0x[0-9a-f]+)', t)[1]
    if w != '0x0': say(f'REPORT throttle word {w}')
    return re.search(r'temperature: *([0-9.]+)', t)[1], re.search(r'set, ([0-9.]+) MHz measured', t)[1]
n, t0, base, texts = 0, time.time(), [], set()
CLS = ('rmsnorm', 'matmul-attn', 'rope', 'gqa', 'matmul-mlp', 'lm_head')
def request(phase):
    """timed; returns True if slow"""
    global n
    n += 1; a = therm()[0]; cmd('slm reset 0'); out = cmd(f'@prompt:{p.P1}:256', 600); m = p.STATS.search(out)
    if not m or m[4] != '256': sys.exit(f'request {n}: {out[-300:]}')
    texts.add(out.split('[slm] ttft')[0]); prof = cmd('slm stats 0 --profile on')
    raw = d = int(m[3]) - int(m[1])
    while base and d > min(base) + 90: d -= 101
    if len(base) < 3: base.append(d)
    c = {k: re.search(rf'^\s*{k} .*?([0-9.]+) ms\s*$', prof, re.M) for k in CLS}
    b = st.median(base); cmd('poke')
    say(f'REQ {n} {phase} t={time.time() - t0:.0f} before={a} after={therm()[0]} decode={d} raw={raw} over={d - b:+.0f} '
        + ' '.join(f'{k}={v[1] if v else "?"}' for k, v in c.items()))
    return d - b > 10
def watch(phase):
    cmd('slm reset 0'); got = []
    th = threading.Thread(target=lambda: sh.cmd(f'@prompt:{p.P1}:256', 600)); th.start(); time.sleep(1.5)
    for _ in range(4): got.append(therm(sh2)); time.sleep(0.3)
    th.join(); say(f'WATCH {phase} t={time.time() - t0:.0f} (C, MHz measured) {got}')
time.sleep(5); cmd('kernel status'); cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu'); cmd('slm stats 0 --profile on')
for i in range(3): request('cold')
watch('fast')
run = 0
for i in range(20):
    run = run + 1 if request('warming') else 0
    if run == 4: break
say(f'slow in a row {run}')
watch('slow'); request('slow')
for i in range(15): request('long')
time.sleep(60); request('idle60')
time.sleep(180); request('idle180'); request('idle180'); watch('fast again')
say(f'texts {len(texts)}'); say(cmd('slm stats 0 --profile'))
sh2.close(); sh.s.sendall(b'shutdown\r\n'); time.sleep(5); say('done')
