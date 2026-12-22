import sys,os,threading
sys.path.insert(0,os.path.dirname(os.path.abspath(__file__)))
from q import *
W=os.path.dirname(os.path.abspath(__file__));T=W+"/tree"
q=Q(T+"/build/kernel/slmos.elf")
try:
    q.up();a=Tel();b=Tel()
    print("=== two sessions put different data into different files",flush=True)
    mixed=0;res={}
    def one(t,f,h): res[f]=t.cmd(f"put /mnt/files/{f} "+h*15000,60)
    for r in range(60):
        x=[threading.Thread(target=one,args=(a,"ra","aa")),threading.Thread(target=one,args=(b,"rb","bb"))]
        [i.start() for i in x];[i.join() for i in x]
        for f,h,o in (("ra","aa","bb"),("rb","bb","aa")):
            for off in (0,4000,8000,14000):
                d=a.cmd(f"hexdump /mnt/files/{f} {off} 16")
                if f"{o} {o} {o}" in d:
                    mixed+=1
                    if mixed<4: print("round",r,"file",f,"should hold only",h,"; put said:",res[f].splitlines()[-2],"\n",d.splitlines()[1],flush=True)
    print("60 rounds, 480 samples, samples with the other session's bytes:",mixed,flush=True)
    print("=== 33000 cat",flush=True)
    a.cmd("write /mnt/files/f hello")
    bad=[];n=0
    while n<33400:
        a.s.sendall(b"cat /mnt/files/f\n"*100)
        for i in range(100):
            o=a.until(b"slmos> ",60);n+=1
            if "Read error" in o: bad.append((n,o))
    print(n,"cats; failures:",[(k,o) for k,o in bad],flush=True)
finally: q.stop();open(W+"/t2.serial","wb").write(q.b)
