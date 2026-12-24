"""where.py <ip> <image O|C|CM|OA...> <elf> <log>: where the bench's stacks and queues lie.
Reads the page allocator's free lists, replays the allocations of one `bench ipc same`, runs it, and checks the replay
against the queue pointers the run leaves in ipcb. Three runs."""
import re,subprocess,sys
MAXO=19; LO,HI=0x83200000,0x83400000
class Bud:
    def __init__(s,lists): s.l={o:list(v) for o,v in lists.items()}
    def alloc(s,o):
        for q in range(o,MAXO+1):
            if s.l.get(q):
                b=s.l[q].pop(0)
                while q>o: q-=1; s.l.setdefault(q,[]).insert(0,b+(4096<<q))
                return b
def replay(lists):
    b=Bud(lists); r={}
    for n,o in (('req',0),('req.buf',0),('rep',0),('rep.buf',0),('stack_b',6),('stack_a',6)): r[n]=b.alloc(o)
    return r
def main():
    S='<scratch>'; sys.path.insert(0,f'{S}/wt/1693/docs/evidence/d1-power/tools')
    import power_run as p
    ip,tag,elf,log=sys.argv[1:5]; L=open(log,'a'); sh=p.Shell(ip)
    sym={l.split()[-1]:int(l.split()[0],16) for l in subprocess.run(['/opt/arm-gnu-toolchain/bin/aarch64-none-elf-nm',elf],capture_output=True,text=True).stdout.splitlines() if len(l.split())==3}
    def cmd(c): o=sh.cmd(c,60); L.write(f'>>> {c}\n{o}\n'.replace(ip,'<board>')); L.flush(); return o
    def q(a,n):
        w=[]
        for l in cmd(f'peek 0x{a:x} {2*n}').splitlines():
            m=re.search(r'\[0x[0-9a-f]+\]((?: [0-9a-f]{8})+)',l)
            if m: w+=[int(x,16) for x in m[1].split()]
        assert len(w)==2*n,(hex(a),len(w)); return [w[2*i]|w[2*i+1]<<32 for i in range(n)]
    def lists():
        st=q(sym['buddy_state'],2*(MAXO+1)+2); r={}
        for o in range(MAXO+1):
            a=st[o]; v=[]
            while a and len(v)<8:
                v.append(a); a=q(a,1)[0]
            r[o]=v
            if len(v)<8: assert len(v)==st[MAXO+1+o],(o,v,st[MAXO+1+o])
        return r,st[-2]
    print(' '.join(cmd('kernel status').split())[:110])
    for n in ('schedule','msg_send','vmm_user_addrspace_switch'):
        dis=subprocess.run(['/opt/arm-gnu-toolchain/bin/aarch64-none-elf-objdump','-d',f'--start-address={sym[n]}',f'--stop-address={sym[n]+16}',elf],capture_output=True,text=True).stdout
        want=[int(x,16) for x in re.findall(r'^\s*[0-9a-f]+:\s+([0-9a-f]{8})\s',dis,re.M)]
        got=q(sym[n],2); got=[got[0]&0xffffffff,got[0]>>32,got[1]&0xffffffff,got[1]>>32]
        print(f'   image: {n} at 0x{sym[n]:x}','as in the ELF' if got==want else f'NOT as in the ELF {got} {want}')
    for run in range(3):
        l,heap=lists(); r=replay(l); cmd('bench ipc same 1000'); req,rep=q(sym['ipcb']+8,2)
        ok=(req,rep)==(r['req'],r['rep'])
        print(f'{tag} run {run+1}: heap 0x{heap:x}; replay '+('confirmed by ipcb' if ok else f'WRONG, ipcb has {req:x} {rep:x}'))
        for n,a in r.items(): print(f'   {n:8} 0x{a:x}',f'mod 2MB 0x{a%0x200000:x}','IN the edge block' if LO<=a<HI else 'outside')
        if run==0: print('   free lists 0-7:',{o:[hex(x) for x in v] for o,v in l.items() if o<8})
    sh.close()
if __name__=='__main__': main()
