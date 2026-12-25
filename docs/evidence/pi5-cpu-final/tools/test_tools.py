#!/usr/bin/env python3
"""Off-board check of slmos_run.py, pios_run.py with board_loop.py, rules.py and summarize.py.

usage: test_tools.py <empty output directory>
The drivers run unchanged, with their real lengths and limits, but on a virtual clock and against a stub of the
board: a chip that warms under load and cools when idle, the answers of the SLM-OS shell (copied from
recorded sessions), and ssh, vcgencmd and llama-server for Pi OS. The last part counts late replies in recorded boots.
Not covered: the telnet connection, ssh, labctl and the power meter themselves."""
import glob
import io
import json
import os
import re
import runpy
import subprocess
import sys
import time
import urllib.request
from contextlib import redirect_stdout
from types import SimpleNamespace

HERE = os.path.dirname(os.path.abspath(__file__))
EV = os.path.abspath(f'{HERE}/../..')
sys.path[:0] = [HERE, f'{EV}/d1-power/tools']
import power_run  # noqa: E402
import rules  # noqa: E402

OUT = os.path.abspath(sys.argv[1])
REF = json.load(open(f'{EV}/cpu-par-1170/speed-pi-5-2/text.json'))['p1']
COMMIT = '0123456789abcdef'
real_run = subprocess.run
b = None  # the board of the running case


class Board:
    """Temperature: first order towards `idle` or the load's target. Everything else follows the case."""

    def __init__(self, start=41.0, idle=42.0, tau=50.0, load=None, bit_at=None, slow_at=None, step=None, late=None,
                 text=REF, sha=COMMIT[:9], uptime=None, banner=None):
        self.t, self.idle, self.tau, self.load = start, idle, tau, load or {1: 68, 2: 72}
        self.bit_at, self.slow_at, self.step, self.late = bit_at, slow_at, step, late or {}
        self.text, self.sha, self.banner = text, sha, banner
        self.now, self.target, self.word = 1.8e9, idle, '0x0'
        self.booted = self.now + 5 if uptime is None else self.now - uptime
        self.warm, self.lines, self.prompts, self.k = False, 0, 0, 1

    def sleep(self, s):
        self.now += s
        while s > 0:
            d = min(s, 1.0)
            self.t += (self.target - self.t) * d / self.tau
            s -= d
            if self.bit_at and self.t >= self.bit_at:
                self.word = '0x80000'

    def time(self):
        self.now += 1e-5
        return self.now

    def short(self):
        self.target = self.load[self.k]
        self.sleep(1.4)
        self.target = self.idle

    def prompt(self, decode, first):
        """One p1 request: (first token ms, decode ms); the chip is loaded meanwhile."""
        self.prompts += 1
        self.target = self.load[self.k]
        self.warm = self.t >= 48.2 or (self.warm and self.t > 39)
        if self.warm:
            decode *= 1.01  # the step of #1837
        if self.slow_at and self.t >= self.slow_at:
            decode *= 1.02
        if self.step and self.prompts >= self.step:
            decode *= 1.01
        in_first, in_decode = self.late.get(self.prompts, (0, 0))
        self.lines += in_first + in_decode
        first, decode = first + 101 * in_first, decode + 101 * in_decode + self.prompts % 3
        self.sleep((first + decode) / 1000)
        self.target = self.idle
        return first, decode


# ------------------------------------------------ SLM-OS shell
class Shell:
    def __init__(self, _ip):
        if b.now < b.booted + 14:
            b.sleep(1)
            raise OSError('no route')

    def close(self):
        pass

    def cmd(self, c, _limit=60):
        b.sleep(0.01)
        return f'{c}\n{self.answer(c)}slmos> '

    def answer(self, c):
        if c == 'uptime':
            s = int(b.now - b.booted)
            return f'Uptime: {s // 3600}:{s // 60 % 60:02}:{s % 60:02}\n'
        if c == 'thermal':
            b.sleep(0.05)
            return (f'SoC temperature: {b.t:.1f} C\nARM clock:       1500.0 MHz set, 1500.0 MHz measured, firmware maximum 2400.0 MHz\n'
                    f'Throttling:      {b.word} (now: none; since boot: none)\nSLM clock boost: off, 0 prompt(s)\n'
                    f'                 raises={b.prompts} restores={b.prompts} killed prompts=0 failed raises=0 failed restores=0\n')
        if c == 'kernel status':
            return f'running kernel: SLM-OS 0.4.0 (build 20261224100415, sha {b.sha})\nstaged image:   none\n'
        if c.startswith('slm load'):
            b.sleep(43.5)
            return '[slm] loaded handle=0  arch=llama  blocks=30 hidden=576 head=9/3\n'
        if c.startswith('slm launch'):
            b.k = int(c.split('--threads ')[1])
            return f'[slm] session=0 backend=CPU(--gpu cpu) threads={b.banner or b.k} sampler=greedy ctx=4096 seed=1\n'
        if c == 'slm reset 0':
            return 'Reset session 0\n'
        if c == 'slm close 0':
            return 'Closed session 0\n'
        if '"Hello"' in c:
            b.short()
            return 'text\n[slm] ttft=43 ms  decode=45.000 tok/s  total=1443 ms tokens=64 bytes=4 stop=max\n'
        if c.startswith('@prompt:'):
            first, d = b.prompt(5680 / b.k, 1340 / b.k)
            return (f'{b.text}[slm] ttft={first:.0f} ms  decode={255000 / d:.3f} tok/s  total={first + d:.0f} ms '
                    'tokens=256 bytes=1161 stop=max\n')
        raise AssertionError(c)


def console(lines, end):
    return ("SLM-OS Debug Shell\nType 'help' for available commands.\n\nslmos> \n"
            + '[WARN] mailbox: slow reply to tag 0x00030046, 101 ms\n' * lines
            + ('[INFO] shell-tcp: session 1 closed: reason=peer_fin heap_delta=0\n' if end else ''))


# ------------------------------------------------ Pi OS
def urlopen(_q, timeout=0):
    first, d = b.prompt(5490 / b.k, 847 / b.k)
    end = dict(content='', stop=True, timings=dict(prompt_n=64, prompt_ms=first, predicted_n=256, predicted_ms=d))
    return io.BytesIO(b'data: {"content":"text"}\n\ndata: ' + json.dumps(end).encode() + b'\n\n')


def reply(out='', rc=0):
    return SimpleNamespace(stdout=out, stderr='', returncode=rc)


def fake_run(a, **_kw):
    if a[0] == 'vcgencmd':
        b.sleep(0.005)
        return reply({'measure_temp': f"temp={b.t:.1f}'C", 'get_throttled': f'throttled={b.word}',
                      'measure_clock': 'frequency(0)=2400000000'}[a[1]] + '\n')
    c = a[-1]
    b.sleep(0.2)
    if a[0] == 'scp':
        return reply()
    if b.now < b.booted + 13:
        return reply('', 255)
    if c.startswith('cut'):
        return reply(f'{b.now - b.booted:.2f}\n')
    if c.startswith('uname'):
        return reply(f"6.12\ntemp={b.t:.1f}'C\nthrottled={b.word}\nfrequency(0)=1600000000\n")
    if c.startswith('nohup'):
        b.k = int(re.search(r'-t (\d)', c)[1])
        return reply('1234\n')
    if '--version' in c:
        return reply('version: 1.1.1-dev (build 12977, commit 1579b0254)')
    if c.startswith('sha256sum'):
        return reply('8030f04528538d47bda434f6f0bdf3952c40a58123e4d5e755332f23731a8684  model\n')
    if c.startswith('curl'):
        b.short()
        return reply()
    if c.startswith('cat ') and c.endswith('.jsonl'):
        return reply(open(f'{OUT}/board/{os.path.basename(c)}').read())
    if 'board_loop.py' in c:
        k, out = re.search(r'board_loop.py (\d) \S+ \S+/(\S+\.jsonl)', c).groups()
        os.makedirs(f'{OUT}/board', exist_ok=True)
        argv, sys.argv = sys.argv, ['board_loop.py', k, f'{HERE}/../../../../scripts/bench/prompts/p1.txt', f'{OUT}/board/{out}']
        try:
            runpy.run_path(f'{HERE}/board_loop.py')
            return reply()
        except SystemExit as e:
            return reply('', e.code)
        finally:
            sys.argv = argv
    return reply()


class Popen:
    def __init__(self, *_a, **_kw):
        self.stdin = SimpleNamespace(write=lambda _x: None, flush=lambda: None, close=lambda: None)
        self.stdout = SimpleNamespace(readline=lambda: f'{b.time():.6f}\n')

    def wait(self):
        pass


# ------------------------------------------------ one case
def drive(side, name, threads, lost_line=False, no_end=False, **case):
    """Run a driver and summarize.py. Returns (events, output of summarize.py)."""
    global b
    b = Board(**case)
    d = f'{OUT}/{side}-{name}'
    os.makedirs(f'{d}/power')
    boot = {'slmos': 'k1', 'pios': 'c1'}[side]
    keep = time.time, time.sleep, power_run.Shell, subprocess.run, subprocess.Popen, urllib.request.urlopen, sys.argv
    os.environ.update(BOARD='192.0.2.1', KNOWN='none')
    time.time, time.sleep, power_run.Shell = b.time, b.sleep, Shell
    sys.argv = [f'{side}_run.py', boot, d, *([COMMIT] if side == 'slmos' else []), *threads]
    if side == 'pios':
        subprocess.run, subprocess.Popen, urllib.request.urlopen = fake_run, Popen, urlopen
    try:
        with redirect_stdout(io.StringIO()):
            runpy.run_path(f'{HERE}/{side}_run.py')
    except SystemExit:
        pass
    finally:
        time.time, time.sleep, power_run.Shell, subprocess.run, subprocess.Popen, urllib.request.urlopen, sys.argv = keep
    ev = [json.loads(x) for x in open(f'{d}/{boot}-events.jsonl')]
    for i, w in enumerate(e for e in ev if e['kind'] == 'window'):
        with open(f'{d}/power/window-{i}.json', 'w') as f:
            json.dump(dict(since=w['since'], until=w['until'], coverage=1.0, mean_watts=2.8 if 'idle' in w['label'] else 5.8), f)
    if side == 'slmos':
        with open(f'{d}/k1-console.txt', 'w') as f:
            f.write(console(b.lines - lost_line, not no_end))
    s = real_run([sys.executable, '-B', f'{HERE}/summarize.py', d], capture_output=True, text=True)
    assert s.returncode == 0, s.stderr
    return ev, s.stdout


results = []


def check(side, name, want_stop=None, want=(), dont=(), threads=('1',), waited=False, **case):
    """want_stop: part of the reason for the stop, or None for a boot that must run to its end."""
    ev, text = drive(side, name, threads, **case)
    stop = next((e['why'] for e in ev if e['kind'] == 'stop'), None)
    good = (stop is None and ev[-1]['kind'] == 'done') if want_stop is None else bool(stop) and want_stop in stop
    good = good and all(re.search(x, text) for x in want) and not any(re.search(x, text) for x in dont)
    start = next((e for e in ev if e['kind'] == 'start-temperature'), None)
    if waited:
        good = good and start and start['waited_s'] > 5 and 40 <= start['temp'] <= 44
    at = f"{start['temp']:.1f} C after {start['waited_s']:.0f} s" if start else '-'
    print(f"{'PASS' if good else 'FAIL'}  {side:5} {name:22} start {at:19} {'stop: ' + stop if stop else 'ran to the end'}")
    results.append(bool(good))
    if not good:
        print(text)


N1, N2 = r'\n1 thread\(s\), n = 1', r'\n2 thread\(s\), n = 1'
for o in ('slmos', 'pios'):
    check(o, 'normal', want=[N1])
    check(o, 'two-settings', want=[N1, N2], threads=('1', '2'))
    check(o, 'bit-in-setting-2', 'throttle word 0x80000', want=[N1], dont=[N2], threads=('1', '2'), load={1: 68, 2: 90}, bit_at=78)
    check(o, 'bit-in-setting-1', 'throttle word 0x80000', dont=[N1, N2], threads=('1', '2'), load={1: 90, 2: 90}, bit_at=78)
    check(o, 'slow-when-hot', 't2: slowdown when hot', want=[N1, 'NOT COUNTED: slowdown when hot'], dont=[N2],
          threads=('1', '2'), load={1: 68, 2: 85}, slow_at=80)
    check(o, 'slow-but-cool', want=['NOT COUNTED: step inside'], dont=['when hot'], load={1: 68}, slow_at=65,
          want_stop='void twice')
    check(o, 'start-too-warm', want=[N1], waited=True, start=80.0, tau=150.0)
    check(o, 'start-too-cold', want=[N1], waited=True, start=30.0, idle=38.0)
    check(o, 'never-cools', 'start temperature', dont=[N1], start=52.0, idle=50.0)
    check(o, '55-not-reached', '55.0 C not reached', dont=[N1], load={1: 53})
    check(o, 'step-in-window', want=['NOT COUNTED: step inside the window', N1], step=15)

# late replies: {prompt: (before the first token, in the decode)}
FEW = {3: (1, 0), 12: (0, 1), 17: (0, 1)}
MANY = {3: (1, 0), 14: (0, 1), 15: (0, 1), 16: (0, 1), 18: (1, 1), 19: (0, 1)}
check('slmos', 'late', want=['3 by the times, 3 on the console: confirmed', N1], late=FEW)
check('slmos', 'late-when-hot', want=['7 by the times, 7 on the console: confirmed', N1], dont=['NOT COUNTED'], load={1: 82}, late=MANY)
check('slmos', 'late-hot-and-slow', 't1: slowdown when hot', want=['NOT COUNTED: slowdown when hot'], dont=[N1],
      load={1: 86}, late=FEW, slow_at=79)
check('slmos', 'line-missing', want=['3 by the times, 2 on the console: NOT CONFIRMED', 'without delays: not measured', N1],
      late=FEW, lost_line=True)
check('slmos', 'console-end-missing', want=['NOT CONFIRMED .gap: the end of the session', N1], late=FEW, no_end=True)
check('slmos', 'line-missing-when-hot', want=['NOT CONFIRMED', 'NOT COUNTED: slowdown when hot'], dont=[N1], load={1: 82},
      late=MANY, lost_line=True)
check('slmos', 'wrong-text', 'differs from the reference', text=REF.replace('memory', 'Memory', 1))
check('slmos', 'wrong-commit', 'the kernel is', sha='deadbeef0')
check('slmos', 'wrong-threads', 'launch with --threads 1', banner=3)
check('slmos', 'power-off-lost', 'no telnet', uptime=500)

ns = re.findall(r'^((?:HOT, HEAT_MIN|BOOT_SETTLE).* = .*)$', open(f'{HERE}/slmos_run.py').read(), flags=re.M)
same = len(ns) == 2 and all(any(f'{x}\n' in open(f'{HERE}/{f}').read() for f in ('pios_run.py', 'board_loop.py')) for x in ns)
print('PASS' if same else 'FAIL', ' the lengths and limits of the two drivers are the same')
results.append(same)

print('\nLate replies in recorded boots (2026-12-22 to 24), by the times and on the console:')
sets = {}
for f in sorted(glob.glob(f'{EV}/cpu-par-1170/speed-pi-5-2/*-telnet.txt') + glob.glob(f'{EV}/cpu-par-1170/pi-5-1-after-reseat/*-telnet.txt')
                + glob.glob(f'{EV}/pi5-cpu-final/default-3-merged/*-telnet.txt')):
    boot, folder = os.path.basename(f)[:-11], os.path.basename(os.path.dirname(f))
    sets.setdefault((folder, 'main' in boot), {})[boot] = (
        rules.prompt_times(open(f).read()), open(f.replace('-telnet', '-console'), errors='replace').read())
for (folder, _), boots in sorted(sets.items()):
    base = rules.smallest(t for t, _ in boots.values())
    seen = {g: sum(len(t.get(g, [])) for t, _ in boots.values()) for g in base}
    for boot, (t, con) in boots.items():
        (n, odd), (lines, gap) = rules.boot_late(t, base), rules.console_late(con)
        equal, rare = n == lines and not gap and not odd, sum(seen[g] < 4 for g in t)
        print(f'  {folder} {boot}: {n} / {lines} {"equal" if equal else "not confirmed"}'
              + (f'; {rare} of {len(t)} kinds of time seen fewer than 4 times' if rare else ''))
        if folder == 'speed-pi-5-2':
            results.append(equal)
print(f'\n{sum(results)} of {len(results)} checks passed')
sys.exit(sum(results) != len(results))
