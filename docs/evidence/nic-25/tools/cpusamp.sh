#!/bin/bash
# /proc/stat aggregate "cpu" line every 0.5 s, prefixed with bash's
# EPOCHREALTIME (no fork per sample except sleep). Runs on the Linux DUT
# during the #25 final bench; cpu_window.py reduces it per iperf3 test.
while :; do
    read -r l < /proc/stat
    echo "$EPOCHREALTIME $l"
    sleep 0.5
done
