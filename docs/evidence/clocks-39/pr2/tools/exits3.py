# exits3.py <ip> <out>: exit paths and mixed holders with three clock domains
import sys, re, time, threading
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as pr
ip, out = sys.argv[1:3]; f = open(out, 'w'); T0 = time.time(); B = pr.Shell(ip)
def c(cmd, t=60, sh=None):
    o = (sh or B).cmd(cmd, t); f.write(f'=== {time.time():.2f} {cmd}\n{o}\n'); f.flush(); return o
def st(tag):
    o = c('clocks'); g = lambda p: (re.search(p, o) or [0, '?'])[1].strip()
    print(f'{time.time()-T0:6.1f} {tag:34s} cpu {g(r"cpu asks +(\d+)")} gpu {g(r"gpc0clk +(\d+)")} emc {g(r"emc +(\d+)")} | {g(r"governor +([^;]*)")} | {g(r"because +(.*)")}; fails {g(r"(\d+) failed raises")}/{g(r"(\d+) failed restores")}', flush=True)
def tid(n): return re.findall(r'^\s*(\d+)\s+' + n + r'\s', c('tasks'), re.M)
LOOP = 'lua "local t=0 for i=1,300000000 do t=t+i%7 end print(t)"'
def bg(cmd):
    s = pr.Shell(ip); s.s.sendall(pr.slmos_shell.expand(cmd)[0].encode() + b'\r\n'); return s
def prompt(n): c('slm reset 0'); return bg(f'@prompt:{pr.P1}:{n}')
a = prompt(1024); time.sleep(1); c('slm stop 0'); time.sleep(3); st('slm stop, 3 s'); a.s.close()
b0 = set(tid(r'shell-tcp\d+')); a = prompt(1024); time.sleep(1); n = set(tid(r'shell-tcp\d+')) - b0; st('prompt'); c('kill ' + n.pop(), 20); time.sleep(4); st('prompt killed, 4 s')
b0 = set(tid(r'shell-tcp\d+')); a = bg(LOOP); time.sleep(1.3); n = set(tid(r'shell-tcp\d+')) - b0; st('lua loop'); c('kill ' + n.pop(), 20); time.sleep(3); st('loop killed, 3 s')
a = bg(LOOP); time.sleep(1.3); st('lua loop'); p = prompt(128); time.sleep(1); st('loop + prompt'); time.sleep(3); st('prompt over, loop on'); time.sleep(4); st('loop over')
a = prompt(1024); time.sleep(1); c('kill ' + tid('cpu_boost')[0]); a.s.close(); time.sleep(6); st('governor killed + line dropped, 6 s')
print(c('slm outcheck 0')[-160:]); time.sleep(4); st('after outcheck')
