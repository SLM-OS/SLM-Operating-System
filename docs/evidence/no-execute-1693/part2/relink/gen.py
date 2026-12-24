"""gen.py <own map> <target map> <head linker script> <out.ld> <M|P>: every input section of the own image at the address it has in the target image"""
import re,sys,collections
own,tgt,ld,out,mode=sys.argv[1:6]
def parse(p):
    t=open(p,errors='replace').read().split('Linker script and memory map',1)[1]
    t=re.sub(r'\n (\.\S+)\n\s+0x',r'\n \1 0x',t); osec=None; r=[]; base={}
    for l in t.splitlines():
        m=re.match(r'(\.[\w.]+)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)',l)
        if m: osec=m[1]; base[osec]=int(m[2],16); continue
        if re.match(r'(\.[\w.]+)\s*$',l): osec=l.strip(); continue
        m=re.match(r'\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s*$',l)
        if m and osec and osec not in base: base[osec]=int(m[1],16); continue
        m=re.match(r' (\.\S+|COMMON)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S.*)$',l)
        if m and int(m[3],16) and osec in('.text','.rodata','.text.user','.data','.bss','.got'):
            f=m[4].strip().replace('p2-main','X').replace('p2-head','X'); r.append([osec,m[1],int(m[2],16),int(m[3],16),f])
    c=collections.Counter(); 
    for x in r: k=(x[0],x[1],x[4]); x.append(k+(c[k],)); c[k]+=1
    return r,base
A,ab=parse(own); B,bb=parse(tgt); baddr={x[5]:(x[2],x[3]) for x in B}
if __name__=='__main__' and mode=='show':
    ka={x[5] for x in A}; kb={x[5] for x in B}; print(ab); print(bb); print('only own',list(ka-kb)[:9],'only target',list(kb-ka)[:9])
    for x in A:
        if x[5] in baddr and baddr[x[5]][1]!=x[3]: print('size differs',x[0],x[1],x[3],baddr[x[5]][1],x[4][-60:])
    for i,x in enumerate(A[:-1]):
        g=A[i+1][2]-x[2]-x[3]
        if g>600 and A[i+1][0]==x[0]: print('gap',x[0],hex(x[2]+x[3]),g,x[4][-40:],'->',A[i+1][4][-40:])
    print([ (x[1],hex(x[2]),x[3],x[4][-44:]) for x in A if x[0]=='.rodata'][:24]); print([x for x in A if x[0] in('.got','.text.user')])
