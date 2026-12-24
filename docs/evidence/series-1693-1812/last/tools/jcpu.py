#!/usr/bin/env python3
"""Jetson, Llama on the CPU path at 1, 2, 4 and 6 threads (LAST-BOOTS.md). Llama is loaded as handle 0, clocks are fixed.
usage: jcpu.py <ip> <outdir> [beside]     `beside`: also `run hello` from a second session during a prompt at 4 and 6 threads"""
import os; ROOT = os.path.abspath(__file__).split('/docs/evidence/')[0]
import os, re, sys, threading, time
sys.path.insert(0, ROOT + '/docs/evidence/d1-power/tools')
import power_run as p
P = ROOT + '/scripts/bench/prompts/llama32/p1.txt'
ip, out = sys.argv[1:3]; os.makedirs(out, exist_ok=True); L = open(f'{out}/cpu.log', 'a'); lock = threading.Lock()
a, b = p.Shell(ip), p.Shell(ip)
def w(t):
    with lock: L.write(t.replace(ip, '<board>') + '\n'); L.flush()
def say(t): print(t, flush=True); w(t)
def cmd(c, limit=300, sh=None):
    o = (sh or a).cmd(c, limit); w(f'>>> {p.iso(time.time())} {c}\n{o}'); return o
def state(k):
    o = cmd('slm threads'); say(f'POOL {k} ' + ' | '.join(' '.join(x.split()) for x in o.splitlines() if ' : ' in x or 'lost CPUs' in x))
def ask(k, i, tag):
    cmd('slm reset 0'); t = re.search(r'cpu=([\d.]+)', cmd('thermal'))[1]; o = cmd(f'@prompt:{P}:64', 300); m = p.STATS.search(o)
    if not m or m[4] != '64': sys.exit(f'{tag} {k} {i}: {o[-300:]}')
    open(f'{out}/{tag}-{k}-{i}.txt', 'w').write(o.split('[slm] ttft')[0])
    say(f'{tag} threads={k} n={i} temp={t} ttft={m[1]} decode={m[2]}')
def launch(k):
    o = cmd(f'slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu --threads {k}'); m = re.search(r'\[slm\] session=0 .*', o)
    if not m or 'backend=CPU(--gpu cpu)' not in m[0] or f'threads={k} ' not in m[0]: sys.exit('launch: ' + o)
    say('LAUNCH ' + m[0].strip())
def alive(tag):
    x = []
    for i in range(2):
        o = cmd('cpu'); d = o.split('IdleLoops')[1]; x.append([int(v) for v in re.findall(r'^\s+\d\s+(\d+)\s+\d+\s+\d+\s+\d+\s*$', d.split('timer_handler')[0], re.M)])
        on = len(re.findall(r'^\s+\d\s+online ', o, re.M)); time.sleep(2 if i == 0 else 0)
    o = cmd('bench smp', 60)
    say(f'ALIVE {tag} online={on} ticks={[n - m for m, n in zip(*x)]} smp_done={o.count("COMPLETED")}')
if 'smol' in cmd('slm list').lower(): sys.exit('wrong model')
say(cmd('clocks').strip()); alive('before')
for k in (1, 2, 4, 6):
    launch(k); ask(k, 0, 'warm'); cmd('slm threads reset')
    for i in (1, 2, 3): ask(k, i, 'req')
    state(k); cmd('slm close 0')
if 'beside' in sys.argv:
    for k in (4, 6):
        launch(k); cmd('slm threads reset'); done = threading.Event(); n = [0, 0]
        def hello():
            time.sleep(2)
            while not done.is_set():
                n[0] += 1; n[1] += "Starting 'hello' in user mode" in cmd('run hello', 30, b); time.sleep(0.2)
        t = threading.Thread(target=hello); t.start(); ask(k, 1, 'beside'); done.set(); t.join()
        say(f'HELLO threads={k} commands={n[0]} started={n[1]}'); state(f'{k}b'); cmd('slm close 0')
alive('after'); say(cmd('clocks').strip()); say(cmd('thermal').strip()); cmd('poke'); say('done')
