#!/usr/bin/env python3
"""Generate the GA10B clock-gating table from an nvgpu MMIO trace (#1543).

Reads the trace described in gen-ga10b-reg-table.py and keeps the writes made
by nvgpu's *_load_gating_prod functions (SLCG, BLCG and ELCG "prod" values).
Groups are printed in the order of nvgpu's first call. nvgpu calls some groups
again later (ce2, gsp and blcg_gr on the 2026-11-03 trace); a repeated write
is dropped when it carries the same value and is an error when it does not.

The ELCG idle filters (ga10b_elcg_init_idle_filters) are left out: the therm
rows of ga10b_gr_init_table.c write 0x020200 to 0x020214. The two others,
0x020288 and 0x02028c, read 0 on the trace and nvgpu writes 0 to them; no
SLM-OS table has them.

Scope: the groups nvgpu_cg_init_gr_load_gating_prod loads after every GR reset
are marked GR, the GSP falcon's group GSP, the rest UNIT.

Usage: gen-ga10b-cg-table.py TRACE > table
The output is the generated part of kernel/gpu/nvidia/ga10b_cg_table.c.
"""
import re
import sys

LINE = re.compile(r"\bW ([0-9a-f]{6}) ([0-9a-f]{8}) (?:x\d+ )?"
                  r"ga10b_(\w+)_load_gating_prod\b")
GR = {"slcg_bus", "slcg_chiplet", "slcg_gr", "slcg_perf", "slcg_xbar",
      "slcg_hshub", "blcg_bus", "blcg_gr", "blcg_xbar", "blcg_hshub"}
GSP = {"slcg_gsp"}


def main():
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    groups, seen = {}, {}
    with open(sys.argv[1], encoding="utf-8", errors="replace") as f:
        for number, line in enumerate(f, 1):
            m = LINE.search(line)
            if not m:
                continue
            off, val, name = int(m[1], 16), int(m[2], 16), m[3]
            if off in seen:
                if seen[off] != (val, name):
                    print(f"line {number}: 0x{off:06x} written twice with different "
                          "values or by two groups", file=sys.stderr)
                    return 1
                continue
            seen[off] = (val, name)
            groups.setdefault(name, []).append((off, val))

    print("const struct ga10b_reg_write ga10b_cg_writes[GA10B_CG_WRITES] = {")
    for name, rows in groups.items():
        print(f"    /* {name} */")
        for off, val in rows:
            print(f"    {{ 0x{off:06x}u, 0x{val:08x}u }},")
    print("};\n")
    print("const struct ga10b_cg_group ga10b_cg_groups[GA10B_CG_GROUPS] = {")
    first = 0
    for name, rows in groups.items():
        scope = "GR" if name in GR else "GSP" if name in GSP else "UNIT"
        print(f'    {{ "{name}", {first}u, {len(rows)}u, GA10B_CG_SCOPE_{scope} }},')
        first += len(rows)
    print("};")
    print(f"{first} writes in {len(groups)} groups", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
