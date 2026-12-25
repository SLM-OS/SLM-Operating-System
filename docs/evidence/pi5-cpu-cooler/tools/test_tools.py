#!/usr/bin/env python3
"""Off-board check of slmos_run.py, pios_run.py with board_loop.py, rules.py and summarize.py.

usage: test_tools.py <empty output directory>
The drivers run unchanged, with their real lengths and limits, but on a virtual clock and against a stub of the
board: a chip that warms under load and cools when idle, the answers of the SLM-OS shell (copied from
recorded sessions), and ssh, vcgencmd and llama-server for Pi OS. The values of config.json come from here (CONFIG).
Recorded boots are in check_rules.py. Not covered: the telnet connection, ssh, labctl, the power meter and the fan."""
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

OUT = os.path.abspath(sys.argv[1])
REF = json.load(open(f'{EV}/cpu-par-1170/speed-pi-5-2/text.json'))['p1']
COMMIT = '0123456789abcdef'
CONFIG = dict(settled=True, cooling=dict(slmos='stub', pios='stub'), start_low=40.0, start_high=44.0, preheat_s=0, cool=None,
              heat_s=60, window_s=70, probe=[['idle', 90], [1, 60], [4, 60], [1, 60], ['idle', 60], [1, 30]])
real_run = subprocess.run
b = None  # the board of the running case


class Board:
    """Temperature: first order towards `idle` or the load's target. Everything else follows the case."""

    def __init__(self, start=41.0, idle=42.0, tau=50.0, load=None, bit_at=None, slow_at=None, step=None, late=None,
                 slow_from=None, slow_by=0.02, text=REF, sha=COMMIT[:9], uptime=None, banner=None, warm_by=0.01, decode=None, late_ms=101):
        self.warm_by, self.decode, self.late_ms = warm_by, decode, late_ms
        self.t, self.idle, self.tau, self.load = start, idle, tau, load or {1: 68, 2: 71, 3: 73, 4: 74}
        self.bit_at, self.slow_at, self.step, self.late = bit_at, slow_at, step, late or {}
        self.slow_from, self.slow_by = slow_from, slow_by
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
            decode *= 1 + self.warm_by  # the step of #1837
        if (self.slow_at and self.t >= self.slow_at) or (self.slow_from and self.prompts >= self.slow_from):
            decode *= 1 + self.slow_by
        if self.step and self.prompts >= self.step:
            decode *= 1.01
        in_first, in_decode = self.late.get(self.prompts, (0, 0))
        self.lines += in_first + in_decode
        first, decode = first + self.late_ms * in_first, decode + self.late_ms * in_decode + self.prompts % 3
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
            first, d = b.prompt(b.decode or 5680 / b.k, 1340 / b.k)
            return (f'{b.text}[slm] ttft={first:.0f} ms  decode={255000 / d:.3f} tok/s  total={first + d:.0f} ms '
                    'tokens=256 bytes=1161 stop=max\n')
        raise AssertionError(c)


def console(lines, end, other=0, clock=0):
    """clock: how many of the lines have the tag of the clock query."""
    return ("SLM-OS Debug Shell\nType 'help' for available commands.\n\nslmos> \n"
            + '[WARN] mailbox: slow reply to tag 0x00030046, 101 ms\n' * (lines - clock)
            + '[WARN] mailbox: slow reply to tag 0x00030004, 101 ms\n' * clock
            + '[WARN] mailbox: slow reply to tag 0x00030006, 102 ms\n' * other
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
    if a[0] == 'sh':
        return reply('2500\n75\n')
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
        k, out, heat, length = re.search(r'board_loop.py (\d) \S+ \S+/(\S+\.jsonl) (\S+) (\S+)$', c).groups()
        os.makedirs(f'{OUT}/board', exist_ok=True)
        argv, sys.argv = sys.argv, ['board_loop.py', k, f'{HERE}/../../../../scripts/bench/prompts/p1.txt', f'{OUT}/board/{out}', heat, length]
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
def drive(side, name, threads, lost_line=False, no_end=False, other=0, clock=0, config=None, **case):
    """Run a driver and summarize.py. Returns (events, output of summarize.py)."""
    global b
    b = Board(**case)
    d = f'{OUT}/{side}-{name}'
    os.makedirs(f'{d}/power')
    boot = {'slmos': 'k1', 'pios': 'c1'}[side]
    keep = time.time, time.sleep, power_run.Shell, subprocess.run, subprocess.Popen, urllib.request.urlopen, sys.argv
    with open(f'{d}/config.json', 'w') as f:
        json.dump({**CONFIG, **(config or {})}, f)
    os.environ.update(BOARD='192.0.2.1', KNOWN='none', CONFIG=f'{d}/config.json')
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
            f.write(console(b.lines - lost_line, not no_end, other, clock))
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


N1, N2, N3, N4 = (rf'\n{k} thread\(s\), n = 1' for k in range(1, 5))
ALL = ('1', '2', '3', '4')
for o, second in (('slmos', 11), ('pios', 12)):  # second: number of the window's second request (heat phase: 9 and 10 prompts)
    check(o, 'normal', want=[N1])
    check(o, 'all-settings', want=[N1, N2, N3, N4], dont=['NOT COUNTED', 'CONSPICUOUS'], threads=ALL)
    check(o, 'all-settings-preheated', want=[N1, N2, N3, N4], dont=['NOT COUNTED'], threads=ALL, config=dict(preheat_s=60))
    check(o, 'bit-in-setting-2', 'throttle word 0x80000', want=[N1], dont=[N2], threads=('1', '2'), load={1: 68, 2: 90}, bit_at=78)
    check(o, 'bit-in-preheating', 'throttle word 0x80000', dont=[N1], load={1: 68, 4: 110}, bit_at=78, config=dict(preheat_s=60))
    check(o, 'slow-when-hot', 't2: slowdown when hot', want=[N1, 'NOT COUNTED: slowdown when hot'], dont=[N2],
          threads=('1', '2'), load={1: 68, 2: 85}, slow_at=80)
    check(o, 'slow-early-when-hot', 't1: slowdown when hot', want=['NOT COUNTED: slowdown when hot'], dont=[N1],
          load={1: 88}, slow_from=second)
    check(o, 'slow-early-but-cool', want=['NOT COUNTED: slowdown: ', 'CONSPICUOUS', N1], dont=['when hot'], slow_from=second)
    check(o, 'slow-but-cool', 'void twice', want=['NOT COUNTED: slowdown: '], dont=['when hot', N1], load={1: 68}, slow_at=65)
    check(o, 'cools-in-window', 'void twice', want=['NOT COUNTED: .* C at'], dont=[N1], load={1: 47}, config=dict(cool=50))
    check(o, 'start-too-warm', want=[N1], waited=True, start=80.0, tau=150.0)
    check(o, 'start-too-cold', want=[N1], waited=True, start=30.0, idle=38.0)
    check(o, 'never-cools', 'start temperature', dont=[N1], start=52.0, idle=50.0)
    check(o, 'step-in-window', want=['NOT COUNTED: ', N1], step=15)
    check(o, 'probe', dont=['thread.s., n'], threads=('probe',))

# late replies: {prompt: (before the first token, in the decode)}
FEW = {3: (1, 0), 12: (0, 1), 17: (0, 1)}
MANY = {3: (1, 0), 14: (0, 1), 15: (0, 1), 16: (0, 1), 18: (1, 1), 19: (0, 1)}
check('slmos', 'late', want=['3 by the times, 3 on the console, 0 more for other tags: confirmed', N1], late=FEW)
check('slmos', 'late-other-tag', want=['3 by the times, 3 on the console, 2 more for other tags: confirmed', N1], late=FEW, other=2)
check('slmos', 'late-clock-query', want=['3 by the times, 3 on the console, 0 more for other tags: confirmed', N1], late=FEW, clock=2)
# as k1 and k2: the first prompts of the preheating set the base (2904 ms), the later ones are 1.5 % slower, and two of those have two late replies
# of 103 ms: 249.6 and 251.6 ms over the base. The limit before (12 ms + 1.2 %) ended at 248.8 ms; the later prompts without late replies fit both.
check('slmos', 'two-late-above-fast-start', want=['4 by the times, 4 on the console, 0 more for other tags: confirmed', N4], dont=['NOT COUNTED'],
      threads=('4',), config=dict(preheat_s=60), decode=2904.0, warm_by=0.015, late_ms=103, late={30: (0, 2), 35: (0, 2)})
check('slmos', 'late-when-hot', want=['7 by the times, 7 on the console, 0 more for other tags: confirmed', N1], dont=['NOT COUNTED'],
      load={1: 82}, late=MANY)
check('slmos', 'late-hot-and-slow', 't1: slowdown when hot', want=['NOT COUNTED: slowdown when hot'], dont=[N1],
      load={1: 86}, late=FEW, slow_at=79)
check('slmos', 'slow-like-late-replies', want=['0 on the console, 0 more for other tags: NOT CONFIRMED', 'NOT COUNTED: slowdown'], dont=[N1],
      slow_from=11, slow_by=101 / 5737)
check('slmos', 'line-missing', want=['3 by the times, 2 on the console, 0 more for other tags: NOT CONFIRMED',
                                     'without delays: not measured', N1], late=FEW, lost_line=True)
check('slmos', 'console-end-missing', want=['NOT CONFIRMED .gap: the end of the session', N1], late=FEW, no_end=True)
check('slmos', 'line-missing-when-hot', want=['NOT CONFIRMED', 'NOT COUNTED: slowdown when hot'], dont=[N1], load={1: 82},
      late=MANY, lost_line=True)
check('slmos', 'wrong-text', 'differs from the reference', text=REF.replace('memory', 'Memory', 1))
check('slmos', 'wrong-commit', 'the kernel is', sha='deadbeef0')
check('slmos', 'wrong-threads', 'launch with --threads 1', banner=3)
check('slmos', 'power-off-lost', 'no telnet', uptime=500)

# the values of config.json that are still open stop a counted boot before it touches the board
for o in ('slmos', 'pios'):
    for name, change in (('band-not-set', dict(start_low=None)), ('not-settled', dict(settled=False))):
        path = f'{OUT}/{o}-{name}.json'
        with open(path, 'w') as f:
            json.dump({**CONFIG, **change}, f)
        r = real_run([sys.executable, '-B', f'{HERE}/{o}_run.py', 'x1', OUT, *([COMMIT] if o == 'slmos' else []), '1'], capture_output=True,
                     text=True, env={**os.environ, 'CONFIG': path})
        results.append(r.returncode == 1 and 'config.json: not set' in r.stderr)
        print('PASS' if results[-1] else 'FAIL', f' {o:5} {name}')


def constant(f, name):
    return re.findall(rf'^(?:.*, )?{name}\b[^=\n]*= .*$', open(f'{HERE}/{f}').read(), flags=re.M)


same = (constant('slmos_run.py', 'BOOT_SETTLE') == constant('pios_run.py', 'BOOT_SETTLE') != []
        and 'EVERY = 20.0\n' in open(f'{HERE}/slmos_run.py').read() and 'EVERY, TAIL = 20.0, 5 ' in open(f'{HERE}/board_loop.py').read()
        and re.search(r'^TAIL = 5 ', open(f'{HERE}/rules.py').read(), flags=re.M))
print('PASS' if same else 'FAIL', ' the lengths of the two drivers are the same')
results.append(bool(same))
print(f'\n{sum(results)} of {len(results)} checks passed')
sys.exit(sum(results) != len(results))
