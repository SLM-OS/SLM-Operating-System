# #25 final integration hardware session (jetson-nano-2, 2026-11-30 night)

No operator. Server test-pc (192.168.4.136, iperf3 3.16). Times local
(US Pacific) unless marked Z.

## As found (~21:50)

- labctl: jetson-nano-2 health ping/serial ok, power on, online;
  recovery_mode binding desired `released`, relay-a channel 1 last state
  `open`; claims: nic-25-lead holds jetson-nano-2 and test-pc (hold=session).
- jetson-nano-2 running UEFI-direct SLM-OS (uptime 1:10:02): eth0
  192.168.4.93 and usb0 192.168.4.5 bound, TCP shell on 2323; SD Linux
  SSH closed.
- test-pc: enp3s0 only (plus lo), qdisc fq_codel (distribution default),
  /tmp holds bulk_xfer.py, nic25_1g.bin, flap_ping.log, flap_ssh.log,
  slm_flap_ping.log, vlan_arp.py and the iperf3 .deb files from earlier
  sessions (left as found).

## Trips and board changes

| # | When | From -> to | How | Result |
|---|------|-----------|-----|--------|
| 1 | ~21:52 | SLM-OS -> SD Linux | power_cycle, F11 x5, Down+Enter | OK first try: BootCurrent 0001, / on /dev/mmcblk0p1, SSH after ~20 s |
| - | ~21:55 | SD Linux | ESP write (deploy script, BOOT=none) | fsck clean before/after, fresh-mount sha256 79fefa33... |
| 2 | ~21:57 | SD Linux -> SLM-OS | efibootmgr -n 0009 + reboot | banner build 20261201055007 (4accdac6), eth0 bound 43 s after kernel start |
| - | ~22:00-22:06 | SLM-OS | bench run 1 | `slmos/run1` |
| 3 | ~22:06 | SLM-OS -> SD Linux | power_cycle, F11 x5, Down+Enter | OK first try (BootCurrent 0001, / on mmcblk0p1) |
| - | ~22:07-22:14 | SD Linux | bench run 1 | `linux/run1` |
| 4 | ~22:15 | SD Linux -> SLM-OS | efibootmgr -n 0009 + reboot | OK |
| - | ~22:16-22:22 | SLM-OS | bench run 2 | `slmos/run2` |
| 5 | ~22:23 | SLM-OS -> SD Linux | power_cycle, F11, Down+Enter | OK first try |
| - | ~22:25-22:32 | SD Linux | bench run 2 | `linux/run2` |
| 6 | ~22:33 | SD Linux -> SLM-OS | efibootmgr -n 0009 + reboot | OK |
| - | ~22:34-22:40 | SLM-OS | bench run 3 | `slmos/run3` |
| 7 | ~22:41 | SLM-OS -> SD Linux | power_cycle, F11, Down+Enter | OK first try; BootOrder read back unchanged (0009,0001,0008,...) |
| - | ~22:43-22:50 | SD Linux | bench run 3 (the last SD Linux trip: way back verified) | `linux/run3` |
| 8 | ~22:51 | SD Linux -> SLM-OS | efibootmgr -n 0009 + reboot | OK |
| - | ~22:51-22:56 | SLM-OS | c2_final_capture.sh (usb0 control) | `slmos/c2` |
| - | ~22:57 | SLM-OS | c8 dump over the TCP shell, c1_capture.py | `slmos/c1` |
| - | ~22:57-23:08 | SLM-OS | labctl boot_test runs=10, pattern `DHCP bound on eth0: IP=` | 10/10, `slmos/raw/boot_test_10.txt` |
| - | ~23:09-23:22 | SLM-OS | 10 timed cold boots (power_cycle, tools/slmos_cold_boot.sh) | 10/10, `slmos/raw/cold_boots.jsonl`, logs `slmos/cold_boot_logs/` |

Every SD Linux trip (4: trips 1, 3, 5, 7) reached "UEFI SD Device" on the
first try; no misses. Power cycles in the session: 4 (F11 trips) + 10
(boot_test) + 10 (timed cold boots) = 24; reboots from SD Linux: 4.

Board changes: `\EFI\SLMOS\SLMOS.efi` written once (sha256 79fefa33...,
fsck clean before and after, fresh-mount sha); the sha before the write
was not recorded. BootOrder unchanged
(0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006);
BootNext 0009 set and consumed 4 times. SD Linux: NetworkManager state of
Wi-Fi, the USB adapter and enP8p1s0 toggled per Linux run and restored
(managed, up, Wi-Fi on; checked after each run); `/dev/shm` bench files
removed. test-pc: nothing added or left (qdisc, interfaces, /tmp as found;
net_bench.sh re-copied the same /tmp/bulk_xfer.py).

## End state (~23:23)

jetson-nano-2 booted UEFI-direct SLM-OS by its persistent default (last
boot: timed cold boot 10), eth0 192.168.4.93 and usb0 192.168.4.5 bound,
rtl stats 0 errors/resets. Power on. Board lock released.

## Notes

- The ESP holds `\slmos\models\qwen2.5-1.5b-instruct-q4_k_m.gguf`; the
  stub reads it at every boot (about 4.6 s plus 0.6 s hash), which is part
  of every SLM-OS power-on-to-ping figure here (median 48.11 s). The as-found
  ESP listing in PROGRESS.md (2026-11-30 morning) had no `\slmos\models`,
  so earlier component timings may not include it.
- The C2 bundle note says "dev tree e0fa5aa9": the capture script names
  the worktree HEAD at capture time; its kernel source equals 4accdac6
  (the image), later commits change docs/evidence and tools only.
- The labctl boot_test console captures stay in
  `/var/lib/labctl/output/nic25-final-boot-test/`.
