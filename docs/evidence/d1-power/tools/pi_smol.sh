#!/usr/bin/env bash
# pi_smol.sh <cycle>: started before a power cycle with the board still up. Waits for the board to go
# away and come back, uploads SmolLM2 at once (#1425: bulk RX collapses on many boots), then
# takes the bracketed decode window. No boot or idle figures come from these boots.
IP=192.168.4.97; H=$(dirname "$0"); R=$H/../raw
while ping -c1 -W1 $IP > /dev/null 2>&1; do sleep 1; done
until timeout 2 bash -c "exec 3<>/dev/tcp/$IP/2323; read -t 1 -n 1 <&3" 2>/dev/null; do sleep 1; done
sleep 4
timeout 170 python3 scripts/tools/slm-xload.py $IP smol ~/models/SmolLM2-135M-Instruct.Q4_K_M.gguf --connect-timeout 60 | tail -3
[ "${PIPESTATUS[0]}" = 0 ] || { echo "UPLOAD FAILED $1"; exit 1; }
sleep 60
python3 "$H/power_run.py" pismol $IP "$R" "$1"
echo "SMOL DONE $1"
