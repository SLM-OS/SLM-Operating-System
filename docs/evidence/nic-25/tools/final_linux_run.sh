#!/bin/bash
# final_linux_run.sh - one Linux bench run of the #25 final integration
# session (jetson-nano-2 booted from the SD card, stock L4T + r8168).
# Driven from the dev host; needs passwordless ssh to the DUT (both
# addresses) and to the server (test-pc).
#
# Usage: final_linux_run.sh <run-dir>     e.g. .../final/linux/run1
#
# 1. RJ45 only: Wi-Fi off, USB CDC-ECM adapter unmanaged and down (done
#    through the RJ45 address from a detached shell); server ARP for the
#    DUT address must resolve to the RJ45 MAC, else abort.
# 2. Counters before: ip -s -s link + ethtool -S (raw/counters_before.txt).
# 3. DUT side: iperf3 -s -D, bulk_xfer.py dut-serve, /proc/stat sampler
#    (cpusamp.sh, every 0.5 s).
# 4. net_bench.sh ping iperf bulk, then bulk_back with dut-send.
# 5. Counters after (raw/counters_after.txt, also ip_link_after_bench.txt
#    for make_bundle.py), ethtool (raw/ethtool.txt), CPU per iperf3 test
#    (raw/cpu_<test>.txt, cpu_window.py).
# 6. Restore Wi-Fi and the USB adapter; DHCP x10 on the wire through the
#    USB address (dhcp_wire_time.py, enP8p1s0 unmanaged for the step), then
#    enP8p1s0 managed again.
set -u
T=$(cd "$(dirname "$0")" && pwd)
OUT=${1:?usage: $0 <run-dir>}
R="$OUT/raw"
mkdir -p "$R"
ETH=192.168.4.93; USB=192.168.4.5; MAC=3c:6d:66:b5:49:08
SRV=${SRV:-root@192.168.4.136}
UIF=enxa0cec80e9a21; NIC=enP8p1s0
O=(-o BatchMode=yes -o ConnectTimeout=5)
d93() { ssh "${O[@]}" root@$ETH "$@"; }
d5() { ssh "${O[@]}" root@$USB "$@"; }
srv() { ssh "${O[@]}" "$SRV" "$@"; }
log() { echo "[linux $(date -u +%T)] $*" >&2; }

log "RJ45 only"
d93 "nohup sh -c 'nmcli radio wifi off; nmcli device set $UIF managed no; ip link set $UIF down' >/dev/null 2>&1 &"
sleep 6
{ echo "### dut interfaces @$(date -u +%FT%TZ)"; d93 "nmcli -t device; ip -br addr"; } > "$OUT/setup.txt"
srv "ip neigh flush $ETH; ip neigh flush $USB; ping -c 3 -W 1 $ETH >/dev/null; ping -c 1 -W 1 $USB >/dev/null; ip neigh show $ETH; ip neigh show $USB" > "$R/neigh.txt"
if ! grep -q "^$ETH .*lladdr $MAC" "$R/neigh.txt"; then
    log "server ARP for $ETH is not the RJ45 MAC:"; cat "$R/neigh.txt" >&2; exit 1
fi

log "counters before"
d93 "ip -s -s link show $NIC; ethtool -S $NIC" > "$R/counters_before.txt"
d93 "ethtool $NIC" > "$R/ethtool.txt"

log "DUT servers + sampler"
scp -q "${O[@]}" "$T/cpusamp.sh" root@$ETH:/dev/shm/cpusamp.sh
d93 "pkill -x iperf3; iperf3 -s -D; nohup bash /dev/shm/cpusamp.sh > /dev/shm/cpu.log 2>/dev/null & echo \$! > /dev/shm/cpusamp.pid; nohup python3 /root/bulk_xfer.py dut-serve >/dev/null 2>&1 &"
sleep 2

log "net_bench ping iperf bulk"
"$T/net_bench.sh" $ETH "$R" ping iperf bulk
log "bulk_back"
"$T/net_bench.sh" $ETH "$R" bulk_back &
sleep 3
d93 "python3 /root/bulk_xfer.py dut-send ${SRV#*@}"
wait

log "counters after"
d93 "ip -s -s link show $NIC; ethtool -S $NIC" > "$R/counters_after.txt"
cp "$R/counters_after.txt" "$R/ip_link_after_bench.txt"
NCPU=$(d93 nproc)
scp -q "${O[@]}" root@$ETH:/dev/shm/cpu.log "$OUT/cpu_samples.log"
d93 "kill \$(cat /dev/shm/cpusamp.pid); pkill -x iperf3; rm -f /dev/shm/nic25_bulk.bin /dev/shm/cpu.log /dev/shm/cpusamp.sh /dev/shm/cpusamp.pid"
for t in tcp_dut_rx tcp_dut_tx udp_dut_rx udp_dut_tx; do
    python3 -I "$T/cpu_window.py" "$OUT/cpu_samples.log" "$R/iperf3_$t.json" "$NCPU" > "$R/cpu_$t.txt"
done

log "restore Wi-Fi + USB adapter"
d93 "nohup sh -c 'nmcli device set $UIF managed yes; ip link set $UIF up; nmcli radio wifi on' >/dev/null 2>&1 &"
for _ in $(seq 1 30); do d5 true 2>/dev/null && break; sleep 2; done

log "DHCP x10 on the wire"
d5 "nmcli device set $NIC managed no; python3 /root/dhcp_wire_time.py $NIC 10" > "$R/dhcp_10_wire.jsonl"
d5 "dhclient -x $NIC 2>/dev/null; nmcli device set $NIC managed yes"
for _ in $(seq 1 30); do ping -c1 -W1 $ETH >/dev/null 2>&1 && break; sleep 2; done
{ echo "### dut interfaces after restore @$(date -u +%FT%TZ)"; d5 "nmcli -t device; ip -br addr"; } >> "$OUT/setup.txt"
log "done"
