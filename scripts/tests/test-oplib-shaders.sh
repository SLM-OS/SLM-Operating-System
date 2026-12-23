#!/bin/bash
#
# test-oplib-shaders.sh - host test for `make oplib-shaders` (#475).
#
# Without a toolkit: the build must stop with exit 1 and instructions, and the
# extractor must read launch facts from a synthetic cubin and refuse kernels
# SLM-OS could not launch. With nvcc present: a real build, then every manifest
# entry must match its .sass by size and hash and carry a sane ABI.
# Every manifest block is checked against an expected shape: the GQA HMMA
# kernels' from their source (__launch_bounds__ and warp count) and the
# launch plan in kernel/gpu/slm_prog.c (#1479), the rest from the name.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
fail() { echo "FAIL: $*"; exit 1; }

# 1. Missing toolkit gives a clear message and exit 1.
mkdir -p "$TMP/bin"
for t in bash sed dirname cat mktemp rm; do ln -s "$(command -v "$t")" "$TMP/bin/$t"; done
rc=0
PATH="$TMP/bin" NVCC=/nonexistent/nvcc bash "$ROOT/scripts/cuda/build-oplib-shaders.sh" \
    "$TMP/none" > "$TMP/missing.log" 2>&1 || rc=$?
if [ -x /usr/local/cuda/bin/nvcc ]; then
    echo "SKIP: missing-toolkit case, /usr/local/cuda/bin/nvcc exists"
else
    [ "$rc" = 1 ] || fail "missing toolkit: exit $rc, expected 1"
    grep -q "nvcc not found" "$TMP/missing.log" || fail "missing toolkit: no message"
    grep -q "stays on the CPU" "$TMP/missing.log" || fail "missing toolkit: consequence not stated"
    [ ! -e "$TMP/none" ] || fail "missing toolkit: created output"
    echo "PASS: missing toolkit stops with instructions"
fi

# 1b. A toolkit other than the pinned one stops with exit 3 unless allowed.
mkdir -p "$TMP/fakecuda"
cat > "$TMP/fakecuda/nvcc" <<'EOF'
#!/bin/sh
echo "Cuda compilation tools, release 12.6, V12.6.68"
EOF
chmod +x "$TMP/fakecuda/nvcc"
rc=0
NVCC="$TMP/fakecuda/nvcc" bash "$ROOT/scripts/cuda/build-oplib-shaders.sh" "$TMP/pin-out" \
    > "$TMP/pin.log" 2>&1 || rc=$?
[ "$rc" = 3 ] || fail "toolkit pin: exit $rc, expected 3"
grep -q "pinned to" "$TMP/pin.log" || fail "toolkit pin: no message"
[ ! -e "$TMP/pin-out" ] || fail "toolkit pin: created output"
echo "PASS: unpinned toolkit stops with exit 3"

# 2. Extractor on a synthetic cubin.
python3 - "$ROOT/scripts/cuda/oplib-extract.py" "$TMP" <<'EOF'
import importlib.util, struct, sys
spec = importlib.util.spec_from_file_location("x", sys.argv[1])
x = importlib.util.module_from_spec(spec)
spec.loader.exec_module(x)
tmp = sys.argv[2]

def cubin(sections):
    """ELF64 with [(name, type, body, info)], section 0 null, strtab last."""
    names = b"\0"
    offs = []
    for s in sections:
        offs.append(len(names))
        names += s[0].encode() + b"\0"
    strn = len(names)
    names += b".shstrtab\0"
    blob = b""
    base = 0x40
    hdrs = [struct.pack("<IIQQQQIIQQ", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)]
    for s, n in zip(sections, offs):
        hdrs.append(struct.pack("<IIQQQQIIQQ", n, s[1], 0, 0, base + len(blob),
                                len(s[2]), 0, s[3], 4, 0))
        blob += s[2]
    hdrs.append(struct.pack("<IIQQQQIIQQ", strn, 3, 0, 0, base + len(blob), len(names),
                            0, 0, 1, 0))
    blob += names
    shoff = base + len(blob)
    eh = b"\x7fELF\x02\x01\x01" + b"\0" * 9
    eh += struct.pack("<HHIQQQIHHHHHH", 2, 190, 1, 0, 0, shoff, 0, 64, 0, 0, 64,
                      len(hdrs), len(hdrs) - 1)
    return eh + blob + b"".join(hdrs)

def info(params):
    b = struct.pack("<BBHIHH", 4, x.EIATTR_PARAM_CBANK, 8, 1, 0x160, 0x10)
    for ordinal, off, size in params:
        b += struct.pack("<BBHIHHI", 4, x.EIATTR_KPARAM_INFO, 12, 0, ordinal, off,
                         (size << 18) | 0x1F000)
    return b

m = "_Z7slm_addPKfi"
code = bytes(range(32))
secs = [(".text." + m, 1, code, 0x0C00000A),
        (".nv.shared." + m, 8, b"\0" * 0, 0),
        (".nv.info." + m, 0x70000000, info([(1, 8, 4), (0, 0, 8)]), 0)]
path = tmp + "/a.cubin"
open(path, "wb").write(cubin(secs))
k = x.read_kernels(path)["slm_add"]
assert k["code"] == code and k["regs"] == 12, k
assert k["param_base"] == 0x160 and k["param_size"] == 0x10, k
assert k["params"] == [(0, 0, 8), (1, 8, 4)], k["params"]
assert not k["problems"], k["problems"]
print("PASS: extractor reads code, regs and params from the ELF")

for extra, want in [(".rel.text." + m, "relocation"), (".nv.constant3." + m, "constant bank"),
                    (".nv.local." + m, "stack")]:
    bad = tmp + "/b.cubin"
    open(bad, "wb").write(cubin(secs + [(extra, 1, b"\0" * 8, 0)]))
    probs = x.read_kernels(bad)["slm_add"]["problems"]
    assert any(want in p for p in probs), (extra, probs)
print("PASS: extractor flags relocations, extra constant banks and stack use")

assert x.kernel_name("_Z13slm_kv_appendPK6__half") == "slm_kv_append"
assert x.kernel_name("plain") == "plain"
assert set(x.ARGS) <= set(x.OPS)
print("PASS: names and op table")
EOF

# 3. The harness's CPU reference judges every GPU kernel on the board, so it is
#    checked against the ggml goldens here.
if command -v g++ >/dev/null 2>&1; then
    g++ -O2 -std=c++17 "$ROOT/scripts/cuda/harness/test_ref.cpp" -o "$TMP/test_ref" -lm
    "$TMP/test_ref" "$ROOT/scripts/fixtures/slm/golden_ops.rec" > "$TMP/ref.log" \
        || { cat "$TMP/ref.log"; fail "CPU reference vs goldens"; }
    echo "PASS: harness CPU reference matches the ggml goldens"
else
    echo "SKIP: CPU reference check, no g++"
fi

# 3a. Packing refuses SASS that is not what the manifest describes: the kernel
#     would launch an older body with the new block, grid and arguments
#     (#1166). Fake SASS, with a manifest whose hashes are made to match it.
python3 - "$ROOT" "$TMP/pack" <<'EOF'
import hashlib, json, os, struct, subprocess, sys
root, d = sys.argv[1:]
os.makedirs(d)
legacy = json.load(open(root + "/scripts/cuda/operator_library/MANIFEST.json"))
json.dump(legacy, open(d + "/MANIFEST.json", "w"))
slm = json.load(open(root + "/scripts/cuda/slm/MANIFEST.json"))
for i, e in enumerate(slm["entries"]):
    body = bytes([i + 1]) * 128
    open(f"{d}/{e['sass']}", "wb").write(body)
    e["sha256"] = hashlib.sha256(body).hexdigest()
json.dump(slm, open(d + "/slm.json", "w"))

def pack(*extra):
    out = d + "/lib.bin"
    if os.path.exists(out):
        os.remove(out)
    r = subprocess.run([sys.executable, root + "/scripts/build-operator-library.py", "--skip-missing",
                        *extra, "--slm-manifest", d + "/slm.json", d + "/MANIFEST.json", out],
                       capture_output=True, text=True)
    data = open(out, "rb").read() if os.path.exists(out) else None
    return r, data, struct.unpack_from("<I", data, 24)[0] if data else None

r, _, full = pack()
assert r.returncode == 0 and full, r.stderr
stale = bytes([0xEE]) * 128
open(d + "/slm_add_w8_shader.sass", "wb").write(stale)
r, data, _ = pack()
assert r.returncode != 0 and data is None, "a stale slm_add_w8 was packed"
assert "slm_add_w8" in r.stderr and "make oplib-shaders" in r.stderr, r.stderr
r, data, n = pack("--omit-stale")
assert r.returncode == 0 and n == full - 1 and stale not in data, (n, full, r.stderr)
assert "leaving out" in r.stderr and "slm_add_w8" in r.stderr, r.stderr
print("PASS: packing refuses SASS that differs from the manifest, or leaves it out when told to")
EOF
# Only Jetson launches the kernels, so only its build may not leave one out.
grep -A1 'if(PLATFORM STREQUAL "JETSON_ORIN_NANO")' "$ROOT/CMakeLists.txt" \
    | grep -q 'set(OPLIB_STALE_OPT "")' || fail "CMakeLists.txt: a Jetson build must refuse stale SASS"
echo "PASS: a Jetson build refuses stale SASS"

# 3b. Expected block shapes. The GQA HMMA kernels (#1167) are 32 * warps
#     threads with the warp in threadIdx.y; the warp count comes from
#     slm_gqa_hmma.cu and must equal the block_y slm_prog.c launches them
#     with. The other kernels follow their name. Checked here against the
#     checked-in manifest (no toolkit needed) and in step 4 against a real
#     build.
cat > "$TMP/block_rule.py" <<'EOF'
import re

def gqa_hmma_blocks(cu_path, plan_path):
    src = open(cu_path).read()
    assert re.search(r"__launch_bounds__\(32 \* \(warps\)\)", src), \
        "GQ_KERNEL no longer declares __launch_bounds__(32 * (warps))"
    assert "threadIdx.x, threadIdx.y" in src, "GQ_KERNEL no longer passes the warp as threadIdx.y"
    defs = {k: int(v) for k, v in re.findall(r"^#define\s+(\w+)\s+(\d+)\b", src, re.M)}
    kernels = re.findall(r"^GQ_KERNEL\((\w+),\s*\w+,\s*\w+,\s*(\w+),", src, re.M)
    assert kernels, "no GQ_KERNEL in " + cu_path
    want = {name: [32, defs[warps], 1] for name, warps in kernels}
    plan = open(plan_path).read()
    m = re.search(r"if \(sass == p->dec\) \{(.*?)\} else \{(.*?)\}", plan, re.S)
    assert m, "slm_prog.c: GQA HMMA launch branch not found"
    ys = [re.findall(r"l->block_y = (\d+)u?;", body) for body in m.groups()]
    assert all(len(y) == 1 for y in ys), ("slm_prog.c: GQA HMMA block_y", ys)
    # One pair per head dim (#1488), all launched through that branch. The
    # decode tile's M rows and output dims must be the kernel's own: too many
    # rows, or too many dims per CTA, leaves output unwritten.
    pairs = re.findall(r"\{ (\d+)u, SLM_SASS_(\w+), SLM_SASS_(\w+), (\d+)u, (\d+)u \}", plan)
    assert {p[0] for p in pairs} == {"128", "64"}, ("slm_prog.c: GQA HMMA pairs", pairs)
    for hd, dec, pf, rows, dims in pairs:
        for sass, y in zip((dec, pf), ys):
            name = "slm_" + sass.lower()
            assert name in want, name + " not in " + cu_path
            assert want[name][1] == int(y[0]), \
                f"{name}: slm_gqa_hmma.cu has {want[name][1]} warps, slm_prog.c launches block_y {y[0]}"
        assert int(dims) == defs["GQ_DS_HD" + hd] and int(rows) == 8 * defs["GQ_NR_HD" + hd], \
            f"hd {hd}: slm_prog.c has decode rows {rows} dims {dims}, slm_gqa_hmma.cu differs"
    return want

def expected_block(name, gqa):
    if name == "slm_swiglu_q8":
        return [256, 1, 1]
    if name.startswith("slm_gqa_hmma"):
        assert name in gqa, name + ": no GQ_KERNEL in slm_gqa_hmma.cu"
        return gqa[name]
    if name.endswith(("_w8", "_bs", "_bsq", "_ahead", "_q8")):
        return [32, 8, 1]
    if name.endswith(("_b1", "_bs16", "_pf8", "_pf16")):
        return [32, "nw", 1]
    return [32, 1, 1]

# The pf kernels' shared memory has no size in the ELF (#1744): the manifest
# has it from a table that must repeat PF_SMEM_* of slm_mm_pf.cu.
def check_pf_smem(entries, cu_path):
    src = open(cu_path).read()
    size = {(q, g): int(v) for q, g, v in
            re.findall(r"^#define PF_SMEM_Q(\d)_(\d+)X\d+ (\d+)$", src, re.M)}
    got = {e["name"]: e["smem_bytes"] for e in entries
           if re.match(r"slm_mm_\w+_hmma_pf", e["name"])}
    want = {f"slm_mm_q{q}k_hmma_pf{g}": v for (q, g), v in size.items()}
    assert len(want) == 4 and got == want, ("shared memory of the pf kernels", got, want)

def check_blocks(entries, gqa):
    for e in entries:
        want = expected_block(e["name"], gqa)
        assert e["block"] == want, f"{e['name']}: block {e['block']}, expected {want}"
EOF
python3 - "$TMP" "$ROOT" <<'EOF'
import json, sys
sys.path.insert(0, sys.argv[1])
from block_rule import gqa_hmma_blocks, check_blocks, check_pf_smem
root = sys.argv[2]
gqa = gqa_hmma_blocks(root + "/scripts/cuda/slm/slm_gqa_hmma.cu", root + "/kernel/gpu/slm_prog.c")
entries = json.load(open(root + "/scripts/cuda/slm/MANIFEST.json"))["entries"]
check_blocks(entries, gqa)
check_pf_smem(entries, root + "/scripts/cuda/slm/slm_mm_pf.cu")
print(f"PASS: checked-in manifest blocks match the sources and the launch plan ({len(entries)} kernels)")
EOF

# 4. Real build when a toolkit is there.
if ! command -v nvcc >/dev/null 2>&1 && [ ! -x /usr/local/cuda/bin/nvcc ]; then
    echo "SKIP: real build, no nvcc"
    exit 0
fi
REAL_NVCC="$(command -v nvcc 2>/dev/null || echo /usr/local/cuda/bin/nvcc)"
REAL_VER="$("$REAL_NVCC" --version | sed -n 's/.*release \([0-9.]*\).*/\1/p' | head -1)"
if [ "$REAL_VER" != "12.0" ]; then
    echo "NOTE: real build with CUDA $REAL_VER, not the pinned 12.0 (ALLOW_CUDA_MISMATCH=1)"
    export ALLOW_CUDA_MISMATCH=1
fi
MANIFEST_OUT="$TMP/MANIFEST.json" bash "$ROOT/scripts/cuda/build-oplib-shaders.sh" "$TMP/out" \
    > "$TMP/build.log" 2>&1 || { cat "$TMP/build.log"; fail "real build"; }
python3 - "$TMP/MANIFEST.json" "$TMP/out" "$ROOT/scripts/cuda/slm/MANIFEST.json" "$TMP" "$ROOT" <<'EOF'
import hashlib, json, os, sys
sys.path.insert(0, sys.argv[4])
from block_rule import gqa_hmma_blocks, check_blocks
gqa = gqa_hmma_blocks(sys.argv[5] + "/scripts/cuda/slm/slm_gqa_hmma.cu",
                      sys.argv[5] + "/kernel/gpu/slm_prog.c")
m = json.load(open(sys.argv[1]))
want_tiers = {"slm_mm_q4k_hmma_b8": "HMMA", "slm_mm_q4k_simt": "SIMT",
              "slm_mm_q6k_hmma_b64": "HMMA", "slm_gqa": "SIMT"}
names = {e["name"]: e for e in m["entries"]}
check_blocks(m["entries"], gqa)
for n, t in want_tiers.items():
    assert names[n]["tier"] == t, n
for e in m["entries"]:
    data = open(os.path.join(sys.argv[2], e["sass"]), "rb").read()
    assert len(data) == e["code_bytes"] and hashlib.sha256(data).hexdigest() == e["sha256"], e["name"]
    assert len(data) % 128 == 0 and data, e["name"]
    assert 0 < e["regs"] < 256, e["name"]
    off = 0x160
    for a in e["abi"]:
        assert a["offset"] >= off and a["offset"] % a["size"] == 0, (e["name"], a)
        off = a["offset"] + a["size"]
    assert off == e["cbuf0_size"], e["name"]
    if e["tier"] == "HMMA":
        assert e["hmma_instructions"] > 0, e["name"]
# The checked-in table agrees on the ABI whatever toolkit built it.
ref = {e["name"]: e for e in json.load(open(sys.argv[3]))["entries"]}
assert set(ref) == set(names)
for n, e in names.items():
    assert ref[n]["abi"] == e["abi"] and ref[n]["grid"] == e["grid"], n
print(f"PASS: real build, {len(names)} SLM kernels match the manifest and the checked-in ABI")
EOF
n=$(ls "$TMP/out"/*_shader.sass | wc -l)
[ "$n" -ge 42 ] || fail "only $n shaders built"
echo "PASS: $n shaders built"
