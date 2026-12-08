#!/usr/bin/env python3
"""Per-row facts for the Rust lock rows (grep G3 and G4).

usage: rust_rows.py <worktree> <rustcg.pkl> <hits.txt>
hits.txt: 'file:line:text' lines (git grep -n output).

For each hit prints: enclosing fn, whether it is inside a #[cfg(test)]
module, the IRQs-off exports (IRQS_OFF below, from the C-side analysis)
whose Rust call graph reaches the enclosing fn, and the runtime locks the
enclosing fn itself can reach."""
import sys, re, os, pickle
sys.path.insert(0, os.path.dirname(__file__))
root, pkl, hits = sys.argv[1], sys.argv[2], sys.argv[3]
g, defined_raw, D = pickle.load(open(pkl, 'rb'))
byname = {}
for raw, d in D.items():
    byname.setdefault(d, set()).add(raw)

# Exports the C call graph reaches from an IRQs-off context (isr2-*.txt and
# the verified in-section call of scheduler_add_task in ipc.c).
IRQS_OFF = {
    'rust_sched_xgb_predict': 'timer ISR / hailo MSI ISR / lwIP on_accept / ipc queue->lock (scheduler_add_task -> ai_xgb_assign_cpu)',
    'msg_router_publish_nowait': 'timer ISR (ai_assign_cpu_common -> admin_telemetry_record_ai_decision); net_poll telemetry pump',
    'msg_router_ack': 'net_poll (tcp_telemetry_server_poll); EL0 SYS_RECV',
    'msg_router_receive': 'net_poll (tcp_telemetry_server_poll); EL0 SYS_RECV',
    'msg_router_publish': 'EL0 SYS_SEND',
    'msg_router_unsubscribe_all': 'schedule() zombie reap -> task_destroy_gen -> component_task_cleanup (caller IRQ state)',
    'component_get_info': 'schedule() zombie reap -> task_destroy_gen -> component_task_cleanup (caller IRQ state)',
    'component_set_state': 'schedule() zombie reap -> task_destroy_gen -> component_task_cleanup (caller IRQ state)',
    'rust_eviction_get_stats': 'net_poll (admin_telemetry_periodic_pump)',
    'rust_infer': 'EL0 SYS_INFER (syscalls run with DAIF.I=1)',
    'rust_model_touch': 'EL0 SYS_TOUCH_BLOCK',
}
P = 'slm_runtime::'
R = '__rustc[16f1505adc47261a]::'
ACQ = {
    'ALLOCATOR': [R + '__rust_alloc', R + '__rust_dealloc', R + '__rust_realloc', R + '__rust_alloc_zeroed', P + 'ALLOCATOR'],
    'component::REGISTRY_LOCK': [P + 'component::registry::lock'],
    'ENGINE_LOCK': [P + 'inference::engine::engine_lock'],
    'OPS_LOCK': [P + 'inference::ops::ops_lock'],
    'loader::LOCK': [P + 'loader::registry::SpinGuard::new'],
    'eviction::REGISTRY_LOCK': [P + 'mm::eviction::registry::SpinGuard::new'],
    'eviction::REGISTRY_LOCK(try)': [P + 'mm::eviction::registry::SpinGuard::try_new'],
    'eviction::STORE_LOCK': [P + 'mm::eviction::store::SpinGuard::new'],
    'model_mem::LOCK(irqsave)': [P + 'mm::model_mem::SpinGuard::new'],
    'weight_cache::LOCK': [P + 'mm::weight_cache::SpinGuard::new'],
    'MSG_ROUTER_LOCK(irqsave)': [P + 'msg_router::SpinGuard::new'],
    'SCHED_LOCK': [P + 'sched::inference::SchedGuard::new'],
    'SCRATCH_LOCK': [P + 'sched::inference::ScratchGuard::new'],
    'xgb::STORE_LOCK': [P + 'sched::xgb::SpinGuard::new'],
    'SLM_LOCK': [P + 'slm::registry::SpinGuard::new'],
    'SESSION_LOCK': [P + 'slm::session::SpinGuard::new'],
}
target = {}
for lk, ns in ACQ.items():
    for n in ns:
        for raw in byname.get(n, ()):
            target[raw] = lk


def reach(raws):
    seen = set(raws)
    st = list(raws)
    while st:
        n = st.pop()
        for t in g.get(n, ()):
            if t not in seen:
                seen.add(t)
                st.append(t)
    return seen


off_reach = {e: reach(byname.get(e, ())) for e in IRQS_OFF}

FN = re.compile(r'^\s*(?:pub(?:\([^)]*\))?\s+)?(?:const\s+)?(?:unsafe\s+)?(?:extern\s+"C"\s+)?fn\s+(\w+)')
IMPL = re.compile(r'^\s*impl(?:<[^>]*>)?\s+(?:[\w:<>]+\s+for\s+)?(\w+)')


def test_ranges(lines):
    out = []
    for i, l in enumerate(lines):
        if l.strip().startswith('#[cfg(test)]'):
            j = i + 1
            while j < len(lines) and lines[j].strip().startswith('#['):
                j += 1
            if j < len(lines) and re.match(r'\s*(pub\s+)?mod\s+\w+\s*\{', lines[j]):
                depth = 0
                for k in range(j, len(lines)):
                    depth += lines[k].count('{') - lines[k].count('}')
                    if depth == 0:
                        out.append((j + 1, k + 1))
                        break
            elif j < len(lines) and FN.match(lines[j]):
                depth = 0
                started = False
                for k in range(j, len(lines)):
                    depth += lines[k].count('{') - lines[k].count('}')
                    if '{' in lines[k]:
                        started = True
                    if started and depth == 0:
                        out.append((j + 1, k + 1))
                        break
    return out


def modpath(f):
    p = f[len('runtime/src/'):-3].split('/')
    if p[-1] in ('lib', 'mod'):
        p = p[:-1]
    return P + '::'.join(p) + ('::' if p else '')


cache = {}
for line in open(hits):
    f, ln, txt = line.rstrip('\n').split(':', 2)
    ln = int(ln)
    if f not in cache:
        L = open(os.path.join(root, f)).read().split('\n')
        cache[f] = (L, test_ranges(L))
    L, tr = cache[f]
    fn = '?'
    for i in range(ln - 1, -1, -1):
        m = FN.match(L[i])
        if m:
            fn = m.group(1)
            break
    is_test = any(a <= ln <= b for a, b in tr)
    mp = modpath(f)
    raws = [r for d, rs in byname.items() if ((d.startswith(mp) and (d.endswith('::' + fn) or d == mp + fn)
            and '{{closure}}' not in d) or d == fn) for r in rs]
    offs = sorted(e for e in IRQS_OFF if any(r in off_reach[e] for r in raws))
    locks = sorted({target[n] for n in reach(raws) if n in target}) if raws else []
    print('%s:%d | fn=%s | test=%s | irqs_off_callers=%s | fn_reaches=%s | ir_nodes=%d'
          % (f, ln, fn, 'yes' if is_test else 'no', ','.join(offs) or '-', ','.join(locks) or '-', len(raws)))
