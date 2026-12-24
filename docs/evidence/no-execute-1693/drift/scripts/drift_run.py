#!/usr/bin/env python3
"""Does the decode get slower from request 7 on? One boot. usage: drift_run.py <ip> <log>   (model uploaded before)

Same prelude, prompt and pauses as board4.py. `poke` without arguments prints one usage line on the serial console
only: it closes each request in the console capture, so slow-reply lines are assigned to requests, not guessed."""
import os, re, sys, time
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
def look(tag):
    """memory (free pages; free blocks by order on the console), temperature, throttle word, clock"""
    m = cmd('mem'); cmd('mem buddy'); t = cmd('thermal')
    say(f'STATE {tag}: ' + ' | '.join(x.strip() for x in re.findall(r'(?:Used|Free): .*', m)
        + re.findall(r'(?:temperature|ARM clock|Throttling): .*', t)))
n, launched, texts = 0, False, set()
def launch():
    global launched
    if launched:
        cmd('slm close 0')
    out = cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu'); launched = True
    if 'session=0' not in out:
        sys.exit(f'launch: {out[-300:]}')
def request(phase):
    global n
    n += 1
    cmd('slm reset 0')
    out = cmd(f'@prompt:{p.P1}:256', 600); t = time.time()
    m = p.STATS.search(out)
    if not m or m[4] != '256':
        sys.exit(f'request {n}: {out[-300:]}')
    texts.add(out.split('[slm] ttft')[0])
    cmd('poke')                                  # marker on the console
    say(f'REQ {n} {phase} ttft={m[1]} decode={int(m[3]) - int(m[1])} end={t:.2f}')
time.sleep(5)
for c in ('kernel status', 'cpu', 'clocks', 'thermal'):
    cmd(c)
for c in ('bench context 1 1000', 'bench ipc same 1000', 'bench ipc cross 1000'):
    for i in range(10):
        cmd(c)
    cmd('clocks')
look('start'); cmd('poke')
launch()
for i in range(25):
    request('main')
    if i in (6, 24):
        look(f'after {i + 1}')
launch()                                         # new session: new buffers and KV cache, same connection
for i in range(2): request('relaunch')
sh.close(); time.sleep(2); sh = p.Shell(ip)      # new shell task and TCP connection
for i in range(2): request('reconnect')
time.sleep(60)                                   # no load
look('after 60 s idle')
for i in range(2): request('idle')
look('end'); cmd('tasks'); cmd('slm list')
for a in range(0x8000000, 0xE0000000, 0x8000000):   # where the weights lie (GGUF magic: 46554747)
    if '46554747' in cmd(f'peek {a:x} 1').lower():
        say(f'WEIGHTS at 0x{a:x}')
say(f'texts {len(texts)}')
sh.s.sendall(b'shutdown\r\n'); time.sleep(5)
say('done')
