"""Textual callee lookup for functions the call graph has no node for
(inlined static / static inline functions, and function-like macros).

calls_of(root, name, prefer_file) returns the calls written in the body of
the definition of `name` (a function definition in prefer_file, else a
static inline in kernel/include/ or a header beside prefer_file, else a
#define from the same places), or None when no definition is found there.
Definitions elsewhere (wolfSSL's per-port alternatives, for example) are
not followed."""
import os
import re

import sections as S

_INDEX = None
KW = S.KW


def _index(root):
    global _INDEX
    if _INDEX is not None:
        return _INDEX
    idx = {}
    for top in ('kernel',):
        for d, _, files in os.walk(os.path.join(root, top)):
            if '/tests' in d or '/lib/lwip/contrib' in d or '/lib/lwip/test' in d:
                continue
            for fn in files:
                if not fn.endswith(('.c', '.h')):
                    continue
                path = os.path.join(d, fn)
                rel = os.path.relpath(path, root)
                try:
                    src = open(path, errors='replace').read().split('\n')
                except OSError:
                    continue
                code = S.code_lines(src)
                for name, (a, b, body) in S.macros(code).items():
                    m = re.match(r'\s*#\s*define\s+\w+\(', code[a])
                    if m:
                        idx.setdefault(name, []).append((rel, 'macro', body, a + 1, b + 1))
                i = 0
                while i < len(code):
                    m = S.FNHDR.match(code[i]) or re.match(r'^([A-Za-z_]\w*)\s*\(', code[i])
                    if m and not code[i].startswith(('#', 'typedef')) and m.group(1) not in KW \
                            and not code[i].rstrip().endswith(';'):
                        # find the body that starts at/after this header
                        depth, start, end = 0, None, None
                        for j in range(i, min(i + 5000, len(code))):
                            for ch in code[j]:
                                if ch == '{':
                                    depth += 1
                                    if start is None:
                                        start = j
                                elif ch == '}':
                                    depth -= 1
                                    if start is not None and depth == 0:
                                        end = j
                                        break
                            if end is not None:
                                break
                            if start is None and code[j].rstrip().endswith(';'):
                                break
                        if start is not None and end is not None:
                            idx.setdefault(m.group(1), []).append((rel, 'fn', ' '.join(code[start:end + 1]), start + 1, end + 1))
                            i = end + 1
                            continue
                    i += 1
    _INDEX = idx
    return idx


def lookup(root, name, prefer_file):
    """(rel file, first line, last line, direct calls) of the definition of
    name, or None. Calls through a pointer (`p->f(`, `s.f(`) are left out:
    they are resolved by their indirect call site (see c_analysis.py)."""
    defs = _index(root).get(name)
    if not defs:
        return None
    here = os.path.dirname(prefer_file)

    def near(rel):
        return rel == prefer_file or rel.startswith('kernel/include/') or \
            (rel.endswith('.h') and os.path.dirname(rel) == here)
    pick = [d for d in defs if d[0] == prefer_file and d[1] == 'fn'] or \
           [d for d in defs if d[0].endswith('.h') and d[1] == 'fn' and near(d[0])] or \
           [d for d in defs if d[1] == 'macro' and (near(d[0]) or not re.search(r'wolfss[lh]', d[0]))]
    if not pick:
        return None
    rel, _, body, a, b = pick[0]
    out = []
    for c in S.CALL.findall(body):
        if c in KW or c == name or c in out:
            continue
        out.append(c)
    return rel, a, b, out


def calls_of(root, name, prefer_file):
    r = lookup(root, name, prefer_file)
    return None if r is None else r[3]
