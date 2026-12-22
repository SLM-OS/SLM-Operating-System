import subprocess,socket,time,sys,threading
PORT=2399
class Tel:
    def __init__(s):
        s.s=socket.create_connection(("127.0.0.1",PORT));s.s.settimeout(0.3);s.b=b""
        s.until(b"slmos> ",20)
    def rx(s):
        try:
            d=s.s.recv(65536)
            if not d: raise EOFError
            s.b+=d
        except socket.timeout: pass
    def until(s,m,t=30):
        e=time.time()+t
        while m not in s.b:
            if time.time()>e: raise TimeoutError(repr(s.b[-300:]))
            s.rx()
        i=s.b.index(m)+len(m);r=s.b[:i];s.b=s.b[i:];return r.decode('latin1')
    def cmd(s,c,t=60):
        s.s.sendall(c.encode()+b"\n");return s.until(b"slmos> ",t)
class Q:
    def __init__(s,elf):
        s.p=subprocess.Popen(["systemd-run","--user","--scope","-q","-p","MemoryMax=3G","-p","CPUQuota=200%","timeout","900","qemu-system-aarch64","-machine","virt","-cpu","cortex-a76","-smp","cores=4","-m","1G","-nographic","-accel","tcg,tb-size=128","-global","virtio-mmio.force-legacy=false","-device","virtio-net-device,netdev=net0","-netdev",f"user,id=net0,hostfwd=tcp:127.0.0.1:{PORT}-:2323","-kernel",elf],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
        s.b=b"";threading.Thread(target=s.rd,daemon=True).start()
    def rd(s):
        while True:
            d=s.p.stdout.read1(65536)
            if not d:return
            s.b+=d
    def cmd(s,c,t=60,m=b"slmos>"):
        n=len(s.b)
        if c is not None: s.p.stdin.write(c.encode()+b"\r");s.p.stdin.flush()
        e=time.time()+t
        while m not in s.b[n+(len(c) if c else 0):]:
            if time.time()>e: raise TimeoutError(s.b[-800:].decode('latin1'))
            time.sleep(.05)
        time.sleep(.2)
        return s.b[n:].decode('latin1')
    def up(s):
        s.cmd(None,90);print(s.cmd("net init",60));print(s.cmd("telnetd start"));time.sleep(2)
    def stop(s): s.p.terminate();s.p.wait()
