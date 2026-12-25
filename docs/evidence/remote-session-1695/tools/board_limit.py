#!/usr/bin/env python3
"""usage: SSHPASS=.. board_limit.py <ip> [ssh port] [slow rate, bytes/s, default 4096]
The 60 s limit for a paused SSH client that blocks another command (#1814),
with real OpenSSH clients. Needs all four session places. Two ways to pause:
"unread" = nobody reads ssh's output pipe; "stopped" = SIGSTOP to ssh itself,
not to sshpass, checked in /proc (state T).
 1. A `lua-admin`, unread; W `kill 4000000000`, which waits for A's lock from
    the start: A closed, W answered 55 to 75 s after the pause.
    Beside it B idle at the prompt, C `lua`, stopped.
 2. D `lua-admin`, stopped, nobody waits: still there after 130 s. Then W's
    `kill`: answered within 5 s, D closed. B and C work after both.
 3. E `lua-admin`, reads slowly for 200 s while W waits: stays, keeps the lock.
Exit 0 = ok."""
import sys,os,time,subprocess,signal,re
ip=sys.argv[1]; port=sys.argv[2] if len(sys.argv)>2 else '2222'; rate=int(sys.argv[3]) if len(sys.argv)>3 else 4096
bad=0; T0=time.time()
def say(ok,s):
    global bad; bad+=not ok; print('%4.0f s %s %s'%(time.time()-T0,'ok ' if ok else 'BAD',s),flush=True)
class C:
    def __init__(s):
        s.q=subprocess.Popen(['sshpass','-e','ssh','-tt','-p',port,'-o','StrictHostKeyChecking=no','-o','UserKnownHostsFile=/dev/null','-o','PubkeyAuthentication=no','-o','LogLevel=ERROR','<user>@'+ip],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
        s.fd=s.q.stdout.fileno(); os.set_blocking(s.fd,False); s.n=0
        if b'slmos>' not in s.rx(60,b'slmos>'): sys.exit('no login')
    def rx(s,t,pat=None,most=65536):
        o=b''; e=time.time()+t
        while time.time()<e:
            try: d=os.read(s.fd,most)
            except BlockingIOError: time.sleep(.02); continue
            if not d: break
            o+=d
            if pat and pat in o[-len(d)-40:]: break
        s.n+=len(o); return o
    def send(s,l): s.q.stdin.write(l.encode()+b'\r'); s.q.stdin.flush()
    def works(s): s.send('lua -e "print(6*7)"'); return b'\n42' in s.rx(15,b'\n42')
    def pid(s): return int(subprocess.check_output(['pgrep','-P',str(s.q.pid),'-x','ssh']))
    def stop(s):
        p=s.pid(); os.kill(p,signal.SIGSTOP); time.sleep(.2); st=open('/proc/%d/stat'%p).read().split(') ')[1][0]
        say(st=='T','   ssh pid %d state %s'%(p,st))
    def cont(s): os.kill(s.pid(),signal.SIGCONT)
    def end(s):
        s.q.kill(); s.q.wait()
def flood(c,kb): return c+' -e "for i=1,%d do slm.print(string.rep(\'x\',1023)) end slm.print(\'ALL\'..\'DONE\')"'%kb
KILL=b'No task with PID'
def ntasks():       # `tasks` needs no lock
    b.send('tasks'); time.sleep(1.5); return len(set(re.findall(rb'\bsshd-\d+',b.rx(3))))
a,b,c,w=C(),C(),C(),C()
c.send(flood('lua',4000)); time.sleep(2); c.stop(); tc=time.time()
a.send(flood('lua-admin',4000)); t=time.time(); time.sleep(4)
w.send('kill 4000000000'); o=w.rx(100,KILL); dt=time.time()-t
say(KILL in o and 55<=dt<=75,'1. waiting command answered %.1f s after the lua-admin client paused'%dt)
o=a.rx(20); a.q.poll(); say(a.q.poll() is not None and b'ALLDONE' not in o,'1. its session closed: client exit %s, last line %r'%(a.q.poll(),o[-60:])); a.end()
d=C(); before=ntasks(); d.send(flood('lua-admin',4000)); time.sleep(2); d.stop(); t=time.time(); time.sleep(130)
now=ntasks(); say(now==before==4,'2. lua-admin paused, nobody waits, %.0f s: session tasks %d of %d'%(time.time()-t,now,before))
t=time.time(); w.send('kill 4000000000'); o=w.rx(100,KILL); dt=time.time()-t
say(KILL in o and dt<5,'2. a command that comes then is answered after %.1f s'%dt)
d.cont(); o=d.rx(20); d.q.poll(); say(d.q.poll() is not None and b'ALLDONE' not in o,'2. its session closed: client exit %s, last line %r'%(d.q.poll(),o[-60:])); d.end()
say(b.q.poll() is None and b.works(),'idle session at the prompt works after %.0f s'%(time.time()-T0))
n=ntasks(); c.cont(); o=c.rx(120,b'ALLDONE')
say(n==3 and b'ALLDONE' in o and c.works(),'paused lua session: there after %.0f s, then %d bytes to the end, next command runs'%(time.time()-tc,c.n))
b.end(); c.end()
d=C(); d.send(flood('lua-admin',8000)); t=time.time(); time.sleep(4); w.send('kill 4000000000'); o=b''
while time.time()-t<200 and d.q.poll() is None:
    try: d.n+=len(os.read(d.fd,rate//2))
    except BlockingIOError: pass
    time.sleep(.5); o+=w.rx(.01)
held=b'No task with PID' not in o
say(d.q.poll() is None and held,'3. slow client (%d bytes/s): %.0f s, %d bytes, exit %s, lock kept %s'%(rate,time.time()-t,d.n,d.q.poll(),held))
d.end(); t=time.time(); o+=w.rx(200,b'No task with PID') if held else b''
say(b'No task with PID' in o,'3. client gone: waiting command answered after %.1f s'%(time.time()-t)); w.end()
print('bad',bad); sys.exit(bad!=0)
