#!/usr/bin/env bash
# cold_bootnext.sh <ip> slmos|linux - leave jetson-nano-1's SD Linux shut down,
# ready for a cold power-on through labctl.
#
#   slmos  one-off owner exception (2026-12-15 UTC, the evening of
#          2026-12-14 Pacific; #1539): set BootNext by hand on
#          the "SLM-OS Session" entry the deploy script created. Nothing else is
#          written: only `efibootmgr --bootnext`. Refuses to power off unless
#          BootNext then names that entry and BootOrder is the as-found one.
#   linux  no BootNext; checks that none is set and that BootOrder is as found.
#
# Kept as the record of the D1 run. The slmos half is superseded: use
# `scripts/jetson-uefi-deploy.sh --session --no-reboot <ip> <image>` (#1539),
# which sets BootNext through the deploy script's checks and powers off.
#
# Both put nvpmodel back to the board's default (1, 25W) and stop with
# `systemctl poweroff`. The caller then waits for ping to stop, power_off,
# at least 45 s (#1329), power_on.
set -euo pipefail
IP=$1; WHAT=$2
ORDER=0002,0001,0008,0007,0006,0005,0004,0003,000A,0009,0000,000B,000C
date -u +"%FT%TZ cold_bootnext $WHAT"
ssh -o BatchMode=yes "root@$IP" "bash -s -- $WHAT $ORDER" <<'R'
set -euo pipefail
what=$1 order=$2
nvpmodel -m 1 < /dev/null > /dev/null 2>&1 || true
nvpmodel -q | tr '\n' ' '; echo
next() { efibootmgr | sed -n 's/^BootNext: //p'; }
[ -z "$(next)" ] || { echo "REFUSED: BootNext already set: $(next)"; exit 1; }
if [ "$what" = slmos ]; then
    e=$(efibootmgr | sed -n 's/^Boot\([0-9A-F]\{4\}\)\*\{0,1\} SLM-OS Session.*/\1/p')
    [[ "$e" =~ ^[0-9A-F]{4}$ ]] || { echo "REFUSED: no single SLM-OS Session entry: '$e'"; exit 1; }
    efibootmgr --bootnext "$e" > /dev/null
    [ "$(next)" = "$e" ] || { echo "REFUSED: BootNext is '$(next)', not $e"; exit 1; }
fi
[ "$(efibootmgr | sed -n 's/^BootOrder: //p')" = "$order" ] || { echo "REFUSED: BootOrder changed"; exit 1; }
efibootmgr | grep -E '^Boot(Current|Next|Order)|SLM-OS' | sed 's/\t.*//'
systemctl poweroff
R
for _ in $(seq 60); do ping -c1 -W1 "$IP" > /dev/null 2>&1 || { sleep 8; date -u +"%FT%TZ ping stopped"; exit 0; }; sleep 1; done
echo "still pinging after 60 s" >&2; exit 1
