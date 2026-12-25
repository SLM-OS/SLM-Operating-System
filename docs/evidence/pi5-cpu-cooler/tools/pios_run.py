#!/usr/bin/env python3
"""One cold boot of Pi OS: waits for ssh, checks the board, then the thread counts in turn.

usage: pios_run.py <boot> <outdir> <threads>... | probe      (environment: BOARD=<address>, KNOWN=<known_hosts file>)
Started after power_on. Writes <boot>-events.jsonl (windows in the host's clock, board clock
offsets), <boot>-t<K>.jsonl (board_loop.py's lines, board clock; t<K>r for a repeated
window, t<K>-pre for the preheating) and <boot>-state.txt. "probe" runs the steps of config.json instead. It reads no power. On a throttle word other than 0x0 or any other failure it stops and leaves the
board up. The shutdown is a separate step."""
import json
import os
import re
import subprocess
import sys
import time
from datetime import datetime, timezone

import config
from rules import judge

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(f'{HERE}/../../../..')
IP, KNOWN = os.environ['BOARD'], os.environ['KNOWN']
boot, outdir, threads = sys.argv[1], sys.argv[2], sys.argv[3:]
OPT = ['-o', 'BatchMode=yes', '-o', 'ConnectTimeout=10', '-o', f'UserKnownHostsFile={KNOWN}',
       '-o', 'StrictHostKeyChecking=accept-new', '-o', 'ServerAliveInterval=20']
BOOT_SETTLE, SETTLE, IDLE, WAIT = 90, 20, 75, 300
PROBE = threads == ['probe']
CFG = config.load('pios', PROBE)
LOW, HIGH = CFG.start_low, CFG.start_high
SERVER, MODEL = '~/d1/llama.cpp/build/bin/llama-server', '~/d1/SmolLM2-135M-Instruct.Q4_K_M.gguf'
SHA = '8030f04528538d47bda434f6f0bdf3952c40a58123e4d5e755332f23731a8684'
T = '/tmp/pi5final'
ev = open(f'{outdir}/{boot}-events.jsonl', 'a')
st = open(f'{outdir}/{boot}-state.txt', 'a')


def iso(t):
    return datetime.fromtimestamp(t, timezone.utc).isoformat(timespec='milliseconds').replace('+00:00', 'Z')


def put(**kw):
    ev.write(json.dumps(dict(boot=boot, at=iso(time.time()), **kw)) + '\n')
    ev.flush()
    print(boot, iso(time.time()), {k: v for k, v in kw.items()}, flush=True)


def stop(why):
    put(kind='stop', why=why)
    sys.exit(1)


def ssh(c, ok=(0,), quiet=False):
    r = subprocess.run(['ssh', *OPT, f'pi@{IP}', c], stdin=subprocess.DEVNULL, capture_output=True, text=True)
    if r.returncode not in ok:
        if quiet:
            return None
        stop(f'ssh {c[:60]!r}: {r.returncode} {r.stderr[-300:]}')
    return r.stdout


STATE = r'''uname -r; vcgencmd measure_temp; vcgencmd get_throttled; vcgencmd measure_clock arm
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq
cut -d" " -f1 /proc/uptime; cat /proc/loadavg; for f in /sys/class/hwmon/hwmon*/fan1_input; do echo "fan $(cat $f 2>/dev/null)"; done
top -bn1 | sed -n '7,12p' '''


def state(tag):
    t = ssh(STATE)
    st.write(f'##### {iso(time.time())} {tag}\n{t}\n')
    st.flush()
    temp, word = float(re.search(r'temp=([\d.]+)', t)[1]), re.search(r'throttled=(\S+)', t)[1]
    put(kind='state', tag=tag, temp=temp, word=word)
    if word != '0x0':
        stop(f'throttle word {word} at {tag}')
    return temp, t


def offset():
    """Board clock minus host clock at the fastest of 6 round trips, and half that round trip."""
    p = subprocess.Popen(['ssh', *OPT, f'pi@{IP}', 'while read x; do date +%s.%N; done'],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    best = None
    for _ in range(6):
        a = time.time()
        p.stdin.write('\n')
        p.stdin.flush()
        b = float(p.stdout.readline())
        c = time.time()
        if best is None or (c - a) / 2 < best[1]:
            best = (b - (a + c) / 2, (c - a) / 2)
    p.stdin.close()
    p.wait()
    return best


def idle(label):
    time.sleep(SETTLE - 5)
    state(f'{label} start')
    time.sleep(5)
    a = time.time()
    time.sleep(IDLE)
    put(kind='window', label=label, since=iso(a), until=iso(time.time()))
    return state(f'{label} end')[0]


def start_temperature(temp):
    t0 = time.time()
    while not LOW <= temp <= HIGH:
        if time.time() - t0 > WAIT:
            stop(f'start temperature {temp} not in {LOW}-{HIGH} after {WAIT} s')
        if temp < LOW:  # one short prompt at a time; too warm: just wait
            ssh('curl -sf 127.0.0.1:8080/completion -d \'{"prompt":"Hello","n_predict":64,"ignore_eos":true}\' > /dev/null')
        time.sleep(10)
        temp = state('waiting for the start temperature')[0]
    put(kind='start-temperature', temp=temp, waited_s=round(time.time() - t0, 1))


def serve(k, name):
    """Start the server; returns its process id."""
    return ssh(f'nohup {SERVER} -m {MODEL} -c 4096 -t {k} --host 127.0.0.1 --port 8080 > {T}/server-{name}.log 2>&1 < /dev/null & '
               'echo $!; for i in $(seq 60); do curl -sf 127.0.0.1:8080/health > /dev/null && exit 0; sleep 1; done; exit 1').strip()


def end(pid, name):
    st.write(ssh(f'cat {T}/server-{name}.log | grep -iE "system_info|n_threads|error|warn"', ok=(0, 1)) + '\n')
    ssh(f'kill {pid}; for i in $(seq 20); do kill -0 {pid} 2>/dev/null || exit 0; sleep 0.5; done; exit 1')


def load(k, name, heat, window):
    """board_loop.py on the board; returns its rows."""
    p = subprocess.run(['ssh', *OPT, f'pi@{IP}', f'python3 -I {T}/board_loop.py {k} {T}/p1.txt {T}/{name}.jsonl {heat} {window}'],
                       stdin=subprocess.DEVNULL, capture_output=True, text=True)
    lines = ssh(f'cat {T}/{name}.jsonl')
    with open(f'{outdir}/{boot}-{name}.jsonl', 'w') as f:
        f.write(lines)
    rows = [json.loads(x) for x in lines.splitlines()]
    if p.returncode:
        stop(f'board_loop {name}: exit {p.returncode} {rows[-1:]} {p.stderr[-200:]}')
    return rows


def setting(k, name, first):
    pid = serve(k, name)
    temp = idle(f'{name}/idle-pre')
    if first:
        start_temperature(temp)
    if CFG.preheat_s:
        end(pid, name)
        pid = serve(4, f'{name}-pre')
        load(4, f'{name}-pre', CFG.preheat_s, 0)
        end(pid, f'{name}-pre')
        pid = serve(k, name)
    o1 = offset()
    rows = load(k, name, CFG.heat_s, CFG.window_s)
    o2 = offset()
    off, w = (o1[0] + o2[0]) / 2, rows[-1]
    put(kind='window', label=f'{name}/decode', since=iso(w['t_start'] - off), until=iso(w['t_end'] - off), requests=w['requests'],
        board_minus_host_s=[o1, o2])
    idle(f'{name}/idle-post')
    end(pid, name)
    return judge(rows, CFG.cool)


def probe():
    pid, k = serve(1, 'probe'), 1
    for i, (what, seconds) in enumerate(CFG.probe):
        put(kind='step', label=f'p{i}', what=what, seconds=seconds)
        if what == 'idle':
            for _ in range(seconds // 30):
                time.sleep(30)
                state(f'p{i} idle')
            continue
        if what != k:
            end(pid, 'probe')
            pid, k = serve(what, 'probe'), what
        load(k, f'p{i}-t{k}', seconds, 0)
        state(f'p{i} end')
    end(pid, 'probe')


put(kind='cooling', text=CFG.cooling, config=CFG.values)
t0 = time.time()
while ssh('true', quiet=True) is None:
    if time.time() - t0 > 240:
        stop('no ssh in 240 s')
    time.sleep(2)
up = float(ssh('cut -d" " -f1 /proc/uptime'))
put(kind='up', uptime_s=up, booted_at=iso(time.time() - up))
time.sleep(max(0, BOOT_SETTLE - up))
state('boot')
build = ssh(f'{SERVER} --version 2>&1').strip()
sha = ssh(f'sha256sum {MODEL}').split()[0]
others = ssh('pgrep -a llama', ok=(0, 1)).strip()
put(kind='check', build=build, model_sha256=sha, other_llama=others)
if '1579b025' not in build or sha != SHA or others:
    stop('build, model or another llama process')
ssh(f'mkdir -p {T}')
r = subprocess.run(['scp', '-q', *OPT, f'{HERE}/board_loop.py', f'{REPO}/scripts/bench/prompts/p1.txt', f'pi@{IP}:{T}/'],
                   capture_output=True, text=True)
if r.returncode:
    stop('scp: ' + r.stderr[-300:])
if PROBE:
    probe()
    threads = []
for i, k in enumerate(threads):
    for name in (f't{k}', f't{k}r'):  # a void window is repeated once, at once
        verdict, why = setting(k, name, first=i == 0 and not name.endswith('r'))
        put(kind='verdict', label=name, verdict=verdict, why=why)
        if verdict == 'throttled':
            stop(f'{name}: {why}')
        if verdict is None:
            break
    else:
        stop(f'{name}: void twice')
st.write('##### kernel messages\n' + ssh('dmesg 2>/dev/null | grep -iE "volt|thrott|firmware|mmc.*error" | tail -20', ok=(0, 1)))
st.flush()
state('end')
put(kind='done')
