#!/usr/bin/env python3
"""Print each C lock grep hit's enclosing function, its lock expression, the
extent of the locked section and the calls made inside it.

usage: sections.py <worktree> <lock regex> <unlock regex>

Extent: from the acquisition to the first unlock of the same lock expression
that lies in the acquisition's own block or an enclosing block (brace depth
not above the acquisition's, and no sibling block entered in between). Every
path from the acquisition that has not already returned passes that unlock,
so it is the last unlock on any path. Unlocks inside deeper branches (early
exits, a drop-and-retake around yield) do not end the section; calls in such
a window are kept in the section and read by hand. With no such unlock the
section runs to the last unlock anywhere in the function. Unlocks written through a macro of the same file (a
#define whose body unlocks the same lock, e.g. TASK_UNLOCK_IRQRESTORE) count.

A hit inside a #define (VALIDATE_FILE, TASK_LOCK_IRQSAVE) is a macro row:
the section is computed at every use site of the macro in the same file.

Output, one line per hit:
  file:line [fn] lock=<expr> end=<N | None | macro:<use>-<end>,... | wrap:<from>-<end>,...> calls=<c1,...>
  fn is '+'-joined for macro rows (one per use site) and wrapper rows.
  end=None: a comment hit, or no unlock anywhere in the function.

Acquire wrappers: when the function can return holding the lock (no unlock
on some return path; such returns are listed as ^<line>), the row becomes
end=wrap:...: the wrapper's own window, then one range per call site in the
same file (by name, or through a macro that calls it), each running to that
caller's last unlock on any path. Functions of the file that unlock the lock
(rq_unlock_irqrestore, ...) count as unlocks."""
import os
import re
import subprocess
import sys

KW = set('if for while switch return sizeof defined case do else'.split())
_CALL = re.compile(r'\b([A-Za-z_]\w*)\s*\(')


class _Calls:
    """CALL.findall(text): direct calls only; `p->f(` and `s.f(` (calls
    through a pointer, resolved by their indirect call site) are left out."""
    @staticmethod
    def findall(text):
        out = []
        for m in _CALL.finditer(text):
            pre = text[:m.start()].rstrip()
            if pre.endswith(('->', '.')):
                continue
            out.append(m.group(1))
        return out


CALL = _Calls()
SKIP = re.compile(r'^(spin_(un)?lock|spin_trylock|irq_save|irq_restore|SPINLOCK_AT)')


def strip(line):
    line = re.sub(r'"(\\.|[^"\\])*"', '""', line)
    line = re.sub(r"'(\\.|[^'\\])*'", "''", line)
    return re.sub(r'//.*', '', line)


def code_lines(src):
    """Source with /* */ comments, strings and // comments blanked."""
    out, inc = [], False
    for l in src:
        s = ''
        i = 0
        while i < len(l):
            if inc:
                j = l.find('*/', i)
                if j < 0:
                    i = len(l)
                else:
                    inc = False
                    i = j + 2
            else:
                j = l.find('/*', i)
                if j < 0:
                    s += l[i:]
                    i = len(l)
                else:
                    s += l[i:j]
                    inc = True
                    i = j + 2
        out.append(strip(s))
    return out


FNHDR = re.compile(r'^[A-Za-z_][\w\s\*]*?\b(\w+)\s*\(')


def enclosing(code, ln):
    """(name, header index, body start index, body end index) of the function containing line ln (1-based)."""
    for i in range(ln - 1, -1, -1):
        m = FNHDR.match(code[i])
        if m and not code[i].startswith(('#', 'typedef')) and m.group(1) not in KW \
                and not code[i].rstrip().endswith(';'):
            # body: first '{' at or after the header
            depth, start = 0, None
            for j in range(i, len(code)):
                for ch in code[j]:
                    if ch == '{':
                        depth += 1
                        if start is None:
                            start = j
                    elif ch == '}':
                        depth -= 1
                        if start is not None and depth == 0:
                            if start <= ln - 1 <= j:
                                return m.group(1), i, start, j
                            return None
                if start is None and code[j].rstrip().endswith(';'):
                    break
            return None
    return None


def norm(s):
    return re.sub(r'\s+', '', s)


def lock_expr(code, ln):
    txt = ''.join(code[ln - 1:ln + 2])
    m = re.search(r'spin_lock(?:_irqsave)?\s*\(((?:[^()]|\([^()]*\))*)\)', txt)
    return m.group(1).strip() if m else '?'


def macros(code):
    """name -> (first index, last index, body text) for every #define."""
    out = {}
    i = 0
    while i < len(code):
        m = re.match(r'\s*#\s*define\s+(\w+)', code[i])
        if m:
            j = i
            while code[j].rstrip().endswith('\\') and j + 1 < len(code):
                j += 1
            out[m.group(1)] = (i, j, ' '.join(code[i:j + 1]))
            i = j + 1
        else:
            i += 1
    return out


def section(code, start_idx, body_end, lock, unlockpat, lockpat, unl_macros, lock_macros):
    """Return (end line 1-based or None, calls) for an acquisition at start_idx."""
    L = norm(lock)
    boundary = body_end

    def is_unlock(j):
        # The unlock's argument list is read from line j, and from the next
        # line only when the call's parentheses are still open at the end
        # of line j (an argument list split across lines). Reading the next
        # line unconditionally would take an inner unlock followed by the
        # outer one as the outer unlock, one line early.
        for m in re.finditer(unlockpat, code[j]):
            t = code[j][m.start():]
            if t.count('(') > t.count(')') and j + 1 <= boundary:
                t += code[j + 1]
            if L in norm(t):
                return True
        return any(re.search(r'\b%s\s*\(' % m, code[j]) for m in unl_macros)

    # Brace depth at the start of each line, relative to the acquisition line.
    depth = 0
    mind = 0
    end = None
    last_any = None
    for j in range(start_idx, boundary + 1):
        if j > start_idx and is_unlock(j):
            last_any = j
            if depth <= 0 and depth <= mind:
                # An unlock in the acquisition's own block (or an enclosing
                # one), with no sibling block in between: every path from
                # the acquisition that has not returned passes it.
                end = j
                break
        for ch in code[j]:
            if ch == '{':
                depth += 1
            elif ch == '}':
                depth -= 1
                mind = min(mind, depth)
    if end is None:
        # No dominating unlock: the section runs to the last unlock in the
        # function (or holds to the end: end=None).
        end = last_any
    # Returns inside the window that leave holding the lock: no unlock
    # between the start of the return's own block and the return.
    held = []
    stop = end if end is not None else boundary
    for r in range(start_idx + 1, stop + 1):
        if not re.search(r'\breturn\b', code[r]):
            continue
        # Walk back to the acquisition. An unlock counts when it is in the
        # return's own block or an enclosing one (not inside a sibling block
        # that closed before the return), or earlier on the return's line.
        unlocked = False
        if is_unlock(r) and min((m.start() for m in re.finditer(unlockpat, code[r])), default=1 << 30) < \
                code[r].find('return'):
            unlocked = True
        d = 0
        mind = 0
        for j in range(r - 1, start_idx, -1):
            if is_unlock(j) and d <= mind:
                unlocked = True
                break
            d += code[j].count('}') - code[j].count('{')
            mind = min(mind, d)
        if not unlocked:
            held.append(r + 1)
    calls = []
    last = end if end is not None else boundary
    for j in range(start_idx, last + 1):
        for c in CALL.findall(code[j]):
            if c not in KW and not SKIP.match(c) and c not in unl_macros and c not in calls:
                calls.append(c)
    return (end + 1 if end is not None else None), calls, held


def fn_bodies(code):
    """name -> (header index, body end index) for each function definition."""
    out = {}
    i = 0
    while i < len(code):
        m = FNHDR.match(code[i])
        if m and not code[i].startswith(('#', 'typedef')) and m.group(1) not in KW \
                and not code[i].rstrip().endswith(';'):
            e = enclosing(code, i + 2) if i + 1 < len(code) else None
            depth, start, end = 0, None, None
            for j in range(i, len(code)):
                for ch in code[j]:
                    if ch == '{':
                        depth += 1
                        start = j if start is None else start
                    elif ch == '}':
                        depth -= 1
                        if start is not None and depth == 0:
                            end = j
                            break
                if end is not None or (start is None and code[j].rstrip().endswith(';')):
                    break
            if start is not None and end is not None:
                out[m.group(1)] = (i, end)
                i = end + 1
                continue
        i += 1
    return out


def main():
    root, pat, unlockpat = sys.argv[1:4]
    # Either unlock primitive ends a section of the same lock expression
    # (schedule() takes the run-queue lock masked and releases it with
    # rq_unlock_irqrestore).
    unlockpat = r'\bspin_unlock(_irqrestore)?\s*\('
    lockpat = r'\bspin_lock(_irqsave)?\s*\('
    out = subprocess.run(['git', '-C', root, 'grep', '-nE', pat, '--', 'kernel', ':!kernel/tests'],
                         capture_output=True, text=True).stdout
    cache = {}
    for line in out.splitlines():
        f, ln, txt = line.split(':', 2)
        ln = int(ln)
        if f not in cache:
            src = open(os.path.join(root, f)).read().split('\n')
            code = code_lines(src)
            cache[f] = (src, code, macros(code))
        src, code, mac = cache[f]
        lock = lock_expr(code, ln) if code[ln - 1].strip() else '?'
        if not re.search(pat, code[ln - 1]):
            # hit is in a comment
            enc = enclosing(code, ln)
            print('%s:%d [%s] lock=%s end=None calls=' % (f, ln, enc[0] if enc else '?', lock_expr(src, ln)))
            continue
        L = norm(lock)
        bodies = fn_bodies(code)
        unl_macros = [n for n, (_, _, b) in mac.items() if re.search(unlockpat, b) and L in norm(b)]
        unl_macros += [n for n, (a, b) in bodies.items()
                       if not (a <= ln - 1 <= b) and any(re.search(unlockpat, code[j]) for j in range(a, b + 1))
                       and L in norm(''.join(code[a:b + 1]))]
        lock_macros = [n for n, (_, _, b) in mac.items() if re.search(lockpat, b) and L in norm(b)]
        inmac = [n for n, (a, b, _) in mac.items() if a <= ln - 1 <= b]
        if inmac:
            name = inmac[0]
            a, b, _ = mac[name]
            uses = [j for j in range(len(code)) if not (a <= j <= b)
                    and re.search(r'\b%s\s*\(' % name, code[j]) and not code[j].lstrip().startswith('#')]
            fns, ends, calls = [], [], []
            for u in uses:
                enc = enclosing(code, u + 1)
                if not enc:
                    continue
                e, c, _ = section(code, u, enc[3], lock, unlockpat, lockpat,
                                  [m for m in unl_macros if m != name], [m for m in lock_macros if m != name])
                fns.append(enc[0])
                ends.append('%d-%s' % (u + 1, e))
                calls += [x for x in c if x not in calls and x != name]
            print('%s:%d [%s] lock=%s end=macro:%s calls=%s' % (f, ln, '+'.join(fns) or '?', lock,
                                                                ','.join(ends) or 'none', ','.join(calls)))
            continue
        enc = enclosing(code, ln)
        if not enc:
            print('%s:%d [?] lock=%s end=None calls=' % (f, ln, lock))
            continue
        e, calls, held = section(code, ln - 1, enc[3], lock, unlockpat, lockpat, unl_macros, lock_macros)
        if e is None or held:
            # The function returns holding the lock (an acquire wrapper such
            # as rq_lock_irqsave_l, dispatch_lock_acquire, block_on_queue):
            # the section continues in each caller in this file, from the
            # call to the caller's own last unlock on any path. Callers are
            # found by the wrapper's name and by any macro that calls it.
            names = [enc[0]] + [n for n, (_, _, b) in mac.items() if re.search(r'\b%s\s*\(' % enc[0], b)]
            fns, ends = [enc[0]], ['%d-%s' % (ln, e if e is not None else enc[3] + 1) +
                                   (''.join('^%d' % h for h in held))]
            for u in range(len(code)):
                if enc[1] <= u <= enc[3] or code[u].lstrip().startswith('#'):
                    continue
                if not any(re.search(r'\b%s\s*\(' % n, code[u]) for n in names):
                    continue
                cenc = enclosing(code, u + 1)
                if not cenc or cenc[0] in names:
                    continue
                ce, cc, ch = section(code, u, cenc[3], lock, unlockpat, lockpat,
                                     [m for m in unl_macros if m not in names], lock_macros)
                fns.append(cenc[0])
                ends.append('%d-%s' % (u + 1, ce) + ''.join('^%d' % h for h in ch))
                calls += [x for x in cc if x not in calls and x not in names]
            print('%s:%d [%s] lock=%s end=wrap:%s calls=%s' % (f, ln, '+'.join(fns), lock,
                                                               ','.join(ends), ','.join(calls)))
            continue
        print('%s:%d [%s] lock=%s end=%s calls=%s' % (f, ln, enc[0], lock, e, ','.join(calls)))


if __name__ == '__main__':
    main()
