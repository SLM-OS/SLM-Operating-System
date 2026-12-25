#!/usr/bin/env python3
"""usage: SSHPASS=.. board_admin.py <ip> <drops> [seed] [telnet port] [ssh port]
Rounds of three SSH clients (logged in one after the other: #1838), each
dropped at a random moment while `admin` draws. After a round every session
task must be gone within 15 s. Stops at the first one left. Exit 0 = ok."""
import sys,os,time,random,threading
ip,want=sys.argv[1],int(sys.argv[2]); random.seed(int(sys.argv[3]) if len(sys.argv)>3 else 1); sys.argv=['x',ip,'ssh']+sys.argv[4:]
src=open(os.path.join(os.path.dirname(os.path.abspath(__file__)),'board_clients.py')).read()
exec(src[:src.index("cases=[")])
lk=threading.Lock(); n=nologin=bad=0; t0=time.time(); base=count()
def one(res,k,h):
    with lk: x=Ssh()
    if b'slmos>' in x.hello: x.send('admin'); o=x.rx(h); res[k]=1+(b'quit' in o)
    x.close()
while n<want and not bad and nologin<10:
    res=[0]*3; th=[threading.Thread(target=one,args=(res,k,.3+random.random()*2.5)) for k in range(3)]
    [t.start() for t in th]; [t.join() for t in th]; n+=sum(r>0 for r in res); nologin+=res.count(0); t=time.time()
    while time.time()-t<15 and count()>base: time.sleep(.2)
    bad=count()-base; print('%4.0f s: %d drops, no login %d, admin seen %s, left %d'%(time.time()-t0,n,nologin,[r==2 for r in res],bad),flush=True)
ctl.close(); print('drops',n,'left',bad,'no login',nologin); sys.exit(bad!=0 or n<want)
