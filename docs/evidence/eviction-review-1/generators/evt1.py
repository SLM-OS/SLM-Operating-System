"""EVT1 trace format (the format `bench eviction-e2e` embeds, runtime/src/mm/weight_cache.rs).

header : magic "EVT1", version u32 (1), seed u32, n_scenarios u32
dir    : n x {name[16] NUL-padded, n_accesses u32, record_offset u32}
records: 8 bytes {model_id u8, pool u8 (0 weight, 1 workspace), access_pattern u8, pad u8,
                  layer_idx i32 LE}

The replay keys residency on (model_id, layer_idx as i16, pool). Generic block ids are
mapped to (model_id, layer_idx) by `block_key`, so ids must stay below 255 * 16000.
"""
import struct

MAGIC = b"EVT1"
LAYERS_PER_MODEL = 16000


def block_key(b):
    """Generic block id -> (model_id, layer_idx). model_id starts at 1."""
    return 1 + b // LAYERS_PER_MODEL, b % LAYERS_PER_MODEL


def write(path, seed, scenarios):
    """scenarios: list of (name, records); a record is (model_id, pool, ap, layer_idx)."""
    n = len(scenarios)
    header = MAGIC + struct.pack("<III", 1, seed & 0xFFFFFFFF, n)
    off = len(header) + 24 * n
    dirs, bodies = b"", b""
    for name, recs in scenarios:
        nb = name.encode()[:15]
        dirs += nb + b"\0" * (16 - len(nb)) + struct.pack("<II", len(recs), off + len(bodies))
        for (m, p, ap, l) in recs:
            if not (0 <= m < 256 and -32768 <= l < 32768):
                raise ValueError(f"record out of range: {(m, p, ap, l)}")
            bodies += struct.pack("<BBBBi", m, p, ap, 0, l)
    with open(path, "wb") as f:
        f.write(header + dirs + bodies)


def read(path):
    b = open(path, "rb").read()
    assert b[:4] == MAGIC, path
    _ver, seed, n = struct.unpack("<III", b[4:16])
    out = []
    for i in range(n):
        e = b[16 + 24 * i: 40 + 24 * i]
        name = e[:16].rstrip(b"\0").decode()
        cnt, off = struct.unpack("<II", e[16:24])
        recs = [struct.unpack("<BBBBi", b[off + 8 * a: off + 8 * a + 8]) for a in range(cnt)]
        out.append((name, [(m, p, ap, l) for (m, p, ap, _pad, l) in recs]))
    return seed, out
