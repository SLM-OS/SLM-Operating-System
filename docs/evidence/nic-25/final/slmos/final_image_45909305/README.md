# Final image sanity run: 45909305 on jetson-nano-2 (UEFI-direct)

Date: 2026-12-01. Board: jetson-nano-2, booted UEFI-direct from the NVMe ESP
(BootOrder `0009,0001,...`, unchanged). Lab server: test-pc (192.168.4.136).

## Image

- File: `slmos.bin`, clean build of branch `nic-25/rtl8168-uefi` at `45909305`
- sha256 `42b3b2b27e739dca25c82a098dce9fbd4a966b8f17ae2e19a30dd68bdc88042a` (9193472 bytes)
- Banner: `SLM-OS v0.4.0 build 20261201101958 (45909305)`

## ESP (`/dev/nvme0n1p2`, `\EFI\SLMOS\SLMOS.efi`)

| | sha256 | fsck.vfat -n |
|---|---|---|
| As found | `c147e1a11af661268c418dee263f6af569a3c092f103ce24082d936d0515f45f` (9193472 bytes, Nov 30 23:51) | clean (6 files, 2276/130892 clusters) |
| After deploy (fresh read-only mount) | `42b3b2b27e739dca25c82a098dce9fbd4a966b8f17ae2e19a30dd68bdc88042a` | clean before and after the write |

Deployed with `BOOT=none scripts/jetson-uefi-deploy.sh 192.168.4.5 <slmos.bin>`
from SD Linux (reached through F11, "UEFI SD Device"; `/` on
`/dev/mmcblk0p1`), then `sync; reboot`. Output: `raw/deploy.txt`; independent
re-check: `raw/esp_after.txt`. No other ESP file, boot entry or BootOrder change.

## Boot (`raw/boot_console_slmos.txt`)

- `Boot source: UEFI-direct (EFI stub)`, `prerelocated flag: 2`
- `pcie-c8: link up: LTSSM 0x11 Gen1 x1, 100 ms after PERST# release`
- `net status`: eth0 192.168.4.93, DHCP bound at 46.83 s (boot clock); usb0 192.168.4.5
- test-pc ARP for 192.168.4.93: `3c:6d:66:b5:49:08` before and after (`raw/neigh.txt`)

## Sanity bench (eth0 192.168.4.93, driven from test-pc; `raw/bench.sh`)

| Test | Result |
|---|---|
| ping -c 200 -i 0.05 | 200/200, 0% loss, rtt min/avg/max/mdev 0.129/0.248/6.505/0.443 ms |
| iperf3 TCP 20 s, test-pc -> DUT | 941.5 Mbit/s received, 0 retransmits |
| iperf3 TCP 20 s, DUT -> test-pc (-R) | 940.6 Mbit/s, 0 retransmits |
| bulk 1 GiB to-DUT run 1 | 9.141 s, 939.7 Mbit/s, sha match |
| bulk 1 GiB to-DUT run 2 | 9.142 s, 939.6 Mbit/s, sha match |
| bulk 1 GiB to-DUT run 3 | 9.140 s, 939.9 Mbit/s, sha match |

Bulk used `docs/evidence/nic-25/tools/bulk_xfer.py` at this commit (sha256
`dc9a5009...`), copied to a private test-pc path and removed afterwards; source
file `/tmp/nic25_1g.bin` on test-pc (sha256 `eafc1e7e...`, reused read-only).

`rtl stats` / `rtl counters` before and after (`raw/counters_*.txt`): no
increment in any error counter (rx_errors, rx_crc_errors, rx_length_errors,
rx_dropped, rx_fifo_over, rx_desc_unavail, syserr, tx_err, tx_timeouts, resets,
rx_stalls, link_down_events, NIC tally tx/rx_errors, rx_missed, tx_aborted,
tx_underrun all 0; `transns 1` unchanged from boot). `rx_budget_stops` 0 -> 21
counts receive polls that ended on the per-poll budget (`rtl_dev_recv`), not an error.

The DUT iperf3 listener was started for the run and stopped afterwards; the
bulk store was freed.
