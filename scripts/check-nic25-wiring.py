#!/usr/bin/env python3
"""check-nic25-wiring.py - call-site wiring of two #25 fixes.

QEMU tests cover the pure functions behind these fixes; this script
checks the call sites the tests cannot reach, so reverting the wiring
fails `make test`:

  efi    efi_stub_entry re-checks the caches-on prerelocation on the
         final memory map: `prereloc = efi_prereloc_final(prereloc, ...)`
         comes after the efi_exit_boot() call, before the decision is
         published (`slmos_efi_prereloc_decision = prereloc;`) and before
         the `if (prereloc == SLMOS_PRERELOC_DECISION_STUB)` copy.
         (Pure function: test_efi_reloc.c test_prereloc_final_downgrade.)
  paws   lwIP tcp_in.c applies RFC 7323 PAWS: tcp_parseopt() clears
         tcp_paws_drop, then sets it to 1 in the branch guarded by
         slm_tcp_paws_reject(...); tcp_process() tests tcp_paws_drop
         right after tcp_parseopt(pcb), with tcp_ack_now(pcb) and
         `return ERR_OK;`, before the SYN handling.
         (Pure function: test_tcp_paws.c.)

Usage: check-nic25-wiring.py [--efi F] [--tcp F]
Exits 1 with a reason when a rule is broken.
"""
import re
import sys

COMMENT = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)
TAG = "check-nic25-wiring"


def read_lines(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        text = COMMENT.sub(lambda m: "\n" * m.group(0).count("\n"), f.read())
    return text.split("\n")


def function_body(lines, name):
    """(index, text) pairs from the `{` of `name`'s definition, or None."""
    rx = re.compile(r"^(?:[A-Za-z_][\w\s\*]*\b)?" + re.escape(name) + r"\s*\(")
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
                text, started = text[k:], True
            body.append((j, text))
            depth += text.count("{") - text.count("}")
            if depth <= 0:
                return body
        if started:
            return body
    return None


def first(body, pattern, after=-1):
    rx = re.compile(pattern)
    for k, (_, t) in enumerate(body):
        if k > after and rx.search(t):
            return k
    return None


def check_efi(path):
    body = function_body(read_lines(path), "efi_stub_entry")
    if body is None:
        return ["efi_stub_entry not found"]
    ebs = first(body, r"\befi_exit_boot\s*\(")
    if ebs is None:
        return ["efi_stub_entry: no efi_exit_boot() call"]
    fin = first(body, r"\bprereloc\s*=\s*efi_prereloc_final\s*\(\s*prereloc\b", ebs)
    if fin is None:
        return ["efi_stub_entry: no `prereloc = efi_prereloc_final(prereloc, ...)` after "
                "efi_exit_boot(); the caches-on copy must be re-checked on the final map"]
    errors = []
    for what, pat in (("the decision is published",
                       r"\bslmos_efi_prereloc_decision\s*=\s*prereloc\b"),
                      ("the stub copy runs",
                       r"\bif\s*\(\s*prereloc\s*==\s*SLMOS_PRERELOC_DECISION_STUB\s*\)")):
        k = first(body, pat, ebs)
        if k is None:
            errors.append(f"efi_stub_entry: no point where {what} after efi_exit_boot()")
        elif k < fin:
            errors.append(f"line {body[k][0] + 1}: {what} before the efi_prereloc_final "
                          f"re-check (line {body[fin][0] + 1})")
    return errors


def check_paws(path):
    lines = read_lines(path)
    errors = []
    po = function_body(lines, "tcp_parseopt")
    if po is None:
        errors.append("tcp_parseopt not found")
    else:
        clr = first(po, r"\btcp_paws_drop\s*=\s*0\s*;")
        rej = first(po, r"\bslm_tcp_paws_reject\s*\(")
        if clr is None:
            errors.append("tcp_parseopt does not clear tcp_paws_drop")
        if rej is None:
            errors.append("tcp_parseopt does not call slm_tcp_paws_reject()")
        else:
            st = first(po, r"\btcp_paws_drop\s*=\s*1\s*;", rej)
            nxt = first(po, r"\}\s*else\b", rej)
            if st is None or (nxt is not None and nxt < st):
                errors.append("tcp_parseopt: the slm_tcp_paws_reject() branch does not set "
                              "tcp_paws_drop = 1")
            if clr is not None and clr > rej:
                errors.append("tcp_parseopt clears tcp_paws_drop after the PAWS test")
    pr = function_body(lines, "tcp_process")
    if pr is None:
        errors.append("tcp_process not found")
        return errors
    call = first(pr, r"\btcp_parseopt\s*\(\s*pcb\s*\)\s*;")
    if call is None:
        return errors + ["tcp_process does not call tcp_parseopt(pcb)"]
    test = first(pr, r"\bif\s*\(\s*tcp_paws_drop\s*\)", call)
    syn = first(pr, r"\bif\s*\(\s*flags\s*&\s*TCP_SYN\s*\)", call)
    if syn is None:
        return errors + ["tcp_process: no `if (flags & TCP_SYN)` after tcp_parseopt(pcb); "
                         "the anchor this check orders the PAWS drop against is missing"]
    if test is None or syn < test:
        return errors + ["tcp_process: no `if (tcp_paws_drop)` between tcp_parseopt(pcb) "
                         "and the SYN handling"]
    ack = first(pr, r"\btcp_ack_now\s*\(\s*pcb\s*\)", test)
    ret = first(pr, r"\breturn\s+ERR_OK\s*;", test)
    end = first(pr, r"^\s*\}", test)
    if ack is None or ret is None or end is None or ack > end or ret > end:
        errors.append("tcp_process: the tcp_paws_drop branch must tcp_ack_now(pcb) and "
                      "return ERR_OK (RFC 7323 5.3 R1: ACK and drop)")
    return errors


def main(argv):
    efi = "kernel/arch/arm64/efi_stub.c"
    tcp = "kernel/lib/lwip/src/core/tcp_in.c"
    args = argv[1:]
    while args:
        if args[0] == "--efi" and len(args) > 1:
            efi, args = args[1], args[2:]
        elif args[0] == "--tcp" and len(args) > 1:
            tcp, args = args[1], args[2:]
        else:
            print(f"{TAG}: unknown argument {args[0]}")
            return 2
    bad = False
    for path, fn in ((efi, check_efi), (tcp, check_paws)):
        for e in fn(path):
            print(f"{TAG}: {path}: {e} (#25)")
            bad = True
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
