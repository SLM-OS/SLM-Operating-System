#!/bin/bash
# objcmp.sh <dirA> <dirB>: compare every object file of two kernel build trees.
#
# For each object two digests are compared:
#   code  the disassembly with relocations (objdump -d -r --no-show-raw-insn)
#   data  the contents and relocations of every other loaded section
#         (.data*, .rodata*, .bss sizes and the like; objdump -s -r of the
#         sections that `objdump -h` marks ALLOC and that are not CODE)
# Debug and comment sections are not compared: they hold paths and line
# numbers. Prints "DIFF-CODE <object>" / "DIFF-DATA <object>" and a count.
#
# The first comparison in objects-compare.txt was made with an earlier form
# of this script that compared the code only and kept its list in /tmp; this
# form keeps its list under mktemp and adds the data sections
# (objects-compare-data.txt).
set -u
A=$1; B=$2
OBJDUMP=${OBJDUMP:-aarch64-none-elf-objdump}
list=$(mktemp); trap 'rm -f "$list"' EXIT
(cd "$A" && find . -name '*.o' -o -name '*.obj' | sort) > "$list"

code() { "$OBJDUMP" -d -r --no-show-raw-insn "$1" 2>/dev/null | tail -n +3 | sha256sum; }
data() {
    local args=() s
    # objdump -h: "  1 .data  00000010 ..." then a line of flags.
    while read -r s; do args+=(-j "$s"); done < <(
        "$OBJDUMP" -h "$1" 2>/dev/null | awk '
            /^ *[0-9]+ /{name=$2; size=$3; next}
            /ALLOC/ && !/CODE/ {print name}')
    {
        # Sizes too: a .bss section has no contents to dump.
        "$OBJDUMP" -h "$1" 2>/dev/null | awk '/^ *[0-9]+ /{name=$2; size=$3; next}
            /ALLOC/ && !/CODE/ {print name, size}'
        if [ ${#args[@]} -gt 0 ]; then
            "$OBJDUMP" -s -r "${args[@]}" "$1" 2>/dev/null | tail -n +3
        fi
    } | sha256sum
}

n=0; dc=0; dd=0
while read -r o; do
    n=$((n + 1))
    if [ ! -f "$B/$o" ]; then echo "ONLY-IN-A $o"; continue; fi
    if [ "$(code "$A/$o")" != "$(code "$B/$o")" ]; then dc=$((dc + 1)); echo "DIFF-CODE $o"; fi
    if [ "$(data "$A/$o")" != "$(data "$B/$o")" ]; then dd=$((dd + 1)); echo "DIFF-DATA $o"; fi
done < "$list"
(cd "$B" && find . -name '*.o' -o -name '*.obj' | sort) | comm -13 "$list" - | sed 's/^/ONLY-IN-B /'
echo "$n objects compared: code differs in $dc, data in $dd"
