#!/usr/bin/env python3
"""Runs with 1 to 4 threads on a Pi 5 with the 27 W supply (#1170).

usage: threads_run.py <ip> <name> <texts.json> <step>...

Steps, all in one boot and one telnet session, SmolLM2 loaded once from the card:
  1 2 3 4        that many threads: prompt p1 for 256 tokens, one request that is not
                 counted (a second telnet session measures the response times during it), then three timed ones; `thermal` after every request
  heat[:SEC]     back-to-back prompts with 4 threads for SEC (600) seconds
  idle[:SEC]     nothing sent for SEC (80) seconds
  eK[:SEC]       back-to-back prompts with K threads for SEC (80) seconds, for the energy;
                 `thermal` only before and after

Start it before the power-on: it waits for the telnet port. It stops at once on a
throttle word other than 0x0, a failed load or launch, or a text that is not the
reference. The session's close is the last line the serial capture waits for. Writes
<name>-telnet.txt and <name>.json to the current directory, a summary to stdout.
Run with REPO set to the repository."""
import json
import os
import re
import statistics
import subprocess
import sys
import threading
import time

REPO = os.environ['REPO']
sys.path.insert(0, f'{REPO}/docs/evidence/d1-power/tools')
import power_run as p  # noqa: E402

ip, name, ref_path = sys.argv[1:4]
steps = sys.argv[4:]
OPTS = '--ctx 4096 --sampler greedy --seed 1 --gpu cpu'
out = open(f'{name}-telnet.txt', 'w')
rec = {'boot': name, 'steps': steps, 'requests': [], 'thermal': [], 'windows': [], 'probes': []}
ref = json.load(open(ref_path))


def save():
    json.dump(rec, open(f'{name}.json', 'w'), indent=1)


def stop(why):
    print('STOP:', why, flush=True)
    rec['stopped'] = why
    save()
    sys.exit(1)


def run(c, limit=60):
    t0 = time.time()
    try:
        text = sh.cmd(c, limit)
    except (SystemExit, OSError) as e:
        out.write(f'##### {p.iso(t0)} {c.replace(REPO + "/", "")}\nNO ANSWER: {e}\n')
        out.flush()
        stop(f'no answer to {c[:60]}: {e}')
    out.write(f'##### {p.iso(t0)} {c.replace(REPO + "/", "")}\n{text}\n'.replace(ip, '<board>'))
    out.flush()
    return text


def thermal(when):
    text = run('thermal')
    t = re.search(r'SoC temperature: ([\d.]+)', text)
    clock = re.search(r'ARM clock:\s+(.*)', text)
    w = re.search(r'Throttling:\s+(.*)', text)
    word = w[1].strip() if w else 'no word'
    rec['thermal'].append([p.iso(time.time()), when, t and float(t[1]), clock and clock[1].strip(), word])
    if word.split()[0] != '0x0':
        print(text, flush=True)
        stop(f'throttle word {word} {when}')
    return t and float(t[1])


def request(threads, n, counted, step):
    run('slm reset 0')
    t0 = time.time()
    text = run(f'@prompt:{p.P1}:256')
    t1 = time.time()
    m = p.STATS.search(text)
    if not m:
        stop('no stats line: ' + text[-200:])
    body = re.sub(r'\[slm\] ttft.*', '', text.split('\n', 1)[1], flags=re.S)
    r = {'step': step, 'threads': threads, 'n': n, 'counted': counted, 'start': p.iso(t0), 'end': p.iso(t1),
         'tok_s': float(m[2]), 'ttft_ms': int(m[1]), 'total_ms': int(m[3]), 'tokens': int(m[4]),
         'same_text': body == ref['p1']}
    rec['requests'].append(r)
    if r['tokens'] != 256 or not r['same_text']:
        stop(f'THE TEXT DIFFERS ({r["tokens"]} tokens): {body[:300]!r}')
    return r


def launch(k):
    text = run(f'slm launch 0 {OPTS} --threads {k}')
    m = re.search(r'\[slm\] session=(\d+).*', text)
    if not m or m[1] != '0' or f'threads={k} ' not in m[0]:
        stop('launch: ' + text)
    print(m[0], flush=True)


def probe(step, busy):
    """While busy() holds: round trip of `uptime` on a second telnet session, and of a ping."""
    r = {'step': step, 'uptime_ms': [], 'ping_ms': [], 'failed': None}
    try:
        s2 = p.Shell(ip)
        while busy():
            t0 = time.time()
            s2.cmd('uptime', 10)
            r['uptime_ms'].append(round((time.time() - t0) * 1000, 1))
            g = subprocess.run(['ping', '-c1', '-W1', ip], capture_output=True, text=True).stdout
            g = re.search(r'time=([\d.]+)', g)
            r['ping_ms'].append(g and float(g[1]))
            time.sleep(0.1)
        s2.close()
    except (SystemExit, OSError) as e:
        r['failed'] = str(e)
    rec['probes'].append(r)
    u, g = sorted(r['uptime_ms']), sorted(x for x in r['ping_ms'] if x is not None)
    if u and g:
        print(f'  probe {step}: n={len(u)} uptime median {u[len(u) // 2]} max {u[-1]} ms; ping median '
              f'{g[len(g) // 2]} max {g[-1]} ms, lost {r["ping_ms"].count(None)}; failed={r["failed"]}', flush=True)
    else:
        print('  probe', r, flush=True)


def timed(k):
    launch(k)
    run('slm threads reset')
    rs = []
    for i in range(4):
        if i == 0:
            busy = threading.Event()
            busy.set()
            t = threading.Thread(target=probe, args=(str(k), busy.is_set))
            t.start()
        r = request(k, i, i > 0, str(k))
        if i == 0:
            busy.clear()
            t.join()
        r['temp'] = thermal(f'{k} threads, request {i}')
        rs.append(r)
    c = [r['tok_s'] for r in rs[1:]]
    print(f'  {k}: not counted {rs[0]["tok_s"]}; {c} mean {statistics.mean(c):.3f}; ttft '
          f'{[r["ttft_ms"] for r in rs[1:]]}; {rs[0]["temp"]}-{rs[-1]["temp"]} C', flush=True)
    run('slm threads')
    run('slm close 0')


def back_to_back(k, seconds, step, with_thermal):
    launch(k)
    request(k, 0, False, step)
    thermal(f'before {step}')
    t0 = time.time()
    n = tokens = 0
    while time.time() - t0 < seconds:
        n += 1
        r = request(k, n, True, step)
        tokens += r['tokens']
        if with_thermal:
            r['temp'] = thermal(f'{step} {n}')
    t1 = time.time()
    rec['windows'].append({'step': step, 'threads': k, 'since': p.iso(t0), 'until': p.iso(t1),
                           'seconds': round(t1 - t0, 3), 'prompts': n, 'tokens': tokens})
    rates = [r['tok_s'] for r in rec['requests'] if r['step'] == step and r['counted']]
    print(' ', rec['windows'][-1], f'decode {min(rates)}-{max(rates)} mean {statistics.mean(rates):.3f}', flush=True)
    print('  after:', thermal(f'after {step}'), 'C', flush=True)
    run('slm close 0')


for _ in range(180):
    try:
        sh = p.Shell(ip)
        up = re.search(r'Uptime: (\d+):(\d+):(\d+)', sh.cmd('uptime', 10))
        if int(up[1]) * 3600 + int(up[2]) * 60 + int(up[3]) < 60:
            break
        print('still the boot before (power-off lost):', up[0], flush=True)
        sh.close()
        time.sleep(5)
    except (OSError, SystemExit):
        time.sleep(1)
else:
    stop('no telnet')
status = run('kernel status')
rec['sha'] = re.search(r'sha (\w+)', status)[1]
print(name, 'sha', rec['sha'], steps, 'uptime', run('uptime').split('\n')[1].strip(), flush=True)
thermal('before the load')
t0 = time.time()
if 'loaded handle=0' not in run('slm load /mnt/files/smol.gguf', 120):
    stop('model did not load')
rec['load_s'] = round(time.time() - t0, 1)
print('load ok', rec['load_s'], 's', flush=True)
thermal('after the load')
t_idle = time.time()
probe('idle', lambda: time.time() - t_idle < 4)
for s in steps:
    what, _, sec = s.partition(':')
    if what == 'idle':
        t0 = time.time()
        time.sleep(float(sec or 80))
        rec['windows'].append({'step': 'idle', 'threads': 0, 'since': p.iso(t0), 'until': p.iso(time.time())})
        print(' ', rec['windows'][-1], flush=True)
        thermal('after idle')
    elif what == 'heat':
        back_to_back(4, float(sec or 600), 'heat', True)
    elif what[0] == 'e':
        back_to_back(int(what[1:]), float(sec or 80), what, False)
    else:
        timed(int(what))
run('tasks')
save()
print('temperatures', min(t[2] for t in rec['thermal']), '-', max(t[2] for t in rec['thermal']),
      'words', {t[4] for t in rec['thermal']}, flush=True)
print('DONE', flush=True)
sh.close()
