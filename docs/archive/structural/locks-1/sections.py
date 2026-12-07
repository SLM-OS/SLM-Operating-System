#!/usr/bin/env python3
# Print each grep hit's enclosing function and the calls made inside the lock section.
import re, sys, subprocess, os
root = sys.argv[1]; pat = sys.argv[2]; unlockpat = sys.argv[3]
out = subprocess.run(['git','-C',root,'grep','-nE',pat,'--','kernel',':!kernel/tests'],capture_output=True,text=True).stdout
KW = set('if for while switch return sizeof defined case do else'.split())
for line in out.splitlines():
    f, ln, txt = line.split(':',2); ln=int(ln)
    src = open(os.path.join(root,f)).read().split('\n')
    fn='?'
    for i in range(ln-1,-1,-1):
        m = re.match(r'^[A-Za-z_][\w\s\*]*?\b(\w+)\s*\(', src[i])
        if m and not src[i].startswith(('#','typedef')) and m.group(1) not in KW:
            fn=m.group(1); break
    m = re.search(r'spin_lock(?:_irqsave)?\((.*?)\)\s*;', txt)
    lock = m.group(1).strip() if m else '?'
    calls=[]; end=None
    for j in range(ln-1, min(ln+300,len(src))):
        s = src[j]
        if j>ln-1 and re.search(unlockpat, s) and (lock in s or lock=='?'):
            end=j+1; break
        if j>ln-1:
            for c in re.findall(r'\b([A-Za-z_]\w*)\s*\(', s):
                if c not in KW and c not in calls: calls.append(c)
    print(f"{f}:{ln} [{fn}] lock={lock} end={end} calls={','.join(calls)}")
