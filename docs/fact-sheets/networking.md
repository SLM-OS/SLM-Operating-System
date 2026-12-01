# Networking — Fact Sheet

TCP/IP networking: NIC driver, stack integration, shell-visible results.

## Matrix

| Sub-capability | QEMU (ARM64) | QEMU (x86-64) | Pi 5 | Jetson | x86-64 HW |
|---|---|---|---|---|---|
| Wire interface | virtio-mmio | virtio-pci | Cadence MACB/GEM via RP1 | RJ45: RTL8168H on PCIe C8 (`eth0`, UEFI-direct only, #25); USB CDC-ECM over Tegra XHCI (`usb0`; retained root-hub handoff after kexec; cold bring-up after UEFI-direct) | virtio-pci (QEMU); Realtek RTL8168 (#243) planned for HW |
| Driver file | `kernel/drivers/virtio_net.c` | `kernel/drivers/virtio_net_pci.c` | `kernel/drivers/macb.c` | `kernel/drivers/eth_rtl8169_hw.c` + `eth_rtl8169.c`; `kernel/usb/class/cdc_ecm.c` + `kernel/drivers/usb/xhci/*` | same as QEMU x86-64 for now |
| Driver abstraction | `struct net_driver` | `struct net_driver` | `struct net_driver` | `struct net_driver` | `struct net_driver` |
| IP stack | lwIP | lwIP | lwIP | lwIP | lwIP |
| IRQ model | MMIO IRQ | MSI-X + PCI IRQ | Polled (#247) | RJ45: MSI-X wakes net_pump; USB: xHCI event ring + polled net pump | MSI-X |
| DHCP | ✅ auto at boot | ✅ | ✅ | ✅ | ✅ |
| ping | ✅ | ✅ | ✅ 2-4 ms RTT | ✅ | ✅ |
| `ifconfig` | ✅ | ✅ | ✅ | ✅ | ✅ |
| `netstat` | ✅ | ✅ | ✅ | ✅ | ✅ |
| TCP shell (raw, port 2323) | ✅ | ✅ | ✅ | ✅ | ✅ |
| Telnet protocol (RFC 854 + ECHO/SGA/NAWS/TERMINAL-TYPE/IP) | ✅ | ✅ | ✅ | ✅ | ✅ |
| `telnetd` daemon control (`start/stop/status/sessions/kick`) | ✅ | ✅ | ✅ | ✅ | ✅ |
| `/etc/telnetd.conf` + `NET_TELNETD_AUTOSTART` build flag | ✅ | ✅ | ✅ | ✅ | ✅ |
| `slm.telnetd_*` Lua bindings | ✅ | ✅ | ✅ | ✅ | ✅ |
| Telemetry feed TCP server (port 2325, `telemetryd`) | ✅ | ✅ | ✅ | ✅ | ✅ |
| `slm.telemetryd_*` Lua bindings | ✅ | ✅ | ✅ | ✅ | ✅ |
| SSH daemon (port 2222, `sshd`) — wolfSSH 1.4.18 + wolfCrypt 5.7.4 | ✅ | ✅ | ✅ (autostart ON) | ✅ (autostart ON) | ✅ |
| SSH crypto: curve25519-sha256 KEX, Ed25519 host key, AES-256-GCM | ✅ | ✅ | ✅ | ✅ | ✅ |
| SSH password auth (scrypt N=2^15) + bootstrap gate | ✅ | ✅ | ✅ | ✅ | ✅ |
| Persisted Ed25519 host key at `/mnt/files/etc/ssh/host_ed25519_key` | ✅ | ✅ | ✅ | ✅ | ✅ |
| Per-session shell channel → existing REPL (same path as UART / telnet) | ✅ | ✅ | ✅ | ✅ | ✅ |
| `/etc/sshd.conf` + `NET_SSHD_AUTOSTART` build flag | ✅ | ✅ | ✅ | ✅ | ✅ |

## Skipped / Blocked

- **#25 — Jetson onboard RJ45: UEFI-direct only.** Works after a UEFI-direct boot (see "Jetson RJ45 (#25)" below); refused on a kexec boot (-21), where `usb0` is the network. Open follow-ups: operator link-flap re-test on the final image, the final integrated Linux/SLM-OS run, PHY RAM code (#1301), faster scatter-gather TX (#1302), TCP RTT from timestamps (#1300).
- **#266 — Jetson USB networking** is the Jetson NIC path on kexec boots and the second interface (`usb0`) on UEFI-direct boots. Current path is USB CDC-ECM on the validated `jetson-nano-2` lab topology: retained root hub plus downstream RTL8153 after `kexec`, or the same hub and RTL8153 freshly enumerated after a UEFI-direct boot, where SLM-OS powers XUSB up itself (#1084, `docs/deploy/jetson-uefi-direct.md`). Generic multi-device USB-host work tracked in #384.
- **#384 — General USB host support beyond the current Jetson NIC path.** Follow-on to the landed Jetson CDC-ECM path: generic multi-device topology, hub traversal, hotplug, alternate settings, and class binding. Plan written at `docs/archive/plans/usb-host-generalization-plan.md`.
- **#243 — x86-64 Realtek RTL8168/8111 driver for bare-metal.** Works under QEMU x86-64 (virtio-pci); the test-pc dev board has a Realtek NIC that would need a native driver. Not blocking the capstone narrative because QEMU x86-64 demonstrates the full stack.
- **#247 — Pi 5 RP1 MSIX_CFG engine doesn't fire TLPs.** MACB IRQ handler is registered but never runs. MACB falls back to polling (same pattern as UART RX). Functional at 2-4 ms RTT; not a correctness issue. Affects every RP1 peripheral.
- **Unauthenticated telnet on Pi 5 + Jetson** — Pi 5 and Jetson lab/demo builds default `NET_TELNETD_AUTOSTART=ON`, but an explicit `-DNET_TELNETD_AUTOSTART=OFF` still wins. That's an operator choice for trusted networks, not a security claim; SSH (#199, shipped) is the authenticated path — `ssh -p 2222 root@<board-ip>` after a one-time `adduser` on the console.
- **IPv6** — lwIP config option; not compiled in. Not a project priority.
- **TLS** — not in-tree. wolfSSL is vendored under `kernel/lib/wolfcrypt/` (it backs wolfSSH) but the TLS-side surface isn't enabled in `user_settings.h`. A future ticket can flip the wolfSSL `WOLFSSL_NO_TLS12 / 13` knobs on if a TLS consumer materialises.
- **SSH public-key authentication** — out of #199 scope per the documented non-goals. Password auth + scrypt is the shipped surface; pubkey auth is a follow-up if/when a multi-user deployment needs it.

## Jetson RJ45 (#25)

Realtek RTL8168H (`10EC:8168` rev `0x15`) on Tegra234 PCIe C8, Gen1 x1, brought up from cold after a UEFI-direct boot; `eth0` beside the USB CDC-ECM `usb0`. Reference: stock Jetson Linux on the same board (L4T 36.4.7, Realtek `r8168`), measured on jetson-nano-2 with the same server (test-pc, iperf3 3.16). SLM-OS values: `docs/evidence/nic-25/slmos/c3/bundle.json` and `c4/bundle.json`; Linux: `linux-reference/bundle.json`. Narrative: [`networking.md`](../networking.md) "Onboard RJ45"; bring-up: [`jetson-pcie-investigation.md`](../jetson-pcie-investigation.md).

| Axis | SLM-OS (UEFI-direct) | Linux reference |
|---|---|---|
| Driver | `kernel/drivers/eth_rtl8169_hw.c` (chip core) + `eth_rtl8169.c` (Jetson glue) | `r8168` (out-of-tree) |
| C8 link state | LTSSM `0x11` (L0), Gen1 x1, BARs at Linux's addresses | `APPL_PINMUX` `0x00001805`, LTSSM `0x11`, Gen1 x1 |
| Interrupts | MSI-X vector 0, DesignWare iMSI-RX, GIC SPI 357; IntrMask `0x013F` | MSI-X, 1 vector, DesignWare MSI controller |
| Cold boots linked at 1000 Mb/s | 10/10 | 10/10 |
| Power-on to first ping (median) | 47.25 s | 61.05 s |
| Warm reboots linked | 10/10 (41.51 s median) | n/a |
| DHCP DISCOVER to ACK (×10 median) | 0.032 s | 0.036 s |
| `ping -c 1000` loss, p50 RTT | 0 %, 0.212 ms | 0 %, 0.530 ms |
| iperf3 TCP DUT-RX / DUT-TX, 60 s | 941.5 / 940.6 Mbit/s, 0 retransmits | 941.4 / 931.5 Mbit/s, 0 retransmits |
| iperf3 UDP -b 950M DUT-RX / DUT-TX | 950.0 / 950.0 Mbit/s, 0 % loss | 950.0 / 926.0 Mbit/s, 0 % loss |
| 1 GiB to / from DUT, sha256 | 9.139 / 9.185 s, match | 9.127 / 9.172 s, match |
| NIC error counters after the bench | 0 | 0 |
| Link down/up (operator cable pull) | 5/5 recovered, replug to ping 5.58-5.98 s before the TX-stall fix; re-test on the final image ☐ pending | 5/5 recovered, 0.85 s median |
| PHY flap by PHY power-down (`rtl linkflap`) after the fix | first TX 2-10 ms after the carrier opens, 2-61 ms after PHY link, 0 resets | n/a |
| Cable-absent boot | boots to the shell, DHCP deferred until link | n/a |
| TCP shell / telnet over the RJ45 | ✅ | n/a |
| Shell commands when C8 is unpowered | refuse with a code, no register access | n/a |
| kexec boot | RJ45 refused, -21 (3/3 clean); usb0 works | n/a |
| Offloads | TX csum IPv4/TCP/UDP on; RX csum IPv4 header only; SG off [fixed] (#1302); TSO and TX VLAN off [fixed]; RX VLAN strip on [fixed], VID ≠ 0 dropped | TSO, SG, TX/RX csum, VLAN on |
| Wake-on-LAN | disarmed at open, `rtl ethtool` reports `Supports Wake-on: d`, `Wake-on: d` (no wake-capable shutdown path) | `Supports Wake-on: pumbg`, `Wake-on: g` (`linux-reference/raw/ethtool.txt`) |
| PHY RAM code | not loaded, ROM code after a cold boot (#1301); A/B found no axis worse | `0x0083` loaded by r8168 |

The 90 % TCP floors were 847.3 (RX) and 838.4 (TX) Mbit/s. CPU figures are not comparable as reported (SLM-OS whole-system busy time vs Linux per-process time) and offload capability is judged but is not a pass/fail floor.

**Commands** (Jetson; guard codes in `kernel/drivers/pcie/pcie_c8_guard.h` and `pcie_tegra194.h`):

| Command | Purpose |
|---|---|
| `c8 [status\|asfound\|up [novreg] [norefclk] [noenum] [noirq] [timeout=<ms>]\|off [supply]\|dump]` | C8 state, cold bring-up (with steps left out for experiments), power-down, register evidence |
| `rtl [status\|stats\|counters\|regs\|phy\|mmd\|eee\|ethtool\|dump\|reset\|linkflap [<ms> [tx <n>]]\|speed 1000\|100\|10\|auto]` | RTL8168 state, counters, register and PHY dumps, chip reset, PHY-power-down flap with recovery timing; `speed` (test only) restarts autonegotiation advertising one full-duplex mode, reverted at the next re-open |
| `net linklog [n] [eth0\|usb0]` | last n carrier changes on the boot clock |
| `net dhcpbench <eth0\|usb0> [n]` | n DHCP lease timings as JSON lines (releases the lease; run from the serial console) |
| `net pump [poll\|wake]` | net_pump cadence and its yield/sleep/wake counters |
| `iperf3 -s [-p <port>]`, `iperf3d start [<port>]\|stop\|status` | iperf3 3.x server (TCP -P 1..4, UDP -P 1, `-R`; `--bidir` refused) |
| `bulk listen [<MiB>] [<port>]\|send <ip> [<port>]\|status\|stop\|free` | raw-TCP 1 GiB transfer, DUT side of `tools/bulk_xfer.py` |
| `ifconfig <if> down\|up` | take an interface out of use (lease released, frames discarded) and back |
| `pcietrain`, `rtldiag` | older C8 diagnostics, guarded like the rest |

Guard codes: -20 `PCIE_C8_REFUSED_NOT_POWERED`, -21 `PCIE_C8_REFUSED_KEXEC`, -22 `PCIE_C8_REFUSED_NO_BPMP` (refusals: no register touched); -23 `PCIE_C8_FAILED_BRINGUP`, -24 `PCIE_C8_FAILED_LINK` (an attempt that did not complete); `rtl` also refuses with -39 (`TEGRA_PCIE_ERR_NO_LINK`) while the endpoint is not usable.

Host-side coverage: `make check-pcie-c8-cold-order` and `make check-c8-guard` (in `make test`); QEMU suites `test_pcie_tegra_cold.c`, `test_c8_guard.c`, `test_rtl8168_ring.c`, `test_rtl8168_hw.c`, `test_net_link.c`, `test_netif_multi.c`, `test_tcp_paws.c`, `test_iperf3.c`, `test_bulk_xfer.c`, `test_efi_reloc.c`; `make test-qemu-uefi` for the stub relocation paths. Evidence index: `docs/evidence/nic-25/README.md`.

## Telemetry feed (`telemetryd`)

Push-only TCP server on port 2325 bridging in-process `tel.*` msg_router topics out to the network. Wire format: newline-terminated `<topic> seq=<n> ts=<ms> <payload>`. Per-client server-side glob filter (default `tel.*`) re-settable via the `SUB <pattern>` command on the same connection. Slow-client back-pressure is per-client drop-oldest. Controls: `telemetry server start|stop|status|sessions|kick`, `slm.telemetryd_*` Lua bindings, `NET_TELEMETRYD_AUTOSTART` build flag.

## SSH daemon (`sshd`)

Authenticated network shell. Port 2222 default (operator-overridable via `sshd start <port>` or `/mnt/files/etc/sshd.conf`). Same REPL the UART + telnet paths use, bound to the wolfSSH stream via `kernel/net/ssh/shell_io_ssh.c`.

| Layer | Choice | Source |
|---|---|---|
| KEX | curve25519-sha256 | wolfSSH 1.4.18 |
| Host key | Ed25519, persisted to `/mnt/files/etc/ssh/host_ed25519_key` | `kernel/net/ssh/host_key.c` |
| Cipher | AES-256-GCM (RFC 5647) | wolfCrypt 5.7.4 |
| Password KDF | scrypt N=2^15, r=8, p=1 (RFC 7914) | wolfCrypt's `wc_scrypt` |
| Allocator | dedicated 48 MB PMM-backed pool (scrypt needs 32 MB) | `kernel/net/ssh/wolf_heap.c` |
| Entropy floor | RNDR / RDRAND / SHA-256-mixed jitter pool | `kernel/src/rng.c` |

**Bootstrap gate.** `sshd_userauth_passwd` refuses every connection until at least one user is provisioned. A boot with `NET_SSHD_AUTOSTART=ON` and an empty `/mnt/files/etc/passwd` exposes only a listening port that rejects logins — there's no exploit window.

```
slmos> adduser root <password>          # bootstrap on the console
slmos> sshd status                      # confirm listener is up
slmos> sshd fingerprint                 # SHA256:base64 — pin client-side
slmos> sshd regenerate-host-key         # compromise recovery (rare)

# From a workstation, after the console-side adduser:
$ ssh -p 2222 root@<board-ip>
```

**Demo defaults.** Lab images for Pi 5 and Jetson Orin Nano ship with `NET_SSHD_AUTOSTART=ON`; QEMU and x86-64 default to OFF so CI images stay quiet. `NET_SSHD_DEMO_ALLOW_ALL` (default OFF since #199d) re-enables the wolfSSH-accepts-every-password stub for debugging.

Detailed design + threat model: [`docs/ssh.md`](../ssh.md). Security audit: [`docs/security.md`](../security.md) §SSH.

## See also

- `docs/networking.md` (narrative)
- `docs/archive/plans/networking-expansion-plan.md` (phased plan)
- `docs/net-driver-checklist.md` (driver implementor's checklist)
- `docs/net-dma-coherence.md` (DMA coherence model)
- `docs/design/admin-telemetry-suite.md` §"Network feed" (telemetryd wire protocol)
- `docs/archive/plans/usb-host-generalization-plan.md` (general USB host follow-on after the current CDC-ECM path)

*Last updated: 30 November 2026*
