#!/usr/bin/env python3
"""No UART output reachable under g_gpu_dispatch_lock (#1365 L4).

The GPU dispatch lock is held with IRQs masked for ~5 ms per dispatch, and
a UART line costs about 7 ms at 115200 baud and takes the UART lock inside
it (root CLAUDE.md: "Never put an unconditional UART line on the
per-dispatch path"). check-gpu-shell-lock.py keeps shell verbs honest;
this check covers every function the lock's holder can reach.

What it does
------------
1. Reads every .c and .h file under the given roots (default: kernel/),
   except kernel/lib/ and the three generated tables named below.
   Comments and string literals are blanked first (a backslash that ends
   a line inside a comment is kept, since it still continues a #define).
   A lock call (spin_lock[_irqsave] / spin_trylock /
   spin_unlock[_irqrestore] on &g_gpu_dispatch_lock, extra parentheses
   such as &(g_gpu_dispatch_lock) allowed) or a
   "slm_gpu_call_locked(<first argument>," that is split over several
   lines is joined onto its first line, so it is matched like a one-line
   call and later line numbers do not move.
2. Finds every function definition (a head ending in a parameter list,
   then a body at brace depth 0). The name is the identifier just before
   the last top-level parenthesis group of the head, so a macro call
   earlier in the head ("TAG(x) static void f(void)", "static
   SECTION(".s") void f(void)") is skipped; for a function returning a
   function pointer, "int (*f(void))(void *)", it is the identifier
   before the parameter list inside the first group.
   __attribute__((...)) anywhere in the head is skipped, and an extern
   "C" { } block is not a brace level. It also finds every
   function-like #define, and every object-like #define whose body is one
   identifier (an alias: "#define LOG uart_printf" makes LOG(...) a call
   of uart_printf). It records the calls each one makes (an identifier
   followed by "("). A macro is a node like a function, so
   INFO()/WARN()/ERROR() lead to uart_printf.
3. Roots (code that runs with the lock held):
   - lock sections: the lines of a function between an acquire and the
     matching release. An acquire is spin_lock[_irqsave] / spin_trylock
     on &g_gpu_dispatch_lock, or a call to an acquire helper; a release
     is spin_unlock[_irqrestore] on &g_gpu_dispatch_lock, or a call to a
     release helper. The arguments of the release call itself are
     evaluated before it, so calls in them are in the section. Helpers:
     dispatch_lock_acquire, pipeline_lock_acquire, dispatch_lock_take and
     dispatch_lock_release by name, plus any function or function-like
     macro found to return with the lock still held (an acquire helper) or to release it without
     taking it (a release helper), repeated so wrappers of wrappers are
     found. A release at a deeper brace depth than its acquire, or one
     in a brace-less if/else arm on its own line ("if (x) release(f);",
     "if (x) return release(f);"), is an early-exit branch and does not
     end the section. After a release that does end the section, code is
     not under the lock, except: in a function that took the lock, a
     release met while not holding it shows that some path reached it
     with the lock held (a goto error path: "release; return; fail:
     print; release"), so every call since the section-ending release is
     in the section, and the function is not a release helper. The same
     rule covers an if/else whose first arm releases without braces
     ("if (x)" / "release(f);" / "else { print; release(f); }");
   - the tail of each acquire helper after its acquire, and the head of
     each release helper before its release: a release helper is scanned
     with the lock held on entry, so dispatch_lock_release and what it
     calls before spin_unlock_irqrestore are checked;
   - every function whose name ends in _locked_cb;
   - every function named in the first argument of slm_gpu_call_locked:
     "fn", "&fn", "(fn)" or a cast such as "(int (*)(void *))fn" (the
     last identifier that is not a type word and is not itself called).
4. Walks the call graph from the roots and reports each print call
   reachable from them: uart_printf, uart_printf_unlocked, uart_vprintf,
   uart_puts, uart_puts_unlocked, uart_putc, shell_printf, shell_puts,
   shell_putc, shell_io_printf, shell_io_vprintf, shell_io_puts, and the
   libc-style names the Lua stubs define on the UART (printf, vprintf,
   puts, putchar, putc, fprintf, vfprintf, fputs, fputc). The walk stops at
   those (it does not descend into the print implementation) and at the
   functions in STOP.
5. Each function that contains reachable print calls must be in
   ALLOWLIST with exactly that many call sites; a new function, or one
   more call in an allowlisted function, fails the check, and so does an
   allowlist entry that is now too high (lower it, or drop it). The key
   is the function and its count, not the call site: replacing one print
   in a listed function with another (a failure-path line with a
   success-path one) keeps the count and passes.

Name resolution: a call resolves to the definition in the same file if
there is one (a static shadows), else to every non-static definition of
that name in the tree and every static one in a header (static inline
helpers; any header, whether or not the caller includes it). A macro or a
header function is expanded or compiled inside the .c file that uses it,
so its calls resolve first in its own file, then in that .c file (a
header macro can call a static of the including file), then globally; it
is walked once for each .c file that reaches it. Several definitions (one
per platform) are all followed.

What it can't see (each is a false negative unless noted)
---------------------------------------------------------
Each item below except Rust and assembly (not read at all) has a host test
in scripts/tests/test-check-gpu-lock-print.sh ("known blind spot" or
"known false positive") that pins the current behaviour, so a change to it
is noticed.
- kernel/lib/ (wolfSSL, wolfSSH, FatFs, lwIP: third-party, no lock
  sections) and the generated scheduler weight tables
  kernel/sched/ai/ai_weights_{mlp,mlp_real,ppo}.c (data only, ~3 MB
  each) are not read, so a print inside a library function called under
  the lock is not seen. Every other file with "weights" in its name
  (oplib_weights_pool.c, ai_weights_stub.c, ...) is read.
- A call whose name and "(" are on different lines, other than the lock
  calls and slm_gpu_call_locked above.
- An acquire helper that returns with the lock held on some paths only
  (like dispatch_lock_acquire) is found only if it is named in
  NAMED_ACQUIRE. Unnamed, its caller releases a lock it did not take, so
  the caller is a release helper and all of the caller before that
  release counts, code before the helper call included (a false
  positive, not a negative).
- Calls through function pointers: ops tables (ops->rd32, the per-operator
  build_cbuf/launch_shape callbacks; #1454), callbacks passed on to a wrapper of
  slm_gpu_call_locked, and a callback in slm_gpu_call_locked's first
  argument that is a member (ops->fn) or a call result. A member call
  (out->putc(...)) is never taken as a call of the global function of the
  same name (#1458). Shell output goes
  through struct shell_io's write pointer, which is why
  shell_printf/puts/putc are treated as print calls themselves.
- The lock reached through a pointer (spinlock_t *l = &g_gpu_dispatch_lock;
  spin_lock_irqsave(l)): only the lock's own name is matched.
- Macros, other than those in step 2: an object-like macro whose body is
  more than one identifier (#define SAY uart_puts("x"), used as SAY;),
  a name built by token pasting (uart_##kind), and the statement argument
  of a macro that takes and drops the lock in one body
  (WITH_LOCK(stmt)): the body's own calls are checked, the argument
  is not.
- Rust code: calls from C into the runtime are not followed. The runtime
  prints through uart_puts, which the run-time LOCKDEP check sees.
- Assembly.
- Conditional compilation: every #if branch is read, so code compiled out
  of a platform still counts (false positives, not negatives). Code in an
  #if/#else pair that duplicates an opening brace can confuse the brace
  depth for the rest of that file; no such definition exists today.
- Paths that are dead at run time (an error branch that cannot be
  taken): the check is path-insensitive, so they count. The same holds
  for a release inside a nested block (the depth rule above): the code
  after the block still counts as under the lock (a false positive).
- A release in a brace-less if arm on its own line ("if (x)" then
  "release(f);") with no release after it in the function: it ends the
  section, and the code after it is filed as not held. If a release
  follows on the other path, the goto rule above files that code as held.
- A backward goto: a print after the function's last release that jumps
  back to an earlier unlock ("out: release; return; fail: print; goto
  out;"). The scan is in source order, so the print is filed as not held.
- The goto rule's false positive: in correct code that prints after the
  success path's unlock ("release; print; return; out_unlock: release;"),
  the error label's release makes that print count as under the lock.
  Moving the print after the error label's code, or into a function
  called after the return, avoids it.
- Lock sections that span functions other than through the helpers above
  (a function documented "caller holds the lock" is covered only because
  it is reached from a section, which is how every such function is
  used today).

panic() and the fault-dump paths are in STOP: a fault dump under the
lock is a crash report, not ordinary output, and fault_dump.h serializes
it separately. lockdep_gpu_uart_report() is not in STOP: it prints, so
dispatch_lock_release must call it after the unlock, and the check fails
if it is moved under the lock.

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
    "shell_io_printf", "shell_io_vprintf", "shell_io_puts",
    # libc-style names: the Lua stubs (lua_stubs.c) define them on the UART.
    "printf", "vprintf", "puts", "putchar", "putc", "fprintf", "vfprintf",
    "fputs", "fputc",
))

# The walk does not descend into these.
STOP = frozenset((
    "panic", "panic_in_dump",     # crash report, serialized by fault_dump
    "fault_dump_begin", "fault_dump_end", "fault_dump_putc",
    "fault_dump_nested_halt",
))

KEYWORDS = frozenset((
    "if", "for", "while", "switch", "return", "sizeof", "_Alignof",
    "alignof", "_Static_assert", "static_assert", "defined", "__attribute__",
    "__asm__", "asm", "__typeof__", "typeof", "_Generic", "case", "do",
    "else", "__builtin_expect", "va_arg", "va_start", "va_end",
    "offsetof", "__builtin_offsetof",
))

# A call of a member (out->putc(...), s.fn(...)) is a call through a function
# pointer, never of the global function that shares its name (#1458).
IDENT_CALL = re.compile(r"(?<!->)(?<!-> )(?<!\.)(?<!\. )\b([A-Za-z_]\w*)\s*\(")
DEFINE = re.compile(r"^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)\(")
# An object-like macro whose whole body is one identifier: an alias.
ALIAS = re.compile(r"^[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)[ \t]+"
                   r"([A-Za-z_]\w*)[ \t]*$")
PREPROC = re.compile(r"^[ \t]*#")
ATTRIBUTE = re.compile(r"\b(?:__attribute__|__attribute|__declspec)\s*\(")
# The spinlock calls on the lock itself. \s also matches a newline, and
# join_multiline() puts a match that spans lines onto one line.
BASE_ACQUIRE = (r"\bspin_(?:lock(?:_irqsave)?|trylock)\s*\([\s(]*&[\s(]*"
                r"g_gpu_dispatch_lock\b")
BASE_RELEASE = (r"\bspin_unlock(?:_irqrestore)?\s*\([\s(]*&[\s(]*"
                r"g_gpu_dispatch_lock\b")
# slm_gpu_call_locked(<first argument>, : the argument may hold up to two
# levels of parentheses, so a cast "(int (*)(void *))fn" or "(&fn)" fits.
CALL_LOCKED_ARG = re.compile(
    r"\bslm_gpu_call_locked\s*\(((?:[^(),;{}]|\((?:[^()]|\([^()]*\))*\))*),")
# Words that are never the callback in that argument (types, qualifiers).
TYPE_WORDS = frozenset((
    "void", "int", "char", "short", "long", "unsigned", "signed", "const",
    "volatile", "struct", "union", "enum", "bool", "_Bool", "float",
    "double", "NULL",
))
# Helpers in slm_ffi.c that take or drop the lock for their caller.
# find_helpers() also finds any other function that does, but these are
# named: dispatch_lock_acquire and pipeline_lock_acquire return with the
# lock held on some paths only, which the detection does not see, and the
# host tests use the names without defining them.
NAMED_ACQUIRE = frozenset(("dispatch_lock_acquire", "dispatch_lock_take",
                           "pipeline_lock_acquire"))
NAMED_RELEASE = frozenset(("dispatch_lock_release",))


def strip_noise(text):
    """Blank comments, strings and char literals, keeping line numbers.
    A backslash at the end of a line is kept: inside a comment in a
    multi-line #define it still continues the macro (line splicing comes
    before comments in C)."""
    def blank(match):
        return re.sub(r"[^\n\\]|\\(?!\n)", " ", match[0])
    return re.sub(r"/\*.*?\*/|//[^\n]*|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])+'",
                  blank, text, flags=re.S)


class Func:
    __slots__ = ("name", "path", "line", "static", "calls", "prints",
                 "sections", "is_macro", "segs")

    def __init__(self, name, path, line, static, is_macro=False):
        self.name = name
        self.path = path
        self.line = line
        self.static = static
        self.is_macro = is_macro
        self.calls = []      # (line, callee)
        self.prints = []     # (line, print function)
        self.sections = []   # (line, callee) called while the lock is held
        self.segs = []       # (line, brace depth, text) of the body


def parse_macros(path, lines):
    """Function-like #defines (with continuation lines), then blank all
    preprocessor lines so they don't disturb brace depth. A macro's body
    lines become its segments at depth 1, so it is scanned like a function
    body: a macro that takes or drops the lock is a helper."""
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
                    f.segs.append((start + 1 + offset + n, 1, seg))
                funcs.append(f)
            m = ALIAS.match(line) if not m and start == i else None
            if m and m[1] != m[2]:
                # "#define LOG uart_printf": LOG(...) is a call of
                # uart_printf, so the macro is a node that calls it.
                f = Func(m[1], path, start + 1, static=False, is_macro=True)
                f.segs.append((start + 1, 1, m[2] + "("))
                funcs.append(f)
            for j in range(start, i + 1):
                lines[j] = ""
        i += 1
    return funcs


def record_call(func, line, callee, held):
    if callee in KEYWORDS or callee == func.name and func.is_macro:
        return
    if held:
        func.sections.append((line, callee))
        return
    if callee in PRINTS:
        func.prints.append((line, callee))
    else:
        func.calls.append((line, callee))


def join_multiline(text):
    """Put each lock call and slm_gpu_call_locked(<fn>, that is split over
    lines onto its first line, moving the newlines after it, so line
    numbers below stay the same."""
    def join(m):
        return re.sub(r"\s*\n\s*", "", m[0]) + "\n" * m[0].count("\n")
    pattern = "|".join((BASE_ACQUIRE, BASE_RELEASE, CALL_LOCKED_ARG.pattern))
    return re.sub(pattern, join, text)


def strip_attributes(head):
    """Blank each __attribute__((...)) in a definition head, so
    "static void __attribute__((noinline)) f(void)" is read as f."""
    out = []
    i = 0
    while True:
        m = ATTRIBUTE.search(head, i)
        if not m:
            out.append(head[i:])
            return "".join(out)
        out.append(head[i:m.start()] + " ")
        j = m.end()
        depth = 1
        while j < len(head) and depth:
            depth += {"(": 1, ")": -1}.get(head[j], 0)
            j += 1
        i = j


def last_group(text):
    """Index of the '(' that opens the last top-level parenthesis group,
    if text ends with ')'; else None."""
    text = text.rstrip()
    if not text.endswith(")"):
        return None
    depth = 0
    for i in range(len(text) - 1, -1, -1):
        depth += {")": 1, "(": -1}.get(text[i], 0)
        if depth == 0:
            return i
    return None


def head_name(head):
    """(name, index) of the function a definition head declares: the
    identifier just before the last top-level parenthesis group (the
    parameter list), so macro calls earlier in the head ("TAG(x) static
    void f(void)", "static SECTION(".s") void f(void)") are skipped. For a
    function returning a function pointer, "int (*f(void))(void *)", the
    name is looked for inside the group before the parameter list. None if
    the head does not end with a parameter list."""
    i = last_group(head)
    if i is None:
        return None
    inner = head[:i].rstrip()
    m = re.search(r"([A-Za-z_]\w*)$", inner)
    if m:
        return m[1], m.start()
    j = last_group(inner)
    if j is None:
        return None
    sub = head_name(inner[j + 1:len(inner) - 1].lstrip("* \t"))
    if sub is None:
        return None
    start = inner.index(sub[0], j)
    return sub[0], start


def call_locked_target(arg):
    """The function named in slm_gpu_call_locked's first argument: the last
    identifier that is not a type word and not itself called, so "fn",
    "&fn", "(fn)" and "(int (*)(void *))fn" all give fn. None for a
    declaration ("int (*fn)(void *)"), a member ("ops->fn", "s.fn") or no
    name (NULL)."""
    if re.search(r"\(\s*\*\s*\w+\s*\)", arg) or re.search(r"->|\.", arg):
        return None
    names = [m[1] for m in re.finditer(r"\b([A-Za-z_]\w*)\b(?!\s*\()", arg)
             if m[1] not in TYPE_WORDS]
    return names[-1] if names else None


def parse_file(path):
    text = join_multiline(strip_noise(Path(path).read_text(errors="replace")))
    lines = text.split("\n")
    funcs = parse_macros(path, lines)
    roots_by_arg = []       # (file, callback name)
    depth = 0
    transparent = 0         # open extern "C" { blocks: not a brace level
    current = None
    pending = []            # text since the last ';', '{' or '}' at depth 0
    for number, line in enumerate(lines, 1):
        for c in CALL_LOCKED_ARG.finditer(line):
            name = call_locked_target(c[1])
            if name:
                roots_by_arg.append((path, name))
        for seg in re.split(r"([{}])", line):
            if seg == "{":
                if depth == 0 and current is None:
                    head = strip_attributes(" ".join(pending)).strip()
                    if re.search(r"\bextern\s*$", head):
                        transparent += 1
                        pending = []
                        continue
                    m = head_name(head)
                    if m and not re.search(r"=\s*$", head[:m[1]]) \
                            and m[0] not in KEYWORDS:
                        before = head[:m[1]]
                        static = bool(re.search(r"\bstatic\b", before))
                        current = Func(m[0], path, number, static)
                        funcs.append(current)
                pending = []
                depth += 1
                continue
            if seg == "}":
                if depth == 0 and transparent:
                    transparent -= 1
                    pending = []
                    continue
                depth -= 1
                if current is not None and depth == 0:
                    current = None
                pending = []
                continue
            if current is None:
                if depth == 0:
                    if ";" in seg:
                        pending = [seg.rsplit(";", 1)[1]]
                    else:
                        pending.append(seg)
                continue
            current.segs.append((number, depth, seg))
    return funcs, roots_by_arg


def close_paren(seg, start):
    """Index just past the ')' that closes the first '(' at or after start
    (the end of the segment if it is not closed there)."""
    i = seg.find("(", start)
    if i < 0:
        return len(seg)
    depth = 0
    for j in range(i, len(seg)):
        depth += {"(": 1, ")": -1}.get(seg[j], 0)
        if depth == 0:
            return j + 1
    return len(seg)


# Text before a release on its own line that makes it a brace-less
# conditional arm: "if (x) release(..)", "if (x) return release(..)",
# "else release(..)".
BRACELESS_ARM = re.compile(r"(?:\belse|\))\s*(?:return\s*)?$")


def scan_body(func, acquire, release, helpers, record, held_on_entry=False):
    """Walk a function body in source order with the lock state. Returns
    (held at the end, released without holding). With record, file each
    call as made with or without the lock held. held_on_entry is set for
    a release helper: its caller holds the lock, so everything it does
    before its release runs under the lock.

    A release that ends the section (at the acquire's depth, not in a
    brace-less if/else arm on the same line) is followed by code filed as
    not held. But if the function took the lock and then meets a release
    while not holding it, some path reached that release with the lock
    held (a goto error path: "release; return; fail: print; release"),
    so the calls since the last section-ending release are filed as
    section calls, and the function is not a release helper."""
    held_at = 1 if held_on_entry else None   # brace depth of the acquire
    took = held_on_entry
    stray_release = False
    since_release = []      # (line, callee) not held, after a release

    def flush(held):
        for line, callee in since_release:
            record_call(func, line, callee, held)
        since_release.clear()

    for number, depth, seg in func.segs:
        a = acquire.search(seg)
        r = release.search(seg)
        r_end = close_paren(seg, r.start()) if r else 0
        arm = False
        if r:
            prefix = seg[:r.start()].rsplit(";", 1)[-1]
            arm = bool(re.search(r"\b(?:if|else)\b", prefix)
                       and BRACELESS_ARM.search(prefix))
        ends = bool(r and held_at is not None and depth <= held_at and not arm)
        late = bool(r and held_at is None and not a and took)
        if record:
            for c in IDENT_CALL.finditer(seg):
                held = held_at is not None
                if a and c.start() >= a.start():
                    held = True
                if ends and c.start() >= r.start():
                    # Calls in the release call's own arguments run
                    # before it, with the lock held.
                    held = r.start() < c.start() < r_end
                if late and c.start() >= r.start():
                    if c.start() == r.start():
                        flush(True)
                    held = r.start() < c.start() < r_end
                if c[1] in helpers:
                    held = False
                elif not held and took and not (r and c.start() == r.start()):
                    since_release.append((number, c[1]))
                    continue
                record_call(func, number, c[1], held)
        if r and held_at is None and not a and not took:
            stray_release = True
        if a and held_at is None:
            flush(False)
            held_at = depth
            took = True
        if r and held_at is not None and depth <= held_at and not arm:
            held_at = None
    flush(False)
    return held_at is not None, stray_release


def compile_lock_patterns(acquire_helpers, release_helpers):
    def alt(base, names):
        if not names:
            return re.compile(base)
        return re.compile(base + r"|\b(?:" + "|".join(sorted(names)) + r")\s*\(")
    return alt(BASE_ACQUIRE, acquire_helpers), alt(BASE_RELEASE, release_helpers)


def find_helpers(funcs):
    """A function that returns with the lock still held is an acquire
    helper (dispatch_lock_take); one that releases a lock it did not take
    is a release helper (dispatch_lock_release). Calls to either open or
    close a section in their caller. Repeated so a wrapper of a helper is
    found too. Function-like macros are scanned the same way, so a
    LOCK()/UNLOCK() macro pair is a helper pair."""
    acq, rel = set(NAMED_ACQUIRE), set(NAMED_RELEASE)
    for _ in range(8):
        acquire, release = compile_lock_patterns(acq, rel)
        new_acq, new_rel = set(acq), set(rel)
        for f in funcs:
            if f.name in acq or f.name in rel:
                continue
            held_end, stray = scan_body(f, acquire, release, (), False)
            if held_end:
                new_acq.add(f.name)
            if stray:
                new_rel.add(f.name)
        if (new_acq, new_rel) == (acq, rel):
            break
        acq, rel = new_acq, new_rel
    return acq, rel


def mark_sections(funcs):
    acq, rel = find_helpers(funcs)
    acquire, release = compile_lock_patterns(acq, rel)
    helpers = acq | rel
    for f in funcs:
        scan_body(f, acquire, release, helpers, True,
                  held_on_entry=f.name in rel and f.name not in acq)
    return acq, rel


# Generated weight tables (data only, ~3 MB each); see skipped().
GENERATED = re.compile(r"^ai_weights_(?:mlp|mlp_real|ppo)\.c$")


def skipped(rel):
    """Third-party libraries and the generated scheduler weight tables: no
    lock sections, and they are most of the bytes in the tree."""
    return rel.parts[:1] == ("lib",) or bool(GENERATED.match(rel.name))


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
    mark_sections(funcs)
    by_name = {}
    for f in funcs:
        by_name.setdefault(f.name, []).append(f)
    return funcs, by_name, call_locked_args


def resolve(by_name, paths, callee):
    """The definition in the first of paths that has one (a static
    shadows); else every non-static definition, and every static one in a
    header (a static inline helper is defined in each file that includes
    its header)."""
    defs = by_name.get(callee, ())
    for path in paths:
        same = [d for d in defs if d.path == path]
        if same:
            return same
    return [d for d in defs if not d.static or Path(d.path).suffix == ".h"]


def in_header(f):
    return f.is_macro or Path(f.path).suffix == ".h"


def reachable(funcs, by_name, call_locked_args):
    """Map each reachable function to the chain that first reached it.

    A macro or a header function is expanded or compiled in the .c file
    that uses it, so its callees resolve in its own file first, then in
    that .c file (the context), then globally; it is walked once per
    context."""
    chain = {}
    seen = set()
    queue = deque()

    def push(f, via, ctx):
        if f.name in STOP:
            return
        ctx = ctx if in_header(f) else f.path
        key = (id(f), ctx)
        if key in seen:
            return
        seen.add(key)
        chain.setdefault(id(f), via)
        queue.append((f, ctx, via))

    def paths(f, ctx):
        return [f.path, ctx] if ctx != f.path else [f.path]

    for f in funcs:
        for line, callee in f.sections:
            if callee in PRINTS:
                continue
            for d in resolve(by_name, [f.path], callee):
                push(d, [f"{f.name} (lock section, {f.path}:{line})", d.name],
                     f.path)
    for f in funcs:
        if f.name.endswith("_locked_cb"):
            push(f, [f"{f.name} (*_locked_cb)"], f.path)
    for path, name in call_locked_args:
        for d in resolve(by_name, [path], name):
            push(d, [f"{d.name} (slm_gpu_call_locked callback)"], path)
    while queue:
        f, ctx, via = queue.popleft()
        for _, callee in f.calls:
            for d in resolve(by_name, paths(f, ctx), callee):
                push(d, via + [d.name], ctx)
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
