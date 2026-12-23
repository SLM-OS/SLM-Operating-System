import sys, re, time, threading
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as pr
ip, out = sys.argv[1:3]; f = open(out, 'w'); T0 = time.time(); A, B = pr.Shell(ip), pr.Shell(ip)
def c(sh, cmd, t=60):
    o = sh.cmd(cmd, t); f.write(f'=== {time.time():.2f} {cmd}\n{o}\n'); f.flush(); return o
def st(tag):
    o = c(B, 'clocks'); g = lambda p: (re.search(p, o) or [0, '?'])[1].strip()
    print(f'{time.time()-T0:6.1f} {tag:18s} ran[{g(r"cpu ran at +([^M]*)")}] gpu {g(r"gpc0clk +(\d+)")} emc {g(r"emc +(\d+)")} | {g(r"because +(.*)")}; fails {g(r"(\d+) failed raises")}/{g(r"(\d+) failed restores")}', flush=True)
def run(cmd, tag, n=5):
    r = {}; t0 = time.time()
    th = threading.Thread(target=lambda: r.update(o=c(A, cmd, 60), t=time.time()-t0)); th.start()
    for i in range(n):
        time.sleep(.6)
        if th.is_alive(): st(tag)
    th.join(); print('   ->', tag, 'took %.2fs' % r['t'], r['o'].splitlines()[1:3])
    time.sleep(1); st('+1 s'); time.sleep(4.5); st('+5.5 s')
run('lua "local t=0 for i=1,60000000 do t=t+i%7 end print(t)"', 'lua loop')
run('lua local t=0 for i=1,60000000 do t=t+i%7 end print(t)', 'lua loop unquoted')
