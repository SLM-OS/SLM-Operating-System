#!/usr/bin/env python3
"""Check the serial log of test_fault_dump_nested_halts_with_one_line (#1866).

CPUs 1 to 3 each go wrong inside their own fault dump. The kernel's test sees
only counters; this checks what was printed:

  - each CPU prints exactly one "inside this CPU's dump, halting it" line;
  - the line has all three register values: the PC is in the function that
    went wrong, and for the CPUs that took a data abort (1 and 2) the other
    two are that abort's;
  - the CPU prints nothing after it.

Usage: check-nested-dump-log.py <log>
"""
import re
import sys

MARK = "inside this CPU's dump, halting it:"
BAD_ADDRESS = 0x7F0000000000        # what fault_dump.c's selftest hook reads
ARM64 = re.compile(r"ESR=0x([0-9a-f]+) ELR=0x([0-9a-f]+) FAR=0x([0-9a-f]+)$")
X86_64 = re.compile(r"vector=(\d+) RIP=0x([0-9a-f]+) CR2=0x([0-9a-f]+)$")
SITE = re.compile(r"\[fault_dump selftest\] goes wrong in 0x([0-9a-f]+)$")
SITE_BYTES = 96                     # fault_dump_selftest_go_wrong() is shorter
ABORT_CPUS = (1, 2)
PANIC_CPU = 3


def check_cpu(cpu, lines, site):
    own = [line for line in lines if line.startswith(f"[cpu{cpu}] ")]
    marked = [i for i, line in enumerate(own) if MARK in line]
    if len(marked) != 1:
        return f"cpu{cpu}: {len(marked)} nested-dump lines, expected 1"
    after = own[marked[0] + 1:]
    if after:
        return f"cpu{cpu}: printed after its nested-dump line: {after[0]!r}"
    line = own[marked[0]]
    arm, x86 = ARM64.search(line), X86_64.search(line)
    if arm:
        is_abort = int(arm[1], 16) >> 26 == 0x25    # data abort, same EL
        pc, addr = int(arm[2], 16), int(arm[3], 16)
    elif x86:
        is_abort = int(x86[1]) == 14
        pc, addr = int(x86[2], 16), int(x86[3], 16)
    else:
        return f"cpu{cpu}: register values missing: {line!r}"
    if not site <= pc <= site + SITE_BYTES:
        return f"cpu{cpu}: PC not in the function at {site:#x}: {line!r}"
    if cpu in ABORT_CPUS and not (is_abort and addr == BAD_ADDRESS):
        return f"cpu{cpu}: not the registers of the nested abort: {line!r}"
    if cpu == PANIC_CPU and "panic() call" not in line:
        return f"cpu{cpu}: does not say it was a panic(): {line!r}"
    return None


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    with open(sys.argv[1], encoding="utf-8", errors="replace") as f:
        lines = [line.rstrip() for line in f]
    site = next((int(m[1], 16) for m in map(SITE.search, lines) if m), None)
    if site is None:
        sys.exit("[FAIL] check-nested-dump-log: the test's 'goes wrong in' line is missing")
    errors = [e for e in (check_cpu(c, lines, site)
                          for c in (*ABORT_CPUS, PANIC_CPU)) if e]
    for e in errors:
        print(f"[FAIL] check-nested-dump-log: {e}")
    if errors:
        sys.exit(1)
    print("[PASS] check-nested-dump-log: one line per CPU, nothing after it")


if __name__ == "__main__":
    main()
