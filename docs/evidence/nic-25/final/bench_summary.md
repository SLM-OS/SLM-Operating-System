# #25 final bench: SLM-OS vs Linux, interleaved, 3 runs each

jetson-nano-2, same RJ45, same switch port, same server (test-pc,
192.168.4.136, iperf3 3.16), same session (2026-11-30 night), run order
SLM-OS 1, Linux 1, SLM-OS 2, Linux 2, SLM-OS 3, Linux 3. SLM-OS image:
`build 20261201055007 (4accdac6)`, UEFI-direct (see `IMAGE.txt`). Linux:
stock L4T 36.4.7 from the SD card, Realtek r8168.

Method per run (drivers `tools/final_slmos_run.sh`, `tools/final_linux_run.sh`):

- RJ45 the only carrier: SLM-OS `ifconfig usb0 down`; Linux Wi-Fi off and
  the USB adapter unmanaged and down. Server ARP for 192.168.4.93 checked
  = 3c:6d:66:b5:49:08 before every run (`runN/raw/neigh.txt`).
- `tools/net_bench.sh 192.168.4.93 <run>/raw ping iperf bulk bulk_back`,
  driven from the server. 1 GiB source sha256 `eafc1e7e...8a4841`.
- Counters before and after (`counters_before.txt`, `counters_after.txt`):
  Linux `ip -s -s link show enP8p1s0; ethtool -S enP8p1s0`; SLM-OS
  `rtl counters` + `rtl stats`.
- DUT CPU, whole system, % of one CPU: Linux from `/proc/stat` sampled
  every 0.5 s on the DUT (`tools/cpusamp.sh`), reduced per test by
  `tools/cpu_window.py` over [start+3.5 s, start+61.5 s] of each 60 s test
  (inside the measured part, after the 2 s omit): all non-idle,
  non-iowait jiffies over all 6 CPUs divided by one CPU's wall jiffies.
  SLM-OS: iperf3 `remote_system` (scheduler running ticks over all CPUs
  over one CPU's wall ticks, whole test). Same normalisation; the windows
  differ by the omit period and the test edges.
- DHCP x10 on the wire, DISCOVER to ACK: SLM-OS `net dhcpbench eth0 10`
  on the serial console; Linux `tools/dhcp_wire_time.py enP8p1s0 10`
  (enP8p1s0 unmanaged for the step, control through the USB address).
- `make_bundle.py` on each run dir (`runN/bundle.json`); the table below
  by `SRC_SHA256=eafc1e7e... tools/final_summary.py final`.

## Floors (SLM-OS)

| Floor | Result |
|---|---|
| TCP >= 90% of Linux, DUT-RX | 941.5 vs 941.5 Mbit/s (100.0%), all 3 runs 941.5 |
| TCP >= 90% of Linux, DUT-TX | 940.6 vs 934.7 Mbit/s (100.6%), all 3 runs 940.6 |
| UDP 0% loss incl. omitted intervals | 0 lost in all 6 SLM-OS UDP tests (both ways, omitted intervals included). Linux: DUT-TX loses 3007-3107 datagrams in the omitted warm-up every run; DUT-RX 0.002-0.006% loss in the measured part |
| ping 0% loss | 0/1000 lost in all 3 runs (both OSes) |
| 1 GiB sha match | to-DUT and from-DUT match in all 3 runs (both OSes) |
| error counter deltas 0 | 0 on every error-type counter, all 3 runs (both OSes) |

All floors hold in all three SLM-OS runs.

## Findings worth a look

- 1 GiB to the DUT is the one axis where SLM-OS is slower: 889-923 Mbit/s
  (9.30-9.67 s) vs Linux 941 Mbit/s (9.126 s), 94.5% of Linux at the
  median. C3 iteration 3 measured 9.139 s (940 Mbit/s) on its image, so
  this image is slower on this axis; the DUT's own `bulk status` agrees
  (9664774 us in run 1, `slmos/run1/setup.txt`). iperf3 TCP DUT-RX on the
  same boots is 941.5, so the loss is in the bulk receive path (store and
  hash), not in the NIC or TCP. Cause not investigated in this session.
- SLM-OS run 1 ping: one reply at 8.87 ms (icmp_seq 2, the second request
  of the run); the other 999 are under 0.24 ms. Runs 2 and 3 max 0.234 and
  0.242 ms.
- DUT CPU: SLM-OS uses less whole-system CPU than Linux on TCP DUT-RX
  (77 vs 112% of one CPU), UDP DUT-RX (58 vs 116%) and UDP DUT-TX (28 vs
  124%), and the same on TCP DUT-TX (30 vs 30%). Linux has TSO/SG and
  checksum offload on; SLM-OS computes TCP/UDP checksums in software.
- Server CPU split check: test-pc `host_system` is non-trivial and equal
  for both OSes where the server receives (TCP DUT-TX 9.3%, UDP DUT-TX
  28%) and for TCP DUT-RX (4-5%). For UDP DUT-RX (server sends) it reads
  ~0 in 2 of 3 SLM-OS runs and 1 of 3 Linux runs (0.048, 87.2, 0 vs
  0.002, 22.2, 25.1): iperf3's sender-side UDP CPU figure is unreliable on
  this host and is not used for any comparison.
- Linux ping p50 varies between runs (0.346, 0.235, 0.335 ms); SLM-OS is
  0.208-0.214 in every run.
- `runN/bundle.json` shows `dhcp_lease_s` missing: make_bundle.py reads
  `dhcp_10.jsonl`; the on-the-wire figures are in `dhcp_10_wire.jsonl` and
  in the table below.

## Table

| Axis | SLM-OS median [min .. max] | Linux median [min .. max] |
|---|---|---|
| iperf3 TCP DUT-RX, Mbit/s | 941.5 [941.5 .. 941.5] | 941.5 [941.5 .. 941.5] |
| iperf3 TCP DUT-TX, Mbit/s | 940.6 [940.6 .. 940.6] | 934.7 [932.6 .. 935.9] |
| TCP DUT-RX retransmits | 0 [0 .. 0] | 0 [0 .. 0] |
| TCP DUT-TX retransmits | 0 [0 .. 0] | 0 [0 .. 0] |
| iperf3 UDP DUT-RX, Mbit/s | 950.0 [950.0 .. 950.0] | 950.0 [950.0 .. 950.0] |
| iperf3 UDP DUT-TX, Mbit/s | 950.0 [950.0 .. 950.0] | 926.7 [926.7 .. 927.4] |
| UDP DUT-RX loss, % | 0 [0 .. 0] | 0.004 [0.002 .. 0.006] |
| UDP DUT-TX loss, % | 0 [0 .. 0] | 0 [0 .. 0] |
| UDP DUT-RX omitted-interval lost datagrams | 0 [0 .. 0] | 0 [0 .. 0] |
| UDP DUT-TX omitted-interval lost datagrams | 0 [0 .. 0] | 3018 [3007 .. 3107] |
| UDP DUT-RX jitter, ms | 0.012 [0.011 .. 0.02] | 0.015 [0.011 .. 0.02] |
| UDP DUT-TX jitter, ms | 0.017 [0.016 .. 0.019] | 0.013 [0.011 .. 0.014] |
| ping loss (1000 at 20/s), % | 0 [0 .. 0] | 0 [0 .. 0] |
| ping RTT p50, ms | 0.213 [0.208 .. 0.214] | 0.335 [0.235 .. 0.346] |
| ping RTT p99, ms | 0.229 [0.227 .. 0.231] | 0.542 [0.272 .. 0.543] |
| ping RTT max, ms | 0.242 [0.234 .. 8.87] | 0.601 [0.291 .. 0.682] |
| 1 GiB to DUT, s | 9.656 [9.304 .. 9.665] | 9.126 [9.126 .. 9.126] |
| 1 GiB from DUT, s | 9.144 [9.143 .. 9.144] | 9.128 [9.128 .. 9.134] |
| 1 GiB to DUT, Mbit/s | 889.6 [888.7 .. 923.3] | 941.3 [941.2 .. 941.3] |
| 1 GiB from DUT, Mbit/s | 939.4 [939.4 .. 939.5] | 941.1 [940.4 .. 941.1] |
| DHCP on the wire, median of 10, s | 0.033 [0.032 .. 0.034] | 0.037 [0.034 .. 0.041] |
| DHCP on the wire, max of 10, s | 0.052 [0.052 .. 0.057] | 0.042 [0.041 .. 0.064] |
| DUT whole-system CPU during tcp_dut_rx, % of one CPU | 77.2 [76.9 .. 77.7] | 112.2 [109.8 .. 113.1] |
| DUT whole-system CPU during tcp_dut_tx, % of one CPU | 30.4 [29.4 .. 31.2] | 29.7 [29.7 .. 29.8] |
| DUT whole-system CPU during udp_dut_rx, % of one CPU | 57.7 [57.5 .. 61.5] | 116.0 [113.7 .. 116.2] |
| DUT whole-system CPU during udp_dut_tx, % of one CPU | 27.5 [27.2 .. 29.2] | 124.1 [123.5 .. 126.1] |
| server (test-pc) iperf3 host_system during tcp_dut_rx, % | 4.876 [4.637 .. 5.239] | 4.055 [3.516 .. 4.197] |
| server (test-pc) iperf3 host_system during tcp_dut_tx, % | 9.328 [9.28 .. 9.36] | 9.327 [9.255 .. 9.42] |
| server (test-pc) iperf3 host_system during udp_dut_rx, % | 0.048 [0 .. 87.2] | 22.2 [0.002 .. 25.1] |
| server (test-pc) iperf3 host_system during udp_dut_tx, % | 28.4 [28.1 .. 28.7] | 27.9 [27.9 .. 28.1] |

Per-run values:

- iperf3 TCP DUT-RX, Mbit/s: SLM-OS ['941.5', '941.5', '941.5']; Linux ['941.5', '941.5', '941.5']
- iperf3 TCP DUT-TX, Mbit/s: SLM-OS ['940.6', '940.6', '940.6']; Linux ['934.7', '935.9', '932.6']
- TCP DUT-RX retransmits: SLM-OS ['0', '0', '0']; Linux ['0', '0', '0']
- TCP DUT-TX retransmits: SLM-OS ['0', '0', '0']; Linux ['0', '0', '0']
- iperf3 UDP DUT-RX, Mbit/s: SLM-OS ['950.0', '950.0', '950.0']; Linux ['950.0', '950.0', '950.0']
- iperf3 UDP DUT-TX, Mbit/s: SLM-OS ['950.0', '950.0', '950.0']; Linux ['926.7', '927.4', '926.7']
- UDP DUT-RX loss, %: SLM-OS ['0', '0', '0']; Linux ['0.004', '0.006', '0.002']
- UDP DUT-TX loss, %: SLM-OS ['0', '0', '0']; Linux ['0', '0', '0']
- UDP DUT-RX omitted-interval lost datagrams: SLM-OS ['0', '0', '0']; Linux ['0', '0', '0']
- UDP DUT-TX omitted-interval lost datagrams: SLM-OS ['0', '0', '0']; Linux ['3007', '3107', '3018']
- UDP DUT-RX jitter, ms: SLM-OS ['0.011', '0.02', '0.012']; Linux ['0.011', '0.015', '0.02']
- UDP DUT-TX jitter, ms: SLM-OS ['0.017', '0.016', '0.019']; Linux ['0.014', '0.013', '0.011']
- ping loss (1000 at 20/s), %: SLM-OS ['0', '0', '0']; Linux ['0', '0', '0']
- ping RTT p50, ms: SLM-OS ['0.208', '0.214', '0.213']; Linux ['0.346', '0.235', '0.335']
- ping RTT p99, ms: SLM-OS ['0.227', '0.229', '0.231']; Linux ['0.543', '0.272', '0.542']
- ping RTT max, ms: SLM-OS ['8.87', '0.234', '0.242']; Linux ['0.682', '0.291', '0.601']
- 1 GiB to DUT, s: SLM-OS ['9.665', '9.656', '9.304']; Linux ['9.126', '9.126', '9.126']
- 1 GiB from DUT, s: SLM-OS ['9.143', '9.144', '9.144']; Linux ['9.128', '9.128', '9.134']
- 1 GiB to DUT, Mbit/s: SLM-OS ['888.7', '889.6', '923.3']; Linux ['941.3', '941.3', '941.2']
- 1 GiB from DUT, Mbit/s: SLM-OS ['939.5', '939.4', '939.4']; Linux ['941.1', '941.1', '940.4']
- DHCP on the wire, median of 10, s: SLM-OS ['0.033', '0.032', '0.034']; Linux ['0.037', '0.041', '0.034']
- DHCP on the wire, max of 10, s: SLM-OS ['0.057', '0.052', '0.052']; Linux ['0.041', '0.064', '0.042']
- DUT whole-system CPU during tcp_dut_rx, % of one CPU: SLM-OS ['76.9', '77.2', '77.7']; Linux ['113.1', '109.8', '112.2']
- DUT whole-system CPU during tcp_dut_tx, % of one CPU: SLM-OS ['31.2', '29.4', '30.4']; Linux ['29.7', '29.7', '29.8']
- DUT whole-system CPU during udp_dut_rx, % of one CPU: SLM-OS ['57.7', '61.5', '57.5']; Linux ['116.0', '113.7', '116.2']
- DUT whole-system CPU during udp_dut_tx, % of one CPU: SLM-OS ['27.2', '27.5', '29.2']; Linux ['126.1', '123.5', '124.1']
- server (test-pc) iperf3 host_system during tcp_dut_rx, %: SLM-OS ['4.876', '4.637', '5.239']; Linux ['4.055', '3.516', '4.197']
- server (test-pc) iperf3 host_system during tcp_dut_tx, %: SLM-OS ['9.36', '9.328', '9.28']; Linux ['9.42', '9.255', '9.327']
- server (test-pc) iperf3 host_system during udp_dut_rx, %: SLM-OS ['0.048', '87.2', '0']; Linux ['0.002', '22.2', '25.1']
- server (test-pc) iperf3 host_system during udp_dut_tx, %: SLM-OS ['28.7', '28.4', '28.1']; Linux ['27.9', '27.9', '28.1']

1 GiB sha match per run: SLM-OS to [True, True, True] from [True, True, True]; Linux to [True, True, True] from [True, True, True]

Counter deltas (after - before), error-type counters that moved:

- slmos run1: packets {'stat.rx_packets': 11081318, 'stat.tx_packets': 13836972}; moved error-type counters: none
- slmos run2: packets {'stat.rx_packets': 11079199, 'stat.tx_packets': 13837173}; moved error-type counters: none
- slmos run3: packets {'stat.rx_packets': 11078501, 'stat.tx_packets': 13837058}; moved error-type counters: none
- linux run1: packets {'stat.rx_packets': 11063762, 'stat.tx_packets': 12192966}; moved error-type counters: none
- linux run2: packets {'stat.rx_packets': 11063926, 'stat.tx_packets': 12160002}; moved error-type counters: none
- linux run3: packets {'stat.rx_packets': 11063414, 'stat.tx_packets': 12211591}; moved error-type counters: none
