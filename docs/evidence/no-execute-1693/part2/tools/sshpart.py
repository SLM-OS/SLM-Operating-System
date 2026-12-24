#!/usr/bin/env python3
"""sshpart.py <ip> <outdir>: the SSH part on the NET_SSHD=ON image. User and key are made for this run only."""
import os, pty, random, re, signal, subprocess, sys, time
S = '<scratch>'; P = f'{S}/ev/1693/p2'
sys.path.insert(0, f'{S}/wt/p2-head/docs/evidence/d1-power/tools')
import power_run as p
ip, d = sys.argv[1:3]; os.makedirs(d, exist_ok=True); pw = open(f'{P}/.sshpw').read().strip()
L = open(f'{d}/ssh.log', 'a'); bad = 0
def scrub(t): return t.replace(pw, '***').replace(ip, '<board>')
def w(t): print(scrub(t), flush=True)
def log(t): L.write(scrub(t) + '\n'); L.flush()
def res(ok, t):
    global bad; bad += not ok; w(('ok   ' if ok else 'FAIL ') + t); log(('ok   ' if ok else 'FAIL ') + t)
def clean(b): return re.sub(r'\x1b\[[0-9;?]*[A-Za-z]', '', b.decode('utf-8', 'replace')).replace('\r', '')
time.sleep(8)
tel = p.Shell(ip)
def tc(c, t=120):
    o = tel.cmd(c, t); log(f'telnet> {c}\n{o}'); return o
L0 = tc('sshd status'); fp = re.search(r'SHA256:\S+', tc('sshd fingerprint')); fp = fp.group(0) if fp else ''
o = tc('adduser tester ' + pw); o = o if 'ok' in o else tc('passwd tester ' + pw); res(': ok' in o, 'a user made for this run')
kh = f'{d}/known_hosts'
if os.path.exists(kh): os.unlink(kh)
def args(n, key, strict):
    o = ['ssh', '-tt', '-v', '-E', f'{d}/client-{n}.log', '-F', 'none', '-p', '2222', '-o', f'StrictHostKeyChecking={strict}', '-o', f'UserKnownHostsFile={kh}', '-o', 'IdentityAgent=none', '-o', 'NumberOfPasswordPrompts=1', '-o', 'ConnectTimeout=20']
    if key == 'only': o += ['-i', f'{P}/.sshkey', '-o', 'IdentitiesOnly=yes', '-o', 'PreferredAuthentications=publickey']
    elif key == 'first': o += ['-i', f'{P}/.sshkey', '-o', 'IdentitiesOnly=yes', '-o', 'PreferredAuthentications=publickey,password']
    else: o += ['-o', 'PubkeyAuthentication=no']
    return o + [f'tester@{ip}']
class Ssh:
    def __init__(s, n, key=None, strict='yes'):
        s.n = n; s.m, sl = pty.openpty(); t = time.time()
        s.p = subprocess.Popen(['sshpass', '-e'] + args(n, key, strict), stdin=sl, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=dict(os.environ, SSHPASS=pw)); os.close(sl)
        os.set_blocking(s.p.stdout.fileno(), False); s.o = s.rx(60); s.t = time.time() - t; log(f'--- login {n} ({s.t:.1f} s)\n{s.o}')
        s.ok = s.o.rstrip().endswith('slmos>')
    def rx(s, t, n=1):
        """until the n-th prompt with nothing after it"""
        b = b''; e = time.time() + t
        while time.time() < e:
            try: x = os.read(s.p.stdout.fileno(), 65536)
            except BlockingIOError:
                if len(re.findall(r'slmos>', clean(b))) >= n and clean(b).rstrip().endswith('slmos>'): break
                time.sleep(.05); continue
            if not x: break
            b += x
        return clean(b)
    def send(s, b):
        while b: k = os.write(s.m, b[:1024]); b = b[k:]
    def cmd(s, c, t=60):
        s.send(c.encode() + b'\r'); o = s.rx(t); log(f'ssh{s.n}> {c[:100]}{"..." if len(c) > 100 else ""}\n{o}'); return o
    def newkeys(s): return open(f'{d}/client-{s.n}.log').read().count('SSH2_MSG_NEWKEYS received')
    def logout(s):
        s.send(b'\r'); time.sleep(.5); s.rx(5); s.send(b'~.')
        try: s.p.wait(15); r = True
        except subprocess.TimeoutExpired: s.p.kill(); r = False
        os.close(s.m); return r
a = Ssh(1, strict='accept-new'); res(a.ok, f'login by password, {a.t:.1f} s')
k = subprocess.run(['ssh-keygen', '-lf', kh], capture_output=True, text=True).stdout; res(bool(fp) and fp in k, 'the host key the client saw is the one the board prints')
for c, pat in (('kernel status', 'running kernel'), ('cpu', 'online'), ('whoami', 'ssh'), ('canary', 'intact'), ('usertest', 'ok')):
    res(re.search(pat, a.cmd(c)) is not None, f'command: {c}')
r = random.Random(1693); W = lambda n: ''.join(r.choice('abcdefghijkmnpqrstuvwxyzABCDEFGHJKLMNPQRSTUVWXYZ23456789') for _ in range(n))
def cat(f):
    out = ''
    for off in range(0, 12000, 2000):
        o = a.cmd(f'cat {f} {off} 2000'); m = re.search(r'\[offset=\d+, read=(\d+) bytes\]\n', o)
        if not m or m[1] == '0': break
        out += o[m.end():].replace('slmos>', '').replace('\n', '').rstrip() if int(m[1]) < 2000 else o[m.end():].rsplit('slmos>', 1)[0].replace('\n', '')[:2000]
    return out
def paste(tag):
    one = ' '.join(W(9) for _ in range(400))
    a.cmd(f'write /mnt/files/p1-{tag}.txt "{one}"'); body = cat(f'/mnt/files/p1-{tag}.txt')
    res(body == one, f'{tag}: one pasted line of {len(one)} characters reads back the same ({len(body)})')
    rows = [W(90) for _ in range(60)]; a.cmd(f'write /mnt/files/p2-{tag}.txt start')
    text = ''.join(f'append /mnt/files/p2-{tag}.txt {x}\r' for x in rows).encode(); a.send(text); o = a.rx(90, len(rows)); log(f'(paste of {len(text)} bytes)\n{o[-400:]}')
    body = cat(f'/mnt/files/p2-{tag}.txt')
    res(body == 'start' + ''.join(rows), f'{tag}: a paste of {len(rows)} lines, {len(text)} bytes, reads back the same ({len(body)} characters)')
paste('before')
n0 = a.newkeys(); a.send(b'\r'); a.rx(5); a.send(b'~R'); e = time.time() + 30
while a.newkeys() == n0 and time.time() < e: time.sleep(.2)
res(n0 == 1 and a.newkeys() == n0 + 1, f'key renewal in the running session: {n0} -> {a.newkeys()} key exchanges')
res('running kernel' in a.cmd('kernel status'), 'the same session goes on after the renewal'); paste('after')
res(a.logout(), 'logout')
k = subprocess.run(args('key', 'only', 'yes'), stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=90)
res(k.returncode == 255 and 'Permission denied' in k.stderr + open(f'{d}/client-key.log').read(), 'login by key alone is refused (the image has password login only)')
b = Ssh(2, key='first'); t = open(f'{d}/client-2.log').read()
res(b.ok and 'continue: password' in t and 'using "password"' in t, f'second login, key preferred: the server offers password only, which is taken, {b.t:.1f} s')
res('online' in b.cmd('cpu'), 'command in the second session'); res(b.logout(), 'logout')
time.sleep(3); o = tc('sshd status'); n = [int(x) for x in re.findall(r'kex_fail=(\d+)', L0 + o)]; res(n[1] == n[0] + 1 and re.search(r'active=0\b', o), 'one failed exchange, the client with a key only; none active; ' + (re.search(r'sshd: .*', o) or [''])[0])
tel.close(); time.sleep(3); tel = p.Shell(ip)
res(len(re.findall('sshd-', tc('tasks'))) <= 1, 'no session task left'); res('intact' in tc('canary'), 'canaries intact'); res(re.search(r'(\d+) online / \1 total', tc('cpu')) is not None, 'all CPUs online')
w(f'FAILED: {bad}'); log(f'FAILED: {bad}'); tc('poke'); tel.close()
