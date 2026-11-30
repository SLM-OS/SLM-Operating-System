# #25 RTL8168 native Ethernet under UEFI-direct boot: progress

Branch `nic-25/rtl8168-uefi`. Target board jetson-nano-2 only. Epic #1252 item (a).

## Settled decisions (2026-11-30)

| Topic | Decision |
|-------|----------|
| kexec path | Must not crash; refuses cleanly with a clear diagnostic (working is optional) |
| iperf3 / bulk-transfer host | test-pc running Ubuntu (chosen); see "Lab host status" below |
| SLM-OS throughput tool | SLM-OS gains a minimal iperf3-protocol client and server (TCP + UDP, `-R`, `-t`), so one stock iperf3 on the lab host drives both bundles |
| Link flap | Operator pulls and replugs the RJ45 on cue; Linux flaps batched with the remaining Linux bench run |
| Bundle format | `bundle.json` (one key per axis, numbers, units, raw sample arrays) + `raw/` text dumps (`NAME ADDR VALUE` lines); one capture script per OS; shared `scrub.py` for the blind critic |

## Benchmark facts found while capturing the Linux reference

- Stock L4T 36.4.7 drives the RTL8168 with Realtek's out-of-tree **r8168** driver
  (`r8168: enP8p1s0: link up`), not mainline r8169. The C2 register comparison
  is against r8168's state.
- Linux C8 state with the link up: `APPL_PINMUX` = `0x00001805` (bit 4
  CLK_OUTPUT_IN_OVERRIDE_EN clear, so REFCLK is not overridden; bit 0 PEX_RST
  deasserted), `APPL_DEBUG` = `0x88` (LTSSM 0x11, L0), `APPL_LINK_STATUS` = `0x3`.
- Link: Gen1 (2.5 GT/s) x1. NIC BAR2 `0x35_2800_4000` (4 KiB MMIO, the register
  window), BAR4 `0x35_2800_0000` (16 KiB), I/O BAR0. MSI-X enabled, 1 vector in
  use, through the DesignWare built-in MSI controller (`DBI_MSI_ADDR_LO`
  programmed, `MSI_INTR0_ENABLE` = `0xFFFFFFFF`).
- Supplies from the live DT: `vddio-pex-ctl-supply` = `VDD_1V8_AO` (fixed,
  always-on); `vpcie3v3-supply` = `VDD_3V3_PCIE`, a fixed regulator enabled by
  AON GPIO **PAA.05** (active high, Linux gpio-321, out-high when linked). No
  `vpcie12v-supply` on this board.
- UEFI on nano-2 already drives the NIC: boot entries Boot0002..0005 are
  PXE/HTTP on MAC 3C6D66B54908 through `MemoryMapped(11,0x140a0000,...)`.
- jetson-nano-2 answers ARP for all its addresses on every interface (Linux
  weak-host default). The Linux bench must run with Wi-Fi and the USB CDC-ECM
  adapter down, or traffic may bypass the RJ45.

## Components

| Comp | Status | Iter | Last critic verdict | Outstanding | Evidence |
|------|--------|------|---------------------|-------------|----------|
| Linux reference | ☐ partial | n/a | n/a | iperf3, ping×1000, 1 GB, DHCP×10 (blocked on a lab host), link flap (operator cue) | `linux-reference/raw/` |
| C1 PCIe C8 cold bring-up | ☐ | 0 | n/a | n/a | n/a |
| C2 RTL8168 driver | ☐🔗 | 0 | n/a | requires C1 | n/a |
| C3 Network integration + perf | ☐🔗 | 0 | n/a | requires C1, C2, lab host | n/a |
| C4 Robustness + boot paths | ☐ | 0 | n/a | n/a | n/a |
| C5 Tests + docs | ☐ | 0 | n/a | n/a | n/a |

### Linux reference: done so far

- ✅ Register capture (APPL, DBI header + PCIe cap + port logic, iATU 8 OB + 2 IB, cfg space RC/EP, RTL8168 MMIO 256 B via `ethtool -d`, PHY regs 0-31 via MII ioctl): `linux-reference/raw/*.txt`
- ✅ DT supplies + regulator/GPIO state: `linux-reference/raw/dt_supplies.txt`
- ✅ ethtool / ip -s link / dmesg / interrupts: `linux-reference/raw/`
- ✅ 10/10 cold boots linked at 1000 Mb/s. Power-on to first ping on the RJ45 address: min 58.29 s, median 61.05 s, max 62.52 s. Kernel-relative C8 L0 12.8-15.5 s; r8168 link up 21.2-25.2 s; link-up to DHCP lease 0.10-0.78 s: `linux-reference/raw/cold_boots.jsonl`
- ☐ DHCP time to lease ×10 (isolated), ping -c 1000, iperf3 TCP/UDP both ways 60 s, 1 GB transfer: need a wired Linux lab host
- ☐ Link down/up: operator cue

## Lab host status

- test-pc (2026-11-30): followed `docs/deploy/x86-64-ssd.md` Step 4 (SDWire to host, power on) plus one power cycle; Ubuntu never answered ping/SSH in ~25 min; serial silent. Restored (card to DUT, powered off, released).
- pi-5-2 (2026-11-30): renamed `autoboot.txt.disabled` to `autoboot.txt` to boot Pi OS p2/p3; no network in three boots (one with SDWire round trip + 20 s off). SLM-OS on the same board/port got 192.168.4.97 at once, so the board and port are fine and the Pi OS install is the failing part. Restored (`autoboot.txt.disabled`), powered off, released.

## jetson-nano-2 as-found / changed

As found 2026-11-30 (SD Linux 5.15.148-tegra, UEFI 36.4.7):

- BootOrder `0008,0001,0007,0009,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006`; BootCurrent 0001 (UEFI SD Device). Boot0009 "SLM-OS Direct" and Boot000E "SLM-OS NVMe" both `HD(2,GPT,e0da98ce-...)/\EFI\SLMOS\SLMOS.efi`.
- NVMe ESP (`nvme0n1p2`, SLMOS-ESP): `EFI/SLMOS/SLMOS.efi` 8864840 B sha256 `789cba62...4a1f7d`; `EFI/L4T/l4t.efi` 110592 B sha256 `91db497c...696dcc`. No `\slmos\models`.
- `/root/slmos.elf` sha256 `098f3163...15d6c5`; also `slmos-{1079,1088,1092,A,B,C,D,E,combined,control}.elf`.
- `/usr/local/bin/slmos-kexec` sha256 `3d5e1901...a245b`; backups `.pre-1029` `5ae4acb6...`, `.pre-1057` `bebe9e20...`, `.prev` `34511c95...`.
- systemd: `slmos-autokexec.service`, `slmos-autokexec.target(.wants)`. extlinux labels `primary`, `slmos` (`LINUX /boot/slmos.bin`), `slmos-autokexec`.
- Way back to SD Linux as found: BootOrder falls through to 0001 (SD) on a plain power cycle; verified 11 times on 2026-11-30 (reference cold boots).

Changed: nothing yet.
