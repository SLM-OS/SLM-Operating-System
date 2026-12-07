#!/usr/bin/env bash
#
# fetch-slm.sh — fetch and SHA256-verify a Small Language Model GGUF
# for the SLM-OS Jetson SLM integration (see docs/specs/slm-integration.md).
#
# Default model: Qwen2.5-1.5B-Instruct-Q4_K_M (~1.0 GB), the M5 demo target.
# Fall-back model: Llama-3.2-1B-Instruct-Q4_K_M (~0.8 GB), the spec's
# tokenizer-risk fallback.
#
# Output directory defaults to ./build/slm-models/. The script is idempotent:
# a file already on disk that matches the registered SHA256 is left alone.
#
# Every model has a pinned SHA256 (#1398). A download is written to its
# final name only after its hash matches the pin; on a mismatch the script
# deletes it and exits 5. A model with no valid pin is refused (exit 4)
# before anything is downloaded.
#
# Usage:
#   scripts/fetch-slm.sh [--target DIR] [--model NAME] [--verify-only]
#                        [--print-sha] [--list]
#
# Options:
#   --target DIR     Where to put the GGUF (default: ./build/slm-models)
#   --model NAME     Which model to fetch from the registry below
#                    (default: qwen2.5-1.5b-instruct-q4_k_m).
#   --verify-only    Don't download; just verify the file already on disk.
#   --print-sha      Compute the SHA256 of the on-disk file and print it.
#   --list           List the registered models and exit.
#
# Exit codes: 0 verified, 1 file missing, 2 usage, 3 missing tool or old
# bash, 4 no valid pin for the model, 5 SHA256 mismatch.

set -euo pipefail

# Bash 4+ is required for `declare -A` (associative arrays). macOS ships
# bash 3.2 by default; install GNU bash via Homebrew or run from a Linux
# host. Linux distributions have bash 4+ as default since ~2010.
if (( BASH_VERSINFO[0] < 4 )); then
    echo "fetch-slm.sh: bash 4+ required (current: $BASH_VERSION)." >&2
    echo "  On macOS: brew install bash; then: /opt/homebrew/bin/bash $0 ..." >&2
    exit 3
fi

# -----------------------------------------------------------------------------
# Model registry. Every entry needs a 64-hex-digit SHA256 pin; the pin is the
# model's identity (the D1 comparison runs SLM-OS, llama.cpp and Ollama on
# the same GGUF). To add a model, download it once by hand, hash it with
# sha256sum, check the hash against the publisher's (Hugging Face shows it
# on the file page), and add it here. A file the upstream replaces later
# fails the check with exit 5 instead of being accepted.
#
# Pins (#1398, both downloaded 2026-12-06 from the URLs below):
#   qwen2.5-1.5b-instruct-q4_k_m: the bench/475 file, 1117320736 bytes.
#   llama-3.2-1b-instruct-q4_k_m: 807694464 bytes.
# -----------------------------------------------------------------------------

declare -A MODEL_URL=(
    [qwen2.5-1.5b-instruct-q4_k_m]="https://huggingface.co/Qwen/Qwen2.5-1.5B-Instruct-GGUF/resolve/main/qwen2.5-1.5b-instruct-q4_k_m.gguf"
    [llama-3.2-1b-instruct-q4_k_m]="https://huggingface.co/bartowski/Llama-3.2-1B-Instruct-GGUF/resolve/main/Llama-3.2-1B-Instruct-Q4_K_M.gguf"
)

declare -A MODEL_SHA256=(
    [qwen2.5-1.5b-instruct-q4_k_m]="6a1a2eb6d15622bf3c96857206351ba97e1af16c30d7a74ee38970e434e9407e"
    [llama-3.2-1b-instruct-q4_k_m]="6f85a640a97cf2bf5b8e764087b1e83da0fdb51d7c9fab7d0fece9385611df83"
)

declare -A MODEL_SIZE_MB=(
    [qwen2.5-1.5b-instruct-q4_k_m]="1014"
    [llama-3.2-1b-instruct-q4_k_m]="808"
)

declare -A MODEL_FILE=(
    [qwen2.5-1.5b-instruct-q4_k_m]="qwen2.5-1.5b-instruct-q4_k_m.gguf"
    [llama-3.2-1b-instruct-q4_k_m]="llama-3.2-1b-instruct-q4_k_m.gguf"
)

# -----------------------------------------------------------------------------
# CLI parsing
# -----------------------------------------------------------------------------
TARGET_DIR="./build/slm-models"
MODEL_NAME="qwen2.5-1.5b-instruct-q4_k_m"
VERIFY_ONLY=0
PRINT_SHA=0
LIST_ONLY=0

usage() {
    # The leading comment block above runs from line 2 to the first blank
    # line ahead of `set -euo pipefail`; this `sed` extracts that range.
    # Keep at least one blank line between the comment block and the
    # first executable statement, otherwise --help output is wrong.
    sed -n '2,/^$/p' "$0" | sed 's/^# \?//'
    exit "${1:-0}"
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --target)       TARGET_DIR="$2"; shift 2 ;;
        --target=*)     TARGET_DIR="${1#*=}"; shift ;;
        --model)        MODEL_NAME="$2"; shift 2 ;;
        --model=*)      MODEL_NAME="${1#*=}"; shift ;;
        --verify-only)  VERIFY_ONLY=1; shift ;;
        --print-sha)    PRINT_SHA=1; shift ;;
        --list)         LIST_ONLY=1; shift ;;
        -h|--help)      usage 0 ;;
        *)              echo "fetch-slm.sh: unknown argument: $1" >&2; usage 2 ;;
    esac
done

if [[ "$LIST_ONLY" -eq 1 ]]; then
    printf '%-40s %8s   %s\n' "model" "size_mb" "url"
    for name in "${!MODEL_URL[@]}"; do
        printf '%-40s %8s   %s\n' "$name" "${MODEL_SIZE_MB[$name]}" "${MODEL_URL[$name]}"
    done
    exit 0
fi

if [[ -z "${MODEL_URL[$MODEL_NAME]:-}" ]]; then
    echo "fetch-slm.sh: unknown model '$MODEL_NAME'" >&2
    echo "Run with --list to see registered models." >&2
    exit 2
fi

# -----------------------------------------------------------------------------
# Dependency check. We use sha256sum + curl; both are universally available
# on the labctl host and any Linux dev machine. macOS dev users can install
# coreutils to get sha256sum.
# -----------------------------------------------------------------------------
for tool in curl sha256sum; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "fetch-slm.sh: required tool '$tool' is not on PATH." >&2
        exit 3
    fi
done

URL="${MODEL_URL[$MODEL_NAME]}"
EXPECTED_SHA="${MODEL_SHA256[$MODEL_NAME]}"
FILENAME="${MODEL_FILE[$MODEL_NAME]}"
DEST="${TARGET_DIR}/${FILENAME}"

# -----------------------------------------------------------------------------
# Helpers
# -----------------------------------------------------------------------------
compute_sha() {
    sha256sum "$1" | awk '{print $1}'
}

verify_file() {
    local file="$1" expected="$2"
    local actual; actual=$(compute_sha "$file")
    if [[ "$actual" != "$expected" ]]; then
        echo "fetch-slm.sh: SHA256 mismatch for '$file'." >&2
        echo "  expected: $expected" >&2
        echo "  actual:   $actual" >&2
        return 5
    fi
    return 0
}

# A model without a valid pin is refused before any download or check, so
# an unverified file never lands under its final name (#1398).
if [[ ! "$EXPECTED_SHA" =~ ^[0-9a-f]{64}$ ]]; then
    echo "fetch-slm.sh: no valid SHA256 pin for '$MODEL_NAME' ('$EXPECTED_SHA')." >&2
    echo "  Add the 64-hex-digit hash to MODEL_SHA256 in scripts/fetch-slm.sh." >&2
    exit 4
fi

mkdir -p "$TARGET_DIR"

# -----------------------------------------------------------------------------
# Print-only path
# -----------------------------------------------------------------------------
if [[ "$PRINT_SHA" -eq 1 ]]; then
    if [[ ! -f "$DEST" ]]; then
        echo "fetch-slm.sh: nothing to hash — '$DEST' does not exist." >&2
        exit 1
    fi
    compute_sha "$DEST"
    exit 0
fi

# -----------------------------------------------------------------------------
# Verify-only path: don't touch the network.
# -----------------------------------------------------------------------------
if [[ "$VERIFY_ONLY" -eq 1 ]]; then
    if [[ ! -f "$DEST" ]]; then
        echo "fetch-slm.sh: file not found at '$DEST' (use without --verify-only to download)." >&2
        exit 1
    fi
    rc=0; verify_file "$DEST" "$EXPECTED_SHA" || rc=$?
    [[ "$rc" -eq 0 ]] || exit "$rc"
    echo "OK: $DEST  (sha256=$EXPECTED_SHA)"
    exit 0
fi

# -----------------------------------------------------------------------------
# Idempotent download. If the file is already there and matches the pin,
# we're done. Otherwise fetch to a `.part` sibling and atomically rename
# only after SHA256 verification, so a half-finished transfer never gets
# mistaken for a complete file on the next run.
# -----------------------------------------------------------------------------
if [[ -f "$DEST" ]]; then
    actual=$(compute_sha "$DEST")
    if [[ "$actual" == "$EXPECTED_SHA" ]]; then
        echo "OK: $DEST already present and verified (sha256=$EXPECTED_SHA)"
        exit 0
    fi
    echo "fetch-slm.sh: $DEST exists but SHA256 mismatched ($actual); re-downloading." >&2
    rm -f "$DEST"
fi

PART="${DEST}.part"
trap 'rm -f "$PART"' EXIT

echo "Downloading $MODEL_NAME (~${MODEL_SIZE_MB[$MODEL_NAME]} MB) → $DEST"
echo "  URL: $URL"
# --retry 3 / --retry-delay 5 / --connect-timeout 30 — Hugging Face's CDN
# occasionally times out on ~1 GB transfers; transient failures shouldn't
# leave the developer to manually retry.
curl --fail --location --show-error \
     --retry 3 --retry-delay 5 --connect-timeout 30 \
     --output "$PART" "$URL"
echo "Download complete: $(stat --format='%s' "$PART") bytes"

# On a mismatch the EXIT trap deletes the .part file: nothing is left at
# $DEST, and the exit code is 5.
rc=0; verify_file "$PART" "$EXPECTED_SHA" || rc=$?
[[ "$rc" -eq 0 ]] || exit "$rc"
mv -f "$PART" "$DEST"
trap - EXIT
echo "OK: $DEST  (sha256=$EXPECTED_SHA)"
