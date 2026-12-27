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
#   - BOOT=none, --put, --rm and --check do what their usage says;
#   - a non-PE image is refused on the host: NOT_PE, exit 6, no traceback;
#   - a missing ESP device node (udev not done, #1328) is waited for, and
#     if it never appears the run fails with ESP_NOT_PRESENT, exit 5,
#     before fsck and with no "fsck.vfat -n reports errors" message;
#   - --session --no-reboot (#1539) sets BootNext to the session entry
#     after the on-disk check and then powers off (systemctl poweroff, no
#     reboot), leaves BootOrder and SLMOS.efi alone; a failed check sets
#     no BootNext and powers nothing off; --no-reboot with any other mode
#     or with BOOT=none is a usage error that touches nothing.
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
SCRIPT="$HERE/../jetson-uefi-deploy.sh"
T=$(mktemp -d)
# All that the script under test starts has T_DIR=$T in its environment, and is
# found by that: a pid noted earlier may belong to another process by now.
end_run() {
    local try pids
    for ((try = 0; try < 50; try++)); do
        pids=$(env -u T_DIR grep -lzxF "T_DIR=$T" /proc/[0-9]*/environ 2>/dev/null |
               while IFS=/ read -r _ _ pid _; do echo "$pid"; done)
        [ -n "$pids" ] || return
        kill -KILL $pids 2>/dev/null
        /bin/sleep 0.1
    done
}
# The jobs are the script under test, the log's reader and the watcher.
trap 'kill -KILL $(jobs -pr) 2>/dev/null; wait 2>/dev/null; end_run; rm -rf "$T"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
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
#
# #1400 review round 4 (C6, C10): MOUNT_FAIL_AT=<n> makes the n-th mount
# of the run fail with mount's own status, 32, not 1; MOUNT_HOOK_AT=<n>
# runs MOUNT_HOOK (a command line) just before the n-th mount, which is
# how a test changes the ESP between two steps of an install;
# MOUNT_PROBE=<command> runs before every mount with MOUNT_N=<n>.
stub mount '
ro=0; if [ "$1" = "-o" ]; then [ "$2" = ro ] && ro=1; shift 2; fi
mnt="$2"
n=$(cat "$T_DIR/mount_count" 2>/dev/null || echo 0); n=$((n + 1)); echo $n > "$T_DIR/mount_count"
[ "${MOUNT_FAIL_AT:-0}" != "$n" ] || { echo "mount-failed" >> "$T_LOG"; exit 32; }
[ "${MOUNT_HOOK_AT:-0}" != "$n" ] || { echo "mount-hook" >> "$T_LOG"; bash -c "$MOUNT_HOOK"; }
[ -z "${MOUNT_PROBE:-}" ] || MOUNT_N=$n "$MOUNT_PROBE"
echo "mount ro=$ro" >> "$T_LOG"
src="$T_DIR/esp"; [ "$ro" = 1 ] && [ "${STALE_RO:-0}" = 1 ] && src="$T_DIR/esp-stale"
rmdir "$mnt" && ln -s "$src" "$mnt"'
stub umount '
mnt="$1"; [ -L "$mnt" ] || exit 32
echo "umount" >> "$T_LOG"; rm "$mnt"; mkdir "$mnt"'
# SYNC_FAIL_AT=<n>[,<n>...]: those syncs of the run fail (the 4th and
# 5th: "4,5"). NVME_FAIL_AT and BLOCKDEV_FAIL_AT=<n>: the n-th nvme
# flush / blockdev --flushbufs of the run fails, with a status that is
# not 1 (review round 4, C4: a flush that fails in the cleanup).
stub sync 'echo "sync${1:+ dev}" >> "$T_LOG"
n=$(cat "$T_DIR/sync_count" 2>/dev/null || echo 0); n=$((n + 1)); echo $n > "$T_DIR/sync_count"
case ",${SYNC_FAIL_AT:-0}," in *",$n,"*) echo "sync-failed" >> "$T_LOG"; exit 1 ;; esac'
stub lsblk 'echo nvme0n1'
stub nvme 'echo "nvme $1 $2" >> "$T_LOG"
n=$(cat "$T_DIR/nvme_count" 2>/dev/null || echo 0); n=$((n + 1)); echo $n > "$T_DIR/nvme_count"
[ "${NVME_FAIL_AT:-0}" != "$n" ] || { echo "nvme-failed" >> "$T_LOG"; exit 5; }'
stub blockdev 'echo "blockdev $1" >> "$T_LOG"
n=$(cat "$T_DIR/blockdev_count" 2>/dev/null || echo 0); n=$((n + 1)); echo $n > "$T_DIR/blockdev_count"
[ "${BLOCKDEV_FAIL_AT:-0}" != "$n" ] || { echo "blockdev-failed" >> "$T_LOG"; exit 3; }'
# find and ls are the real ones, made to fail on request (review round
# 4, C2: a lookup that fails is not "absent"):
#   FIND_FAIL_MATCH=<text>  a find whose arguments contain <text> fails
#                           (status 1, no output), from the
#                           FIND_FAIL_FROM-th such call of the run on;
#   LS_FAIL_MATCH=<text>    an ls whose arguments contain <text> prints
#                           its listing without the name LS_FAIL_OMIT
#                           and exits 2: a listing that stopped part-way.
REAL_FIND=$(command -v find); REAL_LS=$(command -v ls)
stub find '
case "$*" in *"${FIND_FAIL_MATCH:-@none@}"*)
    n=$(cat "$T_DIR/find_count" 2>/dev/null || echo 0); n=$((n + 1)); echo $n > "$T_DIR/find_count"
    [ "$n" -lt "${FIND_FAIL_FROM:-1}" ] || { echo "find-failed" >> "$T_LOG"; exit 1; } ;;
esac
exec '"$REAL_FIND"' "$@"'
stub ls '
case "$*" in *"${LS_FAIL_MATCH:-@none@}"*)
    echo "ls-failed" >> "$T_LOG"
    '"$REAL_LS"' "$@" | grep -vxF -- "${LS_FAIL_OMIT:-@none@}"
    exit 2 ;;
esac
exec '"$REAL_LS"' "$@"'
# efibootmgr keeps its entries in $T/entries ("NNNN label").
stub efibootmgr '
E="$T_DIR/entries"
case "${1:-}" in
  --bootnext) echo "bootnext $2" >> "$T_LOG"; echo "$2" > "$T_DIR/bootnext"; exit 0 ;;
  -N) echo "clearnext" >> "$T_LOG"; rm -f "$T_DIR/bootnext"; exit 0 ;;
  -o|--bootorder) echo "bootorder $2" >> "$T_LOG"; exit 0 ;;
  -b) echo "delete $2" >> "$T_LOG"; grep -v "^$2 " "$E" > "$E.t"; mv "$E.t" "$E"; exit 0 ;;
  -C) while [ $# -gt 0 ]; do case "$1" in -L) l="$2"; shift ;; -l) f="$2"; shift ;; esac; shift; done
      echo "create $l $f" >> "$T_LOG"; echo "0010 $l" >> "$E"; exit 0 ;;
esac
printf "BootCurrent: 0001\n"; [ ! -f "$T_DIR/bootnext" ] || printf "BootNext: %s\n" "$(cat "$T_DIR/bootnext")"; printf "BootOrder: 0009,0001\n"
while read -r n l; do printf "Boot%s* %s\tHD()/File(x)\n" "$n" "$l"; done < "$E"'
# mv, cp and rm are the real ones, made to fail on request (#1400 review
# round 3, C3 and C4: a failure at each step of the --ssh-state install):
#   MV_FAIL_MATCH=<text>  an mv whose arguments contain <text> fails;
#   CP_FAIL_MATCH=<text>  the same for cp;
#   RM_FAIL_MATCH=<text>  the same for rm, from the RM_FAIL_FROM-th such
#                         call of the run on (default: the first).
REAL_MV=$(command -v mv); REAL_CP=$(command -v cp); REAL_RM=$(command -v rm)
stub mv '
case "$*" in *"${MV_FAIL_MATCH:-@none@}"*) echo "mv-failed" >> "$T_LOG"; exit 1 ;; esac
exec '"$REAL_MV"' "$@"'
stub cp '
case "$*" in *"${CP_FAIL_MATCH:-@none@}"*) echo "cp-failed" >> "$T_LOG"; exit 1 ;; esac
exec '"$REAL_CP"' "$@"'
stub rm '
case "$*" in *"${RM_FAIL_MATCH:-@none@}"*)
    n=$(cat "$T_DIR/rm_count" 2>/dev/null || echo 0); n=$((n + 1)); echo $n > "$T_DIR/rm_count"
    [ "$n" -lt "${RM_FAIL_FROM:-1}" ] || { echo "rm-failed" >> "$T_LOG"; exit 1; } ;;
esac
exec '"$REAL_RM"' "$@"'
stub stat 'echo 1'
stub systemctl 'echo "systemctl $*" >> "$T_LOG"'
stub udevadm 'echo "udevadm $*" >> "$T_LOG"'
# With LATE_NODE=<file>, the file appears at the third sleep.
stub sleep '
if [ -n "${LATE_NODE:-}" ]; then
    echo >> "$T_DIR/sleeps"; [ "$(wc -l < "$T_DIR/sleeps")" -lt 3 ] || : > "$LATE_NODE"
fi
exec /bin/sleep "$@"'
# ssh runs the remote command line locally; scp copies to $T/rtmp. Both
# log every call (the reachability probe included), so "the board was
# not contacted" is an empty log.
#
# Transport failures (#1400 review C6), all exit 255 as ssh and scp do:
#   SSH_FAIL_MAIN=1  the call that runs the remote script fails before it
#                    starts (the connection dropped after the upload);
#   SSH_FAIL_RM=1    so does the call that deletes the staging directory;
#   SCP_FAIL_AT=<n>  the n-th scp of the run fails.
# Review round 2, C2:
#   SCP_CORRUPT_AT=<n>  the n-th scp of the run delivers a damaged copy
#                       (one byte more), and reports success;
#   SSH_PROBE_HOOK=<cmd>  run when the script probes for the board, that
#                       is after its host-side checks and before the
#                       upload: what a file changed during the wait is.
# scp also logs the mode and the name of the directory it copies into
# (/usr/bin/stat: `stat` on PATH is a stub).
cat > "$T/sshshim" <<'SHIM'
#!/usr/bin/env bash
echo "ssh-call" >> "$T_LOG"
if [ "$*" = true ] && [ -n "${SSH_PROBE_HOOK:-}" ]; then bash -c "$SSH_PROBE_HOOK"; fi
case "$*" in
    "bash -s "*) [ -z "${SSH_FAIL_MAIN:-}" ] || { echo "ssh-main-failed" >> "$T_LOG"; exit 255; }
        # SSH_DROP_AFTER=<n>: the client goes away after the remote
        # script's n-th line of output; later writes get SIGPIPE.
        if [ -n "${SSH_DROP_AFTER:-}" ]; then
            bash -c "$*" 2>&1 | head -n "$SSH_DROP_AFTER"
            exit "${PIPESTATUS[0]}"
        fi ;;
    "rm -rf "*)  [ -z "${SSH_FAIL_RM:-}" ] || { echo "ssh-rm-failed" >> "$T_LOG"; exit 255; } ;;
esac
exec bash -c "$*"
SHIM
cat > "$T/scpshim" <<'SHIM'
#!/usr/bin/env bash
echo "scp-call" >> "$T_LOG"
dst="${2#root@*:}"
n=$(cat "$T_DIR/scp_count" 2>/dev/null || echo 0); n=$((n + 1)); echo "$n" > "$T_DIR/scp_count"
[ "${SCP_FAIL_AT:-0}" != "$n" ] || { echo "scp-failed" >> "$T_LOG"; exit 255; }
d=$(dirname "$dst")
echo "scp-dir $(/usr/bin/stat -c %a "$d") ${d##*/}" >> "$T_LOG"
cp "$1" "$dst"
[ "${SCP_CORRUPT_AT:-0}" != "$n" ] || { echo "scp-corrupted" >> "$T_LOG"; printf 'X' >> "$dst"; }
SHIM

# drop_caches is a FIFO. Every stub logs through it as well, so the log has
# the order of the writes, however late its reader runs (#1735). The script
# writes a bare number. `<>`: with a reader that opens it again after each
# writer, a write just before the close would be lost. No `read -t`: a timeout in
# the middle of a line loses it.
mkfifo "$T/drop"
( trap - EXIT INT TERM
  while read -r l && [ "$l" != QUIT ]; do
      [ -z "${READER_DELAY:-}" ] || sleep "$READER_DELAY"    # for checking this test
      case "$l" in [0-9]*) l="drop_caches $l" ;; esac
      echo "$l" >> "$LOG"
  done <> "$T/drop" ) &
# Cleans up if this test is killed with no chance to do it: another parent means
# that the test is gone.
( trap - EXIT INT TERM
  me=$BASHPID
  while [ "$(ps -o ppid= -p "$me" | tr -d ' ')" = $$ ]; do sleep 1; done
  end_run
  echo QUIT 1<> "$T/drop"
  rm -rf "$T" ) &

export TMPDIR="$T" T_LOG="$T/drop" T_DIR="$T" PATH="$T/bin:$PATH"
export JUD_SSH="bash $T/sshshim" JUD_SCP="bash $T/scpshim" JUD_RTMP="$T/rtmp" JUD_DROP_CACHES="$T/drop"
export WAIT_SECS=5 ESP_DEV="$T/nvme0n1p2"
# The board's waits, near zero here: the reboot delay after "rebooting"
# (1 s on a board) and one step of the ESP-node wait (1 s on a board, so
# ESP_WAIT_SECS below counts 10 ms steps).
export JUD_REBOOT_DELAY=0 JUD_ESP_TICK=0.01
: > "$T/nvme0n1p2"   # the ESP device node the remote side waits for (#1328)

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
    rm -rf "$T/esp" "$T/esp-stale"; : > "$LOG"; rm -f "$T/fsck_count" "$T/scp_count"
    rm -f "$T/mount_count" "$T/nvme_count" "$T/blockdev_count" "$T/find_count"
    mkdir -p "$T/esp/EFI/SLMOS" "$T/esp-stale/EFI/SLMOS"
    cp "$T/old.efi" "$T/esp/EFI/SLMOS/SLMOS.efi"
    cp "$T/old.efi" "$T/esp-stale/EFI/SLMOS/SLMOS.efi"
    printf '0001 UEFI SD Device\n000E SLM-OS NVMe\n' > "$T/entries"; rm -f "$T/bootnext"
}
# The script starts `(sleep $JUD_REBOOT_DELAY; systemctl reboot) &` last
# and returns at once: when it said "rebooting", wait for the stub to log
# the reboot instead of sleeping a fixed time, which raced under load. The
# FIFO reader appends asynchronously, so a marker goes through the FIFO
# after the run: once the reader has logged it, every earlier write is in
# the log too (no fixed sleep).
logged() {  # <regex>: wait for the line; 60 s is a hang guard
    local end=$((SECONDS + 60))
    until grep -q "$1" "$LOG"; do
        [ "$SECONDS" -lt "$end" ] || { fail "not logged within 60 s: $1"; return; }
        sleep 0.01
    done
}
run() {
    # In the background: a trap waits for a command in the foreground.
    "$SCRIPT" "$@" > "$T/out" 2>&1 < /dev/null &
    wait $!; rc=$?
    ! grep -q "rebooting" "$T/out" || logged '^systemctl reboot'
    ! grep -q "powering off" "$T/out" || logged '^systemctl poweroff'   # --no-reboot (#1539)
    echo SYNC > "$T/drop"
    logged '^SYNC$'
    sed -i '/^SYNC$/d' "$LOG"
    return $rc
}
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
    if cmp -s "$T/new.efi" "$T/esp/EFI/SLMOS/SLMOS.efi" && cmp -s "$T/old.efi" "$T/esp/EFI/SLMOS/SLMOS.efi.prev" \
       && [ ! -e "$T/esp/EFI/SLMOS/SLMOS.new" ]; then ok "deploy: image written, previous kept as SLMOS.efi.prev (#1310)"
    else fail "deploy: image or backup wrong"; show; fi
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

# 6. Not a PE image: refused on the host with NOT_PE, exit 6, a one-line
#    reason and no Python traceback, before anything is copied. Covers a
#    file with no MZ, an MZ file whose PE offset holds no PE signature,
#    --session, and an .efi given to --put.
notpe() {  # <label> <expected reason> <args...>
    local label="$1" why="$2"; shift 2
    reset
    run "$@"; rc=$?
    if [ "$rc" != 6 ]; then fail "$label: exit $rc, expected 6 (NOT_PE)"; show
    elif [ -s "$LOG" ]; then fail "$label: touched the board"; show
    elif ! grep -q "NOT_PE: .* is not a PE image ($why" "$T/out"; then fail "$label: no NOT_PE message"; show
    elif grep -qE "Traceback|AssertionError" "$T/out"; then fail "$label: Python traceback in output"; show
    else ok "$label: NOT_PE, exit 6, nothing copied"; fi
}
python3 -I -c '
import sys
b = bytearray(0x48); b[0:2] = b"MZ"; b[0x3C:0x40] = (0x40).to_bytes(4, "little"); b[0x40:0x44] = b"XX\0\0"
open(sys.argv[1], "wb").write(bytes(b))' "$T/mz-only.bin"
notpe "non-PE deploy" "no MZ signature" 192.0.2.1 "$T/text.bin"
notpe "MZ without PE signature" "no PE signature at offset 0x40" 192.0.2.1 "$T/mz-only.bin"
notpe "non-PE --session" "no MZ signature" --session 192.0.2.1 "$T/text.bin"
notpe "non-PE --put .efi" "no MZ signature" --put 192.0.2.1 "$T/text.bin" EFI/BOOT/BOOTAA64.efi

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
# The listing prints 16 hex digits; a before record's prefix must match
# (found on jetson-nano-1, 2026-12-02: the full-hash compare rejected it).
reset
if run --check 192.0.2.1 "$(sha256sum "$T/old.efi" | cut -c1-16)"; then ok "--check: 16-hex prefix from the listing matches"
else fail "--check: prefix"; show; fi
reset
if run --check 192.0.2.1 "$(sha256sum "$T/new.efi" | cut -c1-16)"; then fail "--check: wrong prefix accepted"
else ok "--check: wrong prefix fails"; fi
# No sha: the skill's before record (Step 1b.7). Exit 0 with the listing
# (#1326: ${2,,} on an unset $2 died under set -u before contacting the board).
reset
if run --check 192.0.2.1 && ! has '^mount ro=0' && grep -q "esp:   SLMOS.efi" "$T/out" \
   && grep -q "BootOrder" "$T/out" && ! grep -q "unbound" "$T/out"; then
    ok "--check with no sha: exit 0, listing and boot variables printed"
else fail "--check with no sha"; show; fi
reset
if run --check 192.0.2.1 "$(sha256sum "$T/old.efi" | cut -c1-8)" || ! grep -q "16 to 64 hex" "$T/out"; then
    fail "--check: 8-hex prefix accepted"; show
else ok "--check: prefix shorter than 16 refused"; fi

# 9. #1310 rollback: an existing backup stops the deploy (exit 3) and
#    leaves the ESP unchanged; PREV=replace overwrites it; --restore puts
#    it back; a deploy onto an empty ESP marks NO_ORIGINAL and --restore
#    then deletes the image; nothing to restore exits 4.
reset; cp "$T/new.efi" "$T/esp/EFI/SLMOS/SLMOS.efi.prev"
run 192.0.2.1 "$T/new.efi"; rc=$?
if [ "$rc" = 3 ] && grep -q PREV_EXISTS "$T/out" && cmp -s "$T/old.efi" "$T/esp/EFI/SLMOS/SLMOS.efi" \
   && ! has '^bootnext'; then ok "rollback: existing backup refused (exit 3), ESP unchanged"
else fail "rollback: existing backup not refused (rc=$rc)"; show; fi
if PREV=replace BOOT=none run 192.0.2.1 "$T/new.efi" && cmp -s "$T/old.efi" "$T/esp/EFI/SLMOS/SLMOS.efi.prev"; then
    ok "rollback: PREV=replace overwrites the backup with the current image"
else fail "rollback: PREV=replace"; show; fi
: > "$LOG"; rm -f "$T/fsck_count"
if run --restore 192.0.2.1 && cmp -s "$T/old.efi" "$T/esp/EFI/SLMOS/SLMOS.efi" \
   && [ ! -e "$T/esp/EFI/SLMOS/SLMOS.efi.prev" ] && [ -n "$(at '^drop_caches 3' "$(at '^umount')")" ] \
   && ! has '^bootnext|^systemctl'; then ok "rollback: --restore puts the previous image back (flushed, verified)"
else fail "rollback: --restore"; show; fi
run --restore 192.0.2.1; rc=$?
[ "$rc" = 4 ] && grep -q NOTHING_TO_RESTORE "$T/out" && ok "rollback: nothing to restore exits 4" \
    || { fail "rollback: nothing-to-restore rc=$rc"; show; }
reset; rm "$T/esp/EFI/SLMOS/SLMOS.efi"
if BOOT=none run 192.0.2.1 "$T/new.efi" && grep -q NO_ORIGINAL "$T/out" && [ -e "$T/esp/EFI/SLMOS/SLMOS.efi.none" ] \
   && run --restore 192.0.2.1 && [ ! -e "$T/esp/EFI/SLMOS/SLMOS.efi" ] && [ ! -e "$T/esp/EFI/SLMOS/SLMOS.efi.none" ]; then
    ok "rollback: NO_ORIGINAL marked, --restore deletes the new image"
else fail "rollback: NO_ORIGINAL path"; show; fi
reset; cp "$T/new.efi" "$T/esp/EFI/SLMOS/SLMOS.efi.prev"
if run --clear-prev 192.0.2.1 && [ ! -e "$T/esp/EFI/SLMOS/SLMOS.efi.prev" ] \
   && cmp -s "$T/old.efi" "$T/esp/EFI/SLMOS/SLMOS.efi"; then ok "rollback: --clear-prev drops only the backup"
else fail "rollback: --clear-prev"; show; fi

# 10. #1310 per-session image: SESSION.efi + a created "SLM-OS Session"
#     entry, BootNext to it; SLMOS.efi untouched. --session-clear removes both.
reset
if run --session 192.0.2.1 "$T/new.efi" && cmp -s "$T/new.efi" "$T/esp/EFI/SLMOS/SESSION.efi" \
   && cmp -s "$T/old.efi" "$T/esp/EFI/SLMOS/SLMOS.efi" && [ ! -e "$T/esp/EFI/SLMOS/SLMOS.efi.prev" ] \
   && has '^create SLM-OS Session \\EFI\\SLMOS\\SESSION.efi' && has '^bootnext 0010' \
   && [ "$(at '^create')" -gt "$(at '^mount ro=1')" ] && has '^systemctl reboot'; then
    ok "session: SESSION.efi + entry created after the on-disk check, BootNext to it, default untouched"
else fail "session"; show; fi
: > "$LOG"; rm -f "$T/fsck_count"
if run --session 192.0.2.1 "$T/new.efi" && ! has '^create' && has '^bootnext 0010'; then
    ok "session: an existing entry is reused"
else fail "session: entry reuse"; show; fi
: > "$LOG"; rm -f "$T/fsck_count"
if run --session-clear 192.0.2.1 && [ ! -e "$T/esp/EFI/SLMOS/SESSION.efi" ] && has '^delete 0010' \
   && has '^clearnext' && [ ! -f "$T/bootnext" ] \
   && ! grep -q "Session" "$T/entries" && ! has '^bootnext|^systemctl'; then
    ok "session-clear: file, entry and its pending BootNext removed, no reboot"
else fail "session-clear"; show; fi

# 11. --bootnext: no ESP write, BootNext to "SLM-OS NVMe", reboot.
#     --clear-bootnext: deletes a pending BootNext, no reboot.
reset
if run --bootnext 192.0.2.1 && ! has '^mount' && has '^bootnext 000E' && has '^systemctl reboot'; then
    ok "--bootnext: no ESP mount, BootNext 000E, reboot"
else fail "--bootnext"; show; fi
: > "$LOG"
if run --clear-bootnext 192.0.2.1 && has '^clearnext' && [ ! -f "$T/bootnext" ] && ! has '^systemctl|^mount'; then
    ok "--clear-bootnext: BootNext deleted, no reboot, no ESP mount"
else fail "--clear-bootnext"; show; fi
: > "$LOG"
if run --clear-bootnext 192.0.2.1 && ! has '^clearnext' && grep -q "no BootNext set" "$T/out"; then
    ok "--clear-bootnext with none set does nothing"
else fail "--clear-bootnext (none set)"; show; fi

# 12. #1328: the ESP node is missing right after SD Linux boots (udev
#     still probing). It is waited for; if it never appears: exit 5,
#     ESP_NOT_PRESENT, before fsck, no fsck "errors" message, no mount.
reset
for args in "--check 192.0.2.1" "--restore 192.0.2.1" "192.0.2.1 $T/new.efi"; do
    : > "$LOG"; rm -f "$T/fsck_count"
    # shellcheck disable=SC2086
    ESP_DEV="$T/nvme-missing" ESP_WAIT_SECS=3 run $args; rc=$?
    if [ "$rc" = 5 ] && grep -q "ESP_NOT_PRESENT: ESP device not present" "$T/out" \
       && ! grep -q "fsck.vfat -n reports errors" "$T/out" && ! has '^fsck|^mount|^bootnext|^systemctl' \
       && has '^udevadm settle'; then ok "missing ESP node (${args%% *}): settle, wait, ESP_NOT_PRESENT exit 5, no fsck"
    else fail "missing ESP node (${args%% *}): rc=$rc"; show; fi
done
# The node shows up at the script's third wait step, not after a fixed time:
# on a loaded host the script first looked after that (#1735). The run waits
# for it and goes on.
reset; rm -f "$T/nvme-late" "$T/sleeps"
if LATE_NODE="$T/nvme-late" ESP_DEV="$T/nvme-late" ESP_WAIT_SECS=1000 run --check 192.0.2.1 \
   && grep -q "appeared after 3s" "$T/out" \
   && grep -q "esp:   SLMOS.efi" "$T/out"; then ok "late ESP node: waited for, then --check passed"
else fail "late ESP node"; show; fi
rm -f "$T/nvme-late"
if ESP_WAIT_SECS=x run --check 192.0.2.1; [ $? = 2 ]; then ok "ESP_WAIT_SECS must be a number"
else fail "ESP_WAIT_SECS validation"; show; fi

# 13. #1539 --session --no-reboot: the --session write and checks, BootNext
#     to the session entry, then `systemctl poweroff` (never reboot); BootOrder
#     and SLMOS.efi untouched. Either option order works.
reset
if run --session --no-reboot 192.0.2.1 "$T/new.efi"; then
    ro=$(at '^mount ro=1'); bn=$(at '^bootnext 0010' "$ro"); po=$(at '^systemctl poweroff' "$bn")
    if [ -n "$ro" ] && [ -n "$bn" ] && [ -n "$po" ] && ! has '^systemctl reboot' \
       && [ "$(grep -c '^systemctl' "$LOG")" = 1 ] && grep -q "powering off" "$T/out"; then
        ok "no-reboot: BootNext to the session entry after the on-disk check, then poweroff, no reboot"
    else fail "no-reboot: step order or poweroff/reboot wrong"; show; fi
    if cmp -s "$T/new.efi" "$T/esp/EFI/SLMOS/SESSION.efi" && cmp -s "$T/old.efi" "$T/esp/EFI/SLMOS/SLMOS.efi" \
       && [ ! -e "$T/esp/EFI/SLMOS/SLMOS.efi.prev" ] && [ "$(cat "$T/bootnext")" = 0010 ] \
       && ! has '^bootorder|^delete|^clearnext' && has '^create SLM-OS Session'; then
        ok "no-reboot: SESSION.efi written, BootNext=0010, BootOrder and SLMOS.efi untouched"
    else fail "no-reboot: ESP or boot variables wrong"; show; fi
else fail "no-reboot: exited non-zero"; show; fi
: > "$LOG"; rm -f "$T/fsck_count" "$T/bootnext"
if run --no-reboot --session 192.0.2.1 "$T/new.efi" && has '^bootnext 0010' && has '^systemctl poweroff' \
   && ! has '^systemctl reboot|^bootorder|^create'; then
    ok "no-reboot: --no-reboot --session (other order) works, existing entry reused"
else fail "no-reboot: other option order"; show; fi
# The plain --session still reboots.
: > "$LOG"; rm -f "$T/fsck_count"
if run --session 192.0.2.1 "$T/new.efi" && has '^systemctl reboot' && ! has '^systemctl poweroff'; then
    ok "session without --no-reboot still reboots, no poweroff"
else fail "session: reboot vs poweroff"; show; fi
# A failed check: no BootNext, no poweroff (dirty FAT after the write; a
# lost write seen on the fresh mount; dirty FAT before the write). The
# only place the script starts the background poweroff or reboot is just
# after it prints "powering off" or "rebooting", synchronously: no such
# line in the output means none was started, which does not race with a
# late background stub the way an absent log line alone would.
for v in FSCK_FAIL_AT=2 STALE_RO=1 FSCK_FAIL_AT=1; do
    reset
    export "${v?}"; run --session --no-reboot 192.0.2.1 "$T/new.efi"; rc=$?; unset "${v%%=*}"
    if [ "$rc" != 0 ] && ! grep -qE "powering off|rebooting" "$T/out" \
       && ! has '^bootnext|^systemctl|^bootorder' && [ ! -f "$T/bootnext" ]; then
        ok "no-reboot, failed check ($v): exit $rc, no BootNext, no poweroff"
    else fail "no-reboot, failed check ($v): rc=$rc"; show; fi
done
# Refusals: exit 2, the board not contacted (nothing logged, nothing written).
refuse() {  # <label> <message regex> <args...>
    local label="$1" re="$2"; shift 2
    reset
    run "$@"; rc=$?
    if [ "$rc" = 2 ] && [ ! -s "$LOG" ] && grep -qE "$re" "$T/out" && [ ! -e "$T/rtmp/slmos-uefi.efi" ] \
       && [ ! -e "$T/esp/EFI/SLMOS/SESSION.efi" ]; then ok "usage error refused: $label (exit 2, nothing touched)"
    else fail "usage error refused: $label: rc=$rc"; show; fi
}
rm -f "$T/rtmp/slmos-uefi.efi"
refuse "plain deploy" "goes with --session only" --no-reboot 192.0.2.1 "$T/new.efi"
refuse "--check" "goes with --session only" --check --no-reboot 192.0.2.1
refuse "--restore" "goes with --session only" --no-reboot --restore 192.0.2.1
refuse "--session-clear" "goes with --session only" --session-clear --no-reboot 192.0.2.1
refuse "--bootnext" "goes with --session only" --bootnext --no-reboot 192.0.2.1
refuse "--put" "goes with --session only" --put --no-reboot 192.0.2.1 "$T/new.efi" EFI/x.efi
BOOT=none refuse "BOOT=none" "with BOOT=none" --session --no-reboot 192.0.2.1 "$T/new.efi"
refuse "two mode options" "give one mode option" --session --check --no-reboot 192.0.2.1
# A --no-reboot after the board IP must not be dropped (critic round 1:
# `--session <ip> <img> --no-reboot` rebooted the board): any option word
# after the IP, or a surplus argument, is refused before the board.
refuse "trailing --no-reboot after the image" "after the board IP" --session 192.0.2.1 "$T/new.efi" --no-reboot
refuse "trailing --no-reboot after the IP" "after the board IP" --session 192.0.2.1 --no-reboot
refuse "option after the IP (deploy)" "after the board IP" 192.0.2.1 "$T/new.efi" --session
refuse "surplus argument (--session)" "takes at most 2" --session --no-reboot 192.0.2.1 "$T/new.efi" extra
refuse "surplus argument (--check)" "takes at most 2" --check 192.0.2.1 abcdefabcdefabcd extra
refuse "surplus argument (--session-clear)" "takes at most 1" --session-clear 192.0.2.1 extra
refuse "no board IP" "no board IP" --session --no-reboot
# Too few arguments (#1630: --put and --rm exited 1).
refuse "--put with no file" "put takes 3 arguments" --put 192.0.2.1
refuse "--put with no ESP path" "put takes 3 arguments" --put 192.0.2.1 "$T/new.efi"
refuse "--rm with no ESP path" "rm takes 2 arguments" --rm 192.0.2.1
BOOT=bogus refuse "BOOT=bogus" "BOOT must be next or none" --session --no-reboot 192.0.2.1 "$T/new.efi"

# sshd's host key and user file (#1400): --ssh-state, --ssh-state-clear
# and the --check listing. The directory is made by the real tool.
STATE="$HERE/../slmos-ssh-state.py"
SD="$T/sshstate"
printf 'deploy-test-pw\n' > "$T/pw"
if python3 -I "$STATE" keygen "$SD" > "$T/keygen.out" 2>&1 \
   && SLMOS_SSH_STATE_TEST_LOG2N=4 python3 -I "$STATE" adduser "$SD" tester --password-file "$T/pw" > /dev/null 2>&1; then
    fp=$(sed -n 's/^fingerprint //p' "$T/keygen.out")
    # No output line may hold key or hash material: the seed in hex or
    # base64, or a field of the passwd line.
    leaks() {
        local seed_hex seed_b64 hash
        seed_hex=$(tail -c 64 "$SD/host_ed25519_key" | head -c 32 | od -An -tx1 | tr -d ' \n')
        seed_b64=$(tail -c 64 "$SD/host_ed25519_key" | head -c 32 | base64 | tr -d '=\n')
        hash=$(tail -c +49 "$SD/passwd" | cut -d'$' -f5 | cut -d: -f1)
        grep -qF -e "$seed_hex" -e "$seed_b64" -e "$hash" -e '$scrypt$' "$T/out"
    }
    reset
    if run --ssh-state 192.0.2.1 "$SD" \
       && cmp -s "$SD/host_ed25519_key" "$T/esp/slmos/ssh/host_ed25519_key" \
       && cmp -s "$SD/passwd" "$T/esp/slmos/ssh/passwd" \
       && [ -n "$(at '^drop_caches 3' "$(at '^umount')")" ] && ! has '^bootnext' && ! has '^systemctl' \
       && [ -z "$(ls "$T/rtmp" | grep slmos-ssh)" ] && grep -qF "$fp" "$T/out" && grep -q "1 user(s): tester" "$T/out" \
       && grep -q "slmos/ssh/passwd sha256=.*fresh mount" "$T/out" && ! leaks; then
        ok "--ssh-state: both files written, flushed, verified, staged copies deleted, no BootNext, no reboot"
    else fail "--ssh-state"; show; ls -la "$T/rtmp"; fi
    # The staging directory was a new root-only one, named by mktemp.
    if [ "$(grep -c '^scp-dir 700 slmos-ssh\.[A-Za-z0-9]\{10\}$' "$LOG")" = 2 ] \
       && [ "$(grep -c '^scp-dir' "$LOG")" = 2 ]; then
        ok "--ssh-state: both files were staged in a 0700 directory with a mktemp name"
    else fail "--ssh-state: staging directory mode or name"; show; fi
    stage1=$(sed -n 's/^scp-dir 700 //p' "$LOG" | head -n1)

    # --check lists them without their contents.
    : > "$LOG"; rm -f "$T/fsck_count"
    if run --check 192.0.2.1 && ! has '^mount ro=0' \
       && grep -q "esp:   slmos/ssh/host_ed25519_key  *112 .*fingerprint $fp\$" "$T/out" \
       && grep -q "esp:   slmos/ssh/passwd .*users: tester (line shape checked; cost values and repeated names are not checked here)\$" "$T/out" && ! leaks; then
        ok "--check: lists slmos/ssh with the public fingerprint and the user names, no contents"
    else fail "--check: slmos/ssh listing"; show; fi
    # check_marks <label> <regex the passwd line must match>: the file now
    # at slmos/ssh/passwd is marked, and nothing of it is shown as names.
    check_marks() {
        : > "$LOG"; rm -f "$T/fsck_count"
        if run --check 192.0.2.1 && grep -qE "slmos/ssh/passwd .*($2)" "$T/out" \
           && ! grep -q "slmos/ssh/passwd .*users:" "$T/out" && ! leaks \
           && [ "$(grep -c 'slmos/ssh/passwd' "$T/out")" = 1 ]; then ok "--check: $1"
        else fail "--check: $1"; show; fi
    }
    printf 'junk' > "$T/esp/slmos/ssh/passwd"
    check_marks "a 4-byte file is marked as truncated" "shorter than its 48-byte header"
    head -c 60 /dev/zero > "$T/esp/slmos/ssh/passwd"
    check_marks "a file without the magic is marked" "not an SLMSSH1 file"
    # Review C3: the host key file under the user file's name. Its
    # checksum is correct, so the old listing went on to print "user
    # names" cut from the private seed. Nothing of it may be printed.
    cp "$SD/host_ed25519_key" "$T/esp/slmos/ssh/passwd"
    check_marks "a key file named passwd is marked as the other kind, and nothing of it is printed" "a file of the other kind"
    # The same bytes in a correctly summed envelope of the user-file kind:
    # the lines are counted, not shown.
    envelope2() {  # <out file> <payload file>: kind 2 around the payload
        python3 -I -c '
import hashlib, struct, sys
p = open(sys.argv[2], "rb").read()
h = b"SLMSSH1\0" + struct.pack("<II", 2, len(p))
open(sys.argv[1], "wb").write(h + hashlib.sha256(h + p).digest() + p)' "$1" "$2"
    }
    # The leading "k" keeps the line from starting with "#": the key bytes
    # are new in every run, and one run in 256 would make it a comment.
    { printf 'k'; tail -c 64 "$SD/host_ed25519_key" | tr '\0\n\r' 'xyz'; printf ':x\n'; } > "$T/payload"
    envelope2 "$T/esp/slmos/ssh/passwd" "$T/payload"
    check_marks "a user file whose line is not a user line shows no names" "1 of 1 line\(s\) are not user lines.*no names shown"
    tail -c +49 "$SD/passwd" | sed 's/^tester:/te ster;x:/' > "$T/payload"
    envelope2 "$T/esp/slmos/ssh/passwd" "$T/payload"
    check_marks "a user name with other characters is counted, not shown" "1 user\(s\); a name has other characters.*no names shown"
    # Review round 3, C6: a cost number has one spelling. A leading zero
    # is not a user line to the boot, so --check does not show it as one.
    for z in 's/N=\([0-9]\)/N=0\1/' 's/,r=8/,r=08/' 's/,p=1/,p=01/'; do
        tail -c +49 "$SD/passwd" | sed "$z" > "$T/payload"
        if cmp -s "$T/payload" <(tail -c +49 "$SD/passwd"); then fail "--check: the cost fixture $z changed nothing"; fi
        envelope2 "$T/esp/slmos/ssh/passwd" "$T/payload"
        check_marks "a cost number with a leading zero ($z) is not a user line" "1 of 1 line\(s\) are not user lines.*no names shown"
    done
    { tail -c +49 "$SD/passwd"; printf 'x\0y\n'; } > "$T/payload"
    envelope2 "$T/esp/slmos/ssh/passwd" "$T/payload"
    check_marks "a user file with a NUL byte is marked" "holds a NUL byte"
    head -c 100 "$SD/passwd" > "$T/esp/slmos/ssh/passwd"
    check_marks "a truncated user file is marked" "header length and its size disagree"
    cp "$SD/passwd" "$T/esp/slmos/ssh/host_ed25519_key"; cp "$SD/passwd" "$T/esp/slmos/ssh/passwd"
    : > "$LOG"; rm -f "$T/fsck_count"
    if run --check 192.0.2.1 && grep -q "slmos/ssh/host_ed25519_key .*larger than the bound" "$T/out" \
       && ! grep -q "host_ed25519_key .*fingerprint" "$T/out" && ! leaks; then
        ok "--check: a user file named host_ed25519_key is marked, no fingerprint made from it"
    else fail "--check: user file under the key's name"; show; fi

    # A directory with the key only: the ESP's user file goes.
    mkdir "$T/keyonly"; cp "$SD/host_ed25519_key" "$T/keyonly/"
    : > "$LOG"; rm -f "$T/fsck_count"
    if run --ssh-state 192.0.2.1 "$T/keyonly" && [ -e "$T/esp/slmos/ssh/host_ed25519_key" ] \
       && [ ! -e "$T/esp/slmos/ssh/passwd" ] && grep -q "slmos/ssh/passwd absent (fresh mount" "$T/out"; then
        ok "--ssh-state: a file the directory lacks is removed from the ESP"
    else fail "--ssh-state: key only"; show; fi

    : > "$LOG"; rm -f "$T/fsck_count"
    if run --ssh-state-clear 192.0.2.1 && [ ! -e "$T/esp/slmos/ssh" ] && ! has '^bootnext'; then
        ok "--ssh-state-clear: both files and the directory removed"
    else fail "--ssh-state-clear"; show; fi
    : > "$LOG"; rm -f "$T/fsck_count"
    if run --check 192.0.2.1 && grep -q "esp:   slmos/ssh: none" "$T/out"; then
        ok "--check: says when there is no slmos/ssh"
    else fail "--check: no slmos/ssh"; show; fi

    # A file the boot would refuse never reaches the board: one flipped
    # byte, a truncated file, an oversized one.
    refused_state() {  # <label> <dir>
        reset
        run --ssh-state 192.0.2.1 "$2"; rc=$?
        if [ "$rc" = 7 ] && grep -q SSH_STATE_REFUSED "$T/out" && ! has 'ssh-call|scp-call' \
           && [ ! -e "$T/esp/slmos" ]; then ok "--ssh-state: $1 refused on the host (exit 7), board not contacted"
        else fail "--ssh-state: $1 not refused (rc=$rc)"; show; fi
    }
    mkdir "$T/flip" "$T/short" "$T/big"
    cp "$SD/passwd" "$T/flip/"; cp "$SD/host_ed25519_key" "$T/flip/"
    # One bit of the byte that is there is flipped: writing a fixed byte
    # would leave a file that already holds it unchanged (review C10).
    flipbit() {  # <file> <offset>
        python3 -I -c '
import sys
b = bytearray(open(sys.argv[1], "rb").read()); b[int(sys.argv[2])] ^= 1
open(sys.argv[1], "wb").write(bytes(b))' "$1" "$2"
    }
    flipbit "$T/flip/host_ed25519_key" 60
    if cmp -s "$SD/host_ed25519_key" "$T/flip/host_ed25519_key"; then fail "the damaged key is the same as the good one"
    else ok "the damaged key differs from the good one (one bit of byte 60)"; fi
    refused_state "a damaged host key" "$T/flip"
    head -c 100 "$SD/host_ed25519_key" > "$T/short/host_ed25519_key"
    refused_state "a truncated host key" "$T/short"
    { cat "$SD/passwd"; head -c 4096 /dev/zero; } > "$T/big/passwd"
    refused_state "an oversized user file" "$T/big"

    # The refusal test's override copies the damaged file and says so; the
    # status then marks it.
    reset
    if SSH_STATE_UNCHECKED=1 run --ssh-state 192.0.2.1 "$T/flip" \
       && grep -q 'SSH_STATE_UNCHECKED=1: copying a file the boot will refuse' "$T/out" \
       && cmp -s "$T/flip/host_ed25519_key" "$T/esp/slmos/ssh/host_ed25519_key" \
       && run --check 192.0.2.1 && grep -q 'host_ed25519_key .*SHA-256 mismatch (damaged): the boot will refuse it' "$T/out" \
       && ! grep -q 'host_ed25519_key .*fingerprint' "$T/out" && grep -q 'passwd .*users: tester' "$T/out"; then
        ok "--ssh-state: SSH_STATE_UNCHECKED=1 copies a damaged key, and --check marks it"
    else fail "--ssh-state: SSH_STATE_UNCHECKED=1"; show; fi

    # A write refused on the board (dirty FAT) leaves no staged copy.
    reset
    FSCK_FAIL_AT=1 run --ssh-state 192.0.2.1 "$SD"; rc=$?
    if [ "$rc" = 0 ]; then fail "--ssh-state: dirty FAT accepted"; show
    elif [ "$rc" = 1 ] && [ -z "$(ls "$T/rtmp" | grep slmos-ssh)" ] && [ ! -e "$T/esp/slmos" ] && ! has '^mount ro=0' \
         && ! grep -q "SSH_STATE_BAD_ESP" "$T/out"; then
        ok "--ssh-state: dirty FAT stops the write before the install's own check (exit 1, not 10) and the staged copies are deleted"
    else fail "--ssh-state: dirty FAT left staged copies"; show; ls -la "$T/rtmp"; fi

    # Nor does a missing ESP node (#1328), which exits before any check.
    reset
    ESP_DEV="$T/nvme-missing" ESP_WAIT_SECS=2 run --ssh-state 192.0.2.1 "$SD"; rc=$?
    if [ "$rc" = 5 ] && has 'scp-call' && [ -z "$(ls "$T/rtmp" | grep slmos-ssh)" ] && [ ! -e "$T/esp/slmos" ]; then
        ok "--ssh-state: a missing ESP node (exit 5) leaves no staged copy"
    else fail "--ssh-state: missing ESP node left staged copies (rc=$rc)"; show; ls -la "$T/rtmp"; fi

    # Review C6: the connection drops after the upload, before the remote
    # script starts, so its own cleanup never runs. The local script
    # deletes the staging directory. (Against a script without that
    # delete, the 112-byte key stays staged.)
    reset
    SSH_FAIL_MAIN=1 run --ssh-state 192.0.2.1 "$SD"; rc=$?
    if [ "$rc" = 255 ] && [ "$(grep -c '^scp-call' "$LOG")" = 2 ] && has '^ssh-main-failed' \
       && [ -z "$(ls -A "$T/rtmp" | grep slmos-ssh)" ] && [ ! -e "$T/esp/slmos" ] && ! grep -q STAGED_COPIES_LEFT "$T/out"; then
        ok "--ssh-state: a connection lost after the upload (exit 255) leaves nothing staged"
    else fail "--ssh-state: connection lost after the upload (rc=$rc)"; show; ls -laR "$T/rtmp"; fi
    stage2=$(sed -n 's/^scp-dir 700 //p' "$LOG" | head -n1)
    if [ -n "$stage1" ] && [ -n "$stage2" ] && [ "$stage1" != "$stage2" ]; then
        ok "--ssh-state: each run stages under a new directory name"
    else fail "--ssh-state: staging directory name reused ($stage1, $stage2)"; fi
    # The upload itself fails at the second file: the first is not left.
    reset
    SCP_FAIL_AT=2 run --ssh-state 192.0.2.1 "$SD"; rc=$?
    if [ "$rc" = 2 ] && has '^scp-failed' && [ "$(grep -c '^scp-dir' "$LOG")" = 1 ] && ! has '^fsck|^mount' \
       && [ -z "$(ls -A "$T/rtmp" | grep slmos-ssh)" ] && [ ! -e "$T/esp/slmos" ]; then
        ok "--ssh-state: a failed upload of the second file leaves the first not staged"
    else fail "--ssh-state: failed upload (rc=$rc)"; show; ls -laR "$T/rtmp"; fi
    # The board cannot be reached for the delete either: the run fails
    # and names the directory instead of claiming a clean exit.
    reset
    SSH_FAIL_MAIN=1 SSH_FAIL_RM=1 run --ssh-state 192.0.2.1 "$SD"; rc=$?
    left=$(ls -A "$T/rtmp" | grep slmos-ssh)
    if [ "$rc" != 0 ] && [ "$(grep -c '^ssh-rm-failed' "$LOG")" = 3 ] && [ -n "$left" ] \
       && grep -q "STAGED_COPIES_LEFT: .*$T/rtmp/$left" "$T/out"; then
        ok "--ssh-state: when the board cannot be reached for the delete, the run fails and names the staging directory"
    else fail "--ssh-state: unreachable board for the delete (rc=$rc)"; show; ls -laR "$T/rtmp"; fi
    rm -rf "$T/rtmp"/slmos-ssh.*

    # Review C4: a name in the directory that is there but is not a
    # regular readable file is a usage error before the board is
    # contacted. It is never taken for "absent", which would delete the
    # board's working file.
    reset
    run --ssh-state 192.0.2.1 "$SD" || { fail "--ssh-state: could not install the working files"; show; }
    not_regular() {  # <label> <dir>
        : > "$LOG"; rm -f "$T/fsck_count" "$T/scp_count"
        run --ssh-state 192.0.2.1 "$2"; rc=$?
        if [ "$rc" = 2 ] && [ ! -s "$LOG" ] && grep -q "is not a regular file that can be read" "$T/out" \
           && cmp -s "$SD/host_ed25519_key" "$T/esp/slmos/ssh/host_ed25519_key" \
           && cmp -s "$SD/passwd" "$T/esp/slmos/ssh/passwd"; then
            ok "--ssh-state: $1 is refused (exit 2), board not contacted, its files kept"
        else fail "--ssh-state: $1 (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh" 2>&1; fi
    }
    mkdir -p "$T/keydir/host_ed25519_key"; cp "$SD/passwd" "$T/keydir/"
    not_regular "a directory in place of the key file" "$T/keydir"
    mkdir "$T/dangle"; ln -s "$T/no-such-key" "$T/dangle/host_ed25519_key"; cp "$SD/passwd" "$T/dangle/"
    not_regular "a dangling link in place of the key file" "$T/dangle"
    mkdir "$T/dangle2"; cp "$SD/host_ed25519_key" "$T/dangle2/"; ln -s "$T/no-such-passwd" "$T/dangle2/passwd"
    not_regular "a dangling link in place of the user file" "$T/dangle2"
    if [ "$(id -u)" != 0 ]; then
        mkdir "$T/noread"; cp "$SD/host_ed25519_key" "$SD/passwd" "$T/noread/"; chmod 000 "$T/noread/host_ed25519_key"
        not_regular "a key file without read permission" "$T/noread"
        chmod 600 "$T/noread/host_ed25519_key"
    fi
    # A link to a good key file is still a regular readable file.
    mkdir "$T/linked"; ln -s "$SD/host_ed25519_key" "$T/linked/host_ed25519_key"; cp "$SD/passwd" "$T/linked/"
    : > "$LOG"; rm -f "$T/fsck_count" "$T/scp_count"
    if run --ssh-state 192.0.2.1 "$T/linked" && cmp -s "$SD/host_ed25519_key" "$T/esp/slmos/ssh/host_ed25519_key"; then
        ok "--ssh-state: a link to a good key file is copied"
    else fail "--ssh-state: link to a good key file"; show; fi

    # Review round 2, C2: what reaches the ESP is what the host checked,
    # and a write that fails leaves the files in use as they were. The
    # board holds $SD's files; $T/state2 holds another key and user.
    python3 -I "$STATE" keygen "$T/state2" > /dev/null 2>&1 \
        && SLMOS_SSH_STATE_TEST_LOG2N=4 python3 -I "$STATE" adduser "$T/state2" other --password-file "$T/pw" > /dev/null 2>&1 \
        || fail "could not make a second state directory"
    board_has() {  # <dir>: the ESP's two files are <dir>'s, and no .new is left
        cmp -s "$1/host_ed25519_key" "$T/esp/slmos/ssh/host_ed25519_key" \
            && cmp -s "$1/passwd" "$T/esp/slmos/ssh/passwd" \
            && [ -z "$(ls "$T/esp/slmos/ssh" | grep -v -x -e host_ed25519_key -e passwd)" ]
    }
    no_copies_left() {  # no staged copy on the board, no snapshot on the host
        [ -z "$(ls -A "$T/rtmp" | grep slmos-ssh)" ] && [ -z "$(ls -A "$T" | grep slmos-ssh-snap)" ]
    }
    install_sd() {
        reset
        run --ssh-state 192.0.2.1 "$SD" && board_has "$SD" || { fail "--ssh-state: could not install the working files"; show; }
        : > "$LOG"; rm -f "$T/fsck_count" "$T/scp_count" "$T/rm_count" "$T/sync_count"
        rm -f "$T/mount_count" "$T/nvme_count" "$T/blockdev_count" "$T/find_count"
    }
    # A replacement goes on as <name>.new, is read back, the marker is
    # written, then the renames, then the marker goes: four read-write
    # mounts (S1 to S4) and five read-only ones (S0 and a check per step).
    install_sd
    k1=$(sha256sum "$SD/host_ed25519_key" | cut -c1-16); k2=$(sha256sum "$T/state2/host_ed25519_key" | cut -c1-16)
    if run --ssh-state 192.0.2.1 "$T/state2" && board_has "$T/state2" && no_copies_left \
       && grep -q "slmos/ssh/host_ed25519_key.new slmos/ssh/passwd.new written and read back" "$T/out" \
       && grep -q "slmos/ssh/installing on the drive (fresh mount" "$T/out" \
       && grep -q "slmos/ssh/host_ed25519_key renamed over the file in use: was $k1, now $k2" "$T/out" \
       && grep -q "no temporary file and no install marker in slmos/ssh (fresh mount" "$T/out" \
       && [ "$(grep -c '^mount ro=0' "$LOG")" = 4 ] && [ "$(grep -c '^mount ro=1' "$LOG")" = 5 ] \
       && [ "$(grep -c '^fsck' "$LOG")" = 5 ] && [ "$(grep -c '^nvme flush' "$LOG")" = 4 ]; then
        ok "--ssh-state: temporaries read back, marker flushed, renames, marker removed; each step flushed and checked; no copy left"
    else fail "--ssh-state: replace through temporary names"; show; ls -la "$T/esp/slmos/ssh" "$T"; fi
    grep -qF 'mv -fT "$mnt/${news[i]}.new" "$mnt/${news[i]}"' "$SCRIPT" \
        && ok "--ssh-state: the rename is mv -fT (never into a directory)" \
        || fail "--ssh-state: the rename is not mv -fT"
    # The marker has one name in the script, the header and the stub.
    if grep -q '^ssh_mark=\$ssh_d/installing$' "$SCRIPT" \
       && grep -q '^#define BOOT_SSH_INSTALL_MARKER "installing"$' "$HERE/../../kernel/include/boot_ssh.h" \
       && grep -qF 'dir->open(dir, &mark, u"installing", EFI_FILE_MODE_READ, 0)' "$HERE/../../kernel/arch/arm64/efi_ssh.c"; then
        ok "install marker: the script, boot_ssh.h and the EFI stub use the same name"
    else fail "install marker: the name differs between the script, boot_ssh.h and efi_ssh.c"; fi

    # ---- what an interrupted or failed install leaves (review round 3,
    # C3 and C4). esp_is <K> <P> <K.new> <P.new> <M>: each of the five
    # names is the file of that state directory (sd, s2), "-" (absent) or,
    # for the marker, "M" (present).
    esp_is() {
        local i=0 want n f
        for n in host_ed25519_key passwd host_ed25519_key.new passwd.new installing; do
            i=$((i + 1)); want=${!i}; f="$T/esp/slmos/ssh/$n"
            case "$want" in
                -) [ ! -e "$f" ] || return 1 ;;
                M) [ -f "$f" ] || return 1 ;;
                sd) cmp -s "$SD/${n%.new}" "$f" || return 1 ;;
                s2) cmp -s "$T/state2/${n%.new}" "$f" || return 1 ;;
            esac
        done
        [ -z "$(ls "$T/esp/slmos/ssh" 2>/dev/null | grep -v -x -e host_ed25519_key -e passwd -e host_ed25519_key.new -e passwd.new -e installing)" ]
    }
    again() {
        : > "$LOG"; rm -f "$T/fsck_count" "$T/scp_count" "$T/rm_count" "$T/sync_count"
        rm -f "$T/mount_count" "$T/nvme_count" "$T/blockdev_count" "$T/find_count"
    }
    # Each cut point: the state it leaves, what --check says, and that a
    # second run finishes the install.
    cut_case() {  # <point> <K> <P> <K.new> <P.new> <M> <--check regex>
        local point="$1" re="$7"
        install_sd
        SSH_STATE_TEST_CUT=$point run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
        if [ "$rc" = 11 ] && esp_is "$2" "$3" "$4" "$5" "$6" && no_copies_left \
           && grep -q "SSH_STATE_TEST_CUT=$point: stopping here" "$T/out"; then
            ok "--ssh-state cut at $point (exit 11): K=$2 P=$3 K.new=$4 P.new=$5 marker=$6, nothing tidied, no staged copy"
        else fail "--ssh-state cut at $point (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh"; fi
        again; run --check 192.0.2.1; rc=$?
        if [ "$rc" = 0 ] && grep -qE "$re" "$T/out" && ! has '^mount ro=0'; then ok "--check after a cut at $point: $re"
        else fail "--check after a cut at $point (rc=$rc)"; show; fi
        again
        if run --ssh-state 192.0.2.1 "$T/state2" && board_has "$T/state2"; then
            ok "--ssh-state after a cut at $point: a second run finishes the install"
        else fail "--ssh-state after a cut at $point: second run"; show; ls -la "$T/esp/slmos/ssh"; fi
    }
    cut_case temp    sd sd s2 s2 - 'WARNING SSH_STATE_LEFTOVER: host_ed25519_key.new passwd.new'
    cut_case marker  sd sd s2 s2 M 'WARNING PARTIAL_INSTALL: slmos/ssh/installing is there'
    cut_case change1 s2 sd -  s2 M 'WARNING PARTIAL_INSTALL: slmos/ssh/installing is there'
    cut_case changes s2 s2 -  -  M 'WARNING PARTIAL_INSTALL: slmos/ssh/installing is there'
    # --check names each leftover for what it is.
    install_sd
    SSH_STATE_TEST_CUT=marker run --ssh-state 192.0.2.1 "$T/state2"
    again; run --check 192.0.2.1
    if grep -q "slmos/ssh/installing .*INSTALL MARKER: .*refuses both and does not start sshd" "$T/out" \
       && grep -q "slmos/ssh/passwd.new .*temporary file of an install that did not finish; the boot never reads it" "$T/out" \
       && grep -q "slmos/ssh/passwd .*users: tester" "$T/out"; then
        ok "--check: the marker and a .new file are listed for what they are, the files in use as usual"
    else fail "--check: marker and temporary listing"; show; fi
    # From the mixed state, --ssh-state-clear removes all five names.
    install_sd
    SSH_STATE_TEST_CUT=change1 run --ssh-state 192.0.2.1 "$T/state2"
    again
    if run --ssh-state-clear 192.0.2.1 && [ ! -e "$T/esp/slmos/ssh" ]; then
        ok "--ssh-state-clear after a cut at change1: files, temporary and marker removed, directory gone"
    else fail "--ssh-state-clear after a cut at change1"; show; ls -la "$T/esp/slmos/ssh"; fi
    # A run that finds an earlier marker and then fails before its own
    # changes leaves that marker: the pair on the ESP is still not known
    # to belong together.
    install_sd
    SSH_STATE_TEST_CUT=change1 run --ssh-state 192.0.2.1 "$T/state2"
    again; CP_FAIL_MATCH=passwd.new run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    if [ "$rc" = 9 ] && esp_is s2 sd - - M && grep -q "PARTIAL_INSTALL: .*installing is present" "$T/out"; then
        ok "--ssh-state: a failed run over an earlier unfinished install keeps the marker (exit 9, PARTIAL_INSTALL)"
    else fail "--ssh-state: failed run over an earlier marker (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh"; fi

    # A failure the script sees, at each step.
    step_case() {  # <label> <rc> <K> <P> <K.new> <P.new> <M> <message regex> <env...>
        local label="$1" want="$2" re="$8" k="$3" p="$4" kn="$5" pn="$6" m="$7"; shift 8
        install_sd
        env "$@" "$SCRIPT" --ssh-state 192.0.2.1 "$T/state2" > "$T/out" 2>&1 < /dev/null; rc=$?
        echo SYNC > "$T/drop"; logged '^SYNC$'; sed -i '/^SYNC$/d' "$LOG"
        if [ "$rc" = "$want" ] && esp_is "$k" "$p" "$kn" "$pn" "$m" && no_copies_left && grep -qE "$re" "$T/out" \
           && grep -q "on the ESP now (fresh read-only mount)" "$T/out"; then
            ok "--ssh-state, $label: exit $want, K=$k P=$p K.new=$kn P.new=$pn marker=$m"
        else fail "--ssh-state, $label (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh"; fi
    }
    asbefore='stopped before any file in use was changed; .* removed and seen gone'
    step_case "S1: writing passwd.new fails" 1 sd sd - - - "$asbefore" CP_FAIL_MATCH=passwd.new
    step_case "S1: the sync of the temporaries fails" 1 sd sd - - - "$asbefore" SYNC_FAIL_AT=1
    step_case "S1 fails and its temporary cannot be removed" 1 sd sd s2 - - 'SSH_STATE_LEFTOVER: .*never reads a .new file' \
        CP_FAIL_MATCH=passwd.new RM_FAIL_MATCH=host_ed25519_key.new RM_FAIL_FROM=2
    step_case "S2: the sync of the marker fails" 1 sd sd - - - "$asbefore" SYNC_FAIL_AT=4
    step_case "S2 fails and the marker cannot be removed" 9 sd sd - - M 'PARTIAL_INSTALL: .*installing is present' \
        SYNC_FAIL_AT=4 RM_FAIL_MATCH=ssh/installing
    # An fsck error ends every write (#1187; review round 4, W2): nothing
    # is removed from a FAT that fsck does not pass, so the temporaries
    # (and in S2 the marker) stay and are reported. No read-write mount
    # follows the failed fsck.
    no_write_after_fsck() {
        local last; last=$(grep -n '^fsck' "$LOG" | tail -n1 | cut -d: -f1)
        [ -n "$last" ] && ! tail -n +"$last" "$LOG" | grep -q -e '^mount ro=0' -e '^rm-failed' -e '^sync'
    }
    step_case "S1: fsck fails after the temporaries (nothing removed)" 1 sd sd s2 s2 - \
        'SSH_STATE_LEFTOVER: the install stopped on an fsck error .*Nothing was removed' FSCK_FAIL_AT=2
    no_write_after_fsck && ok "--ssh-state, S1 fsck error: no write to the ESP after the failed fsck" \
        || { fail "--ssh-state, S1 fsck error: a write followed the failed fsck"; show; }
    step_case "S2: fsck fails after the marker (nothing removed)" 9 sd sd s2 s2 M \
        'PARTIAL_INSTALL: .*stopped in step marker.*installing is present' FSCK_FAIL_AT=3
    no_write_after_fsck && ok "--ssh-state, S2 fsck error: no write to the ESP after the failed fsck" \
        || { fail "--ssh-state, S2 fsck error: a write followed the failed fsck"; show; }
    # The connection is lost while the remote script runs (review round 4,
    # W1): its exit handler still does all of its work. The client goes
    # away after two lines of output; the second rename then fails, and
    # every line the handler prints goes to a closed pipe.
    mounts_balanced() {
        [ "$(grep -c '^mount ' "$LOG")" = "$(grep -c '^umount' "$LOG")" ] \
            && [ -z "$(find "$T" -mindepth 1 -maxdepth 1 -name 'tmp.*' 2>/dev/null)" ]
    }
    install_sd
    # (Five lines: the two host key lines and the note that the key
    # changes, the temporaries, the marker.)
    SSH_DROP_AFTER=5 MV_FAIL_MATCH=passwd.new run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    # Exit 9, not 141: the handler's own lines go to the closed pipe, and
    # with the signal not ignored its first line would end it there.
    if [ "$rc" = 9 ] && esp_is s2 sd - s2 M && no_copies_left && mounts_balanced; then
        ok "--ssh-state: connection lost, then a failure in S3: staged copies deleted, ESP unmounted, mount point removed, marker in place (exit $rc)"
    else fail "--ssh-state: connection lost during S3 (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh" "$T" "$T/rtmp"; fi
    install_sd
    SSH_DROP_AFTER=4 run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    if [ "$rc" = 1 ] && esp_is sd sd - - - && no_copies_left && mounts_balanced; then
        ok "--ssh-state: connection lost in S2: the marker and the temporaries are removed, staged copies deleted, ESP unmounted (exit $rc)"
    else fail "--ssh-state: connection lost in S2 (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh" "$T" "$T/rtmp"; fi
    install_sd
    SSH_DROP_AFTER=5 run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    if board_has "$T/state2" && no_copies_left && mounts_balanced; then
        ok "--ssh-state: connection lost after the install was checked: the install is complete, nothing staged left (exit $rc)"
    else fail "--ssh-state: connection lost after the last check (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh" "$T" "$T/rtmp"; fi
    step_case "S3: the first rename fails" 9 sd sd s2 s2 M 'PARTIAL_INSTALL: .*stopped in step change.*installing is present' \
        MV_FAIL_MATCH=host_ed25519_key.new
    step_case "S3: the second rename fails (one new, one old file)" 9 s2 sd - s2 M 'PARTIAL_INSTALL: .*stopped in step change.*installing is present' \
        MV_FAIL_MATCH=passwd.new
    step_case "S3: fsck fails after the renames" 9 s2 s2 - - M 'PARTIAL_INSTALL: .*stopped in step change' FSCK_FAIL_AT=4
    step_case "S4: the marker cannot be removed" 9 s2 s2 - - M 'PARTIAL_INSTALL: .*stopped in step commit.*installing is present' \
        RM_FAIL_MATCH=ssh/installing
    step_case "S4: fsck fails after the marker is removed" 9 s2 s2 - - - 'PARTIAL_INSTALL: the install marker is not in the listing above, but the last step failed' FSCK_FAIL_AT=5
    # The flush after the marker's removal fails: the removal may not be
    # on the drive, and the run says so (it does not say "gone").
    step_case "S4: the flush after the marker's removal fails" 9 s2 s2 - - - \
        'PARTIAL_INSTALL: .*the removal may not be on the drive and the marker may be back after a power cycle' NVME_FAIL_AT=4
    if has '^nvme-failed' && ! grep -q -e "marker is gone" -e "^done:" "$T/out"; then
        ok "--ssh-state, S4 + failed flush: no claim that the marker is gone, no success line"
    else fail "--ssh-state, S4 + failed flush: wrong report"; show; fi
    # After the mixed pair of a failed second rename, a plain second run
    # completes, and the listing of the failed run named both hashes.
    install_sd
    MV_FAIL_MATCH=passwd.new run --ssh-state 192.0.2.1 "$T/state2"
    p1=$(sha256sum "$SD/passwd" | cut -c1-16)
    if grep -q "slmos/ssh/host_ed25519_key  *sha256=$k2" "$T/out" && grep -q "slmos/ssh/passwd  *sha256=$p1" "$T/out" \
       && grep -q "slmos/ssh/installing  *sha256=" "$T/out"; then
        ok "--ssh-state: a failed second rename lists the exact files left (new key, old user file, marker)"
    else fail "--ssh-state: listing after a failed second rename"; show; fi
    again
    if run --ssh-state 192.0.2.1 "$T/state2" && board_has "$T/state2" \
       && grep -q "installing was already there (an earlier install did not finish)" "$T/out"; then
        ok "--ssh-state: a run after a failed second rename finishes the install"
    else fail "--ssh-state: run after a failed second rename"; show; fi
    # --ssh-state-clear, failing in the middle: one file gone, one left,
    # and the marker says so.
    install_sd
    RM_FAIL_MATCH=ssh/passwd run --ssh-state-clear 192.0.2.1; rc=$?
    if [ "$rc" = 9 ] && esp_is - sd - - M && grep -q "PARTIAL_INSTALL" "$T/out"; then
        ok "--ssh-state-clear: a failed delete (key gone, user file left) ends PARTIAL_INSTALL with the marker in place"
    else fail "--ssh-state-clear: failed delete (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh"; fi
    again
    if run --ssh-state-clear 192.0.2.1 && [ ! -e "$T/esp/slmos/ssh" ]; then
        ok "--ssh-state-clear: a second run finishes the removal"
    else fail "--ssh-state-clear: second run"; show; fi
    again
    if run --ssh-state-clear 192.0.2.1 && grep -q "slmos/ssh absent: no host key" "$T/out" && ! has '^mount ro=0'; then
        ok "--ssh-state-clear with no slmos/ssh: nothing to do, the ESP is not mounted for writing"
    else fail "--ssh-state-clear with no slmos/ssh"; show; fi

    # Preflight: a directory (or other non-file) under one of the
    # install's names stops the run before the first change.
    bad_esp() {  # <label> <setup command> <mode args...>
        local label="$1" setup="$2"; shift 2
        install_sd
        ( cd "$T/esp" && eval "$setup" )
        again
        find "$T/esp" | sort > "$T/tree.before"
        run "$@"; rc=$?
        find "$T/esp" | sort > "$T/tree.after"
        if [ "$rc" = 10 ] && grep -q "SSH_STATE_BAD_ESP: .*Nothing on the ESP was changed" "$T/out" \
           && ! has '^mount ro=0' && cmp -s "$T/tree.before" "$T/tree.after" && no_copies_left; then
            ok "preflight: $label stops the run (exit 10, SSH_STATE_BAD_ESP) before any write"
        else fail "preflight: $label (rc=$rc)"; show; fi
    }
    bad_esp "a directory named passwd" 'rm slmos/ssh/passwd; mkdir slmos/ssh/passwd' --ssh-state 192.0.2.1 "$T/state2"
    bad_esp "a directory named host_ed25519_key.new" 'mkdir slmos/ssh/host_ed25519_key.new' --ssh-state 192.0.2.1 "$T/state2"
    bad_esp "a directory named installing" 'mkdir slmos/ssh/installing' --ssh-state 192.0.2.1 "$T/state2"
    bad_esp "a file named slmos/ssh" 'rm -r slmos/ssh; : > slmos/ssh' --ssh-state 192.0.2.1 "$T/state2"
    bad_esp "a directory named passwd (--ssh-state-clear)" 'rm slmos/ssh/passwd; mkdir slmos/ssh/passwd' --ssh-state-clear 192.0.2.1
    bad_esp "a link named passwd.new" 'ln -s passwd slmos/ssh/passwd.new' --ssh-state 192.0.2.1 "$T/state2"
    # ---- #1400 review round 4 ------------------------------------------
    # The mounts of one --ssh-state run over installed files, in order:
    # 1 S0 (ro), 2 S1 write, 3 S1 read back, 4 S2 write, 5 S2 read back,
    # 6 S3 write, 7 S3 read back, 8 S4 write, 9 S4 read back.
    #
    # C10, E1: the order of the checks. A probe at every mount records
    # what the ESP holds just before it. The marker is on the ESP from the
    # S2 read-back to the S4 write and at no other mount; the files in use
    # are the old pair up to the S3 write and the new pair from the S3
    # read-back on. So the marker was read back before the first change,
    # and the changes were read back before the marker went.
    cat > "$T/bin/esp-probe" <<'PROBE'
#!/usr/bin/env bash
d="$T_DIR/esp/slmos/ssh"; m=0; [ ! -e "$d/installing" ] || m=1
tag() { if cmp -s "$PROBE_OLD/$1" "$d/$1"; then echo old; elif cmp -s "$PROBE_NEW/$1" "$d/$1"; then echo new; else echo other; fi; }
echo "probe $MOUNT_N M=$m K=$(tag host_ed25519_key) P=$(tag passwd)" >> "$T_DIR/probe"
PROBE
    chmod +x "$T/bin/esp-probe"
    install_sd; rm -f "$T/probe"
    MOUNT_PROBE=esp-probe PROBE_OLD="$SD" PROBE_NEW="$T/state2" run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    want_probe="probe 1 M=0 K=old P=old
probe 2 M=0 K=old P=old
probe 3 M=0 K=old P=old
probe 4 M=0 K=old P=old
probe 5 M=1 K=old P=old
probe 6 M=1 K=old P=old
probe 7 M=1 K=new P=new
probe 8 M=1 K=new P=new
probe 9 M=0 K=new P=new"
    if [ "$rc" = 0 ] && [ "$(cat "$T/probe")" = "$want_probe" ]; then
        ok "--ssh-state order: marker read back (mount 5) before the first change (after mount 6); changes read back (mount 7) before the marker goes (after mount 8)"
    else fail "--ssh-state order of the steps (rc=$rc)"; show; cat "$T/probe"; fi
    # A wrong file found by the S3 read-back: the marker stays, exit 9.
    install_sd
    MOUNT_HOOK_AT=7 MOUNT_HOOK="printf wrong > '$T/esp/slmos/ssh/passwd'" run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    if [ "$rc" = 9 ] && has '^mount-hook' && [ -f "$T/esp/slmos/ssh/installing" ] \
       && [ "$(cat "$T/esp/slmos/ssh/passwd")" = wrong ] && cmp -s "$T/state2/host_ed25519_key" "$T/esp/slmos/ssh/host_ed25519_key" \
       && grep -q "the ESP does not hold what step S3 wrote: slmos/ssh/passwd" "$T/out" \
       && grep -q "PARTIAL_INSTALL: .*stopped in step change.*installing is present" "$T/out" \
       && [ "$(grep -c '^mount ro=0' "$LOG")" = 3 ] && no_copies_left; then
        ok "--ssh-state: a wrong user file found by the S3 read-back keeps the marker (exit 9, PARTIAL_INSTALL; S4 never starts)"
    else fail "--ssh-state: wrong file at the S3 read-back (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh"; fi
    # The same for a file the install removes that is back at the read-back.
    install_sd
    MOUNT_HOOK_AT=5 MOUNT_HOOK="printf back > '$T/esp/slmos/ssh/passwd'" run --ssh-state-clear 192.0.2.1; rc=$?
    if [ "$rc" = 9 ] && [ -f "$T/esp/slmos/ssh/installing" ] && grep -q "step S3 wrote: slmos/ssh/passwd (still there)" "$T/out"; then
        ok "--ssh-state-clear: a file still there at the S3 read-back keeps the marker (exit 9)"
    else fail "--ssh-state-clear: file still there at the S3 read-back (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh"; fi
    # A run that fails in S2 over an earlier install's marker: the marker
    # is not this run's, so the cleanup leaves it (the run's own
    # temporaries go).
    install_sd
    SSH_STATE_TEST_CUT=change1 run --ssh-state 192.0.2.1 "$T/state2"
    again; SYNC_FAIL_AT=4 run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    if [ "$rc" = 9 ] && esp_is s2 sd - - M && has '^sync-failed' \
       && grep -q "installing was already there" "$T/out" \
       && grep -q "PARTIAL_INSTALL: .*stopped in step marker.*installing is present" "$T/out"; then
        ok "--ssh-state: a run that fails in S2 over an earlier install's marker leaves that marker (exit 9, PARTIAL_INSTALL)"
    else fail "--ssh-state: S2 failure over an earlier marker (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh"; fi

    # C2: a lookup that fails is an error and never "absent".
    # --ssh-state-clear cannot report success over files that are there.
    install_sd
    FIND_FAIL_MATCH="/slmos/ -mindepth" run --ssh-state-clear 192.0.2.1; rc=$?
    if [ "$rc" = 10 ] && has '^find-failed' && board_has "$SD" && ! has '^mount ro=0' \
       && grep -q "the lookup of slmos/ssh on the ESP failed (step S0)" "$T/out" \
       && grep -q "SSH_STATE_BAD_ESP: the check of the ESP before the install could not be completed" "$T/out" \
       && ! grep -q -e "absent: no host key" -e "^done:" "$T/out"; then
        ok "--ssh-state-clear: a failed lookup of slmos/ssh is not 'nothing to remove' (exit 10, files kept, no success line)"
    else fail "--ssh-state-clear: failed lookup of slmos/ssh (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh"; fi
    install_sd
    FIND_FAIL_MATCH="-mindepth" run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    if [ "$rc" = 10 ] && board_has "$SD" && ! has '^mount ro=0' && no_copies_left \
       && grep -q "the lookup of slmos on the ESP failed (step S0)" "$T/out"; then
        ok "--ssh-state: a failed lookup in the preflight stops the run (exit 10) before any write"
    else fail "--ssh-state: failed lookup in the preflight (rc=$rc)"; show; fi
    # S2 does not take an earlier install's marker for its own when the
    # lookup of the marker fails: the marker stays. (The 11th listing of
    # slmos/ssh in the run is S2's lookup of the marker: 8 in S0, 2 in
    # S1's read-back; the message checked below names the step.)
    install_sd
    SSH_STATE_TEST_CUT=change1 run --ssh-state 192.0.2.1 "$T/state2"
    again; FIND_FAIL_MATCH="/slmos/ssh/ -mindepth" FIND_FAIL_FROM=11 run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    if [ "$rc" = 9 ] && esp_is s2 sd - - M && has '^find-failed' \
       && grep -q "the lookup of slmos/ssh/installing on the ESP failed (step S2)" "$T/out" \
       && grep -q "PARTIAL_INSTALL" "$T/out" && ! grep -q "seen gone" "$T/out"; then
        ok "--ssh-state: a failed lookup of the marker in S2 does not make an earlier marker this run's (marker kept, exit 9)"
    else fail "--ssh-state: failed lookup of the marker in S2 (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh"; fi
    # On the host: a listing of <dir> that stops part-way lacks a name
    # that is there. The run stops; the board's user file is not removed.
    install_sd
    LS_FAIL_MATCH="$T/state2" LS_FAIL_OMIT=passwd run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    if [ "$rc" = 2 ] && has '^ls-failed' && ! has 'ssh-call|scp-call' && board_has "$SD" \
       && grep -q "could not list $T/state2" "$T/out" && ! grep -q "removing it from the ESP" "$T/out"; then
        ok "--ssh-state: a listing of the directory that fails part-way stops the run (exit 2); no file is taken for absent, board not contacted"
    else fail "--ssh-state: failed listing of the directory (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh"; fi

    # C4: a flush that fails in the cleanup is reported, and the run does
    # not say that the old state is back.
    not_restored() { ! grep -q -e "seen gone on a fresh mount" -e "does what it would have done before" "$T/out"; }
    step_case "S1 fails and the cleanup's nvme flush fails" 1 sd sd - - - \
        'SSH_STATE_LEFTOVER: .*a flush of the drive failed.*does not say that the ESP is as it was' \
        CP_FAIL_MATCH=passwd.new NVME_FAIL_AT=1
    has '^nvme-failed' && not_restored && grep -q "flush: nvme flush .* failed" "$T/out" \
        && ok "--ssh-state, S1 + failed cleanup flush: the failed flush is named, no claim that the old state is back" \
        || { fail "--ssh-state, S1 + failed cleanup flush: wrong report"; show; }
    step_case "S2 fails and the cleanup's blockdev flush fails" 9 sd sd - - - \
        'PARTIAL_INSTALL: .*a flush of the drive failed.*the marker may still be there' \
        SYNC_FAIL_AT=4 BLOCKDEV_FAIL_AT=2
    has '^blockdev-failed' && not_restored \
        && ok "--ssh-state, S2 + failed cleanup flush: exit 9, the marker may still be on the drive, no claim that the old state is back" \
        || { fail "--ssh-state, S2 + failed cleanup flush: wrong report"; show; }
    step_case "S2 fails and the cleanup's sync fails" 9 sd sd - - - \
        'PARTIAL_INSTALL: .*a flush of the drive failed.*the marker may still be there' SYNC_FAIL_AT=4,5
    not_restored || { fail "--ssh-state, S2 + failed cleanup sync: claims the old state is back"; show; }

    # C6: the exit code is the step's, whatever the failing command
    # returned (mount 32, nvme 5).
    install_sd
    MOUNT_FAIL_AT=1 run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    if [ "$rc" = 10 ] && has '^mount-failed' && board_has "$SD" && ! has '^mount ro=0' && no_copies_left \
       && grep -q "SSH_STATE_BAD_ESP: .*could not be completed (step S0: .*status 32). Nothing on the ESP was changed" "$T/out"; then
        ok "--ssh-state: a mount that fails (status 32) in S0 ends with exit 10, nothing changed"
    else fail "--ssh-state: mount failure in S0 (rc=$rc)"; show; fi
    step_case "S1: the mount for writing fails with status 32" 1 sd sd - - - "$asbefore" MOUNT_FAIL_AT=2
    step_case "S1: nvme flush fails with status 5" 1 sd sd - - - "$asbefore" NVME_FAIL_AT=1
    step_case "S2: the mount for writing fails with status 32" 1 sd sd - - - "$asbefore" MOUNT_FAIL_AT=4
    step_case "S2: blockdev fails with status 3" 1 sd sd - - - "$asbefore" BLOCKDEV_FAIL_AT=2
    step_case "S3: the mount for writing fails with status 32" 9 sd sd s2 s2 M 'PARTIAL_INSTALL: .*stopped in step change' MOUNT_FAIL_AT=6

    # C5: a snapshot on the host that cannot be deleted does not stop the
    # cleanup on the board, and is reported.
    reset
    RM_FAIL_MATCH=slmos-ssh-snap SSH_FAIL_MAIN=1 run --ssh-state 192.0.2.1 "$SD"; rc=$?
    snap=$(ls -A "$T" | grep slmos-ssh-snap)
    if [ "$rc" != 0 ] && [ -n "$snap" ] && has '^rm-failed' && grep -q "SNAPSHOT_LEFT: .*$T/$snap" "$T/out" \
       && [ -z "$(ls -A "$T/rtmp" | grep slmos-ssh)" ]; then
        ok "--ssh-state: a snapshot that cannot be deleted is reported (SNAPSHOT_LEFT) and the staged copies on the board are still deleted"
    else fail "--ssh-state: undeletable snapshot (rc=$rc)"; show; ls -la "$T" "$T/rtmp"; fi
    "$REAL_RM" -rf "$T"/slmos-ssh-snap.*
    reset
    RM_FAIL_MATCH=slmos-ssh-snap SSH_FAIL_MAIN=1 SSH_FAIL_RM=1 run --ssh-state 192.0.2.1 "$SD"; rc=$?
    if [ "$rc" != 0 ] && grep -q "SNAPSHOT_LEFT" "$T/out" && grep -q "STAGED_COPIES_LEFT" "$T/out"; then
        ok "--ssh-state: with the snapshot undeletable and the board unreachable, both leftovers are reported"
    else fail "--ssh-state: undeletable snapshot and unreachable board (rc=$rc)"; show; fi
    "$REAL_RM" -rf "$T"/slmos-ssh-snap.* "$T/rtmp"/slmos-ssh.*
    reset
    RM_FAIL_MATCH=slmos-ssh-snap run --ssh-state 192.0.2.1 "$SD"; rc=$?
    if [ "$rc" = 1 ] && board_has "$SD" && grep -q "SNAPSHOT_LEFT" "$T/out"; then
        ok "--ssh-state: an install that completes with the snapshot left on the host ends non-zero (exit 1) and says so"
    else fail "--ssh-state: completed install with the snapshot left (rc=$rc)"; show; fi
    "$REAL_RM" -rf "$T"/slmos-ssh-snap.*

    # C11: --check on a tree that is not "slmos/ssh is a directory".
    check_malformed() {  # <label> <setup command> <expected text>
        install_sd
        ( cd "$T/esp" && eval "$2" )
        again; run --check 192.0.2.1; rc=$?
        if [ "$rc" = 0 ] && grep -q "slmos/ssh: MALFORMED: $3" "$T/out" && grep -q "WARNING SSH_STATE_BAD_ESP: $3" "$T/out" \
           && ! grep -q "slmos/ssh: none" "$T/out" && ! has '^mount ro=0'; then
            ok "--check: $1 is reported as malformed, not as no SSH state"
        else fail "--check: $1 (rc=$rc)"; show; fi
    }
    check_malformed "a regular file named slmos/ssh" 'rm -r slmos/ssh; : > slmos/ssh' "slmos/ssh is there and is not a directory"
    check_malformed "a regular file named slmos" 'rm -r slmos; : > slmos' "slmos is there and is not a directory"
    check_malformed "a link named slmos/ssh" 'mv slmos/ssh slmos/real; ln -s real slmos/ssh' "slmos/ssh is there and is not a directory"
    install_sd
    ( cd "$T/esp" && rm slmos/ssh/passwd && mkdir slmos/ssh/passwd )
    again; run --check 192.0.2.1; rc=$?
    if [ "$rc" = 0 ] && grep -q "slmos/ssh/passwd .*not a regular file: the boot will refuse it" "$T/out" \
       && grep -q "slmos/ssh/host_ed25519_key .*fingerprint SHA256:" "$T/out"; then
        ok "--check: a directory named passwd is listed as not a regular file"
    else fail "--check: directory named passwd (rc=$rc)"; show; fi
    install_sd
    FIND_FAIL_MATCH="-mindepth" run --check 192.0.2.1; rc=$?
    if [ "$rc" = 1 ] && grep -q "the lookup of slmos on the ESP failed: .*is not known" "$T/out" && ! grep -q "slmos/ssh: none" "$T/out"; then
        ok "--check: a failed lookup is an error (exit 1), not 'no SSH state'"
    else fail "--check: failed lookup (rc=$rc)"; show; fi
    install_sd
    FIND_FAIL_MATCH="/slmos/ssh/ -mindepth" run --check 192.0.2.1; rc=$?
    if [ "$rc" = 1 ] && grep -q "slmos/ssh on the ESP could not be listed" "$T/out" && ! grep -q "slmos/ssh: none" "$T/out"; then
        ok "--check: a listing of slmos/ssh that fails is an error (exit 1), not 'no SSH state'"
    else fail "--check: failed listing of slmos/ssh (rc=$rc)"; show; fi

    # S4: the fingerprints of the host key on the board and of the one
    # coming, before the marker is written.
    fp_of() { python3 -I "$STATE" show "$1" 2>/dev/null | sed -n 's/.*fingerprint \(SHA256:[A-Za-z0-9+/]*\).*/\1/p' | head -n1; }
    fsd=$(fp_of "$SD"); fs2=$(fp_of "$T/state2")
    line_of() { grep -n -m1 -F -- "$1" "$T/out" | cut -d: -f1; }
    install_sd
    run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    a=$(line_of "esp: host key on the board now:  fingerprint $fsd"); b=$(line_of "esp: host key after this run:    fingerprint $fs2")
    c=$(line_of "NOTE: the host key CHANGES. Nothing ties a state directory to a board"); m=$(line_of "installing on the drive")
    if [ "$rc" = 0 ] && [ -n "$fsd" ] && [ -n "$fs2" ] && [ "$fsd" != "$fs2" ] && [ -n "$a" ] && [ -n "$b" ] && [ -n "$c" ] && [ -n "$m" ] \
       && [ "$a" -lt "$m" ] && [ "$b" -lt "$m" ] && [ "$c" -lt "$m" ]; then
        ok "--ssh-state: the board's host key fingerprint and the incoming one are printed, with the change noted, before the marker is written"
    else fail "--ssh-state: host key fingerprints before the install (rc=$rc)"; show; fi
    again
    if run --ssh-state 192.0.2.1 "$T/state2" && grep -q "esp: the host key stays the same" "$T/out" && ! grep -q "host key CHANGES" "$T/out"; then
        ok "--ssh-state: installing the same key again says that the host key stays the same"
    else fail "--ssh-state: same key again"; show; fi
    reset
    if run --ssh-state 192.0.2.1 "$SD" && grep -q "esp: host key on the board now:  none" "$T/out" \
       && grep -q "esp: host key after this run:    fingerprint $fsd" "$T/out" && ! grep -q "host key CHANGES" "$T/out"; then
        ok "--ssh-state: a first install shows that the board had no host key"
    else fail "--ssh-state: first install fingerprints"; show; fi
    # Two different keys whose printed notes are the same (both damaged in
    # the same way, as with no openssl on the board): the change is
    # decided from the files' hashes, so it is still announced.
    mkdir -p "$T/flip2"; cp "$SD/host_ed25519_key" "$T/flip2/host_ed25519_key"; flipbit "$T/flip2/host_ed25519_key" 61
    reset
    SSH_STATE_UNCHECKED=1 run --ssh-state 192.0.2.1 "$T/flip"
    again; SSH_STATE_UNCHECKED=1 run --ssh-state 192.0.2.1 "$T/flip2"; rc=$?
    n1=$(sed -n 's/^esp: host key on the board now:  \(.*\) (file sha256 .*/\1/p' "$T/out")
    n2=$(sed -n 's/^esp: host key after this run:    \(.*\) (file sha256 .*/\1/p' "$T/out")
    if [ "$rc" = 0 ] && [ -n "$n1" ] && [ "$n1" = "$n2" ] && ! cmp -s "$T/flip/host_ed25519_key" "$T/flip2/host_ed25519_key" \
       && grep -q "NOTE: the host key CHANGES" "$T/out" && ! grep -q "the host key stays the same" "$T/out"; then
        ok "--ssh-state: two different keys with the same printed note are still announced as a change (decided from the hashes)"
    else fail "--ssh-state: change decided from the printed notes (rc=$rc)"; show; fi
    again
    if SSH_STATE_UNCHECKED=1 run --ssh-state 192.0.2.1 "$T/flip2" && grep -q "the host key stays the same" "$T/out"; then
        ok "--ssh-state: the same damaged key again stays the same"
    else fail "--ssh-state: same damaged key again"; show; fi
    install_sd
    if run --ssh-state-clear 192.0.2.1 && grep -q "esp: host key on the board now:  fingerprint $fsd" "$T/out" \
       && grep -q "esp: host key after this run:    none (this run removes the host key" "$T/out"; then
        ok "--ssh-state-clear: shows the host key it removes"
    else fail "--ssh-state-clear: fingerprint of the removed key"; show; fi

    # A staged copy that is not the file the host checked: exit 8 before
    # the ESP is mounted for writing; both files in use stay.
    for n in 1 2; do
        install_sd
        SCP_CORRUPT_AT=$n run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
        if [ "$rc" = 8 ] && has '^scp-corrupted' && grep -q "STAGING_MISMATCH: .*nothing on it changed" "$T/out" \
           && ! has '^mount ro=0' && board_has "$SD" && no_copies_left; then
            ok "--ssh-state: a damaged staged copy (upload $n) stops the run (exit 8) before any write; both files in use are intact"
        else fail "--ssh-state: staging mismatch at upload $n (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh"; fi
    done
    # The directory changes after the checks, while the run waits for the
    # board: the checked snapshot is what is uploaded and installed.
    install_sd
    cp -r "$T/state2" "$T/state3"
    if SSH_PROBE_HOOK="printf garbage > '$T/state3/host_ed25519_key'; printf garbage > '$T/state3/passwd'" \
           run --ssh-state 192.0.2.1 "$T/state3" \
       && [ "$(cat "$T/state3/passwd")" = garbage ] && board_has "$T/state2" && no_copies_left; then
        ok "--ssh-state: files that change in the directory during the wait do not reach the ESP (the checked snapshot does)"
    else fail "--ssh-state: source changed during the wait (rc=$?)"; show; ls -la "$T/esp/slmos/ssh"; fi
    # The temporary files are lost on the way to the drive (a fresh
    # read-only mount does not show them): the files in use stay.
    install_sd
    cp -r "$T/esp/." "$T/esp-stale/"
    STALE_RO=1 run --ssh-state 192.0.2.1 "$T/state2"; rc=$?
    if [ "$rc" = 1 ] && grep -q "checksum mismatch on ESP for the temporary file(s) .*step S1" "$T/out" \
       && grep -q "stopped before any file in use was changed; .* removed and seen gone" "$T/out" \
       && board_has "$SD" && no_copies_left; then
        ok "--ssh-state: a lost write of the temporary files (exit 1) leaves both files in use intact"
    else fail "--ssh-state: lost write of the temporary files (rc=$rc)"; show; ls -la "$T/esp/slmos/ssh"; fi
    # A staged image is compared the same way, before the ESP is written.
    reset
    SCP_CORRUPT_AT=1 run 192.0.2.1 "$T/new.efi"; rc=$?
    if [ "$rc" = 8 ] && grep -q "STAGING_MISMATCH" "$T/out" && ! has '^mount ro=0' && ! has '^bootnext' \
       && cmp -s "$T/old.efi" "$T/esp/EFI/SLMOS/SLMOS.efi"; then
        ok "deploy: a damaged staged image stops the run (exit 8) before any write, no BootNext"
    else fail "deploy: staged image mismatch (rc=$rc)"; show; fi
    rm -f "$T/rtmp/slmos-uefi.efi"   # a staged image is not a secret: it stays

    # Review round 2, C5: a whole, valid user file with no user line.
    # --ssh-state takes it, and --check lists it and exits 0.
    mkdir "$T/nousers"; cp "$SD/host_ed25519_key" "$T/nousers/"
    printf '# nobody yet\n\n# still nobody\n' > "$T/payload"
    envelope2 "$T/nousers/passwd" "$T/payload"
    reset
    if run --ssh-state 192.0.2.1 "$T/nousers" && board_has "$T/nousers"; then
        ok "--ssh-state: a user file with comments only is installed"
    else fail "--ssh-state: comment-only user file"; show; fi
    : > "$LOG"; rm -f "$T/fsck_count"
    run --check 192.0.2.1; rc=$?
    if [ "$rc" = 0 ] && grep -q "slmos/ssh/passwd .*no users (comments or blank lines only)" "$T/out" \
       && grep -q "slmos/ssh/host_ed25519_key .*fingerprint $fp\$" "$T/out" && grep -q '^efi: BootOrder' "$T/out"; then
        ok "--check: a comment-only user file is listed as no users, exit 0, and the listing goes on to the boot variables"
    else fail "--check: comment-only user file (rc=$rc)"; show; fi

    # The remote cleanup removes only the staging directory that
    # --ssh-state made (mktemp name), never the directory a --put file
    # was staged in, even when that directory is left empty.
    reset
    mkdir "$T/rtmp-put"
    if JUD_RTMP="$T/rtmp-put" run --put 192.0.2.1 "$T/text.bin" slmos/other/notes.bin \
       && cmp -s "$T/text.bin" "$T/esp/slmos/other/notes.bin" && [ -d "$T/rtmp-put" ]; then
        ok "--put beside slmos/ssh: written, and its staging directory is kept"
    else fail "--put beside slmos/ssh: staging directory"; show; ls -la "$T/rtmp-put" 2>&1; fi
    rm -rf "$T/rtmp-put"
    # A --put file is compared with the host's hash before the ESP is
    # written, like a staged image.
    reset
    SCP_CORRUPT_AT=1 run --put 192.0.2.1 "$T/text.bin" slmos/other/notes.bin; rc=$?
    if [ "$rc" = 8 ] && grep -q "STAGING_MISMATCH" "$T/out" && ! has '^mount ro=0' && [ ! -e "$T/esp/slmos" ]; then
        ok "--put: a damaged staged copy stops the run (exit 8) before any write"
    else fail "--put: staged copy mismatch (rc=$rc)"; show; fi
    rm -f "$T/rtmp/slmos-esp-put.bin"
    # sshd's two files change only as a pair: --put and --rm refuse a path
    # in slmos/ssh (FAT names ignore case), before the board is contacted.
    ssh_only='is in sshd.s state directory on the ESP: use --ssh-state'
    refuse "--put into slmos/ssh" "$ssh_only" --put 192.0.2.1 "$SD/passwd" slmos/ssh/passwd
    refuse "--put into SLMOS/SSH (case)" "$ssh_only" --put 192.0.2.1 "$SD/passwd" SLMOS/Ssh/host_ed25519_key
    refuse "--put of the install marker" "$ssh_only" --put 192.0.2.1 "$T/text.bin" slmos//ssh/installing
    refuse "--rm in slmos/ssh" "$ssh_only" --rm 192.0.2.1 slmos/ssh/passwd
    refuse "--rm of the install marker" "$ssh_only" --rm 192.0.2.1 ./slmos/ssh/installing
    refuse "--rm of slmos/ssh itself" "$ssh_only" --rm 192.0.2.1 slmos/ssh/
    # Other spellings FAT resolves to the same place (review round 4, W3).
    refuse "--rm with a '.' component" "$ssh_only" --rm 192.0.2.1 slmos/./ssh/installing
    refuse "--put with leading './' twice" "$ssh_only" --put 192.0.2.1 "$SD/passwd" ././slmos/ssh/passwd
    refuse "--put with a trailing dot on a component" "$ssh_only" --put 192.0.2.1 "$SD/passwd" slmos/ssh./passwd
    refuse "--rm with a trailing space on a component" "$ssh_only" --rm 192.0.2.1 "slmos /ssh/passwd"
    refuse "--rm with dots and case" "$ssh_only" --rm 192.0.2.1 "Slmos./SSH. /installing."
    # A neighbour is not caught by it.
    reset
    if run --put 192.0.2.1 "$T/text.bin" slmos/sshd/notes.bin && cmp -s "$T/text.bin" "$T/esp/slmos/sshd/notes.bin"; then
        ok "--put into slmos/sshd (another directory) is allowed"
    else fail "--put into slmos/sshd refused"; show; fi
    rm -f "$T/rtmp/slmos-esp-put.bin"

    mkdir "$T/emptystate"
    refuse "--ssh-state with an empty directory" "neither host_ed25519_key nor passwd" --ssh-state 192.0.2.1 "$T/emptystate"
    refuse "--ssh-state with no directory" "ssh-state takes 2 arguments" --ssh-state 192.0.2.1
    refuse "--ssh-state with a missing directory" "is not a directory" --ssh-state 192.0.2.1 "$T/nosuchdir"
    refuse "--ssh-state --no-reboot" "goes with --session only" --ssh-state --no-reboot 192.0.2.1 "$SD"
    refuse "surplus argument (--ssh-state-clear)" "takes at most 1" --ssh-state-clear 192.0.2.1 extra
else
    fail "slmos-ssh-state.py could not make a state directory"; cat "$T/keygen.out"
fi

# The waits above were near zero; a real board keeps the 1 s defaults.
if grep -qF 'tick="${JUD_ESP_TICK:-1}"' "$SCRIPT" && grep -qF 'reboot_delay="${JUD_REBOOT_DELAY:-1}"' "$SCRIPT"; then
    ok "board waits default to 1 s (ESP wait step, reboot delay)"
else fail "board wait defaults changed"; fi

[ "$fails" -eq 0 ] && echo "test-jetson-uefi-deploy: PASS" || { echo "test-jetson-uefi-deploy: $fails FAILED"; exit 1; }
