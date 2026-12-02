#!/usr/bin/env bash
#
# jetson-uefi-loop.sh — unattended UEFI-direct boot loops on a Jetson
# whose power-on default is SD Linux (jetson-nano-1), with no BootOrder
# change (#1311).
#
# Usage: jetson-uefi-loop.sh <board-ip> arm <N> | disarm | status
#
# `arm N` installs a boot hook on the board's SD Linux for this loop only:
# for the next N Linux boots, the hook sets BootNext to the "SLM-OS NVMe"
# entry (\EFI\SLMOS\SLMOS.efi) and reboots, so each labctl power cycle
# (boot_test) goes power-on -> SD Linux -> reboot -> UEFI-direct SLM-OS.
# BootNext is consumed by that one boot; BootOrder is never written. After
# N hooks the count is 0 and Linux stays up. `disarm` removes every file
# `arm` installed (unit, hook, state) and a BootNext an interrupted hook
# left; `status` shows them and the boot variables.
#
# ENTRY_LABEL="SLM-OS Session" loops on the session image instead, so the
# board's own SLMOS.efi is never replaced: write it once with
# `scripts/jetson-uefi-deploy.sh --session <ip> <image>` (that boots run 1).
#
# Each SLM-OS boot in such a loop follows a warm reset from Linux
# (`systemctl reboot`), not a cold power-on: the firmware runs in full,
# but the board's rails stayed up. A cold-boot measurement needs the
# BOOTAA64 procedure or a BootOrder change instead
# (docs/deploy/jetson-uefi-direct.md, "To test cold boots").
#
# The count is the safety: arm exactly the number of boots the loop will
# run, and the loop ends by itself. To stop early, power-cycle and run
# `disarm`: the hook starts after sshd and waits CANCEL_SECS (15) for
# /run/slmos-uefi-loop.cancel before it sets BootNext, and `disarm` waits
# for ssh and creates that file first.
#
# Test hooks: JUL_SSH replaces the ssh command (the host test runs the
# remote half locally); LOOP_ROOT prefixes every board path and
# CANCEL_SECS sets the cancel window, both read on the board side.

set -euo pipefail
usage="usage: $0 <board-ip> arm <N> | disarm | status"
B="${1:?$usage}"
CMD="${2:?$usage}"
ENTRY_LABEL="${ENTRY_LABEL:-SLM-OS NVMe}"
if [ -n "${JUL_SSH:-}" ]; then read -r -a SSH <<< "$JUL_SSH"; SSH+=("root@$B")
else SSH=(ssh -o BatchMode=yes -o ConnectTimeout=5 "root@$B"); fi

case "$CMD" in
    arm) N="${3:?arm needs a count}"; [[ "$N" =~ ^[1-9][0-9]?$ ]] || { echo "count must be 1-99" >&2; exit 2; } ;;
    disarm|status) N=0 ;;
    *) echo "$usage" >&2; exit 2 ;;
esac

# disarm: wait for ssh (up to 240 s) and cancel a pending hook first.
if [ "$CMD" = disarm ]; then
    deadline=$((SECONDS + 240))
    until "${SSH[@]}" "mkdir -p \"\${LOOP_ROOT:-}/run\" && touch \"\${LOOP_ROOT:-}/run/slmos-uefi-loop.cancel\"" 2>/dev/null; do
        [ "$SECONDS" -lt "$deadline" ] || { echo "$B not reachable over SSH" >&2; exit 1; }
        sleep 2
    done
fi

"${SSH[@]}" "bash -s -- $(printf '%q ' "$CMD" "$N" "$ENTRY_LABEL")" <<'REMOTE'
set -euo pipefail
cmd="$1"; n="$2"; label="$3"
R="${LOOP_ROOT:-}"
unit="$R/etc/systemd/system/slmos-uefi-bootnext.service"
hook="$R/usr/local/sbin/slmos-uefi-bootnext"
state="$R/var/lib/slmos-uefi-loop"
cancel="$R/run/slmos-uefi-loop.cancel"
show() {
    if [ -e "$unit" ]; then echo "loop: ARMED, remaining=$(cat "$state/remaining" 2>/dev/null || echo ?), entry=$(cat "$state/entry" 2>/dev/null || echo ?)"
    else echo "loop: not armed"; fi
    for f in "$unit" "$hook" "$state"; do [ ! -e "$f" ] || echo "loop:   present $f"; done
    efibootmgr | grep -E '^Boot(Current|Next|Order)' | sed 's/^/efi: /' || true
}
case "$cmd" in
arm)
    [ ! -e "$unit" ] || { echo "already armed; disarm first" >&2; show; exit 3; }
    # No awk `exit`: under pipefail an early exit can SIGPIPE efibootmgr.
    entry=$(efibootmgr | awk -v l="$label" '
        { name = $0; sub(/^Boot[0-9A-Fa-f]+\*? /, "", name); sub(/\t.*/, "", name) }
        name == l && !found { print substr($1, 5, 4); found = 1 }')
    [ -n "$entry" ] || { echo "no UEFI boot entry labelled '$label'" >&2; exit 1; }
    mkdir -p "$state" "$(dirname "$hook")" "$(dirname "$unit")"
    echo "$n" > "$state/remaining"
    echo "$entry" > "$state/entry"
    cat > "$hook" <<HOOK
#!/bin/sh
# slmos-uefi-bootnext: installed by scripts/jetson-uefi-loop.sh (#1311);
# removed by \`jetson-uefi-loop.sh <ip> disarm\`.
state="$state"
r=\$(cat "\$state/remaining" 2>/dev/null || echo 0)
[ "\$r" -gt 0 ] 2>/dev/null || { echo "slmos-uefi-loop: remaining=0, Linux stays up"; exit 0; }
i=0; while [ \$i -lt ${CANCEL_SECS:-15} ]; do
    [ ! -e "$cancel" ] || { echo "slmos-uefi-loop: cancelled"; exit 0; }
    sleep 1; i=\$((i + 1))
done
echo \$((r - 1)) > "\$state/remaining"; sync
efibootmgr --bootnext "\$(cat "\$state/entry")" >/dev/null
echo "slmos-uefi-loop: remaining=\$((r - 1)); BootNext=\$(cat "\$state/entry"); rebooting to UEFI-direct SLM-OS"
systemctl --no-block reboot
HOOK
    chmod 755 "$hook"
    cat > "$unit" <<UNIT
[Unit]
Description=SLM-OS UEFI boot loop: BootNext to SLM-OS and reboot (#1311, armed by jetson-uefi-loop.sh)
After=local-fs.target sys-firmware-efi-efivars.mount ssh.service
Wants=sys-firmware-efi-efivars.mount

[Service]
Type=oneshot
StandardOutput=journal+console
ExecStart=$hook

[Install]
WantedBy=multi-user.target
UNIT
    systemctl daemon-reload
    systemctl enable slmos-uefi-bootnext.service >/dev/null 2>&1
    sync
    echo "loop: armed for $n boots (BootNext=$entry '$label' each time)"
    show ;;
disarm)
    systemctl disable slmos-uefi-bootnext.service >/dev/null 2>&1 || true
    rm -f "$unit" "$hook" "$cancel"; rm -rf "$state"
    systemctl daemon-reload
    if efibootmgr | grep '^BootNext:' >/dev/null; then
        efibootmgr -N >/dev/null; echo "efi: BootNext deleted (left by an interrupted hook)"
    fi
    sync
    echo "loop: disarmed"
    show ;;
status) show ;;
esac
REMOTE
