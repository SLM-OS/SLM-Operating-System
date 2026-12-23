#!/usr/bin/env python3
"""#39 windows on jetson-nano-1, built on D1's power_run.py (docs/evidence/d1-power/tools).

usage: run_39.py before|after <ip> <cycle> [prompt-epoch]
       run_39.py linux <ip> <cycle> llama|ollama     (the runtime that goes first)
       run_39.py linux <ip> <cycle> redo <part...>   (e.g. 25w:ollama: windows to repeat)
Writes ../raw/windows.jsonl and ../raw/state-*.txt (RAW_39 overrides ../raw).

before: idle at the prompt, then idle / decode / idle with the model loaded.
after:  the same in auto mode (slmos-after), then once more after `clocks fixed`
        (slmos-fixed). The clocks are read outside the windows; the change
        counter shows whether they moved in between.
linux:  refuses a boot that did not start in the 25W mode; 25W idle and decode,
        then MAXN_SUPER + jetson_clocks; ends by setting 25W again."""
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
RAW = os.environ.get('RAW_39') or os.path.join(HERE, '../raw')
REPO = os.environ.get('REPO_39') or os.path.abspath(os.path.join(HERE, '../../../../..'))
sys.path.insert(0, os.path.join(REPO, 'docs/evidence/d1-power/tools'))
import power_run as pr  # noqa: E402

pr.IDLE, pr.LOAD, pr.SETTLE = 60, 60, 45    # 45 s: longer than the governor's longest hold (30 s)


def idle(log, label):
    a = time.time()
    time.sleep(pr.IDLE)
    log.win(label, a, time.time())


pr.idle = idle    # D1's default argument is bound to 75 s
what, ip, cyc = sys.argv[1], sys.argv[2], int(sys.argv[3])
os.makedirs(RAW, exist_ok=True)


def requests(log, sh):
    reqs, t2 = [], None
    while t2 is None or time.time() - t2 < pr.LOAD:
        t0 = time.time()
        sh.cmd('slm reset 0')
        out = sh.cmd(f'@prompt:{pr.P1}:256')
        t1 = time.time()
        m = pr.STATS.search(out)
        if not m:
            raise SystemExit(f'no stats line: {out[-400:]}')
        if len(reqs) == 1:
            t2 = t0
        if not reqs:
            log.state('request 1 output', out)
        reqs.append(dict(req=len(reqs) + 1, t_start=t0, t_end=t1, prompt_ms=int(m[1]), decode_tok_s=float(m[2]),
                         total_ms=int(m[3]), tokens=int(m[4]), stop=m[5], decode_ms=int(m[3]) - int(m[1])))
    return reqs


def loaded(log, sh, os_):
    """idle / decode / idle with the model loaded"""
    time.sleep(pr.SETTLE)
    log.state(f'{os_} clocks before idle-pre', sh.cmd('clocks'))
    time.sleep(3)
    idle(log, f'{os_}/idle-pre')
    log.state(f'{os_} clocks after idle-pre', sh.cmd('clocks'))
    reqs = requests(log, sh)
    log.win(f'{os_}/decode', reqs[1]['t_start'], reqs[-1]['t_end'], tokens=sum(r['tokens'] for r in reqs[1:]),
            requests=reqs)
    time.sleep(pr.SETTLE)
    log.state(f'{os_} clocks before idle-post', sh.cmd('clocks'))
    time.sleep(3)
    idle(log, f'{os_}/idle-post')
    pr.slm_state(log, sh, f'{os_} after idle-post')


def slmos(t_prompt):
    os_ = f'slmos-{what}'
    log = pr.Log(RAW, os_, cyc)
    time.sleep(max(0, t_prompt + pr.BOOT_SETTLE - time.time()))
    idle(log, f'{os_}/idle-shell')
    sh = pr.Shell(ip)
    pr.slm_state(log, sh, 'after idle-shell')
    log.state('load', sh.cmd('slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf'))
    log.state('launch', sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on'))
    loaded(log, sh, os_)
    if what == 'after':
        out = sh.cmd('clocks fixed')
        time.sleep(1)
        out += sh.cmd('clocks')
        log.state('clocks fixed', out)
        if not re.search(r'mode\s+fixed', out):
            raise SystemExit(f'STOP: not in fixed mode: {out}')
        loaded(log, sh, 'slmos-fixed')
    log.state('stats', sh.cmd('slm stats 0 --gpu'))
    sh.close()


def linux(first, *redo):
    q = pr.ssh(ip, 'nvpmodel -q')
    up = float(pr.ssh(ip, 'cut -d" " -f1 /proc/uptime'))
    if '25W' not in q or up > 240:
        raise SystemExit(f'STOP: not a fresh boot in the 25W mode: {q} up {up} s')
    if 'BootNext' in pr.ssh(ip, 'efibootmgr | grep -E "^Boot(Next|Order)"'):
        raise SystemExit('STOP: BootNext is set')
    mode25 = q.split()[-1]
    if first == 'redo':
        parts = redo
    else:
        second = {'llama': 'ollama', 'ollama': 'llama'}[first]
        parts = [f'{m}:{p}' for m in ('25w', 'maxn') for p in ('idle', first, second)]
    time.sleep(max(0, 90 - pr.SETTLE))
    try:
        pr.jlinux(ip, RAW, cyc, list(parts))
    finally:    # the mode survives a power cycle, so the next Linux boot depends on this
        q = pr.ssh(ip, f'nvpmodel -m {mode25} < /dev/null; sleep 2; nvpmodel -q')
        print('end mode:', q.split('\n')[0])
        if '25W' not in q:
            raise SystemExit(f'STOP: 25W not restored: {q}')


if what == 'linux':
    linux(*sys.argv[4:])
elif what in ('before', 'after'):
    slmos(float(sys.argv[4]) if len(sys.argv) > 4 else time.time())
else:
    raise SystemExit(__doc__)
