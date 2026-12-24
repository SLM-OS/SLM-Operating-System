"""CT.ld: C, every kernel object's .text at the address it has in O. CD.ld: C, .bss of the kernel objects at O's addresses."""
import maps,re
S='<scratch>'; base=open(f'{S}/wt/series3-c/kernel/kernel-jetson.ld').read()
O=maps.secs('relink/O0.map'); C=maps.secs('relink/C0.map'); K='CMakeFiles/slmos.elf.dir/'
def pat(f): return '*'+f if '(' not in f else '*'+f.split('/')[-1].replace('(',':').rstrip(')')
def plan(sec,start):
    o={f:(a,z) for s,n,f,a,z in O if s==sec and n==sec and a>=start}; c=[(f,a,z) for s,n,f,a,z in C if s==sec and n==sec]
    order=sorted(o.items(),key=lambda x:x[1][0]); room={f:(order[i+1][1][0] if i+1<len(order) else 1<<40)-a for i,(f,(a,z)) in enumerate(order)}
    put,late=[],[]
    for f,a,z in c:
        if 'libslm_runtime' in f: continue
        (late if f.endswith('smp_boot.S.obj') else put if f in o and (z<=room[f] or f.endswith('vectors.S.obj')) else late).append((f,o[f][0] if f in o else None,z))
    return sorted(put,key=lambda x:x[1]),late
put,late=plan('.text',0x80000000); print('CT: at O\'s address',len(put),'moved to the end:',[(f.split('/')[-1],hex(z)) for f,_,z in late])
T=int(__import__('os').environ.get('TASK','0'),16)
put=[(f,a+(T if f.endswith('sched/task.c.obj') else 0),z) for f,a,z in put]
ex='*user_smoke.c.obj'
body=''.join(f'        . = 0x{a-0x80000000:x}; {pat(f)}(.text)\n' for f,a,z in put)+''.join(('        . = ALIGN(0x4000) + 0x26a0;\n' if f.endswith('vmm.c.obj') and 'test' not in f else '')+f'        {pat(f)}(.text)\n' for f,a,z in late)
t=base.replace(f'        *(EXCLUDE_FILE({ex}) .text)\n',body+f'        *(EXCLUDE_FILE({ex}) .text)\n'); assert t!=base; open('relink/CT.ld','w').write(t)
put,late=plan('.bss',0x80970000); print('CD: at O\'s address',len(put),'moved to the end:',[(f.split('/')[-1],hex(z)) for f,_,z in late])
body=''.join(f'        . = 0x{a-0x80970000:x}; {pat(f)}(.bss)\n' for f,a,z in put)+''.join(f'        {pat(f)}(.bss)\n' for f,a,z in late)
t=base.replace('        *(.bss .bss.*)\n',body+'        *(.bss .bss.*)\n'); assert t!=base; open('relink/CD.ld','w').write(t)
