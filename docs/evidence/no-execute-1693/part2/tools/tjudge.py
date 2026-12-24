#!/usr/bin/env python3
"""tjudge.py <cpus> <names,...> <file>...: every name ran 10 of 10 (in one of the files); with test_memory_permissions_on_every_cpu also the [EXEC] lines"""
import re, sys
n = int(sys.argv[1]); names = sys.argv[2].split(','); bad = 0
T = [open(f).read().split('\n', 1)[1] for f in sys.argv[3:]]; A = '\n'.join(T)
def res(ok, t):
    global bad; bad += not ok; print('ok  ' if ok else 'FAIL', t)
for x in names: res(re.search(rf'\[PASS\] {x}: runs=10 passed=10 failed=0 ignored=0', A), x)
res(not re.search(r'\[FAIL\]|PANIC|PAGE FAULT|Synchronous|Unhandled Exception|LOCKDEP: |\[ERROR\]|\[IGNORED?\]', A.replace('source=', '')), 'no failed or ignored test, no fault, no [ERROR] line')
res('All test suites passed!' in A, 'summary: all test suites passed')
if 'test_memory_permissions_on_every_cpu' in names:
    m = re.findall(r'\[EXEC\] code .*', A); res(m and all('0 executable outside it' in x and '0 writable with code or constants' in x for x in m), f'{len(m)} [EXEC] summaries: 0 executable outside the code, 0 writable with code or constants')
    c = re.findall(r'\[EXEC\] cpu (\d+) (ran code in:.*)', A); res(all(x[1].strip() == 'ran code in: code; wrote to: data' for x in c), f'{len(c)} CPU lines: ran code in the code only, wrote to data only')
    full = max(min([len(re.findall(rf'\[EXEC\] cpu {k} ran', t)) for k in range(n)]) for t in T); res(full >= 10, f'{full} complete rounds with all {n} CPUs in one capture')
print('FAILED:', bad)
