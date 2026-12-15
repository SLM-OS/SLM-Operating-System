#!/bin/bash
# cc_g.sh <tree> <builddir> <src> <out.o>: recompile one source with the
# image's own flags (CMake flags.make) plus -g, for line-annotated objdump.
# -g does not change GCC's generated code.
T=$1; B=$2; SRC=$3; O=$4
F=$T/$B/kernel/CMakeFiles/slmos.elf.dir/flags.make
defs=$(sed -n 's/^C_DEFINES = //p' $F); incs=$(sed -n 's/^C_INCLUDES = //p' $F); fl=$(sed -n 's/^C_FLAGS = //p' $F)
cd $T/$B/kernel && eval /opt/arm-gnu-toolchain/bin/aarch64-none-elf-gcc $defs $incs $fl -g -c $T/$SRC -o $O
