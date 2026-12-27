#!/usr/bin/env bash
#
# jetson-uefi-deploy.sh — stage an SLM-OS PE image for UEFI-direct boot
# on a Jetson Orin Nano and boot it once (#26); keep and restore the
# previous image, boot a per-session image without replacing the default
# (#1310); make other writes to the NVMe ESP with the same on-disk checks
# (#1187).
#
# Board layout this expects (set up 2026-11-02 on jetson-nano-2, see
# docs/deploy/jetson-uefi-direct.md):
#   - Linux runs from the SD card (the deploy host).
#   - NVMe partition 2 is a FAT32 ESP labelled SLMOS-ESP.
#   - A UEFI boot entry labelled "SLM-OS NVMe" points at
#     \EFI\SLMOS\SLMOS.efi on that ESP.
#
# Usage:
#   jetson-uefi-deploy.sh <board-ip> [slmos.bin]        deploy (default)
#   jetson-uefi-deploy.sh --restore <board-ip>          put SLMOS.efi.prev back
#   jetson-uefi-deploy.sh --clear-prev <board-ip>       drop the backup (--keep)
#   jetson-uefi-deploy.sh --session <board-ip> [img]    boot img once, default untouched
#   jetson-uefi-deploy.sh --session --no-reboot <board-ip> [img]
#                                     as --session, then power off (cold boot, #1539)
#   jetson-uefi-deploy.sh --session-clear <board-ip>    remove the session image + entry
#   jetson-uefi-deploy.sh --bootnext <board-ip>         BootNext to "SLM-OS NVMe" + reboot, no write
#   jetson-uefi-deploy.sh --clear-bootnext <board-ip>   delete a pending BootNext, no write
#   jetson-uefi-deploy.sh --put <board-ip> <file> <esp-path>
#   jetson-uefi-deploy.sh --rm  <board-ip> <esp-path>
#   jetson-uefi-deploy.sh --ssh-state <board-ip> <dir>  write sshd's host key and user file
#   jetson-uefi-deploy.sh --ssh-state-clear <board-ip>  remove both
#   jetson-uefi-deploy.sh --check <board-ip> [sha256]   read-only check and status
#                                     (sha256: full, or a prefix of >= 16 hex digits)
#
# --ssh-state (#1400) makes \slmos\ssh on the ESP hold what <dir> holds:
# host_ed25519_key and passwd, as scripts/slmos-ssh-state.py makes them.
# The EFI stub of a NET_SSHD image reads them at boot (docs/ssh.md, "The
# host key and users on a Jetson"); SLM-OS never writes them. Each file
# is checked on the host first the way the kernel checks it at boot
# (`slmos-ssh-state.py check`); one that would be refused stops the run
# before the board is contacted (exit 7, SSH_STATE_REFUSED;
# SSH_STATE_UNCHECKED=1 copies it all the same, only for testing the
# boot's refusal on a board). A file that
# <dir> does not have is removed from the ESP; a <dir> with neither is a
# usage error; so is a name in <dir> that is there but is not a regular
# readable file (a directory, a dangling link): nothing on the board is
# changed. The two files are read from <dir> once, into a private
# snapshot on the host (a new 0700 directory, deleted on every exit);
# the checks, the hashes and the upload all use that snapshot, so a
# change in <dir> while the run waits for the board cannot reach the ESP
# unchecked. On the board each staged copy is compared with the hash of
# the checked file before the ESP is mounted for writing
# (STAGING_MISMATCH, exit 8: the ESP is as it was; this comparison is
# made for a staged image and a --put file too). A replacement is
# written as <name>.new, flushed and read back from a fresh mount, and
# only then renamed over the file in use; a file <dir> lacks is deleted
# after that. A failed or lost write therefore leaves the files in use
# as they were. The copies are staged in a new root-only directory under the
# board's /dev/shm (RAM, not the SD card), deleted by the remote script
# on every exit and once more by this script when it ends; if the board
# cannot be reached for that, the run fails with STAGED_COPIES_LEFT and
# names the directory. --ssh-state-clear removes
# both files: the next boot then makes a host key for that boot only
# and has no users. Neither mode
# sets BootNext or reboots. These files hold a private key and password
# hashes: who can read or replace them is in docs/security.md.
#
# Every write is one ESP transaction, run over SSH on the board's SD
# Linux (FAT hygiene, #1187):
#   0. wait (ESP_WAIT_SECS, default 30) for the ESP device node: right
#      after SD Linux boots, ssh answers before udev has probed the NVMe
#      and created by-partlabel/SLMOS-ESP (#1328). Still missing: exit 5,
#      ESP_NOT_PRESENT, nothing read or written (not a FAT error)
#   1. fsck.vfat -n the ESP; refuse to write if it reports errors
#   2. mount, apply the writes, sync, umount
#   3. flush the drive's volatile write cache: fsync the partition's
#      block device (the kernel sends a FLUSH; vfat has no sync_fs, so
#      neither `sync` nor `umount` does) and `nvme flush` on NVMe
#   4. drop the page, dentry and buffer caches, so what follows is read
#      from the drive, not from memory
#   5. fsck.vfat -n again, then check every written file's sha256 (and
#      every removed file's absence) from a fresh read-only mount
# Only then is the board rebooted (deploy, --session), powered off
# (--session --no-reboot) or the script done (everything else, and
# BOOT=none): a hard power cycle after a
# successful run cannot lose the write. #1187 lost an ESP update to a
# power cut 22 s after a sync + umount: the SPCC drive has its volatile
# write cache on.
#
# Deploy (#1310): the new image goes to SLMOS.new first, then the
# current SLMOS.efi is renamed SLMOS.efi.prev and SLMOS.new becomes
# SLMOS.efi, so at no point is the ESP left with neither image. If the
# ESP had no SLMOS.efi, an empty SLMOS.efi.none marks that, and
# --restore deletes the new image instead. PREV (default refuse):
#   refuse   an existing SLMOS.efi.prev stops the deploy (exit 3,
#            "PREV_EXISTS"): an earlier run did not restore, and that
#            file may be the board's real original
#   replace  overwrite the existing backup with the current image
#   none     leave any backup alone and overwrite SLMOS.efi in place
# --restore puts SLMOS.efi.prev back (exit 4, "NOTHING_TO_RESTORE", if
# there is neither a backup nor a marker); --clear-prev deletes it after
# a deliberate --keep.
#
# Deploy then sets `efibootmgr --bootnext <SLM-OS NVMe entry>` and runs
# `systemctl reboot`. BOOT=none stops after the verified write (no
# BootNext, no reboot), for a board whose BootOrder already starts
# SLM-OS; power-cycle it after.
#
# --session (#1310) copies the image to \EFI\SLMOS\SESSION.efi, creates
# the boot entry "SLM-OS Session" for that file if it is missing
# (`efibootmgr -C`: not in BootOrder, so nothing else boots it), sets
# BootNext to it and reboots. SLMOS.efi and its backup are not touched,
# so the board's default image survives the session, and the next power
# cycle follows BootOrder again. --session-clear deletes the file and
# the entry, and a BootNext still pointing at it.
#
# Options come before <board-ip>. An option word after it, or more
# arguments than the mode takes, is a usage error (exit 2) before the
# board is contacted, so a trailing --no-reboot is never ignored. So are
# too few arguments for --put and --rm (#1630).
#
# --no-reboot (#1539) goes with --session only, in either order
# (`--session --no-reboot` or `--no-reboot --session`): the same write,
# flush, on-disk checks and BootNext to "SLM-OS Session", then
# `systemctl poweroff` instead of `systemctl reboot`, so the session
# image's boot is a cold power-on boot, not a warm reset out of SD Linux
# (#1541). The caller then waits for the board to stop answering ping,
# turns the outlet off (labctl power_off), waits at least 45 s (#1329)
# and powers it on (power_on): the firmware consumes BootNext on that
# boot, and the boot after it follows BootOrder again. It is a usage
# error (exit 2, nothing touched) with any other mode (deploy, --check,
# --restore, --session-clear, --bootnext, ...) and with BOOT=none (no
# BootNext would be set, so nothing would boot the session image).
#
# --bootnext boots the current SLMOS.efi once through "SLM-OS NVMe"
# (loops on a board whose power-on default is SD Linux); --clear-bootnext
# deletes a pending BootNext (a deploy that set it but never rebooted).
# Neither writes the ESP.
#
# Exit status: 0 = every check passed (deploy and --session have then
# set BootNext and started `systemctl reboot` in the background,
# --session --no-reboot `systemctl poweroff`, so the script returns
# before the board goes down); non-zero = no BootNext was set and no
# reboot or poweroff was started. 3 = PREV_EXISTS, 4 = NOTHING_TO_RESTORE,
# 5 = ESP_NOT_PRESENT (the ESP device node never appeared: udev still
# probing, retry; #1328), 6 = NOT_PE (the image, or an .efi given to
# --put, is not a PE image; refused on the host, nothing copied),
# 7 = SSH_STATE_REFUSED (--ssh-state: a file in the directory would be
# refused at boot; nothing copied),
# 8 = STAGING_MISMATCH (a copy that reached the board is not the file
# the host hashed; the ESP was not mounted for writing),
# 2 = usage (including --no-reboot outside --session, or with
# BOOT=none; no board IP; an option after the board IP; surplus or
# missing arguments), 1 = anything else (fsck, checksum, ssh, missing entry).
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
# prints the \EFI\SLMOS listing with each file's sha256 and the boot
# variables (the deploy skill's before/after state record). It also
# lists \slmos\ssh (#1400): each file's size and sha256 prefix, the host
# key's public fingerprint and the user names, or "none" when the
# directory is not there. It never prints the private key or a password
# hash.
#
# Test hooks (scripts/tests/test-jetson-uefi-deploy.sh): JUD_SSH and
# JUD_SCP replace the ssh and scp commands, JUD_RTMP the remote staging
# directory (/tmp); JUD_DROP_CACHES replaces /proc/sys/vm/drop_caches on
# the remote side. Two more are read on the remote side, so they only
# reach a local shim (ssh does not pass the environment on), and a real
# board always gets the defaults: JUD_ESP_TICK, the seconds one step of
# the ESP_WAIT_SECS wait sleeps (1), and JUD_REBOOT_DELAY, the seconds
# between "rebooting" and `systemctl reboot` (or "powering off" and
# `systemctl poweroff`) (1, so the ssh session closes first). The host
# test sets both near zero.

set -euo pipefail

MODE=deploy
MODE_OPT=""     # the mode option given, for messages ("" = deploy)
NO_REBOOT=0     # --no-reboot: power off instead of rebooting (#1539)
while [ $# -gt 0 ]; do
    case "$1" in
        --no-reboot) NO_REBOOT=1; shift; continue ;;
        --put) m=put ;;
        --rm) m="rm" ;;
        --ssh-state) m=ssh-state ;;
        --ssh-state-clear) m=ssh-state-clear ;;
        --check) m=check ;;
        --restore) m=restore ;;
        --clear-prev) m=clear-prev ;;
        --session) m=session ;;
        --session-clear) m=session-clear ;;
        --bootnext) m=bootnext ;;
        --clear-bootnext) m=clear-bootnext ;;
        -*) echo "jetson-uefi-deploy: unknown option $1" >&2; exit 2 ;;
        *) break ;;
    esac
    [ -z "$MODE_OPT" ] || { echo "jetson-uefi-deploy: $MODE_OPT and $1: give one mode option" >&2; exit 2; }
    MODE=$m; MODE_OPT=$1; shift
done
usage() {
    echo "jetson-uefi-deploy: $*" >&2
    echo "usage: $0 [--restore|--clear-prev|--session [--no-reboot]|--session-clear|--bootnext|--clear-bootnext|--put|--rm|--ssh-state|--ssh-state-clear|--check] <board-ip> ..." >&2
    exit 2
}
[ $# -gt 0 ] || usage "no board IP"
# Options go before the board IP. An option word after it, or more
# arguments than the mode takes, is refused before the board is
# contacted: a `--no-reboot` placed last would otherwise be ignored and
# the board rebooted (#1539 review).
case "$MODE" in
    deploy|session|check) min=1 max=2 ;;
    rm|ssh-state) min=2 max=2 ;;
    put) min=3 max=3 ;;
    *) min=1 max=1 ;;
esac
for a in "$@"; do
    case "$a" in -*) usage "option '$a' after the board IP: options go first" ;; esac
done
[ $# -ge "$min" ] || usage "$MODE_OPT takes $min arguments, got $#: $*"
[ $# -le "$max" ] || usage "${MODE_OPT:-deploy} takes at most $max argument(s), got $#: $*"

BOARD="$1"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ESP_DEV="${ESP_DEV:-/dev/disk/by-partlabel/SLMOS-ESP}"
ENTRY_LABEL="${ENTRY_LABEL:-SLM-OS NVMe}"
SESSION_LABEL="SLM-OS Session"
BOOT="${BOOT:-next}"
ESP_WAIT_SECS="${ESP_WAIT_SECS:-30}"
[[ "$ESP_WAIT_SECS" =~ ^[0-9]+$ ]] || { echo "jetson-uefi-deploy: ESP_WAIT_SECS must be a number of seconds" >&2; exit 2; }
PREV="${PREV:-refuse}"
case "$BOOT" in next|none) ;; *) echo "jetson-uefi-deploy: BOOT must be next or none" >&2; exit 2 ;; esac
case "$PREV" in refuse|replace|none) ;; *) echo "jetson-uefi-deploy: PREV must be refuse, replace or none" >&2; exit 2 ;; esac
if [ "$NO_REBOOT" = 1 ]; then
    [ "$MODE" = session ] || {
        echo "jetson-uefi-deploy: --no-reboot goes with --session only (got ${MODE_OPT:-a plain deploy}): it stages the session image, sets BootNext to it and powers off for a cold boot (#1539)" >&2
        exit 2; }
    [ "$BOOT" = next ] || {
        echo "jetson-uefi-deploy: --no-reboot with BOOT=$BOOT: no BootNext would be set, so the power-on would not boot the session image" >&2
        exit 2; }
fi
if [ -n "${JUD_SSH:-}" ]; then read -r -a SSH <<< "$JUD_SSH"
else SSH=(ssh -o BatchMode=yes -o ConnectTimeout=5 "root@$BOARD"); fi
if [ -n "${JUD_SCP:-}" ]; then read -r -a SCP <<< "$JUD_SCP"
else SCP=(scp -q -o BatchMode=yes); fi
RTMP="${JUD_RTMP:-/tmp}"   # remote staging directory
# sshd's host key and user file are staged in RAM (/dev/shm is a tmpfs),
# so a deleted staged copy leaves nothing on the SD card.
RTMP_SECRET="${JUD_RTMP:-/dev/shm}"

die() { echo "jetson-uefi-deploy: $*" >&2; exit 2; }

# --ssh-state: the private local snapshot of <dir>'s two files (a private
# key and password hashes). Deleted on every exit of this script.
SNAP=""
unsnap() {
    case "$SNAP" in */slmos-ssh-snap.??????????) rm -rf -- "$SNAP" ;; esac
    SNAP=""
}

# Refuse anything that is not a PE32+ image: the firmware would just
# skip it and boot the next entry, which looks like a silent hang of
# SLM-OS. Exit 6, NOT_PE, before anything is copied to the board.
check_pe() {
    local why
    if ! why=$(python3 -I - "$1" <<'PY'
import struct, sys
with open(sys.argv[1], "rb") as f:
    hdr = f.read(0x40)
    if hdr[:2] != b"MZ":
        print("no MZ signature"); sys.exit(1)
    if len(hdr) < 0x40:
        print("truncated DOS header"); sys.exit(1)
    pe = struct.unpack("<I", hdr[0x3C:0x40])[0]
    f.seek(pe)
    if f.read(4) != b"PE\0\0":
        print("no PE signature at offset 0x%x" % pe); sys.exit(1)
PY
    ); then
        echo "jetson-uefi-deploy: NOT_PE: $1 is not a PE image (${why:-unreadable}); nothing was copied" >&2
        exit 6
    fi
}

# ESP paths are relative to the ESP root, '/'-separated, no '..'.
check_esp_path() {
    case "$1" in
        ""|/*|*..*|*:*) die "bad ESP path '$1' (relative, no '..' or ':')" ;;
    esac
}

D=EFI/SLMOS
# Remote operations, applied in order; the remote side records what each
# path must hold afterwards and checks it from a fresh mount:
#   cp:<remote tmp>:<esp path>:<sha256>   copy
#   new:<remote tmp>:<esp path>:<sha256>  replace: written as <esp path>.new,
#                                         flushed and read back from a fresh
#                                         mount first, then renamed over
#                                         <esp path> (--ssh-state)
#   rm:<esp path>                         delete (absent is fine)
#   mv:<from>:<to>                        rename; <from> must exist
#   bak:<file>:<backup>:<policy>          rename <file> to <backup> (policy above)
#   restore:<file>:<backup>               put <backup> back over <file>
#   check:<esp path>:<sha256 or empty>    read-only
OPS=()
UPLOAD=()     # pairs: local file, remote tmp
SSH_DIR=slmos/ssh   # sshd's host key and user file (#1400, boot_ssh.h)
ENTRY=""      # label for BootNext ("" = none)
ENTRY_CREATE="" # ESP path for a missing entry (only --session)
ENTRY_DELETE="" # label to delete (only --session-clear)
img_arg() {
    IMG="${1:-$ROOT/build/kernel/slmos.bin}"
    [ -f "$IMG" ] || die "$IMG not found"
    check_pe "$IMG"
    SUM=$(sha256sum "$IMG" | cut -d' ' -f1)
    UPLOAD=("$IMG" "$RTMP/slmos-uefi.efi")
}
case "$MODE" in
    deploy)
        img_arg "${2:-}"
        if [ "$PREV" = none ]; then
            OPS=("cp:$RTMP/slmos-uefi.efi:$D/SLMOS.efi:$SUM")
        else
            OPS=("cp:$RTMP/slmos-uefi.efi:$D/SLMOS.new:$SUM"
                 "bak:$D/SLMOS.efi:$D/SLMOS.efi.prev:$PREV"
                 "mv:$D/SLMOS.new:$D/SLMOS.efi")
        fi
        [ "$BOOT" = next ] && ENTRY="$ENTRY_LABEL"
        ;;
    restore)
        OPS=("restore:$D/SLMOS.efi:$D/SLMOS.efi.prev")
        ;;
    clear-prev)
        OPS=("rm:$D/SLMOS.efi.prev" "rm:$D/SLMOS.efi.none")
        ;;
    session)
        img_arg "${2:-}"
        OPS=("cp:$RTMP/slmos-uefi.efi:$D/SESSION.efi:$SUM")
        if [ "$BOOT" = next ]; then ENTRY="$SESSION_LABEL"; ENTRY_CREATE='\EFI\SLMOS\SESSION.efi'; fi
        ;;
    session-clear)
        OPS=("rm:$D/SESSION.efi")
        ENTRY_DELETE="$SESSION_LABEL"
        ;;
    bootnext)
        OPS=("bootnext:$D/SLMOS.efi")
        ENTRY="$ENTRY_LABEL"
        ;;
    clear-bootnext)
        OPS=("clearnext:")
        ;;
    put)
        SRC="$2" DST="$3"
        [ -f "$SRC" ] || die "$SRC not found"
        check_esp_path "$DST"
        case "$DST" in *.efi|*.EFI) check_pe "$SRC" ;; esac
        UPLOAD=("$SRC" "$RTMP/slmos-esp-put.bin")
        OPS=("cp:$RTMP/slmos-esp-put.bin:$DST:$(sha256sum "$SRC" | cut -d' ' -f1)")
        ;;
    rm)
        DST="$2"
        check_esp_path "$DST"
        OPS=("rm:$DST")
        ;;
    ssh-state)
        SRC_DIR="$2"
        [ -d "$SRC_DIR" ] || die "$SRC_DIR is not a directory"
        # Each of the two names is either a regular file that can be read,
        # or not there at all (then it is removed from the ESP). Anything
        # else (a directory, a dangling link, a device, an unreadable file)
        # stops the run here, before the board is contacted: taking it for
        # "absent" would delete the board's working file (review C4).
        present=()
        SSH_PRESENT=()   # names to copy
        SSH_ABSENT=()    # names to remove from the ESP
        for f in host_ed25519_key passwd; do
            p="$SRC_DIR/$f"
            if [ ! -e "$p" ] && [ ! -L "$p" ]; then
                SSH_ABSENT+=("$f")
            elif [ -f "$p" ] && [ -r "$p" ]; then
                present+=("$p"); SSH_PRESENT+=("$f")
            else
                die "$p is not a regular file that can be read (a directory, a dangling link, or no read permission?); nothing on the board was changed"
            fi
        done
        [ "${#present[@]}" -gt 0 ] \
            || die "$SRC_DIR has neither host_ed25519_key nor passwd (make them with scripts/slmos-ssh-state.py; --ssh-state-clear removes both from the ESP)"
        # A private snapshot (review round 2, C2). Each file is read from
        # <dir> once, here. The checks, the hashes and the upload below
        # all use the snapshot, so a file that changes in <dir> while the
        # run waits for the board (up to WAIT_SECS) cannot reach the ESP
        # unchecked. A new 0700 directory, deleted on every exit.
        SNAP=$(umask 077 && mktemp -d "${TMPDIR:-${XDG_RUNTIME_DIR:-/tmp}}/slmos-ssh-snap.XXXXXXXXXX") \
            || { SNAP=""; die "could not make a private snapshot directory; nothing on the board was changed"; }
        trap unsnap EXIT
        present=()
        for f in "${SSH_PRESENT[@]}"; do
            cp -- "$SRC_DIR/$f" "$SNAP/$f" \
                || die "could not read $SRC_DIR/$f; nothing on the board was changed"
            present+=("$SNAP/$f")
        done
        # The kernel's own checks, on the host: a file the boot would
        # refuse is never copied.
        # SSH_STATE_UNCHECKED=1 copies it all the same: only for testing
        # the boot's refusal on a board. (The tools are given the
        # snapshot; their messages name <dir>, where the files came from.)
        ssh_unchecked=0
        if ! checked=$(python3 -I "$ROOT/scripts/slmos-ssh-state.py" check "${present[@]}" 2>&1); then
            [ -z "$checked" ] || printf '%s\n' "${checked//"$SNAP"/"$SRC_DIR"}" >&2
            if [ "${SSH_STATE_UNCHECKED:-}" != 1 ]; then
                echo "jetson-uefi-deploy: SSH_STATE_REFUSED: a file in $SRC_DIR would be refused at boot; nothing was copied" >&2
                exit 7
            fi
            ssh_unchecked=1
            echo "ssh-state: SSH_STATE_UNCHECKED=1: copying a file the boot will refuse (refusal test only)"
        elif [ -n "$checked" ]; then
            printf '%s\n' "${checked//"$SNAP"/"$SRC_DIR"}" >&2
        fi
        # After a passed check `show` cannot fail (both read the same
        # snapshot); if it does, the tool is broken: stop, nothing copied.
        if shown=$(python3 -I "$ROOT/scripts/slmos-ssh-state.py" show "$SNAP" 2>&1); then
            sed 's/^/ssh-state: /' <<< "${shown//"$SNAP"/"$SRC_DIR"}"
        elif [ "$ssh_unchecked" = 1 ]; then
            sed 's/^/ssh-state: /' <<< "${shown//"$SNAP"/"$SRC_DIR"}"
        else
            sed 's/^/ssh-state: /' <<< "${shown//"$SNAP"/"$SRC_DIR"}" >&2
            echo "jetson-uefi-deploy: SSH_STATE_REFUSED: slmos-ssh-state.py show failed on $SRC_DIR after its check passed; nothing was copied" >&2
            exit 7
        fi
        # The hashes are taken now, from the snapshot; the staging paths
        # and the operations are made once the board has given a private
        # staging directory.
        SSH_SUMS=()
        for f in "${SSH_PRESENT[@]}"; do
            s=$(sha256sum "$SNAP/$f" | cut -d' ' -f1)
            [[ "$s" =~ ^[0-9a-f]{64}$ ]] || die "could not hash the snapshot of $SRC_DIR/$f; nothing on the board was changed"
            SSH_SUMS+=("$s")
        done
        ;;
    ssh-state-clear)
        OPS=("rm:$SSH_DIR/host_ed25519_key" "rm:$SSH_DIR/passwd")
        ;;
    check)
        # ${2:-} first: with no sha, a bare ${2,,} is unbound under set -u (#1326).
        want="${2:-}"; want="${want,,}"
        [ -z "$want" ] || [[ "$want" =~ ^[0-9a-f]{16,64}$ ]] \
            || { echo "--check: sha256 must be 16 to 64 hex digits (a prefix is compared as a prefix)" >&2; exit 2; }
        OPS=("check:$D/SLMOS.efi:$want")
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

# sshd's host key and user file are staged in a directory of their own
# that only root can enter (mktemp -d: a new name each run, mode 0700), in
# RAM. Two things delete it: the remote script on every exit of its own,
# and the trap below on every exit of this script, so a transport failure
# between the upload and the remote script (or during it) does not leave
# the copies behind (review C6). If the board cannot be reached for that
# last delete, the run says so and names the directory; nothing can do
# more from here, and the copies are in RAM, gone at the board's next
# power-off.
STAGE=""
unstage_remote() {
    local rc=$? try
    trap - EXIT
    unsnap
    [ -n "$STAGE" ] || exit "$rc"
    for try in 1 2 3; do
        if "${SSH[@]}" "rm -rf -- $(printf '%q' "$STAGE") && [ ! -e $(printf '%q' "$STAGE") ]" 2>/dev/null; then
            exit "$rc"
        fi
        sleep 2
    done
    echo "jetson-uefi-deploy: WARNING: STAGED_COPIES_LEFT: the board did not answer, so the staged host key and user file may still be in $STAGE on the board (RAM: gone at its next power-off). Delete that directory by hand over SSH, or power the board off" >&2
    [ "$rc" != 0 ] || rc=1
    exit "$rc"
}
if [ "$MODE" = ssh-state ]; then
    trap unstage_remote EXIT
    # The name comes back from the board and is later passed to rm -rf
    # there, so only the pattern asked for is accepted. (A call cut off
    # after the board made the directory leaves an empty one, no copies.)
    STAGE=$("${SSH[@]}" "umask 077 && d=\$(mktemp -d $(printf '%q' "$RTMP_SECRET/slmos-ssh.XXXXXXXXXX")) && chmod 700 \"\$d\" && printf '%s\n' \"\$d\"") \
        || { STAGE=""; die "could not make a private staging directory in $RTMP_SECRET on the board; nothing was copied"; }
    case "$STAGE" in
        "$RTMP_SECRET"/slmos-ssh.??????????) ;;
        *) STAGE=""; die "the board answered with an unexpected staging directory name; nothing was copied" ;;
    esac
    for ((i = 0; i < ${#SSH_PRESENT[@]}; i++)); do
        f=${SSH_PRESENT[i]}
        UPLOAD+=("$SNAP/$f" "$STAGE/$f")
        OPS+=("new:$STAGE/$f:$SSH_DIR/$f:${SSH_SUMS[i]}")
    done
    for f in "${SSH_ABSENT[@]}"; do
        echo "ssh-state: no $f in $SRC_DIR: removing it from the ESP"
        OPS+=("rm:$SSH_DIR/$f")
    done
fi

for ((i = 0; i < ${#UPLOAD[@]}; i += 2)); do
    "${SCP[@]}" "${UPLOAD[i]}" "root@$BOARD:${UPLOAD[i + 1]}" \
        || die "upload of ${UPLOAD[i]##*/} failed"
done

# ssh joins its arguments into one remote command line, so quote each
# one (the entry labels contain spaces).
AFTER=reboot   # what follows BootNext on the board
[ "$NO_REBOOT" = 0 ] || AFTER=poweroff
"${SSH[@]}" "bash -s -- $(printf '%q ' "$ESP_DEV" "$ESP_WAIT_SECS" "$MODE" "$ENTRY" "$ENTRY_CREATE" "$ENTRY_DELETE" "$AFTER" "${OPS[@]}")" <<'REMOTE'
set -euo pipefail
esp_dev="$1"; esp_wait="$2"; mode="$3"; entry="$4"; entry_create="$5"; entry_delete="$6"; after="$7"; shift 7
drop="${JUD_DROP_CACHES:-/proc/sys/vm/drop_caches}"
tick="${JUD_ESP_TICK:-1}"            # one step of the ESP wait, in seconds
reboot_delay="${JUD_REBOOT_DELAY:-1}"

# Staged copies of sshd's host key and user file (#1400) hold a private
# key and password hashes: they and their staging directory go on every
# exit, a refused write, a missing ESP and a dropped connection included
# (HUP, PIPE and TERM become an exit, so the EXIT trap runs). First,
# before anything here can exit. The local script deletes the directory
# once more when this one ends, however it ends.
staged_secret=()
for op in "$@"; do
    IFS=: read -r kind a b _ <<< "$op"
    case "$kind:$b" in cp:slmos/ssh/*|new:slmos/ssh/*) staged_secret+=("$a") ;; esac
done
unstage() {
    local f
    for f in "${staged_secret[@]+"${staged_secret[@]}"}"; do
        rm -f "$f"
        # Only the private staging directory this run made, never a
        # directory a --put file happened to be staged in.
        case "${f%/*}" in */slmos-ssh.??????????) rmdir "${f%/*}" 2>/dev/null || true ;; esac
    done
}
trap unstage EXIT
trap 'exit 129' HUP
trap 'exit 141' PIPE
trap 'exit 143' TERM

# ssh answers before udev has finished probing the NVMe right after SD
# Linux boots, so by-partlabel/SLMOS-ESP may not exist yet (#1328: it
# appeared ~6 s later). Wait for it; if it never appears, say so with a
# distinct message and exit code: fsck on a missing node would report
# "errors", which reads as a dirty FAT (#1187) and is not one.
waited=0
while [ ! -e "$esp_dev" ]; do
    if [ "$waited" -ge "$esp_wait" ]; then
        echo "ESP_NOT_PRESENT: ESP device not present: $esp_dev still missing ${esp_wait}s after ssh answered (udev not done probing the disk?). Nothing was read or written; this is not a FAT error" >&2
        exit 5
    fi
    if [ "$waited" -eq 0 ] && command -v udevadm >/dev/null 2>&1; then
        udevadm settle --timeout="$esp_wait" >/dev/null 2>&1 || true
        [ ! -e "$esp_dev" ] || break
    fi
    sleep "$tick"; waited=$((waited + 1))
done
[ "$waited" -eq 0 ] || echo "esp: $esp_dev appeared after ${waited}s"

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

# Boot entry number for a label ("" if none).
entry_num() {
    efibootmgr | awk -v l="$1" '
        { name = $0; sub(/^Boot[0-9A-Fa-f]+\*? /, "", name); sub(/\t.*/, "", name) }
        name == l && !found { print substr($1, 5, 4); found = 1 }'
}


fsck_or_die "BEFORE the write; not writing"
mnt=$(mktemp -d)
cleanup() { umount "$mnt" 2>/dev/null || true; rmdir "$mnt" 2>/dev/null || true; unstage; }
trap cleanup EXIT
sha() { if [ -e "$mnt/$1" ]; then sha256sum "$mnt/$1" | cut -d' ' -f1; else echo absent; fi; }

if [ "$mode" = bootnext ] || [ "$mode" = clear-bootnext ]; then
    rmdir "$mnt"; trap - EXIT
    if [ "$mode" = clear-bootnext ]; then
        if efibootmgr | grep '^BootNext:' >/dev/null; then efibootmgr -N >/dev/null; echo "efi: BootNext deleted"
        else echo "efi: no BootNext set"; fi
        exit 0
    fi
    n=$(entry_num "$entry"); [ -n "$n" ] || { echo "no UEFI boot entry labelled '$entry'" >&2; exit 1; }
    efibootmgr --bootnext "$n" >/dev/null
    echo "BootNext=$n ('$entry'); rebooting"
    (sleep "$reboot_delay"; systemctl reboot) >/dev/null 2>&1 &
    exit 0
fi

if [ "$mode" = check ]; then
    flush_esp
    mount -o ro "$esp_dev" "$mnt"
    IFS=: read -r _ path want <<< "$1"
    got=$(sha "$path")
    echo "esp: fsck clean; fresh mount, caches dropped"
    for f in "$mnt"/EFI/SLMOS/*; do
        [ -e "$f" ] || continue
        printf 'esp:   %-16s %10s  %s\n' "${f##*/}" "$(stat -c %s "$f")" "$(sha256sum "$f" | cut -c1-16)"
    done
    for f in EFI/BOOT/BOOTAA64.efi EFI/BOOT/BOOTAA64.EFI; do
        [ ! -e "$mnt/$f" ] || echo "esp: WARNING $f present: the NVMe removable-media entry boots it"
    done
    # sshd's host key and user file (#1400): what is there, never what
    # is in it. The fingerprint is of the public half (bytes 80..111 of
    # the key file), the one `sshd fingerprint` and ssh clients show.
    #
    # Nothing taken from a payload is printed until the whole envelope has
    # passed for the kind the file's NAME calls for (size bound, magic,
    # kind, declared length, SHA-256), in the kernel's order
    # (boot_ssh_envelope_check). A key file under the name `passwd` has a
    # correct checksum and would otherwise have its private seed printed
    # as "user names" (review C3). And user names are printed only when
    # every line has the shape of a user line and a name of plain
    # characters; otherwise the lines are counted, not shown.
    ssh_note() {  # <file> <name>: sets $note; prints nothing itself
        local f="$1" n="$2" size want_kind max b kind len sum
        size=$(wc -c < "$f")
        case "$n" in
            host_ed25519_key) want_kind=1; max=112 ;;
            passwd) want_kind=2; max=2351 ;;
            *) note="not a file the boot reads"; return ;;
        esac
        if [ "$size" -gt "$max" ]; then note="larger than the bound for this file ($max bytes): the boot will refuse it"; return; fi
        if [ "$size" -lt 48 ]; then note="shorter than its 48-byte header (truncated): the boot will refuse it"; return; fi
        if [ "$(head -c 8 "$f" | od -An -tx1 | tr -d ' \n')" != 534c4d5353483100 ]; then
            note="not an SLMSSH1 file: the boot will refuse it"; return
        fi
        # Bytes 8..15 as eight decimal numbers: kind and length, little-endian.
        read -r -a b <<< "$(od -An -tu1 -j8 -N8 "$f" | tr -s ' \n' ' ')"
        kind=$(( b[0] + (b[1] << 8) + (b[2] << 16) + (b[3] << 24) ))
        len=$(( b[4] + (b[5] << 8) + (b[6] << 16) + (b[7] << 24) ))
        if [ "$kind" -ne "$want_kind" ]; then note="a file of the other kind: the boot will refuse it"; return; fi
        if [ "$len" -ne $((size - 48)) ]; then note="its header length and its size disagree (truncated or extended): the boot will refuse it"; return; fi
        if { [ "$want_kind" = 1 ] && [ "$len" -ne 64 ]; } || { [ "$want_kind" = 2 ] && [ "$len" -eq 0 ]; }; then
            note="its payload length is not allowed for this file: the boot will refuse it"; return
        fi
        # The header's SHA-256 covers bytes 0..15 and the payload.
        sum=$( { head -c 16 "$f"; tail -c +49 "$f"; } | sha256sum | cut -c1-64)
        if [ "$sum" != "$(head -c 48 "$f" | tail -c 32 | od -An -tx1 | tr -d ' \n')" ]; then
            note="SHA-256 mismatch (damaged): the boot will refuse it"; return
        fi
        if [ "$want_kind" = 1 ]; then
            # Bytes 80..111 are the public half; the boot also checks that
            # it belongs to the private half, which is not checked here.
            if command -v openssl >/dev/null 2>&1; then
                note="fingerprint SHA256:$( { printf '\0\0\0\013ssh-ed25519\0\0\0\040'; tail -c 32 "$f"; } \
                    | openssl dgst -sha256 -binary | base64 | tr -d '=\n')"
            else note="fingerprint not computed (no openssl)"; fi
            return
        fi
        # The user file. A NUL byte, or a line that is neither blank, a
        # comment nor a user line, means the boot refuses it.
        local lines bad
        if [ "$(tail -c +49 "$f" | tr -d '\0' | wc -c)" -ne "$len" ]; then
            note="holds a NUL byte: the boot will refuse it"; return
        fi
        lines=$(tail -c +49 "$f" | LC_ALL=C grep -acv -e '^$' -e '^#' || true)
        bad=$(tail -c +49 "$f" | LC_ALL=C grep -av -e '^$' -e '^#' \
              | LC_ALL=C grep -acvE '^[^:]{1,32}:\$scrypt\$N=[0-9]{1,3},r=[0-9]{1,3},p=[0-9]{1,3}\$[A-Za-z0-9+/]{22}\$[A-Za-z0-9+/]{43}(:.*)?$' || true)
        if [ "$bad" -ne 0 ]; then
            note="$bad of $lines line(s) are not user lines: the boot will refuse it; no names shown"; return
        fi
        # A count, not grep -q: an early exit would break the pipe and,
        # under pipefail, read as "no such name".
        bad=$(tail -c +49 "$f" | LC_ALL=C grep -av -e '^$' -e '^#' | cut -d: -f1 \
              | LC_ALL=C grep -acv '^[A-Za-z0-9._-]*$' || true)
        if [ "$bad" -ne 0 ]; then
            note="$lines user(s); a name has other characters than A-Z a-z 0-9 . _ -, so no names shown"; return
        fi
        # A whole, valid file with no user line (comments or blank lines
        # only): the boot takes it and has no users. Said here, before
        # the name list: with no line left, the grep below exits 1, and
        # under pipefail and set -e that ended --check with exit 1
        # (review round 2, C5).
        if [ "$lines" -eq 0 ]; then
            note="no users (comments or blank lines only): the boot takes it, and every SSH login is refused"; return
        fi
        # The line shape is checked above; the cost values and repeated
        # names are not (scripts/slmos-ssh-state.py check does both).
        note="users: $(tail -c +49 "$f" | LC_ALL=C grep -av -e '^$' -e '^#' | cut -d: -f1 | paste -sd' ' || true) (line shape checked; cost values and repeated names are not checked here)"
    }
    ssh_seen=0
    for f in "$mnt"/slmos/ssh/*; do
        [ -e "$f" ] || continue
        ssh_seen=1
        n=${f##*/}; note=""
        if [ -f "$f" ]; then ssh_note "$f" "$n"; size=$(wc -c < "$f"); sum16=$(sha256sum "$f" | cut -c1-16)
        else note="not a regular file: the boot will refuse it"; size=-; sum16=-; fi
        printf 'esp:   slmos/ssh/%-18s %6s  %s  %s\n' "$n" "$size" "$sum16" "$note"
    done
    [ "$ssh_seen" = 1 ] || echo "esp:   slmos/ssh: none (a NET_SSHD boot makes a host key for that boot only and has no users)"
    umount "$mnt"
    efibootmgr | grep -E '^Boot(Current|Next|Order)' | sed 's/^/efi: /' || true
    efibootmgr | grep -E 'SLM-OS' | sed 's/\t.*//; s/^/efi: /' || true
    # The listing above prints 16 hex digits, so a before record can be
    # compared with a prefix of at least 16; a full hash compares in full.
    if [ -n "$want" ] && [ "${got:0:${#want}}" != "$want" ]; then
        echo "esp: $path MISMATCH: ${got:0:16}, expected ${want:0:16}" >&2; exit 1
    fi
    exit 0
fi

# Every staged file is compared with the hash of what the host validated
# before the ESP is mounted for writing (review round 2, C2): an upload
# that arrived damaged, or a file that changed on the host after its
# checks, stops the run here with the ESP as it was.
for op in "$@"; do
    IFS=: read -r kind a b c <<< "$op"
    case "$kind" in
        cp|new)
            got=$(sha256sum "$a" 2>/dev/null | cut -d' ' -f1) || got=""
            if [ "$got" != "$c" ]; then
                echo "STAGING_MISMATCH: the copy of $b that reached the board (sha256 ${got:0:16}) is not the file the host checked (${c:0:16}). The ESP was not mounted for writing: nothing on it changed" >&2
                exit 8
            fi ;;
    esac
done

# `new` operations, first half (review round 2, C2): each replacement is
# written beside the file in use, as <name>.new, pushed to the drive and
# read back from a fresh read-only mount. Only when every one of them
# holds what the host checked does the loop below rename them over the
# files in use and run the deletions. A write that failed or was lost
# therefore leaves the files in use as they were.
new_paths=()
for op in "$@"; do
    IFS=: read -r kind a b c <<< "$op"
    [ "$kind" != new ] || new_paths+=("$b")
done
if [ "${#new_paths[@]}" -gt 0 ]; then
    mount "$esp_dev" "$mnt"
    for op in "$@"; do
        IFS=: read -r kind a b c <<< "$op"
        [ "$kind" = new ] || continue
        mkdir -p "$mnt/$(dirname "$b")"
        rm -f "$mnt/$b.new"
        cp "$a" "$mnt/$b.new"
    done
    sync
    umount "$mnt"
    flush_esp
    fsck_or_die "AFTER the temporary files were written (the files in use were not replaced; ${new_paths[*]/%/.new} may be left on the ESP)"
    mount -o ro "$esp_dev" "$mnt"
    bad=""
    for op in "$@"; do
        IFS=: read -r kind a b c <<< "$op"
        [ "$kind" = new ] || continue
        got=$(sha "$b.new")
        [ "$got" = "$c" ] || bad="$bad $b.new (${got:0:16}, expected ${c:0:16})"
    done
    umount "$mnt"
    if [ -n "$bad" ]; then
        # Take the temporary files off again; the files in use stay.
        mount "$esp_dev" "$mnt"
        for b in "${new_paths[@]}"; do rm -f "$mnt/$b.new"; done
        sync
        umount "$mnt"
        flush_esp
        echo "checksum mismatch on ESP for the temporary file(s)$bad (fresh mount). They were deleted; the files in use were not replaced" >&2
        exit 1
    fi
    echo "esp: ${new_paths[*]/%/.new} written and read back (fresh mount, caches dropped); renaming"
fi

declare -A expect
order=()
want_path() { [ -n "${expect[$1]+x}" ] || order+=("$1"); expect[$1]=$2; }
mount "$esp_dev" "$mnt"
for op in "$@"; do
    IFS=: read -r kind a b c <<< "$op"
    case "$kind" in
        cp) mkdir -p "$mnt/$(dirname "$b")"; cp "$a" "$mnt/$b"; want_path "$b" "$c" ;;
        new) mv -f "$mnt/$b.new" "$mnt/$b"; want_path "$b" "$c"; want_path "$b.new" absent ;;
        rm) rm -f "$mnt/$a"; rmdir "$mnt/$(dirname "$a")" 2>/dev/null || true; want_path "$a" absent ;;
        mv) s=$(sha "$a"); [ "$s" != absent ] || { echo "esp: $a missing, cannot rename" >&2; exit 1; }
            mv "$mnt/$a" "$mnt/$b"; want_path "$b" "$s"; want_path "$a" absent ;;
        bak) if [ -e "$mnt/$b" ] || [ -e "$mnt/$a.none" ]; then
                 case "$c" in
                     refuse) echo "PREV_EXISTS: $b (or $a.none) is already on the ESP: an earlier run did not restore. Restore it (--restore), or PREV=replace if the current image is the one to keep" >&2
                             exit 3 ;;
                     replace) rm -f "$mnt/$b" "$mnt/$a.none" ;;
                 esac
             fi
             if [ -e "$mnt/$a" ]; then
                 s=$(sha "$a"); mv "$mnt/$a" "$mnt/$b"; want_path "$b" "$s"
                 echo "esp: backup $b sha256=${s:0:16}"
             else
                 : > "$mnt/$a.none"; want_path "$a.none" "$(sha256sum < /dev/null | cut -d' ' -f1)"
                 echo "NO_ORIGINAL: the ESP had no $a; --restore will delete the new image"
             fi ;;
        restore)
             if [ -e "$mnt/$b" ]; then
                 s=$(sha "$b"); rm -f "$mnt/$a"; mv "$mnt/$b" "$mnt/$a"; want_path "$a" "$s"; want_path "$b" absent
                 echo "esp: restoring $b over $a (sha256=${s:0:16})"
             elif [ -e "$mnt/$a.none" ]; then
                 rm -f "$mnt/$a" "$mnt/$a.none"; want_path "$a" absent; want_path "$a.none" absent
                 echo "esp: the ESP had no $a before the deploy: deleting it"
             else
                 echo "NOTHING_TO_RESTORE: neither $b nor $a.none is on the ESP" >&2; exit 4
             fi ;;
    esac
done
sync
umount "$mnt"
flush_esp
fsck_or_die "AFTER the write (on disk, caches dropped)"
mount -o ro "$esp_dev" "$mnt"
for p in "${order[@]}"; do
    got=$(sha "$p"); w=${expect[$p]}
    if [ "$got" != "$w" ]; then
        echo "checksum mismatch on ESP for $p (fresh mount): ${got:0:16}, expected ${w:0:16}" >&2; exit 1
    fi
    if [ "$w" = absent ]; then echo "esp: $p absent (fresh mount, caches dropped)"
    else echo "esp: $p sha256=${got:0:16} (fresh mount, caches dropped)"; fi
done
umount "$mnt"; rmdir "$mnt"; unstage; trap - EXIT
echo "esp: fsck clean before and after; drive cache flushed"

if [ -n "$entry_delete" ]; then
    n=$(entry_num "$entry_delete")
    if [ -n "$n" ] && efibootmgr | grep "^BootNext: $n" >/dev/null; then
        efibootmgr -N >/dev/null; echo "efi: BootNext (Boot$n) deleted"
    fi
    if [ -n "$n" ]; then efibootmgr -b "$n" -B >/dev/null; echo "efi: deleted Boot$n '$entry_delete'"
    else echo "efi: no entry '$entry_delete'"; fi
fi
if [ -z "$entry" ]; then
    echo "done: no BootNext, no reboot; safe to power-cycle"
    exit 0
fi
n=$(entry_num "$entry")
if [ -z "$n" ] && [ -n "$entry_create" ]; then
    part=$(readlink -f "$esp_dev")
    disk=$(lsblk -no PKNAME "$part" | sed -n 1p)
    pnum=$(cat "/sys/class/block/${part##*/}/partition" 2>/dev/null || echo "${part##*[!0-9]}")
    efibootmgr -C -d "/dev/$disk" -p "$pnum" -L "$entry" -l "$entry_create" >/dev/null
    n=$(entry_num "$entry")
    [ -n "$n" ] && echo "efi: created Boot$n '$entry' -> $entry_create (not in BootOrder)"
fi
[ -n "$n" ] || { echo "no UEFI boot entry labelled '$entry'" >&2; exit 1; }
efibootmgr --bootnext "$n" >/dev/null
if [ "$after" = poweroff ]; then
    # --no-reboot (#1539): a clean OS poweroff; the caller powers the
    # board on through labctl after >= 45 s off, a cold boot of $entry.
    echo "BootNext=$n ('$entry'); powering off (no reboot): power_off after ping stops, >= 45 s off, then power_on"
    (sleep "$reboot_delay"; systemctl poweroff) >/dev/null 2>&1 &
else
    echo "BootNext=$n ('$entry'); rebooting"
    (sleep "$reboot_delay"; systemctl reboot) >/dev/null 2>&1 &
fi
REMOTE
