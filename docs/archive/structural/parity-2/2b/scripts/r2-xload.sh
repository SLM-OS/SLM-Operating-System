#!/bin/bash
# r2-xload.sh <ip> <outdir> <tag> : R2 (#1339) attempts on one boot.
# 5 x slm-xload.py of the tiny fixture (timeout 120 s each); after each, over
# the TCP shell: slm list; on attempt 5 also slm launch / slm prompt / slm
# close; then slm unload <h>. All host-side output saved per step.
ip=$1; out=$2; tag=$3
G=scripts/fixtures/slm/tiny_qwen2.gguf
RAW="python3 -I /tmp/claude-1000/s/768577317251/scratchpad/p2b/rawtcp.py"
mkdir -p "$out"
sha256sum "$G" > "$out/$tag-fixture.sha256"
for k in 1 2 3 4 5; do
  f="$out/$tag-xload-$k.txt"
  t0=$(date -u +%FT%TZ)
  timeout 120 python3 scripts/tools/slm-xload.py "$ip" "tiny$k" "$G" > "$f" 2>&1
  rc=$?
  echo "# start $t0 end $(date -u +%FT%TZ) exit=$rc" >> "$f"
  h=$(grep -a -o -E 'loaded handle=[0-9]+' "$f" | head -1 | cut -d= -f2)
  done_line=$(grep -a -c 'SLM-XLOAD done received=773280' "$f")
  echo "attempt $k: exit=$rc done_line=$done_line handle=${h:-none}"
  $RAW "$ip" 2323 "slm list" > "$out/$tag-list-$k.txt" 2>&1
  if [ -z "$h" ]; then
    # hang case: find the handle from slm list (row naming tiny<k>)
    h=$(grep -a -E "tiny$k\b" "$out/$tag-list-$k.txt" | awk '{print $1}' | grep -E '^[0-9]+$' | head -1)
    echo "  handle from slm list: ${h:-none}"
  fi
  grep -a -E "Loaded SLMs|tiny$k" "$out/$tag-list-$k.txt" | sed 's/^/  /'
  if [ "$k" = 5 ] && [ -n "$h" ]; then
    $RAW "$ip" 2323 "slm launch $h" > "$out/$tag-launch.txt" 2>&1
    s=$(grep -a -o -E 'session=[0-9]+' "$out/$tag-launch.txt" | head -1 | cut -d= -f2)
    echo "  launch: session=${s:-none}"
    grep -a -E 'session=|path|error|fail' "$out/$tag-launch.txt" | head -4 | sed 's/^/  /'
    if [ -n "$s" ]; then
      $RAW "$ip" 2323 "slm prompt $s --max 8 \"hello\"" > "$out/$tag-prompt.txt" 2>&1
      tail -8 "$out/$tag-prompt.txt" | sed 's/^/  prompt| /'
      $RAW "$ip" 2323 "slm close $s" > "$out/$tag-close.txt" 2>&1
      grep -a 'Closed session' "$out/$tag-close.txt" | sed 's/^/  /'
    fi
  fi
  if [ -n "$h" ]; then
    $RAW "$ip" 2323 "slm unload $h" > "$out/$tag-unload-$k.txt" 2>&1
    grep -a 'Unloaded SLM handle' "$out/$tag-unload-$k.txt" | sed 's/^/  /'
  fi
done
