"""refs(elf): every data address that the functions on the bench's path form with adrp + add/ldr/str, found in the code"""
import subprocess,re
OD='/opt/arm-gnu-toolchain/bin/aarch64-none-elf-objdump'
def refs(elf,names):
    r={};n=None;pg={}
    for l in subprocess.run([OD,'-d','--no-show-raw-insn',elf],capture_output=True,text=True).stdout.splitlines():
        m=re.match(r'[0-9a-f]+ <(.+)>:$',l)
        if m: n=m[1]; pg={}; continue
        if n not in names: continue
        m=re.match(r'\s*[0-9a-f]+:\t(\S+)\s+(.*)',l)
        if not m: continue
        op,a=m[1],re.sub(r'\s*//.*','',m[2])
        if op=='adrp': d,t=a.split(', ',1); pg[d]=int(t.split()[0],16); r.setdefault(pg[d]&~4095,set()); continue
        q=re.match(r'(\w+), (\w+), #(0x[0-9a-f]+|\d+)$',a) if op=='add' else re.search(r'()\[(\w+)(?:, #(0x[0-9a-f]+|\d+))?\]',a)
        if q and q[2] in pg: r.setdefault(pg[q[2]],set()).add((pg[q[2]]+int(q[3] or '0',0),n))
    return {x for v in r.values() for x in v}
