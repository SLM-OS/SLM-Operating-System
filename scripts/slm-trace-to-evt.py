#!/usr/bin/env python3
"""Turn a `slm trace save` recording (SAT1) into an EVT1 replay trace.

usage: slm-trace-to-evt.py <in.sat> <out.evt> [--name NAME] [--weights-only]

SAT1 (kernel/src/slm_shell.c, slm_trace_save): "SAT1", u32 version, u32 record
size (16), u32 reserved, u64 records, u64 dropped, then records {kind u8,
model u8, layer i16, len u32, offset u64}, little-endian. kind 0 is a weight
read (offset in the model file), 1/2 a K/V append, 3/4 a K/V view (offset in
the FP16 K or V array). `model` is the registry slot in version 2 (kernels
built with WEIGHT_PAGER=ON); version 1 has 0 there, whatever the model was.

EVT1 (runtime/src/mm/weight_cache.rs): one scenario of {model_id u8, pool u8,
access_pattern u8, pad u8, layer_idx i32}, where layer_idx is a 2 MB block:
  weights  pool 0, layer_idx = block of the file
  K        pool 1, layer_idx = block of the K array
  V        pool 1, layer_idx = 0x4000 + block of the V array
A range touches its blocks in address order. In each pool, an access to the
same block as that pool's last one is left out: `slm pager` counts the same
way, so its accesses are the pool 0 records here, one for one.

KV blocks of two sessions on one model get the same key: SAT1 has no session.
"""

import argparse
import os
import struct
import sys

BLOCK = 2 * 1024 * 1024
V_BASE = 0x4000


def read_sat(path):
    """(version, [(kind, model, layer, len, offset)], dropped)"""
    with open(path, "rb") as f:
        b = f.read()
    if len(b) < 32 or b[:4] != b"SAT1":
        raise ValueError(f"{path}: not a SAT1 file")
    version, size, _, n, dropped = struct.unpack_from("<IIIQQ", b, 4)
    if version not in (1, 2) or size != 16:
        raise ValueError(f"{path}: version {version}, {size}-byte records: not supported")
    if len(b) != 32 + 16 * n:
        raise ValueError(f"{path}: {len(b)} bytes, but the header says {n} records")
    recs = list(struct.iter_unpack("<BBhIQ", b[32:]))
    if version == 1:
        recs = [(k, 0, layer, ln, off) for k, _, layer, ln, off in recs]
    return version, recs, dropped


def convert(recs, weights_only=False):
    """[(model_id, pool, access_pattern, layer_idx)]"""
    out = []
    last = {}
    for kind, model, _, ln, off in recs:
        if kind > 4:
            raise ValueError(f"record kind {kind}")
        pool = 0 if kind == 0 else 1
        if ln == 0 or (pool and weights_only):
            continue
        base = V_BASE if kind in (2, 4) else 0
        for block in range(off // BLOCK, (off + ln - 1) // BLOCK + 1):
            if block >= V_BASE:
                raise ValueError(f"block {block} does not fit in EVT1's layer_idx")
            key = (model, pool, 0, base + block)
            if last.get(pool) != key:
                last[pool] = key
                out.append(key)
    return out


def write_evt(path, name, recs):
    name = name.encode()[:15].ljust(16, b"\0")
    with open(path, "wb") as f:
        f.write(b"EVT1" + struct.pack("<III", 1, 0, 1))
        f.write(name + struct.pack("<II", len(recs), 16 + 24))
        f.write(b"".join(struct.pack("<BBBBi", m, p, a, 0, l) for m, p, a, l in recs))


def main(argv):
    ap = argparse.ArgumentParser(description="Turn a `slm trace save` file into an EVT1 replay trace.")
    ap.add_argument("sat")
    ap.add_argument("evt")
    ap.add_argument("--name", help="scenario name, 15 bytes (default: the input's file name)")
    ap.add_argument("--weights-only", action="store_true", help="leave out the KV accesses")
    a = ap.parse_args(argv)
    try:
        version, sat, dropped = read_sat(a.sat)
        if dropped:
            raise ValueError(f"{a.sat}: {dropped} records were dropped; record again with a larger buffer")
        recs = convert(sat, a.weights_only)
    except (OSError, ValueError) as e:
        print(f"slm-trace-to-evt: {e}", file=sys.stderr)
        return 1
    write_evt(a.evt, a.name or os.path.splitext(os.path.basename(a.sat))[0], recs)
    weights = [r for r in recs if r[1] == 0]
    kv = [r for r in recs if r[1] == 1]
    print(f"SAT1 v{version}: {len(sat)} records; weight accesses={len(weights)} "
          f"blocks={len(set(weights))} models={len({r[0] for r in weights})}; "
          f"kv accesses={len(kv)} blocks={len(set(kv))}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
