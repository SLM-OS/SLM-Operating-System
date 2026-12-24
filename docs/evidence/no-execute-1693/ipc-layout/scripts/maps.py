import re,sys
def secs(f):
    """[(output section, input section, object, addr, size)] from a GNU ld map"""
    r=[];out=None;pend=None;on=False
    for l in open(f):
        if l.startswith('Linker script and memory map'): on=True
        if not on: continue
        m=re.match(r'^(\.[\w.]+)',l)
        if m: out=m[1]
        m=re.match(r'^ (\.?[\w.$]+|COMMON)\s*$',l)
        if m: pend=m[1]; continue
        m=re.match(r'^ (\.?[\w.$]+|COMMON)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+) (\S.*)$',l) or (pend and re.match(r'^(\s+)0x([0-9a-f]+)\s+0x([0-9a-f]+) (\S.*)$',l))
        if m:
            n=m[1].strip() or pend
            if int(m[3],16) and int(m[2],16)>=0x80000000: r.append((out,n,m[4],int(m[2],16),int(m[3],16)))
        pend=None
    return r
