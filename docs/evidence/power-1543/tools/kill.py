import sys,time,re,socket
sys.path.insert(0,'docs/evidence/d1-power/tools')
import power_run as p
ip='192.168.4.100'
def ids(sh): return {int(m[1]):m[0].strip() for m in re.finditer(r'^\s*(\d+)\s+.*$',sh.cmd('tasks'),re.M)}
b=p.Shell(ip); 
for i in range(6):
    x=ids(b); a=p.Shell(ip); time.sleep(0.3+i*0.007); y=ids(b); new={k:v for k,v in y.items() if k not in x or x[k].split()[1]!=v.split()[1]}
    for k,v in new.items():
        r=b.cmd(f'kill {k}'); time.sleep(0.1); print(v[:70],'|',r.split('\n')[1][:80],'| gone',k not in ids(b))
    a.close()
time.sleep(1); print(b.cmd('telnetd sessions'))
lat=[]
for i in range(60):
    time.sleep(0.03+(0.0037*i)%0.1); t=time.time(); b.cmd('uptime'); lat.append((time.time()-t)*1000)
lat.sort(); print('uptime round trip after quiet, ms: min %.1f median %.1f max %.1f'%(lat[0],lat[30],lat[-1]))
big='echo '+''.join(chr(97+i%26) for i in range(230)); bad=0
for i in range(40):
    time.sleep(0.15); o=b.cmd(big); bad+= o.count(big)!=1
print('230-char lines damaged',bad,'of 40'); print(b.cmd('uptime')[:200]); b.close()
