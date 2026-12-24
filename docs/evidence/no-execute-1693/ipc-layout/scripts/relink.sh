#!/bin/bash
# relink.sh <O|C> <linker script> <name>: link the finished objects of O or C with another script; compiles nothing
S=<scratch>; case $1 in O) B=$S/wt/series3-o/build/O-jet;; C) B=$S/wt/series3-c/build/C-jet;; esac
R=$S/ev/1693/ipc/relink; T=/opt/arm-gnu-toolchain/bin/aarch64-none-elf; cd $B || exit 1
eval "$(sed -E "s#-T[^ ]*kernel-jetson.ld#-T$2 -Wl,-Map=$R/$3.map#; s#-o slmos.elf#-o $R/$3.elf#" CMakeFiles/slmos.elf.dir/link.txt)" && $T-objcopy -O binary $R/$3.elf $R/$3.bin && sha256sum $R/$3.bin | cut -c1-16
