# #25 RTL8168 native Ethernet under UEFI-direct boot: progress

Branch `nic-25/rtl8168-uefi`. Target board jetson-nano-2 only. Epic #1252 item (a).

Dates are local (US Pacific). Raw capture headers inside evidence files may carry UTC timestamps as recorded.

## Settled decisions (2026-11-30)

- 2026-11-30: offload capability (TSO/SG/tx-vlan) and CPU per byte are judged by the critics but are NOT hard floors; pass/fail stays on correctness, reliability and >=90% throughput (John).
- 2026-11-30: PHY MCU patch (#1301) stays tracked in the issue, not ported (John).
- 2026-11-30: net_pump NAPI conversion tested on hardware: NO CPU saving (the existing mode already sleeps until the MSI-X wake between packets: 6.2 M sleeps, 6.6 M IRQ wakes over the A/B; 'wake' made UDP-TX worse, 73.6% vs 26.3%). The earlier lead claim that busy-polling was the main CPU cost was WRONG; the cost is per-packet work (2 RX copies, cache maintenance, sw TCP/UDP csum) plus accounting (SLM-OS whole-system busy vs Linux per-process). A like-for-like comparison needs Linux whole-system /proc/stat busy during the bench: capture at the final run.

| Topic | Decision |
|-------|----------|
| kexec path | Must not crash; refuses cleanly with a clear diagnostic (working is optional) |
| iperf3 / bulk-transfer host | test-pc running Ubuntu 192.168.4.136 (back up 2026-11-30 after John fixed the SSD; iperf3 3.16 installed by .deb because apt is blocked by a half-installed kernel package) |
| SLM-OS throughput tool | SLM-OS gains a minimal iperf3-protocol client and server (TCP + UDP, `-R`, `-t`), so one stock iperf3 on the lab host drives both bundles |
| Link flap | Operator pulls and replugs the RJ45 on cue; Linux flaps batched with the remaining Linux bench run |
| 1 GB transfer axis | Raw-TCP protocol in `tools/bulk_xfer.py` (DUT :5002 receive into RAM + sha reply; DUT sends back to server :5003). `xput` is hex-framed over the shell and can't be compared; C3 implements this protocol in SLM-OS |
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
| Linux reference | ✅ complete | n/a | n/a | none | `linux-reference/bundle.json`, `raw/` |
| C1 PCIe C8 cold bring-up | ✅ passed critic round 2; ✅ boot-code review closed (iter 5 merged 717cc5ca: per-boot QEMU UEFI assertions, static_asserts, docs; re-review r3 found W1/W2/W3/N1-N4 fixed, the r3 warning fixed in iter 5, verified by the lead from the diff); hardware confirmation of the prereloc path pending (C4/integration) | 2 | R2 (SLM-OS=B): SLM-OS better overall. link =, enumeration = (SLM-OS more consistent: I/O off, Linux's EP I/O BAR outside its own bridge window), iATU = (SLM-OS cleaner), interrupt route SLM-OS (500/500 burst, 16.5 us median; kinds differ, real-traffic proof comes with C2), supplies =, RC config SLM-OS (no latched APPL status), reliability = 10/10, link-up time SLM-OS (39.16 vs 51.65 s median, spread 0.32 vs 2.75 s) | follow-up: prove MSI target page 0x80D10000 reserved (C1); real-traffic IRQ counts, EP 0x70F, 0xB30 LTR (C2); optional OB3 disable | `slmos/c1/` |
| C2 RTL8168 driver | ✅ PASSED (critic R4, review R6). Iter 8 (cap) merged (4e06ea91); its review R7: 0 critical, 2 warnings fixed by the lead (ANER comment/note accuracy; capture script now streams the VLAN helper over stdin with python3 -I, abort trap restores autoneg, fewer shell sessions vs #1107). Remaining nits, not blocking: clear Config5 LanWake / Config2 PME when no wake source (as r8169/r8168 do), fake NIC to model the Cfg9346 lock, document that `rtl speed` reverts on re-open | 8 | R4 (SLM-OS=B): SLM-OS equal or better on every correctness axis: better ping (p50 0.215 vs 0.530); = chip, link, RX/TX cfg, C+, IntrMask, feature truthfulness, WoL, rings, hygiene; tie on PHY microcode (ROM shown harmless on this link). Capability/CPU judged, not a floor | fixes sent: W1-W3 + nits a-g; EEE match r8168; PHY 0xA428/0xA42A; MMD dump; RX csum status; TX csum + SG (lwIP side to C3); TSO off [fixed]; truthful WoL report; IntrMask 0x013F (beat Linux); ERI 0x1E0 readback; EP 0x70F, 0xB30 LTR | `slmos/c2/` |
| C3 Network integration + perf | ✅ passed critic round 2 (small evidence polish routed, code only) | 3 | R2 (SLM-OS=B): SLM-OS better; Linux FAILS the bar (3069 UDP datagrams lost in warm-up). TCP-RX =, TCP-TX SLM-OS (940.6 vs 931.5), UDP-RX =, UDP-TX SLM-OS (950 vs 926; SLM-OS jitter +6 us, near-cosmetic), ping SLM-OS (0.212 vs 0.530, unimodal), 1 GiB = (noise), DHCP SLM-OS median, errors =, CPU not comparable (whole-system vs per-process) | iter 3: TCP timestamps/PAWS, rx window >= 1 MB + netem 5 ms proof, iperf3 UDP TEST_RUNNING timing + packet-count reconciliation, iperf3 CPU reporting, server-side retransmit corroboration, counter consistency, DHCP per-phase log, label synthesised ip text. Lead: counter before/after deltas, 3 repeats, drop omitted intervals in make_bundle, MSS/TCP options in bundle, interleave Linux+SLM-OS at integration | `slmos/c3/` |
| C4 Robustness + boot paths | ✅ PASSED 2026-12-01 (blind critic r2: SLM-OS >= Linux on every axis; operator flaps on 45909305 median 0.395 s vs Linux 0.85, cable-absent hot-plug to lease 0.028 s, 0 resets; see log below). Earlier: iter 2 hardware done, merged (ab1f8af1): cold boots 10/10, power-on to ping median 47.25 s (Linux 61.05); warm reboots 10/10 (median 41.51 s); kexec refusal 3/3 rc=-21 clean; prereloc stub path on all 20 boots; persistent default UEFI-direct (BootOrder 0009,0001,...). Operator flaps 2026-11-30: 5/5 recovered, but replug-to-ping 5.58-5.98 s vs Linux 0.85 s median: LOSS. Root cause: TX stalls after link up until the 5 s TX watchdog reset (resets 5, tx_timeouts 5). Cable-absent boot OK (no block), hot-plug 5.6 s, same stall. Routed to C2 (driver fix, holds board), operator re-test after | 1 | n/a (no hardware evidence yet) | hw session (plan `slmos/c4/hw-plan.md`) requires C1+C2; C1 to add guard inside pcie_tegra_read_snapshot; scripts/jetson-uefi-deploy.sh lacks ESP fsck + fresh-mount sha (C2 used a hygiene wrapper); CDC-ECM coexistence resolved by C3 | `slmos/c4/` |
| C5 Tests + docs | ✅ PASSED: regression audit (30 fixes fail on revert), all suites/builds green, docs complete. slmos-review R1-R3 findings all fixed (C5 iters 3-4 merged b9ff8e14; last two doc warnings, a jetson-boot.md recovery step / lab-operations silent-console expectation and pre-confirming the menu-choice token in kexec guide, UEFI Shell path B and the SD-Linux troubleshooting row, fixed by the lead in ecfcf67a) | 2 | n/a (docs) | merge, then review clean | `slmos/c5/regression-audit.md` |

### Linux reference: done so far

- ✅ Register capture (APPL, DBI header + PCIe cap + port logic, iATU 8 OB + 2 IB, cfg space RC/EP, RTL8168 MMIO 256 B via `ethtool -d`, PHY regs 0-31 via MII ioctl): `linux-reference/raw/*.txt`
- ✅ DT supplies + regulator/GPIO state: `linux-reference/raw/dt_supplies.txt`
- ✅ ethtool / ip -s link / dmesg / interrupts: `linux-reference/raw/`
- ✅ 10/10 cold boots linked at 1000 Mb/s. Power-on to first ping on the RJ45 address: min 58.29 s, median 61.05 s, max 62.52 s. Kernel-relative C8 L0 12.8-15.5 s; r8168 link up 21.2-25.2 s; link-up to DHCP lease 0.10-0.78 s: `linux-reference/raw/cold_boots.jsonl`
- ✅ Network bench (2026-11-30, server test-pc Ubuntu 6.17 at 1000 Mb/s, driven from the server; nano-2 Wi-Fi and USB adapter down so only the RJ45 carries traffic; tools `net_bench.sh`, `bulk_xfer.py`, `make_bundle.py`):
  - DHCP ×10 (`dhclient -1`, NM unmanaged): median 0.235 s, 9/10 at 0.20-0.34 s, one 5.12 s (client retransmit)
  - ping -c 1000 -i 0.05 from server: 0% loss; RTT p50 0.530, p99 0.543, max 0.591 ms
  - iperf3 60 s: TCP DUT-RX 941.4, DUT-TX 931.5 Mbit/s (0 retransmits); UDP -b 950M DUT-RX 950.0, DUT-TX 926.0 Mbit/s, 0% loss. 90% TCP floor for SLM-OS: 847.3 RX / 838.4 TX Mbit/s
  - 1 GiB bulk (OS-neutral raw-TCP protocol in `bulk_xfer.py`, DUT stores in RAM, sha256 checked): to DUT 9.127 s (941.1 Mbit/s), from DUT 9.172 s (936.5 Mbit/s), both sha match
  - NIC error counters after the bench: all 0
- ✅ Link flap (2026-11-30, John pulled the cable on cue, ~10 s each, Wi-Fi off and USB adapter unmanaged+down): 5/5 recovered; replug-to-first-ping 1.355, 0.774, 0.645, 0.855, 1.084 s (median 0.85); carrier-down 14.3-16.4 s as seen by r8168; an ssh session held across all 5 pulls survived. One earlier attempt discarded: NetworkManager brought the USB adapter back mid-pull (it also re-enumerated, renamed from eth0, 1 s after the RJ45 went down); its lines remain in `raw/link_flap_{ping,dmesg}.txt` as entry 1. Tool: `tools/flap_analyze.py` (duration-only, no cross-clock sync)

## C1 iteration 1 findings (2026-11-30)

- 10/10 UEFI-direct cold boots reached L0 (LTSSM 0x11, Gen1 x1), RC 10de:229c, EP 10ec:8168, BARs at Linux's addresses, MSI-X vector 0 delivered through the DesignWare MSI controller (GIC SPI 357) on every boot.
- Real cause of the old POLLING.COMPLIANCE stall: **lead (3)**. With VDD_3V3_PCIE off (`c8 off supply`, `c8 up novreg`) the link stops at LTSSM 0x03 / APPL_DEBUG 0x18, the April kexec numbers exactly; driving PAA.05 high gives L0. Lead (1) not causal on this path: APPL_PINMUX reads 0x3800 after the APB reset release (the reset clears edk2's override bits); the code still clears bits 4/5 like Linux. Lead (2): UEFI leaves PAA.05 driven high. Also fixed: the old probe used Type 1 config requests for bus 1 (needs Type 0).
- Power-on to L0: SLM-OS 57.6 / 60.8 / 61.7 s (min/median/max) vs Linux 49.8 / 51.7 / 52.5 s (derived, see `tools/c1_slice.py`).
- labctl defect seen: `power_cycle` returned "Error executing tool" once (boot 8) and left the board off; `power_on` recovered.

## C2 iteration 1 hardware result (2026-11-30)

- UEFI-direct boot, final image sha256 `9879a244...`: RTL8168H (CFG_METHOD_30, XID 0x541), MAC 3c:6d:66:b5:49:08, PHY MCU code 0x0083 already present, link 1000/full, eth0 DHCP 192.168.4.93 and default route, usb0 up alongside. 1000 pings from test-pc: 0% loss, avg 0.104 ms, max 0.172 ms (Linux: avg 0.463, max 0.591). `rtl stats` 0 errors/drops/overflows/resets.
- Fixed on hardware: double init() (net_attach_pending race, now C3's to fix in the net layer), RX checksum decode (ICMP counted as csum failures), BMCR autoneg restart sequence.

## Lead to-do

- ✅ 2026-11-30 integration matrix at 10f4ba7f (origin/main unmoved, no rebase needed): make test PASS, make test AI_SCHED=ON PASS, make kernel + test-qemu-uefi PASS (in-place, relocated, vetoed fallback, model delivery), check-braces 0 violations (12 configs), PLATFORM=RASPI5 build OK, PLATFORM=X86_64 build OK, default PLATFORM=JETSON_ORIN_NANO build OK: banner `build 20261201054517 (10f4ba7f)`, slmos.bin sha256 `bd8d2ab73c88354705eda0bdb437757f707bca18e70139c72e6344b28fbb6f7f`.
- ✅ 2026-11-30 night: integration hardware run (merged 2b16f56f; docs/evidence/nic-25/final/). Image `build 20261201055007 (4accdac6)`, slmos.bin sha256 `79fefa33...ce18f`, deployed via BOOT=none (fsck clean, fresh-mount sha match). Interleaved bench, 3 runs per OS, medians: TCP DUT-RX 941.5 vs 941.5, DUT-TX 940.6 vs 934.7; UDP RX 950 (0 loss) vs 950 (0.004% loss), TX 950 (0 loss incl. warm-up) vs 926.7 (3018 lost in warm-up every run); ping p50/p99 0.213/0.229 vs 0.335/0.542 (one 8.87 ms outlier in SLM-OS run 1); DHCP wire 0.033 vs 0.037 s; 1 GiB from DUT 9.144 vs 9.128 s; 1 GiB to DUT 9.656 vs 9.126 s (94.5%, regression vs C3 iter 3's 9.139: routed to C3); all error-counter deltas 0. Comparable whole-system CPU (% of one CPU, SLM-OS vs Linux /proc/stat): TCP RX 77.2 vs 112.2, TCP TX 30.4 vs 29.7, UDP RX 57.7 vs 116.0, UDP TX 27.5 vs 124.1, so SLM-OS is equal or better everywhere; the earlier 3-10x gap was the per-process vs whole-system measurement artefact. boot_test 10/10 (42.3-47.2 s to DHCP bound); 10 timed cold boots: power-on to ping median 48.11 s vs Linux 61.05 s. C2 capture: VID 5 0/10 replies (rx_vlan_dropped +10), VID 0 10/10; 100/full and 10/full links up with 200/200 pings; 3 linkflaps, 0 resets. C1 capture: APPL and iATU identical to C1's evidence; MSI target now the reserved page 0x80D42000. SD Linux reached 4x via the single pre-confirmed F11x5 + Down/Enter, all first try (way back verified). BootOrder unchanged. The GGUF the stub reads lives on the NVMe ext4 partition (`nvme0n1p1:/slmos/models`, per docs/deploy/jetson-uefi-direct.md), not the ESP; it was present throughout (C1 measured its ~4.3 s read), so earlier boot timings include it too.

- ✅ 2026-11-30: Linux-side EEE via `ethtool --show-eee` (`linux-reference/raw/eee.txt`: enabled - active, Tx LPI 12 us, 100/1000 full both ends) and ERI 0x1E0 = 0x08000000 (`eri_1e0.txt`). MMD via MII ioctl reads all zeros under r8168, so it is not used. EP 0x70F is already in `cfg_ep.hex`.
- ✅ 2026-11-30: Linux DHCP re-timed on the wire, first DISCOVER to ACK, x10 (`linux-reference/raw/dhcp_10_wire.jsonl`, tool `tools/dhcp_wire_time.py`): 0.030-0.044 s, median 0.036 s. That is the definition comparable to SLM-OS's in-stack DHCP-start-to-bound; the older `dhcp_10.jsonl` (whole `dhclient -1` run, median 0.235 s) is kept for the record.
- ✅ Tools: make_bundle.py drops omitted/malformed iperf3 intervals and reports omitted-interval loss, negotiated MSS and malformed-interval count; net_bench.sh REPEAT=N for iperf3. Linux bundle regenerated: UDP DUT-TX omitted-interval loss 3069 now visible.
- ✅ 2026-12-01 (John's choice, done 14:00-14:20, see below): operator re-test of SLM-OS flaps (5 pulls) + cable-absent boot on the final image, batched with the final integration run. C4's blind critic round waits for that evidence (the 2026-11-30 flap axis is a known loss pending C2's TX-stall fix).
- ☐ Final run: Linux whole-system CPU from /proc/stat during the bench (same normalisation as SLM-OS: non-idle ticks over all CPUs / one CPU's wall); interleave Linux and SLM-OS benches A/B/A/B with 3 repeats per axis; check the server's CPU split before claiming sub-1% wins.
- ☐ Per-OS capture: counter snapshots before and after the bench (deltas), at integration.
- ☐ Integration: run the final Linux and SLM-OS benches in the same session, interleaved.
- ✅ 2026-11-30: slmos-review of C1's boot-code change (d705d084): no criticals; W1 latent copy-safety gap (copy now runs under UEFI's live MMU/stack; destination check still allows BootServices/Loader code+data), W2 BSS zero untested, W3 stale docs. Edge cases 1/3/4/5/6 hold, 2 and 7 do not. Routed to C1 iteration 3 (code only); C4's 10-boot run verifies on hardware. Re-review after the fix.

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

Changed:
- 2026-11-30 (C3 iter 3): ESP SLMOS.efi replaced 2x (final e50be06a...); netem added/removed on test-pc.
- 2026-11-30 (C2 iter 7): ESP SLMOS.efi replaced 2x via the deploy script, final sha256 `c9168e25cf2c...5202` (71caee6d); SD Linux booted 5x via F11; one-shot `efibootmgr -n 000E` used 3x (consumed); BootOrder unchanged (0009 first); test-pc: vlan5 created and deleted, /tmp/vlan_arp.py left.
- 2026-11-30 (C2 iter 5 + fix): `\EFI\SLMOS\SLMOS.efi` replaced 6x via the deploy script (fsck + fresh-mount sha each time), final sha256 `49cd9ba0b04a...5930` (35a1c597); SD Linux booted 6x via F11; BootOrder unchanged (0009 first).
- 2026-11-30 (C4 iter 2): `\EFI\SLMOS\SLMOS.efi` now sha256 `44f5accb...0865fc` (2 writes, fsck clean); BootOrder changed from `0008,0001,0007,0009,...` to `0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006` (UEFI-direct SLM-OS is the persistent default; no BOOTAA64.efi); way back to SD Linux: F11 -> UEFI SD Device (verified before and after), or UEFI Shell FS3:\EFI\L4T\l4t.efi (NVMe rootfs); restore with `efibootmgr -o 0008,0001,0007,0009,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006`. Added /root/slmos-25c4.elf and /root/kexec-25c4*.log on the SD rootfs.
- 2026-11-30 (C3 iter 2): `\EFI\SLMOS\SLMOS.efi` replaced 3x, final sha256 `84cc1adc...`; fsck + fresh-mount sha each time; BootNext 000E one-shot each boot.
- 2026-11-30 (C2 iter 2): `\EFI\SLMOS\SLMOS.efi` replaced, final sha256 `56ee087dd172...786b`; fsck clean; BootNext 000E twice; BootOrder unchanged.
- 2026-11-30 (C2): `\EFI\SLMOS\SLMOS.efi` replaced twice, now sha256 `9879a2444f2b...72f1b` (9127424 B); fsck.vfat -n before/after + fresh-mount sha each time; BootNext 000E set and consumed twice; BootOrder unchanged; no GGUF was on the ESP.
- 2026-11-30 (C1 follow-up): no board change.
- 2026-11-30 (C1): `\EFI\SLMOS\SLMOS.efi` replaced, now sha256 `769bd4f3...3e3f`. `\EFI\BOOT\BOOTAA64.efi` installed for the cold-boot run, then removed (power cycle returns to SD Linux). Way back verified twice via F11 → "UEFI SD Device". fsck.vfat -n + fresh-mount sha after each ESP write. BootOrder and entries unchanged.
- 2026-11-30 (lead): Linux bench toggled Wi-Fi/USB adapter and NM management of enP8p1s0, all restored.

### 2026-12-01 early: C3 iteration 5 (bulk to-DUT regression)

- ✅ Cause was the sender, not SLM-OS: tools/bulk_xfer.py set SO_SNDBUF 4 MiB, which test-pc's wmem_max (212992) clamps to ~416 KB and which disables autotuning; the sender stalled ~2 ms per 1 MiB chunk with the DUT window open and 0 retransmits. Same DUT image, sender A/B: old tool 9.178/9.607/9.490 s; SO_SNDBUFFORCE 9.128-9.129 (4/4); no SO_SNDBUF 9.128-9.129 (3/3). Tool fixed (a47d65ec). Five DUT-side changes tested one at a time all stayed bimodal (ruled out).
- ✅ Kept on the DUT for CPU (CPU 0 ~85% to ~70% during a receive): RX straight into PBUF_POOL, 64-bit `slm_chksum`, word-copy `slm_memcpy` (the kernel memcpy copies byte by byte), `net rx|chksum|memcpy` A/B switches, CPU % in `bulk status`, two host tests.
- ✅ Final image c147e1a1 (clean build of a47d65ec) on the ESP: bulk to-DUT 9.145/9.147/9.140 s, from-DUT 9.142-9.143 s, sha256 match; TCP 941.5/940.6, UDP 0% loss both ways, ping 0.209 ms (evidence final/slmos/bulk_fix/).
- ☐ slmos-review of 98c5febf..31d73a20 and the integration matrix at the new HEAD (running).
- ☐ Linux to-DUT reference rerun with the fixed tool (the 9.127 s reference used the old tool); running.
- ✅ Linux to-DUT rerun with the fixed tool (900d41dd, linux-reference/raw/bulk_fixed_tool/): 9.320 s median over 10 runs (one at 9.134), from-DUT control 9.143 s; same-boot A/B old tool 9.327 vs fixed 9.320, so on this boot the Linux receiver, not the sender buffer, set the time (schedutil at 25W, policy4 729.6 MHz sampled; cause not investigated). The earlier 9.127 s was not reproduced. For the comparison the Linux to-DUT reference is reported as a range, 9.127-9.320 s by boot, and the 9.127 s best case stays the bar: SLM-OS 9.140-9.147 s is 0.14-0.22% behind it, not claimed better.
- ✅ C3 iterations 6-7 (aa1b8362, 5176601e): slmos-review W1-W4 fixed; iteration 7 adds `make test PLATFORM=X86_64` (the direct-RX test assumed the 1024-pbuf gigabit pool) and fixes net_pump's idle sleep on x86-64 (sleep_ms was an unwakeable TSC loop; now task_sleep_ms, the same function on ARM64). Final re-review of aa1b8362..5176601e: nothing above nit; C3 passes. The lead's integration matrix now runs `make test PLATFORM=X86_64` too.
- ✅ 2026-12-01 early: final image re-staged (e7962b9c; final/slmos/final_image_45909305/). Clean Jetson build of 45909305, slmos.bin sha256 42b3b2b2...042a, banner `build 20261201101958 (45909305)`; ESP SLMOS.efi c147e1a1... to 42b3b2b2... via BOOT=none from SD Linux (fsck clean before/after, fresh-mount sha match; BootOrder unchanged). Boots UEFI-direct, prerelocated flag 2, C8 L0, eth0 bound 46.8 s after kernel start. Sanity: ping 200/200 (avg 0.248 ms, one 6.5 ms outlier), iperf3 TCP 941.5 / 940.6 Mbit/s with 0 retransmits, bulk to-DUT 9.141/9.142/9.140 s with sha match, no error counter moved. The F11 path missed once (silent boot manager), and the second power cycle worked; the docs already say a missed window costs a power cycle. The matrix at 5176601e (incl. `make test PLATFORM=X86_64`) is green; 45909305 adds comment-only fixes (make test re-run: pass).
- ✅ 2026-12-01 14:00-14:20 (John pulled the cable on cue, ~10 s each, image 45909305; evidence `slmos/c4/raw/final_45909305/`): 5/5 recovered; replug-to-first-ping 0.440, 0.395, 0.459, 0.389, 0.375 s (median 0.395; Linux 0.85; the morning's image 5.58-5.98 s); carrier-down 15.1-17.8 s; resets 0, tx_timeouts 0 across all five; a TCP shell session over eth0 (test-pc, tcp_hold.py, 2323) held across all five (297 ok, never closed). Cable-absent boot: shell in ~46 s, eth0 DHCP deferred until link-ready, hot-plug link-up to lease 0.028 s (morning: 5.608 s with one TX-watchdog reset), resets 0. Side finding: usb0 (CDC-ECM) RX froze around pull 1 after ~11.5 h uptime with its link still reading connected (adapter untouched; cause and trigger not established), filed #1305; it came back after the power cycle.
- ✅ C4 blind critic round 2 (packet: flaps, raw pings, carrier, held session, cold boots, cable-absent; key A=SLM-OS, B=Linux): all 30 flap numbers recomputed to the ms on both sides; SLM-OS >= Linux on every axis: replug-to-ping median 0.395 vs 0.855 s (max 0.459 vs 1.355, spread 0.08 vs 0.71), cold boot power-on-to-ping median 48.1 vs 61.1 s (spread 1.0 vs 4.2, 10/10 both), no anomalies on SLM-OS (Linux: server re-ARP with `Destination Host Unreachable`/ENOBUFS bursts in 3 of 5 pulls, 2 isolated losses), cable-absent boot clean. SLM-OS held session: 5 gaps of 27-28 s, each resuming 10-12 s after ping (TCP RTO backoff). Critic flagged the Linux session file as not crossing the link: a lead staging error, not Linux behaviour. The 2026-11-30 Linux hold was `ssh ... 'while true; do date +%s; sleep 1; done'`, so its timestamps are the DUT's clock at generation (TCP delivered the buffered lines after each outage), while the SLM-OS file is server-side receive time; the packet described both as answer times. Linux survival rests on the log continuing past the last pull with no ssh exit. Critic's other notes (pull durations 14-18 s not controlled, server ARP not pinned, Linux ping file an excerpt) do not change the SLM-OS verdict: SLM-OS's slowest pull beats Linux's fastest pull that had no re-ARP (0.459 vs 0.645 s). **C4 passes.**
- ☐ Next: final whole-system blind critique (running), final report.
