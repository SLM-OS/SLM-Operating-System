#!/usr/bin/env python3
"""Check the SLM decoder's NEON kernels in a built ARM64 kernel (#1544).

aarch64-unknown-none is +strict-align, so a `vld1q_*` intrinsic compiles to one
load per byte, and opt-level "z" moves parts of a loop into outlined functions.
Both leave the results right and the kernel several times slower, which no test
of the results can see. This reads the disassembly instead. In every kernel
below, each loop must hold its expected vector instructions, at least one vector
load, and no byte load or store, stack access or call.

usage: check-neon-kernels.py ELF
       check-neon-kernels.py --disassembly FILE   (objdump text, for the self-test)
"""

import re
import subprocess
import sys

# Function name -> instructions every loop of it must contain.
KERNELS = {
    "neon_dot_q4_k": ["sdot"],
    "neon_dot_q5_0": ["sdot", "tbl"],
    "neon_dot_q8_0": ["sdot"],
    "neon_dot_q6_k": ["tbl", "fmul", "fadd"],
    "neon_act_max_bits": ["umax"],
    "neon_act_round": ["fcvtas"],
    "neon_f16_widen": ["fcvtl", "fcvtl2"],
    "neon_f16_narrow": ["fcvtn", "fcvtn2"],
    "neon_f16_dot": ["fcvtl", "fcvtl2", "fmul", "fadd"],
    "neon_f16_axpy": ["fcvtl", "fcvtl2", "fmul", "fadd"],
    "neon_kv_dot3": ["fcvtl", "fcvtl2", "fmla"],
    "neon_kv_sum3": ["fcvtl", "fcvtl2", "fmul", "fadd"],
    "neon_silu_mul": ["fdiv", "fcvtn", "fcvtn2"],
    "neon_exp_sum": ["fmul", "fadd"],
    "neon_scale_max": ["fmul", "fcmgt"],
    "neon_f16_sum_sq": ["fcvtl", "fcvtl2", "fmla"],
    "neon_norm_scale": ["fmul", "fcvtn", "fcvtn2"],
    "neon_add_f16_f32": ["fadd", "fcvtn", "fcvtn2"],
    "neon_rope_interleaved": ["ld2", "fmul", "fcvtn2"],
    "neon_rope_split": ["ld2", "fmul", "fcvtn2"],
}

# Kernels without a loop, for one block of 32 activations: checked as a whole,
# except that a Debug build may spill arguments and the result to the stack
# before the first vector load and after the last vector instruction.
STRAIGHT = {"neon_act_max_bits", "neon_act_round"}

OBJDUMP = "aarch64-none-elf-objdump"
HEADER = re.compile(r"^([0-9a-f]+) <(.+)>:$")
INSN = re.compile(r"^\s*([0-9a-f]+):\s+([a-z][\w.]*)\s*(.*)$")
BRANCH = re.compile(r"^(b|b\.\w+|cbn?z|tbn?z)$")
VECTOR = re.compile(r"\bv\d+\.")
TARGET = re.compile(r"(?:^|\s)([0-9a-f]+) <")
BYTE_ACCESS = re.compile(r"^(ld|st)u?rs?b$")


def functions(text):
    """Map symbol -> [(address, mnemonic, operands)]."""
    out, current = {}, None
    for line in text.splitlines():
        header = HEADER.match(line)
        if header:
            current = out.setdefault(header.group(2), [])
            continue
        insn = INSN.match(line)
        if insn and current is not None:
            current.append((int(insn.group(1), 16), insn.group(2), insn.group(3)))
    return out


def loops(insns):
    """Instruction lists between each backward branch and its target."""
    start = insns[0][0] if insns else 0
    for address, op, args in insns:
        target = TARGET.search(args) if BRANCH.match(op) else None
        if target and start <= int(target.group(1), 16) <= address:
            first = int(target.group(1), 16)
            yield [i for i in insns if first <= i[0] <= address]


def check_kernel(name, insns, wanted):
    straight = name in STRAIGHT and insns
    found = [insns] if straight else list(loops(insns))
    if not found:
        return [f"{name}: no loop found"]
    errors = []
    for body in found:
        where = f"{name}: {'code' if straight else 'loop'} at {body[0][0]:x}"
        ops = {op for _, op, _ in body}
        for op in wanted:
            if op not in ops:
                errors.append(f"{where}: no {op}")
        if not any(op in ("ld1", "ld2") and "{v" in args and "}[" not in args
                   for _, op, args in body):
            errors.append(f"{where}: no vector load (ld1, ld2)")
        first, last = body[0][0], body[-1][0]
        if straight:
            first = next((a for a, op, _ in body if op == "ld1"), first)
            last = max((a for a, _, args in body if VECTOR.search(args)), default=last)
        for address, op, args in body:
            if BYTE_ACCESS.match(op):
                errors.append(f"{where}: byte access at {address:x}: {op} {args}")
            elif op in ("bl", "blr"):
                errors.append(f"{where}: call at {address:x}: {op} {args}")
            elif "[sp" in args and first <= address <= last:
                errors.append(f"{where}: stack access at {address:x}: {op} {args}")
    return errors


def main(argv):
    if len(argv) == 3 and argv[1] == "--disassembly":
        with open(argv[2], encoding="utf-8") as f:
            text = f.read()
    elif len(argv) == 2 and not argv[1].startswith("-"):
        run = subprocess.run([OBJDUMP, "-d", "--no-show-raw-insn", argv[1]],
                             stdout=subprocess.PIPE, text=True, check=False)
        if run.returncode != 0:
            print(f"check-neon-kernels: {OBJDUMP} failed on {argv[1]}")
            return 2
        text = run.stdout
    else:
        print(__doc__)
        return 2

    symbols = functions(text)
    errors = []
    for name, wanted in KERNELS.items():
        # Rust mangling puts the length in front, possibly after the digits of
        # the module name: ...4fp1614neon_f16_widen17h<hash>E.
        mangled = re.compile(rf"{len(name)}{name}17h[0-9a-f]{{16}}E$")
        matches = [insns for symbol, insns in symbols.items() if mangled.search(symbol)]
        if not matches:
            errors.append(f"{name}: not in the kernel (renamed, inlined or unused?)")
        for insns in matches:
            errors += check_kernel(name, insns, wanted)
    if errors:
        print("check-neon-kernels: FAILED (runtime/CLAUDE.md \"SIMD\")")
        for error in errors:
            print(f"  {error}")
        return 1
    print(f"check-neon-kernels: {len(KERNELS)} kernels OK")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
