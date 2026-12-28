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
# made for a staged image and a --put file too). The two files are
# installed as a pair, in the steps written out at ssh_state_install
# below (and in docs/deploy/jetson-uefi-direct.md, "What an interrupted
# install leaves"): each new file is written as <name>.new, flushed and
# read back from a fresh mount; then the install marker
# slmos/ssh/installing is written and flushed; then the .new files are
# renamed over the files in use (mv -fT) and a file <dir> lacks is
# deleted; then the marker is removed. What that promises:
#   - a run that fails before the marker is written leaves the files in
#     use as they were, and removes the temporary files it wrote on every
#     exit, a lost connection included (if that removal fails too, or the
#     run stopped on an fsck error, after which nothing more is written:
#     SSH_STATE_LEFTOVER, and the boot never reads a .new file);
#   - a run that fails or is cut off later leaves the marker, and a boot
#     that finds the marker reads neither file, refuses both and does
#     not start sshd, so one old and one new file are never used
#     together. That run ends PARTIAL_INSTALL (exit 9) and lists what is
#     on the ESP; --check reports the marker and a leftover .new file;
#     rerunning --ssh-state (or --ssh-state-clear) finishes the install;
#   - before the first change every name the install uses is checked
#     (step S0): a directory where a file belongs (or a file where a
#     directory belongs) stops the run with SSH_STATE_BAD_ESP (exit 10),
#     nothing changed. So does any failure of that check itself (a mount,
#     a lookup): exit 10 whatever status the failing command returned;
#   - a name counts as absent only when a listing of its directory
#     succeeded and lacks it. A lookup that fails is an error, never
#     "not there": on the ESP it stops the run with the exit code of its
#     step, and on the host a listing of <dir> that fails is a usage
#     error (exit 2) before the board is contacted, so a failed lookup
#     can neither report a removal that did not happen nor schedule one;
#   - a failed flush of the drive in the cleanup of a failed run is
#     reported: the run then says that it cannot tell what the drive
#     holds (SSH_STATE_LEFTOVER, exit 1; with this run's marker written,
#     PARTIAL_INSTALL, exit 9), not that the ESP is as it was;
#   - before the marker is written the run prints the fingerprint of the
#     host key on the board and of the one it installs, and says whether
#     the key changes. Nothing ties a state directory to a board: the
#     operator reads those two lines.
# One operator per board and one run at a time: nothing locks the ESP
# against a second --ssh-state or --ssh-state-clear run on the same
# board, and two at once can leave a host key from one directory beside
# a user file from the other (#1924; in the lab the labctl claim on the
# board keeps a second operator away).
# --put and --rm refuse a path in slmos/ssh, so the pair changes only
# this way. The copies are staged in a new root-only directory under the
# board's /dev/shm (RAM, not the SD card), deleted by the remote script
# on every exit and once more by this script when it ends; if the board
# cannot be reached for that, the run fails with STAGED_COPIES_LEFT and
# names the directory. A snapshot on the host that cannot be deleted is
# reported the same way (SNAPSHOT_LEFT, a non-zero exit) and does not
# stop the cleanup on the board. --ssh-state-clear removes
# both files, the temporary names and the marker, through the same
# steps: the next boot then makes a host key for that boot only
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
# 9 = PARTIAL_INSTALL (--ssh-state, --ssh-state-clear: the install
# stopped after its marker was written; the boot refuses both files
# until an install finishes; also a failure in the marker step whose
# cleanup could not show the marker gone), 10 = SSH_STATE_BAD_ESP (the
# check before the install, step S0: a directory or other non-file under
# one of the install's names, or the check could not be completed;
# nothing changed),
# 11 = SSH_STATE_TEST_CUT stopped the install on purpose (testing),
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
#
# A removal that fails is said (SNAPSHOT_LEFT, with the directory's
# name) and makes the run end non-zero, but it never ends the exit
# handler it runs in: under `set -e` a failed rm here used to stop
# unstage_remote before it had deleted the staged copies on the board
# or printed STAGED_COPIES_LEFT (#1400 review round 4, C5).
SNAP=""
SNAP_LEFT=""
unsnap() {
    case "$SNAP" in */slmos-ssh-snap.??????????)
        if ! rm -rf -- "$SNAP" 2>/dev/null; then
            SNAP_LEFT=$SNAP
            echo "jetson-uefi-deploy: WARNING: SNAPSHOT_LEFT: the private snapshot of the host key and user file could not be deleted: $SNAP on this host may still hold a private key and password hashes. Delete that directory by hand" >&2
        fi ;;
    esac
    SNAP=""
    return 0
}
unsnap_exit() {
    local rc=$?
    trap - EXIT
    set +e
    unsnap
    if [ -n "$SNAP_LEFT" ] && [ "$rc" = 0 ]; then rc=1; fi
    exit "$rc"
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
# --put and --rm stay out of \slmos\ssh (FAT names ignore case): sshd's
# two files change only as a pair, through --ssh-state and
# --ssh-state-clear, which bracket the change with the install marker the
# boot looks for (#1400 review round 3, C4).
check_not_ssh_state() {
    # The path as FAT resolves it: components compared without case, empty
    # and "." components dropped, trailing dots and spaces of a component
    # ignored ("slmos/./ssh", "SLMOS/ssh./x" and "slmos//ssh " are all
    # slmos/ssh; review round 4, W3).
    local p="" c
    local -a parts
    IFS=/ read -r -a parts <<< "${1,,}"
    for c in "${parts[@]+"${parts[@]}"}"; do
        while [[ "$c" == *[.\ ] ]]; do c="${c%?}"; done
        [ -n "$c" ] || continue
        p="${p:+$p/}$c"
    done
    case "$p" in
        slmos/ssh|slmos/ssh/*|slmos)
            die "'$1' is in sshd's state directory on the ESP: use --ssh-state <dir> or --ssh-state-clear (the host key and user file are installed as a pair; nothing on the board was changed)" ;;
    esac
}

D=EFI/SLMOS
# Remote operations, applied in order; the remote side records what each
# path must hold afterwards and checks it from a fresh mount:
#   cp:<remote tmp>:<esp path>:<sha256>   copy
#   new:<remote tmp>:<esp path>:<sha256>  one file of sshd's pair (--ssh-state;
#                                         with that mode's rm: items it is
#                                         run by ssh_state_install, not by
#                                         the generic loop)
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
        check_not_ssh_state "$DST"
        case "$DST" in *.efi|*.EFI) check_pe "$SRC" ;; esac
        UPLOAD=("$SRC" "$RTMP/slmos-esp-put.bin")
        OPS=("cp:$RTMP/slmos-esp-put.bin:$DST:$(sha256sum "$SRC" | cut -d' ' -f1)")
        ;;
    rm)
        DST="$2"
        check_esp_path "$DST"
        check_not_ssh_state "$DST"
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
        #
        # "Not there" comes only from a listing of <dir> that succeeded
        # and does not hold the name (review round 4, C2). A test such as
        # [ ! -e <dir>/passwd ] is also true when the lookup fails, and a
        # listing that failed part-way lacks names that are there: either
        # would schedule the removal of the board's file.
        ssh_listing=$(ls -A1 -- "$SRC_DIR") \
            || die "could not list $SRC_DIR (the listing failed or stopped part-way); a name that was not seen is not taken for absent, and nothing on the board was changed"
        present=()
        SSH_PRESENT=()   # names to copy
        SSH_ABSENT=()    # names to remove from the ESP
        for f in host_ed25519_key passwd; do
            p="$SRC_DIR/$f"
            if ! grep -qxF -- "$f" <<< "$ssh_listing"; then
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
        trap unsnap_exit EXIT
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
        # The remote side also removes the temporary names and the
        # install marker (ssh_state_install).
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

# SSH_STATE_TEST_CUT=<point> (testing only; --ssh-state and
# --ssh-state-clear): stop the install at that point the way a power cut
# would, with nothing tidied on the ESP (the ESP is unmounted and flushed
# first, so the board is left clean), exit 11. Points: temp, marker,
# change1, changes (ssh_state_install's steps S1, S2, S3 after the first
# change, S3 after the last). It is how the shim tests and a board run
# make each interrupted state.
case "${SSH_STATE_TEST_CUT:-}" in
    "") ;;
    temp|marker|change1|changes)
        case "$MODE" in ssh-state|ssh-state-clear) ;;
            *) die "SSH_STATE_TEST_CUT goes with --ssh-state and --ssh-state-clear only" ;; esac ;;
    *) die "SSH_STATE_TEST_CUT must be temp, marker, change1 or changes" ;;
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
    set +e      # nothing below may end this handler before its last line
    unsnap
    if [ -n "$SNAP_LEFT" ] && [ "$rc" = 0 ]; then rc=1; fi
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
"${SSH[@]}" "bash -s -- $(printf '%q ' "$ESP_DEV" "$ESP_WAIT_SECS" "$MODE" "$ENTRY" "$ENTRY_CREATE" "$ENTRY_DELETE" "$AFTER" "${SSH_STATE_TEST_CUT:-none}" "${OPS[@]}")" <<'REMOTE'
set -euo pipefail
esp_dev="$1"; esp_wait="$2"; mode="$3"; entry="$4"; entry_create="$5"; entry_delete="$6"; after="$7"; ssh_cut="$8"; shift 8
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
    case "$kind:$b" in new:slmos/ssh/*) staged_secret+=("$a") ;; esac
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

fsck_failed=0   # 1: the exit is a failed fsck; nothing more is written
fsck_or_die() {
    fsck.vfat -n "$esp_dev" >/dev/null 2>&1 || {
        fsck_failed=1
        echo "fsck.vfat -n reports errors on $esp_dev $1" >&2
        fsck.vfat -n "$esp_dev" >&2 || true
        exit 1
    }
}

# Push everything written so far to the drive's media and forget the
# cached copies (#1187): fsync on the block device issues a FLUSH
# (blkdev_fsync); `nvme flush` asks the namespace directly; then the
# caches are dropped so the checks below read the drive.
#
# Every step is checked here by hand and the first that fails ends the
# function with status 1: `set -e` does not act inside a function called
# as `flush_esp || ...` or from an exit handler, where a failed sync or
# nvme flush used to be passed over and only the last command's status
# came back (#1400 review round 4, C4).
flush_esp() {
    local disk
    sync || { echo "flush: sync failed" >&2; return 1; }
    sync "$esp_dev" || { echo "flush: sync $esp_dev failed" >&2; return 1; }
    disk=$(lsblk -no PKNAME "$(readlink -f "$esp_dev")" 2>/dev/null | head -n1 || true)
    case "$disk" in
        nvme*) if command -v nvme >/dev/null 2>&1; then
                   nvme flush "/dev/$disk" >/dev/null \
                       || { echo "flush: nvme flush /dev/$disk failed" >&2; return 1; }
               else
                   echo "nvme-cli missing: relying on the block-device fsync flush" >&2
               fi ;;
    esac
    blockdev --flushbufs "$esp_dev" \
        || { echo "flush: blockdev --flushbufs $esp_dev failed" >&2; return 1; }
    echo 3 > "$drop" || { echo "flush: dropping the caches failed" >&2; return 1; }
}

# What is at <path> on the mounted ESP (a path relative to its root)?
# Sets $kind to absent, file, dir or other and returns 0; returns 1, with
# $kind empty, when that could not be found out.
#
# The rule for all of sshd's state (#1400 review round 4, C2): a name is
# absent only when a listing of its directory succeeded and does not
# hold it. A lookup that fails is a failure, never "not there": a test
# such as [ ! -e path ] is also true on an I/O error, and taking that for
# absence let --ssh-state-clear report success over files still there
# and let an install treat an earlier run's marker as its own. FAT names
# ignore case, so the name is compared without it.
ssh_kind() {
    local rel="$1" parent="" name listing line
    kind=""
    case "$rel" in */*) parent=${rel%/*}; name=${rel##*/} ;; *) name=$rel ;; esac
    if [ -n "$parent" ]; then
        ssh_kind "$parent" || return 1
        case "$kind" in
            absent) return 0 ;;             # nothing can be under it
            dir) kind="" ;;
            *) kind=""; return 1 ;;         # asked for a name under a non-directory
        esac
    fi
    listing=$(find "$mnt/${parent:+$parent/}" -mindepth 1 -maxdepth 1 -printf '%y/%f\n') \
        || return 1
    kind=absent
    while IFS= read -r line; do
        [ -n "$line" ] || continue
        if [ "${line#?/}" = "$name" ] || [ "${line,,}" = "${line%%/*}/${name,,}" ]; then
            case "${line%%/*}" in f) kind=file ;; d) kind=dir ;; *) kind=other ;; esac
            break
        fi
    done <<< "$listing"
    return 0
}

# The sha256 of a file of sshd's state, into $got: 64 hex digits, or
# "absent", or "not-a-file". Returns 1 when the lookup or the read
# failed (then $got is empty).
ssh_sha() {
    got=""
    ssh_kind "$1" || return 1
    case "$kind" in
        absent) got=absent ;;
        file) got=$(sha256sum "$mnt/$1" | cut -d' ' -f1) || { got=""; return 1; }
              [[ "$got" =~ ^[0-9a-f]{64}$ ]] || { got=""; return 1; } ;;
        *) got=not-a-file ;;
    esac
    return 0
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
fi
{   # ssh_note: for --check's listing and for the install (S0), which
    # prints the host key fingerprints with it. In a group only to keep
    # its place and indentation in this file.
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
              | LC_ALL=C grep -acvE '^[^:]{1,32}:\$scrypt\$N=(0|[1-9][0-9]{0,2}),r=(0|[1-9][0-9]{0,2}),p=(0|[1-9][0-9]{0,2})\$[A-Za-z0-9+/]{22}\$[A-Za-z0-9+/]{43}(:.*)?$' || true)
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
}
if [ "$mode" = check ]; then
    # What is under slmos/ssh comes from listings that succeeded
    # (ssh_kind's rule): a lookup that fails ends --check with an error,
    # and a tree that is not "slmos is a directory, slmos/ssh is a
    # directory" is reported as what it is, not as "none" (#1400 review
    # round 4, C11: a regular file named slmos/ssh matched no name in
    # the old `for f in slmos/ssh/*` and read as no state at all).
    ssh_seen=0; ssh_marker=0; ssh_left=""; ssh_malformed=""; ssh_names=""
    ssh_kind slmos || { echo "esp: the lookup of slmos on the ESP failed: whether a host key or user file is there is not known" >&2; exit 1; }
    case "$kind" in
        absent) ;;
        dir)
            ssh_kind slmos/ssh || { echo "esp: the lookup of slmos/ssh on the ESP failed: whether a host key or user file is there is not known" >&2; exit 1; }
            case "$kind" in
                absent) ;;
                dir) ssh_names=$(find "$mnt/slmos/ssh/" -mindepth 1 -maxdepth 1 -printf '%y/%f\n' | LC_ALL=C sort -t/ -k2) \
                         || { echo "esp: slmos/ssh on the ESP could not be listed: what is in it is not known" >&2; exit 1; } ;;
                *) ssh_malformed="slmos/ssh is there and is not a directory" ;;
            esac ;;
        *) ssh_malformed="slmos is there and is not a directory" ;;
    esac
    while IFS= read -r line; do
        [ -n "$line" ] || continue
        ssh_seen=1
        n=${line#?/}; f="$mnt/slmos/ssh/$n"; note=""
        # FAT names ignore case: the boot finds HOST_ED25519_KEY too.
        if [ "${line%%/*}" = f ]; then
            case "${n,,}" in
                installing)
                    ssh_marker=1
                    note="INSTALL MARKER: an install of the host key and user file did not finish; the boot reads neither file, refuses both and does not start sshd" ;;
                host_ed25519_key.new|passwd.new)
                    ssh_left="$ssh_left $n"
                    note="temporary file of an install that did not finish; the boot never reads it" ;;
                *) ssh_note "$f" "${n,,}" ;;
            esac
            size=$(wc -c < "$f"); sum16=$(sha256sum "$f" | cut -c1-16)
        else
            case "${n,,}" in installing) ssh_marker=1 ;; esac
            note="not a regular file: the boot will refuse it"; size=-; sum16=-
        fi
        printf 'esp:   slmos/ssh/%-18s %6s  %s  %s\n' "$n" "$size" "$sum16" "$note"
    done <<< "$ssh_names"
    if [ -n "$ssh_malformed" ]; then
        echo "esp:   slmos/ssh: MALFORMED: $ssh_malformed"
        echo "esp: WARNING SSH_STATE_BAD_ESP: $ssh_malformed, so the ESP has no place for sshd's host key and user file. --ssh-state and --ssh-state-clear stop on it (exit 10) and change nothing; what a boot does with it has not been tested. It was not made by this script: see docs/deploy/jetson-uefi-direct.md (exit code 10)"
    elif [ "$ssh_seen" != 1 ]; then
        echo "esp:   slmos/ssh: none (a NET_SSHD boot makes a host key for that boot only and has no users)"
    fi
    if [ -n "$ssh_malformed" ]; then :
    elif [ "$ssh_marker" = 1 ]; then
        echo "esp: WARNING PARTIAL_INSTALL: slmos/ssh/installing is there, so the host key and user file above may not belong together: the next boot refuses both and does not start sshd. Finish with --ssh-state <dir>, or remove everything with --ssh-state-clear"
    elif [ -n "$ssh_left" ]; then
        echo "esp: WARNING SSH_STATE_LEFTOVER:$ssh_left left by an install that stopped before it changed the files in use; the boot ignores it, and the next --ssh-state or --ssh-state-clear removes it"
    fi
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

# sshd's host key and user file (#1400): --ssh-state and --ssh-state-clear.
#
# The two files are a pair (a user file is made beside one host key), and
# the boot reads both, so they change as one install. Names, all in
# slmos/ssh on the ESP:
#   K      host_ed25519_key    } the two files the boot reads
#   P      passwd              }
#   K.new, P.new               temporaries; the boot never reads them
#   M      installing          the install marker (BOOT_SSH_INSTALL_MARKER,
#                              kernel/include/boot_ssh.h): while it is
#                              there the boot reads neither file, refuses
#                              both and does not start sshd
#
# The steps. After each: what is on the ESP if the run fails there, and
# what the next boot does with it. "Fails" is an error this script sees
# (its exit handler then runs); "killed" is a power cut or a lost board,
# where nothing more runs.
#
#   S0 preflight, read-only mount. slmos and slmos/ssh are directories or
#      absent; K, P, K.new, P.new, M are regular files or absent. Anything
#      else: SSH_STATE_BAD_ESP, exit 10, nothing changed.
#   S1 (--ssh-state) write each new file as <name>.new, flush, fsck, read
#      it back from a fresh read-only mount and compare with the hash of
#      the file the host checked.
#        fails:  the handler removes this run's .new files. On the ESP:
#                what was there before. Boot: as before. Exit 1.
#        killed, or the removal fails, or the failure is an fsck error
#                (then nothing is removed: no write to a FAT that fsck
#                does not pass, #1187): as before, plus perhaps a .new
#                file. Boot: as before (.new is never read). --check
#                reports the leftover; the next install removes it.
#                SSH_STATE_LEFTOVER, exit 1.
#   S2 create M, flush, fsck, see it on a fresh mount.
#        fails:  the handler removes M (first) and the .new files. On the
#                ESP: what was there before. Boot: as before. Exit 1; if
#                M cannot be removed, or the failure is an fsck error
#                (nothing is removed, M stays), PARTIAL_INSTALL, exit 9:
#                both refused at boot.
#        killed: as before, plus .new files, plus perhaps M. Boot: with M
#                both files are refused and sshd is not started; without
#                M, as before.
#   S3 the changes: mv -fT <name>.new <name> for each new file, rm for a
#      file the install removes, rm for a leftover .new; flush, fsck,
#      check every hash and absence from a fresh mount, M still there.
#        fails or killed: any mix of old and new K and P, and M. Nothing
#                is tidied. Boot: both refused, sshd not started.
#                PARTIAL_INSTALL, exit 9, with the five names listed.
#   S4 commit: rm M (--ssh-state-clear: rmdir slmos/ssh too), flush, fsck,
#      check from a fresh mount.
#        fails or killed: the new K and P, and perhaps M. Boot: with M
#                both refused; without M the new pair is read.
#                PARTIAL_INSTALL, exit 9, with the five names listed.
#   done: the new K and P (or neither), no .new, no M. Exit 0.
#
# At no step can a boot read one old and one new file: the pair is mixed
# only between the first change of S3 and the end of S3, and M is on the
# drive (flushed and seen on a fresh mount) before S3 starts and is
# removed only after S3's result has been checked.
#
# A run that finds M already there (an earlier install that did not
# finish) is the way out of that state: it goes through the same steps,
# does not count M as its own, and so leaves M in place if it fails
# before S4. --ssh-state-clear goes through S0, S2, S3 and S4 with
# nothing to write.
ssh_d=slmos/ssh
ssh_mark=$ssh_d/installing
ssh_five=(host_ed25519_key passwd host_ed25519_key.new passwd.new installing)
ssh_phase=none      # none, temp (S1), marker (S2), change (S3), commit (S4), cut, done
ssh_tmp=()          # the .new files this run wrote (ESP paths)
ssh_mark_made=0     # 1 once this run started to create M
ssh_bad_said=0      # 1 once S0 has printed its SSH_STATE_BAD_ESP line
ssh_dirs_made=()    # directories this run made, innermost first

ssh_state_list() {  # the five names, from the mount at $mnt
    local n
    for n in "${ssh_five[@]}"; do
        if ! ssh_sha "$ssh_d/$n"; then printf '  %s/%-21s not known (the lookup or the read failed)\n' "$ssh_d" "$n"
        elif [ "$got" = absent ]; then printf '  %s/%-21s absent\n' "$ssh_d" "$n"
        elif [ "$got" = not-a-file ]; then printf '  %s/%-21s not a regular file\n' "$ssh_d" "$n"
        else printf '  %s/%-21s sha256=%s\n' "$ssh_d" "$n" "${got:0:16}"; fi
    done
}

# A lookup that failed inside the install: an error of the step it is in
# (the exit handler gives the step's exit code), never "absent".
ssh_lookup_die() {
    echo "the lookup of $1 on the ESP failed (step $2): whether it is there is not known, and it is not taken for absent" >&2
    exit 1
}

# S1 and S2 failed before any file in use changed: take this run's marker
# (first, so a cut here leaves only temporaries the boot never reads) and
# its temporaries off again, and see from a fresh mount that they went.
#
# Returns 0: removed and seen gone. 1: something could not be removed, or
# could not be seen gone. 2: the removals were made but a flush of the
# drive failed (sync, umount, nvme flush, blockdev), so they may not be
# on the drive and nothing read afterwards shows what the drive holds:
# the caller must not say that the old state is back (#1400 review round
# 4, C4).
ssh_state_tidy() {
    local p left=0
    mount "$esp_dev" "$mnt" || return 1
    if [ "$ssh_mark_made" = 1 ]; then rm -f "$mnt/$ssh_mark" || left=1; fi
    for p in "${ssh_tmp[@]+"${ssh_tmp[@]}"}"; do rm -f "$mnt/$p" || left=1; done
    for p in "${ssh_dirs_made[@]+"${ssh_dirs_made[@]}"}"; do rmdir "$mnt/$p" 2>/dev/null || true; done
    sync || { umount "$mnt" 2>/dev/null; return 2; }
    umount "$mnt" || return 2
    flush_esp || return 2
    fsck.vfat -n "$esp_dev" >/dev/null 2>&1 || return 1
    mount -o ro "$esp_dev" "$mnt" || return 1
    if [ "$ssh_mark_made" = 1 ]; then
        if ! ssh_kind "$ssh_mark" || [ "$kind" != absent ]; then left=1; fi
    fi
    for p in "${ssh_tmp[@]+"${ssh_tmp[@]}"}"; do
        if ! ssh_kind "$p" || [ "$kind" != absent ]; then left=1; fi
    done
    umount "$mnt" || return 1
    return "$left"
}

# Every exit of an install comes through here (HUP, PIPE and TERM become
# an exit above). The work comes first and the words last, and the
# signals are ignored from here on: when the connection is gone, the
# first line printed would otherwise end the handler (SIGPIPE) with the
# staged copies still in RAM and the ESP perhaps still mounted (#1400
# review round 4, W1).
ssh_state_exit() {
    local rc=$? mark=unknown step="$ssh_phase" tidied=no listing=""
    set +e
    trap - EXIT
    trap '' PIPE HUP TERM
    umount "$mnt" 2>/dev/null
    unstage
    # A failed fsck ends every write (#1187): nothing is removed from a
    # FAT that is not clean, so the temporaries and the marker stay as
    # they are and are reported (review round 4, W2).
    case "$ssh_phase" in
        temp|marker)
            if [ "$fsck_failed" = 1 ]; then tidied=fsck
            else
                ssh_state_tidy
                case $? in 0) tidied=yes ;; 2) tidied=unflushed ;; *) tidied=failed ;; esac
                umount "$mnt" 2>/dev/null
            fi ;;
    esac
    case "$ssh_phase" in none|preflight|done) ;; *)
        if mount -o ro "$esp_dev" "$mnt" 2>/dev/null; then
            listing=$(ssh_state_list)
            # The marker is absent only when a listing says so.
            if ssh_kind "$ssh_mark"; then
                if [ "$kind" = absent ]; then mark=absent; else mark=present; fi
            fi
        fi
        umount "$mnt" 2>/dev/null ;;
    esac
    rmdir "$mnt" 2>/dev/null
    # Only words from here on. The exit code is the step's, whatever
    # status the command that failed returned (mount's 32, a signal's
    # 141): S0 10, S1 and S2 1, later 9 (#1400 review round 4, C6).
    case "$ssh_phase" in none|done) exit "$rc" ;; esac
    if [ "$ssh_phase" = preflight ]; then
        if [ "$ssh_bad_said" != 1 ]; then
            echo "SSH_STATE_BAD_ESP: the check of the ESP before the install could not be completed (step S0: a mount, a lookup or a read failed, status $rc). Nothing on the ESP was changed" >&2 2>/dev/null
        fi
        exit 10
    fi
    {
        if [ -n "$listing" ]; then
            echo "ssh-state: on the ESP now (fresh read-only mount):"
            printf '%s\n' "$listing"
        else
            echo "ssh-state: the ESP could not be mounted to list what is on it; run --check"
        fi
        # A flush that failed while this run's own marker was being taken
        # off again: the marker may still be on the drive, whatever the
        # listing above shows.
        if [ "$tidied" = unflushed ] && [ "$ssh_mark_made" = 1 ]; then mark=unflushed; fi
        case "$ssh_phase:$tidied:$mark" in
            cut:*)
                echo "ssh-state: (test cut: nothing was tidied; marker $mark)"
                rc=11 ;;
            temp:yes:absent|marker:yes:absent)
                echo "ssh-state: the install stopped before any file in use was changed; the temporary files this run wrote (and its install marker, if it had made one) were removed and seen gone on a fresh mount. The next boot does what it would have done before this run"
                rc=1 ;;
            temp:fsck:absent|marker:fsck:absent)
                echo "SSH_STATE_LEFTOVER: the install stopped on an fsck error before any file in use was changed. Nothing was removed from a FAT that fsck does not pass: the temporary files this run wrote are still there (listed above). The boot never reads a .new file. Do not repair the ESP; report the fsck output (#1187)"
                rc=1 ;;
            temp:failed:absent|marker:failed:absent)
                echo "SSH_STATE_LEFTOVER: the install stopped before any file in use was changed, but a temporary file could not be removed, or the check after removing it failed (listed above). The boot never reads a .new file: the next boot does what it would have done before this run. The next --ssh-state or --ssh-state-clear removes it"
                rc=1 ;;
            temp:unflushed:absent|marker:unflushed:absent)
                echo "SSH_STATE_LEFTOVER: the install stopped before any file in use was changed and before this run had made an install marker. The temporary files it wrote were removed, but a flush of the drive failed (sync, umount, nvme flush or blockdev --flushbufs; the line above says which), so the removal may not be on the drive and the listing above may not be what the drive holds. This run does not say that the ESP is as it was before. The boot never reads a .new file. Run --check after the next power cycle; the next --ssh-state or --ssh-state-clear removes a leftover"
                rc=1 ;;
            *:unflushed:unflushed)
                echo "PARTIAL_INSTALL: the install stopped before any file in use was changed. Its install marker $ssh_mark and temporary files were removed, but a flush of the drive failed (sync, umount, nvme flush or blockdev --flushbufs; the line above says which), so the removal may not be on the drive: the marker may still be there, whatever the listing above shows, and this run does not say that the ESP is as it was before. If the marker is there, the next boot reads neither file, refuses both and does not start sshd. Run --check after the next power cycle; finish with --ssh-state <dir>, or remove everything with --ssh-state-clear"
                rc=9 ;;
            *:unknown)
                echo "PARTIAL_INSTALL: the install of sshd's host key and user file did not finish (stopped in step ${step}), and what is on the ESP now is not known. If the install marker $ssh_mark is there, the next boot reads neither file, refuses both and does not start sshd. Run --check"
                rc=9 ;;
            commit:*:absent)
                echo "PARTIAL_INSTALL: the install marker is not in the listing above, but the last step failed (step commit: removing the marker, the flush of the drive after it, or the check on a fresh mount). If it was the flush, the removal may not be on the drive and the marker may be back after a power cycle; the boot then refuses both files. Run --check after the next power cycle; if it shows the pair asked for and no marker, the install is complete"
                rc=9 ;;
            *)
                # Also a run that tidied its own files and found an
                # earlier install's marker, which it did not make and so
                # did not remove.
                echo "PARTIAL_INSTALL: the install of sshd's host key and user file did not finish (stopped in step ${step}). The install marker $ssh_mark is ${mark} on the ESP: while it is there the next boot reads neither file, refuses both and does not start sshd. Finish with --ssh-state <dir>, or remove everything with --ssh-state-clear"
                rc=9 ;;
        esac
    } >&2 2>/dev/null
    exit "$rc"
}

# SSH_STATE_TEST_CUT: stop the way a power cut would, with the drive
# flushed so the board is left clean. Nothing is tidied.
ssh_cut_here() {
    [ "$ssh_cut" = "$1" ] || return 0
    sync
    umount "$mnt" 2>/dev/null || true
    flush_esp
    echo "SSH_STATE_TEST_CUT=$1: stopping here as a power cut would (testing only); nothing is tidied" >&2
    ssh_phase=cut
    exit 11
}

ssh_state_install() {
    local op a b c n p i bad="" first=1 had_dir=0
    local top_kind=absent dir_kind=absent key_now=none key_new=""
    local key_now_sum=absent key_new_sum=untouched
    # ($kind, $got and $note are set by ssh_kind, ssh_sha and ssh_note.)
    local -a news=() news_src=() news_sum=() rms=()
    local -A old=()
    for op in "$@"; do
        IFS=: read -r kind a b c <<< "$op"
        case "$kind" in
            new) news+=("$b"); news_src+=("$a"); news_sum+=("$c") ;;
            rm) rms+=("$a") ;;
        esac
    done
    trap ssh_state_exit EXIT

    # S0: preflight. Nothing is changed while anything is in the way, or
    # while what is there could not be found out: every answer below
    # comes from ssh_kind, and a lookup that fails ends the run here
    # (exit 10) with nothing changed.
    ssh_phase=preflight
    mount -o ro "$esp_dev" "$mnt"
    ssh_kind slmos || ssh_lookup_die slmos S0
    top_kind=$kind
    case "$top_kind" in
        absent) ;;
        dir) ssh_kind "$ssh_d" || ssh_lookup_die "$ssh_d" S0
             dir_kind=$kind
             case "$dir_kind" in absent|dir) ;; *) bad="$bad $ssh_d (not a directory)" ;; esac ;;
        *) bad="$bad slmos (not a directory)" ;;
    esac
    if [ "$dir_kind" = dir ]; then
        had_dir=1
        for n in "${ssh_five[@]}"; do
            ssh_kind "$ssh_d/$n" || ssh_lookup_die "$ssh_d/$n" S0
            case "$kind" in absent|file) ;; *) bad="$bad $ssh_d/$n (not a regular file)" ;; esac
        done
    fi
    if [ -z "$bad" ]; then
        for p in "${news[@]+"${news[@]}"}" "${rms[@]+"${rms[@]}"}"; do
            ssh_sha "$p" || ssh_lookup_die "$p" S0
            old[$p]=$got
        done
        # The host key on the board now and the one this run brings, by
        # fingerprint, before anything changes (review round 4, S4).
        # Nothing ties a state directory to a board: the fingerprints are
        # how the operator sees that the directory given is this board's.
        ssh_sha "$ssh_d/host_ed25519_key" || ssh_lookup_die "$ssh_d/host_ed25519_key" S0
        # Whether the key changes is decided from the two files' sha256,
        # never from the two texts printed: without openssl, or for two
        # files refused for the same reason, the texts are the same for
        # different keys.
        key_now_sum=$got
        if [ "$got" = absent ]; then key_now="none"
        else note=""; ssh_note "$mnt/$ssh_d/host_ed25519_key" host_ed25519_key; key_now="$note (file sha256 ${got:0:16})"; fi
        key_new="unchanged (this run does not touch it)"; key_new_sum=untouched
        for ((i = 0; i < ${#news[@]}; i++)); do
            if [ "${news[i]}" = "$ssh_d/host_ed25519_key" ]; then
                note=""; ssh_note "${news_src[i]}" host_ed25519_key
                key_new="$note (file sha256 ${news_sum[i]:0:16})"; key_new_sum=${news_sum[i]}
            fi
        done
        for p in "${rms[@]+"${rms[@]}"}"; do
            [ "$p" != "$ssh_d/host_ed25519_key" ] || key_new_sum=removed
            [ "$p" != "$ssh_d/host_ed25519_key" ] || key_new="none (this run removes the host key: the board then makes one for each boot)"
        done
    fi
    umount "$mnt"
    if [ -n "$bad" ]; then
        ssh_bad_said=1
        echo "SSH_STATE_BAD_ESP: in the way on the ESP:$bad. The install needs slmos and $ssh_d to be directories (or absent) and its five names in $ssh_d to be regular files (or absent). Nothing on the ESP was changed" >&2
        exit 10
    fi
    if [ "${#news[@]}" -eq 0 ] && [ "$had_dir" = 0 ]; then
        # From listings that succeeded: slmos, or slmos/ssh in it, is not
        # among the names its directory holds.
        echo "esp: $ssh_d absent: no host key, user file, temporary file or install marker to remove"
        ssh_phase=done
        return 0
    fi
    echo "esp: host key on the board now:  $key_now"
    echo "esp: host key after this run:    $key_new"
    case "$key_new_sum" in
        untouched) ;;
        "$key_now_sum") echo "esp: the host key stays the same" ;;
        *) [ "$key_now_sum" = absent ] || echo "esp: NOTE: the host key CHANGES. Nothing ties a state directory to a board: if the directory given was made for another board, this board gets that board's key and users; put this board's own directory back with --ssh-state. SSH clients that know the old key will refuse the new one" ;;
    esac

    # S1: the temporaries.
    ssh_phase=temp
    if [ "${#news[@]}" -gt 0 ]; then
        mount "$esp_dev" "$mnt"
        if [ "$top_kind" = absent ]; then ssh_dirs_made=(slmos); mkdir "$mnt/slmos"; fi
        if [ "$dir_kind" = absent ]; then ssh_dirs_made=("$ssh_d" "${ssh_dirs_made[@]+"${ssh_dirs_made[@]}"}"); mkdir "$mnt/$ssh_d"; fi
        for ((i = 0; i < ${#news[@]}; i++)); do
            ssh_tmp+=("${news[i]}.new")
            rm -f "$mnt/${news[i]}.new"
            cp "${news_src[i]}" "$mnt/${news[i]}.new"
        done
        sync
        umount "$mnt"
        flush_esp
        fsck_or_die "AFTER the temporary files were written (step S1; the files in use were not changed)"
        mount -o ro "$esp_dev" "$mnt"
        for ((i = 0; i < ${#news[@]}; i++)); do
            ssh_sha "${news[i]}.new" || ssh_lookup_die "${news[i]}.new" "$ssh_phase"
            [ "$got" = "${news_sum[i]}" ] || bad="$bad ${news[i]}.new (${got:0:16}, expected ${news_sum[i]:0:16})"
        done
        umount "$mnt"
        if [ -n "$bad" ]; then
            echo "checksum mismatch on ESP for the temporary file(s)$bad (fresh mount, step S1). The files in use were not changed" >&2
            exit 1
        fi
        echo "esp: ${news[*]/%/.new} written and read back (fresh mount, caches dropped)"
    fi
    ssh_cut_here temp

    # S2: the marker, on the drive before the first change.
    ssh_phase=marker
    mount "$esp_dev" "$mnt"
    # This run owns the marker only if a listing showed that there was
    # none: a lookup that fails must not make an earlier install's marker
    # this run's own, which a failure in this step would then remove
    # (review round 4, C2).
    ssh_kind "$ssh_mark" || ssh_lookup_die "$ssh_mark" S2
    case "$kind" in
        absent)
            ssh_mark_made=1
            printf 'jetson-uefi-deploy.sh: an install of the host key and user file is in progress or did not finish\n' > "$mnt/$ssh_mark" ;;
        file)
            echo "esp: $ssh_mark was already there (an earlier install did not finish); finishing with this one" ;;
        *)
            echo "$ssh_mark on the ESP is not a regular file (step S2). The files in use were not changed" >&2
            exit 1 ;;
    esac
    sync
    umount "$mnt"
    flush_esp
    fsck_or_die "AFTER the install marker was written (step S2; the files in use were not changed)"
    mount -o ro "$esp_dev" "$mnt"
    ssh_kind "$ssh_mark" || ssh_lookup_die "$ssh_mark" S2
    [ "$kind" = file ] || bad=" $ssh_mark ($kind)"
    for ((i = 0; i < ${#news[@]}; i++)); do
        ssh_sha "${news[i]}.new" || ssh_lookup_die "${news[i]}.new" "$ssh_phase"
        [ "$got" = "${news_sum[i]}" ] || bad="$bad ${news[i]}.new (${got:0:16}, expected ${news_sum[i]:0:16})"
    done
    umount "$mnt"
    if [ -n "$bad" ]; then
        echo "the ESP does not hold what step S2 needs before the files in use may change:$bad (fresh mount). The files in use were not changed" >&2
        exit 1
    fi
    echo "esp: $ssh_mark on the drive (fresh mount, caches dropped); changing the files"
    ssh_cut_here marker

    # S3: the changes. From here nothing is tidied on a failure.
    ssh_phase=change
    mount "$esp_dev" "$mnt"
    for ((i = 0; i < ${#news[@]}; i++)); do
        # -T: never into a directory of that name (S0 saw there is none).
        mv -fT "$mnt/${news[i]}.new" "$mnt/${news[i]}"
        if [ "$first" = 1 ]; then first=0; ssh_cut_here change1; fi
    done
    for p in "${rms[@]+"${rms[@]}"}"; do
        rm -f "$mnt/$p"
        if [ "$first" = 1 ]; then first=0; ssh_cut_here change1; fi
    done
    for n in host_ed25519_key.new passwd.new; do
        rm -f "$mnt/$ssh_d/$n"   # a leftover of an earlier run
    done
    ssh_cut_here changes
    sync
    umount "$mnt"
    flush_esp
    fsck_or_die "AFTER the files were changed (step S3)"
    mount -o ro "$esp_dev" "$mnt"
    for ((i = 0; i < ${#news[@]}; i++)); do
        ssh_sha "${news[i]}" || ssh_lookup_die "${news[i]}" "$ssh_phase"
        [ "$got" = "${news_sum[i]}" ] || bad="$bad ${news[i]} (${got:0:16}, expected ${news_sum[i]:0:16})"
    done
    for p in "${rms[@]+"${rms[@]}"}" "$ssh_d/host_ed25519_key.new" "$ssh_d/passwd.new"; do
        ssh_kind "$p" || ssh_lookup_die "$p" "$ssh_phase"
        [ "$kind" = absent ] || bad="$bad $p (still there)"
    done
    ssh_kind "$ssh_mark" || ssh_lookup_die "$ssh_mark" S3
    [ "$kind" = file ] || bad="$bad $ssh_mark (gone before the commit)"
    umount "$mnt"
    if [ -n "$bad" ]; then
        echo "the ESP does not hold what step S3 wrote:$bad (fresh mount)" >&2
        exit 1
    fi

    # S4: commit.
    ssh_phase=commit
    mount "$esp_dev" "$mnt"
    rm -f "$mnt/$ssh_mark"
    if [ "${#news[@]}" -eq 0 ]; then
        rmdir "$mnt/$ssh_d" 2>/dev/null || echo "esp: $ssh_d kept: it holds other files"
    fi
    sync
    umount "$mnt"
    flush_esp
    fsck_or_die "AFTER the install marker was removed (step S4)"
    mount -o ro "$esp_dev" "$mnt"
    ssh_kind "$ssh_mark" || ssh_lookup_die "$ssh_mark" S4
    [ "$kind" = absent ] || bad=" $ssh_mark (still there)"
    for ((i = 0; i < ${#news[@]}; i++)); do
        ssh_sha "${news[i]}" || ssh_lookup_die "${news[i]}" "$ssh_phase"
        [ "$got" = "${news_sum[i]}" ] || bad="$bad ${news[i]} (${got:0:16}, expected ${news_sum[i]:0:16})"
    done
    for p in "${rms[@]+"${rms[@]}"}" "$ssh_d/host_ed25519_key.new" "$ssh_d/passwd.new"; do
        ssh_kind "$p" || ssh_lookup_die "$p" "$ssh_phase"
        [ "$kind" = absent ] || bad="$bad $p (still there)"
    done
    umount "$mnt"
    if [ -n "$bad" ]; then
        echo "the ESP does not hold what step S4 left:$bad (fresh mount)" >&2
        exit 1
    fi
    # The install is complete and checked: a failure to print the lines
    # below (a lost connection) is not a failed install.
    ssh_phase=done
    for ((i = 0; i < ${#news[@]}; i++)); do
        p=${news[i]}
        echo "esp: $p sha256=${news_sum[i]:0:16} (fresh mount, caches dropped)"
        if [ "${old[$p]}" = absent ]; then echo "esp: $p is new (there was none)"
        elif [ "${old[$p]}" = "${news_sum[i]}" ]; then echo "esp: $p renamed over a file with the same contents (${old[$p]:0:16})"
        else echo "esp: $p renamed over the file in use: was ${old[$p]:0:16}, now ${news_sum[i]:0:16}"; fi
    done
    for p in "${rms[@]+"${rms[@]}"}"; do
        if [ "${old[$p]}" = absent ]; then echo "esp: $p absent (fresh mount, caches dropped; there was none)"
        else echo "esp: $p absent (fresh mount, caches dropped; removed, was ${old[$p]:0:16})"; fi
    done
    echo "esp: no temporary file and no install marker in $ssh_d (fresh mount, caches dropped)"
}

if [ "$mode" = ssh-state ] || [ "$mode" = ssh-state-clear ]; then
    ssh_state_install "$@"
    echo "esp: fsck clean before and after; drive cache flushed"
    echo "done: no BootNext, no reboot; safe to power-cycle"
    exit 0
fi

declare -A expect
order=()
want_path() { [ -n "${expect[$1]+x}" ] || order+=("$1"); expect[$1]=$2; }
mount "$esp_dev" "$mnt"
for op in "$@"; do
    IFS=: read -r kind a b c <<< "$op"
    case "$kind" in
        cp) mkdir -p "$mnt/$(dirname "$b")"; cp "$a" "$mnt/$b"; want_path "$b" "$c" ;;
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
