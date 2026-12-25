#!/usr/bin/env python3
"""usage: board_clients.py <ip> tel|ssh [telnet port] [ssh port]
Runs each command in a session, drops the client, and waits up to 15 s for the
session's task to go. Counts tasks over a second telnet session, so telnetd
must run. ssh: user "<user>", password in $SSHPASS. Exit 0 = all ok."""
import socket,sys,time,re,subprocess,os,pty
ip,kind=sys.argv[1:3]; TP=int(sys.argv[3]) if len(sys.argv)>3 else 2323; SP=sys.argv[4] if len(sys.argv)>4 else '2222'
class Tel:
    def __init__(s):
        s.s=socket.create_connection((ip,TP),10); s.s.settimeout(.3); s.hello=s.rx(10,b'slmos> ')
    def send(s,l): s.s.sendall(l.encode()+b'\r\n')
    def rx(s,t,pat=None):
        o=b''; e=time.time()+t
        while time.time()<e:
            try: b=s.s.recv(4096)
            except socket.timeout: continue
            if not b: break
            o+=b
            if pat and o.endswith(pat): break
        return o
    def close(s): s.s.close()
class Ssh:
    def __init__(s):
        s.m,sl=pty.openpty()
        s.p=subprocess.Popen(['sshpass','-e','ssh','-tt','-p',SP,'-o','StrictHostKeyChecking=no','-o','UserKnownHostsFile=/dev/null','-o','PubkeyAuthentication=no','<user>@'+ip],stdin=sl,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
        os.close(sl); os.set_blocking(s.p.stdout.fileno(),False); s.hello=s.rx(30,b'slmos> ')
    def send(s,l): os.write(s.m,l.encode()+b'\r')
    def rx(s,t,pat=None):
        o=b''; e=time.time()+t
        while time.time()<e:
            try: b=os.read(s.p.stdout.fileno(),4096)
            except BlockingIOError: time.sleep(.05); continue
            if not b: break
            o+=b
            if pat and o.endswith(pat): break
        return o
    def close(s): s.p.terminate(); s.p.wait(); os.close(s.m)
ctl=Tel()
if b'slmos>' not in ctl.hello: sys.exit('no telnet prompt: %r'%ctl.hello)
def count():
    ctl.send('tasks'); o=ctl.rx(10,b'slmos> ')
    if b'Task List' not in o: sys.exit('no task list: %r'%o)
    return len(re.findall(rb'(?:shell-tcp|sshd-)\d+',o))
C=Tel if kind=='tel' else Ssh
cases=[('prompt',''),('lua','lua'),('admin','admin'),('top','top'),
 ('try_getc','lua -e "print(1) while true do pcall(slm.try_getc) end"'),
 ('no_input','lua -e "print(1) while true do end"'),
 ('admin_no_input','lua-admin -e "print(1) while true do end"'),
 ('callback','lua -e "slm.msg_subscribe(\'/s/a\', function() print(1) while true do pcall(slm.try_getc) end end) slm.msg_publish(\'/s/a\', \'m\') while true do slm.yield() end"'),
 ('sleep','lua -e "print(1) slm.sleep(3600000)"'),
 ('exec_sleep','lua-admin -e "print(1) while true do pcall(slm.shell_exec, \'sleep 300\') end"'),
 ('one_long_sleep','lua-admin -e "print(1) slm.shell_exec(\'sleep 3600000\')"'),
 ('handler','lua -e "xpcall(function() print(1) while true do end end, function() while true do end end)"'),
 ('gc_at_close','lua -e "X=setmetatable({},{__gc=function() print(1) while true do end end})"')]
bad=0
for n,c in cases:
    base=count(); x=C()
    if b'slmos>' not in x.hello: print(n,'NO PROMPT',x.hello[-200:]); bad+=1; x.close(); continue
    if c: x.send(c)
    got=x.rx(2); run=count(); x.close(); t=time.time(); left=run
    while time.time()-t<15:
        left=count()
        if left<=base: break
        time.sleep(.3)
    ok=run==base+1 and left<=base; bad+=not ok
    print(f'{n:15} before={base} running={run} after={left} {time.time()-t:.1f}s {"ok" if ok else "BAD %r"%got[-80:]}',flush=True)
ctl.close(); print('bad',bad); sys.exit(bad!=0)
