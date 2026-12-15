#!/usr/bin/env python3
"""Audit: is the kernel's embedded e2e trace (runtime/src/mm/eviction_trace.bin)
the same access sequence the shipped models were trained on?

Training traces come from slm-os-page-sim scripts/generate_dataset.py: a fresh
WorkloadGenerator(seed) per (scenario, seed), seeds 42,123,456,789,1337.
The embedded blob comes from scripts/export_eviction_trace.py --seed 42: ONE
WorkloadGenerator(42) shared by all 8 scenarios in directory order.

Run with the page-sim venv:  <page-sim>/.venv/bin/python trace_overlap.py <page-sim> <slmos>
"""
import struct, sys, hashlib
sim, slmos = sys.argv[1], sys.argv[2]
sys.path.insert(0, sim)
from src.simulator.workload import WorkloadGenerator  # noqa: E402

def key(r):
    return (int(r.model_id), int(r.pool_type), int(r.access_pattern), int(r.layer_idx))

blob = open(f"{slmos}/runtime/src/mm/eviction_trace.bin", "rb").read()
n = struct.unpack("<I", blob[12:16])[0]
emb = {}
for i in range(n):
    e = blob[16 + 24 * i: 40 + 24 * i]
    name = e[:16].rstrip(b"\0").decode()
    cnt, off = struct.unpack("<II", e[16:24])
    recs = [(blob[off + 8 * a], blob[off + 8 * a + 1], blob[off + 8 * a + 2],
             struct.unpack("<i", blob[off + 8 * a + 4: off + 8 * a + 8])[0]) for a in range(cnt)]
    emb[name] = recs

seeds = [42, 123, 456, 789, 1337]
print(f"{'scenario':18} {'uses rng':8} {'distinct traces/5 seeds':24} {'embedded == training seed':28}")
for name in WorkloadGenerator.all_scenario_names():
    traces = {}
    for s in seeds:
        t = [key(r) for r in WorkloadGenerator(seed=s).generate_scenario(name)]
        traces[s] = t
    distinct = len({hashlib.sha256(repr(t).encode()).hexdigest() for t in traces.values()})
    same = [s for s in seeds if traces[s] == emb[name]]
    # rng use: does a different seed change the trace?
    print(f"{name:18} {('yes' if distinct > 1 else 'no'):8} {distinct:<24} {(','.join(map(str, same)) or 'none'):28}")
