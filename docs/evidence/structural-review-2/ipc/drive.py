import subprocess,socket,time,sys,threading,os
ELF=sys.argv[1]; PORT=2471; OUT=open(sys.argv[2],'wb')
cmd=("systemd-run --user --scope -q -p MemoryMax=3G -p CPUQuota=200%% timeout 240 qemu-system-aarch64 -machine virt -cpu cortex-a76 -smp cores=4 -m 1G -nographic -semihosting -global virtio-mmio.force-legacy=false -device virtio-net-device,netdev=net0 -netdev user,id=net0,hostfwd=tcp:127.0.0.1:%d-:2323 -kernel %s"%(PORT,ELF)).split()
if len(sys.argv)>3: cmd=sys.argv[3].replace('@PORT@',str(PORT)).split()
p=subprocess.Popen(cmd,start_new_session=True,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
buf=bytearray()
def rd():
    while True:
        b=os.read(p.stdout.fileno(),4096)
        if not b: break
        buf.extend(b); OUT.write(b); OUT.flush()
threading.Thread(target=rd,daemon=True).start()
def mark(s): OUT.write(('\n##### '+s+'\n').encode()); OUT.flush()
def wait(pat,t=30,start=0):
    e=time.time()+t
    while time.time()<e:
        if pat.encode() in buf[start:]: return True
        time.sleep(.05)
    return False
def con(line,pat='slmos>',t=20):
    s=len(buf)
    for c in line+'\r': p.stdin.write(c.encode()); p.stdin.flush(); time.sleep(.004)
    ok=wait(pat,t,s+len(line)); time.sleep(.3); return ok, bytes(buf[s:]).decode('latin1')
class Tel:
    def __init__(s): s.s=socket.create_connection(('127.0.0.1',PORT)); s.s.settimeout(1); time.sleep(1.5); s.log=b''
    def send(s,l,w=2):
        s.s.sendall(l.encode()+b'\r\n'); time.sleep(w); return s.rx()
    def rx(s):
        o=b''
        try:
            while True:
                b=s.s.recv(4096)
                if not b: o+=b'<EOF>'; break
                o+=b
        except Exception: pass
        OUT.write(b'\n[TEL] '+o+b'\n'); OUT.flush(); return o.decode('latin1')
    def close(s): s.s.close()
