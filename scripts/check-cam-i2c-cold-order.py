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


def function_body(lines, name):
    """Lines of the body of the function `name` defined in `lines`, or None."""
    rx = re.compile(r"^[A-Za-z_][\w\s\*]*\b" + re.escape(name) + r"\s*\(")
    for i, line in enumerate(lines):
        if rx.search(line) and not line.rstrip().endswith(";"):
            depth, started, body = 0, False, []
            for j in range(i, len(lines)):
                opened = lines[j].count("{")
                closed = lines[j].count("}")
                if started or opened:
                    body.append((j, lines[j]))
                depth += opened - closed
                if opened:
                    started = True
                if started and depth <= 0:
                    return body
            return body
    return None


DIRECT = re.compile(r"(?<![>.\w])(bpmp_\w+|tegra_i2c_init|tegra_i2c_cam_cold|tegra_i2c_cam_bring_up|"
                    r"i2c_read|i2c_write)\s*\(|\bvolatile\b")


def check_cold(path):
    errors = []
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = strip_comments(f.read()).split("\n")
    for name in ("tegra_i2c_cold_run", "tegra_i2c_bring_up_ops"):
        body = function_body(lines, name)
        if body is None:
            errors.append(f"{name} not found")
            continue
        for j, line in body:
            m = DIRECT.search(line)
            if m:
                errors.append(f"line {j + 1}: {name} calls {m.group(0).strip()} directly; "
                              "use the ops table so the QEMU mock sees it")
    return errors


def check_imx219(path):
    errors = []
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = strip_comments(f.read()).split("\n")
    body = function_body(lines, "imx219_power_on")
    if body is None:
        return ["imx219_power_on not found"]
    calls = [j for j, line in body if re.search(r"\btegra_i2c_cam_bring_up\s*\(\s*\)", line)]
    if len(calls) != 1:
        errors.append(f"imx219_power_on calls tegra_i2c_cam_bring_up() {len(calls)} times, "
                      "expected once")
    for j, line in body:
        m = re.search(r"(?<![>.\w])(tegra_i2c_init|tegra_i2c_cam_cold|tegra_i2c_cold_run|"
                      r"tegra_i2c_bring_up_ops)\s*\(", line)
        if m:
            errors.append(f"line {j + 1}: imx219_power_on calls {m.group(1)}() directly; "
                          "bring the bus up with tegra_i2c_cam_bring_up()")
    return errors


def main(argv):
    args = argv[1:]
    extra = []
    for flag, fn in (("--cold", check_cold), ("--imx219", check_imx219)):
        if flag in args:
            k = args.index(flag)
            extra.append((args[k + 1], fn))
            del args[k:k + 2]
    path = args[0] if args else "kernel/src/main.c"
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
    bad = bool(errors)
    for xpath, fn in extra:
        for e in fn(xpath):
            print(f"check-cam-i2c-cold-order: {xpath}: {e} (#1235)")
            bad = True
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
