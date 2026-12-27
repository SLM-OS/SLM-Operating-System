# funcdiff.py <objA> <objB>: per function, is the disassembly (with relocations,
# addresses removed) of the two object files the same? Prints each function's
# size in both and SAME or DIFF, then where each starts.
import subprocess, sys, re, hashlib
def funcs(p):
    out = subprocess.run(['aarch64-none-elf-objdump', '-d', '-r', '--no-show-raw-insn', p], capture_output=True, text=True).stdout
    f = {}; order = []; cur = None
    for l in out.splitlines():
        m = re.match(r'^([0-9a-f]+) <(.+)>:$', l)
        if m:
            cur = m.group(2); f[cur] = [int(m.group(1), 16), []]; order.append(cur); continue
        if cur and l.strip():
            l = re.sub(r'^\s*[0-9a-f]+:\s*', '', l)            # the address column
            l = re.sub(r'\b[0-9a-f]+ (<[^>]+>)', r'\1', l)      # branch target addresses
            f[cur][1].append(l)
    return f, order
a, oa = funcs(sys.argv[1]); b, ob = funcs(sys.argv[2])
same = diff = 0
for n in oa:
    if n not in b: print(f'{n}: only in A'); diff += 1; continue
    eq = a[n][1] == b[n][1]
    same += eq; diff += not eq
    print(f'{"SAME" if eq else "DIFF"} {n}: {len(a[n][1])} lines at {a[n][0]:#x} / {len(b[n][1])} lines at {b[n][0]:#x}')
for n in ob:
    if n not in a: print(f'{n}: only in B'); diff += 1
print(f'{same} functions the same, {diff} differ')
