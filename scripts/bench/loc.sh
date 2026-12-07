#!/usr/bin/env bash
# loc.sh - authored vs vendored vs generated source lines at HEAD (D1 item X2).
# Counts git-tracked files with cloc (code lines, no blanks or comments), by
# language, in three buckets:
#   vendored  : kernel/lib/{fatfs,fdt,littlefs,lua,lwip,nanopb,wolfcrypt,wolfssh}
#               and kernel/lib/md5.c (public-domain, vendored unmodified)
#   generated : trained-weight tables and exported models:
#               kernel/sched/ai/ai_weights_{mlp,mlp_real,ppo}.c,
#               kernel/gpu/nvidia/ga10b_eviction_weights.c,
#               runtime/src/mm/eviction/generated/*_{generated,f32}.rs
#   authored  : every other tracked file in the languages below
# Languages: C, C/C++ Header, Rust, Assembly, CUDA, Lua, Python, Bourne Shell,
# CMake, make. Docs, JSON, binaries and models are not counted.
# usage: scripts/bench/loc.sh [out-dir]
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
OUT="${1:-.}"
cd "$ROOT"
LANGS="C,C/C++ Header,Rust,Assembly,CUDA,Lua,Python,Bourne Shell,CMake,make"
VEND='^kernel/lib/(fatfs|fdt|littlefs|lua|lwip|nanopb|wolfcrypt|wolfssh)/|^kernel/lib/md5\.c$'
GEN='^kernel/sched/ai/ai_weights_(mlp|mlp_real|ppo)\.c$|^kernel/gpu/nvidia/ga10b_eviction_weights\.c$|^runtime/src/mm/eviction/generated/.*_(generated|f32)\.rs$'
git ls-files > "$OUT/loc-all.txt"
grep -E "$VEND" "$OUT/loc-all.txt" > "$OUT/loc-vendored.txt" || true
grep -E "$GEN" "$OUT/loc-all.txt" > "$OUT/loc-generated.txt" || true
grep -v -E "$VEND|$GEN" "$OUT/loc-all.txt" > "$OUT/loc-authored.txt"
echo "git: $(git rev-parse HEAD); cloc $(cloc --version)"
for b in authored vendored generated; do
  echo "== $b ($(wc -l < "$OUT/loc-$b.txt") tracked files listed)"
  cloc --quiet --include-lang="$LANGS" --list-file="$OUT/loc-$b.txt" | sed '/^$/d'
done
