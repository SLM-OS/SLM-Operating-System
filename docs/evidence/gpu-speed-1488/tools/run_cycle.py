#!/usr/bin/env python3
"""One boot of the #1488 baseline: speed series, energy windows, output check.

usage: run_cycle.py slmos <ip> <cycle> [qwen llama]
       run_cycle.py linux <ip> <cycle> [qwen llama]
       run_cycle.py auto <ip> <cycle>    SLM-OS in the default clock mode, after slmos
       run_cycle.py linux-again <ip> <cycle> llama|ollama qwen|llama <attempt> <window...>
FIXED_1488=1 SHA_1488=<sha>: for images with the clock governor (#39). Checks the
image, gives `clocks fixed` first and reads `clocks` before and after every
series and energy run into clock-checks.jsonl.
Run by hand after the board is up (METHOD.md). Writes, in ../baseline/raw/
or $RAW_1488:
  windows.jsonl        every power window: label, cycle, since, until (UTC, host clock)
  slmos-<c>.txt        SLM-OS shell log, linux-<c>-<model>.{server,ollama}.jsonl
  state-<os>-<c>.txt   clocks, power mode and temperatures around each part
  gputemp-<c>.txt      Linux: "epoch-seconds millidegrees" of the GPU, once a second
                       (SLM-OS reads `thermal` before and after every request)
Reads no power: the windows go to labctl power_samples afterwards. Reuses D1's
power_run.py for the shell, the clock offset and the Linux start and stop."""
import json
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '../../../..'))
RAW = os.environ.get('RAW_1488') or os.path.join(HERE, '../baseline/raw')
sys.path.insert(0, os.path.join(REPO, 'docs/evidence/d1-power/tools'))
import power_run as pr  # noqa: E402

pr.IDLE, pr.LOAD = 60, 65
PROMPTS = os.path.join(REPO, 'scripts/bench/prompts')
MODELS = {
    'qwen': dict(gguf='qwen2.5-1.5b-instruct-q4_k_m.gguf', ollama='qwen2.5-1.5b-d1', dir='', suffix=''),
    'llama': dict(gguf='llama-3.2-1b-instruct-q4_k_m.gguf', ollama='llama32-1b-d1', dir='llama32/', suffix='.nobos'),
}
SERIES = ('p1', 'L512', 'L2048')
RUNS = 6


def prompt(model, name, linux):
    m = MODELS[model]
    return m['dir'] + name + (m['suffix'] if linux else '') + '.txt'


def window(log, label, secs=60):
    a = time.time()
    time.sleep(secs)
    log.win(label, a, time.time())


def energy(log, cyc, pre, decode, parts=('idle-pre', 'decode', 'idle-post'), attempt=1):
    """The three energy windows. With $HOLD_1488 set, waits then for a file
    there named <cycle>-<pre>-<attempt>: "go", or the windows to repeat because
    the plug's readings do not cover them (label suffix -r2, -r3, ...)."""
    tail = '' if attempt == 1 else f'-r{attempt}'
    for part in parts:
        time.sleep(pr.SETTLE)
        if part == 'decode':
            decode(f'{pre}/decode{tail}')
        else:
            window(log, f'{pre}/{part}{tail}')
    hold = os.environ.get('HOLD_1488')
    if not hold:
        return
    name = f'{hold}/{cyc}-{pre}-{attempt}'
    print(f'HOLD {name}', flush=True)
    t = time.time()
    while not os.path.exists(name):
        if time.time() - t > 1500:
            raise SystemExit('no answer to HOLD')
        time.sleep(1)
    time.sleep(0.2)
    words = open(name).read().split()
    print('answer', *words, flush=True)
    if words != ['go']:
        energy(log, cyc, pre, decode, tuple(words), attempt + 1)


# ---------------- SLM-OS
class LoggedShell(pr.Shell):
    def __init__(self, ip, path):
        super().__init__(ip)
        self.f = open(path, 'a')

    def cmd(self, c, limit=120):
        label = c.replace(PROMPTS + '/', '')
        self.f.write(f'===== {pr.iso(time.time())} cmd: {label}\n')
        out = super().cmd(c, limit)
        self.f.write(out + f'\n===== end {pr.iso(time.time())}\n')
        self.f.flush()
        return out


def gpu_temp(sh):
    m = re.search(r'gpu=([\d.]+)', sh.cmd('thermal'))
    return float(m[1]) if m else None


def ask(sh, path):
    sh.cmd('slm reset 0')
    before = gpu_temp(sh)
    t0 = time.time()
    out = sh.cmd(f'@prompt:{path}:256')
    t1 = time.time()
    m = pr.STATS.search(out)
    if not m:
        raise SystemExit(f'no stats line: {out[-400:]}')
    return dict(t_start=t0, t_end=t1, gpu_c_before=before, gpu_c_after=gpu_temp(sh), prompt_ms=int(m[1]), decode_tok_s=float(m[2]), total_ms=int(m[3]),
                tokens=int(m[4]), stop=m[5], decode_ms=int(m[3]) - int(m[1]))


FIXED = os.environ.get('FIXED_1488') == '1'


def clocks_ok(t):
    """The matched clocks in `clocks`' output, unchanged since `clocks fixed`."""
    ran = [int(x) for x in re.search(r'cpu ran at([ \d-]+)MHz', t)[1].split() if x != '-'] if 'cpu ran at' in t else []
    return (re.search(r'mode +fixed, 0 clock changes', t) is not None and len(ran) == 6 and all(1720 <= x <= 1736 for x in ran)
            and re.search(r'cpu asks +1728 1728 1728 1728 1728 1728 MHz', t) is not None and re.search(r'emc +3199 MHz', t) is not None
            and all(re.search(rf'{c} +1020 MHz', t) for c in ('gpc0clk', 'gpusysclk')) and ' 0 drops' in t)


def check_clocks(sh, cyc, tag):
    if not FIXED:
        return
    t = sh.cmd('clocks')
    ok = clocks_ok(t)
    with open(f'{RAW}/clock-checks.jsonl', 'a') as f:
        f.write(json.dumps(dict(cycle=cyc, at=pr.iso(time.time()), tag=tag, ok=ok, text=t)) + '\n')
    print(cyc, 'clocks', tag, 'ok' if ok else 'NOT MATCHED: VOID', flush=True)


def slmos_auto(ip, cyc):
    """After slmos() on the same boot: p1 and L512 in the default clock mode,
    each request after 10 s idle. Run 0 is a warm-up and is not counted."""
    sh = LoggedShell(ip, f'{RAW}/slmos-auto-{cyc}.txt')
    sh.cmd('clocks auto')
    for model in ('llama', 'qwen'):  # slmos() leaves Llama loaded
        if model == 'qwen':
            sh.cmd('slm unload 0', 600)
            sh.cmd('slm load /boot/models/' + MODELS[model]['gguf'])
        sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on')
        for name, r in [('p1', 0)] + [(n, r) for n in ('p1', 'L512') for r in (1, 2, 3)]:
            time.sleep(10)
            before = sh.cmd('clocks')
            q = ask(sh, PROMPTS + '/' + prompt(model, name, False))
            rec = dict(cycle=cyc, mode='auto', model=model, prompt=name, run=r, clocks_before=before, clocks_after=sh.cmd('clocks'), **q)
            with open(f'{RAW}/slmos-auto.jsonl', 'a') as f:
                f.write(json.dumps(rec) + '\n')
            print(cyc, 'auto', model, name, r, q['prompt_ms'], q['decode_tok_s'], q['tokens'], 'lowered' if 'clocks lowered' in before else 'NOT LOWERED', flush=True)
        sh.cmd('slm close 0')
    sh.close()


def slmos(ip, cyc, models):
    log = pr.Log(RAW, 'slmos', cyc)
    sh = LoggedShell(ip, f'{RAW}/slmos-{cyc}.txt')
    if FIXED:
        out = sh.cmd('kernel status')
        sha = os.environ['SHA_1488']
        if f'sha {sha})' not in out:
            raise SystemExit(f'not image {sha}: {out}')
        log.state('clocks fixed', sh.cmd('clocks fixed'))
        check_clocks(sh, cyc, 'start')
    pr.slm_state(log, sh, 'start')
    for model in models:
        path = PROMPTS + '/' + prompt(model, 'p1', False)
        sh.cmd('slm load /boot/models/' + MODELS[model]['gguf'])
        out = sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on')
        log.state(f'{model} launch', out)
        for name in SERIES:
            check_clocks(sh, cyc, f'{model} {name} before')
            for r in range(1, RUNS + 1):
                q = ask(sh, PROMPTS + '/' + prompt(model, name, False))
                rec = dict(cycle=cyc, model=model, prompt=name, run=r, **q)
                with open(f'{RAW}/slmos-runs.jsonl', 'a') as f:
                    f.write(json.dumps(rec) + '\n')
                print(cyc, model, name, r, q['prompt_ms'], q['decode_tok_s'], q['tokens'], q['stop'], flush=True)
            check_clocks(sh, cyc, f'{model} {name} after')
            log.state(f'{model} after {name}', sh.cmd('slm stats 0 --gpu'))
        pr.slm_state(log, sh, f'{model} after series')
        check_clocks(sh, cyc, f'{model} energy before')

        def decode(label):
            reqs, t2 = [], None
            while t2 is None or time.time() - t2 < pr.LOAD:
                t0 = time.time()
                reqs.append(dict(req=len(reqs) + 1, **ask(sh, path)))
                reqs[-1]['t_start'] = t0
                if len(reqs) == 2:
                    t2 = t0
            log.win(label, reqs[1]['t_start'], reqs[-1]['t_end'],
                    tokens=sum(r['tokens'] for r in reqs[1:]), requests=reqs)
        energy(log, cyc, f'slmos-{model}', decode)
        check_clocks(sh, cyc, f'{model} energy after')
        pr.slm_state(log, sh, f'{model} after energy')
        out = sh.cmd('slm outcheck 0', 300)
        log.state(f'{model} outcheck', out)
        print(cyc, model, 'outcheck', ' '.join(re.findall(r'\b(?:PASS|FAIL)\b.*', out))[:200], flush=True)
        sh.cmd('slm close 0')
        if model != models[-1]:  # minutes long (LOG.md), and the board is powered off next
            sh.cmd('slm unload 0')
    pr.slm_state(log, sh, 'end')
    sh.close()


# ---------------- Linux
def linux(ip, cyc, models):
    log = pr.Log(RAW, 'linux', cyc)
    log.state('as booted', pr.ssh(ip, 'nvpmodel -q; systemctl is-active ollama; efibootmgr | grep -E "^Boot(Next|Order)"; '
                                      + pr.JSTATE, check=False))
    log.state('set maxn', pr.ssh(ip, 'nvpmodel -m 2 < /dev/null; sleep 3; jetson_clocks; sleep 2; nvpmodel -q'))
    pr.ssh(ip, 'mkdir -p /tmp/d1p')
    subprocess.run(['scp', '-q', f'{REPO}/docs/evidence/d1-power/tools/load_loop.py', f'root@{ip}:/tmp/d1p/'], check=True)
    pr.ssh(ip, 'nohup sh -c \'z=$(grep -l "^gpu-thermal" /sys/class/thermal/thermal_zone*/type | head -1); '
               'while :; do echo "$(date +%s.%N) $(cat ${z%type}temp)"; sleep 1; done\' '
               '> /tmp/d1p/gputemp.txt 2>/dev/null < /dev/null & echo $! > /tmp/d1p/gputemp.pid')
    for model in models:
        m = MODELS[model]
        gguf = '/root/d1/' + m['gguf']
        start = {k: v.replace(pr.MODEL, gguf).replace('qwen2.5-1.5b-d1', m['ollama']) for k, v in pr.START.items()}
        stop = {k: v.replace('qwen2.5-1.5b-d1', m['ollama']) for k, v in pr.STOP.items()}
        stop['llama'] = 'pkill -x llama-server; sleep 2'
        stop['ollama'] += '; systemctl stop ollama'
        files = ' '.join('/root/d1/prompts/' + prompt(model, n, True) for n in SERIES)
        for rt in ('llama', 'ollama'):
            pre = f'linux-{rt}-{model}'
            log.state(f'{pre} start', pr.ssh(ip, start[rt]))
            log.state(f'{pre} before', pr.ssh(ip, pr.JSTATE))
            back = '/tmp/d1p/runs.jsonl'
            out = pr.ssh(ip, f'rm -f {back}; MODEL={m["ollama"]} python3 -I /root/d1/llm_http_bench.py {rt} '
                             f'{pr.URL[rt]} {back} {RUNS} 256 {files}')
            print(cyc, pre, *out.strip().splitlines(), sep='\n  ', flush=True)
            subprocess.run(['scp', '-q', f'root@{ip}:{back}', f'{RAW}/linux-{cyc}-{model}.{rt}.jsonl'], check=True)
            log.state(f'{pre} after series', pr.ssh(ip, pr.JSTATE))
            time.sleep(pr.SETTLE)
            window(log, f'{pre}/idle-pre')
            o1 = pr.offset(ip)
            rf = f'/tmp/d1p/{pre}.jsonl'
            env = f'MODEL={m["ollama"]} '
            subprocess.run(['ssh', '-o', 'BatchMode=yes', f'root@{ip}',
                            f'rm -f {rf}; {env}python3 -I /tmp/d1p/load_loop.py {rt} {pr.URL[rt]} '
                            f'/root/d1/prompts/{prompt(model, "p1", True)} {rf} {pr.LOAD}'],
                           check=True, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
            o2 = pr.offset(ip)
            time.sleep(pr.SETTLE)
            window(log, f'{pre}/idle-post')
            log.state(f'{pre} after energy', pr.ssh(ip, pr.JSTATE))
            reqs = [json.loads(x) for x in pr.ssh(ip, f'cat {rf}').splitlines()]
            off = (o1[0] + o2[0]) / 2
            log.win(f'{pre}/decode', reqs[1]['t_start'] - off, reqs[-1]['t_end'] - off,
                    tokens=sum(r['tokens'] for r in reqs[1:]), board_minus_host_s=[o1, o2], requests=reqs)
            log.state(f'{pre} stop', pr.ssh(ip, stop[rt], check=False))
    pr.ssh(ip, 'kill $(cat /tmp/d1p/gputemp.pid)', check=False)
    subprocess.run(['scp', '-q', f'root@{ip}:/tmp/d1p/gputemp.txt', f'{RAW}/gputemp-{cyc}.txt'], check=True)


def linux_again(ip, cyc, rt, model, parts, attempt):
    """Repeats energy windows on the same boot, after linux(): starts the
    server again, sends one request, then takes the windows as linux() does."""
    log = pr.Log(RAW, 'linux', cyc)
    m = MODELS[model]
    pre, tail = f'linux-{rt}-{model}', f'-r{attempt}'
    start = pr.START[rt].replace(pr.MODEL, '/root/d1/' + m['gguf']).replace('qwen2.5-1.5b-d1', m['ollama'])
    stop = ('pkill -x llama-server; sleep 2' if rt == 'llama'
            else pr.STOP[rt].replace('qwen2.5-1.5b-d1', m['ollama']) + '; systemctl stop ollama')
    rf = f'/tmp/d1p/{pre}{tail}.jsonl'

    def loop(secs):
        pr.ssh(ip, f'rm -f {rf}; MODEL={m["ollama"]} python3 -I /tmp/d1p/load_loop.py {rt} {pr.URL[rt]} '
                   f'/root/d1/prompts/{prompt(model, "p1", True)} {rf} {secs}')

    def decode(label):
        o1 = pr.offset(ip)
        loop(pr.LOAD)
        o2 = pr.offset(ip)
        reqs = [json.loads(x) for x in pr.ssh(ip, f'cat {rf}').splitlines()]
        off = (o1[0] + o2[0]) / 2
        log.win(label, reqs[1]['t_start'] - off, reqs[-1]['t_end'] - off,
                tokens=sum(r['tokens'] for r in reqs[1:]), board_minus_host_s=[o1, o2], requests=reqs)
    log.state(f'{pre} start{tail}', pr.ssh(ip, start))
    loop(1)
    log.state(f'{pre} before{tail}', pr.ssh(ip, pr.JSTATE))
    energy(log, cyc, pre, decode, parts, attempt)
    log.state(f'{pre} after energy{tail}', pr.ssh(ip, pr.JSTATE))
    log.state(f'{pre} stop{tail}', pr.ssh(ip, stop, check=False))


if __name__ == '__main__':
    what, board, cycle = sys.argv[1], sys.argv[2], int(sys.argv[3])
    os.makedirs(RAW, exist_ok=True)
    if what == 'slmos':
        slmos(board, cycle, sys.argv[4:] or ['qwen', 'llama'])
    elif what == 'auto':
        slmos_auto(board, cycle)
    elif what == 'linux-again':
        linux_again(board, cycle, sys.argv[4], sys.argv[5], tuple(sys.argv[7:]), int(sys.argv[6]))
    elif what == 'linux':
        linux(board, cycle, sys.argv[4:] or ['qwen', 'llama'])
    else:
        raise SystemExit(__doc__)
