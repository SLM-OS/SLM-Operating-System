# R3 (networking) blind critic, round 2

Round 1: `critic-r1.md`. Nothing was re-run on hardware between rounds; the
builder added one evidence file, corrected one transcript in place and
updated `tables.md`. Re-read for this round: `rawtcp-invocations.txt`,
`2b/scripts/extract-rawtcp.py`, `boot-01-cmds.txt` (lines 161-185),
`boot-0N-rawtcp.txt` and the `tables.md` R3.11 row. The session log the
extraction reads was not opened. Paths are relative to
`~/slmos-ref/derivatives/parity-2b/R3/` unless they start with `2b/`.

## Verdict table

| Cell | Verdict | Kind | Evidence | Fix |
|---|---|---|---|---|
| Identity: image, boots 1 and 2 | PASS | | `esp-deploy.txt:4` `SLMOS.efi sha256=b7841fae71d39ec5` = first 16 hex of `sshd.bin` in `2b/images/build-summary.txt`; banner `boot-0N.txt:1067` `build 20261204034434 (94f8d160)`; `kernel status` sha 94f8d160 `boot-01-cmds.txt:10`, `boot-02-cmds.txt:9` | |
| Cold boot, UEFI-direct, boots 1 and 2 | PASS | | `Boot-mode : Coldboot` `boot-0N.txt:5,424`; `Boot source: UEFI-direct (EFI stub)` `:1072` | |
| Pre-registration | PASS | | checklist be0d04d1 2026-12-04T00:05:21Z, Amendment 1 14553c2c 03:49:50Z; first R3 capture 03:59Z | |
| R3.3 smoke 12/12 + `net-smoke: PASS`, boot 1 | PASS | | `boot-01-smoke.txt:1-13`, 12 matching lines, 0 FAIL | |
| R3.3 smoke, boot 2 | PASS | | `boot-02-smoke.txt:1-13`, same counts | |
| R3.4 eth0 median >= 900 both directions, boot 1 | PASS | | rx 941.3, tx 940.4 (`iperf3/boot-01-eth0/*.json`) | |
| R3.4 eth0, boot 2 | PASS | | rx 941.3, tx 940.4 (`iperf3/boot-02-eth0/*.json`) | |
| R3.7 usb0 median rx >= 275.6, tx >= 294.1, boot 1 | PASS | | rx 310.7, tx 326.6 (`iperf3/boot-01-usb0/*.json`); eth0 `ADMIN-DOWN` `boot-01-cmds.txt:53-55`; neighbour MAC a0:ce:c8:0e:9a:21 before and after | |
| R3.7 usb0, boot 2 | PASS | | rx 310.9, tx 326.9 (`iperf3/boot-02-usb0/*.json`); `boot-02-cmds.txt:52-54`; same MAC before and after | |
| R3.9 telemetryd, boot 1 | PASS | | `boot-01-telemetry.txt:1` banner, 24 matching `tel.` lines; `delivered=24` `boot-01-cmds.txt:151` | |
| R3.9 telemetryd, boot 2 | PASS | | `boot-02-telemetry.txt:1`, 24 matching lines; `delivered=24` `boot-02-cmds.txt:198` | |
| R3.10 telnet over usb0, boot 1 | PASS | | `boot-01-telnet.txt:2,9`; `accepted=2` -> `3` (`boot-01-cmds.txt:163,171`) | |
| R3.10 telnet over usb0, boot 2 | PASS | | `boot-02-telnet.txt:2,9`; `accepted=2` -> `4` (`boot-02-cmds.txt:210,218`) | |
| R3.11 raw TCP shell to eth0, boot 1 | PASS | | `rawtcp-invocations.txt:8`: `rawtcp.py 192.168.4.93 2323 "kernel status" \| tee .../boot-01-rawtcp.txt`, own `date -u` 04:08:41Z (`:10`), reply with sha 94f8d160 (`:19`); `boot-01-rawtcp.txt:9` same reply | |
| R3.11 raw TCP shell to eth0, boot 2 | PASS | | `rawtcp-invocations.txt:23` same command to `boot-02-rawtcp.txt`, `date -u` 04:27:21Z (`:25`), reply `:34`; `boot-02-rawtcp.txt:9` | |

Bar outcome on this evidence: R3.3, R3.4, R3.7, R3.9, R3.10 and R3.11 are
met on both boots. No cell fails.

## R3.11 re-grade: why the added record is accepted

The round 1 gap was that nothing machine-written showed the destination.
The new file supplies the command line with `192.168.4.93 2323`. It is an
extract from a log this critic may not read, so it was judged on method and
on agreement with files that were already in the capture directory:

- **Extraction method.** `extract-rawtcp.py` copies the tool call's
  `command` string and the tool result text verbatim, with the log's own
  timestamps; it rewrites nothing. Its filter (`rawtcp.py`, `"kernel
  status"`, `R3/boot-0` in the command) selects every such call that wrote
  into this directory, and it produced exactly two records, one per boot.
  So there is no third invocation that wrote a `boot-0N-rawtcp.txt`.
- **Independent agreement with the round 1 files.** Each command pipes into
  `tee .../boot-0N-rawtcp.txt`. Those files' modification times are
  04:08:41.133Z and 04:27:21.999Z; the extracted result timestamps are
  04:08:41.145Z and 04:27:22.009Z, 12 ms and 10 ms later, and the commands'
  own `date -u` lines read 04:08:41Z and 04:27:21Z. The output bodies in
  the extract are the same as the files (banner 86 B, reply 177 B, same
  lines). The files were not modified after the run (round 1 listing shows
  the same times).
- **State at those times.** eth0 was up and bound again before both
  sessions (R3.8, `boot-01-cmds.txt:129-132`, `boot-02-cmds.txt:176-179`),
  and on boot 2 `accepted=` went 2 -> 4 across the telnet and raw TCP
  sessions.

Limit of this evidence, stated plainly: the destination is known from a
logged command line, not from a line the tool itself printed, and the log
was not inspected here. The millisecond agreement with the pre-existing
file times is what makes the record credible. For future runs `rawtcp.py`
should print `ip:port` and a UTC time itself.

## Other changes checked

- **`boot-01-cmds.txt` time correction (round 1 finding 4): resolved.**
  Lines 175-181 now give the R2 xload attempts as 04:09:12Z-04:13:13Z and
  `iperf3d stop` as ~04:13:30Z, with a dated correction note that states
  what the first label said. This is consistent with the file's earlier
  04:13Z modification time and with boot 2 starting at about 04:14Z. The
  xload times are said to come from files under `R2/`, which are outside
  this assignment and were not checked. Reply lines used by bar cells are
  unchanged (`:10`, `:151`, `:163`, `:171`). The file is now an edited
  transcript (mtime 04:44Z); it was hand-copied to begin with.
- **`tables.md` R3.11 row** now cites `rawtcp-invocations.txt`; it matches
  the file.

## Carried over from round 1, unchanged

- R3.7's counter sub-check used aggregate `netstat` instead of the
  `ifconfig` counters the checklist names, with no amendment before the
  run. Not a bar cell; unmet as written, and the substitute shows growth at
  least equal to the iperf3 bytes with eth0 down.
- R3.10 boot 2's `accepted=` after-read also counts the raw TCP session.
- Power-up and off times are in no capture; telemetry `ts` back-computes to
  power-on at about 04:01:02Z and 04:14:27Z.
- Serial transcripts are hand-copied; the smoke invocation and exit code
  are not captured.

## Recomputed numbers

Unchanged from round 1 (`critic-r1.md`, "Recomputed numbers"); no capture
those numbers come from was modified.

| Boot | eth0 rx | eth0 tx | usb0 rx | usb0 tx |
|---|---|---|---|---|
| 1 | 941.3 | 940.4 | 310.7 | 326.6 |
| 2 | 941.3 | 940.4 | 310.9 | 326.9 |

Medians of 3 x 10 s, Mbit/s, `end.sum_received.bits_per_second`. Bars:
eth0 >= 900; usb0 rx >= 275.6, tx >= 294.1.
