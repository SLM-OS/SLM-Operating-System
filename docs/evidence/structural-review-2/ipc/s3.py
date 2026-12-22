exec(open('/tmp/claude-1000/s/530786520787/scratchpad/work-ipc/drive.py').read())
import re,signal
wait('slmos>',60); time.sleep(1)
def C(l,**k):
    ok,o=con(l,**k); print('CON>',l,'ok' if ok else 'TIMEOUT'); return o
C('net init',t=30); time.sleep(5); C('telnetd start'); time.sleep(2)
C('component run listener'); time.sleep(1); o=C('component list'); print(o)
i=int(re.search(r'(\d+)\s+listener',o).group(1))
for k in range(9): C('msg subscribe topic%d %d'%(k,i))
print(C('msg list')); print(C('component swap listener listener')); print(C('msg list'))
print(C('component swap listener typo')); print(C('component list'))
print('--- phantom'); print(C('msg subscribe ghost 77')); t=time.time(); print(C('msg send ghost hi',t=30)); print('took',time.time()-t)
t=time.time(); print(C('msg send ghost hi2',t=30)); print('took',time.time()-t)
a=Tel(); a.rx(); a.send('lua'); r=a.send("h=slm.msg_subscribe('zz',function() print('GOT') end) print('H',h)"); print(r)
h=re.search(r'H\s+(\d+)\r?\n',r).group(1)
print(a.send("slm.msg_publish('zz','1') slm.yield()"))
print(C('lua -e "print(slm.msg_unsubscribe(%s))"'%h))
print(a.send("slm.msg_publish('zz','2') slm.yield() print('end')"))
a.send("t={}")
for sz in (8192,2048,1024,256): a.send("for i=1,9999 do t[#t+1]=string.rep('x',%d)..i end"%sz,3)
b=None
for n in range(8):
    b=Tel(); r=b.send('lua-admin -e "print(2)"',3); print(n,repr(r[-250:]))
    if 'abort' in r or 'PANIC' in r: break
    b.send('uptime'); print(a.send("for k=1,%d do t[#t]=nil end collectgarbage()"%(6*(n+1)),2)[-60:])
print(C('uptime')); print(C('tasks')); print(C('sync',t=25)); 
c=Tel(); print(c.rx()); print(c.send('uptime')); print(c.send('msg list',20)); print(repr(c.rx()))
d=Tel(); print(d.send('tasks',3))
os.killpg(p.pid,signal.SIGTERM)
