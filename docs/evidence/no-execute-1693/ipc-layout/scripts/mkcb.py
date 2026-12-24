"""CB.ld: C with .text as in CT and .bss at O's addresses; vmm.c's and test_elf.c's .bss go into O's gaps, so the image ends where O's does"""
import os; os.environ['TASK']='0x1c0'
exec(open('mkld.py').read().split("put,late=plan('.bss'")[0])
ct=open('relink/CT.ld').read()
allb=sorted((a,z,n,f) for s,n,f,a,z in O if s=='.bss'); g=[]
end=0x80970000
for a,z,n,f in allb:
    if a-end>=0x400: g.append((end,a-end,f.split('/')[-1]))
    end=max(end,a+z)
print('gaps in O .bss >= 1 KB:',[(hex(a),hex(z),f) for a,z,f in g][:12],'last end',hex(end))
put,late=plan('.bss',0x80970000)
vmm=[f for f,_,z in late if f.endswith('mm/vmm.c.obj')][0]; vz=[z for f,_,z in late if f==vmm][0]
vh=[a for s,n,f,a,z in O if s=='.bss' and n=='.bss' and f==vmm][0]
over=[(f,a,z) for f,a,z in put if a<vh+vz and a+z>vh]; put=[x for x in put if x not in over]
hole=(vh+vz,max(a+z for f,a,z in over)); late_o=[f for f,_,z in late if f!=vmm]
rust=[(n,z) for s,n,f,a,z in C if s=='.bss' and 'libslm_runtime' in f and re.search('rust_matmul_bench|rust_conv_bench|rust_inference_test',n)]
pos=hole[0]; mv=[]
for n,z in sorted(rust,key=lambda x:-x[1]):
    p=(pos+4095)&~4095
    if p+z<=hole[1]: mv.append((p,n)); pos=p+z
tail=[f for f,_,_ in sorted(over,key=lambda x:-x[2])]+late_o
print('vmm.c .bss at',hex(vh),'as in O | to the end:',[f.split('/')[-1] for f in tail],'| Rust buffers in the hole',hex(hole[0]),hex(hole[1]),mv)
st=sorted([(a,f'{pat(f)}(.bss)') for f,a,z in put]+[(vh,f'{pat(vmm)}(.bss)')]+[(p,f'*({n})') for p,n in mv])
body=''.join(f'        . = 0x{a-0x80970000:x}; {x}\n' for a,x in st)
nex=' '.join('*'+f.split('/')[-1] for f in tail)
t=ct.replace('        *(.bss .bss.*)\n        *(COMMON)\n',body+f'        *(EXCLUDE_FILE({nex}) .bss)\n        *(.bss.*)\n        *(COMMON)\n'+''.join(f'        {pat(f)}(.bss)\n' for f in tail)); assert t!=ct
open('relink/CB.ld','w').write(t)
