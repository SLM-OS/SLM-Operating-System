#!/usr/bin/env python3
"""No UART output reachable under g_gpu_dispatch_lock (#1365 L4).

The GPU dispatch lock is held with IRQs masked for ~5 ms per dispatch, and
a UART line costs about 7 ms at 115200 baud and takes the UART lock inside
it (root CLAUDE.md: "Never put an unconditional UART line on the
per-dispatch path"). check-gpu-shell-lock.py keeps shell verbs honest;
this check covers every function the lock's holder can reach.

What it does
------------
1. Reads every .c and .h file under the given roots (default: kernel/).
   Comments and string literals are blanked first.
2. Finds every function definition (a name followed by a parameter list
   and a body at brace depth 0) and every function-like #define, and the
   calls each one makes (an identifier followed by "("). A function-like
   macro is a node like a function, so INFO()/WARN()/ERROR() lead to
   uart_printf.
3. Roots (code that runs with the lock held):
   - lock sections: the lines of a function between an acquire
     (spin_lock[_irqsave] / spin_trylock on &g_gpu_dispatch_lock, or a
     dispatch_lock_acquire / dispatch_lock_take call) and the matching
     release (dispatch_lock_release, or spin_unlock[_irqrestore] on
     &g_gpu_dispatch_lock). A release at a
     deeper brace depth than its acquire is an early-exit branch and does
     not end the section;
   - every function whose name ends in _locked_cb;
   - every function passed as the first argument of slm_gpu_call_locked.
4. Walks the call graph from the roots and reports each print call
   reachable from them: uart_printf, uart_printf_unlocked, uart_vprintf,
   uart_puts, uart_puts_unlocked, uart_putc, shell_printf, shell_puts,
   shell_putc. The walk stops at those (it does not descend into the
   print implementation) and at the functions in STOP.
5. Each function that contains reachable print calls must be in
   ALLOWLIST with exactly that many call sites; a new function, or one
   more call in an allowlisted function, fails the check, and so does an
   allowlist entry that is now too high (lower it, or drop it).

Name resolution: a call resolves to the definition in the same file if
there is one (a static shadows), else to every non-static definition of
that name in the tree. Several non-static definitions (one per platform)
are all followed.

What it can't see (each is a false negative unless noted)
---------------------------------------------------------
- kernel/lib/ (wolfSSL, wolfSSH, FatFs, lwIP: third-party, no lock
  sections) and generated *weights* tables are not read, so a print
  inside a library function called under the lock is not seen.
- Calls through function pointers (ops tables, callbacks), other than the
  first argument of slm_gpu_call_locked. Shell output goes through
  struct shell_io's write pointer, which is why shell_printf/puts/putc are
  treated as print calls themselves.
- Rust code: calls from C into the runtime are not followed. The runtime
  prints through uart_puts, which the run-time LOCKDEP check sees.
- Assembly, and object-like macros that expand to a call.
- Conditional compilation: every #if branch is read, so code compiled out
  of a platform still counts (false positives, not negatives). Code in an
  #if/#else pair that duplicates an opening brace can confuse the brace
  depth; no such definition exists today.
- Paths that are dead at run time (an error branch that cannot be
  taken): the check is path-insensitive, so they count.
- Lock sections that span functions other than through the helpers above
  (a function documented "caller holds the lock" is covered only because
  it is reached from a section, which is how every such function is
  used today).

panic() and the fault-dump paths are in STOP: a fault dump under the
lock is a crash report, not ordinary output, and fault_dump.h serializes
it separately.

Exit status: 0 clean, 1 violations, 2 usage. Tested by
scripts/tests/test-check-gpu-lock-print.sh.
"""
import argparse
import re
import sys
from collections import deque
from pathlib import Path

PRINTS = frozenset((
    "uart_printf", "uart_printf_unlocked", "uart_vprintf",
    "uart_puts", "uart_puts_unlocked", "uart_putc",
    "shell_printf", "shell_puts", "shell_putc",
))

# The walk does not descend into these.
STOP = frozenset((
    "panic",                      # crash report, serialized by fault_dump
    "fault_dump_begin", "fault_dump_end", "fault_dump_putc",
    "lockdep_gpu_uart_report",    # runs after the lock is released
))

KEYWORDS = frozenset((
    "if", "for", "while", "switch", "return", "sizeof", "_Alignof",
    "alignof", "_Static_assert", "static_assert", "defined", "__attribute__",
    "__asm__", "asm", "__typeof__", "typeof", "_Generic", "case", "do",
    "else", "__builtin_expect", "va_arg", "va_start", "va_end",
    "offsetof", "__builtin_offsetof",
))

IDENT_CALL = re.compile(r"\b([A-Za-z_]\w*)\s*\(")
DEFINE = re.compile(r"^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)\(")
PREPROC = re.compile(r"^[ \t]*#")
HEAD = re.compile(r"([A-Za-z_]\w*)\s*\(([^;{}]*)\)\s*"
                  r"(?:__attribute__\s*\(\((?:[^()]|\([^()]*\))*\)\)\s*)*$")
LOCK_ACQUIRE = re.compile(
    r"\bspin_lock(?:_irqsave)?\s*\(\s*&\s*g_gpu_dispatch_lock\b"
    r"|\bspin_trylock\s*\(\s*&\s*g_gpu_dispatch_lock\b"
    r"|\bdispatch_lock_(?:acquire|take)\s*\(")
LOCK_RELEASE = re.compile(
    r"\bspin_unlock(?:_irqrestore)?\s*\(\s*&\s*g_gpu_dispatch_lock\b"
    r"|\bdispatch_lock_release\s*\(")
CALL_LOCKED_ARG = re.compile(r"\bslm_gpu_call_locked\s*\(\s*([A-Za-z_]\w*)\s*,")


def strip_noise(text):
    """Blank comments, strings and char literals, keeping line numbers."""
    def blank(match):
        return re.sub(r"[^\n]", " ", match[0])
    return re.sub(r"/\*.*?\*/|//[^\n]*|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])+'",
                  blank, text, flags=re.S)


class Func:
    __slots__ = ("name", "path", "line", "static", "calls", "prints",
                 "sections", "is_macro")

    def __init__(self, name, path, line, static, is_macro=False):
        self.name = name
        self.path = path
        self.line = line
        self.static = static
        self.is_macro = is_macro
        self.calls = []      # (line, callee)
        self.prints = []     # (line, print function)
        self.sections = []   # (line, callee) called while the lock is held


def parse_macros(path, lines):
    """Function-like #defines (with continuation lines), then blank all
    preprocessor lines so they don't disturb brace depth."""
    funcs = []
    i = 0
    while i < len(lines):
        line = lines[i]
        if PREPROC.match(line):
            start = i
            body = [line]
            while lines[i].rstrip().endswith("\\") and i + 1 < len(lines):
                i += 1
                body.append(lines[i])
            m = DEFINE.match(line)
            if m:
                f = Func(m[1], path, start + 1, static=False, is_macro=True)
                text = "\n".join(body)
                # Skip the parameter list of the macro itself.
                rest = text[m.end():]
                depth = 1
                k = 0
                while k < len(rest) and depth:
                    depth += {"(": 1, ")": -1}.get(rest[k], 0)
                    k += 1
                rest = rest[k:]
                offset = text[:m.end() + k].count("\n")
                for n, seg in enumerate(rest.split("\n")):
                    for c in IDENT_CALL.finditer(seg):
                        record_call(f, start + 1 + offset + n, c[1], False)
                funcs.append(f)
            for j in range(start, i + 1):
                lines[j] = ""
        i += 1
    return funcs


def record_call(func, line, callee, held):
    if callee in KEYWORDS or callee == func.name and func.is_macro:
        return
    if callee in PRINTS:
        func.prints.append((line, callee))
        if held:
            func.sections.append((line, callee))
        return
    func.calls.append((line, callee))
    if held:
        func.sections.append((line, callee))


def parse_file(path):
    text = strip_noise(Path(path).read_text(errors="replace"))
    lines = text.split("\n")
    funcs = parse_macros(path, lines)
    roots_by_arg = []
    depth = 0
    current = None
    held_at = None          # brace depth of the acquire, or None
    pending = []            # text since the last ';', '{' or '}' at depth 0
    for number, line in enumerate(lines, 1):
        for c in CALL_LOCKED_ARG.finditer(line):
            roots_by_arg.append(c[1])
        for seg in re.split(r"([{}])", line):
            if seg == "{":
                if depth == 0 and current is None:
                    head = " ".join(pending).strip()
                    m = HEAD.search(head)
                    if m and not re.search(r"=\s*$", head[:m.start()]) \
                            and m[1] not in KEYWORDS:
                        before = head[:m.start()]
                        static = bool(re.search(r"\bstatic\b", before))
                        current = Func(m[1], path, number, static)
                        funcs.append(current)
                        held_at = None
                pending = []
                depth += 1
                continue
            if seg == "}":
                depth -= 1
                if current is not None and depth == 0:
                    current = None
                    held_at = None
                pending = []
                continue
            if current is None:
                if depth == 0:
                    if ";" in seg:
                        pending = [seg.rsplit(";", 1)[1]]
                    else:
                        pending.append(seg)
                continue
            # Inside a function body: calls, and lock state.
            acquire = LOCK_ACQUIRE.search(seg)
            release = LOCK_RELEASE.search(seg)
            for c in IDENT_CALL.finditer(seg):
                held = held_at is not None
                if acquire and c.start() >= acquire.start():
                    held = True
                if release and held_at is not None and c.start() >= release.start() \
                        and depth <= held_at:
                    held = False
                if c[1] in ("dispatch_lock_acquire", "dispatch_lock_take",
                            "dispatch_lock_release"):
                    held = False
                record_call(current, number, c[1], held)
            if acquire and held_at is None:
                held_at = depth
            if release and held_at is not None and depth <= held_at:
                held_at = None
    return funcs, roots_by_arg


def skipped(rel):
    """Third-party libraries and generated weight tables: no lock sections,
    and they are most of the bytes in the tree."""
    return rel.parts[:1] == ("lib",) or "weights" in rel.name


def build(roots):
    funcs = []
    call_locked_args = []
    for root in roots:
        root = Path(root)
        files = [root] if root.is_file() else sorted(
            p for p in root.rglob("*")
            if p.suffix in (".c", ".h") and not skipped(p.relative_to(root)))
        for p in files:
            f, args = parse_file(p)
            funcs.extend(f)
            call_locked_args.extend(args)
    by_name = {}
    for f in funcs:
        by_name.setdefault(f.name, []).append(f)
    return funcs, by_name, call_locked_args


def resolve(by_name, caller, callee):
    defs = by_name.get(callee, ())
    same = [d for d in defs if d.path == caller.path]
    if same:
        return same
    return [d for d in defs if not d.static]


def reachable(funcs, by_name, call_locked_args):
    """Map each reachable function to the chain that first reached it."""
    chain = {}
    queue = deque()

    def push(f, via):
        if f.name in STOP or id(f) in chain:
            return
        chain[id(f)] = via
        queue.append(f)

    for f in funcs:
        for line, callee in f.sections:
            if callee in PRINTS:
                continue
            for d in resolve(by_name, f, callee):
                push(d, [f"{f.name} (lock section, {f.path}:{line})", d.name])
    for f in funcs:
        if f.name.endswith("_locked_cb"):
            push(f, [f"{f.name} (*_locked_cb)"])
    for name in call_locked_args:
        for d in by_name.get(name, ()):
            push(d, [f"{d.name} (slm_gpu_call_locked callback)"])
    while queue:
        f = queue.popleft()
        for _, callee in f.calls:
            for d in resolve(by_name, f, callee):
                push(d, chain[id(f)] + [d.name])
    return chain


def check(roots, allowlist):
    funcs, by_name, args = build(roots)
    chain = reachable(funcs, by_name, args)
    found = {}   # function name -> list of (path, line, print, chain)
    for f in funcs:
        hits = []
        # Print calls made directly inside a lock section.
        for line, callee in f.sections:
            if callee in PRINTS:
                hits.append((f.path, line, callee,
                             [f"{f.name} (lock section)"]))
        if id(f) in chain:
            seen = {(h[1], h[2]) for h in hits}
            for line, callee in f.prints:
                if (line, callee) not in seen:
                    hits.append((f.path, line, callee, chain[id(f)]))
        if hits:
            found.setdefault(f.name, []).extend(hits)
    problems = []
    report = []
    for name in sorted(found):
        hits = found[name]
        allowed = allowlist.get(name, (0, None))[0]
        for path, line, callee, via in hits:
            report.append(f"{path}:{line}: {callee} in {name}, reached under "
                          f"g_gpu_dispatch_lock via {' -> '.join(via)}")
        if len(hits) > allowed:
            problems.append(f"{name}: {len(hits)} print call(s) reachable under "
                            f"g_gpu_dispatch_lock, allowlist has {allowed}")
        elif len(hits) < allowed:
            problems.append(f"{name}: allowlist has {allowed}, only {len(hits)} "
                            "reachable now; lower the entry")
    for name, (allowed, _) in sorted(allowlist.items()):
        if name not in found:
            problems.append(f"{name}: allowlisted ({allowed}) but no print call "
                            "is reachable under the lock; drop the entry")
    return problems, report


def load_allowlist(path):
    """Lines: <function> <count> <reason...>; a line starting with '#' is
    a comment. Every entry needs a reason that names an issue (#N)."""
    allow = {}
    for raw in Path(path).read_text().splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(None, 2)
        if len(parts) < 3 or not parts[1].isdigit():
            raise ValueError(f"bad allowlist line: {raw!r}")
        if not re.search(r"#\d+", parts[2]):
            raise ValueError(f"allowlist entry names no issue: {raw!r}")
        allow[parts[0]] = (int(parts[1]), parts[2])
    return allow


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("roots", nargs="*", default=["kernel"])
    ap.add_argument("--allowlist", default="scripts/gpu-lock-print-allowlist.txt")
    ap.add_argument("--list", action="store_true",
                    help="print every reachable print call, allowlisted or not")
    args = ap.parse_args()
    for r in args.roots:
        if not Path(r).exists():
            print(f"check-gpu-lock-print: {r} not found", file=sys.stderr)
            return 2
    try:
        allow = load_allowlist(args.allowlist) if args.allowlist != "-" else {}
    except (OSError, ValueError) as e:
        print(f"check-gpu-lock-print: {e}", file=sys.stderr)
        return 2
    problems, report = check(args.roots, allow)
    if args.list or problems:
        for r in report:
            print(f"check-gpu-lock-print: {r}")
    for p in problems:
        print(f"check-gpu-lock-print: FAIL: {p}")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
