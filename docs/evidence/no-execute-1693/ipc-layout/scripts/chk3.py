"""chk.py: the images against the booted O and C: addresses on the bench's path, and that only addresses differ"""
import subprocess,pickle,re,sys
sys.argv=['x']; exec(open('path.py').read().split("for k in 'FC'")[0])
W='<scratch>/wt/'; T='/opt/arm-gnu-toolchain/bin/aarch64-none-elf-'
E={'O':W+'series3-o/build/O-jet/slmos.elf','C':W+'series3-c/build/C-jet/slmos.elf','CT':'relink/CT.elf','CD':'relink/CD.elf','CB':'relink/CB.elf'}
src=open('fn.py').read(); ns={}; exec(src.split('D={k:load')[0],ns); D={k:ns['load'](p) for k,p in E.items()}
sy={k:{l.split()[-1]:(int(l.split()[0],16),l.split()[-2]) for l in subprocess.run([T+'nm',p],capture_output=True,text=True).stdout.splitlines() if len(l.split())==3} for k,p in E.items()}
for k in ('C','CT','CD','CB'):
    d={}
    for n in seen:
        if n in D[k]: d.setdefault(D[k][n][0]-D['O'][n][0],[]).append(n)
    print(f'{k}: code on the path, offset from O:',{hex(x):(len(v) if len(v)>6 else v) for x,v in sorted(d.items(),key=lambda x:-len(x[1]))})
    b={}
    for n,(a,t) in sy[k].items():
        if t in 'bBdD' and n in sy['O'] and '_ZN' not in n and '.' not in n: b.setdefault(a-sy['O'][n][0],[]).append(n)
    print('   data symbols, offset from O:',{hex(x):(len(v) if len(v)>5 else v) for x,v in sorted(b.items(),key=lambda x:-len(x[1]))})
for k in ('CT','CD','CB'):
    bad=[n for n in D['C'] if n not in D[k] or norm(D['C'][n][1],n)!=norm(D[k][n][1],n)]
    print(k,'functions',len(D['C']),'differing from C beyond addresses:',len(bad),bad[:8])

import difflib
for k in ('CT','CD','CB'):
    for n in [n for n in D['C'] if n in D[k] and norm(D['C'][n][1],n)!=norm(D[k][n][1],n)][:8]:
        print(k,n,[l for l in difflib.ndiff(norm(D['C'][n][1],n),norm(D[k][n][1],n)) if l[0] in '+-'][:6])
    o=[n for n in seen if n in D[k] and D[k][n][0]!=D['O'][n][0]]; print(k,'not at O:',sorted((D[k][n][0]-D['O'][n][0],n) for n in o)[:30] if k in ('CT','CB') else '')
print('task.o on the path at O:',[n for n in seen if 0x80025220<=D['O'][n][0]<0x800268c0])
