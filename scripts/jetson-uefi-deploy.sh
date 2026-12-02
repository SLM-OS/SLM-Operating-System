#!/usr/bin/env bash
#
# jetson-uefi-deploy.sh — stage an SLM-OS PE image for UEFI-direct boot
# on a Jetson Orin Nano and boot it once (#26), and make other writes to
# the NVMe ESP with the same on-disk checks (#1187).
#
# Board layout this expects (set up 2026-11-02 on jetson-nano-2, see
# docs/deploy/jetson-uefi-direct.md):
#   - Linux runs from the SD card (the deploy host).
#   - NVMe partition 2 is a FAT32 ESP labelled SLMOS-ESP.
#   - A UEFI boot entry labelled "SLM-OS NVMe" points at
#     \EFI\SLMOS\SLMOS.efi on that ESP.
#
# Usage:
#   jetson-uefi-deploy.sh <board-ip> [slmos.bin]       deploy (default)
#   jetson-uefi-deploy.sh --put <board-ip> <file> <esp-path>
#   jetson-uefi-deploy.sh --rm  <board-ip> <esp-path>
#   jetson-uefi-deploy.sh --check <board-ip> [sha256]  read-only check
#
# Every write is one ESP transaction, run over SSH on the board's SD
# Linux (FAT hygiene, #1187):
#   1. fsck.vfat -n the ESP; refuse to write if it reports errors
#   2. mount, apply the writes, sync, umount
#   3. flush the drive's volatile write cache: fsync the partition's
#      block device (the kernel sends a FLUSH; vfat has no sync_fs, so
#      neither `sync` nor `umount` does) and `nvme flush` on NVMe
#   4. drop the page, dentry and buffer caches, so what follows is read
#      from the drive, not from memory
#   5. fsck.vfat -n again, then check every written file's sha256 (and
#      every removed file's absence) from a fresh read-only mount
# Only then is the board rebooted (deploy) or the script done (--put,
# --rm, BOOT=none): a hard power cycle after a successful run cannot
# lose the write. #1187 lost an ESP update to a power cut 22 s after a
# sync + umount: the SPCC drive has its volatile write cache on.
#
# Deploy then sets `efibootmgr --bootnext <SLM-OS NVMe entry>` and runs
# `systemctl reboot`. BOOT=none stops after the verified write (no
# BootNext, no reboot), for a board whose BootOrder already starts
# SLM-OS; power-cycle it after.
#
# BootNext is consumed by the firmware on the next boot; a power cycle
# (labctl power_cycle) then follows BootOrder. On a board whose BootOrder
# falls through to the SD entry (jetson-nano-1) that is SD Linux; on
# jetson-nano-2, whose BootOrder starts with "SLM-OS Direct" since
# 2026-11-30 (#25), it is UEFI-direct SLM-OS, and SD Linux is reached
# with F11 -> "UEFI SD Device" (docs/deploy/jetson-uefi-direct.md).
# Capture the console with labctl serial_capture after this returns.
#
# --put copies a file to a path on the ESP (for example the BOOTAA64
# procedure in docs/deploy/jetson-uefi-direct.md); --rm deletes one.
# --check runs only steps 1, 4 and the sha256 read (no write) and
# prints the ESP's \EFI\SLMOS listing and the boot variables.
#
# Test hooks (scripts/tests/test-jetson-uefi-deploy.sh): JUD_SSH and
# JUD_SCP replace the ssh and scp commands, JUD_RTMP the remote staging
# directory (/tmp); JUD_DROP_CACHES replaces /proc/sys/vm/drop_caches on
# the remote side.

set -euo pipefail

MODE=deploy
case "${1:-}" in
    --put) MODE=put; shift ;;
    --rm) MODE=rm; shift ;;
    --check) MODE=check; shift ;;
esac

BOARD="${1:?usage: $0 [--put|--rm|--check] <board-ip> ...}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ESP_DEV="${ESP_DEV:-/dev/disk/by-partlabel/SLMOS-ESP}"
ENTRY_LABEL="${ENTRY_LABEL:-SLM-OS NVMe}"
BOOT="${BOOT:-next}"
case "$BOOT" in next|none) ;; *) echo "jetson-uefi-deploy: BOOT must be next or none" >&2; exit 2 ;; esac
if [ -n "${JUD_SSH:-}" ]; then read -r -a SSH <<< "$JUD_SSH"
else SSH=(ssh -o BatchMode=yes -o ConnectTimeout=5 "root@$BOARD"); fi
if [ -n "${JUD_SCP:-}" ]; then read -r -a SCP <<< "$JUD_SCP"
else SCP=(scp -q -o BatchMode=yes); fi
RTMP="${JUD_RTMP:-/tmp}"   # remote staging directory

die() { echo "jetson-uefi-deploy: $*" >&2; exit 2; }

# Refuse anything that is not a PE32+ image: the firmware would just
# skip it and boot the next entry, which looks like a silent hang of
# SLM-OS.
check_pe() {
    python3 -I - "$1" <<'PY'
import struct, sys
with open(sys.argv[1], "rb") as f:
    hdr = f.read(0x40)
    assert hdr[:2] == b"MZ", "no MZ signature"
    pe = struct.unpack("<I", hdr[0x3C:0x40])[0]
    f.seek(pe)
    assert f.read(4) == b"PE\0\0", "no PE signature"
PY
}

# ESP paths are relative to the ESP root, '/'-separated, no '..'.
check_esp_path() {
    case "$1" in
        ""|/*|*..*|*:*) die "bad ESP path '$1' (relative, no '..' or ':')" ;;
    esac
}

OPS=()        # cp:<remote tmp>:<esp path>:<sha256> | rm:<esp path>
UPLOAD=()     # local file, remote tmp
case "$MODE" in
    deploy)
        IMG="${2:-$ROOT/build/kernel/slmos.bin}"
        [ -f "$IMG" ] || die "$IMG not found"
        check_pe "$IMG"
        UPLOAD=("$IMG" "$RTMP/slmos-uefi.efi")
        OPS=("cp:$RTMP/slmos-uefi.efi:EFI/SLMOS/SLMOS.efi:$(sha256sum "$IMG" | cut -d' ' -f1)")
        ;;
    put)
        SRC="${2:?usage: $0 --put <board-ip> <file> <esp-path>}"
        DST="${3:?usage: $0 --put <board-ip> <file> <esp-path>}"
        [ -f "$SRC" ] || die "$SRC not found"
        check_esp_path "$DST"
        case "$DST" in *.efi|*.EFI) check_pe "$SRC" ;; esac
        UPLOAD=("$SRC" "$RTMP/slmos-esp-put.bin")
        OPS=("cp:$RTMP/slmos-esp-put.bin:$DST:$(sha256sum "$SRC" | cut -d' ' -f1)")
        BOOT=none
        ;;
    rm)
        DST="${2:?usage: $0 --rm <board-ip> <esp-path>}"
        check_esp_path "$DST"
        OPS=("rm:$DST")
        BOOT=none
        ;;
    check)
        OPS=("check:EFI/SLMOS/SLMOS.efi:${2:-}")
        BOOT=none
        ;;
esac

# The board may still be coming back from a power cycle: wait for its
# SD Linux to answer SSH (bounded by WAIT_SECS, default 240).
deadline=$((SECONDS + ${WAIT_SECS:-240}))
until "${SSH[@]}" true 2>/dev/null; do
    if [ "$SECONDS" -ge "$deadline" ]; then
        echo "jetson-uefi-deploy: $BOARD not reachable over SSH" >&2
        exit 1
    fi
    sleep 3
done

if [ "${#UPLOAD[@]}" -gt 0 ]; then
    "${SCP[@]}" "${UPLOAD[0]}" "root@$BOARD:${UPLOAD[1]}"
fi

# ssh joins its arguments into one remote command line, so quote each
# one (the entry label contains a space).
"${SSH[@]}" "bash -s -- $(printf '%q ' "$ESP_DEV" "$ENTRY_LABEL" "$BOOT" "$MODE" "${OPS[@]}")" <<'REMOTE'
set -euo pipefail
esp_dev="$1"; label="$2"; boot="$3"; mode="$4"; shift 4
drop="${JUD_DROP_CACHES:-/proc/sys/vm/drop_caches}"

fsck_or_die() {
    fsck.vfat -n "$esp_dev" >/dev/null 2>&1 || {
        echo "fsck.vfat -n reports errors on $esp_dev $1" >&2
        fsck.vfat -n "$esp_dev" >&2 || true
        exit 1
    }
}

# Push everything written so far to the drive's media and forget the
# cached copies (#1187): fsync on the block device issues a FLUSH
# (blkdev_fsync); `nvme flush` asks the namespace directly; then the
# caches are dropped so the checks below read the drive.
flush_esp() {
    sync
    sync "$esp_dev"
    local disk
    disk=$(lsblk -no PKNAME "$(readlink -f "$esp_dev")" 2>/dev/null | head -n1 || true)
    case "$disk" in
        nvme*) if command -v nvme >/dev/null 2>&1; then
                   nvme flush "/dev/$disk" >/dev/null
               else
                   echo "nvme-cli missing: relying on the block-device fsync flush" >&2
               fi ;;
    esac
    blockdev --flushbufs "$esp_dev"
    echo 3 > "$drop"
}

fsck_or_die "BEFORE the write; not writing"
mnt=$(mktemp -d)
cleanup() { umount "$mnt" 2>/dev/null || true; rmdir "$mnt" 2>/dev/null || true; }
trap cleanup EXIT

if [ "$mode" = check ]; then
    flush_esp
    mount -o ro "$esp_dev" "$mnt"
    IFS=: read -r _ path want <<< "$1"
    got=$(sha256sum "$mnt/$path" | cut -d' ' -f1)
    listing=$(cd "$mnt/EFI/SLMOS" && ls -la --time-style=+%FT%T 2>/dev/null | tail -n +2 || true)
    umount "$mnt"
    echo "esp: fsck clean; fresh-mount $path sha256=$got"
    [ -z "$want" ] || [ "$got" = "$want" ] || { echo "esp: MISMATCH, expected $want" >&2; exit 1; }
    echo "esp: \\EFI\\SLMOS:"; echo "$listing" | sed 's/^/  /'
    efibootmgr | grep -E '^Boot(Current|Next|Order)' | sed 's/^/efi: /' || true
    exit 0
fi

mount "$esp_dev" "$mnt"
for op in "$@"; do
    IFS=: read -r kind a b _ <<< "$op"
    case "$kind" in
        cp) mkdir -p "$mnt/$(dirname "$b")"; cp "$a" "$mnt/$b" ;;
        rm) rm -f "$mnt/$a"; rmdir "$mnt/$(dirname "$a")" 2>/dev/null || true ;;
    esac
done
sync
umount "$mnt"
flush_esp
fsck_or_die "AFTER the write (on disk, caches dropped)"
mount -o ro "$esp_dev" "$mnt"
for op in "$@"; do
    IFS=: read -r kind a b want <<< "$op"
    case "$kind" in
        cp) got=$(sha256sum "$mnt/$b" | cut -d' ' -f1)
            [ "$got" = "$want" ] || { echo "checksum mismatch on ESP for $b (fresh mount): $got" >&2; exit 1; }
            echo "esp: $b sha256=${got:0:12} (fresh mount, caches dropped)" ;;
        rm) [ ! -e "$mnt/$a" ] || { echo "esp: $a still present after rm (fresh mount)" >&2; exit 1; }
            echo "esp: $a absent (fresh mount, caches dropped)" ;;
    esac
done
umount "$mnt"; rmdir "$mnt"; trap - EXIT
echo "esp: fsck clean before and after; drive cache flushed"
if [ "$boot" = "none" ]; then
    echo "done: no BootNext, no reboot; safe to power-cycle"
    exit 0
fi
entry=$(efibootmgr | awk -v l="$label" '
    { name = $0; sub(/^Boot[0-9A-Fa-f]+\*? /, "", name); sub(/\t.*/, "", name) }
    name == l { print substr($1, 5, 4); exit }')
[ -n "$entry" ] || { echo "no UEFI boot entry labelled '$label'" >&2; exit 1; }
efibootmgr --bootnext "$entry" >/dev/null
echo "BootNext=$entry; rebooting"
(sleep 1; systemctl reboot) >/dev/null 2>&1 &
REMOTE
