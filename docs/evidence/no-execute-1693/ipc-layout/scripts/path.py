import pickle,re,difflib
D=pickle.load(open('fn.pkl','rb'))
def norm(ins,n):
    o=[];page=set()
    for i in ins:
        i=re.sub(r'\s*//.*','',i)
        m=re.match(r'adrp\s+(\w+),',i)
        if m: o.append(f'adrp {m[1]}'); page.add(m[1]); continue
        m=re.match(r'(add\s+\w+, (\w+), )#0x[0-9a-f]+$',i) 
        if m and m[2] in page: i=m[1]+'LO'
        m=re.match(r'((?:ldr|str|ldrb|strb|ldrh|strh|ldp|stp)\s+[^\[]*\[(\w+)), #\d+\]',i)
        if m and m[2] in page: i=m[1]+', LO]'
        i=re.sub(r'\b[0-9a-f]+ <([^>]+)>',r'<\1>',i); o.append(i)
    return o
# call graph from the two bench tasks, direct calls
def calls(d,n): return {re.sub(r'\+0x.*','',m) for i in d.get(n,[0,[]])[1] for m in re.findall(r'^(?:bl|b|cbz.*|b\.\w+)\s+.*<([^>]+)>',i)}-{n}
O=D['O']; seen={'ipc_task_a','ipc_task_b','schedule','el1_irq','cpu_switch_to','context_switch'}; todo=[x for x in seen if x in O]
while todo:
    n=todo.pop()
    for c in calls(O,n):
        if c in O and c not in seen: seen.add(c); todo.append(c)
seen={n for n in seen if n in O}; print(len(seen),'functions reachable by direct calls')
for k in 'FC':
    P=D[k]; same=[];diff=[]
    for n in sorted(seen):
        if n not in P: diff.append((n,'gone')); continue
        a,b=norm(O[n][1],n),norm(P[n][1],n)
        (same if a==b else diff).append((n,sum(1 for l in difflib.ndiff(a,b) if l[0] in '+-')))
    print(k,'same',len(same),'different',diff)
key=['ipc_task_a','ipc_task_b','msg_send','msg_recv','schedule','wait_queue_wake_one','scheduler_wake_task','scheduler_wake_task_on','place_task.part.0.constprop.0','slm_get_time_ns','spin_lock_irqsave','spin_unlock_irqrestore','task_set_state']+[n for n in seen if 'switch' in n]
for n in dict.fromkeys(key):
    if n in O: print(f"{n:34}",*(f"{k}:{D[k][n][0]:x} (mod64 {D[k][n][0]%64})" for k in 'OFC' if n in D[k]))
for n in ('scheduler_wake_task_on','scheduler_wake_task','place_task.part.0.constprop.0'):
    print('==',n); print('\n'.join([l for l in difflib.unified_diff(norm(O[n][1],n),norm(D['C'][n][1],n),lineterm='',n=1)][:40]))
