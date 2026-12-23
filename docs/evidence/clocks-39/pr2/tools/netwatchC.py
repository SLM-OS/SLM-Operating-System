# netwatchC.py <ip> <out>: iperf3d status every 4 s; `clocks` only after 2 tests are done; ends after 6
import sys, re, time
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as pr
s = pr.Shell(sys.argv[1]); f = open(sys.argv[2], 'w'); end = time.time() + 5400
def c(cmd):
    o = s.cmd(cmd, 15); f.write(f'=== {time.time():.2f} {time.strftime("%H:%M:%SZ", time.gmtime())} {cmd}\n{o}\n'); f.flush(); return o
print(c('iperf3d start')); base = int(re.search(r'completed=(\d+)', c('iperf3d status'))[1])
print('changes before', re.search(r'(\d+) clock changes', c('clocks'))[1], flush=True)
while time.time() < end:
    st = c('iperf3d status'); n = int(re.search(r'completed=(\d+)', st)[1]) - base; idle = 'idle' in st.splitlines()[1]
    if n >= 2:
        o = c('clocks'); g = lambda p: (re.search(p, o) or [0, '?'])[1].strip()
        if not idle or n >= 6 or n == 2: print(time.strftime('%H:%M:%SZ', time.gmtime()), 'done', n, 'idle' if idle else 'RUN', 'cpu', g(r'cpu asks +(\d+)'), 'emc', g(r'emc +(\d+)'), 'load', g(r'cpu load +([^%]*)'), 'hold', g(r'busy CPU (\d+) ms'), 'changes', g(r'(\d+) clock changes'), '|', g(r'x') and (re.search(r'last: .*', st) or [''])[0].strip()[-90:], flush=True)
    if n >= 6 and idle: break
    time.sleep(4)
