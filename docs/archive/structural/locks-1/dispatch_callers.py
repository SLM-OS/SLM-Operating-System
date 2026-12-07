#!/usr/bin/env python3
"""Functions in kernel/src/slm_ffi.c that take the GPU dispatch lock
(dispatch_lock_acquire, inlined, so not a graph node of its own), and the
Rust exports and blocking calls each of them can reach in one build's call
graph. Whole function bodies: an over-approximation of the locked section.

usage: dispatch_callers.py <worktree> <export_locks.txt> <build dir>"""
import os
import re
import subprocess
import sys

root, exports_file, bdir = sys.argv[1:4]
src = open(os.path.join(root, 'kernel/src/slm_ffi.c')).read().split('\n')
fns = []
for i, l in enumerate(src):
    if re.search(r'\bdispatch_lock_acquire\(&', l):
        for j in range(i, -1, -1):
            m = re.match(r'^[A-Za-z_][\w\s\*]*?\b(\w+)\s*\([^;]*$', src[j])
            if m and not src[j].startswith(('#', 'typedef', 'static bool dispatch_lock')):
                fns.append((i + 1, m.group(1)))
                break
for ln, f in fns:
    print('slm_ffi.c:%d in %s' % (ln, f))
# slm_gpu_call_locked(fn, arg) runs fn under the lock: add every callback
# passed to it in the tree.
out = subprocess.run(['git', '-C', root, 'grep', '-hoE', r'slm_gpu_call_locked\((\w+)',
                      '--', 'kernel', ':!kernel/tests'], capture_output=True, text=True).stdout
cbs = sorted({m.split('(')[1] for m in out.split() if m.split('(')[1] != 'int'})
print('slm_gpu_call_locked callbacks:', ' '.join(cbs))
names = sorted({f for _, f in fns} | set(cbs))
sys.stdout.flush()
subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), 'fn_reach.py'),
                root, exports_file, bdir] + names)
