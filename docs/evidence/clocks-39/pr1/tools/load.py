# load.py <ip> <outfile>: model load + launch times, two load/launch rounds, then two prompts
import sys, time, re
sys.path.insert(0, 'docs/evidence/d1-power/tools')
import power_run as pr
s = pr.Shell(sys.argv[1]); f = open(sys.argv[2], 'w')
def c(cmd, t=60):
    a = time.time(); o = s.cmd(cmd, t); d = time.time() - a; f.write(f'=== {cmd} {d:.3f}s\n{o}\n'); return o, d
o, _ = c('ls /boot/models'); print(o)
m = re.search(r'(\S*[Qq]wen\S*\.gguf)', o)[1]
o, d = c(f'slm load /boot/models/{m.split("/")[-1]}'); print(f'load {d:.2f}s', o[-300:])
o, d = c('slm launch 0 --gpu on'); print(f'launch {d:.2f}s', o[-300:])
for i in range(2):
    c('slm reset 0'); o, _ = c(f'@prompt:{pr.P1}:256', 90); x = pr.STATS.search(o); print(x and x.group(0)[:200])
