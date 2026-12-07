#!/usr/bin/env python3
"""Reject plain spin locks in the Rust runtime (#1104, epic #1365).

Every lock in runtime/src is a `sync::RtLock` (IRQ-saving, try-lock, or
yielding; with a lock class and lockdep). A hand-rolled spin lock leaves
IRQs on while held, so a holder preempted on CPU N hangs CPU N as soon
as IRQs-off code there spins on the same lock: the #1093 deadlock that
took down Jetson's CPU 0 from `net_pump`. Nothing at compile time or in
QEMU shows it, so this check rejects the shapes outright.

Flagged, outside comments and string literals:

  tas-acquire   compare_exchange[_weak](false, true, ...)   test-and-set acquire
  tas-swap      .swap(true, ...)                            test-and-set acquire
  spin-wait     spin_loop()                                 busy-wait loop
  lock-static   static <..LOCK..>: AtomicBool               a lock flag
  extern-lock   spin:: / spinning_top / lock_api / LockedHeap  third-party spin lock
  lock-call     .lock()                                     some other lock type
                                                            (RtLock has no lock())

A hit is allowed only if its file and enclosing item (`mod`/`impl`/`fn`
path, e.g. `tests::TestSerialGuard::new`) are listed in the allowlist
with a reason. An item ending in `::*` covers that module and everything
in it (used for `#[cfg(test)]` host-test modules). An allowlist entry that matches nothing is an error too,
so the list cannot go stale.

Allowlist format (scripts/rust-lock-allowlist.txt), one entry per line:

  <path relative to the repo root> | <item path> | <reason>

Exit status: 0 clean, 1 violations or stale/bad allowlist entries,
2 usage. Tested by scripts/tests/test-check-rust-locks.sh.
"""
import argparse
import re
import sys
from pathlib import Path

PATTERNS = (
    ("tas-acquire", re.compile(r"\bcompare_exchange(?:_weak)?\s*\(\s*false\s*,\s*true\b")),
    ("tas-swap", re.compile(r"\.swap\s*\(\s*true\s*,")),
    ("spin-wait", re.compile(r"\bspin_loop(?:_hint)?\s*\(")),
    ("lock-static", re.compile(r"\bstatic\s+(?:mut\s+)?\w*LOCK\w*\s*:\s*(?:[\w:]*::)?AtomicBool\b")),
    ("extern-lock", re.compile(r"\bspin::|\bspinning_top\b|\block_api\b|\bLockedHeap\b")),
    ("lock-call", re.compile(r"\.lock\s*\(\s*\)")),
)

HEADER = re.compile(
    r"\b(?:(?P<kw>mod|fn|trait)\s+(?P<name>[A-Za-z_]\w*)"
    r"|(?P<impl>impl)\b(?P<rest>[^{;]*))"
)


def strip_noise(text):
    """Blank comments, string and char literals, keeping line breaks."""
    out = []
    i, n = 0, len(text)
    depth = 0  # block comment nesting
    while i < n:
        c = text[i]
        two = text[i:i + 2]
        if depth:
            if two == "/*":
                depth += 1
                out.append("  ")
                i += 2
            elif two == "*/":
                depth -= 1
                out.append("  ")
                i += 2
            else:
                out.append("\n" if c == "\n" else " ")
                i += 1
            continue
        if two == "//":
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
            continue
        if two == "/*":
            depth = 1
            out.append("  ")
            i += 2
            continue
        raw = re.match(r'b?r(#*)"', text[i:i + 8])
        if raw and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")):
            close = '"' + raw.group(1)
            j = text.find(close, i + raw.end())
            j = n if j < 0 else j + len(close)
            out.append(re.sub(r"[^\n]", " ", text[i:j]))
            i = j
            continue
        if c == '"' or (two == 'b"' and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_"))):
            j = i + (2 if c == "b" else 1)
            while j < n and text[j] != '"':
                j += 2 if text[j] == "\\" else 1
            j = min(j + 1, n)
            out.append(re.sub(r"[^\n]", " ", text[i:j]))
            i = j
            continue
        if c == "'":
            m = re.match(r"'(?:\\(?:x[0-9a-fA-F]{2}|u\{[0-9a-fA-F]+\}|.)|[^\\'\n])'", text[i:i + 12])
            if m:
                out.append(" " * m.end())
                i += m.end()
                continue
        out.append(c)
        i += 1
    return "".join(out)


def impl_name(rest):
    """`impl<T> Drop for Foo<T> where ..` -> Foo."""
    rest = re.sub(r"<[^<>]*(?:<[^<>]*>[^<>]*)*>", "", rest)
    rest = rest.split(" where ")[0]
    if " for " in f" {rest} ":
        rest = rest.split(" for ", 1)[1]
    names = re.findall(r"[A-Za-z_]\w*", rest)
    return names[-1] if names else "impl"


def scan(path, rel):
    """Yield (line, item path, kind) for every flagged pattern."""
    source = strip_noise(path.read_text(errors="replace"))
    stack = []        # (name or None, brace depth at open)
    pending = None    # header seen, waiting for its `{`
    depth = 0
    for number, line in enumerate(source.splitlines(), 1):
        hits = sorted((m.start(), kind) for kind, rx in PATTERNS for m in rx.finditer(line))

        def emit(upto):
            # Report the hits left of column `upto` in the current scope.
            while hits and hits[0][0] < upto:
                _, kind = hits.pop(0)
                item = "::".join(name for name, _ in stack if name) or "<module>"
                if kind == "lock-static":
                    m = re.search(r"static\s+(?:mut\s+)?(\w+)", line)
                    item = (item + "::" if item != "<module>" else "") + "static " + m.group(1)
                yield number, item, kind

        pos = 0
        while pos < len(line):
            h = HEADER.search(line, pos)
            b = line.find("{", pos)
            e = line.find("}", pos)
            s = line.find(";", pos)
            events = [(x, t) for x, t in ((h.start() if h else -1, "h"), (b, "{"), (e, "}"), (s, ";")) if x >= 0]
            if not events:
                break
            at, t = min(events)
            yield from emit(at)
            if t == "h":
                if h.group("kw"):
                    pending = h.group("name")
                    pos = h.end()
                else:
                    if pending is None:  # not `-> impl Trait` in a fn header
                        pending = impl_name(h.group("rest"))
                    pos = h.start() + 4
            elif t == "{":
                stack.append((pending, depth))
                pending = None
                depth += 1
                pos = at + 1
            elif t == "}":
                depth -= 1
                while stack and stack[-1][1] >= depth:
                    stack.pop()
                pos = at + 1
            else:
                pending = None  # `fn f();` / `mod m;` without a body
                pos = at + 1
        yield from emit(len(line) + 1)


def load_allowlist(path):
    entries, problems = {}, []
    for number, raw in enumerate(path.read_text().splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = [p.strip() for p in line.split("|", 2)]
        if len(parts) != 3 or not all(parts):
            problems.append(f"{path}:{number}: allowlist entry needs '<path> | <item> | <reason>'")
            continue
        entries[(parts[0], parts[1])] = [parts[2], number, 0]
    return entries, problems


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--repo", default=str(Path(__file__).resolve().parent.parent))
    ap.add_argument("--src", default="runtime/src", help="source dir, relative to --repo")
    ap.add_argument("--allowlist", default=None)
    args = ap.parse_args()
    repo = Path(args.repo)
    src = repo / args.src
    allow_path = Path(args.allowlist) if args.allowlist else repo / "scripts/rust-lock-allowlist.txt"
    if not src.is_dir() or not allow_path.is_file():
        print(f"usage: {src} or {allow_path} missing", file=sys.stderr)
        return 2
    allow, problems = load_allowlist(allow_path)
    hits = 0
    for path in sorted(src.rglob("*.rs")):
        rel = path.relative_to(repo).as_posix()
        for number, item, kind in scan(path, rel):
            entry = allow.get((rel, item)) or next(
                (v for (f, i), v in allow.items()
                 if f == rel and i.endswith("::*") and (item == i[:-3] or item.startswith(i[:-1]))),
                None)
            if entry:
                entry[2] += 1
                continue
            hits += 1
            problems.append(
                f"{rel}:{number}: plain spin lock ({kind}) in {item}: use sync::RtLock "
                f"(lock_irqsave / try_lock / lock_yielding), or allowlist "
                f"'{rel} | {item} | <reason>' in {allow_path.name}")
    for (rel, item), (_, number, used) in allow.items():
        if not used:
            problems.append(f"{allow_path.name}:{number}: stale allowlist entry '{rel} | {item}' matches nothing")
    for p in problems:
        print(p)
    if problems:
        print(f"check-rust-locks: {hits} plain spin lock site(s), {len(problems) - hits} allowlist problem(s)")
        return 1
    used = sum(1 for v in allow.values() if v[2])
    print(f"check-rust-locks: no plain spin locks in {args.src} ({used} allowlisted items)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
