# netwatchB.py <ip> <out> <tests>: log clocks and iperf3d status about once a second until <tests> tests are done
import sys, re, time
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as pr
s = pr.Shell(sys.argv[1]); f = open(sys.argv[2], 'w'); N = int(sys.argv[3]); end = time.time() + 2700; last = ''
def c(cmd):
    o = s.cmd(cmd, 15); f.write(f'=== {time.time():.2f} {time.strftime("%H:%M:%SZ", time.gmtime())} {cmd}\n{o}\n'); f.flush(); return o
base = int(re.search(r'completed=(\d+)', c('iperf3d status'))[1])
while time.time() < end:
    st = c('iperf3d status'); n = int(re.search(r'completed=(\d+)', st)[1]) - base; o = c('clocks')
    idle = 'idle' in st.splitlines()[1]
    line = f"done {n} {'idle' if idle else 'RUN '} cpu {re.search(r'cpu asks +(\d+)', o)[1]} emc {re.search(r'emc +(\d+)', o)[1]} changes {re.search(r'(\d+) clock changes', o)[1]} | {re.search(r'because +(.*)', o)[1].strip()} | {(re.search(r'last: .*', st) or [''])[0].strip()}"
    if line != last: print(time.strftime('%H:%M:%SZ', time.gmtime()), line, flush=True); last = line
    if n >= N and idle: break
    time.sleep(3 if idle else .5)
