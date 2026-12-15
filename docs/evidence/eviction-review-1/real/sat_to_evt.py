#!/usr/bin/env python3
"""Turn `slm trace save` recordings (SAT1) into EVT1 replay traces.

SAT1 (kernel/src/slm_shell.c): "SAT1", u32 version, u32 record size (16),
u32 reserved, u64 records, u64 dropped, then records
{kind u8, pad u8, layer i16, len u32, offset u64} (little-endian).
kind 0 weight read (offset in the model file image), 1/2 K/V append,
3/4 K/V attention view (offset in the FP16 K or V array).

Block mapping (model_mem's unit is a 2 MB block):
  weights -> model_id 1, pool 0 (weight), layer_idx = offset // 2 MiB, one
             access per block the byte range touches, in address order;
  K       -> model_id 2, pool 1 (workspace), layer_idx = K byte offset // 2 MiB;
  V       -> model_id 3, pool 1, likewise.
A run of accesses to the same block in a row is collapsed to one (a block
already resident cannot fault again before another block is touched).

For each trace and cache fraction one EVT1 file is written (the same records;
the results are keyed by file) with an index.json entry: weight_blocks = ceil(f * distinct weight blocks),
workspace_blocks = ceil(f * distinct KV blocks) (at least 1).

usage: sat_to_evt.py <out dir> <name>=<file.sat> ... [--fractions 0.25,0.5,0.75,0.9]
"""
import json, math, os, struct, sys

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, "..", "generators"))
import evt1  # noqa: E402

BLOCK = 2 * 1024 * 1024
KEY = {0: (1, 0), 1: (2, 1), 3: (2, 1), 2: (3, 1), 4: (3, 1)}


def read_sat(path):
    b = open(path, "rb").read()
    if b[:4] != b"SAT1":
        raise SystemExit(f"{path}: not a SAT1 file")
    ver, rsz, _r, n, dropped = struct.unpack("<IIIQQ", b[4:32])
    if ver != 1 or rsz != 16 or len(b) != 32 + 16 * n:
        raise SystemExit(f"{path}: bad header or length (v{ver}, {rsz} B, n={n}, {len(b)} B)")
    recs = [struct.unpack("<BBhIQ", b[32 + 16 * i: 48 + 16 * i]) for i in range(n)]
    return [(k, l, ln, off) for (k, _p, l, ln, off) in recs], dropped


def to_records(sat):
    out = []
    for kind, _layer, ln, off in sat:
        model, pool = KEY[kind]
        if ln == 0:
            continue
        for blk in range(off // BLOCK, (off + ln - 1) // BLOCK + 1):
            r = (model, pool, 0, blk)
            if not out or out[-1] != r:
                out.append(r)
    return out


def main(argv):
    fr = [0.25, 0.5, 0.75, 0.9]
    if "--fractions" in argv:
        i = argv.index("--fractions")
        fr = [float(x) for x in argv[i + 1].split(",")]
        argv = argv[:i] + argv[i + 2:]
    outdir, pairs = argv[0], argv[1:]
    os.makedirs(outdir, exist_ok=True)
    index, summary = [], []
    for pair in pairs:
        name, path = pair.split("=", 1)
        sat, dropped = read_sat(path)
        if dropped:
            raise SystemExit(f"{path}: {dropped} records were dropped; re-record with a larger buffer")
        recs = to_records(sat)
        w = {r for r in recs if r[1] == 0}
        kv = {r for r in recs if r[1] == 1}
        kinds = {k: sum(1 for s in sat if s[0] == k) for k in range(5)}
        summary.append({"name": name, "sat": os.path.basename(path), "sat_records": len(sat),
                        "by_kind": kinds, "accesses": len(recs),
                        "distinct_weight_blocks": len(w), "distinct_kv_blocks": len(kv)})
        for f in fr:
            fn = f"{name}_f{round(f * 100):02d}.evt"  # one file per fraction: results are keyed by file
            evt1.write(os.path.join(outdir, fn), 0, [(name[:15], recs)])
            index.append({"file": fn, "point": f"{name}@{f}", "family": "real", "param": name, "split": "ood-real",
                          "fraction": f, "seed": 1,
                          "weight_blocks": max(1, math.ceil(f * len(w))),
                          "workspace_blocks": max(1, math.ceil(f * len(kv)))})
    json.dump(index, open(os.path.join(outdir, "index.json"), "w"), indent=1)
    json.dump(summary, open(os.path.join(outdir, "summary.json"), "w"), indent=1)
    for s in summary:
        print(json.dumps(s))


if __name__ == "__main__":
    main(sys.argv[1:])
