#!/bin/bash
# link.sh <main|head> <name>: the build's own link line, other linker script and output
R=<scratch>/ev/1693/relink; W=<scratch>/wt; B=$W/p2-$1/build/N-pi5; T=/opt/arm-gnu-toolchain/bin/aarch64-none-elf-
cd $B; c=$(head -1 CMakeFiles/slmos.elf.dir/link.txt | sed "s#-o slmos.elf#-o $R/$2.elf#; s#-T[^ ]*kernel-raspi5.ld#-T$R/$2.ld#")
if [ $2 = P1 ]; then for o in test_shell test_vmm; do c=${c/CMakeFiles\/slmos.elf.dir\/kernel\/tests\/$o.c.obj/$W/p2-main/build/N-pi5/CMakeFiles/slmos.elf.dir/kernel/tests/$o.c.obj}; done; fi
eval "$c -Wl,-Map=$R/$2.map" 2>&1 | head -20; ${T}objcopy -O binary $R/$2.elf $R/$2.bin && sha256sum $R/$2.bin
