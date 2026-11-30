#!/usr/bin/env python3
"""check-c8-guard.py - PCIe C8 / RJ45 power-guard wiring (#25).

Any access to the Tegra234 PCIe C8 windows (APPL 0x140a0000, CFG/ATU/DBI
0x2a000000-0x2a0bffff, P2U 0x03f40000/0x03f50000, RTL8168 BARs
0x35_2800_xxxx) while C8 is unpowered raises "Unhandled Exception in EL3"
and stops the board. pcie_c8_guard.h holds the guard; QEMU tests
(test_c8_guard.c) run its decision table. This script checks the wiring
around it:

  shell     cmd_rtldiag calls pcie_c8_mmio_guard() before any rtl8169_*
            call; cmd_pcietrain calls pcie_c8_bringup_guard() before
            bpmp_init() and any pcie_tegra_* call, and pcie_c8_mmio_guard()
            before pcie_tegra_read_snapshot / _start_link / _probe_endpoint.
  rtl       rtl8169_refresh_rc_state calls pcie_c8_mmio_check() before any
            appl_read32 / dbi_read32.
  main      rtl8169_register() is called exactly once, as the body of
            `if (pcie_c8_nic_boot_hook(...) == PCIE_C8_OK)`.
  tree      no other kernel source names a C8 window (the TEGRA_PCIE_C8_*
            / RTL8169_BAR* / TEGRA_P2U_C8_* macros or the raw addresses)
            outside the allow-list below; comments are ignored.

Usage: check-c8-guard.py [--root DIR] [--shell F] [--rtl F] [--main F]
Exits 1 with a reason when a rule is broken.
"""
import os
import re
import sys

COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)

# Files allowed to name C8 windows: the mapping, the definitions, and the
# two drivers whose accessors sit behind the guard.
ALLOW = {
    "kernel/include/platform.h",
    "kernel/mm/vmm.c",
    "kernel/drivers/pcie/pcie_tegra194.c",
    "kernel/drivers/pcie/pcie_tegra194.h",
    "kernel/drivers/pcie/pcie_tegra234_c8_cold.c",
    "kernel/tests/test_pcie_tegra_cold.c",
    "kernel/drivers/eth_rtl8169.c",
}

WINDOW = re.compile(
    r"\b(TEGRA_PCIE_C8_(APPL|CFG|ATU|DBI)_BASE|RTL8169_BAR\w*|TEGRA_P2U_C8\w*"
    r"|0x0*140[aA]0000[uUlL]*\b|0x2[aA]0[0-9a-bA-B]0000[uUlL]*\b|0x0*3[fF][45]0000[uUlL]*\b"
    r"|0x0*352800[0-9a-fA-F]{4}[uUlL]*\b)")


def strip_comments(text):
    return COMMENT.sub(lambda m: "\n" * m.group(0).count("\n"), text)


def function_body(text, name):
    """Text of the body of function `name` (comments stripped), or None."""
    m = re.search(r"^[A-Za-z_][\w \t\*]*\b" + re.escape(name) + r"\s*\([^;{]*\)\s*\{",
                  text, re.M)
    if not m:
        return None
    depth, i = 0, m.end() - 1
    while i < len(text):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[m.end():i]
        i += 1
    return None


def first(body, pattern):
    m = re.search(pattern, body)
    return m.start() if m else None


errors = []


def need_before(where, body, guard, targets):
    g = first(body, re.escape(guard) + r"\s*\(")
    for t in targets:
        pos = first(body, t)
        if pos is None:
            continue
        if g is None or g > pos:
            errors.append(f"{where}: {t.replace(chr(92), '')} reached before {guard}()")


def check_shell(path):
    text = strip_comments(open(path).read())
    body = function_body(text, "cmd_rtldiag")
    if body is None:
        errors.append(f"{path}: cmd_rtldiag not found")
    else:
        need_before("cmd_rtldiag", body, "pcie_c8_mmio_guard", [r"\brtl8169_\w+\s*\("])
    body = function_body(text, "cmd_pcietrain")
    if body is None:
        errors.append(f"{path}: cmd_pcietrain not found")
        return
    need_before("cmd_pcietrain", body, "pcie_c8_bringup_guard",
                [r"\bbpmp_init\s*\(", r"\bpcie_tegra_\w+\s*\("])
    need_before("cmd_pcietrain", body, "pcie_c8_mmio_guard",
                [r"\bpcie_tegra_read_snapshot\s*\(", r"\bpcie_tegra_start_link\s*\(",
                 r"\bpcie_tegra_probe_endpoint\s*\("])


def check_rtl(path):
    text = strip_comments(open(path).read())
    body = function_body(text, "rtl8169_refresh_rc_state")
    if body is None:
        errors.append(f"{path}: rtl8169_refresh_rc_state not found")
        return
    need_before("rtl8169_refresh_rc_state", body, "pcie_c8_mmio_check",
                [r"\bappl_read32\s*\(", r"\bdbi_read32\s*\("])


def check_main(path):
    text = strip_comments(open(path).read())
    calls = [m.start() for m in re.finditer(r"\brtl8169_register\s*\(", text)]
    if len(calls) != 1:
        errors.append(f"{path}: rtl8169_register() called {len(calls)} times, want 1")
        return
    before = text[:calls[0]].rstrip()
    m = re.search(r"if\s*\(\s*pcie_c8_nic_boot_hook\s*\([^;{}]*\)\s*==\s*PCIE_C8_OK\s*\)\s*\{$",
                  before)
    if not m:
        errors.append(f"{path}: rtl8169_register() is not the body of "
                      "`if (pcie_c8_nic_boot_hook(...) == PCIE_C8_OK) {`")


def check_tree(root):
    for top in ("kernel", "runtime/src"):
        base = os.path.join(root, top)
        for dirpath, dirs, files in os.walk(base):
            dirs[:] = [d for d in dirs if d not in ("lib", "target")]
            for f in files:
                if not f.endswith((".c", ".h", ".S", ".rs")):
                    continue
                full = os.path.join(dirpath, f)
                rel = os.path.relpath(full, root)
                if rel in ALLOW:
                    continue
                text = strip_comments(open(full, errors="replace").read())
                m = WINDOW.search(text)
                if m:
                    line = text[:m.start()].count("\n") + 1
                    errors.append(f"{rel}:{line}: names a PCIe C8 window "
                                  f"({m.group(0)}) outside the guarded drivers")


def main(argv):
    args = {"--root": ".", "--shell": None, "--rtl": None, "--main": None}
    i = 0
    while i < len(argv):
        if argv[i] in args and i + 1 < len(argv):
            args[argv[i]] = argv[i + 1]
            i += 2
        else:
            print(__doc__)
            return 2
    root = args["--root"]
    check_shell(args["--shell"] or os.path.join(root, "kernel/src/shell_sys.c"))
    check_rtl(args["--rtl"] or os.path.join(root, "kernel/drivers/eth_rtl8169.c"))
    check_main(args["--main"] or os.path.join(root, "kernel/src/main.c"))
    check_tree(root)
    if errors:
        for e in errors:
            print("check-c8-guard: " + e)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
