#!/usr/bin/env python3
"""wcon.py <console capture> <hello exits> [camera]: what part W and the fallback must and must not print on the console"""
import re, sys
t = re.sub(r'\A\[Captured [^\n]*\n', '', open(sys.argv[1], errors='replace').read()); bad = 0
t = t.replace('[GA10B-INST-FAULT]', '[GA10B-INST-F]')   # the tag of the GPU's own state dump, not a CPU fault
def ok(c, m):
    global bad; bad += not c; print('ok  ' if c else 'FAIL', m)
ok(not re.search(r'PANIC|PAGE FAULT|\bFAULT\b|Unhandled|[Pp]ermission fault|Synchronous', t), 'no fault')
e = [l for l in t.split('\n') if re.search(r'\[ERROR\]|\[FAIL\]', l)]; print(f'     [ERROR] lines: {len(e)}'); [print('       ', l[:170]) for l in e]
w = {re.sub(r'\d+', 'N', l)[:150] for l in t.split('\n') if '[WARN]' in l or 'WARNING' in l}; print(f'     kinds of [WARN] lines: {len(w)}'); [print('       ', l) for l in sorted(w)]
n = [int(x) for x in re.findall(r"exiting with code (-?\d+)", t)]; ok(len(n) == int(sys.argv[2]) and not any(n), f'user programs: exit codes {n}')
if 'camera' in sys.argv: ok(t.count('chip_id=0x0219 read_rc=0') == 2 and 'capture_status: status=1' in t, 'imx219 twice with chip id 0x0219, csidiag status=1')
print('FAILED:', bad)
