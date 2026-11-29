#!/usr/bin/env python3
"""check-cam-i2c-cold-order.py - cam_i2c cold bring-up wiring (#1235).

The boot decision (cold bring-up only with BPMP up on a UEFI-direct
boot) lives in tegra_i2c_cam_boot_hook_ops(), which QEMU tests run as a
decision table. This script checks only the wiring around it:

  main.c       tegra_i2c_cam_boot_hook(<var>) is called exactly once,
               after the first `<var> = bpmp_init()`, as a statement of
               its own (`x = hook(<var>);` or `(void)hook(<var>);`), not
               the body of a braceless if/while/for/else, not under any
               if/else/loop block or #if opened after bpmp_init, and with
               <var> unchanged in between; main.c calls none of the cold
               entry points (tegra_i2c_cam_cold, tegra_i2c_cold_run,
               tegra_i2c_cam_boot_hook_ops) directly.
  --cold FILE  tegra_i2c_cold_run, tegra_i2c_bring_up_ops and
               tegra_i2c_cam_boot_hook_ops reach BPMP and the controller
               only through their `ops` table (no direct bpmp_* /
               tegra_i2c_init / tegra_i2c_cam_* call and no MMIO), so the
               QEMU mock tests cover the real order.
  --imx219 F   imx219_power_on (or, when it is a thin locking wrapper,
               its static body imx219_power_on_hw) brings the bus up
               only through imx219_cam_bus_check(), exactly once;
               imx219_cam_bus_check tests imx219_cam_bus_wedged before
               its one imx219_cam_bus_bring_up() call; that function is
               the file's only tegra_i2c_cam_bring_up() caller; and
               none of them calls tegra_i2c_init or tegra_i2c_cam_cold
               directly.

Usage: check-cam-i2c-cold-order.py [main.c] [--cold FILE] [--imx219 FILE]
       (default main.c: kernel/src/main.c)
Exits 1 with a reason when a rule is broken.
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
    for name in ("tegra_i2c_cold_run", "tegra_i2c_bring_up_ops",
                 "tegra_i2c_cam_boot_hook_ops"):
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
    # One bring-up path (#1235): the power-up sequence (imx219_power_on,
    # or its static body imx219_power_on_hw when imx219_power_on is a
    # thin locking wrapper) reaches the bus only through
    # imx219_cam_bus_check(); the check tests the sticky wedged flag
    # before it calls imx219_cam_bus_bring_up(), and that is the only
    # caller of tegra_i2c_cam_bring_up(). A wedged bus is then never
    # re-initialised (tegra_i2c_init polls for up to 1 s with IRQs off),
    # and a bring-up that times out on any path marks it wedged.
    LOW = re.compile(r"(?<![>.\w])(tegra_i2c_init|tegra_i2c_cam_cold|tegra_i2c_cold_run|"
                     r"tegra_i2c_bring_up_ops)\s*\(")

    def count(body, rx):
        return [j for j, line in body if re.search(rx, line)]

    def no_low(name, body, also_bring_up):
        for j, line in body:
            m = LOW.search(line)
            if m:
                errors.append(f"line {j + 1}: {name} calls {m.group(1)}() directly; "
                              "bring the bus up through imx219_cam_bus_check()")
            if also_bring_up and re.search(r"\btegra_i2c_cam_bring_up\s*\(", line):
                errors.append(f"line {j + 1}: {name} calls tegra_i2c_cam_bring_up() directly; "
                              "bring the bus up through imx219_cam_bus_check(), which "
                              "honours the sticky wedged flag")

    names = ["imx219_power_on"]
    if function_body(lines, "imx219_power_on_hw") is not None:
        names.append("imx219_power_on_hw")
    seq = names[-1]
    for name in names:
        body = function_body(lines, name)
        if body is None:
            return [f"{name} not found"]
        calls = count(body, r"\bimx219_cam_bus_check\s*\(\s*\)")
        want = 1 if name == seq else 0
        if len(calls) != want:
            errors.append(f"{name} calls imx219_cam_bus_check() {len(calls)} times, "
                          f"expected {'once' if want else 'never (the sequence is in ' + seq + ')'}")
        no_low(name, body, True)

    check = function_body(lines, "imx219_cam_bus_check")
    if check is None:
        errors.append("imx219_cam_bus_check not found")
    else:
        bring = count(check, r"\bimx219_cam_bus_bring_up\s*\(\s*\)")
        if len(bring) != 1:
            errors.append(f"imx219_cam_bus_check calls imx219_cam_bus_bring_up() "
                          f"{len(bring)} times, expected once")
        else:
            wedged = [j for j in count(check, r"\bimx219_cam_bus_wedged\b") if j < bring[0]]
            if not wedged:
                errors.append(f"line {bring[0] + 1}: imx219_cam_bus_check brings the bus up "
                              "without testing imx219_cam_bus_wedged first; a wedged bus "
                              "must not be re-initialised")
        no_low("imx219_cam_bus_check", check, True)

    up = function_body(lines, "imx219_cam_bus_bring_up")
    if up is None:
        errors.append("imx219_cam_bus_bring_up not found")
    else:
        if len(count(up, r"\btegra_i2c_cam_bring_up\s*\(\s*\)")) != 1:
            errors.append("imx219_cam_bus_bring_up must call tegra_i2c_cam_bring_up() exactly once")
        no_low("imx219_cam_bus_bring_up", up, False)

    # Nothing else in the file may call tegra_i2c_cam_bring_up().
    up_lines = {j for j, _ in up} if up else set()
    for j, line in enumerate(lines):
        if j in up_lines:
            continue
        if re.search(r"(?<![>.\w])tegra_i2c_cam_bring_up\s*\(\s*\)", line):
            errors.append(f"line {j + 1}: tegra_i2c_cam_bring_up() called outside "
                          "imx219_cam_bus_bring_up")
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
    bpmp = find(r"\b(\w+)\s*=\s*bpmp_init\s*\(\s*\)")
    hooks = find(r"\btegra_i2c_cam_boot_hook\s*\(")
    direct = find(r"\b(tegra_i2c_cam_cold|tegra_i2c_cold_run|tegra_i2c_cam_boot_hook_ops)\s*\(")
    for i in direct:
        errors.append(f"line {i + 1}: main.c calls a cold entry point directly; "
                      "call tegra_i2c_cam_boot_hook(<bpmp_init result>) from kernel_main "
                      "after bpmp_init instead")
    if not bpmp:
        errors.append("no `<var> = bpmp_init()` found")
    if len(hooks) != 1:
        errors.append(f"expected one tegra_i2c_cam_boot_hook() call, found {len(hooks)}")
    if not errors:
        b, c = bpmp[0], hooks[0]
        var = re.search(r"\b(\w+)\s*=\s*bpmp_init", lines[b]).group(1)
        if c < b:
            errors.append(f"line {c + 1}: tegra_i2c_cam_boot_hook() runs before bpmp_init() "
                          f"(line {b + 1})")
        else:
            v = re.escape(var)
            # 1. Whitelist the call statement itself: a plain assignment
            #    or a (void) call, alone on its line.
            call_ok = (
                re.match(r"^\s*(?:(?:const|unsigned|signed|int|long|short|int\d+_t)\s+)*"
                         r"\w+\s*=\s*tegra_i2c_cam_boot_hook\(\s*" + v
                         + r"\s*\)\s*;\s*$", lines[c])
                or re.match(r"^\s*\(void\)\s*tegra_i2c_cam_boot_hook\(\s*" + v
                            + r"\s*\)\s*;\s*$", lines[c]))
            if not call_ok:
                errors.append(f"line {c + 1}: the hook call must be a statement of its own, "
                              f"`x = tegra_i2c_cam_boot_hook({var});` or "
                              f"`(void)tegra_i2c_cam_boot_hook({var});`")
            # 2. Not the body of a braceless if/while/for/else/do, even when
            #    the condition spans lines: the text from the previous `;`,
            #    `{` or `}` up to the call must not start with one of them.
            prefix = []
            stop = None
            for i in range(c - 1, b, -1):
                if lines[i].lstrip().startswith("#"):
                    continue
                text = lines[i]
                cut = max(text.rfind(";"), text.rfind("{"), text.rfind("}"))
                if cut >= 0:
                    prefix.append(text[cut + 1:])
                    stop = i
                    break
                prefix.append(text)
            stmt = " ".join(reversed(prefix)).strip()
            if re.match(r"(if|while|for|else|do)\b", stmt):
                errors.append(f"line {c + 1}: the hook call is the body of the braceless "
                              f"`{stmt}` (from line {(stop if stop is not None else b) + 1}); "
                              "call it unconditionally")
            # 3. bpmp_init's result reaches the hook unchanged.
            assign = re.compile(r"(?<![\w.>])" + v
                                + r"\s*(=(?!=)|\+=|-=|\*=|/=|%=|&=|\|=|\^=|<<=|>>=|\+\+|--)"
                                + r"|(\+\+|--)\s*" + v + r"\b|(?<!&)&(?!&)\s*" + v + r"\b")
            for i in range(b + 1, c):
                if assign.search(lines[i]):
                    errors.append(f"line {i + 1}: `{var}` is changed between bpmp_init() and "
                                  "the hook; pass bpmp_init()'s result unchanged")
            # 4. No preprocessor conditional opened after bpmp_init still open.
            depth = 0
            for i in range(b + 1, c):
                t = lines[i].strip()
                if re.match(r"#\s*(if|ifdef|ifndef)\b", t):
                    depth += 1
                elif re.match(r"#\s*endif\b", t) and depth > 0:
                    depth -= 1
            if depth > 0:
                errors.append(f"line {c + 1}: the hook call is inside a #if opened after "
                              "bpmp_init(); call it unconditionally")
            stack = []
            for i in range(0, c):
                for ch in lines[i]:
                    if ch == "{":
                        stack.append(i)
                    elif ch == "}" and stack:
                        stack.pop()
            for i in stack:
                # An Allman `{` alone on its line belongs to the statement on
                # the previous non-blank line.
                head = i
                if lines[i].strip() == "{":
                    head = i - 1
                    while head > 0 and not lines[head].strip():
                        head -= 1
                if i >= b and re.search(r"\b(if|else|while|for|switch|do)\b",
                                        lines[head] + " " + lines[i]):
                    errors.append(f"line {c + 1}: tegra_i2c_cam_boot_hook() is under the "
                                  f"conditional opened at line {i + 1}; call it "
                                  "unconditionally (the hook decides)")
                    break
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
