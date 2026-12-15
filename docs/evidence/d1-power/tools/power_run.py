#!/usr/bin/env python3
"""Drive one board boot's idle and decode windows and log their limits.

usage: power_run.py slmos  <ip> <outdir> <cycle> [prompt-epoch]
       power_run.py jlinux <ip> <outdir> <cycle> <parts...>
         parts: 25w:idle 25w:llama 25w:ollama maxn:idle maxn:llama maxn:ollama
       power_run.py piboot  <ip> <outdir> <cycle> slmos|pios
         (started before power_on) waits for the first TCP connection, then
         90 s later takes one idle window
       power_run.py pismol  <ip> <outdir> <cycle>    SLM-OS SmolLM2 CPU decode
       power_run.py pilinux <ip> <outdir> <cycle> <threads...>  llama-server, same
It reads no power: it writes <outdir>/windows.jsonl (one line per window:
label, cycle, since, until in UTC host time, and for decode windows the
requests), and the board's clock/thermal state before and after each window in
<outdir>/state-<os>-<cycle>.txt. The windows are then given to labctl
power_samples."""
import json
import os
import re
import socket
import subprocess
import sys
import time
from datetime import datetime, timezone

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '../../../..'))
IDLE, LOAD, SETTLE, BOOT_SETTLE = 75, 70, 20, 90
P1 = os.path.join(REPO, 'scripts/bench/prompts/p1.txt')
sys.path.insert(0, os.path.join(REPO, 'scripts/bench'))
import slmos_shell  # noqa: E402


def iso(t):
    return datetime.fromtimestamp(t, timezone.utc).isoformat(timespec='milliseconds').replace('+00:00', 'Z')


class Log:
    def __init__(self, outdir, os_, cyc):
        self.w = open(f'{outdir}/windows.jsonl', 'a')
        self.s = open(f'{outdir}/state-{os_}-{cyc}.txt', 'a')
        self.cyc = cyc

    def win(self, label, a, b, **kw):
        self.w.write(json.dumps(dict(cycle=self.cyc, label=label, since=iso(a), until=iso(b),
                                     seconds=round(b - a, 3), **kw)) + '\n')
        self.w.flush()
        print(self.cyc, label, iso(a), iso(b), round(b - a, 1), kw.get('tokens', ''), flush=True)

    def state(self, tag, text):
        self.s.write(f'##### {iso(time.time())} {tag}\n{text}\n')
        self.s.flush()


def idle(log, label, secs=IDLE):
    a = time.time()
    time.sleep(secs)
    log.win(label, a, time.time())


# ---------------- SLM-OS
class Shell:
    def __init__(self, ip):
        self.s = socket.create_connection((ip, 2323), timeout=10)
        self.s.settimeout(0.05)
        self.read(10)

    def read(self, limit):
        buf, t0 = b'', time.time()
        while time.time() - t0 < limit:
            try:
                d = self.s.recv(65536)
                if not d:
                    break
                buf += d
                text = slmos_shell.strip_iac(buf)
                if text.rstrip().endswith(b'slmos>'):
                    return text.decode('utf-8', 'replace').replace('\r', '')
            except socket.timeout:
                pass
        raise SystemExit(f'shell timeout: {buf[-300:]!r}')

    def cmd(self, c, limit=60):
        self.s.sendall(slmos_shell.expand(c)[0].encode() + b'\r\n')
        return self.read(limit)

    def close(self):
        self.s.close()


STATS = re.compile(r'\[slm\] ttft=(\d+) ms\s+decode=([\d.]+) tok/s\s+total=(\d+) ms tokens=(\d+) bytes=\d+ stop=(\w+)')


def slm_state(log, sh, tag):
    log.state(tag, '\n'.join(sh.cmd(c) for c in ('kernel status', 'cpu', 'clocks', 'slm gpu', 'thermal')))


def slmos(ip, d, cyc, t_prompt):
    log = Log(d, 'slmos', cyc)
    time.sleep(max(0, t_prompt + BOOT_SETTLE - time.time()))
    idle(log, 'slmos/idle-shell')
    sh = Shell(ip)
    slm_state(log, sh, 'after idle-shell')
    log.state('load', sh.cmd('slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf'))
    log.state('launch', sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on'))
    time.sleep(SETTLE)
    idle(log, 'slmos/idle-pre')
    reqs, t2 = [], None
    while t2 is None or time.time() - t2 < LOAD:
        t0 = time.time()
        sh.cmd('slm reset 0')
        out = sh.cmd(f'@prompt:{P1}:256')
        t1 = time.time()
        m = STATS.search(out)
        if not m:
            raise SystemExit(f'no stats line: {out[-400:]}')
        if len(reqs) == 1:
            t2 = t0
        if not reqs:
            log.state('request 1 output', out)
        reqs.append(dict(req=len(reqs) + 1, t_start=t0, t_end=t1, prompt_ms=int(m[1]),
                         decode_tok_s=float(m[2]), total_ms=int(m[3]), tokens=int(m[4]), stop=m[5],
                         decode_ms=int(m[3]) - int(m[1])))
    log.win('slmos/decode', reqs[1]['t_start'], reqs[-1]['t_end'],
            tokens=sum(r['tokens'] for r in reqs[1:]), requests=reqs)
    time.sleep(SETTLE)
    idle(log, 'slmos/idle-post')
    slm_state(log, sh, 'after idle-post')
    log.state('stats', sh.cmd('slm stats 0 --gpu'))
    sh.close()


# ---------------- Jetson SD Linux
def ssh(ip, c, user='root', check=True):
    r = subprocess.run(['ssh', '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=10', f'{user}@{ip}', c],
                       stdin=subprocess.DEVNULL, capture_output=True, text=True)
    if check and r.returncode:
        raise SystemExit(f'ssh {c[:80]}: {r.returncode} {r.stderr[-400:]}')
    return r.stdout + r.stderr


def offset(ip, user='root'):
    """Board clock minus host clock (s) at the fastest of 6 round trips, and its half-RTT bound."""
    best = None
    p = subprocess.Popen(['ssh', '-o', 'BatchMode=yes', f'{user}@{ip}', 'while read x; do date +%s.%N; done'],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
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


JSTATE = r'''nvpmodel -q | tr "\n" " "; echo; G=$(ls -d /sys/devices/platform/bus@0/17000000.gpu/devfreq/*/)
echo "gpu cur/min/max Hz: $(cat $G/cur_freq) $(cat $G/min_freq) $(cat $G/max_freq)"
echo "emc Hz: $(cat /sys/kernel/debug/bpmp/debug/clk/emc/rate)"
echo "cpu kHz: $(cat /sys/devices/system/cpu/cpu[0-5]/cpufreq/scaling_cur_freq | tr "\n" " ")"
jetson_clocks --show | grep -E "GPU|EMC|FAN"
for z in /sys/class/thermal/thermal_zone*; do echo -n "$(cat $z/type)=$(cat $z/temp 2>/dev/null) "; done; echo; uptime
ps -eo pcpu,comm --sort=-pcpu | head -4 | tr "\n" ";"; echo'''
SERVER = '/root/d1/llama.cpp/build/bin/llama-server'
MODEL = '/root/d1/qwen2.5-1.5b-instruct-q4_k_m.gguf'
START = {
    'llama': f'systemctl stop ollama; nohup {SERVER} -m {MODEL} -ngl 99 -c 4096 -t 4 --host 127.0.0.1 --port 8080 '
             '> /tmp/d1p/server.log 2>&1 < /dev/null & for i in $(seq 90); do '
             'curl -sf 127.0.0.1:8080/health >/dev/null && exit 0; sleep 1; done; exit 1',
    'ollama': 'systemctl start ollama; for i in $(seq 60); do curl -sf 127.0.0.1:11434/api/version >/dev/null && break; '
              'sleep 1; done; curl -sf 127.0.0.1:11434/api/generate -d \'{"model":"qwen2.5-1.5b-d1","prompt":"Hello",'
              '"raw":true,"stream":false,"keep_alive":-1,"options":{"num_ctx":4096,"num_predict":1,"temperature":0}}\'; '
              'ollama ps',
}
STOP = {'llama': 'pkill -x llama-server; sleep 2; systemctl start ollama',
        'ollama': 'curl -sf 127.0.0.1:11434/api/generate -d \'{"model":"qwen2.5-1.5b-d1","keep_alive":0}\'; sleep 2'}
URL = {'llama': 'http://127.0.0.1:8080', 'ollama': 'http://127.0.0.1:11434'}


def jlinux(ip, d, cyc, parts):
    log = Log(d, 'linux', cyc)
    ssh(ip, 'mkdir -p /tmp/d1p')
    subprocess.run(['scp', '-q', f'{HERE}/load_loop.py', P1, f'root@{ip}:/tmp/d1p/'], check=True)
    mode = None
    for part in parts:
        m, what = part.split(':')
        if m != mode:
            log.state(f'set {m}', ssh(ip, 'nvpmodel -m 2 < /dev/null; sleep 3; jetson_clocks; sleep 2; nvpmodel -q'
                                      if m == 'maxn' else 'nvpmodel -q'))
            mode = m
        pre = f'linux-{m}'
        if what == 'idle':
            log.state(f'{pre} before idle', ssh(ip, JSTATE))
            time.sleep(SETTLE)
            idle(log, f'{pre}/idle-login')
            log.state(f'{pre} after idle', ssh(ip, JSTATE))
            continue
        pre += '-' + what
        log.state(f'{pre} start', ssh(ip, START[what]))
        log.state(f'{pre} before', ssh(ip, JSTATE))
        time.sleep(SETTLE)
        idle(log, f'{pre}/idle-pre')
        o1 = offset(ip)
        rf = f'/tmp/d1p/{pre}-{cyc}.jsonl'
        subprocess.run(['ssh', '-o', 'BatchMode=yes', f'root@{ip}',
                        f'python3 -I /tmp/d1p/load_loop.py {what} {URL[what]} /tmp/d1p/p1.txt {rf} {LOAD}'],
                       check=True, stdin=subprocess.DEVNULL)
        o2 = offset(ip)
        time.sleep(SETTLE)
        idle(log, f'{pre}/idle-post')
        log.state(f'{pre} after', ssh(ip, JSTATE))
        reqs = [json.loads(x) for x in ssh(ip, f'cat {rf}').splitlines()]
        off = (o1[0] + o2[0]) / 2
        log.win(f'{pre}/decode', reqs[1]['t_start'] - off, reqs[-1]['t_end'] - off,
                tokens=sum(r['tokens'] for r in reqs[1:]), board_minus_host_s=[o1, o2], requests=reqs)
        log.state(f'{pre} stop', ssh(ip, STOP[what], check=False))


# ---------------- Pi 5
def piboot(ip, d, cyc, os_):
    log = Log(d, f'pi-{os_}', cyc)
    port = 2323 if os_ == 'slmos' else 22
    t0 = time.time()
    while True:
        try:
            s = socket.create_connection((ip, port), timeout=0.5)
            tcp = time.time()
            s.settimeout(10)
            if s.recv(64):
                s.close()
                break
        except OSError:
            pass
        if time.time() - t0 > 240:
            raise SystemExit('no connection in 240 s')
        time.sleep(0.1)
    log.w.write(json.dumps(dict(cycle=cyc, label=f'pi-{os_}/boot-network', poller_start=iso(t0), until=iso(tcp))) + '\n')
    log.w.flush()
    print(cyc, os_, 'first connection', iso(tcp), flush=True)
    time.sleep(BOOT_SETTLE)
    idle(log, f'pi-{os_}/idle')
    if os_ == 'slmos':
        sh = Shell(ip)
        log.state('after idle', '\n'.join(sh.cmd(c) for c in ('kernel status', 'cpu')))
        sh.close()
    else:
        log.state('after idle', ssh(ip, PISTATE, 'pi'))


PISTATE = r"""uname -r; vcgencmd measure_temp; vcgencmd get_throttled; vcgencmd measure_clock arm
cat /sys/devices/system/cpu/cpu[0-3]/cpufreq/scaling_cur_freq | tr "\n" " "; cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor; uptime"""


def pismol(ip, d, cyc):
    """Model already uploaded with slm-xload.py (handle 0)."""
    log = Log(d, 'pi-slmos', cyc)
    sh = Shell(ip)
    log.state('launch', sh.cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu cpu'))
    time.sleep(SETTLE)
    idle(log, 'pi-slmos-smol/idle-pre')
    sh.cmd('slm reset 0')
    t0 = time.time()
    out = sh.cmd(f'@prompt:{P1}:256', 600)
    t1 = time.time()
    m = STATS.search(out)
    if not m:
        raise SystemExit(out[-400:])
    log.state('output', out)
    dec = (int(m[3]) - int(m[1])) / 1000
    log.win('pi-slmos-smol/decode', t1 - dec, t1, tokens=int(m[4]),
            requests=[dict(req=1, t_start=t0, t_end=t1, prompt_ms=int(m[1]), decode_tok_s=float(m[2]),
                           total_ms=int(m[3]), decode_ms=dec * 1000, tokens=int(m[4]), stop=m[5])])
    time.sleep(SETTLE)
    idle(log, 'pi-slmos-smol/idle-post')
    sh.close()


def pilinux(ip, d, cyc, threads):
    log = Log(d, 'pi-linux', cyc)
    ssh(ip, 'mkdir -p /tmp/d1p', 'pi')
    subprocess.run(['scp', '-q', f'{HERE}/load_loop.py', P1, f'pi@{ip}:/tmp/d1p/'], check=True)
    for t in threads:
        pre = f'pi-linux-smol-t{t}'
        ssh(ip, f'nohup ~/d1/llama.cpp/build/bin/llama-server -m ~/d1/SmolLM2-135M-Instruct.Q4_K_M.gguf -c 4096 -t {t} '
                '--host 127.0.0.1 --port 8080 > /tmp/d1p/server.log 2>&1 < /dev/null & for i in $(seq 90); do '
                'curl -sf 127.0.0.1:8080/health >/dev/null && exit 0; sleep 1; done; exit 1', 'pi')
        log.state(f'{pre} before', ssh(ip, PISTATE, 'pi'))
        time.sleep(SETTLE)
        idle(log, f'{pre}/idle-pre')
        o1 = offset(ip, 'pi')
        subprocess.run(['ssh', '-o', 'BatchMode=yes', f'pi@{ip}',
                        f'python3 -I /tmp/d1p/load_loop.py llama {URL["llama"]} /tmp/d1p/p1.txt /tmp/d1p/r.jsonl {LOAD}'],
                       check=True, stdin=subprocess.DEVNULL)
        o2 = offset(ip, 'pi')
        log.state(f'{pre} after load', ssh(ip, PISTATE, 'pi'))
        time.sleep(SETTLE)
        idle(log, f'{pre}/idle-post')
        reqs = [json.loads(x) for x in ssh(ip, 'cat /tmp/d1p/r.jsonl', 'pi').splitlines()]
        off = (o1[0] + o2[0]) / 2
        log.win(f'{pre}/decode', reqs[1]['t_start'] - off, reqs[-1]['t_end'] - off,
                tokens=sum(r['tokens'] for r in reqs[1:]), board_minus_host_s=[o1, o2], requests=reqs)
        ssh(ip, 'pkill -x llama-server; sleep 2', 'pi', check=False)


if __name__ == '__main__':
    what, board, outdir, cycle = sys.argv[1:5]
    os.makedirs(outdir, exist_ok=True)
    if what == 'slmos':
        slmos(board, outdir, int(cycle), float(sys.argv[5]) if len(sys.argv) > 5 else time.time())
    elif what == 'piboot':
        piboot(board, outdir, int(cycle), sys.argv[5])
    elif what == 'pismol':
        pismol(board, outdir, int(cycle))
    elif what == 'pilinux':
        pilinux(board, outdir, int(cycle), sys.argv[5:])
    else:
        jlinux(board, outdir, int(cycle), sys.argv[5:])
