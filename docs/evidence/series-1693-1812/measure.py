#!/usr/bin/env python3
"""#1693 part 1 against part 2, one boot. usage: board4.py upload <ip> <log> | measure <ip> <log> [<decode base ms> <ttft base ms>]

Without a base (the boots that give it) no delays are counted."""
import os, re, statistics as st, sys, time

REPO = os.environ.setdefault('REPO', '.')     # a checkout of this repository
sys.path.insert(0, f'{REPO}/docs/evidence/d1-power/tools')
import power_run as p
mode, ip, path = sys.argv[1:4]
BASE = tuple(int(x) for x in sys.argv[4:6])     # per board, PLAN.md S2
assert len(BASE) in (0, 2), __doc__
L = open(path, 'a')


def say(t):
    print(t, flush=True); L.write(t.replace(ip, '<board>') + '\n'); L.flush()


if mode == 'upload':
    f = f'{REPO}/docs/evidence/cpu-clock-1544/tools/pi_decode.py'
    ns = {'__file__': f, '__name__': 'pi_decode'}
    exec(compile(open(f).read().rsplit('\nmain()', 1)[0], 'pi_decode', 'exec'), ns)
    ns['wait_shell'](ip); time.sleep(2); t = time.time()
    ns['upload'](ip); say(f'uploaded in {time.time() - t:.0f} s'); sys.exit()

sh = p.Shell(ip)


def cmd(c, limit=300):
    out = sh.cmd(c, limit)
    L.write(f'>>> {p.iso(time.time())} {c}\n{out}\n'.replace(ip, '<board>')); L.flush()
    return out


time.sleep(5)
for c in ('kernel status', 'cpu', 'clocks'):     # a Pi 5 has no `clocks fixed`: the rate is logged
    print(cmd(c)[-900:], flush=True)


def therm():
    t = cmd('thermal')
    return re.search(r'temperature: ([\d.]+)', t)[1] + ' C, ' + re.search(r'Throttling:\s+(.*)', t)[1].strip()


before = therm()
for c in ('bench context 1 1000', 'bench ipc same 1000', 'bench ipc cross 1000'):
    v = []
    for i in range(10):
        out = cmd(c)
        if 'Result: ok' not in out and 'Result: OK' not in out:
            say(f'NOT OK {c}: {out[-200:]}')
        m = re.search(r'(?i)mean[^\d]*([\d.]+)', out)
        v.append(float(m[1])) if m else say(f'no mean in: {out}')
    cmd('clocks')
    if v:
        say(f'RESULT {c}: {v} median {st.median(v):.0f} min {min(v):.0f} max {max(v):.0f}')
cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu')
dec, ttft, texts = [], [], set()
for i in range(7):
    cmd('slm reset 0')
    out = cmd(f'@prompt:{p.P1}:256', 600)
    m = p.STATS.search(out)
    dec.append(int(m[3]) - int(m[1])); ttft.append(int(m[1])); texts.add(out.split('[slm] ttft')[0])
steps = 'no base' if not BASE else sum(round((x - b) / 100) for v, b in zip((dec, ttft), BASE) for x in v if x >= b + 80)
if any(20 < min(v) - b < 80 for v, b in zip((dec, ttft), BASE)):
    say('REPORT, DO NOT COUNT: the fastest request is slower than the base by less than a delay')
say(f'RESULT decode_ms {dec} ttft {ttft} base {BASE} delay-steps {steps} texts {len(texts)} | before {before} | after {therm()}')
cmd('clocks')
sh.s.sendall(b'shutdown\r\n'); time.sleep(5)
say('done')
