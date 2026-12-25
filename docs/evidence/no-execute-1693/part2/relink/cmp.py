"""cmp.py <elf> <layout elf>: which symbols are not at the address they have in the layout image"""
import subprocess,collections,sys
T='/opt/arm-gnu-toolchain/bin/aarch64-none-elf-nm'
def syms(p):
    d=collections.defaultdict(list)
    for l in subprocess.run([T,'-n',p],capture_output=True,text=True).stdout.splitlines():
        f=l.split()
        if len(f)==3 and not f[2].startswith('$'): d[f[2],f[1].lower()].append(int(f[0],16))
    return d
a,b=syms(sys.argv[1]),syms(sys.argv[2]); n=collections.Counter(); r=[]
for k in a:
    if k not in b: n['only here',k[1]]+=len(a[k]); continue
    same=sorted(a[k])==sorted(b[k]); n['same' if same else 'other',k[1]]+=len(a[k])
    if not same: r.append((a[k][0],k,[hex(x-y) for x,y in zip(a[k],b[k])][:2]))
print(dict(n)); r.sort(); print(len(r)); [print(' ',hex(x[0]),x[1][0][:60],x[1][1],x[2]) for x in r[:int(sys.argv[3])]]
