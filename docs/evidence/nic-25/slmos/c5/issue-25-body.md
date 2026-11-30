## Overview

Native Ethernet on the Jetson Orin Nano Super Developer Kit under **UEFI-direct boot**: the onboard RJ45 carries DHCP, ping, the multi-session TCP shell, telnet and bulk transfers from an SLM-OS kernel booted straight from the NVMe ESP, with no Linux involved. Item (a) of epic #1252 (retire kexec on Jetson).

The RJ45 is **not** the Tegra EQOS MAC. It is a Realtek **RTL8168** (PCI `10EC:8168`, rev `0x15`) behind Tegra234 PCIe root complex **C8** (`pcie@140a0000`), Gen1 x1. Stock Jetson Linux (L4T 36.4.7) drives it with Realtek's out-of-tree `r8168` driver. The earlier EQOS / `stmmac` checklist in this issue was wrong for this board and has been replaced.

**Why it is hard on UEFI-direct boots:** UEFI itself drives the NIC (PXE/HTTP boot entries), and edk2's `OnExitBootServices` tears C8 down before SLM-OS starts: link to L2, REFCLK cut (`APPL_PINMUX` CLK_OUTPUT_IN_OVERRIDE_EN set), core and APB resets asserted, core clock gated, controller disabled through BPMP, power domain off. SLM-OS has to bring the root complex up from cold, including the `vpcie3v3` supply (`VDD_3V3_PCIE`, AON GPIO PAA.05), before the RTL8168 is reachable.

**Work branch:** `nic-25/rtl8168-uefi` (not yet a PR). **Evidence:** `docs/evidence/nic-25/` on that branch (`PROGRESS.md`, `linux-reference/`, `slmos/<component>/`).

## Quality bar

Match or beat stock Jetson Linux on the same board (jetson-nano-2) on every correctness and reliability axis, and reach **≥ 90 % of Linux iperf3 TCP throughput in both directions**. Each axis is measured on both sides with the same tools and the same evidence format (`bundle.json` + `raw/`), and a blind critic compares the two bundles.

Axes: cold-boot link-up reliability (≥ 10 boots), power-on to first ping, DHCP time to lease (×10), `ping -c 1000` loss and RTT, iperf3 TCP and UDP both directions (60 s), a 1 GB transfer with a checksum match, link down/up (cable pull) recovery, and register state against Linux (APPL, DBI, iATU, config space, RTL8168 MMIO, PHY).

## Components

### C1 — PCIe C8 cold bring-up (UEFI-direct)
- ☐ Power C8 from cold through BPMP (power domain, UPHY controller state, core/APB clocks and resets)
- ☐ Enable `vpcie3v3` (PAA.05) before PERST# release
- ☐ Un-override REFCLK (`APPL_PINMUX` CLK_OUTPUT_IN_OVERRIDE_EN cleared) before PERST# release
- ☐ DesignWare host init (DBI, iATU outbound/inbound, MSI), link train to L0, enumerate bus 1
- ☐ Boot hook after `bpmp_init`, UEFI-direct only; no C8 MMIO before the power predicate
- ☐ Register state matches the Linux reference (`APPL_PINMUX` = `0x00001805`, LTSSM `0x11`, Gen1 x1)

### C2 — RTL8168 driver
- ☐🔗 Chip identification, MAC address, PHY bring-up and autonegotiation to 1000 Mb/s — requires C1
- ☐🔗 TX/RX descriptor rings with DMA buffers and cache maintenance — requires C1
- ☐🔗 MSI-X (or MSI) interrupt through the DesignWare MSI controller — requires C1
- ☐🔗 `struct net_driver` integration (link state, send, receive) — requires C1
- ☐🔗 MMIO register state compared with Linux `r8168` — requires C1

### C3 — Network integration and performance
- ☐🔗 lwIP netif on the RJ45: DHCP, ping, TCP shell, telnet — requires C2
- ☐🔗 Minimal iperf3-protocol client and server in SLM-OS (TCP + UDP, `-R`, `-t`) — requires C2
- ☐🔗 Throughput ≥ 90 % of Linux in both directions; 1 GB transfer with checksum — requires C2, lab host
- ☐🔗 Link down/up recovery (operator cable pull) — requires C2

### C4 — Robustness and boot paths
- ☐ Guards: every C8 / RTL8168 shell command (`pcietrain`, `rtldiag`, new ones) refuses cleanly when C8 is unpowered instead of faulting into EL3
- ☐ kexec path: refuses cleanly with a clear diagnostic (working is optional; crashing is not)
- ☐ Link-change contract between driver and stack
- ☐ jetson-nano-2 boot order: UEFI-direct SLM-OS as the default, SD Linux still reachable

### C5 — Tests and documentation
- ✅ Host check `make check-pcie-c8-cold-order` (sequence order of the C1 cold bring-up; self-tested, reports pending until C1 lands)
- ✅ QEMU suite `test_rtl8168_ring.c` (descriptor ring index, ownership and wraparound; ignored as pending until C2's ring header lands)
- ✅ Issue body rewritten to the RTL8168 scope
- ☐🔗 Finalize the check and the ring tests against C1/C2 code — requires C1, C2
- ☐🔗 `docs/networking.md`, `docs/fact-sheets/networking.md`, `docs/fact-sheets/shell.md`, `docs/deploy/jetson-uefi-direct.md`, `CLAUDE.md` Jetson section — results pending C1-C4

### Linux reference (benchmark side)
- ✅ Registers, DT supplies, ethtool, 10/10 cold boots linked at 1000 Mb/s (power-on to first ping median 61.05 s) — `docs/evidence/nic-25/linux-reference/raw/`
- ☐ DHCP ×10, `ping -c 1000`, iperf3 both ways, 1 GB transfer — needs a wired Linux lab host
- ☐ Link down/up — operator cue

## Out of scope

- ⏸️ The Tegra EQOS MAC (not wired to the RJ45 on this carrier board)
- ⏸️ x86-64 test-pc RTL8168 — tracked separately in #243

## References

- `docs/evidence/nic-25/PROGRESS.md` — settled decisions and measured Linux facts
- `docs/jetson-pcie-investigation.md` — earlier C8 investigation (kexec era)
- `docs/deploy/jetson-uefi-direct.md` — UEFI-direct deploy guide
- Existing code: `kernel/drivers/pcie/pcie_tegra194.c`, `kernel/drivers/eth_rtl8169.c` (probe-only scaffold), `pcietrain` / `rtldiag` shell commands
- Upstream references (local cache, not in the repo): `linux-pcie-tegra194.c`, `linux-pcie-designware*.c`, `linux-phy-tegra194-p2u.c`, `linux-r8169-main.c`, edk2-nvidia `PcieControllerDxe`
