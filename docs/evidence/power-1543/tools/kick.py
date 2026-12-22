import sys,time,re,socket
sys.path.insert(0,'docs/evidence/d1-power/tools')
import power_run as p
ip='192.168.4.100'; n=int(sys.argv[1])
b=p.Shell(ip); T=[]; bad=0
for i in range(n):
    a=p.Shell(ip); port=a.s.getsockname()[1]; time.sleep(0.05+(i*0.0137)%0.3)
    s=b.cmd('telnetd sessions'); m=re.search(r'(\d+)\s+\S+\s+%d\b'%port,s)
    if not m: print('no row',port,s); continue
    t=time.time(); r=b.cmd('telnetd kick '+m[1]); a.s.settimeout(0.01); got=b''; e=None
    while time.time()-t<6:
        try:
            d=a.s.recv(4096)
            if not d: e='fin'; break
            got+=d
        except socket.timeout: pass
        except OSError as x: e=type(x).__name__; break
    ms=(time.time()-t)*1000; T.append(ms)
    if e is None or ms>200: bad+=1; print(i,m[1],port,e,round(ms),r.split('\n')[1],got[-80:],b.cmd('telnetd sessions'))
    a.close()
T.sort(); print('kicks',len(T),'slow or never',bad,'ms median %.0f max %.0f'%(T[len(T)//2],T[-1]))
