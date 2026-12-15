#!/usr/bin/env bash
# slm_cycle.sh <ip> <cycle>: after the shell prompt, run one SLM-OS cycle. The
# boot settle (90 s) counts from this script's start, which follows the prompt.
set -e
H=$(dirname "$0")
python3 "$H/power_run.py" slmos "$1" "$H/../raw" "$2" "$(date +%s)"
