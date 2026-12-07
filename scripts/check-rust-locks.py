#!/usr/bin/env python3
"""Reject plain spin locks in the Rust runtime (#1104, epic #1365).

Every lock in runtime/src is a `sync::RtLock` (IRQ-saving, try-lock, or
yielding; with a lock class and lockdep). A hand-rolled spin lock leaves
IRQs on while held, so a holder preempted on CPU N hangs CPU N as soon
as IRQs-off code there spins on the same lock: the #1093 deadlock that
took down Jetson's CPU 0 from `net_pump`. Nothing at compile time or in
QEMU shows it, so this check rejects the shapes outright.

Flagged, outside comments and string literals, matched across line breaks
(rustfmt splits a long call over several lines):

  tas-acquire   compare_exchange[_weak](A, B, ..) with A and B literals or
                UPPER_CASE constants: a test-and-set acquire on a flag
                (false/true, 0/1, FREE/HELD)
  tas-swap      .swap(true|1|CONST, ..) / .fetch_or(true|1|CONST, ..)
  spin-wait     spin_loop()                                 busy-wait loop
  lock-static   static <..LOCK..>: AtomicBool               a lock flag
  extern-lock   spin:: / spinning_top / lock_api / parking_lot /
                critical_section / LockedHeap               a lock crate
  lock-type     Mutex / RwLock / Spinlock / SpinLock / SpinMutex /
                TicketMutex / ReentrantMutex / RawMutex /
                RawSpinlock                                 a lock type other than
                                                            RtLock, from any crate
                                                            (named where imported)
  c-spin-lock   spin_lock*( / spin_trylock*( / *spinlock*(  the kernel's C spin
                                                            lock over FFI
  lock-call     .lock()                                     some other lock type
                                                            (RtLock has no lock())
  try-lock-loop .try_lock() in a loop body or condition     a busy wait built from
                                                            try-locks (a failed
                                                            try_lock records
                                                            nothing in lockdep)
  dup-class     two RtLock::new("<class>") with one class   lockdep keeps its
                                                            state per lock, so a
                                                            class names one lock

A hit is allowed only if its file and enclosing item (`mod`/`impl`/`fn`
path, e.g. `tests::TestSerialGuard::new`) are listed in the allowlist
with a reason. At module scope the item is the statement's head, e.g.
`static ALLOCATOR` or `use linked_list_allocator::LockedHeap`. An item
ending in `::*` covers that module and everything in it (used for
`#[cfg(test)]` host-test modules). An allowlist entry that matches
nothing is an error too, so the list cannot go stale.

Allowlist format (scripts/rust-lock-allowlist.txt), one entry per line:

  <path relative to the repo root> | <item path> | <reason>

Exit status: 0 clean, 1 violations or stale/bad allowlist entries,
2 usage. Tested by scripts/tests/test-check-rust-locks.sh.
"""
import argparse
import bisect
import re
import sys
from pathlib import Path

_ARG = r"(?:false|true|\d+|[A-Z][A-Z0-9_]*)"
PATTERNS = (
    # See discarded_release() for the one exempt shape.
    ("tas-acquire", re.compile(r"\bcompare_exchange(?:_weak)?\s*\(\s*" + _ARG + r"\s*,\s*" + _ARG + r"\s*,")),
    ("tas-swap", re.compile(r"\.(?:swap|fetch_or)\s*\(\s*(?:true|1|[A-Z][A-Z0-9_]*)\s*,")),
    ("spin-wait", re.compile(r"\bspin_loop(?:_hint)?\s*\(")),
    ("lock-static", re.compile(r"\bstatic\s+(?:mut\s+)?\w*LOCK\w*\s*:\s*(?:[\w:]*::)?AtomicBool\b")),
    ("extern-lock", re.compile(r"\bspin::|\bspinning_top\b|\block_api\b|\bparking_lot\b"
                               r"|\bcritical_section\b|\bLockedHeap\b")),
    ("lock-type", re.compile(r"\b(?:Mutex|RwLock|Spinlock|SpinLock|SpinMutex|TicketMutex"
                             r"|ReentrantMutex|RawMutex|RawSpinlock)\b")),
    ("c-spin-lock", re.compile(r"\b(?:spin_(?:try)?lock\w*|\w*spinlock\w*)\s*\(")),
    ("lock-call", re.compile(r"\.lock\s*\(\s*\)")),
)
# Flagged only in a loop body or a loop condition.
LOOP_PATTERNS = (
    ("try-lock-loop", re.compile(r"\.try_lock\s*\(\s*\)")),
)
CLASS = re.compile(r'\bRtLock::new\s*\(\s*"([^"]*)"')

HEADER = re.compile(
    r"\b(?:(?P<kw>mod|fn|trait)\s+(?P<name>[A-Za-z_]\w*)"
    r"|(?P<impl>impl)\b(?P<rest>[^{;]*))"
)
# Scope events: item headers, loop keywords (not `for<'a>`), braces, `;`.
EVENT = re.compile(HEADER.pattern + r"|\b(?P<loop>loop|while|for)\b(?!\s*<)|(?P<p>[{};])")
MODULE_ITEM = re.compile(
    r"\b(?P<kw>static|const|use|type)\s+(?:mut\s+)?(?P<name>\w+(?:::\w+)*)")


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


RELEASE_SHAPE = re.compile(r"\bcompare_exchange(?:_weak)?\s*\(\s*(?:true\s*,\s*false|1\s*,\s*0)\s*,")
DISCARD_PREFIX = re.compile(r"\s*let\s+_\s*=\s*[\w:.&()\[\]]*\.\s*")


def discarded_release(source, pos):
    """A release-shape CAS (true, false) / (1, 0) whose result is thrown
    away (`let _ = X.compare_exchange(true, false, ..)`) hands a flag
    back and cannot be a lock; `;` must follow the call's `)`. In a loop
    or `if` condition, or with its
    result used, the same shape is an inverted-polarity acquire
    (`while AVAILABLE.compare_exchange(true, false, ..).is_err() {}`)."""
    if not RELEASE_SHAPE.match(source, pos):
        return False
    start = max(source.rfind(c, 0, pos) for c in ";{}") + 1
    if DISCARD_PREFIX.fullmatch(source, start, pos) is None:
        return False
    # The statement must end at the call's own `)`: nothing may use the
    # result (`let _ = X.compare_exchange(true, false, ..).is_err() && ..`).
    depth = 0
    for i in range(source.index("(", pos), len(source)):
        if source[i] == "(":
            depth += 1
        elif source[i] == ")":
            depth -= 1
            if depth == 0:
                return re.match(r"\s*;", source[i + 1:]) is not None
    return False


def scan_source(source):
    """Yield (line, item path, kind) for every flagged pattern in stripped
    source. Patterns match across line breaks; the item is the enclosing
    `mod`/`impl`/`fn` path at the match's first character."""
    hits = [(m.start(), kind, False) for kind, rx in PATTERNS for m in rx.finditer(source)
            if not (kind == "tas-acquire" and discarded_release(source, m.start()))]
    hits += [(m.start(), kind, True) for kind, rx in LOOP_PATTERNS for m in rx.finditer(source)]
    hits.sort()
    line_starts = [0] + [i + 1 for i, c in enumerate(source) if c == "\n"]
    stack = []        # (name or None, brace depth at open, is a loop body)
    pending = None    # item header seen, waiting for its `{`
    pending_loop = False
    depth = 0
    events = list(EVENT.finditer(source))
    ei = 0
    for at, kind, loop_only in hits:
        while ei < len(events) and events[ei].start() <= at:
            ev = events[ei]
            ei += 1
            if ev.group("kw"):
                pending = ev.group("name")
            elif ev.group("impl"):
                if pending is None:  # not `-> impl Trait` in a fn header
                    pending = impl_name(ev.group("rest"))
            elif ev.group("loop"):
                pending_loop = True
            elif ev.group("p") == "{":
                stack.append((pending, depth, pending_loop))
                pending, pending_loop = None, False
                depth += 1
            elif ev.group("p") == "}":
                depth -= 1
                while stack and stack[-1][1] >= depth:
                    stack.pop()
            else:  # `;`: `fn f();`, `mod m;`, the end of a statement
                pending, pending_loop = None, False
        if loop_only:
            in_loop = pending_loop
            for name, _, is_loop in reversed(stack):
                if is_loop:
                    in_loop = True
                if name:  # a loop outside the enclosing item doesn't count
                    break
            if not in_loop:
                continue
        item = "::".join(name for name, _, _ in stack if name)
        if kind == "lock-static" or not item:
            # Name the statement: `static FOO`, `use a::b`, ...
            begin = max(source.rfind(c, 0, at) for c in ";{}") + 1
            m = MODULE_ITEM.search(source, begin)
            if m and m.start() > at:
                m = None
            head = f"{m.group('kw')} {m.group('name')}" if m else "<module>"
            item = f"{item}::{head}" if item else head
        line = bisect.bisect_right(line_starts, at)
        yield line, item, kind


def scan(path, rel):
    """Yield (line, item path, kind) for every flagged pattern in a file."""
    yield from scan_source(strip_noise(path.read_text(errors="replace")))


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
    classes = {}
    for path in sorted(src.rglob("*.rs")):
        rel = path.relative_to(repo).as_posix()
        raw = path.read_text(errors="replace")
        stripped = strip_noise(raw)
        for m in CLASS.finditer(raw):
            if stripped[m.start():m.start() + 6] != "RtLock":
                continue  # in a comment or a string
            classes.setdefault(m.group(1), []).append(f"{rel}:{raw.count(chr(10), 0, m.start()) + 1}")
        for number, item, kind in scan_source(stripped):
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
    for name, where in sorted(classes.items()):
        if len(where) > 1:
            hits += 1
            problems.append(f"{where[1]}: duplicate lock class (dup-class) '{name}', also at "
                            f"{where[0]}: lockdep keeps its state per lock, so give each RtLock "
                            f"its own class")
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
