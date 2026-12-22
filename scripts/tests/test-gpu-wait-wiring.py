#!/usr/bin/env python3
"""The GPU completion wait sleeps instead of spinning (#1543).

jb_relax() in kernel/gpu/slm_prog.c is Jetson-only code no QEMU kernel
compiles, so this reads the source: it must yield, then call event_wait(),
and must not busy-wait. The check is also run on the old body, which it has
to reject.
"""

import re
import sys
from pathlib import Path

SRC = Path(__file__).resolve().parents[2] / "kernel/gpu/slm_prog.c"

OLD = """static void jb_relax(void)
{
    yield();
    timer_busy_wait_us(20u);
}
"""


def problem(text):
    m = re.search(r"^static void jb_relax\(void\)\n\{\n(.*?)^\}", text, re.S | re.M)
    if not m:
        return "jb_relax() not found"
    body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)
    if "busy_wait" in body:
        return "jb_relax() busy-waits"
    if not re.search(r"\byield\(\);.*\bevent_wait\(", body, re.S):
        return "jb_relax() does not yield and then call event_wait()"
    return None


def main():
    if problem(OLD) is None:
        print("FAIL self-test: the spinning jb_relax() was accepted")
        return 1
    p = problem(SRC.read_text())
    if p:
        print(f"FAIL {p}")
        return 1
    print("test-gpu-wait-wiring: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
