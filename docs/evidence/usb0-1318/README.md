# #1318: usb0 throughput after UEFI-direct boot

All runs on jetson-nano-2, 2026-12-03 (UTC), board-side iperf3 server
`iperf3d`, client iperf3 on **test-pc** (192.168.4.136, wired 1 GbE, enp3s0
at 1000 Mb/s, same lab segment). Method: `bench.sh` in this directory,
TCP, 10 s per run, 3 runs per direction, `-R` for board->host. Numbers are
the receiver's rate (`end.sum_received`) in Mbit/s; the table gives the
median and the three runs. "rx" = host->board (board receives), "tx" =
board->host.

## Step 1 baseline (before the fix)

Same build for both paths: fa327e15 (`make kernel PLATFORM=JETSON_ORIN_NANO
NET_SSHD=ON`, slmos.bin 3cb5de26b7d29d0b, slmos.elf 1c671bd1c591773b).
UEFI-direct was booted as a session image, kexec through `slmos-kexec`
from SD Linux.

| Path | usb0 rx | usb0 tx | eth0 rx | eth0 tx |
|---|---|---|---|---|
| UEFI-direct | **40.8** (40.8 / 30.7 / 129.8) | **3.6** (3.6 / 3.6 / 3.6) | 941.3 | 940.4 |
| kexec | **292.0** (292.0 / 294.2 / 88.7) | **4.0** (4.0 / 4.0 / 4.3) | n/a (RJ45 refused after kexec) | n/a |

usb0 rx retransmits per run: UEFI 812 / 726 / 2199, kexec 6571 / 4225 / 2948.
The low runs are RTO collapses (per-second rates 3-5 Mbit/s after a loss
burst); kexec run 3 collapsed the same way. tx: 0 retransmits, paced.

### USB state on each path (same on both)

| Item | UEFI-direct | kexec |
|---|---|---|
| Adapter | RTL8153 0bda:8153, CDC-ECM config 2 | same |
| Link | USB2 high-speed (slot speed 3), hub 0bda:5489 port 3, root port 6 | same |
| xHCI attach | `attach_state=FRESH` (cold enumeration) | `attach_state=FRESH` |
| Endpoints | bulk IN 0x81 mps 512, bulk OUT 0x02 mps 512, int IN 0x83 mps 16 bInterval 8 | same |
| Transfer rings | 64 TRBs per endpoint, event ring 64 TRBs | same |
| URBs in flight | 4 bulk IN, up to 4 bulk OUT, 1 interrupt | same |
| Completion | polled event ring (IMAN.IE=0, IMOD at reset), from `net_pump` | same |
| CPU 0 clock | 1728 MHz (NDIV 135) | 1344 MHz (NDIV 105) |
| XUSB `FW_SCRATCH_DATA0` | 0x00000000 | 0x63e5be7a (Linux-loaded fw) |

Under Linux (SD boot, r8152) the same adapter also enumerates at 480M
behind the USB2 hub, so USB3 SuperSpeed is not in play on either path.

## Cause

usb0 has no interrupt. `net_pump` slept its 10 ms backstop at the first
pass that found no new frame, and nothing (no `net_driver_rx_wake()`)
ended that sleep early. With 4 RX URBs posted, a host->board stream at
~290 Mbit/s (one frame per ~40 us) overran the host ring and the
adapter's FIFO during the sleep, and TCP fell into RTO stalls. A
board->host stream sent 4 frames (all TX URBs), then waited up to 10 ms
for the ACK: ~4 frames per 10 ms = 3.6-4.0 Mbit/s on both paths.

Shown by a single run-time toggle in one UEFI boot (candidate build
75ebc175, same code as the final commit): `net pump grace 0` restores
the old behaviour.

| UEFI, same boot | usb0 rx | usb0 tx |
|---|---|---|
| grace 0 (old behaviour) | 88.9 (43.2 / 88.9 / 114.3) | 3.6 (3.6 / 3.6 / 3.6) |
| grace 2 (fix) | 313.9 (304.6 / 315.6 / 313.9) | 326.9 (326.9 / 326.7 / 327.3) |

Why it looked like a kexec/UEFI gap (inference, not measured directly):
UEFI runs CPU 0 at 1728 MHz, kexec at 1344 MHz, so on UEFI a pass more
often ends before the next frame lands and the pump goes to sleep.

## After the fix

Final image f75c6cc6 (slmos.bin b74a62e9a6b0da96, slmos.elf
21533516e4b2ad69). UEFI-direct: cold boot of the image installed as
`SLMOS.efi`; kexec: `slmos-kexec` from SD Linux. Same host, link and
method as the baseline.

| Path | usb0 rx | usb0 tx | eth0 rx | eth0 tx |
|---|---|---|---|---|
| UEFI-direct | **306.2** (310.5 / 306.2 / 306.1) | **326.8** (326.5 / 326.8 / 327.0) | 941.3 | 940.4 |
| kexec | **291.4** (290.0 / 291.4 / 292.7) | **323.4** (323.3 / 323.4 / 323.6) | n/a | n/a |

Bar (UEFI >= 90 % of the kexec baseline): rx 306.2 >= 262.8, tx 326.8 >=
3.6. usb0 rx still shows retransmits per run (UEFI 5744 / 6074 / 5940,
kexec 8655 / 7119 / 6024; the 4-deep RX ring, #1335), without the
collapses.

Idle cost: CPU 0 `top` utilisation with only the serial shell (and `top`)
running, same boot: 29 % at grace 0, 31 % at grace 2; context switches
~150/s in both (`raw/idle-cpu-top.txt`).

Not changed: idle ping RTT to usb0 stays ~9-14 ms (a ping every 300 ms
is outside the 2 ms window, so the pump still sleeps 10 ms between); #1334.

## Reliability (final image as `SLMOS.efi`, UEFI-direct cold boots)

- Smoke test (`jetson-uefi-net-smoke.sh --require eth0,usb0`): 3 of 3
  PASS, 12/12 checks each, on boots 1, 4 and 7 (`raw/smoke-run{1,2,3}.txt`;
  usb0 iperf3 304.2 / 312.1 / 310.4 Mbit/s over 5 s).
- `boot_test` to `slmos>`: 10 of 10 (boot 1 by `power_cycle`, then three
  `boot_test` calls of 3, all PASS, 41.3-41.8 s each); `kernel status` on
  the last boot: sha f75c6cc6.

## Files

- `bench.sh`: the bench as run.
- `raw/<set>/<if>_dut<rx|tx>_run<k>.json`: iperf3 JSON per run. Sets:
  `uefi-base`, `kexec-base`, `uefi-fix1-grace0`, `uefi-fix1-grace2`,
  `uefi-fix1-eth0`, `uefi-after`, `kexec-after`.
- `raw/check-before.txt`: `jetson-uefi-deploy.sh --check` before any change.
- `raw/smoke-run*.txt`: `jetson-uefi-net-smoke.sh` output (iperf3 check
  run from test-pc through `IPERF3=` because the dev host has no iperf3).
