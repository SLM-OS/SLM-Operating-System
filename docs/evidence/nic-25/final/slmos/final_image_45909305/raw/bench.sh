#!/bin/bash
set -u
T=/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/agent-a8ea2fcc84d29cea1/docs/evidence/nic-25/tools
O=/tmp/claude-1000/-home-john-projects-CS-496-Capstone-SLM-Operating-System/016f7f54-86c5-4737-82bc-a3badf51d92c/scratchpad/finalbench/out
ETH=192.168.4.93; SRV=root@192.168.4.136; P=/root/nic25_final_45909305
mkdir -p "$O"
srv() { ssh -o BatchMode=yes "$SRV" "$@"; }
dsh() { python3 -I "$T/c2_tsh.py" "$ETH" "$@"; }
srv "mkdir -p $P"
scp -q "$T/bulk_xfer.py" "$SRV:$P/bulk_xfer.py"
srv "sha256sum $P/bulk_xfer.py" > "$O/bulk_xfer_sha.txt"
srv "ip neigh show $ETH" > "$O/neigh.txt"
dsh "rtl stats" "rtl counters" > "$O/counters_before.txt"
dsh "iperf3d status" "iperf3 -s" "iperf3d status" > "$O/iperf3_server_start.txt"
sleep 1
srv "ping -c 200 -i 0.05 -W 1 $ETH" > "$O/ping_200.txt"
srv "iperf3 -c $ETH -t 20 -O 2 -J" > "$O/iperf3_tcp_dut_rx.json"; sleep 3
srv "iperf3 -c $ETH -t 20 -O 2 -J -R" > "$O/iperf3_tcp_dut_tx.json"; sleep 3
for k in 1 2 3; do
  dsh "bulk listen 1024" "bulk status" > "$O/bulk_listen_run$k.txt"
  sleep 1
  srv "python3 $P/bulk_xfer.py send $ETH /tmp/nic25_1g.bin" > "$O/bulk_to_dut_run$k.json"
  dsh "bulk status" > "$O/bulk_status_run$k.txt"
  sleep 2
done
dsh "bulk free" "iperf3d status" > "$O/bulk_free.txt"
dsh "rtl stats" "rtl counters" "net status" > "$O/counters_after.txt"
srv "ip neigh show $ETH" >> "$O/neigh.txt"
