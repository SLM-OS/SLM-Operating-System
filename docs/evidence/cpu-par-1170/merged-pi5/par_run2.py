#!/usr/bin/env python3
"""Threads runs of the SLM CPU path on a Pi 5 whose card holds the model (#1170).

usage: par_run.py <ip> <outfile> speed|equal|energy|stop|drop ...

Never more than MAX_K (2) threads: 3 and 4 under-volted a Pi 5 on a 15 W supply.

  speed <k> [spin|wfe]   prompt p1, 256 tokens: one request discarded, five
                         timed, `slm threads` of the timed ones, temperature and
                         throttle word before, during and after
  equal <json> <k>...    four prompts at each K: same text? <json> keeps the
                         texts, and a later image is compared with it
  energy <k> [spin|wfe]  prompts for 75 s without a pause: the window and tokens
  stop <k>               `slm stop` and a kill in prefill and in decode, a good
                         prompt after each
  drop <k>               the telnet connection is closed in prefill and in decode

Loads /mnt/files/smol.gguf if no model is loaded. The console text goes to
<outfile>, a summary to stdout. Run from the repository (REPO)."""
import json
import os
import re
import statistics
import sys
import threading
import time

REPO = os.environ['REPO']
sys.path.insert(0, f'{REPO}/docs/evidence/d1-power/tools')
import power_run as p  # noqa: E402

ip, path, mode = sys.argv[1:4]
args = sys.argv[4:]
out = open(path, 'a')
lock = threading.Lock()
MAX_K = 2
OPTS = '--ctx 4096 --sampler greedy --seed 1 --gpu cpu'


def run(sh, c, limit=170, tag=''):
    t0 = time.time()
    text = sh.cmd(c, limit)
    with lock:
        out.write(f'##### {p.iso(t0)}{tag} {c.replace(REPO + "/", "")}\n{text}\n'.replace(ip, '<board>'))
        out.flush()
    return text


def body(text):
    return re.sub(r'\[slm\] ttft.*', '', text, flags=re.S)


def therm(text):
    t = re.search(r'SoC temperature: ([\d.]+)', text)
    c = re.search(r'([\d.]+) MHz measured', text)
    w = re.search(r'Throttling:\s+(.*)', text)
    return f'{t and t[1]} C, {c and c[1]} MHz, {w and w[1]}'


def launch(sh, k):
    if int(k) > MAX_K:
        sys.exit('TOO MANY THREADS FOR THIS SUPPLY')
    text = run(sh, f'slm launch 0 {OPTS} --threads {k}')
    m = re.search(r'session=(\d+).*', text)
    if not m:
        sys.exit('LAUNCH FAILED: ' + text)
    print(m[0])
    if m[1] != '0' or not re.search(rf'threads={k}\b', m[0]):
        sys.exit('NOT SESSION 0 WITH THESE THREADS: @prompt always goes to session 0')
    return m[1]


def swallow(shell, name):
    try:
        run(shell, f'@prompt:{REPO}/scripts/bench/prompts/{name}.txt:256', 60, ' [closed session]')
        print('THE PROMPT ENDED BEFORE THE CLOSE')
    except (SystemExit, OSError):
        pass


sh = p.Shell(ip)
print(run(sh, 'kernel status').strip())
if 'smol' not in run(sh, 'slm list') and 'handle=0' not in run(sh, 'slm list'):
    print('before the load:', therm(run(sh, 'thermal')))
    t0 = time.time()
    good = 'loaded handle=0' in run(sh, 'slm load /mnt/files/smol.gguf')
    print(f'LOAD {"ok" if good else "FAILED"} after {time.time() - t0:.1f} s,', therm(run(sh, 'thermal')))
    if not good:
        sys.exit(1)

if mode == 'speed':
    k = args[0]
    if len(args) > 1:
        run(sh, f'slm threads wait {args[1]}')
    s = launch(sh, k)
    print('before:', therm(run(sh, 'thermal')))
    sh2, during, rates, ttft, texts, words = p.Shell(ip), [], [], [], [], []
    for i in range(7):      # 0 discarded, 1-5 timed, 6 with a second session reading `thermal`
        run(sh, f'slm reset {s}')
        if i == 1:
            run(sh, 'slm threads reset')
        if i == 6:
            threads = run(sh, 'slm threads')
            t = threading.Timer(3.0, lambda: during.append(run(sh2, 'thermal', tag=' [second session]')))
            t.start()
        text = run(sh, f'@prompt:{p.P1}:256' if s == '0' else f'@prompt:{p.P1}:256')
        m = p.STATS.search(text)
        if not m:
            sys.exit('NO STATS LINE: ' + text[-300:])
        texts.append(body(text))
        words.append(therm(run(sh, 'thermal')))
        if i in range(1, 6):
            rates.append(float(m[2]))
            ttft.append(int(m[1]))
    t.join()
    print(f'K={k} {" ".join(args[1:])} decode tok/s {rates} mean {statistics.mean(rates):.2f} '
          f'sd {statistics.stdev(rates):.2f} median {statistics.median(rates):.2f} ttft ms {ttft} tokens {m[4]}',
          'texts identical' if len(set(texts)) == 1 else 'TEXTS DIFFER')
    print('during:', therm(during[0]))
    print('after each:', words)
    print('after:', therm(run(sh, 'thermal')))
    print(threads)
    run(sh, f'slm close {s}')
elif mode == 'energy':
    k = args[0]
    if len(args) > 1:
        run(sh, f'slm threads wait {args[1]}')
    s = launch(sh, k)
    run(sh, f'@prompt:{p.P1}:256')
    run(sh, 'slm threads reset')
    t0, tokens, rates = time.time(), 0, []
    while time.time() - t0 < 75:
        run(sh, f'slm reset {s}')
        m = p.STATS.search(run(sh, f'@prompt:{p.P1}:256'))
        tokens += int(m[4])
        rates.append(float(m[2]))
    t1 = time.time()
    print(f'K={k} {" ".join(args[1:])} window {p.iso(t0)} {p.iso(t1)} {t1 - t0:.1f} s, {len(rates)} prompts, '
          f'{tokens} tokens, decode {min(rates)}..{max(rates)} mean {statistics.mean(rates):.2f}')
    print('after:', therm(run(sh, 'thermal')))
    print(run(sh, 'slm threads'))
    run(sh, f'slm close {s}')
elif mode == 'equal':
    d = f'{REPO}/scripts/bench/prompts'
    ref = json.load(open(args[0])) if os.path.exists(args[0]) else {}
    first = not ref
    for k in args[1:]:
        s = launch(sh, k)
        for name, n in (('p1', 256), ('p2', 256), ('p3', 256), ('L512', 128)):
            run(sh, f'slm reset {s}')
            text = run(sh, f'@prompt:{d}/{name}.txt:{n}')
            m = p.STATS.search(text)
            same = ref.setdefault(name, body(text)) == body(text)
            print(f'K={k} {name}: {m[0] if m else "NO STATS LINE"} {"reference" if first and k == args[1] else "same" if same else "DIFFERENT"}')
        run(sh, f'slm close {s}')
    json.dump(ref, open(args[0], 'w'), indent=1)
    print('after:', therm(run(sh, 'thermal')))
elif mode == 'stop':
    def ids(shell):
        return set(re.findall(r'^\s*(\d+)\s+\S', run(shell, 'tasks', 20, ' [second session]'), re.M))

    sh2 = p.Shell(ip)
    sh.close()
    time.sleep(1)
    before = ids(sh2)
    sh = p.Shell(ip)
    first = (ids(sh2) - before).pop()   # the task of the first session's shell
    s = launch(sh, args[0])
    run(sh, f'slm reset {s}')
    good = body(run(sh, f'@prompt:{p.P1}:64'))
    for how in ('stop', 'kill'):
        for when, name, delay in (('prefill', 'L512', 0.7), ('decode', 'p1', 1.5)):
            run(sh, f'slm reset {s}')
            box = []
            f = f'{REPO}/scripts/bench/prompts/{name}.txt'

            def bg():
                try:
                    box.append(run(sh, f'@prompt:{f}:256', 60, ' [first session]'))
                except (SystemExit, OSError) as e:
                    box.append(f'session ended: {e}')
            th = threading.Thread(target=bg)
            th.start()
            time.sleep(delay)
            if how == 'stop':
                run(sh2, f'slm stop {s}', 20, ' [second session]')
            else:
                run(sh2, f'kill {first}', 20, ' [second session]')
            th.join()
            print(how, when, '->', box[0][-160:].replace('\n', ' | '))
            if how == 'kill':
                before = ids(sh2)
                sh = p.Shell(ip)
                first = (ids(sh2) - before).pop()
            print(run(sh2, 'slm list', 20, ' [second session]'))
            print(run(sh, f'slm reset {s}').strip())
            again = body(run(sh, f'@prompt:{p.P1}:64'))
            print('  good prompt after it:', 'same text' if again == good else 'DIFFERENT: ' + again[-200:])
    print(run(sh, 'slm threads'))
    run(sh, f'slm close {s}')
elif mode == 'drop':
    s = launch(sh, args[0])
    good = body(run(sh, f'@prompt:{p.P1}:64'))
    for when, name, delay in (('prefill', 'L512', 0.7), ('decode', 'p1', 1.5)):
        run(sh, f'slm reset {s}')
        victim = p.Shell(ip)
        th = threading.Thread(target=lambda: swallow(victim, name))
        th.start()
        time.sleep(delay)
        victim.s.shutdown(2)
        th.join()
        time.sleep(2)
        print('closed in', when)
        print(run(sh, 'slm threads'))
        print(run(sh, f'slm reset {s}').strip())
        again = body(run(sh, f'@prompt:{p.P1}:64'))
        print('  good prompt after it:', 'same text' if again == good else 'DIFFERENT: ' + again[-200:])
    run(sh, f'slm close {s}')
print('end:', therm(run(sh, 'thermal')))
