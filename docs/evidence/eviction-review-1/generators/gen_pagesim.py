#!/usr/bin/env python3
"""In-distribution instances: slm-os-page-sim's own scenario generators (the family the
shipped models were trained on), at seeds the training never used and with seed-driven
parameter jitter.

Six of page-sim's eight generators draw no random numbers (single_inference, hot_swap,
burst_load, mixed_priority, adversarial, multimodel_skew: audit/trace_overlap.txt), so a
new seed alone reproduces the training trace exactly. Each instance therefore also draws
the generator's own keyword parameters from a neighbourhood of the defaults, with
`random.Random(f"{scenario}/{seed}")`. An instance whose access records equal a training
trace (default parameters, training seeds 42, 123, 456, 789, 1337) or an earlier instance
of the same scenario is redrawn from the same stream, so every instance is distinct and
unseen (eviction-review-1 critic round 1: mixed_priority had collapsed to 4 distinct
traces). The access sequence comes from page-sim's code;
records are encoded exactly as scripts/export_eviction_trace.py encodes them (labels
included: these traces carry page-sim's access_pattern labels, as the e2e bench does).

Also writes `train-exact`: the 8 scenarios of the kernel's embedded e2e blob (seed 42),
which audit/trace_overlap.txt shows are byte-identical to training traces for 6 of 8.

Usage (page-sim venv):  <page-sim>/.venv/bin/python gen_pagesim.py <page-sim> <out_dir> [--seeds 2001-2010]
Cache: weight 64 blocks + workspace 32 blocks (the e2e bench's 128 MB / 64 MB pools).
"""
import argparse, hashlib, json, os, random, sys
here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, here)
import evt1  # noqa: E402

SCEN = ["single_inference", "multi_model", "hot_swap", "burst_load", "mixed_priority",
        "gpu_contention", "adversarial", "multimodel_skew"]
# Rows the training split held out (slm-os-page-sim src/training/dataset.py TEST_SCENARIOS).
HELD_OUT = {"hot_swap", "gpu_contention"}


def jitter(name, r, MODELS):
    m = MODELS
    pick = lambda keys: m[r.choice(keys)]
    if name == "single_inference":
        return dict(model=pick(["small", "medium", "large", "attn"]),
                    num_inferences=r.randint(6, 14), ticks_per_layer=r.randint(3, 7))
    if name == "multi_model":
        ks = r.sample(["tiny", "small", "medium", "large", "attn"], 3)
        return dict(models=[m[k] for k in ks], num_inferences_each=r.randint(3, 7),
                    interleave_ticks=r.randint(2, 5))
    if name == "hot_swap":
        a, b = r.sample(["small", "medium", "large", "attn"], 2)
        return dict(model_old=m[a], model_new=m[b], swap_tick=r.randint(3000, 7000),
                    warmup_inferences=r.randint(3, 7), post_swap_inferences=r.randint(3, 7))
    if name == "burst_load":
        return dict(model=pick(["tiny", "small", "medium"]), burst_size=r.randint(10, 30),
                    burst_interval=r.randint(60, 140), num_bursts=r.randint(6, 14),
                    baseline_inferences=r.randint(2, 4))
    if name in ("mixed_priority", "gpu_contention"):
        return dict(num_inferences=r.randint(3, 14))
    if name == "adversarial":
        return dict(pool_size=r.randint(64, 96), num_accesses=r.randint(4000, 6000))
    if name == "multimodel_skew":
        return dict(rounds=r.randint(30, 50), hot_blocks=r.randint(16, 32),
                    reuse_reps=r.randint(2, 3), cold_per_round=r.randint(32, 64))
    raise ValueError(name)


def enc(reqs):
    return [(int(q.model_id) & 0xFF, int(q.pool_type) & 0xFF, int(q.access_pattern) & 0xFF,
             int(q.layer_idx)) for q in reqs]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("pagesim")
    ap.add_argument("out")
    ap.add_argument("--seeds", default="2001-2010")
    a = ap.parse_args()
    sys.path.insert(0, a.pagesim)
    from src.simulator.workload import WorkloadGenerator, MODELS
    lo, hi = map(int, a.seeds.split("-"))
    os.makedirs(a.out, exist_ok=True)
    index = []
    TRAIN_SEEDS = (42, 123, 456, 789, 1337)
    digest = lambda reqs: hashlib.sha256(repr(enc(reqs)).encode()).hexdigest()
    for name in SCEN:
        seen = {digest(WorkloadGenerator(seed=s).generate_scenario(name)) for s in TRAIN_SEEDS}
        for seed in range(lo, hi + 1):
            r = random.Random(f"{name}/{seed}")
            for draw in range(1, 201):
                kw = jitter(name, r, MODELS)
                reqs = WorkloadGenerator(seed=seed).generate_scenario(name, **kw)
                h = digest(reqs)
                if h not in seen:
                    break
            else:
                raise SystemExit(f"{name} seed {seed}: no new instance in 200 draws")
            seen.add(h)
            path = os.path.join(a.out, f"{name}_s{seed}.evt")
            evt1.write(path, seed, [(name[:15], enc(reqs))])
            desc = {k: (v.name if hasattr(v, "name") else
                        [x.name for x in v] if isinstance(v, list) else v) for k, v in kw.items()}
            index.append({"file": os.path.basename(path), "family": "pagesim", "point": name,
                          "seed": seed, "draw": draw, "params": desc, "accesses": len(reqs),
                          "records_sha256": h,
                          "weight_blocks": 64, "workspace_blocks": 32,
                          "split": "id-heldout-scenario" if name in HELD_OUT else "id-new-instance"})
    json.dump(index, open(os.path.join(a.out, "index.json"), "w"), indent=1)
    print(f"wrote {len(index)} traces to {a.out}")


if __name__ == "__main__":
    main()
