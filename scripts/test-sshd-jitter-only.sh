#!/usr/bin/env bash
#
# test-sshd-jitter-only.sh — end-to-end check of the jitter-only refusal
# (#1648) on QEMU ARM64.
#
# Boots a NET_SSHD=ON NET_SSHD_AUTOSTART=ON QEMU_VIRT kernel (direct
# -kernel load, as `make run` does) twice:
#
#   jitter-only  -machine virt,dtb-randomness=off: QEMU leaves rng-seed
#                and kaslr-seed out of the DTB, there is no EFI stub and
#                cortex-a76 has no RNDR, so the boot has no seed source.
#                Expected: the [RNG] refusal for sshd autostart, for a
#                typed `sshd start` and for `sshd regenerate-host-key`,
#                and no listener.
#   seeded       the same kernel with QEMU's DTB seeds (the default
#                machine). Expected: no refusal, autostart listening.
#                Needs the kernel to read QEMU's DTB on a direct boot
#                (the QEMU DTB seeding fix); without it this boot is
#                jitter-only too and this leg fails.
#
# Usage: scripts/test-sshd-jitter-only.sh <slmos.elf> [timeout-seconds] [out-dir]
# Exit status: 0 when both boots show what they should, 1 otherwise.
# QEMU runs under the systemd-run memory/CPU guard `make test` uses
# (CLAUDE.md "QEMU safeguards") when a user systemd session exists.

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ELF="${1:?usage: $0 <slmos.elf> [timeout] [out-dir]}"
TIMEOUT="${2:-240}"
OUT_DIR="${3:-$ROOT/build/sshd-jitter-only}"
[ -f "$ELF" ] || { echo "test-sshd-jitter-only: missing $ELF" >&2; exit 2; }
command -v qemu-system-aarch64 >/dev/null || { echo "qemu-system-aarch64 not found" >&2; exit 2; }
mkdir -p "$OUT_DIR"

GUARD=()
if command -v systemd-run >/dev/null 2>&1 && systemd-run --user --scope -q true >/dev/null 2>&1; then
    GUARD=(systemd-run --user --scope -q -p MemoryMax=3G -p CPUQuota=200%)
fi

# boot <name> <machine> <cmd>|<cmd>... — boots, types each command after a
# prompt, leaves the console in $OUT_DIR/<name>.log.
boot() {
    local name="$1" machine="$2" cmds="$3"
    local log="$OUT_DIR/$name.log" fifo="$OUT_DIR/$name.fifo"
    : >"$log"
    rm -f "$fifo"
    mkfifo "$fifo"
    exec 9<>"$fifo"
    set +e
    ${GUARD[@]+"${GUARD[@]}"} timeout "$TIMEOUT" \
        qemu-system-aarch64 -machine "$machine" -cpu cortex-a76 -smp cores=4 -m 1G \
            -nographic -accel tcg,tb-size=128 -no-reboot \
            -global virtio-mmio.force-legacy=false \
            -device virtio-net-device,netdev=net0 -netdev user,id=net0 \
            -kernel "$ELF" >"$log" 2>&1 <&9 &
    local pid=$!
    set -e
    local seen
    prompts() { grep -a -c "slmos>" "$log" || true; }
    wait_for() {
        while kill -0 "$pid" 2>/dev/null; do
            [ "$(prompts)" -ge "$1" ] && return 0
            sleep 0.5
        done
        return 1
    }
    if wait_for 1; then
        IFS='|' read -r -a list <<<"$cmds"
        for c in "${list[@]}"; do
            [ -n "$c" ] || continue
            seen=$(prompts)
            printf '%s\r' "$c" >&9
            wait_for $((seen + 1)) || break
        done
    fi
    sleep 0.3
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
    exec 9>&-
    rm -f "$fifo"
}

fail=0
want() {  # want <log> <fixed string>
    if ! grep -a -q -F -- "$2" "$1"; then
        echo "test-sshd-jitter-only: $(basename "$1") missing: $2" >&2
        fail=1
    fi
}
refuse() {  # refuse <log> <fixed string>
    if grep -a -q -F -- "$2" "$1"; then
        echo "test-sshd-jitter-only: $(basename "$1") must not show: $2" >&2
        fail=1
    fi
}

boot jitter-only "virt,dtb-randomness=off" "sshd start|sshd regenerate-host-key|rng"
J="$OUT_DIR/jitter-only.log"
want "$J" "[RNG] init: source=jitter rng_seed=0B kaslr_seed=0B efi_rng=n/a"
want "$J" "[RNG] boot entropy: jitter-only (credited seed bytes 0 of 32 needed)"
want "$J" "[RNG] refusing sshd autostart: boot entropy is jitter-only: DTB /chosen/rng-seed is missing or unusable (credited seed bytes: rng-seed 0, kaslr-seed 0, EFI_RNG 0 [efi_rng=n/a]; 32 needed) and there is no hardware TRNG; see docs/security.md \"Jitter-only boots\" (#1648)"
want "$J" "[SSHD] autostart: not started (jitter-only boot entropy)"
want "$J" "[RNG] refusing sshd start: boot entropy is jitter-only"
want "$J" "sshd: refused: boot entropy is jitter-only"
want "$J" "[RNG] refusing host-key generation: boot entropy is jitter-only"
want "$J" "boot entropy: jitter-only"
refuse "$J" "autostart: listening"
refuse "$J" "sshd: listening"
refuse "$J" "[SSHD] listening on port"

boot seeded "virt" "sshd status"
S="$OUT_DIR/seeded.log"
want "$S" "[RNG] boot entropy: firmware seed (credited seed bytes 40 of 32 needed)"
want "$S" "[SSHD] autostart: listening on port"
refuse "$S" "[RNG] refusing"
refuse "$S" "boot entropy is jitter-only"

if [ "$fail" -ne 0 ]; then
    echo "test-sshd-jitter-only: FAIL — logs in $OUT_DIR" >&2
    exit 1
fi
echo "test-sshd-jitter-only: PASS (jitter-only boot refuses sshd autostart, sshd start and host-key generation; seeded boot starts sshd)"
