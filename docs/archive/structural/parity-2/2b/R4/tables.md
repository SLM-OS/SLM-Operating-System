# R4: Jetson test suite re-run, UEFI-direct vs kexec (jetson-nano-2), 2026-12-04

Counts and facts only. Raw captures: `~/slmos-ref/derivatives/parity-2b/R4/` (lab host).
Classification: `classify-uefi.txt`, `classify-kexec.txt`. Power and ESP events:
`power-ups.tsv`, `esp-transactions.tsv`, `esp-0N-*.txt`, `after-check.txt`.

Images (main `94f8d160`): `test.bin` sha256 e311b3b3df3ecb7d84519cdd41127aab6c34e6a3e1f6683ea1053ccf5ac75819,
installed as `\EFI\SLMOS\SLMOS.efi` (the deploy's on-disk check printed `e311b3b3df3ecb7d`), and
`test.elf` sha256 f94716a34d6f5994ac2719fd8226be8566ed33d3d41e94f42fded625e40baca9 at
`/root/slmos-parity2b-test.elf` (full `sha256sum` on the board matched after the scp and again before
each of the 10 kexecs). Every capture's banner reads `SLM-OS v0.4.0 build 20261204034745 (94f8d160)`
(no `-dirty` suffix).

The kexec captures start at Linux's tail (dmesg lines from about 38-43 s Linux uptime, then
`kexec_core: Starting new kernel`), not at power-on: the capture was started right after
`slmos-kexec` was launched. Linux's boot is not in them. The UEFI captures start when `power_cycle`
returns and include the firmware. The first line of every file is labctl's own
`[Captured N lines in T s, pattern ... matched]` header, kept from the tool result.

## Capture index

Power-on times are from the labctl claim's last-activity time when `power_cycle` / `power_on`
returned (against the call times in `power-calls-log.txt`: -3 to +20 s, corrected after R4 critic r2). For kexec boots, power-on is the F11 power cycle that reached SD Linux;
the kexec launch time is given separately. "Capture" is labctl's count and duration.

| Path | Arm | Boot | Power-on (UTC) | kexec fired | Capture | Banner line | Boot source line |
|---|---|---|---|---|---|---|---|
| uefi-01.txt | UEFI | 1 | 04:43:24 | - | 11655 lines, 262.5 s | `SLM-OS v0.4.0 build 20261204034745 (94f8d160)` | `[INFO] Boot source: UEFI-direct (EFI stub)` |
| uefi-02.txt | UEFI | 2 | 04:55:20 | - | 11656 lines, 260.5 s | same | same |
| uefi-03.txt | UEFI | 3 | 05:07:21 | - | 11655 lines, 260.4 s | same | same |
| uefi-04.txt | UEFI | 4 | 05:19:22 | - | 11655 lines, 258.7 s | same | same |
| uefi-05.txt | UEFI | 5 | 05:32:23 | - | 11655 lines, 259.1 s | same | same |
| uefi-06.txt | UEFI | 6 | 05:44:24 | - | 11655 lines, 261.6 s | same | same |
| uefi-07.txt | UEFI | 7 | 05:56:25 | - | 11654 lines, 259.1 s | same | same |
| uefi-08.txt | UEFI | 8 | 06:09:27 | - | 11653 lines, 260.0 s | same | same |
| uefi-09.txt | UEFI | 9 | 06:21:28 | - | 11655 lines, 258.7 s | same | same |
| uefi-10.txt | UEFI | 10 | 06:33:28 | - | 11655 lines, 260.9 s | same | same |
| kexec-01.txt | kexec | 1 | 04:48:20 | 04:49:28 | 10584 lines, 322.1 s | `SLM-OS v0.4.0 build 20261204034745 (94f8d160)` | `[INFO] Boot source: direct load` |
| kexec-02.txt | kexec | 2 | 05:00:21 | 05:01:27 | 10586 lines, 321.5 s | same | same |
| kexec-03.txt | kexec | 3 | 05:12:22 | 05:13:24 | 10584 lines, 320.2 s | same | same |
| kexec-04.txt | kexec | 4 | 05:25:23 (2nd F11 attempt) | 05:26:25 | 10584 lines, 322.5 s | same | same |
| kexec-05.txt | kexec | 5 | 05:37:01 | 05:38:24 | 10585 lines, 320.4 s | same | same |
| kexec-06.txt | kexec | 6 | 05:49:03 | 05:50:28 | 10583 lines, 322.8 s | same | same |
| kexec-07.txt | kexec | 7 | 06:02:05 (2nd F11 attempt) | 06:03:28 | 10582 lines, 322.4 s | same | same |
| kexec-08.txt | kexec | 8 | 06:14:06 | 06:15:28 | 10582 lines, 321.6 s | same | same |
| kexec-09.txt | kexec | 9 | 06:26:06 | 06:27:30 | 10589 lines, 322.9 s | same | same |
| kexec-10.txt | kexec | 10 | 06:38:12 | 06:39:37 | 10584 lines, 322.1 s | same | same |

UEFI arm: test.bin. kexec arm: test.elf. The captures show the banner sha, not a file hash.
classify reports `Boot-mode : Coldboot` for every UEFI capture and an empty Boot-mode field for the
kexec captures (the firmware line is before the kexec, outside the capture).

## (a) UEFI boots, against `known-failures-jetson-uefi-1109-1231.txt`

Every UEFI boot printed the same 10 `  [FAIL] ` lines: `gpu: capabilities detect valid`,
`no help entry for built-in 'nvcsi'` (a check line), `test_builtin_commands_grouped_and_sorted`,
`test_every_command_has_help_entry`, `test_gpu_get_info_valid`, `test_gpu_jetson_uses_stub_driver`,
`test_slm_gpu_run_mnist_returns_negative_off_jetson`,
`test_slm_gpu_set_mnist_input_fill_returns_negative_off_jetson`,
`test_slm_gpu_set_mnist_input_returns_negative_off_jetson`, `test_timer_irq_is_physical`.
classify counts 9 failing tests: #1267 x1, #1268 x1, #1269 x1, #1270 x3, #1271 x3; "listed, not
failing": #1124 x1, #1273 x1.

| Boot | Reached summary | Halts | Summary line | Failing tests (classify) | Listed | Unlisted | Named intermittents seen (#1262 / #1284) | ex-#1292 `test_golden_first_step_logits` | classify exit (one file) |
|---|---|---|---|---|---|---|---|---|---|
| 1 | y | 0 | `[FAIL] 9 total failure(s)` | 9 (set above) | 9 | none | none (both PASS) | PASS | 0 |
| 2 | y | 0 | same | 9 | 9 | none | none | PASS | 0 |
| 3 | y | 0 | same | 9 | 9 | none | none | PASS | 0 |
| 4 | y | 0 | same | 9 | 9 | none | none | PASS | 0 |
| 5 | y | 0 | same | 9 | 9 | none | none | PASS | 0 |
| 6 | y | 0 | same | 9 | 9 | none | none | PASS | 0 |
| 7 | y | 0 | same | 9 | 9 | none | none | PASS | 0 |
| 8 | y | 0 | same | 9 | 9 | none | none | PASS | 0 |
| 9 | y | 0 | same | 9 | 9 | none | none | PASS | 0 |
| 10 | y | 0 | same | 9 | 9 | none | none | PASS | 0 |

Whole-arm classify run (10 files): exit **0**, "not in known list: none" for every file.

Halts: classify's halt count (`System halted|PAGE FAULT|KERNEL PANIC`) is 0 in every file, and no
capture contains `Unhandled Exception`, `Synchronous Exception` or `SError`.

Cross-check of per-suite counts against the summary (each UEFI capture, identical in all 10): the
`Tests: ... Failed: N` lines sum to 8 (5 in the 45-test suite, 2 in the 246-test suite, 1 in the
214-test suite; the `[FAIL] N test(s) failed` headers are 5, 2, 1). The GPU Compute Tests block has
no `Tests:` line; it prints one `  [FAIL] gpu: capabilities detect valid` and
`[FAIL] GPU compute tests had failures`. 8 + 1 = 9 = the summary total. No other `[FAIL]` header
line appears. The `coherency: FAIL (N rows)` lines in every capture belong to the litmus
self-tests (`inject 1..5`, each followed by a `[PASS] test_inject_*_fails` line), not to the spec run.

## (b) kexec boots, against `known-failures-jetson-1109.txt`

Every kexec boot printed the UEFI set of 10 `  [FAIL] ` lines plus `test_net_driver_registered`
(11 lines). classify counts 10 failing tests: #1267 x1, #1268 x1, #1269 x1, #1270 x3, #1271 x3,
#1273 x1; "listed, not failing": #1124 x1.

| Boot | Reached summary | Halts | Summary line | Failing tests (classify) | Listed | Unlisted | Named intermittents seen (#1262 / #1284) | ex-#1292 `test_golden_first_step_logits` | classify exit (one file) |
|---|---|---|---|---|---|---|---|---|---|
| 1 | y | 0 | `[FAIL] 10 total failure(s)` | 10 (set above) | 10 | none | none (both PASS) | PASS | 0 |
| 2 | y | 0 | same | 10 | 10 | none | none | PASS | 0 |
| 3 | y | 0 | same | 10 | 10 | none | none | PASS | 0 |
| 4 | y | 0 | same | 10 | 10 | none | none | PASS | 0 |
| 5 | y | 0 | same | 10 | 10 | none | none | PASS | 0 |
| 6 | y | 0 | same | 10 | 10 | none | none | PASS | 0 |
| 7 | y | 0 | same | 10 | 10 | none | none | PASS | 0 |
| 8 | y | 0 | same | 10 | 10 | none | none | PASS | 0 |
| 9 | y | 0 | same | 10 | 10 | none | none | PASS | 0 |
| 10 | y | 0 | same | 10 | 10 | none | none | PASS | 0 |

Whole-arm classify run (10 files): exit **0**. Halts and exception words: 0 in every file.

Cross-check (identical in all 10): `Tests: ... Failed:` lines sum to 9 (headers 5, 2, 1, 1; the
extra 1 is `test_net_driver_registered`), plus the GPU Compute block's 1 = 10 = the summary total.

## (c) UEFI boots: `[slm-launch-path]` lines

Each of the 10 UEFI boots printed exactly these two lines, identical byte for byte across boots
(the banner is cut at the same place in the source line):

| Test | rc | path | banner |
|---|---|---|---|
| `test_slm_launch_defaults_to_gpu_auto` | 0 | program | `backend=GPU program(launches=18 barriers=13 batch=64 arena=0MB weights=64KB) threads=4(stored; ` |
| `test_slm_launch_gpu_on_requires_a_program` | 0 | program | same as above |

`note=""` on both. `path=program` in 20 of 20 UEFI lines.

For reference (not a cell): every kexec boot printed
`test_slm_launch_defaults_to_gpu_auto: rc=0 path=per-op banner="backend=GPU+CPU(gpu_ops=6/8 staged_tensors=0) threads=4(stored; forward is single-threaded) sam" note="no SLM-OS-built GPU channel (needs a UEFI-direct boot)"`
and `test_slm_launch_gpu_on_requires_a_program: rc=-1 path=none banner="(none)" note=""`; both tests
passed. `path=program` appears 0 times in the kexec captures.

## (d) Named and path-dependent tests

| Test | Issue | UEFI failures (of 10) | kexec failures (of 10) |
|---|---|---|---|
| `test_slm_uptime_us` | #1124 (on both lists) | 0 | 0 |
| `test_wake_during_switch_out` | #1262 | 0 | 0 |
| `test_preempt_flag_follows_migrated_task` | #1284 | 0 | 0 |
| `test_golden_first_step_logits` | ex-#1292 (closed) | 0 | 0 |
| `test_net_driver_registered` | #1273 (on both lists) | 0 | 10 |

Every other failing test failed in 10 of 10 boots on both paths (the set in (a)). No test failed on
one path in only some boots. The lists carry no other entries that failed or passed intermittently
here. Each named test printed exactly one `[PASS]` line per capture.

#1124 did not occur, so there is no power-on-to-test time to report. The UEFI suite reached its
summary 258.7-262.5 s after power-on and the kexec suite 320.2-322.9 s after the kexec launch.

## (e) Coherency litmus

Each boot printed one `coherency litmus scale N: R rows in X ms` line, scale 10 only. No other
scale appears in any capture.

| Boot | UEFI X (ms) | kexec X (ms) |
|---|---|---|
| 1 | 3389 | 3820 |
| 2 | 3363 | 3696 |
| 3 | 3378 | 3817 |
| 4 | 3417 | 3772 |
| 5 | 3412 | 3768 |
| 6 | 3270 | 3914 |
| 7 | 3256 | 3749 |
| 8 | 3452 | 3738 |
| 9 | 3297 | 3788 |
| 10 | 3301 | 3810 |

R = 187 rows in all 20 lines: R does not differ between paths.

| Scale | Path | n | ms/row median | min | max |
|---|---|---|---|---|---|
| 10 | UEFI | 10 | 18.024 | 17.412 | 18.460 |
| 10 | kexec | 10 | 20.214 | 19.765 | 20.930 |

UEFI/kexec ratio of medians (ms/row): 18.024 / 20.214 = **0.892**.

The totals mix same-cluster and cross-cluster rows, so this ratio understates the cross-cluster gap
#1204 describes. The C1-D2 clock caveat applies: the kexec arm's CPU clock is pinned by
`slmos-kexec`'s cpufreq step, and the UEFI arm's is set by `tegra234_cpufreq_sync_to_boot_cpu`. The
captures show the resulting targets: every kexec boot printed `cpufreq: CPU n NDIV 9 (115 MHz) ->
105 (1344 MHz), matching CPU 0` for CPUs 1-5, every UEFI boot `NDIV 157 (2009 MHz) -> 135 (1728 MHz)`.

Per-row diagnostics: none printed. Every spec run (the one before each scale-10 line) ended
`coherency: PASS` with `MP weak rows (a reader observed nothing): 0` and `P4 weak rows: 0`
(fewest straddles 500-503 UEFI, 501-507 kexec, target 500). S1 relaxed outcomes (reported, not
judged): UEFI 95647-97470, kexec 93175-96467; S2 relaxed outcomes 0 or 1 in every boot.

## Before and after `--check`

| | before (`esp-01-check.txt`, 04:41:11Z) | after (`after-check.txt`, 06:46:56Z, run with sha `e639471193f089e7`) |
|---|---|---|
| fsck | `esp: fsck clean; fresh mount, caches dropped` | same |
| `SLMOS.efi` | `9521152 b7841fae71d39ec5` (R2's sshd.bin, as handed over) | `9193472 e639471193f089e7` |
| `SLMOS.efi.prev` | `9193472 e639471193f089e7` | none |
| `.none` / `SESSION.efi` | none | none |
| BootCurrent | 0001 | 0001 |
| BootNext | not set | not set |
| BootOrder | `0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006` | same |
| SLM-OS entries | `Boot0009* SLM-OS Direct`, `Boot000E* SLM-OS NVMe` | same |
| exit | 0 | 0 |

The before state is the R2 hand-over state the brief describes; the difference in `SLMOS.efi` and
`.prev` is the brief's step 2 `--restore` plus step 5 `--restore` (back to the original image, no
backup), as intended. Board state at the end: SD Linux (`/` = `/dev/mmcblk0p1`), powered on,
`/root/slmos-parity2b-test.elf` and `/root/slmos-parity2b-sshd.elf` removed (`ls` finds no
`/root/slmos-parity2b-*`). `/root/slmos.elf` was not touched (sha256 098f316368baf94e... at the end).

## Tallies

- ESP transactions (`esp-transactions.tsv`): **5**. Check, restore, deploy (`BOOT=none`), restore,
  check: all exit 0, fsck clean every time (both fscks clean for the two restores and the deploy).
  No exit 5.
- Power-ups (`power-ups.tsv`): **24** in all (corrected after critic r1, see below).
  - 1 after an SD Linux `systemctl poweroff` (UEFI boot 1): `power_off`, ~56 s off (48 s measured
    sleep plus turnarounds), `power_on`: firmware output and a normal suite boot. No silent boot.
  - 23 `power_cycle` (15 s) from a running SLM-OS (the starting kexec SLM-OS, 9 UEFI suite boots,
    the 10 F11 power cycles before the kexec boots, the 2 F11 retries, and the final F11 to SD
    Linux): firmware output in 23 of 23.
- F11 menu entries: **14** (before state, 12 for the 10 kexec boots including the 2 retries, the
  final restore): 14 of 14 opened the menu on the first try. `Down`,`Enter` reached `L4TLauncher`
  12 of 14; twice (kexec boot 4 and 7, first attempts) the capture showed SLM-OS EFI-stub lines
  instead, so `Enter` booted "SLM-OS Direct". Each was retried with new tokens and succeeded on
  the second attempt.
- Correction (orchestrator, after R4 critic r1): this section first read 25 power-ups, 24
  `power_cycle`, F11 13 of 13 and L4TLauncher 11 of 13, which disagrees with `power-ups.tsv`
  (24 rows). The tsv is right: `power-calls-log.txt`, extracted verbatim from the builder's
  machine-written log by `scripts/extract-power-calls.py`, lists 23 `power_cycle`, 1 `power_off`,
  1 `power_on` and 28 F11 `serial_send` calls (14 token previews plus 14 sends), with times that
  match the tsv rows. No boot is missing from the tsv; the captures and cells are unchanged.

## Issues filed or commented

None. No unlisted failure, no halt and no missing `path=program` occurred.

## Deviations from the brief

1. **Two F11 attempts booted SLM-OS Direct** (kexec boots 4 and 7). The menu opened, but call B's
   capture showed `[slmos] A efi_entry` ... instead of `L4TLauncher` (the skill's documented
   "Down lost, Enter picked SLM-OS Direct" case). As the brief says, these are not suite boots: they
   were not captured, they are recorded in `power-ups.tsv`, and the F11 was retried about a minute
   later (from that running SLM-OS, so `power_cycle`).
2. **Extra settle before the SD Linux power cut.** Ping stopped 8-9 s after `systemctl poweroff` (issued 04:41:51Z, stopped 04:42:00Z); the
   script waited a further 20 s before `power_off` (as C1 did), then ~48 s off. This only lengthens
   the #1329 procedure.
3. **Per-file classify exit codes** were obtained by running classify once per file, in addition to
   the brief's whole-arm command (both are in `classify-*.txt`).
4. **Before `--check` is the R2 hand-over state**, not the board's long-term state; the after check
   matches the expected `e639471193f089e7` with no `.prev`.
5. **ESP/transaction file naming.** The final restore is `esp-04-restore.txt` and the final check is
   `after-check.txt` (as the brief's step 5 names it), so there is no `esp-05-check.txt`.
