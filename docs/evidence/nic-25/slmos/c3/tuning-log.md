# C3 network bench and tuning log (jetson-nano-2, UEFI-direct)

Board: jetson-nano-2, SLM-OS booted UEFI-direct from the NVMe ESP
(`scripts/jetson-uefi-deploy.sh` flow with fsck.vfat -n and a fresh-mount
sha256 after each write). Server: test-pc (192.168.4.136, iperf3 3.16),
same switch as the Linux reference. DUT address: the RJ45 lease
192.168.4.93. Bench commands: `docs/evidence/nic-25/tools/net_bench.sh
192.168.4.93 docs/evidence/nic-25/slmos/c3/raw ping iperf bulk`, then the
`bulk_back` stage with `bulk send 192.168.4.136` typed on the DUT.

## RJ45-only path

Before the bench: `ifconfig usb0 down` on the DUT (releases usb0's lease,
takes the netif down, discards its frames). On the server, after flushing
both neighbour entries: `ip neigh show 192.168.4.93` →
`lladdr 3c:6d:66:b5:49:08 REACHABLE` (the RJ45 MAC); 192.168.4.5 (usb0's
former lease) → `INCOMPLETE`. DUT `net status` after the bench: usb0 RX 22
/ TX 6 frames over the whole session (boot-time DHCP before it was taken
down), eth0 RX 11.0 M / TX 13.7 M.

## Runs

| # | Kernel (slmos.bin sha256, first 16) | Change from previous | Result |
|---|---|---|---|
| 0 | 8aa51d7702818185 | C3 r1 + C2 r1 + C1 r2 merged (a78a4db6), no tuning | 10 s spot checks: TCP 949 / 949 Mbit/s (DUT-RX / DUT-TX), 0 retransmits; UDP -b 950M 950 / 950 Mbit/s, 0 % loss |
| 1 | 8ae5d30b0336488e | attach race fix, IP_DEFAULT_TTL 64, `ifconfig <if> down`, `net dhcpbench`, eth0 placeholder address made deterministic | ping TTL 64 (was 255). Full bench below |

No throughput tuning was needed: run 0 was already above every floor, so
no window, pbuf, ring, budget, wake-path or offload variable was changed
and no driver file was changed for throughput. Gigabit lwIP profile as
committed in C3 r1 (TCP window 128 x MSS with scale 3, send buffer 128 x
MSS, 256 pool pbufs, 2 MB heap, zero-copy tcp_write, SACK); RTL8168 rings
1024/1024, RX budget 64 frames per poll, MSI-X wake via
`net_driver_rx_wake()`; checksums in lwIP software.

## Full bench (run 1)

| Axis | Linux reference | SLM-OS | Floor |
|---|---|---|---|
| ping -c 1000 -i 0.05, loss | 0 % | 0 % | 0 % |
| ping RTT p50 / p99 / max | 0.530 / 0.543 / 0.591 ms | 0.106 / 0.169 / 0.177 ms | |
| iperf3 TCP DUT-RX 60 s | 941.4 Mbit/s, 0 retr | 949.3 Mbit/s, 0 retr | 847.3 |
| iperf3 TCP DUT-TX 60 s | 931.5 Mbit/s, 0 retr | 949.2 Mbit/s, 0 retr | 838.4 |
| iperf3 UDP -b 950M DUT-RX | 950.0 Mbit/s, 0 % | 950.0 Mbit/s, 0 % | 0 % loss |
| iperf3 UDP -b 950M DUT-TX | 926.0 Mbit/s, 0 % | 950.0 Mbit/s, 0 % | 0 % loss |
| 1 GiB to DUT | 9.127 s, sha match | 9.061 s (948.0 Mbit/s), sha match | match |
| 1 GiB from DUT | 9.172 s, sha match | 9.065 s (947.6 Mbit/s), sha match | match |
| DHCP x10 median | 0.235 s | 0.031 s | |
| NIC error counters after bench | 0 | 0 | 0 |

## Notes on definitions

- DHCP: `net dhcpbench eth0 10` on the DUT console. Each try releases the
  lease (`dhcp_release_and_stop`), waits 500 ms, then times from
  `dhcp_start()` (the DISCOVER leaves at once) to the bind seen by
  net_poll, on SLM-OS's own clock. The Linux figure is the wall time of
  `dhclient -1` from a released lease, which also includes the process
  start and dhclient's own pre-DISCOVER behaviour. The serial capture
  stopped at its match pattern inside the tenth line's address; all ten
  lines carried 192.168.4.93/24, written in full in `raw/dhcp_10.jsonl`.
- iperf3 UDP DUT-TX: SLM-OS paces to the client's `-b` per poll; the
  client counted 0 lost of 813,326 received.
- Retransmits for DUT-TX are sampled per poll from lwIP's RTO and
  fast-recovery state (lwIP keeps no per-connection total; see
  docs/networking.md).
- `raw/ip_link_after_bench.txt`: `rtl counters` (driver counters in the
  `ip -s -s link` layout plus the chip's tally block in the `ethtool -S`
  layout). The first tally dump of the session read tx_packets and
  rx_packets as 0 (the other fields were current); the file holds the next
  dump, in which they are current. The kernel now dumps twice (C3 block
  in eth_rtl8169.c).
- Checksum offload and scatter-gather were not needed to reach the floors.
  The net layer now has the scatter-gather interface (`send_sg`,
  `NET_TX_HELD`) and the per-netif checksum switch from
  `net_driver.features`; the descriptor side is C2's.
