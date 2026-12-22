import sys,time
sys.path.insert(0,'docs/evidence/d1-power/tools')
import power_run as p
b=p.Shell('192.168.4.100')
for n in (100,230):
    t=''.join(chr(97+i%26) for i in range(n)); print(n,repr(b.cmd('echo '+t)))
t=''.join(chr(97+i%26) for i in range(200)); bad=0
for i in range(40):
    time.sleep(0.15); o=b.cmd('echo '+t); bad+= o.count(t)!=1
print('200-char lines not echoed exactly',bad,'of 40')
