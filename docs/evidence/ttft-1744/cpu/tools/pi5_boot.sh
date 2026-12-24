#!/bin/bash
# usage: pi5_boot.sh <ip> <new outdir> <image sha> <epoch s of the power-on command> <main sha> [<warm-up requests, default 18>]
# <main sha>: the main commit image A is built from, for both images; the default thread count is read from it.
# One cold boot on the Pi 5 (METHOD-pi5.md), at slmos>: the model stored on the card, the warm-up and
# 12 counted requests on one thread, then one with the default thread count. Then: pi5_check.py.
set -eu -o pipefail
T=$(cd "$(dirname "$0")" && pwd); W=$(cd "$T/../../../../.." && pwd); O=$2; mkdir "$O"
SH="python3 $W/scripts/bench/slmos_shell.py $1"; P=$W/scripts/bench/prompts/p1.txt
M=/mnt/files/smol.gguf; L="slm launch 0 --ctx 2048 --sampler greedy --seed 1 --gpu cpu"
die() { echo "STOP: $*"; exit 1; }
git -C "$W" show "$5:kernel/include/config.h" | sed -nE '/^#(if|elif|else|endif)/h; /^#define SLM_DEFAULT_THREADS/{G; s/^#define SLM_DEFAULT_THREADS +([0-9]+)u?\n#.*PLATFORM_RASPI5.*/\1/p}' > "$O/threads.txt"
grep -qxE '[0-9]+' "$O/threads.txt" || die "no default thread count for the Pi 5 in $5"

$SH "$O/start.txt" 30 "uptime" "kernel status" "stat $M" "cpu" "thermal" "mboxclk 3"
up=$(sed -n 's/^Uptime: \([0-9]*\):\([0-9]*\):\([0-9]*\).*/\1 \2 \3/p' "$O/start.txt")
[ -n "$up" ] || die "no uptime"
read -r h m s <<< "$up"; up=$((h * 3600 + 10#$m * 60 + 10#$s)); since=$(($(date +%s) - $4))
echo "uptime $up s, power-on command $since s ago" | tee "$O/restart.txt"
[ "$up" -le "$since" ] || die "the board did not restart"
grep -q "sha $3)" "$O/start.txt" || die "not image $3"
grep -q "Size: 105454144 bytes" "$O/start.txt" || die "$M is missing or has another size"
grep -q "Throttling: *0x0 (now: none; since boot: none)" "$O/start.txt" || die "throttle word not 0x0"

$SH "$O/load.txt" 180 "slm load $M"
grep -q "loaded handle=0" "$O/load.txt" || die "the model did not load"
req=(); for ((i = 0; i < ${6:-18} + 12; i++)); do req+=("slm reset 0" "thermal" "@prompt:$P:128"); done
$SH "$O/bench.txt" 120 "$L --threads 1" "${req[@]}" "thermal"
$SH "$O/end.txt" 30 "slm stats 0" "cpu" "mboxclk 3"
$SH "$O/default.txt" 120 "slm close 0" "$L" "@prompt:$P:128" "thermal"
grep -h '^\[slm\] session' "$O/bench.txt" "$O/default.txt"
