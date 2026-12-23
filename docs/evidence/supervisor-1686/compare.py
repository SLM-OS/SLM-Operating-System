#!/usr/bin/env python3
"""Compare the task-switch functions of two SLM-OS ARM64 builds (#1686).

usage: compare.py <before build dir> <after build dir> <before src> <after src> <output dir>

Nothing is masked in the instruction words. Every difference must be one of:
  branch  a direct branch without relocation to the same function + offset
  string  a relocation to a string constant whose text is the same
Anything else is printed as UNEXPLAINED and the exit code is 1.
"""
import os, re, subprocess, sys

T = 'aarch64-none-elf-'
B0, B1, S0, S1, OUT = sys.argv[1:6]
FILES = {
    'kernel/sched/sched.c': [
        'schedule', 'sched_finish_switch', 'yield', 'scheduler_add_task',
        # static functions the ones above branch to
        'pick_next_task', 'pick_ready_locked', 'remove_from_cpu_queue_locked',
        'add_to_cpu_queue_locked', 'update_deadline_boost', 'spin_unlock',
        'scheduler_add_task_to_cpu.part.0'],
    'kernel/sched/task.c': ['task_block_begin', 'task_wake_locked',
                            'task_create_with_priority', 'task_exit', 'yield'],
    'kernel/arch/arm64/context.S': ['switch_to'],
}
# The global functions that they call.
CALLEES = {
    'kernel/drivers/timer.c': [
        'timer_get_count',
    ],
    'kernel/mm/pmm.c': [
        'pmm_alloc_pages', 'pmm_free_pages',
    ],
    'kernel/mm/vmm.c': [
        'vmm_boot_l1_pa', 'vmm_user_addrspace_switch',
    ],
    'kernel/sched/sched.c': [
        'sched_ai_record_completion', 'scheduler_terminate_task',
        'steal_pdwin_clear', 'steal_pdwin_set',
    ],
    'kernel/sched/smp.c': [
        'cpu_logical_id', 'smp_notify_cpu', 'smp_wake_trace_note',
    ],
    'kernel/sched/steal_deque.c': [
        'steal_deque_is_empty', 'steal_deque_push', 'steal_deque_steal',
    ],
    'kernel/sched/task.c': [
        'task_current', 'task_current_on_cpu', 'task_destroy_gen',
        'task_set_current',
    ],
    'kernel/sched/task_sleep.c': [
        'task_sleep_unlink',
    ],
    'kernel/src/kprintf.c': [
        'uart_printf',
    ],
    'kernel/src/panic.c': [
        'panic',
    ],
    'kernel/src/sched_trace.c': [
        'sched_trace_record_switch',
    ],
    'kernel/src/slm_ffi.c': [
        'slm_get_time_ns',
    ],
    'kernel/src/string.c': [
        'memset',
    ],
}
for _src, _fns in CALLEES.items():
    FILES[_src] = FILES.get(_src, []) + _fns
# Rust functions that they call: not in the C objects, so compared in slmos.elf.
RUST = ['sched_runtime_balance_config_acquire', 'sched_runtime_balance_config_release',
        'sched_runtime_deadline_thresholds_snapshot', 'sched_trace_ai_record_completion',
        'sched_trace_ai_record_decision']
BRANCH = re.compile(r'(b|bl|b\.\w+|cbn?z|tbn?z)\s')
bad = 0


def run(*a):
    return subprocess.run(a, capture_output=True, text=True, check=True).stdout


def obj(d, src):
    return f'{d}/CMakeFiles/slmos.elf.dir/{src}.obj'


def disasm(path, fn):
    """[(offset, word, text, [relocations])], raw text"""
    raw = run(T + 'objdump', '-dr', '--disassemble=' + fn, path)
    out = []
    for l in raw.splitlines():
        m = re.match(r'\s+([0-9a-f]+):\s+([0-9a-f]{8})\s+(.*)', l)
        if m:
            out.append((int(m[1], 16), m[2], m[3].strip(), []))
            continue
        m = re.match(r'\s+[0-9a-f]+:\s+(R_AARCH64\S+)\s+(\S+)', l)
        if m:
            out[-1][3].append((m[1], m[2]))
    base = out[0][0] if out else 0
    return [(a - base, w, t, r) for a, w, t, r in out], raw


def section(path, name):
    tmp = os.path.join(OUT, '.sec')
    run(T + 'objcopy', '-O', 'binary', '--only-section=' + name,
        '--set-section-flags', name + '=alloc', path, tmp)
    data = open(tmp, 'rb').read()
    os.unlink(tmp)
    return data


def string(path, src, sym):
    m = re.match(r'(\.rodata\.str[\w.]*)(?:\+0x([0-9a-f]+))?$', sym)
    if not m:
        return None
    s = section(path, m[1])[int(m[2] or '0', 16):].split(b'\0')[0].decode()
    return s.replace(src.rstrip('/') + '/', '')


def target(text):
    m = re.search(r'<(.+?)>', text)
    return m[1] if BRANCH.match(text) and m else None


def data_layout(path):
    """data symbols (section, offset, size, name): what .bss+0x... means"""
    r = []
    for l in run(T + 'objdump', '-t', path).splitlines():
        m = re.match(r'([0-9a-f]+) .{7} (\.(?:bss|data|rodata)\S*)\s+([0-9a-f]+) (.+)', l)
        if m and ' O ' in l:
            r.append((m[2], m[1], m[3], m[4].strip()))
    return sorted(r)


def linked(d, fn, want):
    """the copy of fn in slmos.elf that has as many instructions as in the object"""
    w, _ = disasm(d + '/slmos.elf', fn)
    return w if len(w) == want else None


raws = ['', '']
for src, fns in FILES.items():
    p0, p1 = obj(B0, src), obj(B1, src)
    l0, l1 = data_layout(p0), data_layout(p1)
    print(f'{src}: data symbols {len(l0)}/{len(l1)}, layout {"same" if l0 == l1 else "DIFFERENT"}')
    bad += l0 != l1
    for sec in ('.rodata', '.data'):
        try:
            same = section(p0, sec) == section(p1, sec)
        except subprocess.CalledProcessError:
            continue
        print(f'{src}: {sec} contents {"same" if same else "DIFFERENT"}')
        bad += not same
    for fn in fns:
        a, ra = disasm(p0, fn)
        b, rb = disasm(p1, fn)
        if not a and not b:
            continue
        raws[0] += ra
        raws[1] += rb
        same = br = st = un = 0
        if len(a) != len(b):
            print(f'  {fn}: UNEXPLAINED length {len(a)} / {len(b)}')
            bad += 1
            continue
        for x, y in zip(a, b):
            texts = [(string(p0, S0, r[1]), string(p1, S1, q[1])) for r, q in zip(x[3], y[3])]
            if x[1] == y[1] and x[3] == y[3] and all(t == u for t, u in texts):
                same += 1
            elif x[1] != y[1] and x[3] == y[3] == [] and target(x[2]) and \
                    (x[2].split()[0], target(x[2])) == (y[2].split()[0], target(y[2])):
                br += 1
            elif x[1] == y[1] and [r[0] for r in x[3]] == [r[0] for r in y[3]] and \
                    all(t is not None and t == u for t, u in texts):
                st += 1
                print(f'  {fn} +{x[0]:#x}: {x[3][0][1]} -> {y[3][0][1]}, both {texts[0][0]!r}')
            else:
                un += 1
                print(f'  {fn} +{x[0]:#x}: UNEXPLAINED {x} / {y}')
        bad += un
        # Linked image: a word may differ only on a relocation or such a branch.
        e0, e1 = linked(B0, fn, len(a)), linked(B1, fn, len(b))
        if e0 and e1:
            dif = [i for i in range(len(a)) if e0[i][1] != e1[i][1]]
            odd = [i for i in dif if not a[i][3] and not target(a[i][2])]
            fixed = [i for i in range(len(a)) if not a[i][3] and not target(a[i][2])
                     and not (a[i][1] == b[i][1] == e0[i][1] == e1[i][1])]
            link = f'linked: {len(dif)} words differ, {len(odd)} of them not on a relocation or branch, ' \
                   f'{len(fixed)} other words changed by the linker'
            bad += len(odd) + len(fixed)
        else:
            link = 'linked: NOT COMPARED'
            bad += 1
        print(f'  {fn}: {len(a)} instructions, {same} same, {br} branch, {st} string, {un} unexplained; {link}')


print('runtime (Rust), linked image only:')
for fn in RUST:
    a, ra = disasm(B0 + '/slmos.elf', fn)
    b, rb = disasm(B1 + '/slmos.elf', fn)
    raws[0] += ra
    raws[1] += rb
    dif = [(x, y) for x, y in zip(a, b) if x[1] != y[1]]
    odd = [q for q in dif if not target(q[0][2]) or
           (q[0][2].split()[0], target(q[0][2])) != (q[1][2].split()[0], target(q[1][2]))]
    un = len(odd) + (len(a) != len(b)) + (not a)
    bad += un
    print(f'  {fn}: {len(a)} instructions, {len(a) - len(dif)} same, '
          f'{len(dif) - len(odd)} branch, 0 string, {un} unexplained')
    for q in odd:
        print(f'    UNEXPLAINED {q}')


def listing(d, side):
    """offset, word, text and relocation of every function, start address removed"""
    out = ''
    for src, fns in FILES.items():
        for fn in fns:
            ins, _ = disasm(obj(d, src), fn)
            if ins:
                out += f'\n{src} {fn}\n'
            for off, w, t, r in ins:
                t = re.sub(r'\b[0-9a-f]+ (<)', r'\1', t) if target(t) or r else t
                out += f'{off:5x} {w} {t}' + ''.join(f'  [{x} {y}]' for x, y in r) + '\n'
    for fn in RUST:
        out += f'\nruntime (linked) {fn}\n'
        for off, w, t, r in disasm(d + '/slmos.elf', fn)[0]:
            out += f"{off:5x} {w} {re.sub(r'[0-9a-f]+ (<)', chr(92) + '1', t) if target(t) else t}\n"
    open(f'{OUT}/{side}.txt', 'w').write(out)


listing(B0, 'before')
listing(B1, 'after')
for side, raw, src in (('before', raws[0], S0), ('after', raws[1], S1)):
    raw = re.sub(r'^\S*/(?=slmos\.elf:)|^\S+/slmos\.elf\.dir/', '', raw, flags=re.M)
    open(f'{OUT}/raw-{side}.txt', 'w').write(raw)
d = subprocess.run(['diff', '-u0', 'before.txt', 'after.txt'], cwd=OUT, capture_output=True, text=True).stdout
d = re.sub(r'^(---|\+\+\+) (\S+)\t.*$', r'\1 \2', d, flags=re.M)
open(OUT + '/switch.diff', 'w').write(d)
print('RESULT:', 'identical apart from relocated addresses' if not bad else f'NOT identical ({bad})')
sys.exit(1 if bad else 0)
