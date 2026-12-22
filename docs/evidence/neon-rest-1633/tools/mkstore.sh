#!/usr/bin/env bash
# mkstore.sh <image> <megabytes> <source>[:<name>]...: build mkstore.c with the
# repo's LittleFS and run it. Prints the sha256 of the sources and the image.
# The image goes on a Pi 5 card as p1:/slmstore/files.lfs (README.md).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(git -C "$here" rev-parse --show-toplevel)
bin=$(mktemp -d)
trap 'rm -rf "$bin"' EXIT
gcc -O2 -Wall -Wextra -DLFS_NO_DEBUG -I"$root/kernel/lib/littlefs" -o "$bin/mkstore" \
    "$here/mkstore.c" "$root/kernel/lib/littlefs/lfs.c" "$root/kernel/lib/littlefs/lfs_util.c"
"$bin/mkstore" "$@"
sha256sum "$1"
shift 2
for f in "$@"; do sha256sum "${f%%:*}"; done
