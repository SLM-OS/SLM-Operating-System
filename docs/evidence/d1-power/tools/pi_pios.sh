#!/usr/bin/env bash
# pi_pios.sh <cycle> [threads...]: Pi OS boot timing + idle window, then llama-server
# SmolLM2 windows at each thread count, then a clean shutdown (caller switches the plug off)
set -e
H=$(dirname "$0"); R=$H/../raw; IP=192.168.4.97; C=$1; shift
python3 "$H/power_run.py" piboot $IP "$R" "$C" pios
[ $# = 0 ] || python3 "$H/power_run.py" pilinux $IP "$R" "$C" "$@"
ssh -o BatchMode=yes pi@$IP 'sudo -n systemctl poweroff' || true
sleep 12; date -u +"%FT%TZ pios $C shut down"
