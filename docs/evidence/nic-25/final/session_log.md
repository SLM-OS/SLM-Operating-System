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
