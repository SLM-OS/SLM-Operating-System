#!/usr/bin/env python3
"""Check that the hardening steps of `ubench` are in the built kernel (#1673).

The bench system calls (kernel/src/bench_user.c) cost what they do because
they clear the branch history, mask process-supplied indices and copy user
memory with LDTR/STTR. If an edit loses one of these steps, the figures are
too good. The boot tests count the steps, but only in test kernels. This reads
the disassembly of every image, those that are measured included:

  - bench_user_syscall() has the whole history loop, barriers included,
    followed by the masked call number (CSDB);
  - each hardened handler masks the handle (CSDB) and has the unprivileged
    copies: 5 LDTR for a copy in and 5 STTR for a copy out (4 in the 32-byte
    loop, 1 in the 8-byte one);
  - the plain and the null handlers have none of it, so that the comparison
    shows the difference.

What it cannot see: it finds instructions, not whether they run.
  - A loop that some calls branch around is found only if the branch moves the
    masked call number away from the loop.
  - It does not know how many rounds the loop runs, which call a line of
    `ubench` makes, or how many bytes a call copies.
test_bench_user.c counts all of these at run time, in test kernels. A
difference that exists only outside test kernels (an #if on ENABLE_BOOT_TESTS)
escapes both.

CMake runs it after linking every kernel with USER_BENCH=ON; a failure fails
the build. Self-test: scripts/tests/test-check-ubench-code.sh.

Usage: check-ubench-code.py --objdump <objdump> <slmos.elf>
"""
import argparse
import re
import subprocess
import sys

# handler: (LDTR, STTR, CSDB) at least; 0 means none at all.
HANDLERS = {
    'ub_sys_null': (0, 0, 0),
    'ub_sys_planned': (5, 0, 1),
    'ub_sys_call': (5, 5, 1),
    'ub_sys_reply_wait': (5, 5, 1),
    'ub_sys_receive': (0, 5, 1),
    'ub_sys_reply': (5, 0, 1),
    'ub_sys_call_plain': (0, 0, 0),
    'ub_sys_reply_wait_plain': (0, 0, 0),
}
DISPATCH = 'bench_user_syscall'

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
    """b .+4; subs x,x,#1; b.ne back; dsb nsh; isb; ...; csdb."""
    for i in range(len(insns) - 5):
        (a0, m0, o0), (a1, m1, o1), (_, m2, o2), (_, m3, o3), (_, m4, _) = insns[i:i + 5]
        if (m0 == 'b' and branch_target(o0) == a1 and
                m1 == 'subs' and re.fullmatch(r'(x\d+), \1, #0x1', o1) and
                m2 == 'b.ne' and branch_target(o2) == a0 and
                m3 == 'dsb' and o3 == 'nsh' and m4 == 'isb'):
            return any(m == 'csdb' for _, m, _ in insns[i + 5:i + 15])
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--objdump', required=True)
    ap.add_argument('elf')
    args = ap.parse_args()

    errors = []
    dispatch = disassemble(args.objdump, args.elf, DISPATCH)
    if not dispatch:
        errors.append(f'{DISPATCH}: not found')
    elif not has_history_loop(dispatch):
        errors.append(f'{DISPATCH}: the branch-history loop (b, subs, b.ne, dsb nsh, isb) '
                      'and the masked call number (csdb) after it are not there')
    for name, want in HANDLERS.items():
        insns = disassemble(args.objdump, args.elf, name)
        if not insns:
            errors.append(f'{name}: not found')
            continue
        for mnemonic, least in zip(('ldtr', 'sttr', 'csdb'), want):
            n = sum(m == mnemonic for _, m, _ in insns)
            if n < least or (least == 0 and n != 0):
                errors.append(f'{name}: {n} {mnemonic}, expected '
                              f'{"at least " + str(least) if least else "none"}')
    for e in errors:
        print(f'check-ubench-code: {e}', file=sys.stderr)
    if errors:
        print('check-ubench-code: FAIL: the figures of `ubench` would not be those of '
              'the calls ADR 0019 plans', file=sys.stderr)
        return 1
    print(f'check-ubench-code: PASS ({len(HANDLERS) + 1} functions)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
