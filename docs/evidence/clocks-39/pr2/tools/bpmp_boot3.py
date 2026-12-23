# bpmp_boot.py <ip> <n> <sha>: scan the newest serial capture, check sha, BPMP readings, one GPU prompt; then shutdown
import sys, re, json, glob, os, time
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as pr
ip, n, sha = sys.argv[1:4]; S = '/tmp/claude-1000/s/066640420220/scratchpad/bpmp-series3'
D = '/home/john/.claude/projects/-home-john-projects-CS-496-Capstone-SLM-Operating-System--claude-worktrees-39/13100939-6fbb-479f-8aeb-a3c1e54bce39/tool-results'
p = max(glob.glob(D + '/toolu_*.txt'), key=os.path.getmtime); age = time.time() - os.path.getmtime(p)
t = json.loads(open(p).read())['result']; open(f'{S}/boot-{n}.txt', 'w').write(t)
bad = [l for l in t.splitlines() if re.search(r'\[ERROR\]|PANIC|Unhandled|BPMP: (timeout|dropped|doorbell)', l)]
warn = [l for l in t.splitlines() if '[WARN]' in l]; new = [l for l in warn if not re.search('RAM disk|ADDRESS_DEVICE|device_open failed|hotplug enumerate', l)]
print(f'boot {n}: capture {age:.0f}s old, prompt={"slmos>" in t}, cold={"Coldboot" in t}, bad={bad}, warns={len(warn)}, new={new}')
t0 = time.time()
while True:
    try: s = pr.Shell(ip); break
    except OSError:
        if time.time() - t0 > 30: raise
        time.sleep(.5)
f = open(f'{S}/run-{n}.txt', 'w')
def c(cmd, t=60):
    o = s.cmd(cmd, t); f.write(f'=== {cmd} {time.time():.2f}\n{o}\n'); f.flush(); return o
print('  sha ok' if sha in c('kernel status') else '  WRONG SHA')
for i in range(3): th = c('thermal')
print('  ', (re.search(r'cpu=.*', th) or ['?' + th[:200]])[0][:110]); o = c('clocks'); print('  ', ' '.join(re.findall(r'(?:emc|gpc0clk|gpusysclk) +\d+ MHz', o)))
m = re.search(r'(qwen\S*\.gguf)', c('ls /boot/models'))[1]; c(f'slm load /boot/models/{m}'); c('slm launch 0 --gpu on')
x = pr.STATS.search(c(f'@prompt:{pr.P1}:128', 60)); print('  ', x and x.group(0)[:60])
o = c('dmesg') if False else ''
try: s.cmd('shutdown', 4)
except (Exception, SystemExit): pass
for _ in range(20):
    if os.system(f'ping -c1 -W1 {ip} >/dev/null'): break
    time.sleep(.5)
time.sleep(3); print('  down', time.strftime('%H:%M:%SZ', time.gmtime()))
