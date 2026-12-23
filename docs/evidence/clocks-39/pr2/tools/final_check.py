# final_check.py <ip> <out>: idle load, model load, loop + prompt, and the growing hold on short bursts
import sys,re,time; sys.path.insert(0,'docs/evidence/d1-power/tools'); import power_run as pr
ip,out=sys.argv[1:3]; f=open(out,'w'); B=pr.Shell(ip); T=time.time()
def c(x,t=60):
    o=B.cmd(x,t); f.write(f'=== {time.time():.2f} {x}\n{o}\n'); f.flush(); return o
def st(t):
    o=c('clocks'); g=lambda p:(re.search(p,o) or [0,'?'])[1].strip()
    print(f'{time.time()-T:5.1f} {t:20s} cpu {g(r"cpu asks +(\d+)")} gpu {g(r"gpc0clk +(\d+)")} emc {g(r"emc +(\d+)")} | {g(r"because +(.*)")} | load {g(r"cpu load +([^%]*)")} hold {g(r"busy CPU (\d+) ms")} | changes {g(r"(\d+) clock changes")} fails {g(r"(\d+) failed raises")}/{g(r"(\d+) failed restores")}',flush=True)
def bg(cmd): s=pr.Shell(ip); s.s.sendall(pr.slmos_shell.expand(cmd)[0].encode()+b'\r\n'); return s
print(c('kernel status')[15:90]); st('idle')
print('load', re.search(r'boot memory, (\d+ ms)', c('slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf') ) or c('slm list')); c('slm launch 0 --gpu on'); time.sleep(3)
for i in range(2): print(re.findall(r'\[slm\] ttft.*', c(pr.slmos_shell.expand(f'@prompt:{pr.P1}:64')[0]))); c('slm reset 0')
time.sleep(3); st('after prompts')
l=bg('lua "local t=0 for i=1,700000000 do t=t+i%7 end print(t)"'); time.sleep(1.5); st('loop'); p=bg(f'@prompt:{pr.P1}:64')
for i in range(5): time.sleep(1.3); st('loop + prompt')
time.sleep(10); st('loop over')
for i in range(3):
    c('lua "local t=0 for i=1,60000000 do t=t+i%7 end print(t)"'); st(f'burst {i+1}'); time.sleep(3.2*(1 if i==0 else 1.4)); st('  pause')
