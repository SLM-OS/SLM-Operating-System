#!/usr/bin/env python3
"""Instructions issued per launch by the prefill matmuls, from their SASS (#1166).

The benchmark compares two times; this gives the ratio the instruction counts
alone would predict, so the two can be set side by side. For each kernel it
walks the disassembly once: every instruction counts once per iteration of the
loops around it (K/256 blocks, and 4 passes per block), and code behind a
forward branch counts by how often the branch is not taken: never skipped when
it guards a whole loop, half the time for a two-way choice, and by the share of
warps that load a second x tile when it holds that tile's mma. The result is
an estimate of warp instructions, not a cycle count.

    mm-bs16-instr.py <bs.cubin> <bs16.cubin>

Prints one line per shape: q6 K N <bs instructions> <bs16 instructions>.
"""
import importlib.util
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("oplib_extract", HERE.parent / "oplib-extract.py")
ox = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ox)

# As mm_bs16_bench.cu: (q6, K, N).
SHAPES = [(0, 1536, 8960), (0, 1536, 1536), (0, 8960, 1536), (1, 8960, 1536),
          (0, 2048, 8192), (0, 2048, 2048), (0, 8192, 2048), (1, 8192, 2048),
          (0, 2048, 512), (1, 2048, 512)]


def disassemble(cubin, mangled):
    text = subprocess.run(["cuobjdump", "-sass", cubin], capture_output=True, text=True,
                          check=True).stdout
    code, inside = [], False
    for line in text.splitlines():
        m = re.search(r"Function : (\S+)", line)
        if m:
            inside = m.group(1) == mangled
            continue
        m = re.match(r"\s*/\*([0-9a-f]{4,5})\*/\s+(.*?);", line)
        if m and inside:
            code.append((int(m.group(1), 16), m.group(2).strip()))
    return code


def per_warp(code, nb, second):
    """Expected instructions of one warp. second: share of warps with two x tiles."""
    pcs = [a for a, _ in code]
    branch = {}
    for a, i in code:
        m = re.search(r"\bBRA\b.*?0x([0-9a-f]+)", i)
        if m:
            branch[a] = (int(m.group(1), 16), i.startswith("@"))
    # A branch to itself is the padding after the last EXIT, not a loop.
    loops = sorted((t, a) for a, (t, _) in branch.items() if t < a)
    assert len(loops) in (2, 3), loops
    outer = min(loops)
    trips = {lp: nb if lp == outer else (4 if len(loops) == 2 else 2) for lp in loops}

    def share_skipped(a, t):
        inside = [i for b, i in code if a < b < t]
        if any(a < lo and hi < t for lo, hi in loops):
            return 0.0
        if any("HMMA" in i for i in inside):
            return 1.0 - second
        return 0.5

    reach = dict.fromkeys(pcs, 0.0)
    reach[pcs[0]] = 1.0
    total = 0.0
    for n, (a, i) in enumerate(code):
        v = reach[a]
        times = 1
        for (lo, hi), k in trips.items():
            if lo <= a <= hi:
                times *= k
        total += v * times
        nxt = pcs[n + 1] if n + 1 < len(pcs) else None
        if a in branch and branch[a][0] > a:
            t, cond = branch[a]
            s = share_skipped(a, t) if cond else 1.0
            reach[t] += v * s
            if nxt is not None:
                reach[nxt] += v * (1.0 - s)
        elif nxt is not None and not i.startswith("EXIT"):
            reach[nxt] += v
    return total


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    code = {}
    for cubin in sys.argv[1:]:
        for name, k in ox.read_kernels(cubin).items():
            code[name] = disassemble(cubin, k["mangled"])
    for q6, k, n in SHAPES:
        f = "slm_mm_q%dk_hmma_bs" % (6 if q6 else 4)
        nw = min(8, max(4, (n + 255) // 256))
        old = -(-n // 120) * 8 * per_warp(code[f], k // 256, 0.0)
        new = -(-n // (16 * nw)) * nw * per_warp(code[f + "16"], k // 256, (8 - nw) / nw)
        print(f"{q6} {k} {n} {old:.0f} {new:.0f}")


if __name__ == "__main__":
    main()
