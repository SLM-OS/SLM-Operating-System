import maps
O,C=(maps.secs(f'relink/{x}0.map') for x in 'OC')
o={}; [o.setdefault((s,n,f),[]).append((a,z)) for s,n,f,a,z in ((s,n,f.split('/')[-1],a,z) for s,n,f,a,z in O)]
last=None
for s,n,f,a,z in ((s,n,f.split('/')[-1],a,z) for s,n,f,a,z in C):
    if s not in('.text','.data','.bss','.rodata'): continue
    k=o.get((s,n,f)); 
    if not k: print(f'{s} {a:x} new {n} {f} {z:x}'); continue
    b,y=k.pop(0); d=a-b
    if (s,d)!=last or y!=z: print(f'{s:8}{a:x} shift {d:+#x} size {y:#x}->{z:#x} {n} {f}')
    last=(s,d)
