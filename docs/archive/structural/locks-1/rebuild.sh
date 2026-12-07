#!/bin/bash
# Build the five -fcallgraph-info kernels and the runtime LLVM IR used by
# the L6 lock-section analysis, one build at a time.
#
# usage: rebuild.sh <source tree> <work dir>
#
#   <source tree>  checkout at the audited revision; the kernel build
#                  directories are created inside it as build-cg-<name>
#   <work dir>     receives the build logs, the runtime IR
#                  (rt-ir/, rt-ir-models/) and cg/<name>/ copies of the .ci
#                  files, the layout run_c.sh reads
set -u
if [ $# -ne 2 ]; then sed -n 2,12p "$0"; exit 2; fi
TREE=$(cd "$1" && pwd) || exit 1
W=$(cd "$2" && pwd) || exit 1
cd "$TREE" || exit 1
build() {  # <name> <make args...>
  local name=$1; shift
  CFLAGS=-fcallgraph-info bash -lc "make kernel $* BUILD_DIR=build-cg-$name" > $W/build-$name.log 2>&1
  echo "$name rc=$?"
  mkdir -p $W/cg/$name
  (cd build-cg-$name && find . -name '*.ci' -exec cp --parents {} $W/cg/$name/ \;)
  echo "$name: $(find $W/cg/$name -name '*.ci' | wc -l) .ci files"
}
build jetson PLATFORM=JETSON_ORIN_NANO
build pi5 PLATFORM=RASPI5
build qemu
build x86 PLATFORM=X86_64
build qemu-sshd NET_SSHD=ON
cd "$TREE/runtime" || exit 1
CARGO_TARGET_DIR=$W/rt-ir bash -lc 'cargo rustc --target aarch64-unknown-none --features ai_eviction --lib -- --emit=llvm-ir -C opt-level=0' > $W/rt-ir.log 2>&1; echo "ai_eviction rc=$?"
CARGO_TARGET_DIR=$W/rt-ir-models bash -lc 'cargo rustc --target aarch64-unknown-none --features ai_eviction_models --lib -- --emit=llvm-ir -C opt-level=0' > $W/rt-ir-models.log 2>&1; echo "ai_eviction_models rc=$?"
