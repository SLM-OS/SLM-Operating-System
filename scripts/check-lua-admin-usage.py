#!/usr/bin/env python3
"""check-lua-admin-usage.py - a script that needs lua-admin is never shown as `lua`.

The shell's `lua` command opens the safe slm library; `lua-admin` opens the
admin one, which adds the bindings in `slm_lib_admin[]` (kernel/src/lua_slm.c).
A script under scripts/ that calls one of those fails under plain `lua` with
"attempt to call a nil value (field '...')" (#1483: the demo scripts were
documented as `lua /mnt/files/demo.lua` and stopped at step 2).

The check reads the admin binding names from lua_slm.c, finds which
scripts/*.lua call one (`slm.<name>`), and then reports every
`lua [/mnt/files/]<script>.lua` invocation of such a script in the scanned
files: the scripts' own usage lines, kernel sources (help text, comments) and
the docs. `lua-admin ...` is the correct form and never matches.

A binding the script tests for before calling it (`slm.<name> == nil` or
`not slm.<name>`) is optional: the script runs under `lua` without it
(camera_heatmap.lua skips its inference). A line that quotes the wrong
command on purpose (a troubleshooting heading) carries the marker
`lua-admin-usage: ok`. The checker and its self-test are not scanned.

Usage: check-lua-admin-usage.py [--root DIR] [PATH ...]
  PATH defaults to: scripts kernel/src docs CMakeLists.txt (docs/archive and
  docs/evidence skipped: archived and recorded output). Exit 1 on a finding.
"""

import argparse
import os
import re
import sys

ADMIN_TABLE_RE = re.compile(r"static\s+const\s+luaL_Reg\s+slm_lib_admin\[\]\s*=\s*\{(.*?)\n\};",
                            re.S)
ENTRY_RE = re.compile(r'\{\s*"([A-Za-z_][A-Za-z0-9_]*)"\s*,')
# `lua` as a whole word, not `lua-admin`, `lua_State`, `.lua` or `-- lua`.
INVOKE_RE = re.compile(r"(?<![\w.-])lua\s+(?:/mnt/files/)?([A-Za-z0-9_]+)\.lua\b")
SKIP_DIRS = ("docs/archive", "docs/evidence")
SKIP_FILES = ("scripts/check-lua-admin-usage.py", "scripts/tests/test-check-lua-admin-usage.sh")
MARKER = "lua-admin-usage: ok"
EXTS = (".lua", ".c", ".h", ".md", ".txt", ".py", ".sh")


def admin_names(root):
    path = os.path.join(root, "kernel/src/lua_slm.c")
    with open(path, encoding="utf-8", errors="replace") as f:
        m = ADMIN_TABLE_RE.search(f.read())
    if not m:
        sys.exit(f"check-lua-admin-usage: no slm_lib_admin[] table in {path}")
    names = set(ENTRY_RE.findall(m.group(1)))
    if not names:
        sys.exit(f"check-lua-admin-usage: slm_lib_admin[] in {path} has no entries")
    return names


def admin_scripts(root, names):
    """script stem -> sorted admin bindings it calls."""
    out = {}
    sdir = os.path.join(root, "scripts")
    call_re = re.compile(r"\bslm\.(" + "|".join(sorted(names)) + r")\b")
    for fn in sorted(os.listdir(sdir)):
        if not fn.endswith(".lua"):
            continue
        with open(os.path.join(sdir, fn), encoding="utf-8", errors="replace") as f:
            text = f.read()
        used = sorted(n for n in set(call_re.findall(text))
                      if not re.search(r"(\bslm\.%s\s*==\s*nil|\bnot\s+slm\.%s\b)" % (n, n),
                                       text))
        if used:
            out[fn[:-4]] = used
    return out


def walk(root, paths):
    for p in paths:
        full = os.path.join(root, p)
        if os.path.isfile(full):
            yield p
            continue
        for dirpath, dirnames, filenames in os.walk(full):
            rel = os.path.relpath(dirpath, root)
            dirnames[:] = sorted(d for d in dirnames
                                 if not any(os.path.join(rel, d).startswith(s) for s in SKIP_DIRS))
            for fn in sorted(filenames):
                if fn.endswith(EXTS) and os.path.join(rel, fn) not in SKIP_FILES:
                    yield os.path.join(rel, fn)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    ap.add_argument("paths", nargs="*")
    args = ap.parse_args()
    root = os.path.abspath(args.root)
    paths = args.paths or ["scripts", "kernel/src", "docs", "CMakeLists.txt"]

    needs_admin = admin_scripts(root, admin_names(root))
    findings = 0
    for rel in walk(root, paths):
        with open(os.path.join(root, rel), encoding="utf-8", errors="replace") as f:
            for lineno, line in enumerate(f, 1):
                if MARKER in line:
                    continue
                for m in INVOKE_RE.finditer(line):
                    stem = m.group(1)
                    if stem in needs_admin:
                        findings += 1
                        print(f"{rel}:{lineno}: `{m.group(0)}` but scripts/{stem}.lua calls "
                              f"admin-only {', '.join('slm.' + n for n in needs_admin[stem])}: "
                              f"use lua-admin")
    if findings:
        print(f"check-lua-admin-usage: FAIL ({findings} finding(s))")
        return 1
    print(f"check-lua-admin-usage: PASS ({len(needs_admin)} scripts need lua-admin)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
