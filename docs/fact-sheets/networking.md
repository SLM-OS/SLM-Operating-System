# Networking — Fact Sheet

TCP/IP networking: NIC drivers, the lwIP stack, the network services.
Narrative and commands: [`networking.md`](../networking.md); SSH:
[`ssh.md`](../ssh.md); threat model: [`security.md`](../security.md).

**Security first.** The telnet shell (TCP 2323) has no authentication and
no encryption, and it starts at boot on the Pi 5 and the Jetson. SSH is not
in a default build, and while the telnet shell runs it protects nothing: a
telnet session can create SSH users (#1518). There is no user/kernel
isolation (#29). Trusted networks only.

## Matrix

| Sub-capability | QEMU (ARM64) | QEMU (x86-64) | Pi 5 | Jetson | x86-64 HW |
|---|---|---|---|---|---|
| Interfaces | `eth0` virtio-mmio | `eth0` virtio-pci | `eth0` Cadence MACB/GEM via RP1 | `eth0` RJ45: RTL8168H on PCIe C8 (#25); `usb0` USB CDC-ECM after the XUSB cold bring-up (#1084) | — no driver for the test PC's Realtek NIC (#243) |
| Driver files | `virtio_net.c` | `virtio_net_pci.c` | `macb.c` | `eth_rtl8169.c` + `eth_rtl8169_hw.c`; `kernel/usb/class/cdc_ecm.c` + `kernel/drivers/usb/xhci/*` | — |
| IRQ model | MMIO IRQ | MSI-X | Polled (#247) | RJ45: MSI-X wakes `net_pump`; `usb0`: polled, with a grace window (#1333) | — |
| DHCP, static fallback (#1413) | ✅ | ✅ | 🟡 binds with carrier; pi-5-1 no carrier (#1393); pi-5-2 missed the suite's DHCP requirement once (PR #1496) | ✅ both interfaces | — |
| ping, `ifconfig`, `netstat` | ✅ | ✅ | ✅ | ✅ | — |
| Bulk throughput | n/a (QEMU) | n/a | ❌ receive collapses to 0.01-0.05 Mbit/s, link degraded until power cycle (#1425) | ✅ `usb0` 326.2-339.5 Mbit/s TCP (D1, jetson-nano-1); `eth0` 941.5 / 940.6 Mbit/s (#25, jetson-nano-2) | — |
| Telnet shell, port 2323 (unauthenticated) | ✅ (`telnetd start`) | ✅ (`telnetd start`) | ✅ **starts at boot** | ✅ **starts at boot** | — |
| Telemetry feed, port 2325 | ✅ | ✅ | ✅ | ✅ | — |
| iperf3 server, port 5201; bulk 5002/5003 | ✅ | ✅ | 🟡 runs; transfers hit #1425 | ✅ | — |
| HTTP client (`http get`, plain HTTP) | ✅ | ✅ | ✅ | ✅ | — |
| Listeners restored after `net restart` (#1415) | ✅ | ✅ | ✅ | ✅ | — |
| SSH, port 2222 (`NET_SSHD=ON` only; default OFF) | ✅ in that build | — not built (x86-64) | ✅ in that build; autostart ON | ✅ in that build; autostart ON | — not built |
| SSH host key and users across reboots | n/a (RAM) | — | ✅ kept on the SD card, unencrypted (#1551); key and user checked across a power-off on pi-5-1 (2026-12-26) | 🟡 read at boot from `\slmos\ssh` on the NVMe ESP when installed with `scripts/jetson-uefi-deploy.sh --ssh-state` (unencrypted; same fingerprint and user on 10 of 10 cold boots, jetson-nano-2, 2026-12-26). Run-time changes (`adduser`, `passwd`, `deluser`, a regenerated key) last until the next reboot; with no files installed the key is new every boot and there are no users (#1400) | — |
| Loopback TCP (`lo`, 127.0.0.1) | ✅ | ✅ | ✅ | ✅ | — |
| Network requirement in the suite (#1347) | ✅ | ✅ | 🟡 (named skip on pi-5-1) | ✅ | — |

Throughput, with manifests: [`results.md`](../results.md#network) (`usb0`
and Pi 5, D1 campaign) and [`networking.md`](../networking.md#onboard-rj45-jetson-rtl8168-on-pcie-c8-25)
(RJ45, `docs/evidence/nic-25/`).

## Jetson RJ45 (#25), headline

RTL8168H on Tegra234 PCIe C8, Gen1 x1, brought up from cold on every
UEFI-direct boot. Against stock Jetson Linux (L4T 36.4.7, `r8168`) on
jetson-nano-2: iperf3 TCP 941.5 / 940.6 Mbit/s (Linux 941.4 / 931.5), UDP
950 / 950 Mbit/s at 0 % loss, 1 GiB to / from the board in 9.139 / 9.185 s
(Linux 9.127 / 9.172 s), 10/10 cold boots linked at 1000 Mb/s. The full
comparison, the `c8` and `rtl` commands and the guard codes are in
[`networking.md`](../networking.md#onboard-rj45-jetson-rtl8168-on-pcie-c8-25);
evidence index `docs/evidence/nic-25/README.md`.

## Jetson networking smoke test

`scripts/tests/jetson-uefi-net-smoke.sh` (the deploy skill's `--net-smoke`)
checks DHCP, ping, ARP, the telnet shell, SSH and iperf3 on the interfaces
it is given. The lab boards have only `eth0` since their USB adapters were
removed in December 2026. Before that, three runs on `eth0` and `usb0` after
#1333 passed 12 of 12 checks each
(`docs/evidence/usb0-1318/raw/smoke-run{1,2,3}.txt`).

## Skipped / Blocked

- **#1425 — Pi 5 bulk receive collapse.** 15 of 19 iperf3 runs failed in
  D1; the shell works.
- **#1393 — pi-5-1 has no Ethernet carrier** on any build.
- **#243 — x86-64 test PC NIC.** QEMU x86-64 runs the full stack on
  virtio-pci; the PC's Realtek NIC has no driver.
- **#247 — Pi 5 RP1 MSI-X does not fire.** MACB runs polled.
- **SSH changes made at run time do not persist on the Jetson.** The host
  key and the user file come from the boot partition when installed there
  (#1400, [`ssh.md`](../ssh.md#the-host-key-and-users-on-a-jetson));
  `adduser`, `passwd`, `deluser` and a regenerated key last until the next
  reboot, and the shell says so.
- **#1319 — sshd ignores the command on the `ssh` command line** and
  starts the interactive shell.
- **#1518 — `adduser` / `passwd` run from any session**, the
  unauthenticated telnet shell included.
- **#1399 — `/etc/telnetd.conf` cannot be used** (no mount provides `/etc`).
- **#384 — USB host beyond the one-tier CDC-ECM path.**
- **RJ45 follow-ups:** PHY RAM code (#1301), scatter-gather TX (#1302), TCP
  RTT from timestamps (#1300).
- **Not built:** IPv6, TLS (wolfSSL is vendored for wolfSSH only), SSH
  public-key login, mDNS.

## See also

- [`networking.md`](../networking.md), [`ssh.md`](../ssh.md), [`security.md`](../security.md)
- [`net-driver-checklist.md`](../net-driver-checklist.md) (new NIC drivers)
- [`design/admin-telemetry-suite.md`](../design/admin-telemetry-suite.md) §7 (telemetry wire format)
- [`archive/plans/networking-expansion-plan.md`](../archive/plans/networking-expansion-plan.md), [`archive/plans/usb-host-generalization-plan.md`](../archive/plans/usb-host-generalization-plan.md)

*Last updated: 25 December 2026*
