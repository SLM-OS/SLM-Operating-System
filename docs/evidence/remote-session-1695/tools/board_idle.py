#!/usr/bin/env python3
"""usage: SSHPASS=.. board_idle.py <ip> <seconds>
An OpenSSH session that nobody types in, then a command. Exit 0 = ok."""
import sys,os,time
ip=sys.argv[1]; secs=int(sys.argv[2]); sys.argv=['x',ip,'ssh']
src=open(os.path.join(os.path.dirname(os.path.abspath(__file__)),'board_clients.py')).read()
exec(src[:src.index("ctl=Tel()")])
print(subprocess.run("ssh -G <user>@%s | grep -i 'serveralive\\|tcpkeepalive'"%ip,shell=True,capture_output=True,text=True).stdout.split('\n'),flush=True)
x=Ssh()
if b'slmos>' not in x.hello: sys.exit('no prompt %r'%x.hello[-200:])
t=time.time(); print('prompt; idle from now',flush=True); time.sleep(secs)
alive=x.p.poll() is None; x.send('lua -e "print(6*7)"') if alive else None
o=x.rx(15,b'slmos> ') if alive else b''; ok=b'\n42' in o.replace(b'\r',b'')
print('%.0f s idle: client running %s, command %s %r'%(time.time()-t,alive,'ok' if ok else 'BAD',o[-80:]),flush=True)
x.close(); sys.exit(not ok)
