#!/usr/bin/env bash
# test-jetson-uefi-loop.sh — host test for scripts/jetson-uefi-loop.sh
# (#1311). The remote half runs locally under LOOP_ROOT with stubbed
# efibootmgr and systemctl; the installed hook is then run as the board's
# boot would run it. Checks: arm installs unit + hook + count, each hook
# run sets BootNext to the entry and reboots, the count ends the loop,
# the cancel file stops it, disarm removes everything (and a stray
# BootNext), BootOrder is never written, bad arguments are refused.
set -uo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
LOOP="$HERE/../jetson-uefi-loop.sh"
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok()   { echo "  ok   $*"; }
fail() { echo "  FAIL $*"; sed 's/^/       | /' "$T/out"; echo "       log:"; sed 's/^/       | /' "$T/log"; fails=$((fails + 1)); }

mkdir -p "$T/bin" "$T/root"
LOG="$T/log"
cat > "$T/bin/efibootmgr" <<'EOF'
#!/usr/bin/env bash
case "${1:-}" in
  --bootnext) echo "bootnext $2" >> "$T_LOG"; echo "$2" > "$T_DIR/bootnext"; exit 0 ;;
  -N) echo "clearnext" >> "$T_LOG"; rm -f "$T_DIR/bootnext"; exit 0 ;;
  -o|--bootorder) echo "BOOTORDER-WRITE $*" >> "$T_LOG"; exit 0 ;;
esac
printf 'BootCurrent: 0001\n'
[ ! -f "$T_DIR/bootnext" ] || printf 'BootNext: %s\n' "$(cat "$T_DIR/bootnext")"
printf 'BootOrder: 0008,0001,0009\n'
printf 'Boot0001* UEFI SD Device\tVenHw(...)\n'
printf 'Boot0009* SLM-OS Direct\tHD(2,GPT,...)/\\EFI\\SLMOS\\SLMOS.efi\n'
printf 'Boot000E* SLM-OS NVMe\tHD(2,GPT,...)/\\EFI\\SLMOS\\SLMOS.efi\n'
EOF
cat > "$T/bin/systemctl" <<'EOF'
#!/usr/bin/env bash
echo "systemctl $*" >> "$T_LOG"
EOF
cat > "$T/bin/sync" <<'EOF'
#!/usr/bin/env bash
exit 0
EOF
chmod +x "$T/bin/"*
# ssh shim: drop ssh options, run the remote command locally.
cat > "$T/sshshim" <<'EOF'
#!/usr/bin/env bash
while [ $# -gt 0 ]; do case "$1" in root@*) shift; break ;; *) shift ;; esac; done
exec bash -c "$*"
EOF
export T_LOG="$LOG" T_DIR="$T" PATH="$T/bin:$PATH" LOOP_ROOT="$T/root" CANCEL_SECS=1
export JUL_SSH="bash $T/sshshim"
run()  { "$LOOP" 192.0.2.1 "$@" > "$T/out" 2>&1; }
hook() { "$T/root/usr/local/sbin/slmos-uefi-bootnext" >> "$T/out" 2>&1; }
has()  { grep -qE "$1" "$LOG"; }
echo "test-jetson-uefi-loop:"

: > "$LOG"
if run arm 2 && [ -x "$T/root/usr/local/sbin/slmos-uefi-bootnext" ] \
   && [ -f "$T/root/etc/systemd/system/slmos-uefi-bootnext.service" ] \
   && [ "$(cat "$T/root/var/lib/slmos-uefi-loop/remaining")" = 2 ] \
   && [ "$(cat "$T/root/var/lib/slmos-uefi-loop/entry")" = 000E ] \
   && has '^systemctl enable slmos-uefi-bootnext.service' && ! has '^bootnext|BOOTORDER'; then
    ok "arm 2: unit, hook, count 2, entry 000E (SLM-OS NVMe); no BootNext yet"
else fail "arm"; fi

: > "$LOG"; : > "$T/out"; hook
if has '^bootnext 000E' && has '^systemctl --no-block reboot' \
   && [ "$(cat "$T/root/var/lib/slmos-uefi-loop/remaining")" = 1 ]; then
    ok "hook run 1: BootNext 000E, reboot, count 1"
else fail "hook run 1"; fi
rm -f "$T/bootnext"   # the firmware consumes BootNext

: > "$LOG"; hook
if has '^bootnext 000E' && [ "$(cat "$T/root/var/lib/slmos-uefi-loop/remaining")" = 0 ]; then
    ok "hook run 2: BootNext 000E, count 0"
else fail "hook run 2"; fi
rm -f "$T/bootnext"

: > "$LOG"; : > "$T/out"; hook
if ! has '^bootnext|reboot' && grep -q "remaining=0" "$T/out"; then
    ok "hook run 3: count 0, Linux stays up"
else fail "count did not end the loop"; fi

if ! run arm 3 && grep -q "already armed" "$T/out"; then ok "arm while armed is refused"
else fail "double arm"; fi

echo 5 > "$T/root/var/lib/slmos-uefi-loop/remaining"
mkdir -p "$T/root/run"; touch "$T/root/run/slmos-uefi-loop.cancel"
: > "$LOG"; : > "$T/out"; hook
if ! has '^bootnext|reboot' && grep -q cancelled "$T/out" \
   && [ "$(cat "$T/root/var/lib/slmos-uefi-loop/remaining")" = 5 ]; then
    ok "cancel file stops the hook before BootNext"
else fail "cancel"; fi
rm -f "$T/root/run/slmos-uefi-loop.cancel"

echo 000E > "$T/bootnext"   # as if a hook set BootNext and the reboot never came
: > "$LOG"
if run disarm && [ ! -e "$T/root/usr/local/sbin/slmos-uefi-bootnext" ] \
   && [ ! -e "$T/root/etc/systemd/system/slmos-uefi-bootnext.service" ] \
   && [ ! -e "$T/root/var/lib/slmos-uefi-loop" ] && [ ! -e "$T/root/run/slmos-uefi-loop.cancel" ] \
   && has '^clearnext' && [ ! -f "$T/bootnext" ] && grep -q "not armed" "$T/out"; then
    ok "disarm: unit, hook, state, cancel file and stray BootNext removed"
else fail "disarm"; fi

if run status && grep -q "not armed" "$T/out" && grep -q "BootOrder: 0008,0001,0009" "$T/out"; then
    ok "status: not armed, boot variables shown"
else fail "status"; fi

: > "$LOG"
if ENTRY_LABEL="SLM-OS Session" run arm 1; then fail "arm with a missing entry"
elif grep -q "no UEFI boot entry labelled 'SLM-OS Session'" "$T/out" \
     && [ ! -e "$T/root/etc/systemd/system/slmos-uefi-bootnext.service" ]; then
    ok "missing entry: refused, nothing installed"
else fail "missing entry"; fi

if ! run arm 0 && ! run arm x && ! run bogus; then ok "bad count / command refused"
else fail "bad arguments"; fi

if grep -q BOOTORDER "$LOG"; then fail "BootOrder written"; else ok "BootOrder never written"; fi

[ "$fails" -eq 0 ] && echo "test-jetson-uefi-loop: PASS" || { echo "test-jetson-uefi-loop: $fails FAILED"; exit 1; }
