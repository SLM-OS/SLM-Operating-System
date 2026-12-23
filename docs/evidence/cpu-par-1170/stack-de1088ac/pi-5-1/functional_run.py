#!/usr/bin/env python3
"""One cold boot of a Pi 5 with the image that merges the clock governor (#39) and
the supervisor fix (#1686) into the worker pool (#1170). From ../pi-5-1-after-reseat/speed_run.py,
with the settings `default` (no --threads) and `stops`.

usage: functional_run.py <ip> <name> <texts.json> <setting>...

A setting is `main` (an image without the pool), `1` or `2` threads, `long` (one
two-thread request of 1000 tokens) or `longmain` (the same on an image without
the pool: it picks the first of the prompts p1, p2, p3 whose answer reaches 1000
tokens and stores the text the `long` requests are compared with). Start it before the power-on: it waits for the board's
telnet port. It then loads SmolLM2 from the card and, per setting, sends prompt
p1 for 256 tokens: one request that is not counted, then three timed ones. Temperature
and throttle word are read after the load and after every request, the pool's
counters (not on main) per request. It stops at once on a throttle word other
than 0x0, a failed load or a text that is not the reference.

`stops`: `slm stop` and a kill of the shell task, each in prefill and in decode, with
the default thread count, each followed by a prompt whose text is compared. No
telnet session is closed before the end, so that the first `session N closed` on the
serial console is the end of the recording. Writes <name>-telnet.txt and <name>.json beside this file's
working directory, a summary to stdout. Run with REPO set to the repository."""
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

ip, name, ref_path = sys.argv[1:4]
settings = sys.argv[4:]
TIMED = {'main': 3, '1': 3, '2': 3, 'default': 3, 'long': 0, 'longmain': 0}
LONG, LONG_S = 1000, 15
OPTS = '--ctx 4096 --sampler greedy --seed 1 --gpu cpu'
out = open(f'{name}-telnet.txt', 'w')
rec = {'boot': name, 'settings': settings, 'requests': [], 'thermal': []}


def stop(why):
    print('STOP:', why, flush=True)
    rec['stopped'] = why
    json.dump(rec, open(f'{name}.json', 'w'), indent=1)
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
    w = re.search(r'Throttling:\s+(.*)', text)
    word = w[1].strip() if w else 'no word'
    rec['thermal'].append([when, t and float(t[1]), word])
    if '0x0' not in word.split() and not re.search(r'\b0x0\b', word):
        stop(f'throttle word {word} {when}')
    return t and float(t[1])


def long_request(setting):
    for key in ('p1', 'p2', 'p3') if setting == 'longmain' else (ref['long'][0],):
        run('slm reset 0')
        if setting == 'long':
            run('slm threads reset')
        t0 = time.time()
        text = run(f'@prompt:{REPO}/scripts/bench/prompts/{key}.txt:{LONG}', 150)
        m = p.STATS.search(text)
        if not m:
            stop('no stats line: ' + text[-200:])
        body = re.sub(r'\[slm\] ttft.*', '', text.split('\n', 1)[1], flags=re.S)
        r = {'setting': setting, 'n': 0, 'counted': False, 'prompt': key, 'start': p.iso(t0), 'end': p.iso(time.time()),
             'tok_s': float(m[2]), 'ttft_ms': int(m[1]), 'total_ms': int(m[3]), 'tokens': int(m[4]), 'stop': m[5]}
        if setting == 'long':
            r['pool'] = run('slm threads').strip().split('\n')
            r['same_text'] = body == ref['long'][1]
        if key == 'p1':
            r['starts_with_256_reference'] = body.startswith(ref['p1'].rstrip())
        r['temp'] = thermal(f'{setting} {key}')
        rec['requests'].append(r)
        print(f'  {setting}:', {k: v for k, v in r.items() if k != 'pool'}, *r.get('pool', []), sep='\n    ', flush=True)
        if r.get('same_text') is False or r.get('starts_with_256_reference') is False:
            stop('THE TEXT DIFFERS')
        if setting == 'long' and r['total_ms'] < LONG_S * 1000:
            print('  NOTE: shorter than 15 s', flush=True)
        if setting == 'longmain' and r['tokens'] >= LONG:
            ref['long'] = [key, body]
            return
    if setting == 'longmain':
        print('NOTE: no prompt reached 1000 tokens', flush=True)


def ids(s):
    text = s.cmd('tasks', 20)
    out.write(f'##### {p.iso(time.time())} [second session] tasks\n{text}\n')
    return set(re.findall(r'^\s*(\d+)\s+\S', text, re.M))


def stops():
    global sh
    sh2 = p.Shell(ip)
    keep.append(sh2)
    # The shell task of the first session: the newest but one shell-tcp task.
    shells = sorted(int(x) for x in re.findall(r'^\s*(\d+)\s+shell-tcp', sh2.cmd('tasks', 20), re.M))
    first = str(shells[-2])
    for how in ('stop', 'kill'):
        for when, delay in (('prefill', 0.4), ('decode', 2.5)):
            run('slm reset 0')
            box = []

            def bg(s=sh):
                try:
                    box.append(s.cmd(f'@prompt:{p.P1}:256', 12))
                except (SystemExit, OSError) as e:
                    box.append(f'session ended: {e}')
            th = threading.Thread(target=bg)
            t0 = time.time()
            th.start()
            time.sleep(delay)
            c = 'slm stop 0' if how == 'stop' else f'kill {first}'
            answer = sh2.cmd(c, 20)
            th.join()
            out.write(f'##### {p.iso(t0)} [first session] prompt p1, 256 tokens\n{box[0]}\n'
                      f'##### {delay} s later [second session] {c}\n{answer}\n')
            if how == 'kill':
                keep.append(sh)
                before = ids(sh2)
                sh = p.Shell(ip)
                first = (ids(sh2) - before).pop()
            run('slm reset 0')
            again = run(f'@prompt:{p.P1}:256')
            body = re.sub(r'\[slm\] ttft.*', '', again.split('\n', 1)[1], flags=re.S)
            ok = body == ref['p1']
            rec.setdefault('stops', []).append([how, when, box[0][-160:], ok])
            print(f'  {how} in {when} ->', repr(box[0][-160:]), '| next prompt:', 'same text' if ok else 'DIFFERENT', flush=True)
            if not ok:
                stop('THE TEXT AFTER IT DIFFERS')
            thermal(f'after {how} in {when}')
    print(run('slm threads'), flush=True)
    run('slm close 0')


keep = []
for _ in range(180):
    try:
        sh = p.Shell(ip)
        break
    except (OSError, SystemExit):
        time.sleep(1)
else:
    stop('no telnet')
status = run('kernel status')
rec['sha'] = re.search(r'sha (\w+)', status)[1]
print(name, 'sha', rec['sha'], settings, flush=True)
thermal('before the load')
t0 = time.time()
ok = 'loaded handle=0' in run('slm load /mnt/files/smol.gguf', 120)
rec['load'] = ['ok' if ok else 'FAILED', round(time.time() - t0, 1)]
rec['load_at'] = p.iso(t0)
print('load', *rec['load'], 'sent', rec['load_at'], flush=True)
if not ok:
    if rec['sha'] == '4f933bc2':
        run('slm threads')
    stop('model did not load')
thermal('after the load')
ref = json.load(open(ref_path)) if os.path.exists(ref_path) else {}
for setting in settings:
    threads = '' if setting in ('main', 'longmain', 'default', 'stops') else ' --threads 2' if setting == 'long' else f' --threads {setting}'
    banner = re.search(r'\[slm\] session=(\d+).*', run(f'slm launch 0 {OPTS}{threads}'))
    if not banner or banner[1] != '0':
        stop('launch failed')
    print(banner[0], flush=True)
    want = {'1': 'threads=1 ', '2': 'threads=2 ', 'long': 'threads=2 ', 'default': 'threads=2 ', 'stops': 'threads=2 '}.get(setting)
    if want and want not in banner[0]:
        stop('not the wanted threads')
    if setting == 'stops':
        stops()
        continue
    if setting.startswith('long'):
        long_request(setting)
        run('slm close 0')
        continue
    rates, ttft = [], []
    for i in range(TIMED[setting] + 1):
        run('slm reset 0')
        if setting != 'main':
            run('slm threads reset')
        start = time.time()
        text = run(f'@prompt:{p.P1}:256')
        m = p.STATS.search(text)
        if not m:
            stop('no stats line: ' + text[-200:])
        body = re.sub(r'\[slm\] ttft.*', '', text.split('\n', 1)[1], flags=re.S)
        r = {'setting': setting, 'n': i, 'counted': i > 0, 'start': p.iso(start), 'tok_s': float(m[2]),
             'ttft_ms': int(m[1]), 'tokens': int(m[4]), 'same_text': ref.setdefault('p1', body) == body}
        if setting != 'main':
            pool = run('slm threads')
            for key, rx in (('waiting_us', r'redone, (\d+) us waiting'), ('wakes', r'(\d+) wakes'),
                            ('naps', r'(\d+) naps'), ('redone', r'(\d+) redone'),
                            ('caller_chunks', r'caller\s+: (\d+)'), ('cpu1', r'CPU 1\s+: (.*)')):
                f = re.search(rx, pool)
                r[key] = f and f[1].strip()
        r['temp'] = thermal(f'{setting} request {i}')
        rec['requests'].append(r)
        if r['tokens'] != 256:
            stop(f'{r["tokens"]} tokens')
        if not r['same_text']:
            stop('THE TEXT DIFFERS')
        if i:
            rates.append(r['tok_s'])
            ttft.append(r['ttft_ms'])
        else:
            print(f'  {setting}: not counted: {r["tok_s"]} tok/s, ttft {r["ttft_ms"]} ms', flush=True)
    if rates:
        print(f'  {setting}: {rates} mean {statistics.mean(rates):.3f}; ttft {ttft}', flush=True)
    run('slm close 0')
json.dump(ref, open(ref_path, 'w'), indent=1)
print(run('tasks'), flush=True)
run('clocks')
json.dump(rec, open(f'{name}.json', 'w'), indent=1)
print('temperatures', min(t for _, t, _ in rec['thermal']), '-', max(t for _, t, _ in rec['thermal']),
      'words', {w for *_, w in rec['thermal']}, flush=True)
print('DONE', flush=True)
for s in [sh] + keep:
    s.close()
