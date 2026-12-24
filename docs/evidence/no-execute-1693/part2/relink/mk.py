import sys,re
MODE=sys.argv.pop(1); sys.argv=['gen.py']+sys.argv[1:5]+['-']
exec(open('gen.py').read())
own_ld=open(ld).read()
P=MODE=='P'
OBJ='CMakeFiles/slmos.elf.dir/'
MERGE=re.compile(r'^\.rodata\.(str|cst)|^\.rodata\..*\.(str|cst)\d')
def pat(f):
    m=re.match(r'(.*?)([^/]+\.(?:a|rlib))\((.*)\)$',f)
    return f'*{m[2]}:{m[3]}' if m else '*'+f.split('slmos.elf.dir/')[-1]
want={}   # own section -> address or None (in order, no address)
for x in A: want[id(x)]=baddr.get(x[5],(None,))[0]
moved={}
if P:
    for x in A:
        f=x[4]
        if x[0]=='.text' and f.endswith('mm/ncmem.c.obj'): want[id(x)]=0xcdc80
        if x[0]=='.text' and f.endswith('src/shell_sys.c.obj'): want[id(x)]=0xce300
        if x[0]=='.text' and f.endswith('src/shell_session.c.obj'): want[id(x)]=0x33e600
        if x[0]=='.bss' and f.endswith('mm/ncmem.c.obj'): want[id(x)]=0x16bed40
        if x[0]=='.rodata' and x[1]=='.rodata' and (want[id(x)] is None or want[id(x)]<0x33f000): moved[id(x)]=1
def emit(o,base):
    s=[x for x in A if x[0]==o and id(x) not in moved]; seen=set(); L=[]; blob=False
    s.sort(key=lambda x:(want[id(x)] if want[id(x)] is not None else 1<<40)) if o in('.text','.data','.bss') else None
    for x in s:
        k=(x[1],x[4])
        if k in seen: print('repeat',k); continue
        seen.add(k); a=want[id(x)]; mg=bool(MERGE.match(x[1])); blob|=x[1].startswith('.rodata.str1.8')
        if a is not None and not (mg and o=='.rodata') and not (P and o=='.rodata' and blob): L.append(f'        . = 0x{a-base:x};')
        e=f'{pat(x[4])}({x[1]})'; L.append('        '+(f'KEEP({e})' if x[1]=='.text.boot' else e))
    return '\n'.join(L)
sb=bb; base={k:sb[k] for k in('.text','.rodata','.text.user','.data','.bss')}
if P: base['.rodata']=0x33f000
t=own_ld
def sub(old,new):
    global t; assert t.count(old)==1,(old,t.count(old)); t=t.replace(old,new)
sub('        KEEP(*(.text.boot))     /* Boot code first */\n',emit('.text',base['.text'])+'\n        KEEP(*(.text.boot))\n')
i=t.index('    .rodata'); j=t.index('{',i); t=t[:i]+f'    .rodata 0x{base[".rodata"]:x} : '+t[j:]
sub('        __rodata_start = .;\n','        __rodata_start = .;\n'+emit('.rodata',base['.rodata'])+'\n')
sub('.text.user ALIGN(4096) :',f'.text.user 0x{base[".text.user"]:x} :'); sub('.data ALIGN(4096) :',f'.data 0x{base[".data"]:x} :')
sub('        __data_start = .;\n','        __data_start = .;\n'+emit('.data',base['.data'])+'\n')
tail='\n'.join(f'        {pat(x[4])}({x[1]})' for x in A if id(x) in moved)
if P: sub('    /* Uninitialized data (BSS) */',f'    .got : {{ *(.got) }} > RAM :data\n    .rotail 0x8cf000 : {{\n{tail}\n    }} > RAM :data\n')
sub('    .bss : {',f'    .bss 0x{base[".bss"]:x} : {{'); sub('        *(.bss .bss.*)',emit('.bss',base['.bss'])+'\n        *(.bss .bss.*)')
if P: # the tail first claims its input sections
    lst=' '.join('')
    for x in A:
        if id(x) in moved: pass
if P: t=t.replace('        *(EXCLUDE_FILE(*user_smoke.c.obj) .rodata)\n','').replace('        *(EXCLUDE_FILE(*user_smoke.c.obj) .rodata.*)\n','')
open(out,'w').write(t); print(out,'moved',[(x[4].split('/')[-1],x[3]) for x in A if id(x) in moved])
