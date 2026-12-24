#!/usr/bin/env python3
"""care.py <ip> <log> <cmd>...: one command at a time over telnet; stops at the first one that does not come back to the prompt or prints a fault"""
import re, sys, time
S = '<scratch>'; sys.path.insert(0, f'{S}/wt/p2-head/docs/evidence/d1-power/tools')
import power_run as p
ip, path = sys.argv[1:3]; L = open(path, 'a'); sh = p.Shell(ip)
def w(t): print(t, flush=True); L.write(t + '\n'); L.flush()
for c in sys.argv[3:]:
    if c.startswith('@sleep:'): time.sleep(float(c[7:])); w('>>> ' + c); continue
    t = time.time(); o = sh.cmd(c, 300).replace(ip, '<board>')
    w(f'>>> {p.iso(t)} {c[:90]}\n{o}\n<<< {time.time() - t:.1f} s')
    if re.search(r'\[ERROR\]|PANIC|\bFAULT\b|Unhandled', o): w('STOP'); sys.exit(1)
sh.close(); w('all steps done')
