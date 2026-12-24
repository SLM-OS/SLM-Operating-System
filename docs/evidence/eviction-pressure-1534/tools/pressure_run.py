#!/usr/bin/env python3
"""One cold boot of the step 0 pressure measurement (#1534).

usage: pressure_run.py <jetson|pi> <ip> <outdir> <cycle> [arm ...]

Loads the tenants, opens one CPU session each, then runs every arm (METHOD.md):
the same request list, whole passes until MIN_S has gone by. The order of the arms
is rotated by the cycle number. Nothing else talks to the board during a window.
Writes to <outdir>: arms.jsonl (one line per arm: window, requests, pager counters
after the first pass and at the end), text-<cycle>.jsonl (the generated text of every
request) and state-<cycle>.txt (raw console text). It reads no power: the windows go
to labctl power_samples afterwards. Exits non-zero if text differs between two arms,
a counter line is missing, a verify failed, or the Jetson's clocks were not fixed."""
import importlib.util
import json
import os
import re
import socket
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '../../../..'))
sys.path[:0] = [HERE, f'{REPO}/docs/evidence/d1-power/tools']
import power_run as p  # noqa: E402
import workload  # noqa: E402

MIN_S, SETTLE = 60, 10
BOARD = {
    'jetson': dict(threads=6, ctx=512, boot={
        'qwen': '/boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf',
        'llama': '/boot/models/llama-3.2-1b-instruct-q4_k_m.gguf'}),
    'pi': dict(threads=1, ctx=512, boot={t: '/mnt/files/smol.gguf' for t in 'abc'})}
SMOL = os.path.expanduser('~/models/SmolLM2-135M-Instruct.Q4_K_M.gguf')     # uploaded, for tenants not in boot
SD = 'sd ' + ' '.join(f'{i}=0:/slmstore/smol1534.gguf' for i in range(3))
# arm: (pool MB or None, source, policy, which requests)
ARMS = {
    'jetson': {
        'resident': (None, '', '', 'all'),
        'fit-lru': (1024, 'ram', 'lru', ('qwen',)),
        **{f'switch-{x}': (1024, 'ram', x, 'all') for x in ('lru', 'lfu', 'first_candidate')},
        **{f'over-{x}': (896, 'ram', x, 'all') for x in ('lru', 'lfu', 'first_candidate')},
        'fit2-lru': (1024, 'ram', 'lru', ('llama', 'smol'))},      # from boot 3 on (LOG.md, 9)
    'pi': {
        'resident': (None, '', '', 'all'),
        'fit-lru': (320, 'ram', 'lru', 'all'),
        **{f'switch-{x}': (128, 'ram', x, 'all') for x in ('lru', 'lfu', 'first_candidate')},
        **{f'over-{x}': (96, 'ram', x, 'all') for x in ('lru', 'lfu', 'first_candidate')},
        'switch-lru-sd': (128, SD, 'lru', 'all'),
        'over-lru-sd': (96, SD, 'lru', 'short')}}
COUNTERS = re.compile(r'slm pager: (state=.*)')


def counters(text):
    m = COUNTERS.search(text)
    if not m or 'slm pager: error' in text:
        sys.exit(f'pager: {text[-400:]}')
    d = dict(kv.split('=', 1) for kv in m[1].split())
    return {k: int(v) if v.isdigit() else v for k, v in d.items()}


def upload(ip, name, path):
    """slm-xload.py paced to 1.5 MB/s with a small send buffer (#1425), as in cpu-clock-1544."""
    spec = importlib.util.spec_from_file_location('x', f'{REPO}/scripts/tools/slm-xload.py')
    m = importlib.util.module_from_spec(spec)
    sys.modules['x'] = m
    spec.loader.exec_module(m)
    st = dict(done=False, t=time.time())

    def send(sock, src, _size):
        sock.setsockopt(socket.SOL_SOCKET, 47, 1_500_000)      # SO_MAX_PACING_RATE
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 6144)
        data = open(src, 'rb').read()
        for i in range(0, len(data), 8192):
            sock.sendall(data[i:i + 8192].replace(b'\xff', b'\xff\xff'))
            st['t'] = time.time()
        st['done'] = True

    def dog():
        while not st['done']:
            time.sleep(1)
            if time.time() - st['t'] > 15:
                print('UPLOAD STALL', flush=True)
                os._exit(1)
    m.stream_payload = send
    threading.Thread(target=dog, daemon=True).start()
    sys.argv = ['x', ip, name, path, '--connect-timeout', '60']
    if m.main():
        sys.exit('UPLOAD FAILED')


def clocks_ok(text):
    """Fixed mode, every core near 1728 MHz, EMC 3199, GPU 1020, no FAILED."""
    ran = re.search(r'cpu ran at\s+(.*)', text)
    mhz = [int(x) for x in re.findall(r'\b(\d{3,4})\b', ran[1])] if ran else []
    return ('FAILED' not in text and re.search(r'mode\s+fixed', text) and len(mhz) >= 6
            and all(1700 <= x <= 1760 for x in mhz) and '3199' in text and '1020' in text)


def main():
    board, ip, d, cyc = sys.argv[1:5]
    cfg, arms = BOARD[board], ARMS[board]
    os.makedirs(d, exist_ok=True)
    names = sys.argv[5:] or [a for a in arms if a != 'over-lru-sd']     # by name only (LOG.md, 4)
    k = (int(cyc) - 1) % len(names) if cyc.isdigit() else 0
    names = names[k:] + names[:k]
    log = p.Log(d, 'pressure', cyc)
    tenants = [n for n, _ in workload.WEIGHTS[board]]
    sh = p.Shell(ip)
    log.state('kernel', sh.cmd('kernel status'))
    if board == 'jetson':
        log.state('clocks fixed', sh.cmd('clocks fixed'))
    # Preloaded at boot into the weight pool, which the pager takes whole.
    log.state('unload mnist', sh.cmd('model unload mnist'))
    for t in tenants:           # handles 0, 1, 2 in this order
        if t in cfg['boot']:
            log.state(f'load {t}', sh.cmd(f'slm load {cfg["boot"][t]}', 120))
        else:
            upload(ip, t, SMOL)
    log.state('list', sh.cmd('slm list'))
    sess = {}
    for i, t in enumerate(tenants):
        out = sh.cmd(f'slm launch {i} --ctx {cfg["ctx"]} --sampler greedy --seed 1 --gpu cpu '
                     f'--threads {cfg["threads"]}')
        log.state(f'launch {t}', out)
        m = re.search(r'session=(\d+)', out)
        if not m:
            sys.exit(f'launch: {out[-300:]}')
        sess[t] = m[1]
    base, bad = {}, []
    texts = open(f'{d}/text-{cyc}.jsonl', 'a')
    everything = workload.requests(board, 1)

    def ask(arm, i, tenant, mx, prompt):
        sh.cmd(f'slm reset {sess[tenant]}')
        a = time.time()
        out = sh.cmd(f'slm prompt {sess[tenant]} --max {mx} "{prompt}"', 3600)
        b = time.time()
        m = p.STATS.search(out)
        if not m:
            sys.exit(f'{arm}: no stats line: {out[-400:]}')
        text = out[:m.start()].split('\n', 1)[-1]
        texts.write(json.dumps(dict(cycle=cyc, arm=arm, req=i, tenant=tenant, text=text)) + '\n')
        if base.setdefault((i, mx), text) != text:
            bad.append((arm, i))
            print('TEXT DIFFERS', arm, i, flush=True)
        return dict(req=i, tenant=tenant, t_start=a, t_end=b, ttft_ms=int(m[1]), decode_tok_s=float(m[2]),
                    total_ms=int(m[3]), tokens=int(m[4]), stop=m[5])

    for arm in names:
        pool, source, policy, which = arms[arm]
        reqs = [(i, *q) for i, q in enumerate(everything) if which in ('all', 'short') or q[0] in which]
        if which == 'short':
            reqs = [(0, reqs[0][1], 4, reqs[0][3])]
        if pool:
            log.state(f'{arm} policy', sh.cmd(f'eviction policy weight {policy}'))
            on = sh.cmd(f'slm pager on {pool} {source}', 120)
            log.state(f'{arm} on', on)
            counters(on)
        if board == 'jetson':
            before = sh.cmd('clocks')
            log.state(f'{arm} clocks before', before)
            if not clocks_ok(before):
                sys.exit(f'{arm}: clocks are not fixed')
        time.sleep(SETTLE)
        t0, done, first = time.time(), [], None
        while not done or (which != 'short' and time.time() - t0 < MIN_S):
            for q in reqs:
                done.append(ask(arm, *q))
                # Also without the pager, so every arm has the same gaps between prompts.
                stats = sh.cmd('slm pager stats')
                if pool:
                    now = counters(stats)
                    done[-1]['pager'] = {k: now[k] for k in ('faults', 'evictions', 'accesses', 'fill_ns',
                                                             'decide_ns', 'verified')}
            if pool and first is None:
                first = counters(sh.cmd('slm pager stats'))
        t1 = time.time()
        rec = dict(arm=arm, cycle=cyc, since=p.iso(t0), until=p.iso(t1), seconds=round(t1 - t0, 3),
                   passes=len(done) // len(reqs), tokens=sum(r['tokens'] for r in done), requests=done)
        if pool:
            end = sh.cmd('slm pager stats')
            log.state(f'{arm} stats', end)
            rec.update(pool_mb=pool, first_pass=first, end=counters(end))
            if rec['end']['errors'] or rec['end']['verify_fail']:
                bad.append((arm, 'errors or verify_fail'))
            log.state(f'{arm} off', sh.cmd('slm pager off'))
        if board == 'jetson':
            after = sh.cmd('clocks')
            log.state(f'{arm} clocks after', after)
            if not clocks_ok(after) or not re.search(r'\b0 clock changes since', after):
                bad.append((arm, 'clocks moved'))
        else:
            log.state(f'{arm} cpu', sh.cmd('cpu') + sh.cmd('thermal'))
        with open(f'{d}/arms.jsonl', 'a') as f:
            f.write(json.dumps(rec) + '\n')
        e = rec.get('end', {})
        print(cyc, arm, f'{rec["seconds"]:.0f} s', rec['tokens'], 'tok; faults', e.get('faults'),
              'evictions', e.get('evictions'), flush=True)
    sh.close()
    print('BAD' if bad else 'OK', bad, flush=True)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
