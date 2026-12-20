#!/usr/bin/env python3
"""One cold boot's SmolLM2 decode windows on pi-5-2 at 2.4 GHz (#1544), D1 power add-on method.

usage: pi_decode.py <ip> <outdir> <cycle> [label]

Started before power_on. Waits for the shell, uploads the model (paced, see
pace()), then takes D1's windows: idle 75 s, decode (the prompt back to back,
request 1 discarded, at least 70 s, whole requests), idle 75 s, with D1's
settling times, and a second idle window after 150 s more of cooling. Writes windows.jsonl and state files through D1's power_run.py.
Power is read afterwards with labctl power_samples."""
import importlib.util
import os
import socket
import sys
import threading
import time

REPO = os.environ.get('REPO') or os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../../..'))
sys.path.insert(0, f'{REPO}/docs/evidence/d1-power/tools')
import power_run as p  # noqa: E402

MODEL = os.path.expanduser('~/models/SmolLM2-135M-Instruct.Q4_K_M.gguf')
SO_MAX_PACING_RATE = 47
COOL = 150          # s between idle-post and idle-late


def wait_shell(ip, limit=180):
    t0 = time.time()
    while time.time() - t0 < limit:
        try:
            s = socket.create_connection((ip, 2323), timeout=2)
            s.settimeout(3)
            s.recv(16)
            s.close()
            return
        except OSError:
            time.sleep(0.5)
    sys.exit('SHELL NEVER CAME UP')


def upload(ip):
    """slm-xload.py with the socket paced to 1.5 MB/s and a small send buffer, so that fewer
    packets are in flight than the 16 slots of the board's receive ring:
    unpaced uploads to the Pi 5 collapse on many boots (#1425)."""
    spec = importlib.util.spec_from_file_location('x', f'{REPO}/scripts/tools/slm-xload.py')
    m = importlib.util.module_from_spec(spec)
    sys.modules['x'] = m
    spec.loader.exec_module(m)
    size, st = os.path.getsize(MODEL), dict(sent=0, t=time.time())

    def send(sock, path, _size):
        sock.setsockopt(socket.SOL_SOCKET, SO_MAX_PACING_RATE, 1_500_000)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, int(os.environ.get("SNDBUF", "6144")))
        data = open(path, 'rb').read()
        for i in range(0, len(data), 8192):
            c = data[i:i + 8192]
            sock.sendall(c.replace(b'\xff', b'\xff\xff'))
            st.update(sent=i + len(c), t=time.time())

    def dog():
        while st['sent'] < size:
            time.sleep(1)
            if time.time() - st['t'] > 15:
                print('UPLOAD STALL at', st['sent'], flush=True)
                os._exit(1)
    m.stream_payload = send
    threading.Thread(target=dog, daemon=True).start()
    sys.argv = ['x', ip, 'smol', MODEL, '--connect-timeout', '60']
    if m.main():
        sys.exit('UPLOAD FAILED')


def main():
    ip, d, cyc = sys.argv[1:4]
    os.makedirs(d, exist_ok=True)
    label = sys.argv[4] if len(sys.argv) > 4 else 'pi-slmos-smol'
    wait_shell(ip)
    time.sleep(2)
    t0 = time.time()
    if not os.environ.get('NO_UPLOAD'):     # the model is already loaded (trial runs only)
        upload(ip)
    print(f'uploaded in {time.time() - t0:.0f} s', flush=True)
    log, sh = p.Log(d, label, cyc), p.Shell(ip)
    log.state('before', '\n'.join(sh.cmd(c) for c in ('kernel status', 'thermal')))
    log.state('launch', sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu'))
    time.sleep(p.SETTLE)
    p.idle(log, f'{label}/idle-pre')
    log.state('after idle-pre', sh.cmd('thermal'))
    reqs, t2 = [], None
    while t2 is None or time.time() - t2 < p.LOAD:
        a = time.time()
        sh.cmd('slm reset 0')
        out = sh.cmd(f'@prompt:{p.P1}:256', 600)
        b = time.time()
        m = p.STATS.search(out)
        if not m:
            sys.exit(f'no stats line: {out[-400:]}')
        if len(reqs) == 1:
            t2 = a
        if len(reqs) < 2:
            log.state(f'request {len(reqs) + 1} output', out)
        reqs.append(dict(req=len(reqs) + 1, t_start=a, t_end=b, prompt_ms=int(m[1]), decode_tok_s=float(m[2]),
                         total_ms=int(m[3]), tokens=int(m[4]), stop=m[5], decode_ms=int(m[3]) - int(m[1])))
    log.win(f'{label}/decode', reqs[1]['t_start'], reqs[-1]['t_end'], tokens=sum(r['tokens'] for r in reqs[1:]),
            requests=reqs)
    log.state('just after decode', sh.cmd('thermal'))
    print([r['decode_tok_s'] for r in reqs], 'prompt_ms', [r['prompt_ms'] for r in reqs], flush=True)
    time.sleep(p.SETTLE)
    p.idle(log, f'{label}/idle-post')
    log.state('after idle-post', sh.cmd('thermal'))
    # Cooled down: is idle back to what it was before? Nothing talks to the board while it waits.
    time.sleep(COOL)
    log.state('before idle-late', sh.cmd('thermal'))
    p.idle(log, f'{label}/idle-late')
    log.state('after idle-late', sh.cmd('thermal'))
    log.state('profile', '\n'.join([sh.cmd('slm stats 0 --profile on'), sh.cmd('slm reset 0'),
                                    sh.cmd(f'@prompt:{p.P1}:256', 600), sh.cmd('slm stats 0 --profile on')]))
    # The clock while a prompt runs, read from a second session, outside the power windows.
    sh2, box = p.Shell(ip), []
    sh.cmd('slm reset 0')
    th = threading.Thread(target=lambda: box.append(sh.cmd(f'@prompt:{p.P1}:256', 600)))
    th.start()
    time.sleep(4)
    log.state('during decode (second session)', sh2.cmd('thermal'))
    th.join()
    log.state('after that prompt', sh2.cmd('thermal'))
    sh2.close()
    sh.close()
    print('DONE', cyc, flush=True)


main()
