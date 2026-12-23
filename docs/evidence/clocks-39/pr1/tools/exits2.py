import sys,time,re,threading; sys.path.insert(0,'docs/evidence/d1-power/tools'); import power_run as pr
ip='192.168.4.100'; B=pr.Shell(ip); f=open(sys.argv[1]+'/gov-exits2.txt','a')
def c(cmd,t=60):
    o=B.cmd(cmd,t); f.write('### '+cmd+'\n'+o+'\n'); return o
def st(tag):
    o=c('clocks'); print(tag, {k:(re.search(p,o) or [0,'?'])[1] for k,p in dict(gpu=r'gpc0clk +(\d+)',emc=r'emc +(\d+)',run=r'(\d+) inference',begun=r'(\d+) since boot',raisef=r'(\d+) failed raises').items()}, re.search(r'governor +([^;]*)',o)[1], flush=True)
def tid(name): return re.findall(r'^\s*(\d+)\s+'+name+r'\s',c('tasks'),re.M)
g=tid('cpu_boost'); print('governor id',g, c('kill '+g[0]).splitlines()[1:-1]); st('just killed'); time.sleep(2.6); print('new id',tid('cpu_boost')); st('replaced')
def start():
    A=pr.Shell(ip); A.cmd('slm reset 0'); A.s.sendall(pr.slmos_shell.expand(f'@prompt:{pr.P1}:1024')[0].encode()+b'\r\n'); time.sleep(1); return A
before=set(tid(r'shell-tcp\d+')); A=start(); new=set(tid(r'shell-tcp\d+'))-before; st('prompt running')
print('kill prompt task',new,c('kill '+new.pop(),20).splitlines()[1:-1]); time.sleep(4.5); st('4.5 s after the kill')
A=start(); st('prompt running'); g=tid('cpu_boost'); c('kill '+g[0]); A.s.close(); time.sleep(6); st('governor killed + connection dropped, 6 s'); print(c('slm list')[-300:])
for mode in ('auto','fixed'):
    c('clocks '+mode); time.sleep(4 if mode=='auto' else 0)
    for cmd in ('nvgpu cold check','bench eviction-decide --cands 16 --iters 200','bench context'):
        print('##',mode,cmd); print('\n'.join(c(cmd,60).splitlines()[1:-1])[-900:],flush=True)
c('clocks auto')
