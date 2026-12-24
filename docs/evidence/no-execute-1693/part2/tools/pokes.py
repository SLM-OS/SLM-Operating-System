#!/usr/bin/env python3
"""pokes.py <ip> <log> <hex word>...: `poke` must refuse kernel code and constants, in both views of the memory (SERIES-PART2.md)"""
import re, sys, time
S = '<scratch>'; sys.path.insert(0, f'{S}/wt/p2-head/docs/evidence/d1-power/tools')
import power_run as p
ip, path = sys.argv[1:3]; L = open(path, 'a'); sh = p.Shell(ip); bad = 0
def cmd(c): o = sh.cmd(c, 20).replace(ip, '<board>'); L.write(f'>>> {p.iso(time.time())} {c}\n{o}\n'); L.flush(); return o
def peek(a):
    m = re.search(r'\] = 0x([0-9a-f]{8})\b', cmd(f'peek 0x{a:x}').split('\n', 1)[1])
    if not m: sys.exit(f'STOP: peek 0x{a:x} not understood')
    return int(m[1], 16)
for view in (0, 0xffffff8000000000):
    for w in sys.argv[3:]:
        a = int(w, 16) | view; v = peek(a); o = cmd(f'poke 0x{a:x} 0x{v ^ 0xffffffff:x}'); n = peek(a)
        ok = 'is kernel code or a constant, which is read-only; nothing written' in o and n == v; bad += not ok
        t = f'{"ok  " if ok else "FAIL"} 0x{a:x}: {v:08x} -> {n:08x}'; print(t, flush=True); L.write(t + '\n')
        if not ok: print(o); sys.exit(1)
sh.close(); print('FAILED:', bad)
