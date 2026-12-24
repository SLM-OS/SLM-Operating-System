#!/usr/bin/env python3
"""w.py <board> <ip> <log dir> <part>...: part W of SERIES-PART2.md, one command at a time; stops at the first fault"""
import hashlib, os, re, socket, struct, subprocess, sys, time
S = '<scratch>'; W = f'{S}/wt/p2-head'; P = f'{S}/ev/1693/p2'
sys.path.insert(0, f'{W}/docs/evidence/d1-power/tools')
import power_run as p
board, ip, D = sys.argv[1:4]; os.makedirs(D, exist_ok=True); bad = 0; sh = None; NC = 6 if board == 'jet' else 4
def log(t):
    t = t.replace(ip, '<board>'); open(f'{D}/w.log', 'a').write(t + '\n')
def res(ok, t):
    global bad; bad += not ok; t = f'{"ok  " if ok else "FAIL"} {t}'; print(t, flush=True); log(t)
def cmd(c, limit=300, errors=False, s=None):
    t = time.time(); o = (s or sh).cmd(c, limit); log(f'>>> {p.iso(t)} {c[:110]}\n{o}\n<<< {time.time() - t:.1f} s')
    if re.search(r'PANIC|PAGE FAULT|\bFAULT\b|Unhandled|[Pp]ermission fault', o) or (not errors and '[ERROR]' in o):
        print(o[-1500:].replace(ip, '<board>')); print('STOP'); sys.exit(1)
    return o.split('\n', 1)[1] if '\n' in o else o
def cpus(t):
    o = cmd('cpu'); res(f'{NC} online / {NC} total' in o, f'{t}: {NC} CPUs online'); o = cmd('canary'); res('intact' in o, f'{t}: canaries intact')
def put(f, r):
    x = subprocess.run(['python3', f'{W}/scripts/tools/slm-put.py', ip, f, r], capture_output=True, text=True, timeout=240); log(f'>>> upload {os.path.basename(f)}\n{(x.stdout + x.stderr)[-900:]}'); return x.returncode == 0
def get(r, out):
    x = subprocess.run(['python3', f'{W}/scripts/tools/slm-get.py', '--host', ip, '--port', '2323', '--remote', r, '--out', out, '--quiet'], capture_output=True, text=True, timeout=240); log(f'>>> download {r}\n{(x.stdout + x.stderr)[-900:]}')
    return hashlib.sha256(open(out, 'rb').read()).hexdigest() if x.returncode == 0 else None
def telnet():
    a, b = p.Shell(ip), p.Shell(ip); n = 0
    for i in range(5):
        for s in (a, b): s.s.sendall(b'uptime\r\n' if i % 2 else b'mem\r\n')
        for s in (a, b): o = s.read(30); log(o); n += len(o) > 20
    res(n == 10, f'two sessions at once: {n} of 10 commands answered'); cmd('telnetd sessions'); b.close(); time.sleep(1); o = cmd('uptime', s=a); res(len(o) > 20, 'the other session goes on after one is closed'); a.close()
def files():
    want = hashlib.sha256(open(f'{P}/w1693.bin', 'rb').read()).hexdigest()
    res(put(f'{P}/w1693.bin', '/mnt/files/w1693.bin'), 'upload of 200000 bytes'); g = get('/mnt/files/w1693.bin', f'{D}/.back.bin'); res(g == want, f'read back, sha256 {str(g)[:16]}, sent {want[:16]}')
    for c in ('mkdir /mnt/files/wd', 'write /mnt/files/wd/a.txt first-line', 'append /mnt/files/wd/a.txt second-line', 'cp /mnt/files/wd/a.txt /mnt/files/wd/b.txt', 'mv /mnt/files/wd/b.txt /mnt/files/wd/c.txt'): cmd(c)
    o = cmd('cat /mnt/files/wd/c.txt'); res('first-line' in o and 'second-line' in o, 'write, append, cp, mv: contents as written'); o = cmd('ls /mnt/files/wd'); res('a.txt' in o and 'c.txt' in o and 'b.txt' not in o, 'the directory lists the two files')
    for c in ('rm /mnt/files/wd/a.txt', 'rm /mnt/files/wd/c.txt', 'rm /mnt/files/wd'): cmd(c)
    res('wd/' not in cmd('ls /mnt/files'), 'rm: files and directory gone'); log(cmd('sync'))
def lua():
    res(put(f'{P}/w1693.lua', '/mnt/files/w1693.lua') and put(f'{P}/w1693-fail.lua', '/mnt/files/w1693-fail.lua'), 'two scripts uploaded')
    for x in ('lua', 'lua-admin'):
        o = cmd(f'{x} /mnt/files/w1693.lua'); res(all(k in o for k in ('W table 2000', 'W words 35', 'SO-MLS', 'W caught false attempt to index', 'W gc true', f'W cpus {NC}', 'W done')) and (x == 'lua' or 'written-from-lua' in o), f'{x}: every line of the script')
    o = cmd('lua /mnt/files/w1693-fail.lua', errors=True); res('W wanted error' in o, 'the script that fails says so and the shell goes on'); o = cmd('lua -e "print(6*7)"'); res('42' in o, 'lua -e')
def policies():
    o = cmd('sched policy')
    for x in ('ai_mlp', 'heuristic') if 'ai_mlp' in o else ('heuristic',):
        cmd(f'sched policy {x}'); res(f'{x} (active)' in cmd('sched policy'), f'sched policy {x}'); o = cmd('bench smp'); res(o.count('COMPLETED') == NC - 1, f'bench smp under {x}')
    for x in ('cacheus', 'lru'): cmd(f'eviction policy {x}'); res(re.search(rf'Weight pool policy: +{x}', cmd('eviction policy'), re.I), f'eviction policy {x}')
def programs():
    for c in ('run hello', 'userelf', 'usertest', 'mmaptest'): cmd(c); time.sleep(3)
    cpus('after the user programs')
def errors():
    for c, w in (('nosuchcommand', 'Unknown'), ('cat /mnt/files/none.txt', ''), ('slm load /mnt/files/none.gguf', ''), ('model load /mnt/files/none.onnx', ''), ('run test', 'Unknown program')):
        o = cmd(c, errors=True); res(w in o and len(o) > 12, f'{c}: {" ".join(o.split())[:90]}')
def onnx():
    res(put(f'{W}/models/test/mnist.onnx', '/mnt/files/w-mnist.onnx'), 'ONNX file uploaded'); cmd('model load /mnt/files/w-mnist.onnx'); o = cmd('model list'); m = re.search(r'^\s*\[?(\d+)\]?\s.*\bw-mnist', o, re.M); res(m, 'model list shows it')
    if m: cmd(f'model info {m[1]}'); o = cmd(f'model infer {m[1]}', errors=True); res("Inference on 'w-mnist' completed" in o, 'it infers'); cmd(f'model unload {m[1]}')
    res('w-mnist' not in cmd('model list'), 'gone after unload'); cmd('rm /mnt/files/w-mnist.onnx')
def reply(o): m = re.search(r'^(.*?)\n\[slm\] ttft', o, re.S); return m[1] if m else None
def slm():
    B = f'{W}/scripts/bench/prompts'; M = [('qwen', 'qwen2.5-1.5b-instruct-q4_k_m.gguf', B), ('llama', 'llama-3.2-1b-instruct-q4_k_m.gguf', f'{B}/llama32')]
    for n, g, d in M if board == 'jet' else M[1:]:
        r = []; path = f'/boot/models/{g}' if board == 'jet' else sys.argv[4 + sys.argv[4:].index('slm') + 1]
        for k in range(2):
            cmd(f'slm load {path}'); cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1'); r.append(reply(cmd(f'@prompt:{d}/p1.txt:32')))
            if k == 0: cmd('slm reset 0'); r.append(reply(cmd(f'@prompt:{d}/p1.txt:32')))
            cmd('slm stats 0'); cmd('slm close 0'); cmd('slm unload 0')
        res(r[0] and r[0] == r[1] == r[2], f'{n}: text after reset and after unload and load equals the first, {str(r[0])[:50]!r}')
def pislm():   # Pi 5: the store is too small for the model, so "load again" is a second upload over TCP
    r = []
    for k in range(2):
        if k:
            x = subprocess.run(['python3', f'{S}/ev/1693/board4.py', 'upload', ip, f'{D}/w-upload.log'], capture_output=True, text=True, timeout=400); log('>>> second upload\n' + (x.stdout + x.stderr)[-600:]); res(x.returncode == 0, 'the model uploaded and loaded again')
        res('session=0' in cmd('slm launch 0 --ctx 4096 --sampler greedy --seed 1'), 'launch'); r.append(reply(cmd(f'@prompt:{p.P1}:32')))
        if not k: cmd('slm reset 0'); r.append(reply(cmd(f'@prompt:{p.P1}:32')))
        cmd('slm stats 0'); cmd('slm close 0'); cmd('slm unload 0'); res('smol' not in cmd('slm list'), 'unloaded')
    res(r[0] and r[0] == r[1] == r[2], f'smol: text after reset and after unload and load equals the first, {str(r[0])[-60:]!r}')
def jetson():
    cmd('clocks fixed'); res('fixed' in cmd('clocks'), 'clocks fixed'); cmd('clocks auto'); res('auto' in cmd('clocks'), 'clocks auto')
    cmd('thermal fan 120'); time.sleep(5); res('120' in cmd('thermal fan'), 'thermal fan 120'); cmd('thermal fan auto'); time.sleep(3); res('auto' in cmd('thermal fan'), 'thermal fan auto')
    cmd('ifconfig'); cmd('netstat'); cmd('rtl status'); cmd('xhci')
def camera():   # imx219 and csidiag print on the console only: wcon.py checks them there
    cmd('imx219', errors=True); cmd('csidiag', errors=True); cmd('camstate'); o = cmd('lua-admin /mnt/files/camera_metrics.lua 20 imx219-0', errors=True)
    m = re.search(r'metrics end ok=yes captures=(\d+) success=(\d+)', o); res(m and m[1] == m[2], f'Lua captures: {m and m[0]}'); cmd('imx219', errors=True)
def after():
    cpus('after W'); cmd('mem'); cmd('ipc'); cmd('tasks'); time.sleep(120); cpus('after 2 minutes idle')
def cut():
    x = p.Shell(ip); cmd('uptime', s=x); time.sleep(3); x.s.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0)); x.s.close(); time.sleep(5); cmd('tasks'); cmd('telnetd sessions'); cpus('after a session that was cut off')
time.sleep(8); sh = p.Shell(ip)
for part in sys.argv[4:]:
    if part in globals() and callable(globals()[part]): print(f'== {part}', flush=True); log(f'== {part}'); globals()[part]()
cmd('poke'); sh.close(); print('FAILED:', bad); log(f'FAILED: {bad}')
