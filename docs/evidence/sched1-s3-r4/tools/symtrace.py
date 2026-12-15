#!/usr/bin/env python3
"""symtrace.py <elf> <pcs> <out>: symbolize the first sample of a
gdbswitch.py trace (function+offset and the instruction text from objdump),
then print per-function instruction counts."""
import sys, subprocess, bisect, collections
elf, pcs, out = sys.argv[1:4]
OD = "/opt/arm-gnu-toolchain/bin/aarch64-none-elf-objdump"
NM = "/opt/arm-gnu-toolchain/bin/aarch64-none-elf-nm"
syms = []
for l in subprocess.run([NM, "-n", elf], capture_output=True, text=True).stdout.splitlines():
    f = l.split()
    if len(f) == 3 and f[1] in "tTwW":
        syms.append((int(f[0], 16), f[2]))
addrs = [a for a, _ in syms]
ins = {}
for l in subprocess.run([OD, "-d", "--no-show-raw-insn", elf], capture_output=True, text=True).stdout.splitlines():
    l = l.strip()
    if ":\t" in l:
        a, _, t = l.partition(":\t")
        try:
            ins[int(a, 16)] = t
        except ValueError:
            pass
seq = []
for l in open(pcs):
    if l.startswith("# steps"):
        break
    if not l.startswith("#"):
        seq.append(int(l, 16))
cnt = collections.OrderedDict()
with open(out, "w") as o:
    o.write("# %s: first sample of %s, %d instructions after the start `bl yield`\n" % (elf, pcs, len(seq)))
    for pc in seq:
        i = bisect.bisect_right(addrs, pc) - 1
        a, n = syms[i]
        cnt[n] = cnt.get(n, 0) + 1
        o.write("%x %s+0x%x\t%s\n" % (pc, n, pc - a, ins.get(pc, "?")))
    o.write("# per function (first-entry order):\n")
    for n, c in cnt.items():
        o.write("#   %-32s %d\n" % (n, c))
for n, c in cnt.items():
    print("%-32s %d" % (n, c))
print("total", len(seq))
