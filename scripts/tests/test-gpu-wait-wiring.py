#!/usr/bin/env python3
"""The GPU completion wait sleeps instead of spinning (#1543).

jb_relax() in kernel/gpu/slm_prog.c is Jetson-only code no QEMU kernel
compiles, so this reads the source. It must yield first. Where every CPU
idles in WFI (SMP_NOTIFY_SGI, smp.h) it must then call event_wait() and not
busy-wait; on the other builds it must spin, because CPU 0's idle yield()
loop ends every WFE at once. smp.h must be included, or the condition is
silently false. The check is also run on bodies it has to reject.
"""

import re
import sys
from pathlib import Path

SRC = Path(__file__).resolve().parents[2] / "kernel/gpu/slm_prog.c"

INCLUDE = '#include "smp.h"\n'
SLEEP = "    event_wait(20u);\n"
SPIN = "    timer_busy_wait_us(20u);\n"
IF = "#if defined(SMP_NOTIFY_SGI)\n"
ELSE = "#else\n"
END = "#endif\n"


def relax(body, include=INCLUDE):
    return f"{include}static void jb_relax(void)\n{{\n    yield();\n{body}}}\n"


GOOD = relax(IF + SLEEP + ELSE + SPIN + END)
BAD = {
    "the spin on every build": relax(SPIN),
    "the WFE on every build": relax(SLEEP),
    "the branches swapped": relax(IF + SPIN + ELSE + SLEEP + END),
    "another condition": relax("#if defined(SMP_NOTIFY_SEV)\n" + SLEEP + ELSE + SPIN + END),
    "event_wait() lost": relax(IF + ELSE + SPIN + END),
    "event_wait() in a comment": relax(IF + "    /* event_wait(20u); */\n" + ELSE + SPIN + END),
    "a spin beside the WFE": relax(IF + SLEEP + SPIN + ELSE + SPIN + END),
    "a spin outside the condition": relax(IF + SLEEP + ELSE + SPIN + END + SPIN),
    "no pause on the other builds": relax(IF + SLEEP + END),
    "smp.h not included": relax(IF + SLEEP + ELSE + SPIN + END, include=""),
    "no yield()": GOOD.replace("    yield();\n", ""),
}


def problem(text):
    m = re.search(r"^static void jb_relax\(void\)\n\{\n(.*?)^\}", text, re.S | re.M)
    if not m:
        return "jb_relax() not found"
    if not re.search(r'^#include "smp\.h"', text[: m.start()], re.M):
        return "smp.h (SMP_NOTIFY_SGI) is not included before jb_relax()"
    body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)
    b = re.fullmatch(
        r"(.*?)^#if defined\(SMP_NOTIFY_SGI\)\n(.*?)^#else\n(.*?)^#endif\n(.*)",
        body, re.S | re.M)
    if not b:
        return "jb_relax() does not choose its pause by SMP_NOTIFY_SGI"
    before, wfi, other, after = b.groups()
    if "yield();" not in before:
        return "jb_relax() does not yield first"
    if "event_wait(" not in wfi or "busy_wait" in wfi:
        return "jb_relax() does not sleep in event_wait() on the default build"
    if "timer_busy_wait_us(" not in other or "event_wait(" in other:
        return "jb_relax() does not spin on builds without SMP_NOTIFY_SGI"
    if re.search(r"busy_wait|event_wait\(|^#", before + after, re.M):
        return "jb_relax() pauses outside the SMP_NOTIFY_SGI condition"
    return None


def main():
    failed = False
    p = problem(GOOD)
    if p:
        print(f"FAIL self-test: the right jb_relax() was rejected: {p}")
        failed = True
    for name, text in BAD.items():
        if problem(text) is None:
            print(f"FAIL self-test: accepted {name}")
            failed = True
    p = problem(SRC.read_text())
    if p:
        print(f"FAIL {p}")
        failed = True
    if failed:
        return 1
    print("test-gpu-wait-wiring: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
