#!/bin/bash
# c2_final_capture.sh - #25 C2 (RTL8168 driver) evidence set on a running
# SLM-OS image, driven from the dev host. The shell commands go over the
# DUT's usb0 TCP shell (eth0 flaps and renegotiates during the run); the
# traffic goes from the lab server (test-pc) to the DUT's RJ45 address.
#
# Usage:
#   docs/evidence/nic-25/tools/c2_final_capture.sh <dut-usb0-ip> <dut-eth0-ip> <out-dir>
#   e.g. ... 192.168.4.5 192.168.4.93 docs/evidence/nic-25/slmos/c2
# Environment: SRV (default root@192.168.4.136), IFACE (server NIC on the
# DUT's LAN, default enp3s0). Needs passwordless ssh to SRV and root there
# (AF_PACKET for the VLAN frames). Nothing is configured on SRV: the VLAN
# frames are tagged by c2_vlan_test.py itself.
#
# Steps (about 6 min): rtl dump (registers, PHY with BMSR/ANER read twice,
# MMD, EEE, ERI 0x1E0, ethtool, status, stats) split into <out-dir>/raw;
# counters snapshot; ping_1000; iperf3 TCP 60 s each way with a counters
# snapshot after each (rtl stats: rx_crc_errors, rx_errors, rx_err/tx_err
# interrupts; rtl counters; EPHY_RXER_NUM = BAR2 0x7C); VLAN 5 (no reply
# expected) and VID 0 priority-tagged (replies expected) ARP + ICMP with
# rx_vlan_dropped around each; 3 x `rtl linkflap 3000`; link checks at
# 100/full and 10/full (`rtl speed`, 200 pings each, errors), then
# `rtl speed auto` back to 1000/full; the bundle with its notes.
set -u
T=$(cd "$(dirname "$0")" && pwd)
USB=${1:?usage: $0 <dut-usb0-ip> <dut-eth0-ip> <out-dir>}
ETH=${2:?usage}
OUT=${3:?usage}
SRV=${SRV:-root@192.168.4.136}
IF=${IFACE:-enp3s0}
R="$OUT/raw"
mkdir -p "$R"
SSH=(ssh -o BatchMode=yes -o ConnectTimeout=5 "$SRV")

dsh() { python3 -I "$T/c2_tsh.py" "$USB" "$@"; }
log() { echo "[c2] $*" >&2; }

counters() {  # <label>
    {
        echo "### $1 @$(date -u +%FT%TZ)"
        dsh "rtl stats" | grep -E '^(rx_|tx_|irqs|link_|resets)'
        dsh "rtl regs" | grep -E '^RTL_7C '
        dsh "rtl counters" | grep -E -i 'err|crc|drop|abort|underrun|miss|fifo'
    } >> "$R/c2_counters.txt"
}

wait_link() {  # <mbps>: until `rtl status` shows that speed, full duplex, carrier on (40 s)
    # Polls every 2 s: each dsh is a new shell session, and every session
    # close leaks one PBUF_POOL buffer until #1107 is fixed.
    for _ in $(seq 1 20); do
        if dsh "rtl status" | grep -q "link:      up $1 Mb/s full duplex.*carrier on"; then
            return 0
        fi
        sleep 2
    done
    return 1
}

# Restore autonegotiation if the script stops while a forced speed is set.
SPEED_SET=0
restore_speed() {
    if [ "$SPEED_SET" = 1 ]; then
        dsh "rtl speed auto" >/dev/null 2>&1 || true
    fi
}
trap restore_speed EXIT

: > "$R/c2_counters.txt"
log "rtl dump"
dsh "rtl dump" > "$OUT/dump.log"
python3 -I "$T/c2_capture.py" split "$OUT/dump.log" "$OUT"
DUT_MAC=$(grep -m1 '^mac:' "$R/rtl_status.txt" | awk '{print $2}')
if [ -z "$DUT_MAC" ]; then
    echo "[c2] no 'mac:' line in rtl_status.txt; cannot address tagged frames" >&2
    exit 1
fi

log "ping_1000"
counters "start"
"$T/net_bench.sh" "$ETH" "$R" ping
counters "after ping_1000"

log "iperf3 TCP 60 s each way"
dsh "iperf3d start" > /dev/null
"${SSH[@]}" "iperf3 -c $ETH -t 60 -O 2 -J -R" > "$R/iperf3_tcp_dut_tx.json"
counters "after iperf3 TCP DUT-TX 60 s"
sleep 3
"${SSH[@]}" "iperf3 -c $ETH -t 60 -O 2 -J" > "$R/iperf3_tcp_dut_rx.json"
counters "after iperf3 TCP DUT-RX 60 s"

log "VLAN 5 and VID 0"
SRC=$("${SSH[@]}" "ip -4 -o addr show dev $IF | awk '{print \$4}' | cut -d/ -f1 | head -1")
{
    for vid in 5 0; do
        echo "### vid $vid"
        dsh "rtl stats" | grep -o 'rx_vlan_dropped [0-9]*' | sed 's/^/before: /'
        # Streamed over stdin and run isolated (-I): no file in the server's
        # world-writable /tmp, and no module search in it, as root.
        "${SSH[@]}" "DUT_MAC=$DUT_MAC python3 -I - $IF $ETH $SRC $vid 5" < "$T/c2_vlan_test.py"
        dsh "rtl stats" | grep -o 'rx_vlan_dropped [0-9]*' | sed 's/^/after: /'
    done
} > "$R/vlan_tests.txt" 2>&1

log "3 x rtl linkflap 3000"
: > "$R/linkflap_final.txt"
for i in 1 2 3; do
    dsh "rtl linkflap 3000" | grep -v '^$' >> "$R/linkflap_final.txt"
    sleep 3
done

log "link checks at 100/full and 10/full"
: > "$R/speed_checks.txt"
for m in 100 10; do
    {
        echo "### rtl speed $m"
        SPEED_SET=1
        dsh "rtl speed $m" | grep 'rtl:'
        if wait_link "$m"; then echo "link up $m/full"; else echo "link NOT up at $m/full"; fi
        sleep 2
        "${SSH[@]}" "ping -c 200 -i 0.05 -W 1 $ETH" | tail -2
        dsh "rtl status" | grep -E '^(chip|link)'
        dsh "rtl stats" | grep -E '^(rx_|tx_|irqs|resets)'
    } >> "$R/speed_checks.txt" 2>&1
done
{
    echo "### rtl speed auto"
    dsh "rtl speed auto" | grep 'rtl:'
    SPEED_SET=0
    if wait_link 1000; then echo "link up 1000/full"; else echo "link NOT up at 1000/full"; fi
} >> "$R/speed_checks.txt" 2>&1
sleep 3
counters "end"

log "bundle"
CPU=$(python3 -I - "$R" <<'PY'
import json, sys
r = sys.argv[1]
out = []
for f, k in (('tx', 'sum_sent'), ('rx', 'sum_received')):
    e = json.load(open('%s/iperf3_tcp_dut_%s.json' % (r, f)))['end']
    out.append('DUT-%s %.1f Mbit/s at %.1f %%' % (f.upper(), e[k]['bits_per_second'] / 1e6,
                                                  e['cpu_utilization_percent']['remote_total']))
print(', '.join(out))
PY
)
# Source tree the capture was taken from; the deployed image's boot banner
# ("build <stamp> (<sha>)") must show the same SHA.
IMG="dev tree $(git -C "$T" rev-parse --short HEAD)$(git -C "$T" diff --quiet || echo '-dirty')"
python3 -I "$T/c2_capture.py" bundle "$R" "$OUT/bundle.json" \
 "--note=source=captured $(date -u +%F) by c2_final_capture.sh from the running image ($IMG; check against the boot banner); per-step raw files: c2_counters, vlan_tests, linkflap_final, speed_checks" \
 "--note=intr_mask=0x013F = r8168's 0x0115 (RxOK, TxOK, RxDescUnavail, SWInt) plus LinkChg (interrupt-driven link handling: TX stops at once on link loss; the 100 ms PHYstatus poll stays as backstop) and RxErr/TxErr (mainline r8169's NAPI event set, error completions processed and counted at once). rtl stats counts both (rx_err, tx_err on the irqs line); c2_counters.txt shows them across ping_1000 and both iperf3 runs" \
 "--note=phy_reg26_bit1=PHY reg 26 on page 0 is OCP 0xA434, Realtek's PHYSR (Linux realtek_main.c RTL_VND2_PHYSR: duplex bit 3, speed bits 5:4 and 10:9, master bit 11). Bit 1 is not defined in r8168 8.053, mainline r8169 or the Linux Realtek PHY driver; r8168's MDI/MDI-X status bit 1 is in page 0xA43 reg 0x1A, a different register (OCP 0xA444), which rtl ethtool reads for MDI-X. Reg 26 is a status register; its bit 1 has read 0 and 1 on both SLM-OS and Linux across captures" \
 "--note=wol=Supports Wake-on: d, Wake-on: d: SLM-OS has no suspend or shutdown path that keeps the NIC in D3 with PME, so it configures no wake; the open disarms what firmware armed (Config3 LinkUp/Magic, Config5 UWF/MWF/BWF, ERI 0xDE bit 0) and Wake-on is decoded from those registers. Linux reports pumbg / g" \
 "--note=rx_vlan=rx-vlan-offload on [fixed]: CPlusCmd 0x2061 as Linux, the NIC strips 802.1Q tags; frames with VID != 0 are dropped and counted (rx_vlan_dropped), priority-tagged frames (VID 0) are delivered (vlan_tests.txt: VID 5 no replies, VID 0 replies)" \
 "--note=tx_vlan_offload=off [fixed]: lwIP is built without VLAN tagging (ETHARP_SUPPORT_VLAN 0)" \
 "--note=ipv6=lwIP is IPv4-only (LWIP_IPV6 0): tx-checksum-ipv6 off [fixed]; the descriptor IPv6 checksum path is compiled and host-tested but unused" \
 "--note=scatter_gather=off [fixed]: implemented and host-tested but not advertised (RTL_TX_SG 0): measured slower without TSO (712 vs 940.6 Mbit/s TCP DUT-TX); #1302" \
 "--note=tcp_segmentation_offload=off [fixed]: lwIP builds no segment larger than the MSS" \
 "--note=cpu_per_byte=$CPU of one CPU (iperf3 remote_total: scheduler running ticks over all CPUs, net_pump polling included); Linux 931.4 Mbit/s at 3.1 % and 941.4 at 21.6 % (iperf3 process time only, TSO/SG on)" \
 "--note=ping_latency=EEE is enabled to match r8168 (enabled - active, Tx LPI 12 us); the LPI wake costs about 0.1 ms per ping (about 0.106 ms average with EEE off, measured in an earlier round)" \
 "--note=reg_0x7c=0x7C is EPHY_RXER_NUM (r8168.h), the PCIe EPHY receive-error counter, written only to clear it (METHOD_11): a counter, not configuration; c2_counters.txt has it before and after each run" \
 "--note=phy_dump=BMSR (1) and ANER (6) are read twice and the second read reported (latched bits); Linux's single BMSR read is current because phylib polls BMSR; nothing in Linux's PHY path reads ANER, so why its single ANER read shows page-received clear is not established. Regs 27/28 are the PHY OCP address/data window (last indirect access)" \
 "--note=phy_ram_code=see phy_rom_vs_ram.txt (5 power-cycled boots with ROM code vs 5 warm reboots with r8168's RAM code: no axis worse with ROM code); #1301" \
 "--note=link_flap=linkflap_final.txt: 3 x rtl linkflap 3000 on this image; linkflap*.txt from the fix's session (before/after)"
log "done: $OUT/bundle.json, raw files in $R"
