exec(open('/tmp/claude-1000/s/530786520787/scratchpad/work-ipc/drive.py').read())
wait('slmos>',60); time.sleep(1)
def C(l,**k):
    ok,o=con(l,**k); print('CON>',l,'ok' if ok else 'TIMEOUT'); return o
print(C('net init',t=30)); time.sleep(5); C('telnetd start'); time.sleep(4)
for cmd in ('','lua','admin','top'):
    x=Tel(); 
    if cmd: x.send(cmd)
    x.close(); time.sleep(1)
time.sleep(15)
print(C('telnetd sessions')); print(C('tasks'))
time.sleep(5); print(C('tasks'))
n=0
for i in range(16):
    x=Tel(); r=x.send('lua',1)
    if 'Too many' in r or r=='' : print('conn',i,repr(r)); break
    x.close(); n+=1
print('extra lua disconnects',n); time.sleep(20)
x=Tel(); print('final',repr(x.rx())); print(C('telnetd sessions')); print(C('tasks'))
import signal; os.killpg(p.pid,signal.SIGTERM)
