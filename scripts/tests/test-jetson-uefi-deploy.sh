#!/usr/bin/env bash
# test-jetson-uefi-deploy.sh — host test for scripts/jetson-uefi-deploy.sh
# (#1187). Runs the real script with ssh/scp replaced by local shims and
# the board's commands (fsck.vfat, mount, nvme, blockdev, efibootmgr,
# systemctl, ...) replaced by stubs that log each call, then checks:
#   - the drive cache is flushed and the caches dropped after the write
#     and BEFORE the after-write fsck and the fresh-mount sha256 check,
#     and BootNext/reboot come only after both;
#   - a dirty FAT before the write stops it before any read-write mount;
#   - a dirty FAT after the write, or a fresh mount that still shows the
#     old file (a lost write), fails the run with no BootNext and no
#     reboot;
#   - BOOT=none, --put, --rm and --check do what their usage says.
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
SCRIPT="$HERE/../jetson-uefi-deploy.sh"
T=$(mktemp -d)
trap 'kill "${READER:-0}" 2>/dev/null; rm -rf "$T"' EXIT
fails=0
ok()   { echo "  ok   $*"; }
fail() { echo "  FAIL $*"; fails=$((fails + 1)); }

mkdir -p "$T/bin" "$T/rtmp"
LOG="$T/log"

# ---- stubs --------------------------------------------------------------
stub() { printf '#!/usr/bin/env bash\n%s\n' "$2" > "$T/bin/$1"; chmod +x "$T/bin/$1"; }
stub fsck.vfat '
echo "fsck" >> "$T_LOG"
n=$(cat "$T_DIR/fsck_count" 2>/dev/null || echo 0); n=$((n + 1)); echo $n > "$T_DIR/fsck_count"
[ "${FSCK_FAIL_AT:-0}" != "$n" ] || { echo "FAT differs"; exit 1; }
exit 0'
# mount [-o ro] <dev> <mnt>: the mount point becomes a link to the fake
# ESP; with STALE_RO=1 a read-only mount shows the pre-write copy (what
# a lost write looks like after the caches are dropped).
stub mount '
ro=0; if [ "$1" = "-o" ]; then [ "$2" = ro ] && ro=1; shift 2; fi
mnt="$2"; echo "mount ro=$ro" >> "$T_LOG"
src="$T_DIR/esp"; [ "$ro" = 1 ] && [ "${STALE_RO:-0}" = 1 ] && src="$T_DIR/esp-stale"
rmdir "$mnt" && ln -s "$src" "$mnt"'
stub umount '
mnt="$1"; [ -L "$mnt" ] || exit 32
echo "umount" >> "$T_LOG"; rm "$mnt"; mkdir "$mnt"'
stub sync 'echo "sync${1:+ dev}" >> "$T_LOG"'
stub lsblk 'echo nvme0n1'
stub nvme 'echo "nvme $1 $2" >> "$T_LOG"'
stub blockdev 'echo "blockdev $1" >> "$T_LOG"'
stub efibootmgr '
if [ "${1:-}" = "--bootnext" ]; then echo "bootnext $2" >> "$T_LOG"; exit 0; fi
printf "BootCurrent: 0001\nBootOrder: 0009,0001\nBoot0001* UEFI SD Device\tVenHw()\nBoot000E* SLM-OS NVMe\tHD()/File(x)\n"'
stub systemctl 'echo "systemctl $*" >> "$T_LOG"'
# ssh runs the remote command line locally; scp copies to $T/rtmp.
printf '#!/usr/bin/env bash\nexec bash -c "$*"\n' > "$T/sshshim"
printf '#!/usr/bin/env bash\ncp "$1" "${2#root@*:}"\n' > "$T/scpshim"

# drop_caches is a FIFO whose reader logs each write in order.
mkfifo "$T/drop"
( while true; do while read -r l; do echo "drop_caches $l" >> "$LOG"; done < "$T/drop"; done ) &
READER=$!

export T_LOG="$LOG" T_DIR="$T" PATH="$T/bin:$PATH"
export JUD_SSH="bash $T/sshshim" JUD_SCP="bash $T/scpshim" JUD_RTMP="$T/rtmp" JUD_DROP_CACHES="$T/drop"
export WAIT_SECS=5

mkpe() {  # <file> <tag>: smallest file check_pe accepts, tagged so contents differ
    python3 -I -c '
import sys
b = bytearray(0x48); b[0:2] = b"MZ"; b[0x3C:0x40] = (0x40).to_bytes(4, "little"); b[0x40:0x44] = b"PE\0\0"
open(sys.argv[1], "wb").write(bytes(b) + sys.argv[2].encode())' "$1" "$2"
}
mkpe "$T/new.efi" new
mkpe "$T/old.efi" old
printf 'not a pe' > "$T/text.bin"

reset() {
    rm -rf "$T/esp" "$T/esp-stale"; : > "$LOG"; rm -f "$T/fsck_count"
    mkdir -p "$T/esp/EFI/SLMOS" "$T/esp-stale/EFI/SLMOS"
    cp "$T/old.efi" "$T/esp/EFI/SLMOS/SLMOS.efi"
    cp "$T/old.efi" "$T/esp-stale/EFI/SLMOS/SLMOS.efi"
}
run() { "$SCRIPT" "$@" > "$T/out" 2>&1; rc=$?; sleep 1.5; return $rc; }
# Line number of the first log line matching $1 after line $2 (0 = none).
at() { awk -v re="$1" -v from="${2:-0}" 'NR > from && $0 ~ re { print NR; exit }' "$LOG"; }
has() { grep -qE "$1" "$LOG"; }
show() { sed 's/^/       | /' "$T/out" "$LOG"; }

echo "test-jetson-uefi-deploy:"

# 1. Deploy: order of the steps.
reset
if run 192.0.2.1 "$T/new.efi"; then
    w=$(at '^mount ro=0'); u=$(at '^umount' "$w"); fl=$(at '^sync dev' "$u")
    nv=$(at '^nvme flush /dev/nvme0n1' "$u"); bd=$(at '^blockdev --flushbufs' "$u")
    dc=$(at '^drop_caches 3' "$u"); f2=$(at '^fsck' "$dc"); ro=$(at '^mount ro=1' "$f2")
    bn=$(at '^bootnext 000E' "$ro"); rb=$(at '^systemctl reboot' "$bn")
    if [ -n "$w" ] && [ -n "$fl" ] && [ -n "$nv" ] && [ -n "$bd" ] && [ -n "$dc" ] \
       && [ -n "$f2" ] && [ -n "$ro" ] && [ -n "$bn" ] && [ -n "$rb" ] \
       && [ "$(at '^fsck')" -lt "$w" ]; then
        ok "deploy: fsck, write, umount, flush (fsync dev + nvme flush), drop caches, fsck, ro sha, BootNext, reboot"
    else fail "deploy: step order wrong"; show; fi
    cmp -s "$T/new.efi" "$T/esp/EFI/SLMOS/SLMOS.efi" && ok "deploy: image written" || fail "deploy: image not on the ESP"
else fail "deploy: exited non-zero"; show; fi

# 2. Dirty FAT before the write: no read-write mount.
reset
if FSCK_FAIL_AT=1 run 192.0.2.1 "$T/new.efi"; then fail "dirty-before: succeeded"; show
elif has '^mount ro=0'; then fail "dirty-before: mounted read-write"; show
else ok "dirty-before: refused, nothing mounted read-write"; fi

# 3. Dirty FAT after the write: no BootNext, no reboot.
reset
if FSCK_FAIL_AT=2 run 192.0.2.1 "$T/new.efi"; then fail "dirty-after: succeeded"; show
elif has '^bootnext|^systemctl'; then fail "dirty-after: still set BootNext or rebooted"; show
else ok "dirty-after: failed with no BootNext and no reboot"; fi

# 4. Lost write (fresh mount still shows the old file): no BootNext.
reset
if STALE_RO=1 run 192.0.2.1 "$T/new.efi"; then fail "lost-write: succeeded"; show
elif has '^bootnext|^systemctl'; then fail "lost-write: still set BootNext or rebooted"; show
elif grep -q "checksum mismatch" "$T/out"; then ok "lost-write: checksum mismatch, no BootNext"
else fail "lost-write: wrong failure"; show; fi

# 5. BOOT=none: flushed and verified, no BootNext, no reboot.
reset
if BOOT=none run 192.0.2.1 "$T/new.efi" && has '^nvme flush' && ! has '^bootnext|^systemctl' \
   && grep -q "safe to power-cycle" "$T/out"; then ok "BOOT=none: flushed, no BootNext, no reboot"
else fail "BOOT=none"; show; fi

# 6. Not a PE image: refused before anything is copied.
reset
if run 192.0.2.1 "$T/text.bin"; then fail "non-PE: accepted"; show
elif [ -s "$LOG" ]; then fail "non-PE: touched the board"; show
else ok "non-PE: refused on the host"; fi

# 7. --put / --rm with the same checks; bad paths refused.
reset
if run --put 192.0.2.1 "$T/new.efi" EFI/BOOT/BOOTAA64.efi \
   && cmp -s "$T/new.efi" "$T/esp/EFI/BOOT/BOOTAA64.efi" \
   && [ -n "$(at '^drop_caches 3' "$(at '^umount')")" ] && ! has '^bootnext'; then
    ok "--put: written, flushed, verified, no BootNext"
else fail "--put"; show; fi
: > "$LOG"; rm -f "$T/fsck_count"
if run --rm 192.0.2.1 EFI/BOOT/BOOTAA64.efi && [ ! -e "$T/esp/EFI/BOOT/BOOTAA64.efi" ] \
   && [ ! -e "$T/esp/EFI/BOOT" ] && [ -n "$(at '^drop_caches 3' "$(at '^umount')")" ] \
   && grep -q "absent (fresh mount" "$T/out"; then
    ok "--rm: removed (and the empty directory), flushed, verified absent"
else fail "--rm"; show; fi
if run --put 192.0.2.1 "$T/new.efi" ../x.efi || run --rm 192.0.2.1 /EFI/x; then fail "bad ESP path accepted"
else ok "bad ESP paths refused"; fi

# 8. --check: read-only.
reset
if run --check 192.0.2.1 "$(sha256sum "$T/old.efi" | cut -d' ' -f1)" && ! has '^mount ro=0' \
   && has '^drop_caches 3' && grep -q "BootOrder" "$T/out"; then ok "--check: read-only, sha matches, boot variables shown"
else fail "--check"; show; fi
reset
if run --check 192.0.2.1 "$(sha256sum "$T/new.efi" | cut -d' ' -f1)"; then fail "--check: wrong sha accepted"
else ok "--check: wrong sha fails"; fi

[ "$fails" -eq 0 ] && echo "test-jetson-uefi-deploy: PASS" || { echo "test-jetson-uefi-deploy: $fails FAILED"; exit 1; }
