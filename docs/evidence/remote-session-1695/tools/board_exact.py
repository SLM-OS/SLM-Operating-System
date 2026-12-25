#!/usr/bin/env python3
"""usage: SSHPASS=.. board_exact.py <ip> [ssh port]
4,320,000 bytes of numbered lines over SSH, compared byte for byte: plain, with
a client that stops reading for 30 s, and with keys renewed. A command typed
meanwhile must run afterwards. Exit 0 = ok."""
import sys,os,time,subprocess
ip=sys.argv[1]; SP=sys.argv[2] if len(sys.argv)>2 else '2222'; N=60000; T='abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ'
want=''.join('%08d:%s\n'%(n,T) for n in range(1,N+1)).encode(); bad=0
def run(name,pause,*opt):
    q=subprocess.Popen(['sshpass','-e','ssh','-tt',*opt,'-p',SP,'-o','StrictHostKeyChecking=no','-o','UserKnownHostsFile=/dev/null','-o','PubkeyAuthentication=no','<user>@'+ip],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL)
    fd=q.stdout.fileno(); os.set_blocking(fd,False); o=b''
    def rx(t,pat):
        nonlocal o; e=time.time()+t; s=len(o)
        while time.time()<e and q.poll() is None:
            try: d=os.read(fd,65536)
            except BlockingIOError: time.sleep(.01); continue
            if not d: break
            o+=d
            if pat in o[max(s-40,0):]: return True
            s=max(s,len(o)-200)
        return False
    if not rx(40,b'slmos>'): q.terminate(); print(name,'NO LOGIN',flush=True); return 1
    t=time.time(); q.stdin.write(("lua -e \"for i=1,%d do slm.print(string.format('%%08d:',i)..'%s') end\"\r"%(N,T)).encode()); q.stdin.flush()
    rx(20,b'00002000:'); q.stdin.write(b'lua -e "print(\'typed\'..6*7)"\r'); q.stdin.flush()
    time.sleep(pause); typed=rx(300,b'typed42'); got=o.replace(b'\r',b''); k=got.find(b'00000001:'); body=got[k:k+len(want)]; ok=body==want and typed
    print('%s: %d of %d bytes, identical %s, typed command ran %s, %.0f s, client %s'%(name,len(body),len(want),body==want,typed,time.time()-t,q.poll()),flush=True)
    q.terminate(); q.wait(); return not ok
bad+=run('plain',0); bad+=run('stops reading 30 s',30); bad+=run('keys renewed',0,'-o','RekeyLimit=300K'); bad+=run('both',30,'-o','RekeyLimit=300K')
print('bad',bad); sys.exit(bad!=0)
