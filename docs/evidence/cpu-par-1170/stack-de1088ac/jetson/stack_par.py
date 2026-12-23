#!/usr/bin/env python3
"""One cold boot of a Jetson: CPU threads with the clock governor (#1170, #39).

usage: stack_par.py <ip> <telnet-out> <texts.json> <result.json>

Qwen2.5-1.5B from /boot/models, prompt p1, --ctx 4096 --sampler greedy --seed 1.
1. Default clock mode: `clocks` every 0.5 s from a second session before, during
   and after a 4-thread prompt of 128 tokens, until the clocks are down again;
   then the same prompt without anybody looking.
2. `clocks fixed`: 1, 4 and 6 threads and the GPU program, 64 tokens, one request
   that is discarded and three timed ones; `slm outcheck`.
3. `slm stop` and a kill at 4 threads, in prefill and in decode, each followed by
   a prompt whose text is compared. Then `clocks auto` again.
<texts.json> has the texts of the earlier check (../jetson/texts.json). Start it
before the power-on. It opens at least 6 telnet sessions, so the serial capture
can wait for `session [6-9] closed`. Run with REPO set."""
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

ip, path, ref_path, res_path = sys.argv[1:5]
out = open(path, 'a')
lock = threading.Lock()
OPTS = '--ctx 4096 --sampler greedy --seed 1'
ref = json.load(open(ref_path))
res = {'polls': [], 'settings': {}, 'stops': [], 'temperatures': []}
opened = 0


def shell():
    global opened
    s = p.Shell(ip)
    opened += 1
    return s


def run(s, c, limit=120, tag=''):
    t0 = time.time()
    text = s.cmd(c, limit)
    with lock:
        out.write(f'##### {p.iso(t0)}..{p.iso(time.time())}{tag} {c.replace(REPO + "/", "")}\n{text}\n'
                  .replace(ip, '<board>'))
        out.flush()
    return text


def body(text):
    text = text.split('\n', 1)[1] if text.startswith('slm ') else text
    return re.sub(r'\[slm\] ttft.*', '', text, flags=re.S)


def prompt(s, n=64, tag='', limit=300):
    return run(s, f'@prompt:{p.P1}:{n}', limit, tag)


def stats(text):
    m = p.STATS.search(text)
    if not m:
        sys.exit('NO STATS LINE: ' + text[-300:])
    return float(m[2]), int(m[1]), int(m[3]), int(m[4])


def launch(s, opts):
    text = run(s, f'slm launch 0 {OPTS} {opts}')
    m = re.search(r'\[slm\] session=(\d+).*', text)
    if not m or m[1] != '0':
        sys.exit('LAUNCH FAILED: ' + text)
    print(m[0], flush=True)


def thermal(s):
    t = [float(x) for x in re.findall(r'=(-?\d+\.\d+)', run(s, 'thermal', 30))]
    res['temperatures'].append([p.iso(time.time()), t])


def look(s, when):
    """One reading of `clocks`, short."""
    t0 = time.time()
    x = run(s, 'clocks', 30, f' [{when}]')
    g = lambda rx: (re.search(rx, x) or [None, '?'])[1].strip()
    r = {'at': p.iso(t0), 't': t0, 'when': when, 'mode': g(r'mode\s+(\w+)'), 'governor': g(r'governor\s+([^;]*);'),
         'because': g(r'because\s+(.*)'), 'load': g(r'cpu load\s+(.*?) %'), 'hold': g(r'busy CPU (\d+) ms'),
         'ran': g(r'cpu ran at (.*?) MHz'), 'asks': g(r'cpu asks\s+(.*?) MHz'), 'emc': g(r'emc\s+(\d+) MHz'),
         'gpu': g(r'gpc0clk\s+(\d+) MHz')}
    res['polls'].append(r)
    return r


def low(r):
    return set(r['asks'].split()) <= {'729', '730'} and int(r['emc']) <= 205


def show(r, t0):
    print(f'  {r["t"] - t0:+7.2f} s {r["when"]}: asks {r["asks"]} | ran {r["ran"]} | emc {r["emc"]} gpu {r["gpu"]} | '
          f'load {r["load"]} | {r["governor"]} | {r["because"]} | hold {r["hold"]}', flush=True)


def settle(s, when, limit):
    t0 = time.time()
    while True:
        r = look(s, when)
        if low(r) or time.time() - t0 > limit:
            return r, time.time() - t0
        time.sleep(0.5)


def default_mode():
    r, t = settle(sh2, 'before', 60)
    print(f'before: down after {t:.1f} s of waiting', flush=True)
    show(r, r['t'])
    box = []
    t0 = time.time()
    th = threading.Thread(target=lambda: box.append((prompt(sh, 128), time.time())))
    th.start()
    while th.is_alive():
        show(look(sh2, 'during'), t0)
        time.sleep(0.5)
    th.join()
    text, end = box[0]
    print('prompt with polling:', stats(text), f'took {end - t0:.2f} s; the lines below count from its end', flush=True)
    res['auto_polled'] = stats(text)
    while True:
        r = look(sh2, 'after')
        show(r, end)
        if low(r) or time.time() - end > 60:
            break
        time.sleep(0.25)
    print(f'after: {"DOWN" if low(r) else "STILL UP"} at {r["t"] - end:.2f} s', flush=True)
    res['down_after_s'] = round(r['t'] - end, 2) if low(r) else None
    print(run(sh, 'slm threads'))
    run(sh, 'tasks')
    run(sh, 'slm reset 0')
    again = prompt(sh, 128)
    print('prompt without polling:', stats(again), 'same text' if body(again) == body(text) else 'TEXT DIFFERS',
          '| starts with the old 64-token text:', body(again).startswith(ref['cpu'].rstrip()), flush=True)
    res['auto_unpolled'] = stats(again)
    thermal(sh)


def four(label, key):
    rates, ttft, texts = [], [], []
    for i in range(4):
        run(sh, 'slm reset 0')
        if i == 1 and key == 'cpu':
            run(sh, 'slm threads reset')
        t = None
        if i == 0:
            t = threading.Timer(0.5 if key == 'gpu' else 3, lambda: show(look(sh2, f'{label}, discarded request'), time.time()))
            t.start()
        text = prompt(sh)
        texts.append(body(text))
        if t:
            t.join()
        else:
            a, b, _, n = stats(text)
            rates.append(a)
            ttft.append(b)
    same = [x == ref[key] for x in texts]
    print(f'{label}: tok/s {rates} mean {statistics.mean(rates):.3f} ttft ms {ttft} tokens {n}, '
          f'text as on 2026-12-22: {same}', flush=True)
    res['settings'][label] = {'tok_s': rates, 'ttft_ms': ttft, 'same_text': same}
    if key == 'cpu':
        run(sh, 'slm threads')
    look(sh, f'{label}, after')
    thermal(sh)
    return ttft[0] / 1000


def ids(s):
    return set(re.findall(r'^\s*(\d+)\s+\S', run(s, 'tasks', 20, ' [second session]'), re.M))


def stops(k, ttft):
    global sh
    sh.close()
    time.sleep(1)
    before = ids(sh2)
    sh = shell()
    first = (ids(sh2) - before).pop()
    launch(sh, f'--gpu cpu --threads {k}')
    for how in ('stop', 'kill'):
        for when, delay in (('prefill', 2.0), ('decode', ttft + 2.0)):
            run(sh, 'slm reset 0')
            box = []

            def bg():
                try:
                    box.append(prompt(sh, 256, ' [first session]', 25))
                except (SystemExit, OSError) as e:
                    box.append(f'session ended: {e}')
            th = threading.Thread(target=bg)
            th.start()
            time.sleep(delay)
            run(sh2, 'slm stop 0' if how == 'stop' else f'kill {first}', 30, ' [second session]')
            th.join()
            print(f'{how} in {when} ->', box[0][-170:].replace('\n', ' | '), flush=True)
            if how == 'kill':
                sh.close()      # a killed shell task leaves its connection open (#1695)
                before = ids(sh2)
                sh = shell()
                first = (ids(sh2) - before).pop()
            run(sh, 'slm reset 0')
            again = body(prompt(sh))
            ok = again == ref['cpu']
            res['stops'].append([how, when, ok])
            print('  prompt after it:', 'same text' if ok else 'DIFFERENT: ' + again[-200:], flush=True)
    print(run(sh, 'slm threads'))
    run(sh, 'slm close 0')
    thermal(sh)


def main():
    global sh, sh2
    for _ in range(300):
        try:
            sh = shell()
            break
        except (OSError, SystemExit):
            time.sleep(1)
    sh2 = shell()
    print(run(sh, 'kernel status').strip(), flush=True)
    show(look(sh, 'after boot'), time.time())
    thermal(sh)
    if 'loaded handle=0' not in run(sh, 'slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf', 300):
        sys.exit('LOAD FAILED')
    launch(sh, '--gpu cpu --threads 4')
    default_mode()
    run(sh, 'slm close 0')
    text = run(sh, 'clocks fixed', 30)
    print(text, flush=True)
    if 'FAILED' in text:
        sys.exit('clocks fixed failed')
    wait4 = 6.35
    for k in ('1', '4', '6'):
        launch(sh, f'--gpu cpu --threads {k}')
        t = four(f'{k} threads', 'cpu')
        wait4 = t if k == '4' else wait4
        run(sh, 'slm close 0')
    launch(sh, '--gpu on')
    four('GPU program', 'gpu')
    run(sh, 'slm close 0')
    print(run(sh, 'slm outcheck 0', 200), flush=True)
    thermal(sh)
    stops(4, wait4)
    print(run(sh, 'clocks auto', 30), flush=True)
    r, t = settle(sh, 'auto again', 60)
    print(f'auto again: {"down" if low(r) else "STILL UP"} after {t:.1f} s', flush=True)
    show(r, r['t'])
    run(sh, 'tasks')
    print('highest temperature', max(max(t) for _, t in res['temperatures'] if t), flush=True)
    print('DONE', flush=True)


try:
    main()
finally:
    json.dump(res, open(res_path, 'w'), indent=1)
    for s in ('sh', 'sh2'):
        if s in globals():
            globals()[s].close()
    time.sleep(1)
    while 0 < opened < 7:
        try:
            shell().close()
        except (OSError, SystemExit) as e:
            print('closing session:', e)
            opened += 1
        time.sleep(0.5)
