import struct,sys,re,collections
f=open(sys.argv[1],'rb'); r=lambda n:f.read(n); u32=lambda:struct.unpack('<I',r(4))[0]; u64=lambda:struct.unpack('<Q',r(8))[0]
s=lambda:r(u64()).decode('utf8','replace')
assert r(4)==b'GGUF'; u32(); nt=u64(); nk=u64()
sz={0:1,1:1,2:2,3:2,4:4,5:4,6:4,7:1,10:8,11:8,12:8}
def val(t):
    if t==8: return s()
    if t==9:
        et=u32(); n=u64()
        return [val(et) for _ in range(n)]
    return r(sz[t])
for _ in range(nk): k=s(); val(u32())
N={0:'F32',1:'F16',6:'Q5_0',8:'Q8_0',12:'Q4_K',14:'Q6_K'}
c=collections.Counter(); tot=collections.Counter()
for _ in range(nt):
    n=s(); d=[u64() for _ in range(u32())]; t=u32(); u64()
    e=1
    for x in d: e*=x
    if len(d)<2: continue
    k=re.sub(r'blk\.\d+\.','',n); c[(k,N.get(t,t),d[0],d[1])]+=e; tot[N.get(t,t)]+=e
T=sum(tot.values()); print('total',T)
for k,v in sorted(c.items(),key=lambda x:-x[1]): print(k,v,f'{100*v/T:.1f}%')
print({k:f'{v/1e6:.1f}M {100*v/T:.1f}%' for k,v in tot.items()})
