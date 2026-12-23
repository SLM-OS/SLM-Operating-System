#!/usr/bin/env python3
"""One cold boot's check of the SLM CPU path's threads on a Jetson (#1170).

usage: jetson_par.py <ip> <outfile> <texts.json> [threads...]

Qwen2.5-1.5B from /boot/models, prompt p1, 64 tokens, --ctx 4096 --sampler greedy
--seed 1. First --gpu cpu without --threads, then with each of `threads`
and with 4 in `slm threads wait wfe`: one
request that is discarded, with `cpu`, `clocks` and `thermal` read from a second
telnet session while it runs, then three timed ones. With threads given, also
`slm stop` and a kill in prefill and in decode at 4 threads, a good prompt after
each. Then the same four requests on the GPU program, and `slm outcheck`.
<texts.json> keeps the first image's texts; a later image is compared with them.
The console text goes to <outfile>, a summary to stdout. Run with REPO set."""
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

ip, path, ref_path = sys.argv[1:4]
threads = sys.argv[4:]
out = open(path, 'a')
lock = threading.Lock()
OPTS = '--ctx 4096 --sampler greedy --seed 1'
N = 64


def run(sh, c, limit=300, tag=''):
    t0 = time.time()
    text = sh.cmd(c, limit)
    with lock:
        out.write(f'##### {p.iso(t0)}{tag} {c.replace(REPO + "/", "")}\n{text}\n'.replace(ip, '<board>'))
        out.flush()
    return text


def body(text):
    text = text.split('\n', 1)[1] if text.startswith('slm ') else text
    return re.sub(r'\[slm\] ttft.*', '', text, flags=re.S)


def launch(sh, opts):
    text = run(sh, f'slm launch 0 {OPTS} {opts}')
    m = re.search(r'\[slm\] session=(\d+).*', text)
    if not m or m[1] != '0':
        sys.exit('LAUNCH FAILED: ' + text)
    print(m[0], flush=True)


def prompt(sh, n=N, tag='', limit=300):
    return run(sh, f'@prompt:{p.P1}:{n}', limit, tag)


def state(sh, tag):
    for c in ('cpu', 'clocks', 'thermal'):
        run(sh, c, 30, tag)


def four(label, key, delay):
    """One request to discard, three timed."""
    rates, ttft, texts = [], [], []
    for i in range(4):
        run(sh, 'slm reset 0')
        if i == 0:
            t = threading.Timer(delay, state, (sh2, ' [second session, during the discarded request]'))
            t.start()
        if i == 1 and key == 'cpu':
            run(sh, 'slm threads reset')    # unknown to an image without the pool
        text = prompt(sh)
        m = p.STATS.search(text)
        if not m:
            sys.exit('NO STATS LINE: ' + text[-300:])
        texts.append(body(text))
        if i == 0:
            t.join()
        else:
            rates.append(float(m[2]))
            ttft.append(int(m[1]))
    same = ref.setdefault(key, texts[0]) == texts[0]
    print(f'{label}: tok/s {rates} mean {statistics.mean(rates):.3f} ttft ms {ttft} tokens {m[4]}',
          'texts identical' if len(set(texts)) == 1 else 'TEXTS DIFFER',
          '| first image: same text' if same else '| first image: DIFFERENT TEXT', flush=True)
    if key == 'cpu':
        run(sh, 'slm threads')
    run(sh, 'thermal')
    return ttft[0] / 1000


def ids(shell):
    return set(re.findall(r'^\s*(\d+)\s+\S', run(shell, 'tasks', 20, ' [second session]'), re.M))


def stops(k, ttft, hows=('stop', 'kill')):
    global sh
    sh.close()
    time.sleep(1)
    before = ids(sh2)
    sh = p.Shell(ip)
    first = (ids(sh2) - before).pop()   # the task of the first session's shell
    launch(sh, f'--gpu cpu --threads {k}')
    for how in hows:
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
            print(f'{how} in {when} ->', box[0][-170:].replace('\n', ' | '))
            if how == 'kill':
                before = ids(sh2)
                sh = p.Shell(ip)
                first = (ids(sh2) - before).pop()
            run(sh, 'slm reset 0')
            again = body(prompt(sh))
            print('  prompt after it:', 'same text' if again == ref['cpu'] else 'DIFFERENT: ' + again[-200:], flush=True)
    print(run(sh, 'slm threads'))
    run(sh, 'slm close 0')


sh, sh2 = p.Shell(ip), p.Shell(ip)
print(run(sh, 'kernel status').strip())
ref = json.load(open(ref_path)) if os.path.exists(ref_path) else {}
state(sh, ' [before the load]')
if threads == ['rest']:
    # The first run was stopped after the kill in prefill: a killed shell task
    # leaves its connection open, and the script waited 300 s for it.
    run(sh, 'slm reset 0')
    print('prompt after the kill in prefill:', 'same text' if body(prompt(sh)) == ref['cpu'] else 'DIFFERENT')
    run(sh, 'slm close 0')
    stops(4, 6.35, ('kill',))
else:
    if 'loaded handle=0' not in run(sh, 'slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf'):
        sys.exit('LOAD FAILED')
    launch(sh, '--gpu cpu')
    four('--gpu cpu, default', 'cpu', 5)
    run(sh, 'slm close 0')
    wait4 = 0
    for k in threads:
        launch(sh, f'--gpu cpu --threads {k}')
        t = four(f'--gpu cpu --threads {k}', 'cpu', 3)
        wait4 = t if k == '4' else wait4
        run(sh, 'slm close 0')
    if threads:
        print(run(sh, 'slm threads wait wfe').strip())
        launch(sh, '--gpu cpu --threads 4')
        four('--gpu cpu --threads 4, wait wfe', 'cpu', 3)
        run(sh, 'slm close 0')
        run(sh, 'slm threads wait spin')
        launch(sh, '--gpu cpu --threads 64')
        run(sh, 'slm close 0')
        stops(4, wait4)
launch(sh, '--gpu on')
four('--gpu on', 'gpu', 0.3)
run(sh, 'slm close 0')
print(run(sh, 'slm outcheck 0'))
state(sh, ' [end]')
json.dump(ref, open(ref_path, 'w'), indent=1)
sh.close()
