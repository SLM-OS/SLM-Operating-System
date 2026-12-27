#!/usr/bin/env bash
#
# test-qemu-uefi-ssh.sh - sshd's host key and user file from the boot
# partition (#1400), under QEMU's real AArch64 UEFI firmware.
#
# Each case boots a NET_SSHD=ON NET_SSHD_AUTOSTART=ON QEMU_VIRT PE image
# with a different \slmos\ssh on the ESP. The files are made by
# scripts/slmos-ssh-state.py, the tool a Jetson's files are made with, and
# an OpenSSH client on the host talks to the guest's sshd through a
# forwarded port.
#
#   good-1     key + two users, image relocated as on a Jetson: the stub's
#              and sshd's boot lines; ssh-keyscan sees the file's
#              fingerprint; a password login works, a wrong password does
#              not; nothing under /mnt/files or /boot, from the console or
#              from the SSH session
#   fallback   the same files with the stub's copy vetoed, so boot.S copies
#              the image with the caches off: the files are used, and the
#              loaded image's copy of them reads back as zero
#   good-2     the same ESP booted in place: the same fingerprint again;
#              then `deluser` and `sshd regenerate-host-key` on the console
#              each say "until the next reboot", the removed user can no
#              longer log in and the fingerprint has changed
#   missing-1  no \slmos\ssh: said by the stub and by sshd, a key for this
#   missing-2  boot only; the two boots have different fingerprints and
#              each boot log says the fingerprint changes at every boot.
#              missing-2 has a second disk whose \slmos\ssh holds the good
#              key and users: the image was not loaded from it, so they
#              are not read (no stored key, nobody can log in)
#   damaged    one byte of the key changed, the user file cut short: both
#              refused with the file's name and the reason; no listener, no
#              new key until `sshd regenerate-host-key` is typed
#   oversized  both files larger than their bounds: refused by the stub
#   bad-users  a good key, a user file with one byte changed: sshd runs
#              with the file's key, nobody can log in
#   partial    both files good and the install marker \slmos\ssh\installing
#              beside them: neither is read, both refused, no listener
#
# A read error from the firmware, a boot volume that will not open, short
# reads and the rest that only a fake firmware can do on demand are in
# kernel/tests/test_boot_ssh.c.
#
# A login that must fail is checked by what the client saw, not by what is
# missing: the server's "Permission denied" answer to a password that was
# sent, with no session. A login that must work shows ssh's "Authenticated
# ... using "password"" line and the shell's banner. Every login leaves
# its ssh exit status in <file>.rc. A timeout, a refused connection or a
# file that was never written fails the case.
#
# Usage: scripts/test-qemu-uefi-ssh.sh <slmos.bin> [timeout-seconds] [parent-dir]
# Needs sshpass, ssh, ssh-keyscan, ssh-keygen and what
# scripts/qemu-uefi-boot.sh needs.
#
# The run works in a new directory it makes itself under <parent-dir>
# (default build/qemu-uefi-ssh), named "run it's.XXXXXX": the space and
# the apostrophe are there on purpose, so every run passes such a path
# through this script, its hook and scripts/qemu-uefi-boot.sh's file lists
# (#1400 review C7). Nothing else is ever
# deleted: a directory left by an earlier run stays. On PASS the run's own
# directory is removed, unless KEEP_WORK=1; on a failure it is kept and
# its path printed.

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMG="${1:?usage: $0 <slmos.bin> [timeout-seconds] [parent-dir]}"
TIMEOUT="${2:-600}"
PARENT="${3:-$ROOT/build/qemu-uefi-ssh}"
BOOT="$ROOT/scripts/qemu-uefi-boot.sh"
STATE="$ROOT/scripts/slmos-ssh-state.py"
for tool in sshpass ssh ssh-keyscan ssh-keygen; do
    command -v "$tool" >/dev/null || { echo "test-qemu-uefi-ssh: $tool not found" >&2; exit 2; }
done

mkdir -p "$PARENT"
WORK=$(mktemp -d "$PARENT/run it's.XXXXXX")
passed=0
finish() {
    if [ "$passed" = 1 ] && [ "${KEEP_WORK:-}" != 1 ]; then rm -rf "$WORK"
    else echo "test-qemu-uefi-ssh: work directory kept: $WORK" >&2; fi
}
trap finish EXIT
# One bit of the byte that is there is flipped: writing a fixed byte would
# leave a file that already holds it unchanged (review C10).
flipbit() {  # <file> <offset>
    python3 -I -c '
import sys
b = bytearray(open(sys.argv[1], "rb").read()); b[int(sys.argv[2])] ^= 1
open(sys.argv[1], "wb").write(bytes(b))' "$1" "$2"
}
# Test credentials, used nowhere else. The low scrypt cost keeps a login
# under TCG short; the kernel verifies with the cost stored in each line.
PW="qemu-uefi-pw"
printf '%s\n' "$PW" > "$WORK/pw"
S="$WORK/state"
python3 -I "$STATE" keygen "$S" > "$WORK/keygen.out"
FP=$(sed -n 's/^fingerprint //p' "$WORK/keygen.out")
SLMOS_SSH_STATE_TEST_LOG2N=4 python3 -I "$STATE" adduser "$S" tester --password-file "$WORK/pw" > /dev/null
SLMOS_SSH_STATE_TEST_LOG2N=4 python3 -I "$STATE" adduser "$S" second --password-file "$WORK/pw" > /dev/null
HASH=$(tail -c +49 "$S/passwd" | sed -n 1p | cut -d'$' -f5 | cut -d: -f1)
SEED_HEX=$(tail -c 64 "$S/host_ed25519_key" | head -c 32 | od -An -tx1 | tr -d ' \n')

fail() { echo "test-qemu-uefi-ssh: $*" >&2; exit 1; }
require() {  # require <case> <regex> [file]
    local f="$WORK/$1/${3:-console.log}"
    grep -a -q -E "$2" "$f" || { tail -c 3000 "$f" >&2; fail "$1: '$2' not in $f"; }
}
refuse() {  # refuse <case> <regex> [file]: the file is there and lacks it
    local f="$WORK/$1/${3:-console.log}"
    [ -s "$f" ] || fail "$1: $f is missing or empty, so it proves nothing"
    ! grep -a -q -E "$2" "$f" || fail "$1: '$2' must not appear in $f"
}
BANNER="SLM-OS Debug Shell \(ssh\)"
# accepted <case> <file>: the password was accepted and a session ran.
accepted() {
    local f="$WORK/$1/$2"
    [ -s "$f" ] && [ -s "$f.rc" ] || fail "$1: no login record in $f"
    grep -a -q -E 'Authenticated to 127\.0\.0\.1 .*using "password"' "$f" \
        || { tail -c 2000 "$f" >&2; fail "$1: $2: ssh did not report a password authentication"; }
    grep -a -q -E "$BANNER" "$f" || { tail -c 2000 "$f" >&2; fail "$1: $2: no shell banner after the login"; }
}
# rejected <case> <file>: the server answered a password with a refusal.
# Not a timeout (124), not a refused or reset connection (no such answer).
rejected() {
    local f="$WORK/$1/$2" rc
    [ -s "$f" ] && [ -s "$f.rc" ] || fail "$1: no login record in $f"
    rc=$(cat "$f.rc")
    grep -a -q -E 'Permission denied \([a-z,-]*password[a-z,-]*\)' "$f" \
        || { tail -c 2000 "$f" >&2; fail "$1: $2: the server did not refuse a password (ssh exit $rc)"; }
    [ "$rc" = 255 ] || [ "$rc" = 5 ] || fail "$1: $2: ssh exit $rc, expected 255 (or sshpass's 5) for a refused password"
    ! grep -a -q -E 'Authenticated to|'"$BANNER" "$f" || fail "$1: $2: a refused login reached a session"
}
# The checks above, checked (review C12), before any boot: what a refused
# connection, a timeout, an empty record or a record without an exit
# status looks like must count neither as a rejected nor as an accepted
# login, and an empty file must not prove that a line is absent.
selfcheck() {
    local d="$WORK/selfcheck" f
    mkdir -p "$d"
    printf 'ssh: connect to host 127.0.0.1 port 1: Connection refused\n' > "$d/refused.out"; echo 255 > "$d/refused.out.rc"
    printf 'Connection timed out during banner exchange\n' > "$d/timeout.out"; echo 124 > "$d/timeout.out.rc"
    : > "$d/empty.out"; echo 255 > "$d/empty.out.rc"
    printf 'tester@127.0.0.1: Permission denied (password).\n' > "$d/denied.out"; echo 255 > "$d/denied.out.rc"
    printf 'tester@127.0.0.1: Permission denied (password).\n' > "$d/norc.out"
    printf 'tester@127.0.0.1: Permission denied (password).\n' > "$d/denied-timeout.out"; echo 124 > "$d/denied-timeout.out.rc"
    printf 'Authenticated to 127.0.0.1 ([127.0.0.1]:1) using "password".\nSLM-OS Debug Shell (ssh)\n' > "$d/ok.out"; echo 0 > "$d/ok.out.rc"
    printf 'Authenticated to 127.0.0.1 ([127.0.0.1]:1) using "password".\n' > "$d/nobanner.out"; echo 0 > "$d/nobanner.out.rc"
    for f in refused timeout empty norc denied-timeout ok; do
        if ( rejected selfcheck "$f.out" ) 2>/dev/null; then fail "selfcheck: '$f' counted as a rejected login"; fi
    done
    for f in refused timeout empty denied norc nobanner; do
        if ( accepted selfcheck "$f.out" ) 2>/dev/null; then fail "selfcheck: '$f' counted as an accepted login"; fi
    done
    ( rejected selfcheck denied.out ) || fail "selfcheck: a refused password did not count as rejected"
    ( accepted selfcheck ok.out ) || fail "selfcheck: a password login did not count as accepted"
    printf 'a line\n' > "$d/has.log"; : > "$d/none.log"
    if ( refuse selfcheck 'other' none.log ) 2>/dev/null; then fail "selfcheck: an empty file proved that a line is absent"; fi
    if ( refuse selfcheck 'other' missing.log ) 2>/dev/null; then fail "selfcheck: a missing file proved that a line is absent"; fi
    ( refuse selfcheck 'other' has.log ) || fail "selfcheck: refuse failed on a file without the line"
    if ( refuse selfcheck 'a line' has.log ) 2>/dev/null; then fail "selfcheck: refuse passed a file that has the line"; fi
}
selfcheck
free_port() {
    python3 -I -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])'
}

# The host side of a case: runs while QEMU is up, writes into the case's
# directory. ssh-keyscan's fingerprint goes to keyscan.fp; login <user>
# <password> <file> types commands into an SSH session.
cat > "$WORK/client.sh" <<'EOF'
#!/usr/bin/env bash
# LogLevel=VERBOSE: ssh then prints "Authenticated to ... using "password"".
OPTS=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=VERBOSE
      -o ConnectTimeout=120 -o PreferredAuthentications=password -o PubkeyAuthentication=no
      -o NumberOfPasswordPrompts=1 -p "$SSH_PORT")
keyscan() {
    timeout 180 ssh-keyscan -T 120 -p "$SSH_PORT" -t ed25519 127.0.0.1 2>/dev/null \
        | ssh-keygen -lf - 2>/dev/null | cut -d' ' -f2 > "$CASE_DIR/keyscan.fp"
}
login() {  # login <user> <password> <output file>
    printf 'ls /mnt/files/etc\rls /boot\rcat /mnt/files/etc/passwd\rcat /mnt/files/etc/ssh/host_ed25519_key\r' \
        | timeout 240 sshpass -p "$2" ssh -tt "${OPTS[@]}" "$1@127.0.0.1" > "$CASE_DIR/$3" 2>&1
    echo "${PIPESTATUS[1]}" > "$CASE_DIR/$3.rc"     # ssh's status (through sshpass), not printf's
    true
}
EOF

run_case() {  # run_case <case> <client commands> [ENV=value ...]
    local name="$1" client="$2"; shift 2
    local port; port=$(free_port)
    mkdir -p "$WORK/$name"
    # %q: the path is quoted for the shell that reads the hook, whatever it holds.
    { echo '#!/usr/bin/env bash'; printf '. %q\n' "$WORK/client.sh"; echo "$client"; echo exit 0; } > "$WORK/$name/hook.sh"
    chmod +x "$WORK/$name/hook.sh"
    env OUT_DIR="$WORK/$name" CASE_DIR="$WORK/$name" SSH_PORT="$port" QEMU_RNG=on QEMU_SSH_FWD="$port" \
        HOST_HOOK="$WORK/$name/hook.sh" "$@" bash "$BOOT" "$IMG" "$TIMEOUT" "slmos>"
    # No case may put key or hash material on the console or in a session.
    for f in "$WORK/$name"/console.log "$WORK/$name"/*.out; do
        [ -e "$f" ] || continue
        ! grep -a -q -F -e "$HASH" -e "$SEED_HEX" -e '$scrypt$' "$f" || fail "$name: key or hash material in $f"
    done
}
# SSH_FILES is one path per line (scripts/qemu-uefi-boot.sh).
pair() { printf '%s\n%s' "$1/host_ed25519_key" "$1/passwd"; }
GOOD=$(pair "$S")

# --- good-1: delivered and used, relocated the way Jetson's firmware forces.
run_case good-1 'keyscan; login tester "$PW" ok.out; login tester wrong-pw wrong.out; login nobody "$PW" nobody.out' \
    PW="$PW" FORCE_IMAGE_BASE=0x1000 SSH_FILES="$GOOD" \
    SHELL_CMDS="sshd fingerprint|ls /mnt/files/etc|ls /boot"
require good-1 "reloc: copy to link address"
require good-1 "prerelocated: stub copy, caches on"
# The stub zeroed the loaded image's copy of both files after its copy.
require good-1 "ssh: the loaded image's host key and user file bytes at 0x[0-9a-f]+ are zero"
refuse  good-1 "of the host key or user file left in the loaded image"
require good-1 "\[slmos\] ssh host key: read 112 bytes"
require good-1 "\[slmos\] ssh user file: read [0-9]+ bytes"
require good-1 "\[SSHD\] host key: from the boot partition \(.*host_ed25519_key\), ${FP//+/\\+}"
require good-1 "\[SSHD\] users: 2 from the boot partition .*until the next reboot only"
require good-1 "\[SSHD\] autostart: listening on port"
require good-1 "host key: from the boot partition \(the same at every boot\)"
refuse  good-1 "THIS BOOT ONLY"
refuse  good-1 "generated \+ persisted"
[ "$(cat "$WORK/good-1/keyscan.fp")" = "$FP" ] || fail "good-1: ssh-keyscan saw '$(cat "$WORK/good-1/keyscan.fp")', the file's fingerprint is $FP"
accepted good-1 ok.out
rejected good-1 wrong.out
rejected good-1 nobody.out
# Neither file is anywhere a session can read: /mnt/files has no etc, and
# there is no /boot without a model.
for f in console.log ok.out; do
    require good-1 "ls: /mnt/files/etc: Failed to read directory" "$f"
    require good-1 "/boot: No such file or directory" "$f"
done
require good-1 "cat: /mnt/files/etc/passwd: Read error" ok.out
require good-1 "cat: /mnt/files/etc/ssh/host_ed25519_key: Read error" ok.out

# --- fallback: the same files with the stub's copy vetoed, so boot.S copies
# the image with the caches off. The loaded image is then the copy source
# and still holds both files; boot.S zeroes them after its copy (review C8).
run_case fallback 'keyscan; login tester "$PW" ok.out' \
    PW="$PW" FORCE_IMAGE_BASE=0x1000 PRERELOC_VETO=1 SSH_FILES="$GOOD" \
    SHELL_CMDS="sshd fingerprint"
require fallback "reloc: boot.S copy, caches off"
require fallback "prerelocated: boot.S fallback \(test veto\)"
require fallback "\[slmos\] ssh host key: read 112 bytes"
require fallback "ssh: the loaded image's host key and user file bytes at 0x[0-9a-f]+ are zero"
refuse  fallback "of the host key or user file left in the loaded image"
require fallback "\[SSHD\] host key: from the boot partition \(.*host_ed25519_key\), ${FP//+/\\+}"
require fallback "\[SSHD\] users: 2 from the boot partition"
[ "$(cat "$WORK/fallback/keyscan.fp")" = "$FP" ] || fail "fallback: ssh-keyscan saw '$(cat "$WORK/fallback/keyscan.fp")', the file's fingerprint is $FP"
accepted fallback ok.out

# --- good-2: the same files, booted in place; then run-time changes.
run_case good-2 'keyscan; login second "$PW" second.out; login tester "$PW" tester.out' \
    PW="$PW" SSH_FILES="$GOOD" \
    SHELL_CMDS="deluser second|sshd regenerate-host-key|sshd start|sshd fingerprint|ls /mnt/files/etc"
require good-2 "\[SSHD\] host key: from the boot partition \(.*host_ed25519_key\), ${FP//+/\\+}"
require good-2 "note: this change lasts until the next reboot"
require good-2 "\[SSHD\] host key: .*for THIS BOOT ONLY"
require good-2 "note: this key lasts until the next reboot"
require good-2 "host key: made on this boot, lasts until the next reboot"
new_fp=$(cat "$WORK/good-2/keyscan.fp")
[ -n "$new_fp" ] && [ "$new_fp" != "$FP" ] || fail "good-2: after regenerate-host-key ssh-keyscan saw '$new_fp' (the file's is $FP)"
rejected good-2 second.out
accepted good-2 tester.out
# The new key and the changed user list went to memory, not to /mnt/files.
require good-2 "ls: /mnt/files/etc: Failed to read directory"
require good-2 "cat: /mnt/files/etc/ssh/host_ed25519_key: Read error" tester.out

# --- missing: no \slmos\ssh. Two boots, two fingerprints, both said.
# The second boot has a second disk whose \slmos\ssh holds the good key
# and users (#1400 review round 3, C2: what `--ssh-state-clear` leaves when
# an SD card or a stick with files is in the board). The image was not
# loaded from that volume, so nothing changes: no stored key, no users.
for n in 1 2; do
    other=""
    [ "$n" = 1 ] || other="$GOOD"
    run_case "missing-$n" 'keyscan; login tester "$PW" login.out' PW="$PW" SHELL_CMDS="sshd fingerprint" \
        OTHER_SSH_FILES="$other"
    [ "$n" = 1 ] || [ -s "$WORK/missing-$n/other.img" ] || fail "missing-$n: the second volume was not made"
    require "missing-$n" "\[slmos\] ssh: no .slmos.ssh on the boot volume"
    refuse  "missing-$n" "\[slmos\] ssh host key: read"
    refuse  "missing-$n" "from the boot partition \("
    [ "$(cat "$WORK/missing-$n/keyscan.fp")" != "$FP" ] || fail "missing-$n: sshd has the key of a volume the image was not loaded from"
    require "missing-$n" "\[SSHD\] host key: none on the boot partition .*the fingerprint changes at every boot"
    require "missing-$n" "\[SSHD\] users: none on the boot partition"
    require "missing-$n" "\[SSHD\] host key: .*for THIS BOOT ONLY"
    require "missing-$n" "\[SSHD\] autostart: listening on port"
    require "missing-$n" "host key: made on this boot, lasts until the next reboot"
    rejected "missing-$n" login.out
    [ -s "$WORK/missing-$n/keyscan.fp" ] || fail "missing-$n: ssh-keyscan got no key"
done
[ "$(cat "$WORK/missing-1/keyscan.fp")" != "$(cat "$WORK/missing-2/keyscan.fp")" ] \
    || fail "missing: two boots without a key file had the same fingerprint"

# --- damaged: one byte of the key changed, the user file cut short.
mkdir -p "$WORK/damaged-files"
cp "$S/host_ed25519_key" "$WORK/damaged-files/"
flipbit "$WORK/damaged-files/host_ed25519_key" 70
! cmp -s "$S/host_ed25519_key" "$WORK/damaged-files/host_ed25519_key" || fail "damaged: the key file was not changed"
head -c 100 "$S/passwd" > "$WORK/damaged-files/passwd"
run_case damaged 'keyscan' \
    SSH_FILES="$(pair "$WORK/damaged-files")" \
    SHELL_CMDS="sshd status|sshd start|sshd status|deluser tester|sshd regenerate-host-key|sshd start|sshd status"
require damaged "\[SSHD\] host key: .*host_ed25519_key on the boot partition REFUSED: SHA-256 mismatch \(damaged\)\. Not replaced and not used"
require damaged "\[SSHD\] users: .*passwd on the boot partition REFUSED: its header length and its size disagree \(truncated or extended\)\. Not replaced and not used"
refuse  damaged "\[SSHD\] autostart: listening on port"
# Typed `sshd start` is refused too, and nothing was generated meanwhile.
require damaged "was refused at boot; not replacing it"
require damaged "the boot partition's user file was refused at boot"
# Only the explicit command makes a key, and says how long it lasts.
[ "$(grep -a -c 'for THIS BOOT ONLY' "$WORK/damaged/console.log")" = 1 ] || fail "damaged: expected one THIS BOOT ONLY key, after regenerate-host-key"
first_start=$(grep -a -n 'was refused at boot; not replacing it' "$WORK/damaged/console.log" | head -n1 | cut -d: -f1)
made=$(grep -a -n 'for THIS BOOT ONLY' "$WORK/damaged/console.log" | cut -d: -f1)
[ "$first_start" -lt "$made" ] || fail "damaged: a key was made before regenerate-host-key was typed"
require damaged "note: this key lasts until the next reboot"

# --- oversized: both files past their bounds; the stub refuses them.
mkdir -p "$WORK/big-files"
{ cat "$S/host_ed25519_key"; printf 'x'; } > "$WORK/big-files/host_ed25519_key"
{ cat "$S/passwd"; head -c 8192 /dev/zero; } > "$WORK/big-files/passwd"
run_case oversized 'true' \
    SSH_FILES="$(pair "$WORK/big-files")" SHELL_CMDS="sshd status"
require oversized "\[slmos\] ssh host key: ! larger than 112 bytes, refused"
require oversized "\[slmos\] ssh user file: ! larger than [0-9]+ bytes, refused"
require oversized "\[SSHD\] host key: .*REFUSED"
require oversized "\[SSHD\] users: .*REFUSED"
refuse  oversized "listening on port"
refuse  oversized "THIS BOOT ONLY"

# --- bad-users: the key is good, the user file is not: no half use.
mkdir -p "$WORK/badusers-files"
cp "$S/host_ed25519_key" "$S/passwd" "$WORK/badusers-files/"
# In the second user's line: the first line would still parse.
flipbit "$WORK/badusers-files/passwd" $(( $(stat -c %s "$S/passwd") - 20 ))
! cmp -s "$S/passwd" "$WORK/badusers-files/passwd" || fail "bad-users: the user file was not changed"
run_case bad-users 'keyscan; login tester "$PW" tester.out' PW="$PW" \
    SSH_FILES="$(pair "$WORK/badusers-files")" SHELL_CMDS="sshd status"
require bad-users "\[SSHD\] host key: from the boot partition"
require bad-users "\[SSHD\] users: .*REFUSED: .*SHA-256"
require bad-users "\[SSHD\] autostart: listening on port"
[ "$(cat "$WORK/bad-users/keyscan.fp")" = "$FP" ] || fail "bad-users: fingerprint differs from the file's"
rejected bad-users tester.out

# --- partial: both files good, and the install marker beside them (what
# an install that did not finish leaves): neither is read, both refused.
mkdir -p "$WORK/partial-files"
printf 'an install did not finish\n' > "$WORK/partial-files/installing"
run_case partial 'true' \
    SSH_FILES="$(pair "$S")"$'\n'"$WORK/partial-files/installing" SHELL_CMDS="sshd status"
require partial "\[slmos\] ssh: ! .slmos.ssh.installing is there: an install of the host key and user file was not finished; neither is read, both refused"
require partial "\[SSHD\] host key: .*REFUSED: an install of the host key and user file was not finished"
require partial "\[SSHD\] users: .*REFUSED: an install of the host key and user file was not finished"
refuse  partial "\[slmos\] ssh host key: read"
refuse  partial "from the boot partition \("
refuse  partial "listening on port"
refuse  partial "THIS BOOT ONLY"

passed=1
echo "test-qemu-uefi-ssh: PASS (delivered and used on both relocation paths with the loaded copy zeroed, run-time changes, missing with valid files on another volume, damaged, truncated, oversized, bad user file, unfinished install)"
