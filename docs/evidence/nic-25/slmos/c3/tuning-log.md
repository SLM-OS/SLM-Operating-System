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

## Iteration 3 (2026-11-30): timestamps, 1 MiB window, pump cadence

Tree: `nic-25/rtl8168-uefi` at f158059f plus the C3 r3 changes. Image
`slmos.bin` sha256 `404ae3eef9be36a5…` for every measurement below,
deployed with `BOOT=none scripts/jetson-uefi-deploy.sh` (fsck clean before
and after, fresh-mount sha256) and booted by the persistent UEFI-direct
default. Setup as in iteration 2 (`ifconfig usb0 down`; server ARP for
192.168.4.93 = `3c:6d:66:b5:49:08` REACHABLE, 192.168.4.5 INCOMPLETE).

### What changed since iteration 2 (code, one image)

- RFC 7323 timestamps on, with PAWS (SLM-OS patch in lwIP's tcp_in.c).
  Negotiated with test-pc's Linux: both SYNs carry TS, iperf3 reports MSS
  1448 (`raw/iperf3_tcp_dut_*.json` start.tcp_mss_default,
  `raw/tcp_dut_tx_server_view.txt` syn_options).
- Receive window and send buffer 1,051,200 B, window scale 5 (test-pc's
  `ss` shows snd_wnd 1051008 toward the DUT).
- iperf3 CPU utilisation from the scheduler tick accounting.
- C2's driver (merged): scatter-gather off, RX checksum offload
  IP-header only.

### net_pump cadence A/B (same boot, `net pump poll|wake`, 20 s each)

| Mode | ping p50 / p99 (400 x 50 ms) | TCP RX | TCP TX | UDP RX | UDP TX |
|---|---|---|---|---|---|
| poll | 0.214 / 0.232 ms | 941.5, CPU 78.6 % | 940.6, CPU 33.3 % | 950.0 0 % loss, CPU 57.6 % | 950.0 0 % loss, CPU 26.3 % |
| wake | 0.213 / 0.232 ms | 941.5, CPU 77.6 % | 940.6, CPU 32.5 % | 950.0 0 % loss, CPU 61.3 % | 950.0 0 % loss, CPU 73.6 % |

(Mbit/s; CPU = iperf3 remote_total, percent of one CPU; raw in
`pump_ab/{poll,wake}/`.) In both modes the pump already sleeps until the
MSI-X wake whenever a poll found no work: over the A/B the counters read
16.1 M yields, 6.2 M sleeps and 6.6 M interrupt wakes. "wake" (re-poll
only after RX) changes nothing for TCP and is worse for the UDP sender,
whose fast-poll requests make the pump spin; "poll" (re-poll after any RX
or TX, sleep after an idle poll) stays the default. Conclusion: the CPU
figure is per-packet work (two RX copies, a DMA invalidate per buffer,
software TCP/UDP checksums since RX offload is IP-header only), not idle
spinning.

How much of the gap to Linux (TCP RX 77 % vs 21.6 %, TX 30 % vs 3.1 %) is
accounting: SLM-OS reports every non-idle tick on every CPU during the
test (net_pump, IRQ time inside it, the shell), i.e. whole-system busy
time; iperf3 on Linux reports only the iperf3 process's user+system time,
which excludes softirq RX/TX processing run outside the process context
and all interrupt time. A like-for-like Linux figure is the whole-system
busy fraction (/proc/stat over the run); it was not captured in the Linux
reference.

### Full bench (net_bench.sh, poll mode)

| Axis | Linux | SLM-OS r2 | SLM-OS r3 |
|---|---|---|---|
| ping loss, p50 / p99 / max | 0 %, 0.530 / 0.543 / 0.591 | 0 %, 0.106 / 0.169 / 0.177 | 0 %, 0.212 / 0.230 / 0.266 ms |
| TCP DUT-RX 60 s | 941.4 | 949.3 | 941.5 Mbit/s, 0 retr |
| TCP DUT-TX 60 s | 931.5 | 949.2 | 940.6 Mbit/s, 0 retr |
| UDP -b 950M DUT-RX | 950.0, 0 % | 950.0, 0 % | 950.0, 0 % |
| UDP -b 950M DUT-TX | 926.0, 0 % | 950.0, 0 % | 950.0, 0 % |
| iperf3 CPU (remote), TCP RX / TX / UDP RX / TX | 21.6 / 3.1 / – / – | – | 76.9 / 30.1 / 59.4 / 28.1 % |
| 1 GiB to / from DUT | 9.127 / 9.172 s | 9.061 / 9.065 s | 9.139 / 9.185 s, sha match both |
| DHCP DISCOVER->ACK median (wire) | 0.036 s | – | 0.032 s |
| NIC error counters | 0 | 0 | 0 |

TCP is now 941.5 / 940.6 (r2 949 / 949): with timestamps each segment
carries 12 option bytes, 1448 instead of 1460 payload bytes, 0.8 % less
goodput at the same wire rate; Linux has the same overhead. Ping p50 rose
from 0.106 to 0.212 ms between r2 and r3 on both pump modes, so it is
not the pump; r3 also carries C2's driver changes (TX-stall fix, SG off,
RX checksum offload IP-only) and C1's boot changes, not separated here.

### Server-side view of DUT-TX retransmits

`raw/tcp_dut_tx_server_view.txt`: 20 s `-R` run; header capture on
test-pc (tcpdump -B 512 MiB, 0 dropped by kernel; GRO coalesces segments
so the count is of coalesced packets) shows 0 retransmitted segments;
iperf3's DUT-reported retransmits 0; `ss -tin` samples on the receiver
show no out-of-order receipt (no rcv_ooopack field).

### 5 ms added RTT (netem on test-pc's egress, removed afterwards)

`raw/netem5ms_ping.txt`: RTT 5.20 ms avg while applied; qdisc after
removal back to the default fq_codel. iperf3 -t 20: DUT-RX 941.5 Mbit/s,
DUT-TX 940.6 Mbit/s, 0 retransmits both ways
(`raw/iperf3_tcp_dut_{rx,tx}_netem5ms.json`). The 1 MiB window covers the
625 KB bandwidth-delay product.

### DHCP x10, per phase

`raw/dhcp_10_wire.jsonl` (also written as `dhcp_10.jsonl` for
make_bundle): DISCOVER->ACK median 0.032 s (0.030-0.047). Per try the
OFFER comes 5-6 ms after the DISCOVER, the REQUEST goes 1-6 us after the
OFFER, and the ACK takes 25-41 ms after the REQUEST: the outlier (try 2,
46.9 ms) is all in the server's REQUEST->ACK time.

### Counters

`raw/ip_link_after_bench.txt`: driver and tally views read 49 us apart;
RX 20,379,031 and TX 29,200,843 in both. All error counters 0.

### Final image

After the measurements: `slmos.bin` sha256 `e50be06a150fc9cd…`, the same
code with `net_pump` defaulting to poll (the A/B ran on 404ae3ee with
`net pump poll` set at run time). Sanity on it: TCP 940 / 940 Mbit/s
(5 s each way), ping 20 x 50 ms avg 0.208 ms.

## Iteration 5: bulk to-DUT regression (9.66 s vs 9.14 s)

Board jetson-nano-2, UEFI-direct, CPUs at 1728 MHz, eth0 only
(`ifconfig usb0 down`), 1 GiB `bulk_xfer.py send` from test-pc.

### What it was not

Every DUT-side change was measured on its own, 3-5 runs each:

| change (run-time switch) | runs (s) | CPU 0 |
|---|---|---|
| baseline: copy RX, lwIP checksum, byte memcpy | 9.15 9.66 9.59 | 83-87% |
| direct RX + fast checksum + fast copy | 9.14 9.17 9.56 | ~70% |
| direct RX + fast checksum, byte copy | 9.57 9.50 9.14 | ~70% |
| hasher busy-polls instead of `sleep_ms(1)` (dropped) | 9.50 9.42 9.40 9.14 9.48 | ~68% |
| ACK stretching, 16 MSS (dropped) | 9.24 9.14 9.34 9.16 | n/a |

Every configuration was bimodal: some runs at 9.13-9.17 s, the rest at
9.3-9.7 s. Lower CPU 0 did not move the split, so the DUT's CPU was not
the limit.

### Captures (test-pc side, `tcpdump -s 80`)

The DUT's receive window was always 1,051,200 B, and no run had any
retransmissions. In slow runs the sender's data stream stopped for
about 2 ms (median 2.02 ms) every 9.44 ms, which is one stop per 1 MiB
`sendall()` chunk at 888 Mbit/s. That made 717 stops over 1-8 s. The
DUT's ACK stream showed matching 0.59 ms gaps, because no data arrived
during them. A fast run had 8 sender stops over 1 s. So the sender
stalled while the receiver had window open: the regression was on the
sending side.

### Cause

`bulk_xfer.py` set `SO_SNDBUF` to 4 MiB. test-pc has
`net.core.wmem_max = 212992`, which clamps that to a ~416 KB send buffer,
and an explicit `SO_SNDBUF` also turns off autotuning (`tcp_wmem` max
4 MiB). Between two `sendall()` calls the sender reads 1 MiB and hashes
it (0.5 ms at its CPU's speed under the "powersave" governor, more when
it has to wake up). With 416 KB buffered (3.5 ms at line rate), that
sometimes drained the socket. test-pc has rebooted twice since iteration
3 (2026-11-30 10:28 and 10:45). A raised `wmem_max` from before would not
survive a reboot, which would explain why iteration 3 got 9.139 s with the
same tool. That is an inference: no record of the earlier sysctl exists.

Same image, same DUT state, without captures
(`final/slmos/bulk_fix/sndbuf_ab.txt`):

| sender | runs (s) |
|---|---|
| tool as committed (`SO_SNDBUF` 4 MiB, clamped) | 9.178 9.607 9.490 |
| `SO_SNDBUFFORCE` 4 MiB (root) | 9.129 9.128 9.129 9.129 |
| no `SO_SNDBUF` (autotuning) | 9.129 9.128 9.129 |

The fix is in the tool: `SO_SNDBUF` is no longer set. The Linux
reference's 9.13 s was taken with the old tool. A Linux receiver
acknowledges GRO-coalesced bursts, so it sends far fewer ACKs and wakes
the sender less often, which may have masked the clamp there. Rerunning
the Linux to-DUT axis with the new tool keeps the comparison fair.

### Kept on the DUT

Direct RX into pool pbufs, `slm_chksum` and `slm_memcpy` stay. They cost
nothing in throughput and save about 15 points of CPU 0. The hasher
cadence and ACK stretching were reverted: neither changed the split, and
ACK stretching did not even lower the ACK count (empty polls between
frames flushed the delayed ACKs at about one per two segments).

### Final image (c147e1a1, clean build of a47d65ec), `final/slmos/bulk_fix/`

| axis | run 1 | run 2 | run 3 | Linux |
|---|---|---|---|---|
| to-DUT 1 GiB (s) | 9.145 | 9.147 | 9.140 | 9.127 |
| from-DUT 1 GiB (s) | 9.143 | 9.142 | 9.142 | n/a |

All sha256 matched. CPU 0 was 70-72.5% during the receives
(`run*/bulk_status_cpu.txt`). iperf3 TCP over 20 s: DUT-RX 941.5 and
DUT-TX 940.6 Mbit/s, 0 retransmits. UDP at 950M over 20 s: 0% loss both
ways, jitter 0.012 and 0.017 ms. Ping from test-pc, 20 at 50 ms
intervals: 0.209 ms avg. The to-DUT runs here (9.140-9.147 s) are
0.15% slower than the 9.128 s of the sender A/B. That A/B ran on image
06747b6b, which had ACK stretching on; this difference was not
investigated further.

### Linux rerun with the fixed tool

`linux-reference/raw/bulk_fixed_tool/`: 9.320 s median over 10 to-DUT
runs (one run at 9.134 s), from-DUT 9.143 s. The same boot's old-tool A/B
gave 9.327 s against 9.320 s, so on that boot the Linux receiver, not the
sender, set the time, and 9.127 s was not reproduced. Linux to-DUT is
therefore a range by boot, 9.127-9.320 s. 9.127 s stays the bar, and
SLM-OS's 9.140-9.147 s is about 0.2 % behind that best case (+0.15 to +0.22 %).
