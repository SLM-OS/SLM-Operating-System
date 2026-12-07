#!/usr/bin/env bash
# build-images.sh - build the SLM-OS images the D1 benchmark campaign runs
# (docs/archive/structural/docs-refresh-1.md) and record what each one is.
#
# Usage: scripts/bench/build-images.sh <out-dir> [image ...]
#   image names (default: all, in this order):
#     jetson-d1       PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON
#     jetson-d1-ws    jetson-d1 + WORK_STEALING=ON   (already the Jetson default: differs from jetson-d1 only in build-stamp bytes)
#     jetson-default  PLATFORM=JETSON_ORIN_NANO      (size row only)
#     pi5-d1          PLATFORM=RASPI5 NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON
#     pi5-default     PLATFORM=RASPI5                (size row only)
#     jetson-test     make kernel-test PLATFORM=JETSON_ORIN_NANO (hardware suite)
#     pi5-test        make kernel-test PLATFORM=RASPI5           (hardware suite)
#
# Each image lands in <out-dir>/<name>.{bin,elf} with <name>.manifest:
# git sha and dirty state, make command line, toolchain and nvcc versions,
# sha256 of both files, section sizes. The Jetson GPU shaders must exist
# (make oplib-shaders, CUDA 12.0, the pinned toolkit); the script stops if
# they don't, because an image without them has no GPU program.
#
# Builds run one at a time: runtime/target is shared across build dirs.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
OUT="${1:?usage: build-images.sh <out-dir> [image ...]}"; shift || true
mkdir -p "$OUT"
cd "$ROOT"
export PATH="/opt/arm-gnu-toolchain/bin:$HOME/.cargo/bin:$PATH"

declare -A FLAGS=(
  [jetson-d1]="PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON"
  [jetson-d1-ws]="PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON WORK_STEALING=ON"
  [jetson-default]="PLATFORM=JETSON_ORIN_NANO"
  [pi5-d1]="PLATFORM=RASPI5 NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON"
  [pi5-default]="PLATFORM=RASPI5"
  [jetson-test]="PLATFORM=JETSON_ORIN_NANO"
  [pi5-test]="PLATFORM=RASPI5"
)
ORDER=(jetson-d1 jetson-d1-ws jetson-default pi5-d1 pi5-default jetson-test pi5-test)
[ $# -gt 0 ] && ORDER=("$@")

ls scripts/cuda/operator_library/*_shader.sass >/dev/null 2>&1 || {
  echo "build-images: no GPU shaders; run make oplib-shaders (CUDA 12.0) first" >&2; exit 1; }

for name in "${ORDER[@]}"; do
  flags="${FLAGS[$name]:?unknown image $name}"
  case "$name" in
    *-test) target=kernel-test; dir=build/kernel-test; clean=kernel-test-clean ;;
    *)      target=kernel;      dir=build/kernel;      clean=kernel-clean ;;
  esac
  echo "== $name: make $target $flags"
  make "$clean" >/dev/null
  # shellcheck disable=SC2086
  make "$target" $flags > "$OUT/$name.build.log" 2>&1 || {
    echo "build-images: $name failed, see $OUT/$name.build.log" >&2; exit 2; }
  cp "$dir/slmos.elf" "$OUT/$name.elf"
  [ -f "$dir/slmos.bin" ] && cp "$dir/slmos.bin" "$OUT/$name.bin"
  {
    echo "image: $name"
    echo "date_utc: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "git_sha: $(git rev-parse HEAD)"
    echo "git_dirty: $(git status --porcelain --untracked-files=no | wc -l) modified tracked files"
    echo "git_untracked (the build stamp counts these as -dirty): $(git status --porcelain | grep "^??" | cut -c4- | tr "\n" " ")"
    echo "command: make $target $flags"
    echo "cc: $(aarch64-none-elf-gcc --version | head -1)"
    echo "rustc: $(cd runtime && rustc --version)"
    echo "nvcc: $(nvcc --version 2>/dev/null | sed -n 's/.*release \([0-9.]*\).*/\1/p' | head -1)"
    echo "shaders_sha256: $(cat scripts/cuda/operator_library/*_shader.sass | sha256sum | cut -c1-64)"
    for f in "$OUT/$name.elf" "$OUT/$name.bin"; do
      [ -f "$f" ] && echo "sha256 $(basename "$f"): $(sha256sum "$f" | cut -c1-64)  bytes: $(stat -c %s "$f")"
    done
    echo "size (aarch64-none-elf-size -A, text/data/bss):"
    aarch64-none-elf-size "$OUT/$name.elf" | sed 's/^/  /'
  } > "$OUT/$name.manifest"
  cat "$OUT/$name.manifest"
done
