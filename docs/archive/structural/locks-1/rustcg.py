#!/usr/bin/env python3
"""Rust runtime call graph from opt-level=0 LLVM IR.

usage: rustcg.py <slm_runtime.ll> <out.pkl>

Nodes are the raw (mangled) symbols, so monomorphisations stay apart; the
pickle also holds D, raw symbol -> demangled name without the hash suffix,
for lookup and display. An edge is any @symbol referenced inside a function
body (calls, invokes, and function pointers stored, which over-approximates).
The lock acquisition nodes are listed in rust_rows.py / rust_export_locks.py."""
import re, sys, subprocess, collections, pickle
ll = sys.argv[1]; out = sys.argv[2]
DEF = re.compile(r'^define [^@]*@("?[^"(\s]+"?)\(')
REF = re.compile(r'@("[^"]+"|[\w.$]+)')
body = collections.defaultdict(set); cur = None; names = set()
GLOB = re.compile(r'^@("[^"]+"|[\w.$]+) = ')
gref = collections.defaultdict(set)
for line in open(ll, errors='replace'):
    mg = GLOB.match(line)
    if mg and cur is None:
        gname = mg.group(1).strip('"')
        for r in REF.findall(line[mg.end():]):
            gref[gname].add(r.strip('"'))
        continue
    m = DEF.match(line)
    if m:
        cur = m.group(1).strip('"'); names.add(cur); continue
    if cur is None: continue
    if line.startswith('}'):
        cur = None; continue
    for r in REF.findall(line):
        body[cur].add(r.strip('"'))
# A function that references a constant (vtable, fn-pointer table) is given
# edges to every symbol that constant references (one level, then recursive
# through nested constants).
def expand(r, seen):
    if r in seen: return
    seen.add(r)
    for x in gref.get(r, ()):
        expand(x, seen)
for f in list(body):
    extra = set()
    for r in list(body[f]):
        if r in gref:
            seen = set(); expand(r, seen); extra |= seen
    body[f] |= extra
allsyms = set(names) | {s for v in body.values() for s in v}
syms = sorted(allsyms)
dem = subprocess.run(['c++filt'], input='\n'.join(syms), capture_output=True, text=True).stdout.split('\n')
D = {}
for s, d in zip(syms, dem):
    D[s] = re.sub(r'::h[0-9a-f]{16}$', '', d)
# Nodes are the raw (mangled) symbols, so each monomorphization stays a
# separate node; D maps a symbol to its demangled name (hash dropped).
g = collections.defaultdict(set)
for f, refs in body.items():
    for r in refs:
        g[f].add(r)
defined = set(names)
pickle.dump((dict(g), defined, D), open(out, 'wb'))
print(len(defined), 'functions', sum(len(v) for v in g.values()), 'edges')
