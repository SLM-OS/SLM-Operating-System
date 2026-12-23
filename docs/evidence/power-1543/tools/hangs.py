import sys,re,json,time
sys.path.insert(0,'docs/evidence/d1-power/tools')
import power_run as pr
out=open(sys.argv[1],'a'); kinds=sys.argv[2].split(',')
sh=pr.Shell('192.168.4.100')
def c(x,l=60):
    o=sh.cmd(x,l); out.write(json.dumps(dict(t=time.time(),cmd=x,out=o))+'\n'); out.flush(); return o
if 'blocks=' not in c('slm list'): c('slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf')
ref=None
def prompt(s): 
    o=c(f'slm prompt {s} --raw --max 24 "The capital of France is"',90); return o.split('is"\n',1)[-1].split('\n[slm]')[0]
def launch():
    o=c('slm launch 0 --ctx 1024 --sampler greedy --seed 1 --gpu on'); return re.search(r'session=(\d+) backend=(\S+ \S+)',o).group(1,2)
s,b=launch(); ref=prompt(s); c(f'slm close {s}'); print('reference:',repr(ref[:80]),b)
ok=0
for i,k in enumerate(kinds):
    c(f'slm gpu inject {k}'); s,b=launch(); t=time.time(); p=prompt(s); dt=time.time()-t
    g=c('nvgpu cold cg').split('\n')[1]; cl=c(f'slm close {s}'); same=p==ref
    good=same and 'on' in g and ', 0 differ' in g; ok+=good
    print(i+1,k,b[:12],f'{dt:.1f}s','text same' if same else repr(p[:80]),g,flush=True)
print('ok',ok,'of',len(kinds)); print(c('slm outcheck 0',60).split('\n')[1][:160]); sh.close()
