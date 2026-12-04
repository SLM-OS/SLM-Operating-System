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
  prefix       every statement a Jetson build runs in kernel_main before
               the call is on an allowlist: the entry counter stamp
               (slmos_ts_kernel_entry = slmos_read_counter()), inline asm
               made only of clrex/sevl/wfe/dsb sy, the watchdog unlock
               and disable writes through wdt_unlock/wdt_cmd, and
               uart_init(). Preprocessor conditionals are evaluated for a
               Jetson build (PLATFORM_JETSON_ORIN_NANO defined, the other
               PLATFORM_* undefined, #defines seen earlier in the file);
               a condition the script cannot decide counts as taken on
               both branches, so code under it must be allowlisted too.
  refusal      jetson_refuse_unsupported_entry() opens with
               `if (boot_entry_supported(slmos_boot_source)) return;`
               as its first statement (nothing may run or return ahead
               of the decision), prints the
               "unsupported entry: Jetson boots UEFI-direct only" line,
               and ends in the halt: `msr daifset, #0xf` in inline asm,
               then an endless for (;;) / while (1) loop around one
               inline-asm wfe, as the function's last statements; it
               has no return but the decision's and no goto, and
               calls nothing but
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


# Statements allowed before the refusal in a Jetson build. Matched against
# the statement with whitespace removed next to punctuation.
PREFIX_ALLOW = (
    re.compile(r"^slmos_ts_kernel_entry=slmos_read_counter\(\)$"),
    re.compile(r"^volatile uint32_t\*wdt_unlock=\(volatile uint32_t\*\)"
               r"\(WDT_BASE\+WDT_UNLOCK\)$"),
    re.compile(r"^volatile uint32_t\*wdt_cmd=\(volatile uint32_t\*\)"
               r"\(WDT_BASE\+WDT_CMD\)$"),
    re.compile(r"^\*wdt_unlock=WDT_UNLOCK_PATTERN$"),
    re.compile(r"^\*wdt_cmd=WDT_CMD_DISABLE$"),
    re.compile(r"^uart_init\(\)$"),
)
ASM_STMT = re.compile(r'^(?:__asm__|asm)(?: (?:volatile|__volatile__))?'
                      r'\(((?:"(?:\\.|[^"\\])*")+):::"memory"\)$')
ASM_ALLOWED_INSNS = {"clrex", "sevl", "wfe", "dsb sy"}
PLATFORM_DEFINED = "PLATFORM_JETSON_ORIN_NANO"

# The refusal body, squeezed: the decision must be its first statement and
# the halt its last two.
_ASM = r'(?:__asm__|asm)(?: (?:volatile|__volatile__))?'
_WFE = _ASM + r'\("wfe"(?::::"memory")?\);'
REFUSE_FIRST = re.compile(
    r"^if\(boot_entry_supported\(slmos_boot_source\)\)(?:\{return;\}|return;)")
REFUSE_HALT = re.compile(
    _ASM + r'\("msr daifset, ?#0xf(?:\\n|\\t|;|\s|isb)*"(?::::"memory")?\);'
    r"(?:for\(;;\)|while\(1\))(?:\{" + _WFE + r"\}|" + _WFE + r")$")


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


def pp_eval(expr, defines):
    """True/False for a Jetson build, or None when it cannot be decided."""
    unknown = []

    def defined(m):
        name = m.group(1) or m.group(2)
        if name == PLATFORM_DEFINED or name in defines:
            return " 1 "
        if name.startswith("PLATFORM_"):
            return " 0 "
        unknown.append(name)
        return " 0 "

    e = re.sub(r"\bdefined\s*\(\s*(\w+)\s*\)|\bdefined\s+(\w+)",
               defined, expr)

    def ident(m):
        name = m.group(0)
        if name in defines and re.fullmatch(r"\d+", defines[name]):
            return defines[name]
        if re.fullmatch(r"\d+[uUlL]*", name):
            return name.rstrip("uUlL")
        unknown.append(name)
        return "0"

    e = re.sub(r"\b\w+\b", ident, e)
    if unknown:
        return None
    e = e.replace("&&", " and ").replace("||", " or ")
    e = re.sub(r"!(?!=)", " not ", e)
    try:
        return bool(eval(e, {"__builtins__": {}}, {}))
    except Exception:
        return None


def active_lines(lines):
    """Per line: True if a Jetson build compiles it (undecided counts as yes)."""
    defines = {}
    stack = []  # [parent_active, taken, active, unknown]
    out = []
    for line in lines:
        t = line.strip()
        cur = stack[-1][2] if stack else True
        m = re.match(r"#\s*(if|ifdef|ifndef|elif|else|endif|define|undef)\b\s*(.*)$", t)
        if not m:
            out.append(cur)
            continue
        out.append(False)
        kind, rest = m.group(1), m.group(2).strip()
        if kind in ("if", "ifdef", "ifndef"):
            if kind == "ifdef":
                rest = f"defined({rest})"
            elif kind == "ifndef":
                rest = f"!defined({rest})"
            v = pp_eval(rest, defines)
            if v is None:
                stack.append([cur, False, cur, True])
            else:
                stack.append([cur, v, cur and v, False])
        elif kind == "elif" and stack:
            top = stack[-1]
            if top[3]:
                top[2] = top[0]
            elif top[1]:
                top[2] = False
            else:
                v = pp_eval(rest, defines)
                if v is None:
                    top[2], top[3] = top[0], True
                else:
                    top[1], top[2] = v, top[0] and v
        elif kind == "else" and stack:
            top = stack[-1]
            top[2] = top[0] if top[3] else (top[0] and not top[1])
        elif kind == "endif" and stack:
            stack.pop()
        elif kind == "define" and cur:
            dm = re.match(r"(\w+)(?:\s+(.*))?$", rest)
            if dm and "(" not in dm.group(1):
                defines[dm.group(1)] = (dm.group(2) or "1").strip()
        elif kind == "undef" and cur:
            defines.pop(rest.split()[0] if rest else "", None)
    return out


def squeeze(stmt):
    """Collapse whitespace, then drop it next to punctuation outside strings."""
    parts = re.split(r'("(?:\\.|[^"\\])*")', stmt)
    for i in range(0, len(parts), 2):
        if 0 < i < len(parts) - 1 and not parts[i].strip():
            parts[i] = ""  # adjacent string literals
            continue
        x = re.sub(r"\s+", " ", parts[i])
        x = re.sub(r"\s*([^\w\s])\s*", r"\1", x)
        parts[i] = x
    return "".join(parts).strip()


def statements(text):
    """Split code on `;`, `{` and `}` outside parentheses and strings."""
    out, cur, depth, i = [], [], 0, 0
    while i < len(text):
        c = text[i]
        if c == '"':
            m = STRING.match(text, i)
            if m:
                cur.append(m.group(0))
                i = m.end()
                continue
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
        if depth == 0 and c in ";{}":
            stmt = "".join(cur).strip()
            if stmt:
                out.append(stmt)
            cur = []
        else:
            cur.append(c)
        i += 1
    stmt = "".join(cur).strip()
    if stmt:
        out.append(stmt)
    return out


def prefix_allowed(stmt):
    sq = squeeze(stmt)
    if any(rx.match(sq) for rx in PREFIX_ALLOW):
        return True
    m = ASM_STMT.match(sq)
    if not m:
        return False
    body = "".join(x[1:-1] for x in re.findall(r'"(?:\\.|[^"\\])*"', m.group(1)))
    insns = [re.sub(r"\s+", " ", x).strip()
             for x in re.split(r"\\n|\\t|;", body)]
    insns = [x for x in insns if x]
    return bool(insns) and all(x in ASM_ALLOWED_INSNS for x in insns)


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
        active = active_lines(lines)
        start = km[0][0]
        first = lines[start]
        open_at = first.index("{") if "{" in first else -1
        prefix = []
        for i in range(start, r):
            if not active[i]:
                continue
            line = lines[i]
            if i == start:
                line = line[open_at + 1:] if open_at >= 0 else ""
            prefix.append(line)
        for stmt in statements("\n".join(prefix)):
            if not prefix_allowed(stmt):
                errors.append(f"statement before {REFUSE}() is not on the allowlist: "
                              f"`{squeeze(stmt)}`; before the refusal kernel_main may only "
                              "stamp the entry counter, run clrex/sevl/wfe/dsb sy, "
                              "disable the watchdog and call uart_init()")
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

    for r, line in enumerate(lines):
        if re.match(r"\s*#\s*define\s+boot_entry_supported\b", line):
            errors.append(f"line {r + 1}: main.c must not #define boot_entry_supported "
                          "(it would replace the boot_source.h predicate)")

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
        inner = squeeze(text[text.find("{") + 1:text.rfind("}")])
        if not REFUSE_FIRST.match(inner):
            errors.append(f"{REFUSE}'s first statement is not "
                          "`if (boot_entry_supported(slmos_boot_source)) return;`; "
                          "nothing may run or return ahead of the decision")
        if not REFUSE_HALT.search(inner):
            errors.append(f"{REFUSE} does not end in the halt (`msr daifset, #0xf`, "
                          "then for (;;) / while (1) around one wfe)")
        code = STRING.sub('""', text)
        # Exactly one way out: the `return` of the decision. A second
        # return or a goto anywhere in the body skips the halt.
        n_ret = len(re.findall(r"\breturn\b", code))
        if n_ret != 1:
            errors.append(f"{REFUSE} has {n_ret} return statements; only the "
                          "decision's return is allowed (anything else skips the halt)")
        if re.search(r"\bgoto\b", code):
            errors.append(f"{REFUSE} uses goto; only the decision may leave the function")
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
