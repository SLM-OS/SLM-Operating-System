#!/usr/bin/env python3
"""usage: SSHPASS=.. board_flood.py <ip>
Four SSH clients, each running a script that reads no input, are dropped with
40 KB unread. Waits up to 240 s for their tasks to go, then logs in a fifth
time. Counts tasks over telnet. Needs all four SSH places free. Exit 0 = ok."""
import sys,tty,os,time
ip=sys.argv[1]; sys.argv=['x',ip,'ssh']
src=open(os.path.join(os.path.dirname(os.path.abspath(__file__)),'board_clients.py')).read()
exec(src[:src.index("cases=[")])
base=count(); xs=[]; bad=0
for i in range(4):
    x=Ssh()
    if b'slmos>' not in x.hello: sys.exit('login %d: no prompt %r'%(i+1,x.hello[-200:]))
    x.send('lua -e "print(1) slm.sleep(3600000)"'); x.rx(2)
    tty.setraw(x.m); os.set_blocking(x.m,False); n=0; e=time.time()+20
    while n<40000 and time.time()<e:
        try: n+=os.write(x.m,b'y'*1024)
        except BlockingIOError: time.sleep(.05)
    time.sleep(1); xs.append(x); print('client',i+1,'typed',n,'bytes',flush=True)
    if n<40000: bad+=1
run=count(); t=time.time()
for x in xs: x.close()
print('before',base,'running',run,flush=True); bad+=run!=base+4; left=last=run
while left>base and time.time()-t<240:
    time.sleep(3); left=count()
    if left!=last: print('%4.0f s: %d left'%(time.time()-t,left-base),flush=True); last=left
bad+=left>base
x=Ssh(); ok=b'slmos>' in x.hello; bad+=not ok; x.close(); print('fifth login','ok' if ok else 'BAD %r'%x.hello[-200:])
ctl.close(); print('bad',bad); sys.exit(bad!=0)
