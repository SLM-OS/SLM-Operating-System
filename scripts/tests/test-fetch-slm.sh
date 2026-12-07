#!/usr/bin/env bash
#
# test-fetch-slm.sh — host test for scripts/fetch-slm.sh (#1398).
#
# No network: a stub curl on PATH writes $STUB_PAYLOAD to the --output path
# and logs each call. Cases needing a different pin run a copy of the script
# with that pin replaced, so the real script carries no test hook.
#
#   1. Both registry pins are 64 lowercase hex digits.
#   2. A download that does not match the pin exits 5 and leaves neither the
#      file nor its .part behind.
#   3. A tampered file already on disk is re-downloaded, still mismatches,
#      exits 5 and is gone.
#   4. --verify-only on a tampered file exits 5.
#   5. A model with an unset pin exits 4 before curl is called.
#   6. A download that matches the pin exits 0 and is in place; a second run
#      finds it verified and does not call curl.
#   7. An unknown model exits 2.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SCRIPT="$ROOT/scripts/fetch-slm.sh"
QWEN=qwen2.5-1.5b-instruct-q4_k_m
QWEN_FILE=qwen2.5-1.5b-instruct-q4_k_m.gguf

T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/bin" "$T/out"
cat > "$T/bin/curl" <<'EOF'
#!/usr/bin/env bash
out=""
while [[ $# -gt 0 ]]; do
    case "$1" in --output) out="$2"; shift 2 ;; *) shift ;; esac
done
echo "curl $out" >> "$STUB_LOG"
printf '%s' "$STUB_PAYLOAD" > "$out"
EOF
chmod +x "$T/bin/curl"
export PATH="$T/bin:$PATH" STUB_LOG="$T/curl.log" STUB_PAYLOAD="not the model"

fails=0
check() {   # check <name> <expected rc> <actual rc> [extra condition result]
    local name="$1" want="$2" got="$3" extra="${4:-0}"
    if [[ "$got" -eq "$want" && "$extra" -eq 0 ]]; then
        echo "PASS: $name"
    else
        echo "FAIL: $name (rc $got, want $want; extra $extra)"
        fails=$((fails + 1))
    fi
}
run() { local rc=0; "$@" > "$T/run.log" 2>&1 || rc=$?; echo "$rc"; }

# 1. pins
bad=0
while read -r pin; do
    [[ "$pin" =~ ^[0-9a-f]{64}$ ]] || bad=1
done < <(sed -n '/^declare -A MODEL_SHA256=(/,/^)/p' "$SCRIPT" | grep -o '"[^"]*"' | tr -d '"')
n=$(sed -n '/^declare -A MODEL_SHA256=(/,/^)/p' "$SCRIPT" | grep -c '\]=')
[[ "$n" -ge 2 ]] || bad=1
check "every registry pin is 64 hex digits ($n pins)" 0 0 "$bad"

# 2. mismatched download
: > "$STUB_LOG"
rc=$(run bash "$SCRIPT" --target "$T/out" --model "$QWEN")
left=0; [[ -e "$T/out/$QWEN_FILE" || -e "$T/out/$QWEN_FILE.part" ]] && left=1
grep -q "SHA256 mismatch" "$T/run.log" || left=1
check "mismatched download exits 5, nothing left" 5 "$rc" "$left"

# 3. tampered file on disk
printf 'tampered' > "$T/out/$QWEN_FILE"
: > "$STUB_LOG"
rc=$(run bash "$SCRIPT" --target "$T/out" --model "$QWEN")
left=0; [[ -e "$T/out/$QWEN_FILE" || -e "$T/out/$QWEN_FILE.part" ]] && left=1
grep -q "^curl " "$STUB_LOG" || left=1
check "tampered file re-downloaded, mismatch exits 5, file gone" 5 "$rc" "$left"

# 4. --verify-only on a tampered file
printf 'tampered' > "$T/out/$QWEN_FILE"
rc=$(run bash "$SCRIPT" --target "$T/out" --model "$QWEN" --verify-only)
check "--verify-only on a tampered file exits 5" 5 "$rc"
rm -f "$T/out/$QWEN_FILE"

# 5. unset pin: refused before curl
sed "s/^\(    \[$QWEN\]=\)\"[0-9a-f]*\"/\1\"TBD-PIN-AFTER-FIRST-DOWNLOAD\"/" "$SCRIPT" > "$T/unpinned.sh"
grep -q "\[$QWEN\]=\"TBD" "$T/unpinned.sh" || { echo "FAIL: could not unpin the copy"; exit 1; }
: > "$STUB_LOG"
rc=$(run bash "$T/unpinned.sh" --target "$T/out" --model "$QWEN")
called=0; [[ -s "$STUB_LOG" || -e "$T/out/$QWEN_FILE" ]] && called=1
check "unset pin exits 4, curl never called, no file" 4 "$rc" "$called"

# 6. matching download, then idempotent re-run
STUB_PAYLOAD="tiny stand-in model"
good=$(printf '%s' "$STUB_PAYLOAD" | sha256sum | awk '{print $1}')
sed "s/^\(    \[$QWEN\]=\)\"[0-9a-f]*\"/\1\"$good\"/" "$SCRIPT" > "$T/pinned.sh"
: > "$STUB_LOG"
rc=$(run bash "$T/pinned.sh" --target "$T/out" --model "$QWEN")
ok=0; [[ "$(cat "$T/out/$QWEN_FILE" 2>/dev/null)" == "$STUB_PAYLOAD" && ! -e "$T/out/$QWEN_FILE.part" ]] || ok=1
check "matching download exits 0 and is in place" 0 "$rc" "$ok"
: > "$STUB_LOG"
rc=$(run bash "$T/pinned.sh" --target "$T/out" --model "$QWEN")
called=0; [[ -s "$STUB_LOG" ]] && called=1
grep -q "already present and verified" "$T/run.log" || called=1
check "second run finds it verified, no download" 0 "$rc" "$called"

# 7. unknown model
rc=$(run bash "$SCRIPT" --target "$T/out" --model no-such-model)
check "unknown model exits 2" 2 "$rc"

if [[ "$fails" -ne 0 ]]; then
    echo "test-fetch-slm: $fails failure(s)"
    exit 1
fi
echo "test-fetch-slm: all passed"
