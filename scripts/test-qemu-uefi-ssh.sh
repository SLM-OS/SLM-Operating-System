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
#   good-2     the same ESP booted in place: the same fingerprint again;
#              then `deluser` and `sshd regenerate-host-key` on the console
#              each say "until the next reboot", the removed user can no
#              longer log in and the fingerprint has changed
#   missing-1  no \slmos\ssh: said by the stub and by sshd, a key for this
#   missing-2  boot only; the two boots have different fingerprints and
#              each boot log says the fingerprint changes at every boot
#   damaged    one byte of the key changed, the user file cut short: both
#              refused with the file's name and the reason; no listener, no
#              new key until `sshd regenerate-host-key` is typed
#   oversized  both files larger than their bounds: refused by the stub
#   bad-users  a good key, a user file with one byte changed: sshd runs
#              with the file's key, nobody can log in
#
# A read error from the firmware, a second volume, short reads and the
# rest that only a fake firmware can do on demand are in
# kernel/tests/test_boot_ssh.c.
#
# Usage: scripts/test-qemu-uefi-ssh.sh <slmos.bin> [timeout-seconds] [work-dir]
# Needs sshpass, ssh, ssh-keyscan, ssh-keygen and what
# scripts/qemu-uefi-boot.sh needs.

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMG="${1:?usage: $0 <slmos.bin> [timeout-seconds] [work-dir]}"
TIMEOUT="${2:-600}"
WORK="${3:-$ROOT/build/qemu-uefi-ssh}"
BOOT="$ROOT/scripts/qemu-uefi-boot.sh"
STATE="$ROOT/scripts/slmos-ssh-state.py"
for tool in sshpass ssh ssh-keyscan ssh-keygen; do
    command -v "$tool" >/dev/null || { echo "test-qemu-uefi-ssh: $tool not found" >&2; exit 2; }
done

rm -rf "$WORK"
mkdir -p "$WORK"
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
refuse() {  # refuse <case> <regex> [file]
    local f="$WORK/$1/${3:-console.log}"
    ! grep -a -q -E "$2" "$f" || fail "$1: '$2' must not appear in $f"
}
free_port() {
    python3 -I -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1])'
}

# The host side of a case: runs while QEMU is up, writes into the case's
# directory. ssh-keyscan's fingerprint goes to keyscan.fp; login <user>
# <password> <file> types commands into an SSH session.
cat > "$WORK/client.sh" <<'EOF'
#!/usr/bin/env bash
OPTS=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR
      -o ConnectTimeout=120 -o PreferredAuthentications=password -o PubkeyAuthentication=no
      -o NumberOfPasswordPrompts=1 -p "$SSH_PORT")
keyscan() {
    timeout 180 ssh-keyscan -T 120 -p "$SSH_PORT" -t ed25519 127.0.0.1 2>/dev/null \
        | ssh-keygen -lf - 2>/dev/null | cut -d' ' -f2 > "$CASE_DIR/keyscan.fp"
}
login() {  # login <user> <password> <output file>
    printf 'ls /mnt/files/etc\rls /boot\rcat /mnt/files/etc/passwd\rcat /mnt/files/etc/ssh_host_ed25519_key\r' \
        | timeout 240 sshpass -p "$2" ssh -tt "${OPTS[@]}" "$1@127.0.0.1" > "$CASE_DIR/$3" 2>&1
    true
}
EOF

run_case() {  # run_case <case> <client commands> [ENV=value ...]
    local name="$1" client="$2"; shift 2
    local port; port=$(free_port)
    mkdir -p "$WORK/$name"
    { echo '#!/usr/bin/env bash'; echo ". '$WORK/client.sh'"; echo "$client"; echo exit 0; } > "$WORK/$name/hook.sh"
    chmod +x "$WORK/$name/hook.sh"
    env OUT_DIR="$WORK/$name" CASE_DIR="$WORK/$name" SSH_PORT="$port" QEMU_RNG=on QEMU_SSH_FWD="$port" \
        HOST_HOOK="$WORK/$name/hook.sh" "$@" bash "$BOOT" "$IMG" "$TIMEOUT" "slmos>"
    # No case may put key or hash material on the console or in a session.
    for f in "$WORK/$name"/console.log "$WORK/$name"/*.out; do
        [ -e "$f" ] || continue
        ! grep -a -q -F -e "$HASH" -e "$SEED_HEX" -e '$scrypt$' "$f" || fail "$name: key or hash material in $f"
    done
}
GOOD="$S/host_ed25519_key $S/passwd"
BANNER="SLM-OS Debug Shell \(ssh\)"

# --- good-1: delivered and used, relocated the way Jetson's firmware forces.
run_case good-1 'keyscan; login tester "$PW" ok.out; login tester wrong-pw wrong.out; login nobody "$PW" nobody.out' \
    PW="$PW" FORCE_IMAGE_BASE=0x1000 SSH_FILES="$GOOD" \
    SHELL_CMDS="sshd fingerprint|ls /mnt/files/etc|ls /boot"
require good-1 "reloc: copy to link address"
require good-1 "\[slmos\] ssh host key: read 112 bytes"
require good-1 "\[slmos\] ssh user file: read [0-9]+ bytes"
require good-1 "\[SSHD\] host key: from the boot partition \(.*host_ed25519_key\), ${FP//+/\\+}"
require good-1 "\[SSHD\] users: 2 from the boot partition .*until the next reboot only"
require good-1 "\[SSHD\] autostart: listening on port"
require good-1 "host key: from the boot partition \(the same at every boot\)"
refuse  good-1 "THIS BOOT ONLY"
refuse  good-1 "generated \+ persisted"
[ "$(cat "$WORK/good-1/keyscan.fp")" = "$FP" ] || fail "good-1: ssh-keyscan saw '$(cat "$WORK/good-1/keyscan.fp")', the file's fingerprint is $FP"
require good-1 "$BANNER" ok.out
refuse  good-1 "$BANNER" wrong.out
require good-1 "Permission denied" wrong.out
refuse  good-1 "$BANNER" nobody.out
# Neither file is anywhere a session can read: /mnt/files has no etc, and
# there is no /boot without a model.
for f in console.log ok.out; do
    require good-1 "ls: /mnt/files/etc: Failed to read directory" "$f"
    require good-1 "/boot: No such file or directory" "$f"
done
require good-1 "cat: /mnt/files/etc/passwd: Read error" ok.out
require good-1 "cat: /mnt/files/etc/ssh_host_ed25519_key: Read error" ok.out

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
refuse  good-2 "$BANNER" second.out
require good-2 "$BANNER" tester.out
# The new key and the changed user list went to memory, not to /mnt/files.
require good-2 "ls: /mnt/files/etc: Failed to read directory"
require good-2 "cat: /mnt/files/etc/ssh_host_ed25519_key: Read error" tester.out

# --- missing: no \slmos\ssh. Two boots, two fingerprints, both said.
for n in 1 2; do
    run_case "missing-$n" 'keyscan; login tester "$PW" login.out' PW="$PW" SHELL_CMDS="sshd fingerprint"
    require "missing-$n" "\[slmos\] ssh: no .slmos.ssh on any volume"
    require "missing-$n" "\[SSHD\] host key: none on the boot partition .*the fingerprint changes at every boot"
    require "missing-$n" "\[SSHD\] users: none on the boot partition"
    require "missing-$n" "\[SSHD\] host key: .*for THIS BOOT ONLY"
    require "missing-$n" "\[SSHD\] autostart: listening on port"
    require "missing-$n" "host key: made on this boot, lasts until the next reboot"
    refuse  "missing-$n" "$BANNER" login.out
    [ -s "$WORK/missing-$n/keyscan.fp" ] || fail "missing-$n: ssh-keyscan got no key"
done
[ "$(cat "$WORK/missing-1/keyscan.fp")" != "$(cat "$WORK/missing-2/keyscan.fp")" ] \
    || fail "missing: two boots without a key file had the same fingerprint"

# --- damaged: one byte of the key changed, the user file cut short.
mkdir -p "$WORK/damaged-files"
cp "$S/host_ed25519_key" "$WORK/damaged-files/"
printf '\377' | dd of="$WORK/damaged-files/host_ed25519_key" bs=1 seek=70 conv=notrunc 2>/dev/null
head -c 100 "$S/passwd" > "$WORK/damaged-files/passwd"
run_case damaged 'keyscan' \
    SSH_FILES="$WORK/damaged-files/host_ed25519_key $WORK/damaged-files/passwd" \
    SHELL_CMDS="sshd status|sshd start|sshd status|deluser tester|sshd regenerate-host-key|sshd start|sshd status"
require damaged "\[SSHD\] host key: .*host_ed25519_key on the boot partition REFUSED: .*Not replaced and not used"
require damaged "\[SSHD\] users: .*passwd on the boot partition REFUSED: .*Not replaced and not used"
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
    SSH_FILES="$WORK/big-files/host_ed25519_key $WORK/big-files/passwd" SHELL_CMDS="sshd status"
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
printf 'X' | dd of="$WORK/badusers-files/passwd" bs=1 seek=$(( $(stat -c %s "$S/passwd") - 20 )) conv=notrunc 2>/dev/null
run_case bad-users 'keyscan; login tester "$PW" tester.out' PW="$PW" \
    SSH_FILES="$WORK/badusers-files/host_ed25519_key $WORK/badusers-files/passwd" SHELL_CMDS="sshd status"
require bad-users "\[SSHD\] host key: from the boot partition"
require bad-users "\[SSHD\] users: .*REFUSED: .*SHA-256"
require bad-users "\[SSHD\] autostart: listening on port"
[ "$(cat "$WORK/bad-users/keyscan.fp")" = "$FP" ] || fail "bad-users: fingerprint differs from the file's"
refuse  bad-users "$BANNER" tester.out

echo "test-qemu-uefi-ssh: PASS (delivered and used, run-time changes, missing, damaged, truncated, oversized)"
