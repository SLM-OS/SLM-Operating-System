## Overview

Native Ethernet on the Jetson Orin Nano Super Developer Kit under **UEFI-direct boot**: the onboard RJ45 carries DHCP, ping, the multi-session TCP shell, telnet and bulk transfers from an SLM-OS kernel booted straight from the NVMe ESP, with no Linux involved. Item (a) of epic #1252 (retire kexec on Jetson).

The RJ45 is **not** the Tegra EQOS MAC. It is a Realtek **RTL8168H** (PCI `10EC:8168`, rev `0x15`) behind Tegra234 PCIe root complex **C8** (`pcie@140a0000`), Gen1 x1. Stock Jetson Linux (L4T 36.4.7) drives it with Realtek's out-of-tree `r8168` driver.

**State (2026-11-30):** works on jetson-nano-2. SLM-OS brings C8 up from cold after UEFI's ExitBootServices teardown and drives the RTL8168 as `eth0` beside the USB CDC-ECM `usb0`. It is at or above the Linux reference on every measured throughput, latency and boot axis. jetson-nano-2 now boots UEFI-direct SLM-OS by default. Two things remain before closing: the operator cable-pull re-test on the final image, and the final integrated Linux/SLM-OS bench run.

**Root cause of the old link-training stall (April, kexec path):** the endpoint was running without its supply. With `VDD_3V3_PCIE` (AON GPIO PAA.05) off, the link stops at LTSSM 0x03 / `APPL_DEBUG` 0x18, the April values exactly. The REFCLK override was not causal on the UEFI-direct path. The old probe also used Type 1 config requests for bus 1, which needs Type 0.

**Work branch:** `nic-25/rtl8168-uefi` (not yet a PR). **Evidence:** `docs/evidence/nic-25/` on that branch (index `README.md`, status `PROGRESS.md`).

## Quality bar

Match or beat stock Jetson Linux on the same board on every correctness and reliability axis, and reach **≥ 90 % of Linux iperf3 TCP throughput in both directions**. Both sides use the same tools and the same evidence format, and blind critics compare them. Offload capability and CPU per byte are judged but are not pass/fail floors (decision 2026-11-30).

| Axis | SLM-OS | Linux |
|---|---|---|
| Cold boots linked at 1000 Mb/s | 10/10 | 10/10 |
| Power-on to first ping (median) | 47.25 s | 61.05 s |
| iperf3 TCP DUT-RX / DUT-TX | 941.5 / 940.6 Mbit/s | 941.4 / 931.5 Mbit/s |
| iperf3 UDP -b 950M DUT-RX / DUT-TX | 950 / 950 Mbit/s, 0 % loss | 950 / 926 Mbit/s, 0 % loss |
| 1 GiB to / from DUT (sha256 match) | 9.139 / 9.185 s | 9.127 / 9.172 s |
| ping -c 1000 p50 | 0.212 ms, 0 % loss | 0.530 ms, 0 % loss |
| DHCP DISCOVER to ACK (median) | 0.032 s | 0.036 s |
| Link flap, replug to ping | 5.58-5.98 s before the TX-stall fix; re-test pending | 0.85 s median |

## Components

### C1 — PCIe C8 cold bring-up (UEFI-direct)
- ✅ BPMP power domain, UPHY, clocks and resets from cold
- ✅ `vpcie3v3` (PAA.05) driven before PERST# release; REFCLK un-overridden before PERST#
- ✅ DesignWare host init, link to L0 (LTSSM 0x11, Gen1 x1), Type 0 enumeration of bus 1, BARs at Linux's addresses
- ✅ MSI-X through the DesignWare iMSI-RX (500/500 per boot); the MSI target page is reserved from the PMM
- ✅ Stub relocation with caches on: L0 at 39.16 s median from power-on, was 60.8 s; fallback kept and exercised in `make test-qemu-uefi`
- ✅ Blind critic round 2 passed; boot-code review closed

### C2 — RTL8168 driver
- ✅ r8168 `CFG_METHOD_30` init, 1000/full autoneg, EEE as r8168, IntrMask `0x013F`, rings 1024/1024
- ✅ TX checksum offload; RX checksum IPv4 header only; RX VLAN strip with VID ≠ 0 dropped (VLAN 5 test: 0 replies)
- ✅ Recovery: TX timeout, RX stall and SYSErr resets; re-open after a C8 power cycle; endpoint-ready gate and access bracket
- ✅ TX stall after link loss fixed: MAC reset and restart on link up before the carrier opens (`rtl linkflap`: first TX 2-10 ms after the carrier opens, 2-61 ms after PHY link, 0 resets)
- ⏸️🎫 PHY RAM code not loaded; a ROM vs RAM A/B found no axis worse — #1301
- ⏸️🎫 Scatter-gather TX implemented but off: 713 Mbit/s vs 940.6 on the copy path — #1302
- ✅ Blind critic round 4 and slmos-review round 6 passed

### C3 — Network integration and performance
- ✅ `eth0` + `usb0` netifs, route policy (eth0 preferred while leased), source routing, carrier contract, `ifconfig <if> down|up`
- ✅ iperf3-protocol server (TCP + UDP, `-R`, `-O`, `-P` up to 4) and the 1 GiB raw-TCP bulk protocol
- ✅ TCP timestamps with PAWS, 1 MiB window, TTL 64
- ✅ Throughput above the 90 % floors (847.3 / 838.4 Mbit/s) in both directions; blind critic round 2 passed
- ⏸️🎫 TCP RTT from timestamps (RTTM) — #1300

### C4 — Robustness and boot paths
- ✅ C8 power guard: refusals -20 / -21 / -22 touch no register, failures -23 / -24; `rtldiag`, `pcietrain`, `c8`, `rtl` guarded
- ✅ kexec boot refuses the RJ45 cleanly (-21, 3/3); `usb0` keeps working
- ✅ Cable-absent boot reaches the shell, with DHCP deferred until link; 10/10 cold and 10/10 warm boots
- ✅ jetson-nano-2 BootOrder `0009,0001,...`: UEFI-direct SLM-OS is the default, and SD Linux is reachable via F11 → "UEFI SD Device"
- ☐ Operator cable-pull re-test (5 pulls) and cable-absent boot on the final image, batched with the final run
- ☐ C4 blind-critic round (waits for the re-test evidence)

### C5 — Tests and documentation
- ✅ Host checks `make check-pcie-c8-cold-order` (`--strict`), `make check-c8-guard` and `make check-nic25-wiring`, plus QEMU suites for the ring, chip core, C8 cold run, guard, link, netifs, PAWS, iperf3, bulk and EFI relocation
- ✅ Regression-test audit: every fix fails a test when it is reverted, 30 rows. Three gaps were closed during the audit: the Type 0 config mock, the post-EBS re-check and PAWS call sites, and the flap-after-long-lease test (`docs/evidence/nic-25/slmos/c5/regression-audit.md`). Side finding: #1303
- ✅ Docs: `docs/networking.md`, `docs/jetson-pcie-investigation.md`, `docs/deploy/jetson-uefi-direct.md`, fact sheets, `CLAUDE.md`

### Final integration
- ☐ Interleaved Linux / SLM-OS bench (A/B/A/B, 3 repeats per axis), with counter deltas, and Linux whole-system CPU from `/proc/stat` for a like-for-like CPU comparison

## Out of scope

- ⏸️ The Tegra EQOS MAC (not wired to the RJ45 on this carrier board)
- ⏸️ RJ45 after kexec (refused by design; working is optional)
- ⏸️ x86-64 test-pc RTL8168 — tracked separately in #243

## References

- `docs/evidence/nic-25/README.md` and `PROGRESS.md`: evidence index, decisions, results, board changes
- `docs/jetson-pcie-investigation.md`: C8 bring-up, root cause, April history
- `docs/networking.md` ("Onboard RJ45"): driver, interfaces, iperf3, bulk, measured results
- `docs/deploy/jetson-uefi-direct.md`: RJ45 section, jetson-nano-2 boot order, ways back to SD Linux
