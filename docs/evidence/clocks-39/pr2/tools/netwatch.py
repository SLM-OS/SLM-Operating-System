# netwatch.py <ip> <out>: log clocks every 2 s; after 6 completed iperf3 tests switch to fixed, after 12 back to auto and exit
import sys, re, time
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as pr
s = pr.Shell(sys.argv[1]); f = open(sys.argv[2], 'w'); mode = 'auto'; end = time.time() + 1500
def c(cmd):
    o = s.cmd(cmd, 15); f.write(f'=== {time.time():.2f} {time.strftime("%H:%M:%SZ", time.gmtime())} {cmd}\n{o}\n'); f.flush(); return o
while time.time() < end:
    st = c('iperf3d status'); n = int(re.search(r'completed=(\d+)', st)[1]); o = c('clocks')
    print(time.strftime('%H:%M:%SZ', time.gmtime()), mode, 'done', n, 'idle' if 'idle' in st else 'RUNNING', 'emc', re.search(r'emc +(\d+)', o)[1], flush=True)
    if n >= 6 and mode == 'auto' and 'idle' in st: print(c('clocks fixed')[:120]); mode = 'fixed'
    if n >= 12 and 'idle' in st: c('clocks auto'); print('all done'); break
    time.sleep(2)
