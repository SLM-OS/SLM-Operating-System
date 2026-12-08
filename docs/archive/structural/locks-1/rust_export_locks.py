#!/usr/bin/env python3
"""For every #[no_mangle] Rust export, list the runtime locks it can reach
(Rust IR call graph, opt-level=0, vtables and constant tables expanded).

usage: rust_export_locks.py <rustcg.pkl> <exports.txt>
exports.txt: output of
  git grep -hA3 '#\\[no_mangle\\]' -- runtime/src
"""
import pickle, sys, re

pkl, exports_src = sys.argv[1], sys.argv[2]
g, defined_raw, D = pickle.load(open(pkl, 'rb'))
# demangled name -> raw symbols
byname = {}
for raw, d in D.items():
    byname.setdefault(d, set()).add(raw)
defined = {D[r] for r in defined_raw}
src = open(exports_src).read()
exports = sorted(set(re.findall(r'extern "C" fn (\w+)', src)))
P = 'slm_runtime::'
R = '__rustc[16f1505adc47261a]::'
ACQ = {
    'ALLOCATOR(LockedHeap,plain)': [R + '__rust_alloc', R + '__rust_dealloc', R + '__rust_realloc',
                                    R + '__rust_alloc_zeroed', P + 'ALLOCATOR'],
    'component::REGISTRY_LOCK(plain)': [P + 'component::registry::lock'],
    'inference::ENGINE_LOCK(plain)': [P + 'inference::engine::engine_lock'],
    'inference::OPS_LOCK(plain)': [P + 'inference::ops::ops_lock'],
    'loader::registry::LOCK(plain)': [P + 'loader::registry::SpinGuard::new'],
    'eviction::REGISTRY_LOCK(plain)': [P + 'mm::eviction::registry::SpinGuard::new'],
    'eviction::REGISTRY_LOCK(try)': [P + 'mm::eviction::registry::SpinGuard::try_new'],
    'eviction::STORE_LOCK(plain)': [P + 'mm::eviction::store::SpinGuard::new'],
    'model_mem::LOCK(irqsave)': [P + 'mm::model_mem::SpinGuard::new'],
    'weight_cache::LOCK(plain)': [P + 'mm::weight_cache::SpinGuard::new'],
    'MSG_ROUTER_LOCK(irqsave)': [P + 'msg_router::SpinGuard::new'],
    'sched::SCHED_LOCK(plain)': [P + 'sched::inference::SchedGuard::new'],
    'sched::SCRATCH_LOCK(yield-spin)': [P + 'sched::inference::ScratchGuard::new'],
    'xgb::STORE_LOCK(plain)': [P + 'sched::xgb::SpinGuard::new'],
    'slm::SLM_LOCK(plain)': [P + 'slm::registry::SpinGuard::new'],
    'slm::SESSION_LOCK(plain)': [P + 'slm::session::SpinGuard::new'],
}
target = {}
for lk, nodes in ACQ.items():
    for n in nodes:
        if n not in byname:
            print('# WARNING: acquisition node not in IR:', n)
        for raw in byname.get(n, ()):
            target[raw] = lk


def reach(name):
    seen = {r: None for r in byname[name]}
    st = list(seen)
    while st:
        n = st.pop()
        for t in g.get(n, ()):
            if t not in seen:
                seen[t] = n
                st.append(t)
    return seen


def chain(seen, n):
    out = []
    while n is not None:
        out.append(D.get(n, n).replace(P, ''))
        n = seen[n]
    return ' <- '.join(out)


missing = [e for e in exports if e not in defined]
print('# exports in source:', len(exports), ' defined in IR:', len(exports) - len(missing),
      ' not in IR (cfg-gated or test-only):', ' '.join(missing))
verbose = len(sys.argv) > 3
for e in exports:
    if e in missing:
        continue
    seen = reach(e)
    hits = sorted({target[n] for n in seen if n in target})
    print(e, '|', ', '.join(hits) if hits else '-')
    if verbose:
        for n in seen:
            if n in target:
                print('    ', target[n], ':', chain(seen, n))
