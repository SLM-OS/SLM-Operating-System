#!/usr/bin/env bash
# eviction-review-1 evaluation: generate the traces, replay every trace under
# every policy through SLM-OS's real eviction path (runtime host test
# `weight_cache::tests::eviction_review_eval`), write results/<set>.csv.
#
# usage: run_eval.sh <work dir> [set ...]     sets: families pagesim train real
# needs: rust toolchain (rust-toolchain.toml), python3, slm-os-page-sim at
#        $PAGESIM (default ~/projects/slm-os-page-sim) with its .venv.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$here/../../.." && pwd)"
work="$1"; shift
sets="${*:-families pagesim train}"
PAGESIM="${PAGESIM:-$HOME/projects/slm-os-page-sim}"
mkdir -p "$work" "$here/results"
export PATH="$HOME/.cargo/bin:$PATH"

for set in $sets; do
  tdir="$work/traces-$set"; man="$work/manifest-$set.tsv"; out="$here/results/$set.csv"
  rm -rf "$tdir"; mkdir -p "$tdir"
  case "$set" in
    families) python3 "$here/generators/gen_families.py" "$tdir" --seeds 1001-1010 ;;
    pagesim)  "$PAGESIM/.venv/bin/python" "$here/generators/gen_pagesim.py" "$PAGESIM" "$tdir" --seeds 2001-2010 ;;
    real)     args=(); for f in "$here"/real/sat/*.sat; do args+=("$(basename "$f" .sat)=$f"); done
              python3 "$here/real/sat_to_evt.py" "$tdir" "${args[@]}" ;;
    train)    cp "$repo/runtime/src/mm/eviction_trace.bin" "$tdir/embedded_seed42.evt"
              echo '[{"file":"embedded_seed42.evt","family":"pagesim","split":"train-exact","weight_blocks":64,"workspace_blocks":32,"seed":42}]' > "$tdir/index.json" ;;
  esac
  python3 - "$tdir" > "$man" <<'PY'
import json, os, sys
d = sys.argv[1]
for e in json.load(open(os.path.join(d, "index.json"))):
    print(f"{os.path.join(d, e['file'])}\t{e['weight_blocks']}\t{e['workspace_blocks']}\t{e['seed']}\t")
PY
  (cd "$tdir" && sha256sum *.evt) > "$here/results/$set.trace-sha256.txt"
  cp "$tdir/index.json" "$here/results/$set.index.json"
  echo "file,scenario,policy,accesses,hits,faults,weight_faults,elapsed_ms" > "$out"
  (cd "$repo/runtime" && EVAL_MANIFEST="$man" EVAL_OUT="$out" \
     cargo test -q --release --target x86_64-unknown-linux-gnu \
       --features slm,ai_eviction_models --target-dir "$work/target" \
       -- --ignored --exact mm::weight_cache::tests::eviction_review_eval --test-threads=1)
  echo "$set: $(($(wc -l < "$out") - 1)) rows -> $out"
done
