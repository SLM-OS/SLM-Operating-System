#!/usr/bin/env python3
"""Check that a Pi 5 or Jetson kernel preempts EL0 code (#1673).

With SECONDARY_PREEMPT the tick only marks a reschedule as pending. el0_irq and
el0_fiq (kernel/arch/arm64/vectors.S) must then call preempt_el0_irq_exit(),
with the trap frame as its argument, after the interrupt handler and as the
last call before the registers are restored (so after lockdep_irq_exit(), if
there is one). Without the call an EL0 loop keeps its CPU. The default QEMU
kernel cannot show that: there the tick calls schedule() inside the ISR. A QEMU
test kernel built with SECONDARY_PREEMPT=ON can (CI job qemu-test-el0-preempt);
this check covers the board kernels, which CI only builds.

preempt_el0_irq_exit() itself must call schedule() and then mask interrupts
again (msr daif) on every path to its return: the caller restores ELR and SPSR,
and an interrupt between those writes and the eret would overwrite them. After
schedule() it must also call nothing and write no memory: the task may be on
another CPU, so a second `reschedule_pending[cpu].v = 0` there would drop a
request that belongs to the old CPU. Only instructions known to leave memory
alone may follow schedule(), with two exceptions:

  - a store addressed through sp (a store to the stack through another
    register, x29 for example, is rejected);
  - in a kernel that has the symbol preempt_el0_counts, which only test kernels
    have, a 64-bit atomic add (ldadd, stadd), the way they count. Its address
    is not checked: the same source without the counters is checked in the
    production kernels, where no atomic add is allowed.

Test kernels are checked as CI builds them, at the Release level (-O2) with
inline LSE atomics. At -O0, -O1 or -Og, or without LSE, the counting is done by
calls, and a correct test kernel is rejected.

A kernel without resched_trampoline was built without SECONDARY_PREEMPT and has
nothing to check; --require makes that an error, for a build that must have it.

CI runs this on every Pi 5 and Jetson kernel it builds and on the
qemu-test-el0-preempt kernel (build-matrix.yml); scripts/tests/test-ci-cells.py
has its self-test.

usage: check-el0-preempt-hook.py [--require] ELF
       check-el0-preempt-hook.py [--require] --disassembly FILE   (objdump -t -d text)
"""

import argparse
import re
import subprocess
import sys

OBJDUMP = "aarch64-none-elf-objdump"
HANDLERS = {"el0_irq": "el1_irq_handler", "el0_fiq": "el1_fiq_handler"}
HOOK = "preempt_el0_irq_exit"
HEADER = re.compile(r"^[0-9a-f]+ <(.+)>:$")
INSN = re.compile(r"^\s*([0-9a-f]+):\s+(\.?[a-z][\w.]*)\s*(.*)$")      # also .inst
BRANCH = re.compile(r"^(b|b\.\w+|cbn?z|tbn?z) (?:.*, )?([0-9a-f]+) <")
# What may follow schedule(), besides branches, ret and the patterns below. A list
# of what leaves memory alone, not of what writes it: that would be st*, swp*,
# cas*, ld<op> (ldclr, ldset, ...), dc zva, calls and more in later architectures.
NO_WRITE = frozenset("""
    nop isb dsb dmb mrs
    ldp ldpsw ldr ldrb ldrh ldrsb ldrsh ldrsw ldur ldurb ldurh ldursb ldursh ldursw ldar ldarb ldarh
    adr adrp mov movk movn movz mvn neg add adds sub subs and ands orr orn eor eon bic bics
    cmp cmn tst ccmp ccmn csel cset csetm csinc csinv csneg cinc cinv cneg
    lsl lsr asr ror bfi bfxil ubfx ubfiz sbfx sbfiz uxtb uxth uxtw sxtb sxth sxtw
    """.split())
DAIF_WRITE = re.compile(r"^msr (daif, x\d+|daif(set|clr), #\w+)$")
STACK_STORE = re.compile(r"^(strb?|strh|sturb?|sturh|stp) [^\[]*\[sp(, #-?\d+)?\]")
COUNT = re.compile(r"^(ldadd|stadd) x")
COUNTS = re.compile(r"^[0-9a-f]+ .*\spreempt_el0_counts$", re.MULTILINE)     # objdump -t


def functions(text):
    """Map symbol -> [(address, "mnemonic operands"), ...]."""
    out, current = {}, None
    for line in text.splitlines():
        if m := HEADER.match(line):
            current = out.setdefault(m[1], [])
        elif current is not None and (m := INSN.match(line)):
            current.append((int(m[1], 16), " ".join(f"{m[2]} {m[3]}".split())))
    return out


def leaves_memory_alone(insn, counts):
    """Whether insn may follow schedule(); counts: the kernel has the counters."""
    return bool(insn.split()[0] in NO_WRITE or DAIF_WRITE.match(insn)
                or STACK_STORE.match(insn) or (counts and COUNT.match(insn)))


def check_remask(code, counts=False):
    """What is wrong with the hook function's own code, or None. Follows every
    path from the call of schedule() to a return."""
    if not code:
        return f"no {HOOK} in the disassembly"
    calls = [i for i, (_, insn) in enumerate(code) if re.search(r"^bl .*<schedule>$", insn)]
    if len(calls) != 1 or any(re.search(r"^b\S* .*<schedule>", insn) and i not in calls
                              for i, (_, insn) in enumerate(code)):
        return (f"{HOOK}: expected one call of schedule() that returns here "
                f"(bl), so that interrupts can be masked after it")
    index = {address: i for i, (address, _) in enumerate(code)}
    todo, seen = [(calls[0] + 1, False)], set()
    while todo:
        i, masked = state = todo.pop()
        if state in seen:
            continue
        seen.add(state)
        if i is None or i >= len(code):
            return f"{HOOK}: a path after schedule() leaves the function without a return"
        insn = code[i][1]
        if re.match(r"msr daif, x\d+$", insn):
            masked = True
        elif insn.startswith("msr daifclr"):
            masked = False
        if insn == "ret":
            if not masked:
                return f"{HOOK}: a path from schedule() to the return does not mask interrupts (msr daif)"
        elif m := BRANCH.match(insn):
            todo.append((index.get(int(m[2], 16)), masked))
            if m[1] != "b":
                todo.append((i + 1, masked))
        elif insn.startswith("br "):
            todo.append((None, masked))
        elif not leaves_memory_alone(insn, counts):
            return (f"{HOOK}: after schedule(), where `cpu` is stale, an instruction "
                    f"not known to leave memory alone: {insn}")
        else:
            todo.append((i + 1, masked))
    return None


def check(vector, handler, code):
    """What is wrong with one vector's code, or None."""
    if not code:
        return f"no {vector} in the disassembly"
    insns = [insn for _, insn in code]

    def find(pattern):
        return [i for i, insn in enumerate(insns) if re.search(pattern, insn)]

    handler_at = find(rf"^bl .*<{handler}>$")
    hook_at = find(rf"^bl .*<{HOOK}>$")
    restore_at = find(r"^msr fpcr, ")       # restore_regs' first write
    eret_at = find(r"^eret$")
    if len(handler_at) != 1 or len(restore_at) != 1 or len(eret_at) != 1:
        return f"{vector}: expected one call of {handler}, one register restore and one eret"
    if len(hook_at) != 1:
        return f"{vector}: {len(hook_at)} calls of {HOOK}, expected one"
    if not handler_at[0] < hook_at[0] < restore_at[0] < eret_at[0]:
        return f"{vector}: {HOOK} is not called between {handler} and the register restore"
    if insns[hook_at[0] - 1] != "mov x0, sp":
        return f"{vector}: {HOOK} is not passed the trap frame (mov x0, sp)"
    if any(re.match(r"blr? ", insn) for insn in insns[hook_at[0] + 1:restore_at[0]]):
        return f"{vector}: {HOOK} is not the last call before the register restore"
    if any(re.match(r"(b|b\.\w+|cbn?z|tbn?z|ret|br)( |$)", insn)
           for insn in insns[handler_at[0]:restore_at[0]]):
        return f"{vector}: a branch between {handler} and the register restore can skip {HOOK}"
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--require", action="store_true")
    ap.add_argument("--disassembly", action="store_true")
    ap.add_argument("file")
    args = ap.parse_args()

    if args.disassembly:
        with open(args.file, encoding="utf-8") as f:
            text = f.read()
    else:
        text = subprocess.run([OBJDUMP, "-t", "-d", "--no-show-raw-insn", args.file],
                              check=True, text=True, stdout=subprocess.PIPE).stdout
    funcs = functions(text)
    if "resched_trampoline" not in funcs:
        if args.require or "el0_irq" not in funcs:
            print(f"check-el0-preempt-hook: FAIL: {args.file} has no "
                  f"{'resched_trampoline (SECONDARY_PREEMPT is off)' if args.require else 'el0_irq'}")
            return 1
        print(f"check-el0-preempt-hook: {args.file} is built without SECONDARY_PREEMPT, nothing to check")
        return 0
    errors = [e for v, h in HANDLERS.items() if (e := check(v, h, funcs.get(v)))]
    if e := check_remask(funcs.get(HOOK), counts=bool(COUNTS.search(text))):
        errors.append(e)
    for e in errors:
        print(f"check-el0-preempt-hook: FAIL: {args.file}: {e}")
    if not errors:
        print(f"check-el0-preempt-hook: {args.file}: el0_irq and el0_fiq call {HOOK}, "
              "which masks interrupts after schedule()")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
