# Final image sanity run: c5e1e44e on jetson-nano-2 (UEFI-direct)

Date: 2026-12-01. c5e1e44e adds the slmos-review W1-W4 fixes on top of
45909305: a powered-only C8 bracket for the root-port diagnostics and
the C8 SPI / iMSI-RX status access, the `bulk_listen` resize guard, doc
values, and check-braces coverage.

## Image

- `slmos.bin`, clean Jetson build of `nic-25/rtl8168-uefi` at `c5e1e44e`
- sha256 `e639471193f089e75f6a2165c078994df4e7e2f06d314d6f2d9cc92c9b7863d3`
- Banner: `SLM-OS v0.4.0 build 20261201225356 (c5e1e44e)`

## ESP (`\EFI\SLMOS\SLMOS.efi`)

| | sha256 | fsck.vfat -n |
|---|---|---|
| As found (`raw/esp_before.txt`) | `42b3b2b2...042a` (45909305) | clean (6 files, 2276/130892 clusters) |
| After deploy (fresh read-only mount, `raw/esp_after.txt`) | `e6394711...63d3` | clean before and after |

Staged from SD Linux, reached through F11 → "UEFI SD Device" (first try), with
`BOOT=none scripts/jetson-uefi-deploy.sh` (`raw/deploy.txt`). The ESP was unmounted
and synced, then the board was power-cycled. BootOrder
`0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006` was not changed.

## Boot (`raw/boot_console_slmos.txt`)

This was a cold boot, with the PHY running its ROM code (0x0000).
- `slmos>` appeared 44 s into the capture.
- `prerelocated flag: 2`.
- C8 came up at L0 Gen1 x1, 100 ms after PERST#.
- The MSI-X self-test delivered 500/500.

## Sanity (`raw/`, script `scratchpad/lead/bench_c5e.sh`)

- `c8 dump`: all six sections end with `rc=0`. `c8 status` shows powered 1, link 1, MSI addr 0x80d42000.
- Ping 200/200 from test-pc: avg 0.215 ms, max 0.249 ms.
- iperf3 TCP, 30 s each way: 941.5 Mbit/s DUT-RX and 940.6 Mbit/s DUT-TX, 0 retransmits.
- 1 GiB to the DUT: 9.144 s and 9.142 s, sha256 matched both times.
- `rtl stats` / `rtl counters` before and after: no error, drop, miss, reset or timeout counter moved.
