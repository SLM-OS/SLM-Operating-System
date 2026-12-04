# C2 tables: boot reliability, jetson-nano-2 (kexec-sunset Phase 2 parity run, #1252)

Image: `production.bin` (sha256 `d4f4b91589f935318246b2da8e93a55415782011373928ed3e7370cc5a60a994`)
installed as `\EFI\SLMOS\SLMOS.efi` by `BOOT=none scripts/jetson-uefi-deploy.sh`
(deploy line `esp: EFI/SLMOS/SLMOS.efi sha256=d4f4b91589f93531`). Every boot was a cold
power-on through BootOrder `0009` ("SLM-OS Direct"), with a 15 s off time ("SBC minimum").

Banner in all 20 captures, verbatim: `SLM-OS v0.4.0 build 20261203065925 (23786ed9)`
(no `-dirty` suffix).
`kernel status` after run 1 and after run 20, verbatim:
`running kernel: SLM-OS 0.4.0 (build 20261203065925, sha 23786ed9)`.

Raw captures: `~/slmos-ref/derivatives/parity-2/C2/` (`run-01.txt`, `bt-call<k>/run_0<j>.txt`;
the latter copied from `/var/lib/labctl/output/parity-2-C2-call<k>/`).

## Counts

- Boots attempted: 20. Boots that reached `slmos>`: 20.
- Run 1: full capture, error/warn scan, `kernel status`. Runs 2-20: `boot_test`
  pattern match only (`slmos>`); the per-run files were scanned afterwards (below).
- Power-ups after an SD Linux `systemctl poweroff`: 1 (run 1), firmware output seen,
  reached `slmos>`. No silent board in C2.

## Per run

| Run | How booted | Power-on (UTC, 2026-12-03) | Time to `slmos>` (s) | Result | Output |
|---|---|---|---|---|---|
| 1 | by hand: SD Linux `systemctl poweroff`, `power_cycle` | ~09:31:14Z | 43.9 (from `power_cycle` return to match) | PASS (reached `slmos>`, sha 23786ed9) | `run-01.txt` |
| 2 | boot_test call 1 run 1 | ~09:33:29Z | 41.9 | PASS (pattern only) | `bt-call1/run_01.txt` |
| 3 | boot_test call 1 run 2 | ~09:34:31Z | 43.2 | PASS (pattern only) | `bt-call1/run_02.txt` |
| 4 | boot_test call 1 run 3 | ~09:35:33Z | 42.9 | PASS (pattern only) | `bt-call1/run_03.txt` |
| 5 | boot_test call 2 run 1 | ~09:37:03Z | 44.0 | PASS (pattern only) | `bt-call2/run_01.txt` |
| 6 | boot_test call 2 run 2 | ~09:38:06Z | 44.0 | PASS (pattern only) | `bt-call2/run_02.txt` |
| 7 | boot_test call 2 run 3 | ~09:39:09Z | 43.2 | PASS (pattern only) | `bt-call2/run_03.txt` |
| 8 | boot_test call 3 run 1 | ~09:40:33Z | 42.2 | PASS (pattern only) | `bt-call3/run_01.txt` |
| 9 | boot_test call 3 run 2 | ~09:41:34Z | 43.2 | PASS (pattern only) | `bt-call3/run_02.txt` |
| 10 | boot_test call 3 run 3 | ~09:42:36Z | 43.1 | PASS (pattern only) | `bt-call3/run_03.txt` |
| 11 | boot_test call 4 run 1 | ~09:44:08Z | 44.0 | PASS (pattern only) | `bt-call4/run_01.txt` |
| 12 | boot_test call 4 run 2 | ~09:45:12Z | 44.0 | PASS (pattern only) | `bt-call4/run_02.txt` |
| 13 | boot_test call 4 run 3 | ~09:46:15Z | 44.0 | PASS (pattern only) | `bt-call4/run_03.txt` |
| 14 | boot_test call 5 run 1 | ~09:47:40Z | 44.0 | PASS (pattern only) | `bt-call5/run_01.txt` |
| 15 | boot_test call 5 run 2 | ~09:48:43Z | 44.0 | PASS (pattern only) | `bt-call5/run_02.txt` |
| 16 | boot_test call 5 run 3 | ~09:49:47Z | 43.2 | PASS (pattern only) | `bt-call5/run_03.txt` |
| 17 | boot_test call 6 run 1 | ~09:51:14Z | 44.1 | PASS (pattern only) | `bt-call6/run_01.txt` |
| 18 | boot_test call 6 run 2 | ~09:52:17Z | 43.7 | PASS (pattern only) | `bt-call6/run_02.txt` |
| 19 | boot_test call 6 run 3 | ~09:53:20Z | 41.9 | PASS (pattern only) | `bt-call6/run_03.txt` |
| 20 | boot_test call 7 run 1 | ~09:54:43Z | 43.0 | PASS (pattern only) | `bt-call7/run_01.txt` |

Power-on times: run 1 is the estimated power cut (~09:30:59Z, the claim-renewal stamp at the
start of the confirmed `power_cycle` call) plus 15 s. Runs 2-20 are derived: each per-run file's
mtime (written when the pattern matched) minus the reported boot time; `boot_test` itself does
not print times. `boot_test`'s boot time runs from its own capture start, not from the power-on.

The verbatim result text of all 7 `boot_test` calls is in `boot-test-results.txt`.

## Run 1 error/warn scan (`run-01.txt`, 1428 lines incl. the appended `kernel status`)

| Term (case-insensitive) | Hits | What the hits are |
|---|---|---|
| `[ERROR]` | 0 | |
| `[FAIL]` | 0 | |
| `[WARN]` | 0 | |
| `panic` | 0 | |
| `fault` | 5 | 4 x "default" (lines 1368, 1384, 1406, 1413); 1 x `[PASS] Memory barriers execute without fault` (1188) |
| `exception` | 1 | line 1: the capture header's own pattern text (`...Unhandled Exception...`) |
| `Synchronous` | 1 | line 907: OP-TEE `I/TC: Asynchronous notifications are disabled` |

## Post-hoc scan of all 20 captures (beyond the brief: runs 2-20 were pattern-only in `boot_test`)

Every capture (run 1 and the 19 `bt-call*/run_0*.txt`) has: the banner above, 0 `[ERROR]`,
0 `[FAIL]`, 0 `[WARN]`, 0 `panic`, 0 `Synchronous Exception`, `MB1 (version` once, no
`L4TLauncher`, no `Unhandled Exception` (run 1's single hit of each of the last two is the
capture header's pattern text). Per-run line counts 1417-1418 (run 1 1428 with `kernel status`).

## #1329 evidence

| Power-up | Preceded by | Ping stopped -> power cut | Off time | Firmware output | Reached |
|---|---|---|---|---|---|
| run 1, ~09:31:14Z | SD Linux `systemctl poweroff` sent 09:30:42Z, ping stopped 09:30:52Z | ~7 s (cut ~09:30:59Z) | 15 s | yes (MB1 at line 3, 1419 lines) | `slmos>` in 43.9 s |

(For comparison only, from C1's `power-ups.tsv`: its post-poweroff power-up had ~25 s between
ping stopping and the cut, 15 s off, and was silent.)

## ESP transactions (`esp-transactions.tsv`)

Total: 2 (1 `--check`, 1 deploy). Exit 0 both; fsck clean on every run; no exit 5.

| # | Time | Command | Exit | fsck before | fsck after | File |
|---|---|---|---|---|---|---|
| 1 | 09:29:51Z | `--check 192.168.4.5` | 0 | clean | n/a | `esp-01-check.txt` (= `before-check.txt`) |
| 2 | 09:30:17Z | `BOOT=none ... production.bin` | 0 | clean | clean | `esp-02-deploy.txt` |

`before-check.txt` lines 2-8 are identical to `C1/after-check.txt` lines 2-8 (`SLMOS.efi`
9193472 bytes, `e639471193f089e7`; BootOrder `0009,0001,...`).

## Power-ups (`power-ups.tsv`)

Total: 20. 1 after an SD Linux `systemctl poweroff` (run 1), 19 from running SLM-OS
(`boot_test`). 20 with firmware output, 20 reached `slmos>`. No `power_off`/`power_on` recovery
was needed.

## Deviations from the brief

- `output_dir` under `~/slmos-ref/derivatives/parity-2/C2/` was refused ("outside
  mcp.allowed_write_paths ... /var/lib/labctl/output"). Instead of dropping `output_dir`, I used
  subdirectories of the allowed path (`/var/lib/labctl/output/parity-2-C2-call<k>`, as other runs
  there do) and copied the files to `~/slmos-ref/derivatives/parity-2/C2/bt-call<k>/`. The full
  result text of each call is also saved.
- Run 1's capture used `until_pattern` without `tail` (full capture saved) as the brief says.

## Observations / issues

- The shell echoed `kernel status` as `kusoel status` both times (after run 1 and after run 20);
  the command ran and printed the expected line. Commented on open #1160 (Jetson serial echo
  garbles typed commands over TCU), which said short commands echoed cleanly:
  https://github.com/SLM-OS/SLM-Operating-System/issues/1160#issuecomment-7374503400
- No new issues filed.

## End state

jetson-nano-2 at the SLM-OS shell (`slmos>`) on `production.bin` (sha 23786ed9), `SLMOS.efi` =
`production.bin`, `SLMOS.efi.prev` = the original (`e639471193f089e7`). Not restored (C3 next).
