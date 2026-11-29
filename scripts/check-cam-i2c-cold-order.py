#!/usr/bin/env python3
"""check-cam-i2c-cold-order.py - cam_i2c cold bring-up placement in main.c (#1235).

tegra_i2c_cam_cold() clocks and resets the camera I2C controller through
BPMP after a UEFI-direct boot. kernel_main must call it exactly once,
after `int bpmp_rc = bpmp_init();`, inside the `if (bpmp_rc == 0)` block
that follows, and guarded by `if (boot_source_is_uefi())` (on the kexec
path Linux has left the controller running and tegra_i2c_init is enough).

Usage: check-cam-i2c-cold-order.py [main.c]   (default: kernel/src/main.c)
Exits 1 with a reason when the placement is wrong.
"""
import re
import sys

COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)


def strip_comments(text):
    return COMMENT.sub(lambda m: "\n" * m.group(0).count("\n"), text)


def main(argv):
    path = argv[1] if len(argv) > 1 else "kernel/src/main.c"
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = strip_comments(f.read()).split("\n")

    def find(pattern, start=0):
        rx = re.compile(pattern)
        return [i for i in range(start, len(lines)) if rx.search(lines[i])]

    errors = []
    bpmp = find(r"\bint\s+bpmp_rc\s*=\s*bpmp_init\s*\(\s*\)\s*;")
    calls = find(r"\btegra_i2c_cam_cold\s*\(\s*\)")
    if len(bpmp) != 1:
        errors.append(f"expected one `int bpmp_rc = bpmp_init();`, found {len(bpmp)}")
    if len(calls) != 1:
        errors.append(f"expected one tegra_i2c_cam_cold() call, found {len(calls)}")
    if not errors:
        b, c = bpmp[0], calls[0]
        if c < b:
            errors.append(f"line {c + 1}: tegra_i2c_cam_cold() runs before bpmp_init() "
                          f"(line {b + 1})")
        else:
            ok_gate = find(r"\bif\s*\(\s*bpmp_rc\s*==\s*0\s*\)", b)
            if not ok_gate or ok_gate[0] > c:
                errors.append(f"line {c + 1}: tegra_i2c_cam_cold() is not inside "
                              "`if (bpmp_rc == 0)`")
            # Nearest enclosing `if` before the call must be the UEFI guard.
            ifs = [i for i in range(b, c) if re.search(r"\bif\s*\(", lines[i])]
            if not ifs or not re.search(r"\bif\s*\(\s*boot_source_is_uefi\s*\(\s*\)\s*\)",
                                        lines[ifs[-1]]):
                errors.append(f"line {c + 1}: tegra_i2c_cam_cold() is not directly "
                              "guarded by `if (boot_source_is_uefi())`")
            # Braces opened since the bpmp_rc==0 gate must still be open at the call.
            if ok_gate and ok_gate[0] < c:
                depth = 0
                for i in range(ok_gate[0], c):
                    depth += lines[i].count("{") - lines[i].count("}")
                if depth < 2:
                    errors.append(f"line {c + 1}: tegra_i2c_cam_cold() is outside the "
                                  "bpmp_rc == 0 / boot_source_is_uefi() blocks")
    for e in errors:
        print(f"check-cam-i2c-cold-order: {path}: {e} (#1235)")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
