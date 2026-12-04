#!/usr/bin/env python3
"""check-jetson-entry-order.py - Jetson unsupported-entry refusal placement (#1252).

Jetson boots UEFI-direct only (ADR 0018). kernel_main refuses any other
entry through jetson_refuse_unsupported_entry(), which must run before
any init stage that touches hardware beyond the console. The decision
itself (boot_entry_supported_on) is tested in the QEMU suite; this
script checks only where and how kernel_main calls it:

  kernel_main  jetson_refuse_unsupported_entry() is called exactly once,
               as a statement of its own at the top level of the
               function body (not under any if/else/loop block), inside
               an `#if defined(PLATFORM_JETSON_ORIN_NANO)` block, after
               the one uart_init() call with nothing but comments and
               preprocessor lines between them, and before the one
               dtb_parse() call. None of vmm_init, pmm_init, gic_init,
               bpmp_init, smp_init or timer_init is called before it.
  refusal      jetson_refuse_unsupported_entry() tests
               boot_entry_supported(slmos_boot_source), prints the
               "unsupported entry: Jetson boots UEFI-direct only" line,
               masks DAIF and loops on wfe; it calls nothing but
               boot_entry_supported, print_boot_banner, uart_puts and
               uart_printf (no PSCI, no reset, no other MMIO).

Usage: check-jetson-entry-order.py [main.c]   (default: kernel/src/main.c)
Exits 1 with a reason when a rule is broken.
"""
import re
import sys

COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)
STRING = re.compile(r'"(?:\\.|[^"\\])*"')
REFUSE = "jetson_refuse_unsupported_entry"
EARLY_INIT = ("vmm_init", "pmm_init", "gic_init", "bpmp_init", "smp_init",
              "timer_init")
ALLOWED_CALLS = {"boot_entry_supported", "print_boot_banner", "uart_puts",
                 "uart_printf", "if", "for", "while", "return", "sizeof",
                 "__asm__", "asm", "volatile"}


def strip_comments(text):
    return COMMENT.sub(lambda m: "\n" * m.group(0).count("\n"), text)


def function_body(lines, name):
    """(first line index, [(index, line), ...]) of the body of `name`, or None."""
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


def calls(body, name):
    rx = re.compile(r"(?<![\w.>])" + re.escape(name) + r"\s*\(")
    return [j for j, line in body if rx.search(line)]


def check(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        raw = strip_comments(f.read())
    lines = raw.split("\n")
    errors = []

    km = function_body(lines, "kernel_main")
    if km is None:
        return ["kernel_main not found"]
    uart = calls(km, "uart_init")
    refuse = calls(km, REFUSE)
    dtb = calls(km, "dtb_parse")
    if len(uart) != 1:
        errors.append(f"expected one uart_init() call in kernel_main, found {len(uart)}")
    if len(refuse) != 1:
        errors.append(f"expected one {REFUSE}() call in kernel_main, found {len(refuse)}")
    if len(dtb) != 1:
        errors.append(f"expected one dtb_parse() call in kernel_main, found {len(dtb)}")
    if not errors:
        u, r, d = uart[0], refuse[0], dtb[0]
        if r < u:
            errors.append(f"line {r + 1}: {REFUSE}() runs before uart_init() (line {u + 1}); "
                          "the refusal line would not reach the console")
        if r > d:
            errors.append(f"line {r + 1}: {REFUSE}() runs after dtb_parse() (line {d + 1}); "
                          "it must run before every init stage")
        if u < r:
            for i in range(u + 1, r):
                t = lines[i].strip()
                if t and not t.startswith("#"):
                    errors.append(f"line {i + 1}: code between uart_init() and {REFUSE}(): "
                                  f"`{t}`; the refusal must follow uart_init() directly")
                    break
        for name in EARLY_INIT:
            for j in calls(km, name):
                if j < r:
                    errors.append(f"line {j + 1}: {name}() runs before {REFUSE}() "
                                  f"(line {r + 1})")
        if not re.match(r"^\s*" + REFUSE + r"\s*\(\s*\)\s*;\s*$", lines[r]):
            errors.append(f"line {r + 1}: the call must be a statement of its own, "
                          f"`{REFUSE}();`")
        # Brace depth at the call: 1 = top level of kernel_main.
        start = km[0][0]
        depth = 0
        for i in range(start, r):
            depth += lines[i].count("{") - lines[i].count("}")
        if depth != 1:
            errors.append(f"line {r + 1}: {REFUSE}() is inside a block in kernel_main; "
                          "call it at the top level (it decides by itself)")
        # Not the body of a braceless if/else/loop.
        prev = None
        for i in range(r - 1, start - 1, -1):
            t = lines[i].strip()
            if t and not t.startswith("#"):
                prev = t
                break
        if prev is not None and not prev.endswith((";", "{", "}")):
            errors.append(f"line {r + 1}: {REFUSE}() follows `{prev}` without a statement "
                          "end; call it unconditionally")
        # Innermost open #if must be the Jetson platform test.
        stack = []
        for i in range(0, r):
            t = lines[i].strip()
            if re.match(r"#\s*(if|ifdef|ifndef)\b", t):
                stack.append(t)
            elif re.match(r"#\s*(else|elif)\b", t) and stack:
                stack[-1] = t
            elif re.match(r"#\s*endif\b", t) and stack:
                stack.pop()
        if not stack or not re.match(
                r"#\s*if\s+defined\s*\(\s*PLATFORM_JETSON_ORIN_NANO\s*\)\s*$", stack[-1]):
            errors.append(f"line {r + 1}: {REFUSE}() must be inside "
                          "`#if defined(PLATFORM_JETSON_ORIN_NANO)` (found: "
                          f"{stack[-1] if stack else 'no #if'})")

    body = function_body(lines, REFUSE)
    if body is None:
        errors.append(f"{REFUSE} definition not found")
    else:
        text = "\n".join(line for _, line in body)
        if not re.search(r"\bboot_entry_supported\s*\(\s*slmos_boot_source\s*\)", text):
            errors.append(f"{REFUSE} does not test boot_entry_supported(slmos_boot_source)")
        if "unsupported entry: Jetson boots UEFI-direct only" not in text:
            errors.append(f"{REFUSE} does not print the refusal line")
        if not re.search(r"daifset\s*,\s*#0xf", text):
            errors.append(f"{REFUSE} does not mask DAIF (msr daifset, #0xf)")
        if not re.search(r'"wfe"', text):
            errors.append(f"{REFUSE} does not loop on wfe")
        code = STRING.sub('""', text)
        for m in re.finditer(r"\b([A-Za-z_]\w*)\s*\(", code):
            name = m.group(1)
            if name == REFUSE or name in ALLOWED_CALLS:
                continue
            errors.append(f"{REFUSE} calls {name}(); only boot_entry_supported, "
                          "print_boot_banner, uart_puts and uart_printf are allowed")
        for word in ("smc", "hvc", "psci"):
            if re.search(r"\b" + word + r"\b", text, re.I):
                errors.append(f"{REFUSE} mentions {word}; the refusal makes no PSCI call")
    return errors


def main(argv):
    path = argv[1] if len(argv) > 1 else "kernel/src/main.c"
    errors = check(path)
    for e in errors:
        print(f"check-jetson-entry-order: {path}: {e} (#1252)")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
