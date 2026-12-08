#!/usr/bin/env python3
"""Load gcc -fcallgraph-info .ci files from one or more build dirs into one
call graph and answer reachability queries.

Static functions that share a name across files are keyed file::name and
edges inside a file resolve to the local definition."""
import re, os, sys, collections

NODE = re.compile(r'node: \{ title: "([^"]+)" label: "([^"\\]+)\\n([^:"]+):(\d+):\d+"( shape : ellipse)?')
EDGE = re.compile(r'edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"(?: label: "([^"]*)")?')

# After load(): function key -> set of 'file:line' indirect call sites
# (gcc's "__indirect_call" placeholder edges, labelled with the call site).
INDIRECT_SITES = {}
# After load(): keys of non-static (global) functions.
GLOBAL_KEYS = set()

def _rel(path):
    rel = path.split('/kernel/', 1)
    return ('kernel/' + rel[1]) if len(rel) == 2 else path

def _norm(title, path=None):
    """gcc titles a static function 'ABSPATH:name'; a global just 'name'."""
    if ':' in title:
        p, n = title.rsplit(':', 1)
        return n, _rel(p)
    return title, (_rel(path) if path else None)

def load(dirs):
    defs = collections.defaultdict(set)     # name -> {file}
    raw_edges = []                          # (src title, dst title)
    titles = {}                             # title -> (name, file)
    for d in dirs:
        for root, _, files in os.walk(d):
            for f in files:
                if not f.endswith('.ci') or 'CompilerId' in root:
                    continue
                txt = open(os.path.join(root, f), errors='replace').read()
                for m in NODE.finditer(txt):
                    title, _, path, _, ext = m.groups()
                    if not ext:
                        n, p = _norm(title, path)
                        defs[n].add(p)
                        titles[title] = (n, p)
                for m in EDGE.finditer(txt):
                    raw_edges.append((m.group(1), m.group(2), m.group(3) or ''))
    dup = {n for n, fs in defs.items() if len(fs) > 1}
    def key(title):
        if title in titles:
            n, p = titles[title]
        else:
            n, p = _norm(title)
        if n in dup and p:
            return p + '::' + n
        return n
    g = collections.defaultdict(set)
    INDIRECT_SITES.clear()
    GLOBAL_KEYS.clear()
    GLOBAL_KEYS.update(key(t) for t in titles if ':' not in t)
    for s_, t, lab in raw_edges:
        if t == '__indirect_call':
            site = ':'.join(_rel(lab).split(':')[:2]) if lab else '?'
            INDIRECT_SITES.setdefault(key(s_), set()).add(site)
            continue
        g[key(s_)].add(key(t))
    allkeys = set()
    for n, fs in defs.items():
        if n in dup:
            for f in fs: allkeys.add(f + '::' + n)
        else:
            allkeys.add(n)
    return g, defs, dup, allkeys

def reach(g, roots, stop=()):
    # Breadth-first, roots and successors in sorted order: the reachable
    # set is the same as any traversal's, and the parent recorded for each
    # node (the witness path printed by path()) is a shortest path chosen
    # deterministically, so re-runs give byte-identical output.
    seen = {}
    queue = collections.deque()
    for r in sorted(set(roots)):
        if r not in seen:
            seen[r] = None
            queue.append(r)
    while queue:
        n = queue.popleft()
        if n in stop: continue
        for t in sorted(g.get(n, ())):
            if t not in seen:
                seen[t] = n
                queue.append(t)
    return seen

def path(seen, n):
    out = []
    while n is not None:
        out.append(n); n = seen[n]
    return ' <- '.join(out)
