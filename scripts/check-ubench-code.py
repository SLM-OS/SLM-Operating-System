#!/usr/bin/env python3
"""Check that the hardening steps of a system call are in the built kernel (#1673).

A system call costs what it does because the entry from EL0 clears the branch
history, the kernel masks process-supplied indices and user memory is copied
by copy_from_user() / copy_to_user() with LDTR/STTR (ADR 0019 stage 1 part
(a)). `ubench` measures those steps through the kernel's own code. If an edit
loses one of them, the kernel is less protected and the figures are too good.
The boot tests check the steps, but only in test kernels. This reads the
disassembly of every ARM64 image that is built, those that are deployed and
measured included.

In every image (all that --kernel-only checks):

  - each of the four EL0 vectors (el0_sync, el0_irq, el0_fiq, el0_serror) has
    the whole history loop, barriers included, before its first call (bl);
  - syscall_dispatch() masks the call number (CSDB);
  - copy_from_user() and copy_to_user() mask the address (CSDB) and call
    __user_copy_in / __user_copy_out, which hold the unprivileged copies: at
    least 5 LDTR and 5 STTR (4 in the 32-byte loop, 1 in the 8-byte one, and
    the byte loop).

In an image with USER_BENCH=ON also:

  - bench_user_syscall() masks the call number (CSDB);
  - each bench handler that takes a handle masks it (CSDB) and calls the copy
    routine for each direction it copies in; none of them has an LDTR, an
    STTR or the copy loop of its own; the null handler has none of it.

What it cannot see: it finds instructions, not whether they run.
  - It does not know how many rounds the loop runs, which call a line of
    `ubench` makes, or how many bytes a call copies.
test_bench_user.c and test_uaccess.c check these at run time, in test kernels.
A difference that exists only outside test kernels (an #if on
ENABLE_BOOT_TESTS) escapes both.

CMake runs it after linking every ARM64 kernel (with --kernel-only unless
USER_BENCH=ON); a failure fails the build. Self-test:
scripts/tests/test-check-ubench-code.sh.

Usage: check-ubench-code.py --objdump <objdump> [--kernel-only] <slmos.elf>
"""
import argparse
import re
import subprocess
import sys

# function: (calls of copy_from_user, calls of copy_to_user, CSDB, LDTR, STTR)
# at least; 0 means none at all.
# In every ARM64 kernel (--kernel-only checks these and the vectors):
KERNEL_FUNCTIONS = {
    'copy_from_user': (0, 0, 1, 0, 0),
    'copy_to_user': (0, 0, 1, 0, 0),
    '__user_copy_in': (0, 0, 0, 5, 0),
    '__user_copy_out': (0, 0, 0, 0, 5),
}
# Only in a kernel with USER_BENCH=ON:
BENCH_FUNCTIONS = {
    'ub_sys_null': (0, 0, 0, 0, 0),
    'ub_sys_planned': (1, 0, 1, 0, 0),
    'ub_sys_call': (1, 1, 1, 0, 0),
    'ub_sys_reply_wait': (1, 1, 1, 0, 0),
    'ub_sys_receive': (0, 1, 1, 0, 0),
    'ub_sys_reply': (1, 0, 1, 0, 0),
}
# The copy wrappers must reach the routines that hold the LDTR/STTR.
CALLS = {'copy_from_user': '__user_copy_in', 'copy_to_user': '__user_copy_out'}
# The dispatchers, which mask the call number: the kernel's and the bench's.
KERNEL_DISPATCH = 'syscall_dispatch'
BENCH_DISPATCH = 'bench_user_syscall'
VECTORS = ('el0_sync', 'el0_irq', 'el0_fiq', 'el0_serror')

INSN = re.compile(r'^\s*([0-9a-f]+):\s+[0-9a-f]{8}\s+(\S+)\s*(.*)$')


def disassemble(objdump, elf, name):
    """[(address, mnemonic, operands)] of one function."""
    out = subprocess.run([objdump, '-d', '-j', '.text', f'--disassemble={name}', elf],
                         check=True, capture_output=True, text=True).stdout
    insns = []
    for line in out.splitlines():
        m = INSN.match(line)
        if m:
            operands = m.group(3).split('//')[0].strip()
            insns.append((int(m.group(1), 16), m.group(2), operands))
    return insns


def branch_target(operands):
    return int(operands.split()[0], 16)


def has_history_loop(insns):
    """b .+4; subs x,x,#1; b.ne back; dsb nsh; isb, all before the first bl."""
    for i in range(len(insns) - 4):
        (a0, m0, o0), (a1, m1, o1), (_, m2, o2), (_, m3, o3), (_, m4, _) = insns[i:i + 5]
        if m0 == 'bl':
            return False
        if (m0 == 'b' and branch_target(o0) == a1 and
                m1 == 'subs' and re.fullmatch(r'(x\d+), \1, #0x1', o1) and
                m2 == 'b.ne' and branch_target(o2) == a0 and
                m3 == 'dsb' and o3 == 'nsh' and m4 == 'isb'):
            return True
    return False


def calls_of(insns, callee):
    """Calls of callee: bl, or b where the compiler made it a tail call."""
    return sum(m in ('bl', 'b') and o.endswith(f'<{callee}>') for _, m, o in insns)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--objdump', required=True)
    ap.add_argument('--kernel-only', action='store_true',
                    help='the image has no ubench: check the vectors, the system '
                         'call dispatcher and the copy routines only')
    ap.add_argument('elf')
    args = ap.parse_args()
    functions = dict(KERNEL_FUNCTIONS)
    dispatchers = [KERNEL_DISPATCH]
    if not args.kernel_only:
        functions.update(BENCH_FUNCTIONS)
        dispatchers.append(BENCH_DISPATCH)

    errors = []
    for name in VECTORS:
        insns = disassemble(args.objdump, args.elf, name)
        if not insns:
            errors.append(f'{name}: not found')
        elif not has_history_loop(insns):
            errors.append(f'{name}: the branch-history loop (b, subs, b.ne, dsb nsh, isb) '
                          'is not there before the first call')
    for name in dispatchers:
        dispatch = disassemble(args.objdump, args.elf, name)
        if not dispatch:
            errors.append(f'{name}: not found')
        elif not any(m == 'csdb' for _, m, _ in dispatch):
            errors.append(f'{name}: the masked call number (csdb) is not there')
    for name, want in functions.items():
        insns = disassemble(args.objdump, args.elf, name)
        if not insns:
            errors.append(f'{name}: not found')
            continue
        found = (calls_of(insns, 'copy_from_user'), calls_of(insns, 'copy_to_user'),
                 sum(m == 'csdb' for _, m, _ in insns),
                 sum(m in ('ldtr', 'ldtrb') for _, m, _ in insns),
                 sum(m in ('sttr', 'sttrb') for _, m, _ in insns))
        what = ('copy_from_user', 'copy_to_user', 'csdb', 'ldtr', 'sttr')
        for label, n, least in zip(what, found, want):
            if n < least or (least == 0 and n != 0):
                errors.append(f'{name}: {n} {label}, expected '
                              f'{"at least " + str(least) if least else "none"}')
        callee = CALLS.get(name)
        if callee and calls_of(insns, callee) == 0:
            errors.append(f'{name}: no call of {callee}')
    for e in errors:
        print(f'check-ubench-code: {e}', file=sys.stderr)
    if errors:
        print('check-ubench-code: FAIL: a hardening step of the system call path is '
              'missing' + ('' if args.kernel_only else
                           ', and the figures of `ubench` would not be those of '
                           'the calls ADR 0019 plans'), file=sys.stderr)
        return 1
    print(f'check-ubench-code: PASS '
          f'({len(functions) + len(VECTORS) + len(dispatchers)} functions)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
