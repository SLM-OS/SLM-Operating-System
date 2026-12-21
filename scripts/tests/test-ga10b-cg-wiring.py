#!/usr/bin/env python3
"""GA10B clock gating is written where the hardware needs it (#1543).

ga10b_cold.c drives real registers and is built for the Jetson only, so
neither QEMU nor the host tests run it. The code it calls is tested by
test-ga10b-cg; this checks the call sites:

  boot      ga10b_cold_run() calls cg_boot() after its step loop, under
            ga10b_cold_cg_due(), before it drops cold_running
  recovery  recover_gr_engine() resets GR and calls ga10b_cg_reload(...,
            GA10B_CG_SCOPE_GR) after the last GR init call, before it
            returns success
  acr       the `nvgpu acr` verb, which resets the GSP falcon, calls
            ga10b_cold_cg_after_gsp_reset() after ga10b_bringup_acr()

Each rule is also run on a copy of the source with the call taken out, and
must fail there.

Usage: test-ga10b-cg-wiring.py   (from the repository root)
"""
import re
import sys

COLD = "kernel/gpu/nvidia/ga10b_cold.c"
SHELL = "kernel/src/shell_sys.c"


def strip_comments(text):
    return re.sub(r"/\*.*?\*/|//[^\n]*", " ", text, flags=re.S)


def body(text, name):
    """The text of `name`'s definition from its opening brace, or ''."""
    m = re.search(r"^[A-Za-z_][\w \*]*\b" + name + r"\([^;{]*\)\s*\{", text, re.M)
    if not m:
        return ""
    depth = 0
    for i in range(m.end() - 1, len(text)):
        depth += {"{": 1, "}": -1}.get(text[i], 0)
        if depth == 0:
            return text[m.end() - 1:i + 1]
    return ""


def in_order(text, patterns):
    """True when each pattern matches after the previous one's last match."""
    pos = 0
    for p in patterns:
        found = list(re.finditer(p, text[pos:]))
        if not found:
            return False
        pos += found[-1].end()
    return True


def boot(cold):
    return in_order(body(cold, "ga10b_cold_run"), [
        r"step_fns\[s\]\(\)", r"cold_done\s*=",
        r"if \(ga10b_cold_cg_due\(rc, last, cold_done, cold_cg\.saved\)\)\s*cg_boot\(\);",
        r"atomic_flag_clear_explicit\(&cold_running"]) and \
        "ga10b_cg_enable(" in body(cold, "cg_boot")


def recovery(cold):
    return in_order(body(cold, "recover_gr_engine"), [
        r"device_enable\(gr_mask, true\)", r"\bstep_gr_init\(\)", r"\bga10b_grctx_init_support\(",
        r"\bga10b_cg_reload\(&cold_gpu_ops, &cold_cg, GA10B_CG_SCOPE_GR\)", r"return 0;"])


def acr(shell):
    return in_order(body(shell, "cmd_nvgpu"), [
        r"\bga10b_bringup_acr\(", r"\bga10b_cold_cg_after_gsp_reset\(\)", r'"fecs"'])


RULES = (
    ("boot", COLD, boot, "cg_boot();"),
    ("recovery", COLD, recovery,
     "ga10b_cg_reload(&cold_gpu_ops, &cold_cg, GA10B_CG_SCOPE_GR)"),
    ("acr", SHELL, acr, "ga10b_cold_cg_after_gsp_reset()"),
)


def main():
    failed = 0
    for name, path, rule, call in RULES:
        with open(path, encoding="utf-8", errors="replace") as f:
            text = strip_comments(f.read())
        if not rule(text):
            print(f"FAIL {name}: {path}: {call} is missing or out of place")
            failed += 1
        elif rule(text.replace(call, "0")):
            print(f"FAIL {name}: the rule passes without {call}")
            failed += 1
    print(f"test-ga10b-cg-wiring: {'FAIL' if failed else 'PASS'} ({len(RULES)} rules)")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
