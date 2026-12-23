#!/usr/bin/env python3
"""check-emc-rate-path.py - who may set the Jetson memory clock, and how.

No MRQ_CLK set_rate (#1161): on Tegra234 the EMC rate belongs to BPMP's
bandwidth manager. A rate set with MRQ_CLK (bpmp_clk_set_rate) is put back
to the bandwidth manager's choice at its next recompute, which after a
UEFI-direct boot happens within about 250 ms and again whenever any client
sends MRQ_BWMGR_INT.

One owner (#39): the clock governor lowers the EMC while nothing runs. BPMP
takes the highest floor of all clients, so a floor asked for elsewhere would
keep it up. bpmp_emc_floor_khz() is called by emc_hold.c only, and
emc_hold_set_target() by the governor's Jetson backend only.

Given the kernel directory it also checks what QEMU can't run: main.c starts
the governor after boot's last EMC check and the fan task, and the fan task
replaces a killed governor.

Usage: check-emc-rate-path.py [file or directory ...]   (default: kernel/)
Exits 1 and names each call that breaks a rule.
"""
import os
import re
import sys

# The EMC clock id under the names the tree uses, or the bare number.
EMC_IDS = r"(?:TEGRA234_CLK_EMC|T234_CLK_EMC|31[uU]?)"
CALL = re.compile(r"\bbpmp_clk_set_rate\s*\(\s*" + EMC_IDS + r"\s*,")
COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)

# Function -> the files that may name it.
OWNERS = {
    "bpmp_emc_floor_khz": {"emc_hold.c", "bpmp.c", "bpmp.h"},
    "emc_hold_set_target": {"cpu_boost_tegra.c", "emc_hold.c", "emc_hold.h"},
}

# File under the kernel directory -> calls that must appear in this order.
WIRING = {
    "src/main.c": ["emc_hold_boot_end", "tegra_fan_start", "cpu_boost_tegra_config",
                   "cpu_boost_start"],
    "drivers/tegra_fan.c": ["for (;;)", "emc_hold_runtime_check", "cpu_boost_keepalive",
                            "task_sleep_ms"],
}


def strip_comments(text):
    # Keep newlines so line numbers still match.
    return COMMENT.sub(lambda m: "\n" * m.group(0).count("\n"), text)


def sources(paths):
    for path in paths:
        if os.path.isdir(path):
            for root, _dirs, files in os.walk(path):
                for name in sorted(files):
                    if name.endswith((".c", ".h")):
                        yield os.path.join(root, name)
        else:
            yield path


def check_wiring(kernel):
    bad = []
    for name, calls in WIRING.items():
        path = os.path.join(kernel, name)
        with open(path, encoding="utf-8", errors="replace") as f:
            text = strip_comments(f.read())
        at = 0
        for call in calls:
            found = text.find(call, at)
            if found < 0:
                bad.append(f"{path}: no {call} after the one before it in: {', '.join(calls)}")
                break
            at = found + len(call)
    return bad


def main(argv):
    paths = argv[1:] or ["kernel"]
    bad = []
    owned = []
    wiring = []
    for path in paths:
        if os.path.isfile(os.path.join(path, "src/main.c")):
            wiring += check_wiring(path)
    for path in sources(paths):
        with open(path, encoding="utf-8", errors="replace") as f:
            text = strip_comments(f.read())
        for m in CALL.finditer(text):
            line = text.count("\n", 0, m.start()) + 1
            bad.append(f"{path}:{line}")
        for func, files in OWNERS.items():
            if os.path.basename(path) in files:
                continue
            for m in re.finditer(r"\b" + func + r"\b", text):
                line = text.count("\n", 0, m.start()) + 1
                owned.append(f"{path}:{line}: {func}()")
    for where in bad:
        print(f"check-emc-rate-path: {where}: EMC rate set through MRQ_CLK; "
              "BPMP's bandwidth manager discards it (#1161). The clock governor "
              "sets it (cpu_boost.h).")
    for where in owned:
        print(f"check-emc-rate-path: {where}: the EMC floor belongs to the clock "
              "governor (#39); ask it with cpu_boost_begin_for() or cpu_boost_set_mode().")
    for what in wiring:
        print(f"check-emc-rate-path: {what} (#39)")
    return 1 if bad or owned or wiring else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
