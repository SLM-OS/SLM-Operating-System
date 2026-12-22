import sys,os,subprocess,random
sys.path.insert(0,os.path.dirname(__file__))
from q import *
W=os.path.dirname(os.path.abspath(__file__));T=W+"/tree"
q=Q(T+"/build/kernel/slmos.elf")
try:
    q.up()
    put=lambda f,r:subprocess.run(["python3",T+"/scripts/tools/slm-put.py","--port",str(PORT),"127.0.0.1",f,r],capture_output=True,text=True)
    get=lambda r,f:subprocess.run(["python3",T+"/scripts/tools/slm-get.py","--port",str(PORT),"--host","127.0.0.1","--remote",r,"--out",f,"--quiet"],capture_output=True,text=True)
    import hashlib
    A=random.Random(1).randbytes(20000);B=random.Random(2).randbytes(20000);C=random.Random(3).randbytes(30000)
    for n,d in (("A",A),("B",B),("C",C)): open(f"{W}/{n}.bin","wb").write(d)
    print("=== stale upload")
    for n,d in (("A",A),("B",B),("C",C)):
        r=put(f"{W}/{n}.bin","/mnt/files/x.bin");print("put",n,"rc",r.returncode,r.stdout,r.stderr)
        g=get("/mnt/files/x.bin",W+"/back.bin");
        if g.returncode: print(g)
        got=open(W+"/back.bin","rb").read();print("  readback len",len(got),"equals source:",got==d, "prefix is A:",got[:20000]==A)
    t=Tel()
    print("=== mv into itself")
    for c in ("mkdir /mnt/files/d","write /mnt/files/d/keep.txt precious","mv /mnt/files/d /mnt/files/d/sub","ls /mnt/files/d","ls /mnt/files","find /mnt/files keep*","df"): print(t.cmd(c))
    print("=== find depth")
    p="/mnt/files"
    for i in range(1,6):
        p+=f"/n{i}";t.cmd("mkdir "+p);t.cmd(f"write {p}/f{i}.txt x")
    print(t.cmd("find /mnt/files f?.txt"));print(t.cmd("find /mnt/files f5.txt"));print(t.cmd("tree /mnt/files/n1 9"))
    print("=== kill upload")
    u=Tel();u.s.sendall(b"xput-bin /mnt/files/k.bin 1000000\n");print(u.until(b"ready offset=0"));time.sleep(1)
    ts=t.cmd("tasks");print(ts)
    import re
    ids=[l for l in ts.splitlines() if re.search('telnet|shell|tcp',l)]
    print(ids)
    for l in ids:
        m=re.search(r'\d+',l)
        if m: print(t.cmd("kill "+m.group()))
    for i in range(2): print(t.cmd("xput-bin /mnt/files/k2.bin 10"))
finally: q.stop();open(W+"/t1.serial","wb").write(q.b)
