exec(open('/tmp/claude-1000/s/530786520787/scratchpad/work-ipc/drive.py').read())
import re
wait('slmos>',60); time.sleep(1)
def C(l,**k):
    ok,o=con(l,**k); print('CON>',l,'ok' if ok else 'TIMEOUT'); return o
print(C('net init',t=30)); time.sleep(5); C('telnetd start'); time.sleep(4)
mark('A: component with 10 subscriptions, swapped')
C('component run counter'); o=C('component status counter'); 
o=C('component list'); print(o)
idx=0
m=re.search(r'^\s*(\d+)\s+counter',o,re.M)
if m: idx=int(m.group(1))
for i in range(10): C('msg subscribe topic%d %d'%(i,idx))
print(C('component swap counter counter')); print(C('msg list'))
mark('C: callback that yields')
print(C('lua -e "n=0; slm.msg_subscribe(\'tt\',function(t,d) n=n+1; slm.yield() end); slm.msg_publish(\'tt\',\'x\'); slm.yield(); print(\'CALLS\',n)"'))
mark('D: cross-session unsubscribe')
a=Tel(); a.rx(); a.send('lua'); print(a.send("h=slm.msg_subscribe('zz',function() end) print('H',h)"))
h=int(re.findall(r'H\s+(\d+)',a.rx() or '' ) [0]) if False else None
mark('E: heap filled by the telnet REPL')
a.send("t={}"); 
for sz in (8192,2048,1024,256):
    print(a.send("for i=1,9999 do t[#t+1]=string.rep('x',%d)..i end"%sz,3)[-200:])
for i in range(6):
    o=C('lua -e "print(41+1)"',t=8); print(o)
    if 'abort' in o: break
    print(a.send("for k=1,%d do t[#t]=nil end collectgarbage()"%(8*(i+1)),2)[-80:])
print(C('mem',t=6))
b=Tel(); print(b.send('uptime')); print(b.send('lua-admin -e "print(2)"',3)); 
print(b.send('uptime'))
d=Tel(); print(d.send('uptime')); print(d.send('sync',4)); print(d.send('tasks',4))
import signal; os.killpg(p.pid,signal.SIGTERM)
