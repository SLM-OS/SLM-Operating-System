"""functions of three ELFs, compared with addresses taken out"""
import subprocess,re,sys
W='<scratch>/wt/'; E={'O':W+'series3-o/build/O-jet/slmos.elf','F':W+'series3/build/F-jet/slmos.elf','C':W+'series3-c/build/C-jet/slmos.elf'}
OD='/opt/arm-gnu-toolchain/bin/aarch64-none-elf-objdump'
def load(p):
    F={};n=None
    for l in subprocess.run([OD,'-d','--no-show-raw-insn',p],capture_output=True,text=True).stdout.splitlines():
        m=re.match(r'([0-9a-f]+) <(.+)>:$',l)
        if m: n=m[2]; a0=int(m[1],16); F[n]=[a0,[]]; continue
        m=re.match(r'\s*([0-9a-f]+):\t(.*)',l)
        if m and n: F[n][1].append(m[2])
    return F
def norm(ins):
    o=[]
    for i in ins:
        i=re.sub(r'\s*//.*','',i); i=re.sub(r'[0-9a-f]+ <([^>+]+)(\+0x[0-9a-f]+)?>',r'<\1\2>',i)
        o.append(i)
    return o
D={k:load(p) for k,p in E.items()}
import pickle; pickle.dump(D,open('fn.pkl','wb'))
for k in 'FC':
    a,b=D['O'],D[k]; ch=[n for n in a if n in b and [re.sub(r'(adrp\s+\w+,|#0x[0-9a-f]+|\b[0-9a-f]{8}\b).*','A',x) for x in norm(a[n][1])]!=[re.sub(r'(adrp\s+\w+,|#0x[0-9a-f]+|\b[0-9a-f]{8}\b).*','A',x) for x in norm(b[n][1])]]
    print(k,'changed bodies:',len(ch),[n for n in ch if not n.startswith('_ZN')][:60]); print('  only O:',[n for n in a if n not in b and not n.startswith('_ZN')][:20]); print('  only',k,[n for n in b if n not in a and not n.startswith('_ZN')][:20])
