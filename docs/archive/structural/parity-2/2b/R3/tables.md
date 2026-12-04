# R3 builder tables: networking on `sshd.bin`, 2 cold UEFI boots

Facts and counts only; the critic grades. Checklist:
`2b/checklists.md` §R3 (committed be0d04d1, before the run) and Amendment 1
(14553c2c). Raw evidence: `~/slmos-ref/derivatives/parity-2b/R3/`.

Image: `sshd.bin` sha256 b7841fae71d39ec50435861a61a125f8a7836363c9c516b95582171fd01fba03
(main 94f8d160, NET_SSHD=ON), installed as `SLMOS.efi` by a replacing
deploy (`esp-deploy.txt`: `SLMOS.efi sha256=b7841fae71d39ec5`, backup
`SLMOS.efi.prev` e639471193f089e7, fsck clean before and after).

Hosts: test-pc 192.168.4.136 (`enp3s0`) runs every iperf3 client and the
bulk tool; the dev host runs the smoke script (its iperf3 through an ssh
wrapper to test-pc), telnet, the raw TCP client and `nc`.

## Power-ups

| Boot | UTC | Preceded by | Method | Off time | Firmware output | Capture |
|---|---|---|---|---|---|---|
| 1 | ~04:00:55 | SD Linux `systemctl poweroff` 03:59:50 (ping stopped 03:59:59) | `power_off` 04:00:02, `power_on` | ~53 s | yes, `Boot-mode : Coldboot` x2 | `boot-01.txt` |
| 2 | ~04:14:20 | running SLM-OS (R3 boot 1) | `power_cycle` | 15 s | yes, `Boot-mode : Coldboot` x2 | `boot-02.txt` (1431 lines, 45.9 s to `DHCP bound on eth0`) |

Both captures: `SLM-OS v0.4.0 build 20261204034434 (94f8d160)`,
`Boot source: UEFI-direct (EFI stub)`, `efi_rng=32B`, DHCP usb0
192.168.4.5 and eth0 192.168.4.93. `kernel status` (serial, both boots):
`running kernel: SLM-OS 0.4.0 (build 20261204034434, sha 94f8d160)`.

## Steps

| Step | Boot 1 | Boot 2 | Evidence |
|---|---|---|---|
| R3.1 `ifconfig` | eth0 `UP,DHCP(bound),DEFAULT` ether 3c:6d:66:b5:49:08 inet 192.168.4.93; usb0 `UP,DHCP(bound)` ether a0:ce:c8:0e:9a:21 inet 192.168.4.5 | same | `boot-0N-cmds.txt`, `boot-0N-ifconfig.txt` |
| R3.2 | `adduser root: ok`; `iperf3d: listening on port 5201` | same | `boot-0N-cmds.txt` |
| R3.3 smoke | 12 PASS lines + `net-smoke: PASS`, exit 0 (eth0 iperf3 941.4, usb0 iperf3 285.2 Mbit/s, 5 s) | 12 PASS + `net-smoke: PASS`, exit 0 (eth0 941.4, usb0 315.9) | `boot-0N-smoke.txt` |
| R3.4 eth0 rx (test-pc -> board) | 941.3 / 941.4 / 941.3, median **941.3** | 941.3 / 941.3 / 941.3, median **941.3** | `iperf3/boot-0N-eth0/eth0_dutrx_run*.json` |
| R3.4 eth0 tx (board -> test-pc) | 940.4 / 940.4 / 940.4, median **940.4** | 940.4 x3, median **940.4** | `.../eth0_duttx_run*.json` |
| R3.5 eth0 down | `eth0: flags=ADMIN-DOWN,STATIC`, inet 0.0.0.0; usb0 `UP,DHCP(bound),DEFAULT`; `[INFO] net: default route via usb0` | same | `boot-0N-cmds.txt` |
| R3.6 route / MAC | `192.168.4.5 dev enp3s0 src 192.168.4.136`; ping 2/2; neigh `a0:ce:c8:0e:9a:21 REACHABLE`; ping .93 0/2, neigh `INCOMPLETE` | same | `boot-0N-route-arp-before.txt` |
| R3.7 usb0 rx (test-pc -> board) | 312.8 / 299.7 / 310.7, median **310.7** | 310.9 / 317.5 / 304.5, median **310.9** | `iperf3/boot-0N-usb0/usb0_dutrx_run*.json` |
| R3.7 usb0 tx (board -> test-pc) | 326.6 / 326.9 / 326.5, median **326.6** | 327.0 / 326.9 / 326.8, median **326.9** | `.../usb0_duttx_run*.json` |
| R3.7 neigh after | .5 `a0:ce:c8:0e:9a:21 REACHABLE`; .93 `FAILED` | same | `boot-0N-route-arp-after.txt` |
| R3.7 counters (see note 1) | netstat RX +1,237,712,044 B >= iperf3 to-board 1,154,368,768 B; TX +1,309,407,817 B >= from-board 1,228,341,245 B | RX +1,250,338,235 >= 1,166,530,520; TX +1,310,695,347 >= 1,229,389,821 | `boot-0N-cmds.txt` (netstat before/after), JSON `sum_received.bytes` / `sum_sent.bytes` |
| R3.8 eth0 up | `eth0 up (DHCP restarted)`; `eth0: flags=UP,DHCP(bound),DEFAULT` inet 192.168.4.93 | same | `boot-0N-cmds.txt` |
| R3.9 telemetryd | host `nc` 8 s: 27 lines, banner `# SLM-OS telemetryd v1`, 24 `tel.` lines (first `tel.cpu seq=13 ts=416159 ...`); status `opened=1 closed=1 ... delivered=24 dropped=0` | 27 lines, banner, 24 `tel.` lines (first `tel.cpu seq=7 ts=741663 ...`); status `delivered=24 dropped=0` | `boot-0N-telemetry.txt`, `boot-0N-cmds.txt` |
| R3.10 telnet (usb0 .5:2323) | `Connected to 192.168.4.5`; `kernel status` -> `running kernel: SLM-OS 0.4.0 (build 20261204034434, sha 94f8d160)`; telnetd `accepted=2` -> `accepted=3` | same reply; `accepted=2` -> `accepted=4` (the after-read followed the raw TCP session too) | `boot-0N-telnet.txt`, `boot-0N-cmds.txt` |
| R3.11 raw TCP (eth0 .93:2323) | banner (86 B, IAC WILL ECHO/SGA, DO NAWS/TTYPE), `kernel status` -> same `running kernel` line, `slmos>` | same | `boot-0N-rawtcp.txt` (reply); `rawtcp-invocations.txt` (destination 192.168.4.93:2323 and time: boot 1 command `date -u` 04:08:41Z, boot 2 04:27:21Z; see note 5) |
| R3.12 | `iperf3d: stopped` | same | `boot-0N-cmds.txt` |

## Recorded, not in the bar: 1 GiB bulk over usb0 (eth0 down)

File `/tmp/parity2b-1g.bin` on test-pc, sha256
ba738ae6dc3d68eb699e4d59588e853d91bb85dc412ac0f98e688161a84a3ba2.

| Boot | Direction | Attempt | Result | File |
|---|---|---|---|---|
| 1 | test-pc -> board | 1 | 1073741824 B, 28.044 s, 306.3 Mbit/s, sha_match true | `boot-01-bulk-to-board.txt` |
| 1 | board -> test-pc | 1 | 1073741824 B, 26.203 s, 327.8 Mbit/s, sha256 = file's | `boot-01-bulk-from-board.txt` |
| 2 | test-pc -> board | 1 | ConnectionRefused: `bulk listen` had been garbled to `ulk` by the echo bug (#1160), nothing listening | `boot-02-bulk-to-board.txt` |
| 2 | test-pc -> board | 2 | 1073741824 B, 27.871 s, 308.2 Mbit/s, sha_match true | `boot-02-bulk-to-board-retry.txt` |
| 2 | board -> test-pc | 1 | host listener timed out on accept; board `bulk: failed ... connection failed or reset during send` (the background listener had not bound when `bulk send` ran: an operator sequencing error) | `boot-02-bulk-from-board-try1-listener-race.txt` |
| 2 | board -> test-pc | 2 | listener confirmed with `ss` first; 0 bytes received; board `bulk: sent ... from-DUT: 0 bytes acked`. Cause: `bulk_send_start` sends 0 bytes after a failed send (`kernel/net/bulk_xfer.c:789-792`), filed #1346 | `boot-02-bulk-from-board-try2-zero-bytes.txt` |
| 2 | test-pc -> board | 3 | re-upload to reset the store state: 1073741824 B, 28.137 s, 305.3 Mbit/s, sha_match true | `boot-02-bulk-to-board-try3.txt` |
| 2 | board -> test-pc | 3 | 1073741824 B, 26.202 s, 327.8 Mbit/s, sha256 = file's | `boot-02-bulk-from-board.txt` |

## Notes

1. R3.7's checklist cell says "board `ifconfig` shows usb0 RX/TX counters";
   SLM-OS `ifconfig` prints no counters, so `netstat` (aggregate across
   interfaces) was read before and after the usb0 runs, with eth0
   administratively down for the whole window. The aggregate also counts
   any other traffic in that window (the iperf3 control connections, ARP),
   so it is an upper bound on usb0's share; the cell asks only for growth >= the
   transferred bytes.
2. Serial echo is garbled by #1160 (first characters of each echoed command
   line); replies are not affected. The boot 2 `bulk listen` lost its `b` in
   transit and ran as `ulk` (`Unknown command`); it was re-sent.
3. Transcripts of serial replies (`boot-0N-cmds.txt`) were copied from the
   labctl tool results; host-side files were written by the host commands
   themselves. Times in transcripts are approximate.
4. R2's UEFI xload attempts ran on these two boots after R3.11, before
   R3.12 (Amendment 1).
5. Added after critic r1 (R3.11 evidence): `rawtcp.py` prints only the
   banner and reply. The invocations themselves are machine-written in the
   session's Claude Code JSONL log; `scripts/extract-rawtcp.py` pulled both
   records verbatim into `R3/rawtcp-invocations.txt`: the exact command
   (`rawtcp.py 192.168.4.93 2323 "kernel status" | tee .../boot-0N-rawtcp.txt`),
   the tool-call and result log timestamps (04:08:39.665Z / 04:08:41.145Z;
   04:27:20.552Z / 04:27:22.009Z) and the full output, starting with the
   command's own `date -u` line. The outputs equal `boot-0N-rawtcp.txt` byte for byte except the
   final `slmos> ` prompt's trailing space, which the log's copy of the
   tool output trims (checked: first difference at byte 355 of 356).
   Nothing was re-run. `boot-01-cmds.txt` lines 175-177 had impossible
   times (R2 04:09-04:16Z, `iperf3d stop` ~04:17Z); corrected in place
   with a correction note, re-derived from `R2/uefi-01-xload-*.txt`.
