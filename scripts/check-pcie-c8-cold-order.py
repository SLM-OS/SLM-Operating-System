#!/usr/bin/env python3
"""check-pcie-c8-cold-order.py - PCIe C8 cold bring-up order (#25).

On a UEFI-direct boot of the Jetson Orin Nano, firmware leaves PCIe C8
(the RTL8168 RJ45) torn down: REFCLK overridden off, resets asserted,
clock gated, the power domain off. SLM-OS brings it back from cold.
This script checks the source order of that bring-up:

  1. vpcie3v3 (VDD_3V3_PCIE, GPIO PAA.05) is enabled before PERST# is
     deasserted (PCIe CEM: power stable before PERST# release).
  2. REFCLK is un-overridden (APPL_PINMUX CLK_OUTPUT_IN_OVERRIDE_EN
     cleared) before PERST# is deasserted (REFCLK stable before
     PERST# release).
  3. The block is powered (BPMP power domain / clock / reset) before the
     first C8 MMIO access, and every function in GUARDED tests the power
     predicate before its first C8 MMIO access. An MMIO access to an
     unpowered block raises "Unhandled Exception in EL3" (#1235).
  4. main.c calls the boot hook exactly once, after `<var> = bpmp_init()`,
     unconditionally, with <var> unchanged; the hook (cold file) passes
     boot_source_is_uefi() to the decision function, which starts the
     cold run only on a UEFI-direct boot with BPMP up; main.c calls no
     cold entry point directly.

The order is textual: the cold-run entry function is flattened by
inlining, in call order, every function defined in the cold file (and
any --source file) that it calls (helpers, transitively; ops-table calls
such as `ops->pg_set(true)` or `o->wr32(` are matched by the event
patterns themselves). Branches are not modelled, so keep the
sequence straight-line, with failures returning early.

Until the cold file and the hook exist the check reports "pending" and
passes (the self-tests still run); --strict turns that into a failure.

Usage: check-pcie-c8-cold-order.py [--main F] [--cold F] [--source F]...
                                   [--strict]
Exits 1 with a reason when a rule is broken.
"""
import os
import re
import sys

# ---------------------------------------------------------------------------
# Configuration: the names the C1 cold bring-up code must use. Change them
# here (and in scripts/tests/test-check-pcie-c8-cold-order.sh) if the code
# settles on different names.
# ---------------------------------------------------------------------------
CONFIG = {
    "main": "kernel/src/main.c",
    "cold": "kernel/drivers/pcie/pcie_tegra234_c8_cold.c",
    # Other files whose function definitions are inlined into the trace.
    # The sequence and all its helpers live in the cold file;
    # pcie_tegra194.c holds only the real ops, which must not be inlined.
    "sources": [],
    # main.c: `rc = tegra_pcie_c8_boot_hook(<bpmp_init result>);`
    "hook": "tegra_pcie_c8_boot_hook",
    # cold file: decision table, (ops, bpmp_rc, uefi_boot) -> cold run
    "hook_ops": "tegra_pcie_c8_boot_hook_ops",
    # cold file: the bring-up sequence itself, parametrised by an ops table
    "entry": "tegra_pcie_c8_cold_run_ops",
    # cold file: thin wrappers over `entry` with the real ops. Neither
    # main.c, the hook nor hook_ops may call them (hook_ops calls `entry`).
    "entry_wrappers": ["tegra_pcie_c8_cold_run"],
    # Functions that must test the power predicate before any C8 MMIO.
    "guarded": ["tegra_pcie_c8_cold_run_ops"],
    "events": {
        "power_on": [
            r"\bbpmp_pg_set_state\s*\([^;]*,\s*true\s*\)",
            r"\bbpmp_clk_enable\s*\(",
            r"->\s*power_on\s*\(",
            r"->\s*pg_set\s*\(\s*true\s*\)",
            r"->\s*clk_set\s*\(\s*true\s*\)",
        ],
        "power_predicate": [
            r"\btegra_pcie_c8_is_powered\s*\(",
            r"->\s*is_powered\s*\(",
        ],
        "vpcie3v3_enable": [
            r"\btegra_pcie_c8_vpcie3v3_enable\s*\(",
            r"->\s*vpcie3v3_enable\s*\(",
        ],
        "refclk_unoverride": [
            r"&=\s*~\s*\(?\s*APPL_PINMUX_CLK_OUTPUT_IN_OVERRIDE_EN\b",
            r"->\s*refclk_unoverride\s*\(",
        ],
        "perst_deassert": [
            r"\|=\s*\(?\s*APPL_PINMUX_PEX_RST\b",
            r"->\s*perst_deassert\s*\(",
        ],
        "mmio": [
            r"(?<![\w>.])(appl|dbi|atu_ob|mmio)_(read|write)\w*\s*\(",
            r"->\s*(appl|dbi)_(read|write)\w*\s*\(",
            r"->\s*(rd|wr)(8|16|32)\s*\(",
            r"\bvolatile\b",
        ],
    },
    # (first, then): the first `first` must precede the first `then`.
    "order": [
        ("vpcie3v3_enable", "perst_deassert"),
        ("refclk_unoverride", "perst_deassert"),
        ("power_on", "mmio"),
    ],
    # Events the cold run must contain at all.
    "require": ["power_on", "vpcie3v3_enable", "refclk_unoverride", "perst_deassert"],
    "uefi_predicate": r"\bboot_source_is_uefi\s*\(\s*\)",
}

TAG = "check-pcie-c8-cold-order"
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)
DEF_RX = r"^[A-Za-z_][\w\s\*]*\b{}\s*\("


def strip_comments(text):
    return COMMENT.sub(lambda m: "\n" * m.group(0).count("\n"), text)


def read_lines(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return strip_comments(f.read()).split("\n")


def function_body(lines, name):
    """(line index, text) pairs of the body of `name` (from its `{`), or None.
    Prototypes (a declaration that reaches `;` before any `{`) are skipped."""
    rx = re.compile(DEF_RX.format(re.escape(name)))
    for i, line in enumerate(lines):
        if not rx.search(line) or line.rstrip().endswith(";"):
            continue
        depth, started, body = 0, False, []
        for j in range(i, len(lines)):
            text = lines[j]
            if not started:
                k = text.find("{")
                if k < 0:
                    if text.rstrip().endswith(";"):
                        break
                    continue
                text = text[k:]
                started = True
            body.append((j, text))
            depth += text.count("{") - text.count("}")
            if depth <= 0:
                return body
        if started:
            return body
    return None


def defined_functions(lines):
    names = set()
    rx = re.compile(r"^[A-Za-z_][\w\s\*]*?\b(\w+)\s*\(")
    for i, line in enumerate(lines):
        m = rx.match(line)
        if m and not line.rstrip().endswith(";") and m.group(1) not in (
                "if", "while", "for", "switch", "return", "sizeof"):
            names.add(m.group(1))
    return names


class Trace:
    """Flattened event sequence of one function, callees inlined."""

    def __init__(self, files, events):
        self.files = files          # {path: lines}
        self.events = {k: [re.compile(p) for p in v] for k, v in events.items()}
        self.defs = {}
        for path, lines in files.items():
            for name in defined_functions(lines):
                self.defs.setdefault(name, path)
        self.seq = []               # (event, path, line index, text)

    def build(self, name, stack=()):
        path = self.defs.get(name)
        if path is None or name in stack or len(stack) > 16:
            return
        body = function_body(self.files[path], name)
        if body is None:
            return
        call_rx = re.compile(r"(?<![\w>.])(\w+)\s*\(")
        for j, text in body:
            hits = []
            for ev, rxs in self.events.items():
                for rx in rxs:
                    for m in rx.finditer(text):
                        hits.append((m.start(), ev))
            calls = [(m.start(), m.group(1)) for m in call_rx.finditer(text)
                     if m.group(1) in self.defs and m.group(1) != name]
            for pos, kind, val in sorted([(p, 0, e) for p, e in hits] +
                                         [(p, 1, c) for p, c in calls]):
                if kind == 0:
                    self.seq.append((val, path, j, text.strip()))
                else:
                    self.build(val, stack + (name,))

    def first(self, ev):
        for k, (e, path, j, text) in enumerate(self.seq):
            if e == ev:
                return k
        return None


def check_cold(cfg, files):
    errors = []
    cold = cfg["cold"]
    t = Trace(files, cfg["events"])
    if cfg["entry"] not in t.defs:
        return [f"{cfg['entry']} not found"]
    t.build(cfg["entry"])
    where = lambda k: f"{t.seq[k][1]}:{t.seq[k][2] + 1} `{t.seq[k][3]}`"
    for ev in cfg["require"]:
        if t.first(ev) is None:
            errors.append(f"{cfg['entry']}: no {ev} step found "
                          f"(patterns: {', '.join(cfg['events'][ev])})")
    for a, b in cfg["order"]:
        ka, kb = t.first(a), t.first(b)
        if kb is not None and (ka is None or ka > kb):
            got = f"; first {a} at {where(ka)}" if ka is not None else ""
            errors.append(f"{cfg['entry']}: {b} at {where(kb)} comes before any {a}{got}")
    for fn in cfg["guarded"]:
        g = Trace(files, cfg["events"])
        if fn not in g.defs:
            errors.append(f"guarded function {fn} not found")
            continue
        g.build(fn)
        km, kp = g.first("mmio"), g.first("power_predicate")
        if km is not None and (kp is None or kp > km):
            errors.append(f"{fn}: C8 MMIO at {g.seq[km][1]}:{g.seq[km][2] + 1} "
                          f"`{g.seq[km][3]}` before the power predicate "
                          f"({', '.join(cfg['events']['power_predicate'])}); an unpowered "
                          "block raises an EL3 SError")
    errors.extend(check_hook_side(cfg, files[cold]))
    return errors


def check_hook_side(cfg, lines):
    """The hook passes boot_source_is_uefi() to hook_ops; hook_ops tests
    the UEFI flag and bpmp_rc before its only cold-run call."""
    errors = []
    hook, ops, entry = cfg["hook"], cfg["hook_ops"], cfg["entry"]
    wrappers = cfg.get("entry_wrappers", [])

    def calls_of(name, text):
        return re.search(r"(?<![\w>.])" + re.escape(name) + r"\s*\(", text)

    body = function_body(lines, hook)
    if body is None:
        errors.append(f"{hook} not defined in {cfg['cold']}")
    else:
        text = " ".join(t for _, t in body)
        if not re.search(r"\b" + re.escape(ops) + r"\s*\(", text):
            errors.append(f"{hook} does not call {ops}")
        if not re.search(cfg["uefi_predicate"], text):
            errors.append(f"{hook} does not pass boot_source_is_uefi() to {ops}")
        for name in [entry] + wrappers:
            if calls_of(name, text):
                errors.append(f"{hook} calls {name} directly; go through {ops}")
    body = function_body(lines, ops)
    if body is None:
        errors.append(f"{ops} not defined in {cfg['cold']}")
        return errors
    text = " ".join(t for _, t in body)
    for name in wrappers:
        if calls_of(name, text):
            errors.append(f"{ops} calls the wrapper {name}; call {entry} with its "
                          "ops table so the decision table runs on the mock ops")
    calls = [k for k, (_, t) in enumerate(body)
             if re.search(r"(?<![\w>.])" + re.escape(entry) + r"\s*\(", t)]
    if len(calls) != 1:
        errors.append(f"{ops} calls {entry} {len(calls)} times, expected once")
        return errors
    before = " ".join(t for _, t in body[:calls[0] + 1])
    if not re.search(r"\buefi_boot\b", before):
        errors.append(f"{ops} starts {entry} without testing uefi_boot first "
                      "(cold bring-up is UEFI-direct only)")
    if not re.search(r"\bbpmp_rc\b", before):
        errors.append(f"{ops} starts {entry} without testing bpmp_rc first "
                      "(cold bring-up needs BPMP)")
    return errors


def check_main(cfg, lines):
    """Placement of the hook call in main.c (same rules as #1235's cam hook)."""
    hook = cfg["hook"]
    errors = []

    def find(pattern, start=0):
        rx = re.compile(pattern)
        return [i for i in range(start, len(lines)) if rx.search(lines[i])]

    bpmp = find(r"\b(\w+)\s*=\s*bpmp_init\s*\(\s*\)")
    hooks = find(r"\b" + re.escape(hook) + r"\s*\(")
    cold_names = [cfg["entry"], cfg["hook_ops"]] + list(cfg.get("entry_wrappers", []))
    for i in find(r"\b(" + "|".join(re.escape(n) for n in cold_names) + r")\s*\("):
        errors.append(f"line {i + 1}: main.c calls a cold entry point directly; call "
                      f"{hook}(<bpmp_init result>) after bpmp_init instead")
    if not bpmp:
        errors.append("no `<var> = bpmp_init()` found")
    if len(hooks) != 1:
        errors.append(f"expected one {hook}() call, found {len(hooks)}")
    if errors:
        return errors
    b, c = bpmp[0], hooks[0]
    var = re.search(r"\b(\w+)\s*=\s*bpmp_init", lines[b]).group(1)
    if c < b:
        return [f"line {c + 1}: {hook}() runs before bpmp_init() (line {b + 1})"]
    v, h = re.escape(var), re.escape(hook)
    if not (re.match(r"^\s*(?:(?:const|unsigned|signed|int|long|short|int\d+_t)\s+)*"
                     r"\w+\s*=\s*" + h + r"\(\s*" + v + r"\s*\)\s*;\s*$", lines[c])
            or re.match(r"^\s*\(void\)\s*" + h + r"\(\s*" + v + r"\s*\)\s*;\s*$", lines[c])):
        errors.append(f"line {c + 1}: the hook call must be a statement of its own, "
                      f"`x = {hook}({var});` or `(void){hook}({var});`")
    prefix = []
    for i in range(c - 1, b, -1):
        if lines[i].lstrip().startswith("#"):
            continue
        text = lines[i]
        cut = max(text.rfind(";"), text.rfind("{"), text.rfind("}"))
        if cut >= 0:
            prefix.append(text[cut + 1:])
            break
        prefix.append(text)
    stmt = " ".join(reversed(prefix)).strip()
    if re.match(r"(if|while|for|else|do)\b", stmt):
        errors.append(f"line {c + 1}: the hook call is the body of a braceless `{stmt}`; "
                      "call it unconditionally (the hook decides)")
    assign = re.compile(r"(?<![\w.>])" + v
                        + r"\s*(=(?!=)|\+=|-=|\*=|/=|%=|&=|\|=|\^=|<<=|>>=|\+\+|--)"
                        + r"|(\+\+|--)\s*" + v + r"\b|(?<!&)&(?!&)\s*" + v + r"\b")
    for i in range(b + 1, c):
        if assign.search(lines[i]):
            errors.append(f"line {i + 1}: `{var}` is changed between bpmp_init() and the "
                          "hook; pass bpmp_init()'s result unchanged")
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
        head = i
        if lines[i].strip() == "{":
            head = i - 1
            while head > 0 and not lines[head].strip():
                head -= 1
        if i >= b and re.search(r"\b(if|else|while|for|switch|do)\b",
                                lines[head] + " " + lines[i]):
            errors.append(f"line {c + 1}: {hook}() is under the conditional opened at "
                          f"line {i + 1}; call it unconditionally (the hook decides)")
            break
    return errors


def main(argv):
    cfg = dict(CONFIG)
    args = argv[1:]
    strict = "--strict" in args
    args = [a for a in args if a != "--strict"]
    sources = None
    k = 0
    while k < len(args):
        flag = args[k]
        if flag in ("--main", "--cold") and k + 1 < len(args):
            cfg[flag[2:]] = args[k + 1]
        elif flag == "--source" and k + 1 < len(args):
            sources = (sources or []) + [args[k + 1]]
        else:
            print(f"{TAG}: unknown argument {flag}")
            return 2
        k += 2
    if sources is not None:
        cfg["sources"] = sources

    main_lines = read_lines(cfg["main"])
    hook_in_main = any(re.search(r"\b" + re.escape(cfg["hook"]) + r"\s*\(", ln)
                       for ln in main_lines)
    cold_exists = os.path.exists(cfg["cold"])
    if not cold_exists and not hook_in_main:
        msg = (f"{TAG}: pending: {cfg['cold']} and the {cfg['hook']}() call in "
               f"{cfg['main']} do not exist yet (#25 C1)")
        print(msg)
        return 1 if strict else 0

    errors = []
    if not cold_exists:
        errors.append(f"{cfg['cold']}: missing, but {cfg['main']} calls {cfg['hook']}()")
    else:
        files = {cfg["cold"]: read_lines(cfg["cold"])}
        for s in cfg["sources"]:
            if os.path.exists(s):
                files[s] = read_lines(s)
        errors.extend(f"{cfg['cold']}: {e}" for e in check_cold(cfg, files))
    errors.extend(f"{cfg['main']}: {e}" for e in check_main(cfg, main_lines))
    for e in errors:
        print(f"{TAG}: {e} (#25)")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
