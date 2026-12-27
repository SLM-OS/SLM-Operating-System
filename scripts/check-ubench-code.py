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

A masked index is the whole sequence, not a CSDB alone: `cmp`, then
`sbc <mask>, xzr, xzr` (which the disassembler also prints as
`ngc <mask>, xzr`), then `csdb`, then an `and` that takes the mask, before
anything writes the mask register again. A CSDB that is not part of such a
sequence fails the check. An unoptimised build (BUILD_TYPE=Debug) keeps the
mask on the stack between the `csdb` and the `and` and does not inline the
helpers, so the mask is followed through a store to a stack slot and the
load from it, and a call of a function with `nospec` in its name that holds
a complete sequence counts as a masked index of the caller.

In every image (all that --kernel-only checks):

  - each of the four EL0 vectors (el0_sync, el0_irq, el0_fiq, el0_serror) has
    the whole history loop, barriers included, before its first call (bl);
  - syscall_dispatch() masks the call number;
  - copy_from_user(), copy_to_user() and strncpy_from_user() mask the address
    and call __user_copy_in / __user_copy_out / __user_strncpy_in, which hold
    the unprivileged copies. Word and byte accesses are counted apart:
    __user_copy_in has at least 5 LDTR (4 in the 32-byte loop, 1 in the
    8-byte one) and an LDTRB (the byte loop) and no ordinary load at all;
    __user_copy_out the same with STTR / STTRB and no ordinary store;
    __user_strncpy_in has an LDTRB and no ordinary load;
  - the handlers that index a kernel array with a value from the process
    mask it: sys_send_handler, sys_recv_handler, sys_log_handler;
  - the two Rust entry points that take an index from a process reach a
    masked index in the module that does the indexing: rust_infer() in
    loader::registry, rust_model_touch() in mm::model_mem (the entry point
    itself, or a function of that module at most 6 calls away, whichever
    way the compiler inlined it).

In an image with USER_BENCH=ON also:

  - bench_user_syscall() masks the call number;
  - each bench handler that takes a handle masks it and calls the copy
    routine for each direction it copies in (the planned call masks its
    array index too: 2 sequences); none of them has an LDTR, an STTR or the
    copy loop of its own; the null handler has none of it.

What it cannot see: it finds instructions, not whether they run.
  - It does not know how many rounds the loop runs, which call a line of
    `ubench` makes, or how many bytes a call copies.
  - It checks that a mask is used by an `and`, not that the result of that
    `and` is the value that indexes, nor which of a handler's indexes it is.
  - For the Rust entry points it shows that a masked index is reachable in
    the right module, not that every index on the path is masked.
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

# function: (calls of copy_from_user, calls of copy_to_user, masked indexes,
# LDTR, LDTRB, STTR, STTRB) at least; 0 means none at all.
WHAT = ('copy_from_user', 'copy_to_user', 'masked index', 'ldtr', 'ldtrb', 'sttr', 'sttrb')
# In every ARM64 kernel (--kernel-only checks these and the vectors):
KERNEL_FUNCTIONS = {
    'copy_from_user': (0, 0, 1, 0, 0, 0, 0),
    'copy_to_user': (0, 0, 1, 0, 0, 0, 0),
    'strncpy_from_user': (0, 0, 1, 0, 0, 0, 0),
    '__user_copy_in': (0, 0, 0, 5, 1, 0, 0),
    '__user_copy_out': (0, 0, 0, 0, 0, 5, 1),
    '__user_strncpy_in': (0, 0, 0, 0, 1, 0, 0),
}
# Only in a kernel with USER_BENCH=ON:
BENCH_FUNCTIONS = {
    'ub_sys_null': (0, 0, 0, 0, 0, 0, 0),
    'ub_sys_planned': (1, 0, 2, 0, 0, 0, 0),
    'ub_sys_call': (1, 1, 1, 0, 0, 0, 0),
    'ub_sys_reply_wait': (1, 1, 1, 0, 0, 0, 0),
    'ub_sys_receive': (0, 1, 1, 0, 0, 0, 0),
    'ub_sys_reply': (1, 0, 1, 0, 0, 0, 0),
}
# The copy wrappers must reach the routines that hold the LDTR/STTR.
CALLS = {'copy_from_user': '__user_copy_in', 'copy_to_user': '__user_copy_out',
         'strncpy_from_user': '__user_strncpy_in'}
# Routines that read user memory must not have an ordinary load, and the one
# that writes it no ordinary store: the pattern is of the mnemonics refused.
NO_PLAIN = {
    '__user_copy_in': ('load', re.compile(r'ld(r|p|ur|rs)[bhw]*$')),
    '__user_strncpy_in': ('load', re.compile(r'ld(r|p|ur|rs)[bhw]*$')),
    '__user_copy_out': ('store', re.compile(r'st(r|p|ur)[bh]?$')),
}
# Functions that only have to mask an index: the dispatchers (the kernel's
# and the bench's), which mask the call number, and the handlers that index a
# kernel array with a value from the process.
KERNEL_DISPATCH = 'syscall_dispatch'
BENCH_DISPATCH = 'bench_user_syscall'
KERNEL_MASKERS = ('sys_send_handler', 'sys_recv_handler', 'sys_log_handler')
# Rust entry point: the module (as it appears in a mangled symbol) where its
# index must be masked.
RUST_ENTRIES = {'rust_infer': 'loader8registry', 'rust_model_touch': 'model_mem'}
# Calls from the entry point to the function that masks: 3 and 2 in an
# optimised build, 5 and 3 in an unoptimised one (BUILD_TYPE=Debug).
RUST_DEPTH = 6
VECTORS = ('el0_sync', 'el0_irq', 'el0_fiq', 'el0_serror')

HEAD = re.compile(r'^[0-9a-f]+ <(.+)>:$')
INSN = re.compile(r'^\s*([0-9a-f]+):\s+[0-9a-f]{8}\s+(\S+)\s*(.*)$')
CALLEE = re.compile(r'<([^>+]+)>$')
REG = re.compile(r'^[xw](\d+)$')
# Instructions whose first operand is read, not written.
READS_FIRST = re.compile(r'(cmp|cmn|tst|ccmp|ccmn|cbz|cbnz|tbz|tbnz|st\w+|prfm)$')
# A whole-register stack slot, as the operand after the register of str / ldr.
SLOT = re.compile(r'^(\[(?:sp|x29)(?:, #(?:\d+|0x[0-9a-f]+))?\])$')


def disassemble_all(objdump, elf):
    """{function: [(address, mnemonic, operands)]} of the whole of .text."""
    out = subprocess.run([objdump, '-d', '-j', '.text', elf],
                         check=True, capture_output=True, text=True).stdout
    functions = {}
    insns = None
    for line in out.splitlines():
        h = HEAD.match(line)
        if h:
            insns = functions.setdefault(h.group(1), [])
            continue
        m = INSN.match(line)
        if m and insns is not None:
            operands = m.group(3).split('//')[0].strip()
            insns.append((int(m.group(1), 16), m.group(2), operands))
    return functions


def reg(operand):
    """Register number of x<n> / w<n>, else None."""
    m = REG.match(operand.strip())
    return int(m.group(1)) if m else None


def masks(insns):
    """(complete mask sequences, CSDBs that are not part of one).

    Complete: cmp; sbc m, xzr, xzr (or ngc m, xzr); csdb; and later an `and`
    with m as a source, before an instruction writes m.
    """
    complete = stray = 0
    for i, (_, m, _) in enumerate(insns):
        if m != 'csdb':
            continue
        mask = None
        if i >= 2 and insns[i - 2][1] == 'cmp':
            _, m1, o1 = insns[i - 1]
            ops = [o.strip() for o in o1.split(',')]
            if (m1 == 'sbc' and ops[1:] == ['xzr', 'xzr']) or (m1 == 'ngc' and ops[1:] == ['xzr']):
                mask = reg(ops[0])
        used = False
        if mask is not None:
            # Where the mask is: registers, and stack slots it was stored to
            # (an unoptimised build keeps it on the stack between the csdb
            # and the and).
            regs, slots = {mask}, set()
            for _, m2, o2 in insns[i + 1:]:
                parts = [o.strip() for o in o2.split(',', 1)]
                ops = [reg(o) for o in o2.split(',')]
                slot = SLOT.match(parts[1]) if len(parts) == 2 else None
                if m2 == 'and' and regs & set(ops[1:]):
                    used = True
                    break
                if m2 == 'str' and slot:
                    if ops[0] in regs:
                        slots.add(slot.group(1))
                    else:
                        slots.discard(slot.group(1))
                elif m2 == 'ldr' and slot and slot.group(1) in slots:
                    regs.add(ops[0])
                elif ops and ops[0] in regs and not READS_FIRST.match(m2):
                    regs.discard(ops[0])
                if not regs and not slots:
                    break
        if used:
            complete += 1
        else:
            stray += 1
    return complete, stray


def callees(insns):
    """Names of the functions this one calls or branches to the start of."""
    names = set()
    for _, m, o in insns:
        if m in ('bl', 'b'):
            c = CALLEE.search(o)
            if c:
                names.add(c.group(1))
    return names


def masked_indexes(functions, insns):
    """Mask sequences of a function: its own complete ones, and its calls of
    a mask helper the compiler did not inline (an unoptimised build): a
    function with `nospec` in its name that holds a complete sequence and no
    stray CSDB."""
    complete = masks(insns)[0]
    for _, m, o in insns:
        c = CALLEE.search(o) if m in ('bl', 'b') else None
        if c and 'nospec' in c.group(1):
            ours, stray = masks(functions.get(c.group(1), []))
            if ours > 0 and stray == 0:
                complete += 1
    return complete


def reaches_mask(functions, root, module, depth):
    """A masked index in root, or in a function of module that root reaches
    within depth calls."""
    seen = {root}
    level = [root]
    for d in range(depth + 1):
        following = []
        for name in level:
            insns = functions.get(name, [])
            if (d == 0 or module in name) and masked_indexes(functions, insns) > 0:
                return True
            for c in callees(insns):
                if c not in seen:
                    seen.add(c)
                    following.append(c)
        level = following
    return False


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
    maskers = [KERNEL_DISPATCH, *KERNEL_MASKERS]
    if not args.kernel_only:
        functions.update(BENCH_FUNCTIONS)
        maskers.append(BENCH_DISPATCH)
    text = disassemble_all(args.objdump, args.elf)

    errors = []
    for name in VECTORS:
        insns = text.get(name)
        if not insns:
            errors.append(f'{name}: not found')
        elif not has_history_loop(insns):
            errors.append(f'{name}: the branch-history loop (b, subs, b.ne, dsb nsh, isb) '
                          'is not there before the first call')
    stray_text = ('a csdb that is not part of a mask sequence '
                  '(cmp; sbc/ngc; csdb; and with the mask)')
    for name in maskers:
        insns = text.get(name)
        if not insns:
            errors.append(f'{name}: not found')
            continue
        stray = masks(insns)[1]
        complete = masked_indexes(text, insns)
        if stray:
            errors.append(f'{name}: {stray_text}')
        elif complete == 0:
            errors.append(f'{name}: the masked index (cmp; sbc/ngc; csdb; and) is not there')
    for name, want in functions.items():
        insns = text.get(name)
        if not insns:
            errors.append(f'{name}: not found')
            continue
        stray = masks(insns)[1]
        complete = masked_indexes(text, insns)
        if stray:
            errors.append(f'{name}: {stray_text}')
        found = (calls_of(insns, 'copy_from_user'), calls_of(insns, 'copy_to_user'),
                 complete,
                 sum(m == 'ldtr' for _, m, _ in insns),
                 sum(m == 'ldtrb' for _, m, _ in insns),
                 sum(m == 'sttr' for _, m, _ in insns),
                 sum(m == 'sttrb' for _, m, _ in insns))
        for label, n, least in zip(WHAT, found, want):
            if n < least or (least == 0 and n != 0):
                errors.append(f'{name}: {n} {label}, expected '
                              f'{"at least " + str(least) if least else "none"}')
        callee = CALLS.get(name)
        if callee and calls_of(insns, callee) == 0:
            errors.append(f'{name}: no call of {callee}')
        if name in NO_PLAIN:
            kind, pattern = NO_PLAIN[name]
            plain = sorted({m for _, m, _ in insns if pattern.match(m)})
            if plain:
                errors.append(f'{name}: an ordinary {kind} ({", ".join(plain)}) in a '
                              'routine that may only use the unprivileged ones')
    for name, module in RUST_ENTRIES.items():
        if not text.get(name):
            errors.append(f'{name}: not found')
        elif not reaches_mask(text, name, module, RUST_DEPTH):
            errors.append(f'{name}: no masked index (cmp; sbc/ngc; csdb; and) in it or in a '
                          f'{module} function within {RUST_DEPTH} calls')
    for e in errors:
        print(f'check-ubench-code: {e}', file=sys.stderr)
    if errors:
        print('check-ubench-code: FAIL: a hardening step of the system call path is '
              'missing' + ('' if args.kernel_only else
                           ', and the figures of `ubench` would not be those of '
                           'the calls ADR 0019 plans'), file=sys.stderr)
        return 1
    print(f'check-ubench-code: PASS '
          f'({len(functions) + len(VECTORS) + len(maskers) + len(RUST_ENTRIES)} functions)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
