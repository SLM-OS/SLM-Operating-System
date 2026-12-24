#!/usr/bin/env python3
"""One cold boot of SLM-OS: the thread counts in turn, with the steps and limits of pios_run.py.

usage: slmos_run.py <boot> <outdir> <commit> <threads>...      (environment: BOARD=<address>)
Start it before the power-on, with a serial capture running that ends at `session 1 closed`. The model is
on the card (/mnt/files/smol.gguf). Everything goes through one telnet session. Writes the same files as pios_run.py, with
the host's clock: <boot>-events.jsonl, <boot>-t<K>.jsonl (t<K>r for a repeated window), and
<boot>-telnet.txt with every command and answer. It reads no power. On a throttle word other than 0x0 or
any other failure it stops and leaves the board up. The shutdown is a separate step.

The times alone decide here which requests had a late firmware reply. The console is checked against them after
the boot (summarize.py)."""
import json
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, f'{HERE}/../../d1-power/tools']
import power_run as p  # noqa: E402
import rules  # noqa: E402

IP = os.environ['BOARD']
boot, outdir, commit, threads = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4:]
BOOT_SETTLE, SETTLE, IDLE, LOW, HIGH, WAIT = 90, 20, 75, 40.0, 44.0, 300
HOT, HEAT_MIN, HEAT_MAX, WINDOW, EVERY = 55.0, 60.0, 300.0, 70.0, 20.0
P1 = f'@prompt:{p.P1}:256'
SHORT = 'slm prompt 0 --raw --max 64 "Hello"'
REF = json.load(open(f'{HERE}/../../cpu-par-1170/speed-pi-5-2/text.json'))['p1']
tel = open(f'{outdir}/{boot}-telnet.txt', 'a')
ev = open(f'{outdir}/{boot}-events.jsonl', 'a')


def put(**kw):
    ev.write(json.dumps(dict(boot=boot, at=p.iso(time.time()), **kw)) + '\n')
    ev.flush()
    print(boot, p.iso(time.time()), kw, flush=True)


def stop(why):
    put(kind='stop', why=why.replace(IP, '<board>'))
    if sh:
        sh.close()  # ends the serial capture
    sys.exit(1)


def run(c, limit=60):
    t0 = time.time()
    label = c.replace(p.REPO + '/', '')
    try:
        text = sh.cmd(c, limit)
    except (SystemExit, OSError) as e:
        stop(f'no answer to {label[:60]}: {e}')
    tel.write(f'##### {p.iso(t0)} {label}\n{text}\n'.replace(IP, '<board>'))
    tel.flush()
    return text


def reading(when, sink=None):
    """One `thermal`. Goes to the setting's rows (sink) or to the events; stops at any throttle bit."""
    t0 = time.time()
    text = run('thermal')
    t, w = re.search(r'SoC temperature: ([\d.]+)', text), re.search(r'Throttling:\s+(0x[0-9a-fA-F]+)', text)
    clock, boost = re.search(r'ARM clock:\s+(.*)', text), re.search(r'raises=.*', text)
    if not t or not w:
        stop(f'thermal {when}: {text[:300]}')
    r = dict(temp=float(t[1]), word=w[1], clock=clock and clock[1].strip(), boost=boost and boost[0].strip(),
             took_ms=round((time.time() - t0) * 1000, 1))
    if sink is None:
        put(kind='state', tag=when, **r)
    else:
        sink(kind='reading', when=when, t=t0, **r)
    if r['word'] != '0x0':
        stop(f"throttle word {r['word']} at {when}")
    return r['temp']


def idle(label):
    time.sleep(SETTLE - 5)
    reading(f'{label} start')
    time.sleep(5)
    a = time.time()
    time.sleep(IDLE)
    put(kind='window', label=label, since=p.iso(a), until=p.iso(time.time()))
    return reading(f'{label} end')


def start_temperature(temp):
    t0 = time.time()
    while not LOW <= temp <= HIGH:
        if time.time() - t0 > WAIT:
            stop(f'start temperature {temp} not in {LOW}-{HIGH} after {WAIT} s')
        if temp < LOW:  # one short prompt at a time; too warm: just wait
            run('slm reset 0')
            if not p.STATS.search(run(SHORT)):
                stop('short prompt failed')
        time.sleep(10)
        temp = reading('waiting for the start temperature')
    put(kind='start-temperature', temp=temp, waited_s=round(time.time() - t0, 1))


def load(k, name):
    """The steps of board_loop.py: heat phase and counted window without a pause. Returns the rows."""
    f, rows = open(f'{outdir}/{boot}-{name}.jsonl', 'w'), []

    def row(**kw):
        rows.append(kw)
        f.write(json.dumps(kw) + '\n')
        f.flush()

    def request(phase, n):
        t0 = time.time()
        if 'Reset session 0' not in run('slm reset 0'):
            stop('slm reset failed')
        text = run(P1)
        t1 = time.time()
        m = p.STATS.search(text)
        if not m:
            stop('no stats line: ' + text[-200:])
        body = re.sub(r'\[slm\] ttft.*', '', text.split('\n', 1)[1], flags=re.S)
        row(kind='request', phase=phase, n=n, t_start=t0, t_end=t1, prompt_ms=int(m[1]), tokens=int(m[4]),
            decode_ms=round((int(m[4]) - 1) * 1000 / float(m[2]), 1), total_ms=int(m[3]), text=body)
        if int(m[4]) != 256 or body != REF:
            stop(f'the text differs from the reference ({m[4]} tokens), {phase} {n}')

    t0, n, hot = time.time(), 0, False
    while True:
        hot = reading(f'heat {n + 1}', row) >= HOT or hot
        spent = time.time() - t0
        if hot and spent >= HEAT_MIN:
            break
        if not hot and spent > HEAT_MAX:
            stop(f'{name}: {HOT} C not reached in {HEAT_MAX:.0f} s')
        n += 1
        request('heat', n)
    reading('before window', row)
    t0 = read = time.time()
    n = 0
    while time.time() - t0 < WINDOW:
        if time.time() - read >= EVERY:
            read = time.time()
            reading(f'window, after {n}', row)
        n += 1
        request('window', n)
    t1 = time.time()
    reading('after window', row)
    row(kind='window', threads=int(k), t_start=t0, t_end=t1, requests=n)
    put(kind='window', label=f'{name}/decode', since=p.iso(t0), until=p.iso(t1), requests=n)
    return rows


def setting(k, name, first):
    text = run(f'slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu --threads {k}')
    m = re.search(r'\[slm\] session=(\d+).*', text)
    if not m or m[1] != '0' or f' threads={k} ' not in m[0]:
        stop(f'launch with --threads {k}: {text[-300:]}')
    put(kind='launch', label=name, banner=m[0].strip())
    temp = idle(f'{name}/idle-pre')
    if first:
        start_temperature(temp)
    rows = load(k, name)
    idle(f'{name}/idle-post')
    rules.mark_late(rows)
    put(kind='late', label=name, decode=[r['late_decode'] for r in rows if 'late_decode' in r])
    if (why := rules.throttled(rows)):
        stop(f'{name}: {why}')
    run('slm close 0')
    return rules.void(rows)


sh = None
put(kind='cooling', text='pi-5-2, bare chip: no heatsink, no fan; 27 W supply')
t0 = time.time()
while True:
    try:
        sh = p.Shell(IP)
        h, m, s = map(int, re.search(r'Uptime: (\d+):(\d+):(\d+)', sh.cmd('uptime', 10)).groups())
        up = h * 3600 + m * 60 + s
        if up < time.time() - t0 + 5:  # booted after this driver was started
            break
        print('still the boot before', flush=True)
        sh.close()
        time.sleep(5)
    except (OSError, SystemExit):
        time.sleep(1)
    sh = None
    if time.time() - t0 > 240:
        stop('no telnet in 240 s')
put(kind='up', uptime_s=up, booted_at=p.iso(time.time() - up))
time.sleep(max(0, BOOT_SETTLE - up))
reading('boot')
sha = re.search(r'sha (\w+)', run('kernel status'))
put(kind='check', commit=sha and sha[1])
if not sha or not commit.startswith(sha[1]):
    stop(f'the kernel is {sha and sha[1]}, not {commit}')
if 'loaded handle=0' not in run('slm load /mnt/files/smol.gguf', 120):
    stop('model did not load')
for i, k in enumerate(threads):
    for name in (f't{k}', f't{k}r'):  # a void window is repeated once, at once
        why = setting(k, name, first=i == 0 and not name.endswith('r'))
        put(kind='verdict', label=name, void=why)
        if why is None:
            break
    else:
        stop(f'{name}: void twice')
reading('end')
put(kind='done')
sh.close()
