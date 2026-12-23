# gov_boot.py <ip> <n> <sha>: scan the newest serial capture, idle clocks, fixed-mode latencies, busy loop, two GPU prompts, clocks low again; then shutdown
import sys, re, json, glob, os, time
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as pr
ip, n, sha = sys.argv[1:4]; S = '/tmp/claude-1000/s/066640420220/scratchpad/gov-series'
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
FAIL = []
def clk(tag, want=None):
    o = c('clocks'); g = lambda p: (re.search(p, o) or [0, '?'])[1].strip()
    v = [g(r'cpu asks +(\d+)'), g(r'gpc0clk +(\d+)'), g(r'emc +(\d+)')]
    print(f'   {tag:14s} {g(r"mode +([^,]*)")} cpu {v[0]} gpu {v[1]} emc {v[2]} | {g(r"because +(.*)")} | fails {g(r"(\d+) failed raises")}/{g(r"(\d+) failed restores")} changes {g(r"(\d+) clock changes")}')
    if want and (v[:2] != want[:2] or (want[2] and v[2] != want[2])): FAIL.append(tag)
    if g(r'(\d+) failed raises') != '0' or g(r'(\d+) failed restores') != '0': FAIL.append(tag + ' failed change')
    return o
LOW, HIGH, CPU = ['729', '306', None], ['1728', '1020', '3199'], ['1728', '306', '3199']   # EMC low is a floor: BPMP may hold it up some seconds
if len(re.findall(r'\bcpu_boost\b', c('tasks'))) != 1: FAIL.append('governor tasks')
clk('idle', LOW)
if 'FAILED' in c('clocks fixed'): FAIL.append('clocks fixed')
clk('fixed', HIGH); r = {'context': [], 'ipc cross': []}
for i in range(3):
    r['context'].append(int(re.search(r'Mean:\s+(\d+) ns', c('bench context 1 1000'))[1]))
    r['ipc cross'].append(int(re.search(r'Mean:\s+(\d+) ns', c('bench ipc cross'))[1]))
o = clk('after bench', HIGH)
if not re.search(r'mode +fixed, 0 clock changes', o): FAIL.append('changed during bench')
print('   ', r); c('clocks auto'); time.sleep(1.8)
c('lua "local t=0 for i=1,90000000 do t=t+i%7 end print(t)"'); clk('after loop', CPU); time.sleep(5)
m = re.search(r'(qwen\S*\.gguf)', c('ls /boot/models'))[1]; c(f'slm load /boot/models/{m}'); c('slm launch 0 --gpu on'); time.sleep(1.5)
for i in range(2):
    c('slm reset 0'); x = pr.STATS.search(c(f'@prompt:{pr.P1}:128', 60)); print('   ', x and x.group(0)[:60])
    if not x: FAIL.append('prompt')
clk('after prompt', HIGH); time.sleep(5); clk('5 s later', LOW)
print('   RESULT', 'PASS' if not (FAIL or bad or new) and 'slmos>' in t and 'Coldboot' in t else f'FAIL {FAIL}')
try: s.cmd('shutdown', 4)
except (Exception, SystemExit): pass
for _ in range(20):
    if os.system(f'ping -c1 -W1 {ip} >/dev/null'): break
    time.sleep(.5)
time.sleep(3); print('  down', time.strftime('%H:%M:%SZ', time.gmtime()))
