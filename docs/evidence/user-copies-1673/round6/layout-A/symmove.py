# symmove.py <nm of A> <nm of B>: which text symbols have another address in B
import sys, collections
def ld(p):
    d={}
    for l in open(p):
        a,t,n=l.split(); d.setdefault(n,[]).append(int(a,16))
    return d
a=ld(sys.argv[1]); b=ld(sys.argv[2])
mv=sorted((min(b[n]),n,min(b[n])-min(a[n])) for n in a if n in b and sorted(a[n])!=sorted(b[n]))
real=[m for m in mv if m[2]]
print(f'{len(a)} text symbols in A, {len(b)} in B; only in A: {sorted(n for n in a if n not in b)}; only in B: {sorted(n for n in b if n not in a)}')
print(f'{len(real)} symbols at another address; shifts (bytes: symbols): {dict(collections.Counter(d for x,n,d in real).most_common())}')
print('the first ten that moved, in address order:')
for x,n,d in real[:10]: print(f'  {x:#x} {n} {d:+d}')
print('measured paths and their neighbours (address in A, address in B):')
for n in ['exception_vectors','el0_sync','el0_irq','syscall_dispatch','sys_recv_handler','sys_send_handler','sys_yield_handler','copy_from_user','copy_to_user','user_copy_fixup','bench_user_syscall','ub_sys_null','ub_sys_call','ub_sys_reply_wait','ub_sys_receive','ub_sys_reply','ub_sys_copy_in','ub_sys_copy_out','task_block_begin','task_wake_locked','scheduler_wake_task_on','switch_to','schedule','yield','bench_context_switch_on','__text_end']:
    if n in a and n in b: print(f'  {n}: {min(a[n]):#x} {min(b[n]):#x} {"same" if min(a[n])==min(b[n]) else "MOVED %+d" % (min(b[n])-min(a[n]))}')
