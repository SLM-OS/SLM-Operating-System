# R3 (networking) blind critic, round 1

Inputs read: `2b/checklists.md` §R3 and Amendment 1, `2b/R3/tables.md`,
`2b/images/build-summary.txt`, `2b/scripts/`, `scripts/tests/jetson-uefi-net-smoke.sh`,
`docs/evidence/usb0-1318/bench.sh`, and the raw captures in
`~/slmos-ref/derivatives/parity-2b/R3/`. Every number below was recomputed
from the raw files. Paths are relative to that capture directory unless
they start with `2b/`.

## Verdict table

| Cell | Verdict | Kind | Evidence | Fix |
|---|---|---|---|---|
| Identity: image, boots 1 and 2 | PASS | | `esp-deploy.txt:4` `SLMOS.efi sha256=b7841fae71d39ec5` = first 16 hex of `sshd.bin` in `2b/images/build-summary.txt`; banner `boot-01.txt:1067`, `boot-02.txt:1067` `build 20261204034434 (94f8d160)`; `kernel status` sha 94f8d160 in `boot-01-cmds.txt:10`, `boot-02-cmds.txt:9`; `[SSHD] listening on port 2222` (NET_SSHD build) `boot-01.txt:1418` | |
| Cold boot, UEFI-direct, boots 1 and 2 | PASS | | `Boot-mode : Coldboot` at `boot-01.txt:5,424`, `boot-02.txt:5,424`; `Boot source: UEFI-direct (EFI stub)` at `:1072` in both | |
| Pre-registration | PASS | | checklist be0d04d1 committed 2026-12-04T00:05:21Z, Amendment 1 14553c2c 03:49:50Z; earliest R3 capture file 03:59Z (`esp-deploy.txt`), first boot capture 04:01Z | |
| R3.3 smoke 12/12 + `net-smoke: PASS`, boot 1 | PASS | | `boot-01-smoke.txt:1-13`: 12 lines match the checklist regex, 0 FAIL, line 13 `net-smoke: PASS` | |
| R3.3 smoke, boot 2 | PASS | | `boot-02-smoke.txt:1-13`, same counts | |
| R3.4 eth0 median >= 900 both directions, boot 1 | PASS | | rx 941.3, tx 940.4 (`iperf3/boot-01-eth0/*.json`, host 192.168.4.93, local 192.168.4.136) | |
| R3.4 eth0, boot 2 | PASS | | rx 941.3, tx 940.4 (`iperf3/boot-02-eth0/*.json`) | |
| R3.7 usb0 median rx >= 275.6, tx >= 294.1, boot 1 | PASS | | rx 310.7, tx 326.6 (`iperf3/boot-01-usb0/*.json`, host 192.168.4.5); eth0 `ADMIN-DOWN` inet 0.0.0.0 `boot-01-cmds.txt:53-55`; neighbour MAC a0:ce:c8:0e:9a:21 before and after (`boot-01-route-arp-before.txt:14`, `-after.txt:1`) | |
| R3.7 usb0, boot 2 | PASS | | rx 310.9, tx 326.9 (`iperf3/boot-02-usb0/*.json`); `boot-02-cmds.txt:52-54`; `boot-02-route-arp-before.txt:14`, `-after.txt:2` | |
| R3.9 telemetryd, boot 1 | PASS | | `boot-01-telemetry.txt:1` banner, 24 lines match `/^tel\.[a-z]+ seq=\d+ ts=\d+/`; `delivered=24` `boot-01-cmds.txt:151` | |
| R3.9 telemetryd, boot 2 | PASS | | `boot-02-telemetry.txt:1`, 24 matching lines; `delivered=24` `boot-02-cmds.txt:198` | |
| R3.10 telnet over usb0, boot 1 | PASS | | `boot-01-telnet.txt:2` `Connected to 192.168.4.5`, `:9` sha 94f8d160; `accepted=2` -> `3` (`boot-01-cmds.txt:163,171`) | |
| R3.10 telnet over usb0, boot 2 | PASS | | `boot-02-telnet.txt:2,9`; `accepted=2` -> `4` (`boot-02-cmds.txt:210,218`), see finding 3 | |
| R3.11 raw TCP shell to eth0, boot 1 | FAIL | method/evidence | `boot-01-rawtcp.txt` holds the expected reply (line 9, sha 94f8d160; unanswered IAC bytes at line 2 show no negotiation) but records neither the destination address nor a time; the cell requires `<eth0 ip>:2323` and nothing in the capture shows the session went to 192.168.4.93 | see finding 1 |
| R3.11 raw TCP shell to eth0, boot 2 | FAIL | method/evidence | same gap in `boot-02-rawtcp.txt` | see finding 1 |

Bar outcome on this evidence: smoke, eth0, usb0, R3.9 and R3.10 are met on
both boots; R3.11 is not established on either boot. No bar cell fails on
data.

## Findings

1. **R3.11: destination not recorded (both boots).** `2b/scripts/rawtcp.py`
   prints the banner and the reply only. The telnet capture names its peer
   (`Connected to 192.168.4.5`); the raw TCP capture does not, so "over
   eth0" rests on the builder's table. The reply content itself is as
   expected. Fix: make `rawtcp.py` print `ip:port`, the local socket
   address and a UTC time as its first line, and re-run R3.11 against
   192.168.4.93 on a cold `sshd.bin` boot, once per boot; a board-side
   line that names the peer interface for the session would also do. If
   the original invocation was logged anywhere machine-written (shell
   history with times, a wrapper log), adding that file to the capture
   directory would close the cell without a re-run.

2. **R3.7 counter sub-check deviates from the checklist (not a bar cell).**
   The checklist asks for usb0 RX/TX counters from `ifconfig`; `ifconfig`
   prints none (`boot-01-ifconfig.txt`), so aggregate `netstat` was used,
   and no amendment covering this was committed before the run. As written
   the sub-check is unmet. The substitute does show what the sub-check was
   for: with eth0 down, aggregate growth is at least the iperf3 bytes
   (numbers below). The deviation is disclosed in the builder's note 1.

3. **R3.10 boot 2: the `accepted=` after-read was taken after the raw TCP
   session too** (2 -> 4), so the counter does not isolate the telnet
   session. The telnet capture itself shows the session and the reply, and
   the counter did increment, so the cell passes as written.

4. **Impossible time in the boot 1 transcript.** `boot-01-cmds.txt:175-177`
   puts the R2 xload attempts at 04:09-04:16Z and `iperf3d stop` at ~04:17Z,
   but boot 2 was already running then (`boot-02-cmds.txt:7` `kernel status`
   ~04:15:25Z; boot 2 eth0 iperf3 JSON starts 04:16:02Z). The file's mtime
   is 04:13Z, so R3.12 on boot 1 happened by then and the written time is
   wrong. R3.12 is not in the bar; the transcript should be corrected.

5. **Serial transcripts are hand-copied** from tool results (stated in their
   headers), with `?` substituted for garbled echo bytes; they are not
   machine-written captures. The serial-only facts in bar cells are
   `delivered=` (R3.9) and `accepted=` (R3.10); both agree with the
   machine-written host files (24 `tel.` lines; one telnet session).

6. **Power-up times are not in any capture.** The boot captures carry no
   wall-clock time. An independent check: the telemetry `ts` is
   milliseconds on the same clock as the kernel log stamps, which count
   from power-on (`[   44.779754] usb0: link up`, `boot-01.txt`). Boot 1:
   first sample ts=416159 at `nc` start 04:07:58Z gives power-on about
   04:01:02Z. Boot 2: ts=741663 at 04:26:49Z gives about 04:14:27Z. Both
   are within about 10 s of the table's "~04:00:55" and "~04:14:20", and
   they show that the two boots are distinct power-ons in the stated order.
   The 53 s and 15 s off times and the SD Linux poweroff before boot 1 have
   no raw evidence beyond the Coldboot markers.

7. **Minor evidence gaps, no effect on a verdict.** The smoke invocation
   and its exit code are not captured (the script exits 0 exactly when it
   prints `net-smoke: PASS`). `boot-01-route-arp-after.txt` has no
   timestamp (boot 2's has). `esp-deploy.txt` prints 16 hex digits of the
   sha, not the full hash, and has no timestamp (mtime 03:59Z). The files
   under `2b/scripts/` are untracked copies dated after the run.

8. **No hidden re-runs found in the bar cells.** Each iperf3 directory holds
   exactly 6 JSON files with consecutive start times, no `error` field.
   The retries that did happen are in the non-bar bulk transfer on boot 2
   and are all kept as files and reported.

Two-arm comparison does not apply to R3 (UEFI-only component).

## Recomputed numbers

iperf3, `end.sum_received.bits_per_second` in Mbit/s, TCP, 1 stream, 10 s,
client on 192.168.4.136:

| Boot | Interface | Direction | Runs | Median | Bar | Builder's table |
|---|---|---|---|---|---|---|
| 1 | eth0 | rx (test-pc -> board) | 941.3 / 941.4 / 941.3 | 941.3 | >= 900 | agrees |
| 1 | eth0 | tx (`-R`) | 940.4 / 940.4 / 940.4 | 940.4 | >= 900 | agrees |
| 1 | usb0 | rx | 312.8 / 299.7 / 310.7 | 310.7 | >= 275.6 | agrees |
| 1 | usb0 | tx (`-R`) | 326.6 / 326.9 / 326.5 | 326.6 | >= 294.1 | agrees |
| 2 | eth0 | rx | 941.3 / 941.3 / 941.3 | 941.3 | >= 900 | agrees |
| 2 | eth0 | tx (`-R`) | 940.4 / 940.4 / 940.4 | 940.4 | >= 900 | agrees |
| 2 | usb0 | rx | 310.9 / 317.5 / 304.5 | 310.9 | >= 275.6 | agrees |
| 2 | usb0 | tx (`-R`) | 327.0 / 326.9 / 326.8 | 326.9 | >= 294.1 | agrees |

usb0 rx runs show 5433 to 6242 sender retransmits per 10 s run on both
boots; tx and eth0 runs show 0. Not a bar item.

Smoke (5 s iperf3 inside the script): boot 1 eth0 941.4, usb0 285.2;
boot 2 eth0 941.4, usb0 315.9 Mbit/s. 12 PASS lines and 0 FAIL on each
boot.

R3.7 aggregate `netstat` deltas against iperf3 bytes:

| Boot | RX delta | iperf3 to board (`sum_received.bytes`, rx runs) | TX delta | iperf3 from board (`sum_sent.bytes`, tx runs) |
|---|---|---|---|---|
| 1 | 5740239552 - 4502527508 = 1,237,712,044 | 1,154,368,768 | 5101018526 - 3791610709 = 1,309,407,817 | 1,228,341,245 |
| 2 | 5772717891 - 4522379656 = 1,250,338,235 | 1,166,530,520 | 5102935979 - 3792240632 = 1,310,695,347 | 1,229,389,821 |

All four agree with the builder's table.

R3.6: route `192.168.4.5 dev enp3s0 src 192.168.4.136`, ping 2/2,
neighbour a0:ce:c8:0e:9a:21 (= usb0 `ether` in R3.1), eth0 address 0/2 and
`INCOMPLETE`, on both boots. R3.1, R3.2, R3.5, R3.8 and R3.12 replies are
as the builder's table states.

Telemetry: 27 lines, 24 matching `tel.` lines per boot; first lines
`tel.cpu seq=13 ts=416159` (boot 1) and `tel.cpu seq=7 ts=741663` (boot 2).

Bulk, 1 GiB over usb0 (recorded, not in the bar); Mbit/s recomputed as
1073741824 x 8 / seconds:

| Boot | Direction | File | Seconds | Mbit/s | Hash |
|---|---|---|---|---|---|
| 1 | to board | `boot-01-bulk-to-board.txt` | 28.044 | 306.3 | `sha_match` true, ba738ae6... |
| 1 | from board | `boot-01-bulk-from-board.txt` | 26.203 | 327.8 | ba738ae6... |
| 2 | to board (attempt 2) | `boot-02-bulk-to-board-retry.txt` | 27.871 | 308.2 | `sha_match` true |
| 2 | to board (attempt 3) | `boot-02-bulk-to-board-try3.txt` | 28.137 | 305.3 | `sha_match` true |
| 2 | from board (attempt 3) | `boot-02-bulk-from-board.txt` | 26.202 | 327.8 | ba738ae6... |

Boot 2 also has three failed attempts, each kept as a file and matching the
builder's description: `boot-02-bulk-to-board.txt` (ConnectionRefused after
the garbled `bulk listen`, `boot-02-cmds.txt:88-89`),
`boot-02-bulk-from-board-try1-listener-race.txt` (accept timeout; board
`error: connection failed or reset during send`, `boot-02-cmds.txt:118-122`)
and `boot-02-bulk-from-board-try2-zero-bytes.txt` (0 bytes; board
`from-DUT: 0 bytes acked`, `boot-02-cmds.txt:137-140`). The from-board
direction on boot 2 therefore succeeded on the third attempt, after a
re-upload. No board-side `bulk status` was captured after a successful
send on either boot.
