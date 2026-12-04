# C1 critic, round 1 (blind)

Inputs: `tables.md`, the 21 raw captures in `~/slmos-ref/derivatives/parity-2/C1/`,
`classify-*.txt`, `before-check.txt`, `after-check.txt`, `esp-*.txt`,
`esp-transactions.tsv`, `power-ups.tsv`, the two known-failures lists,
`scripts/hw-suite/classify.sh` (re-run here), `images/PROVENANCE.md` and
`build-summary.txt`. Every count below was recomputed from the raw captures.

## Verdicts

| Cell | Verdict | Kind | Evidence (file:line) | Fix |
|---|---|---|---|---|
| (a) UEFI 10/10 reach summary, no halt, failures listed or named | **FAIL** | data | `uefi-07.txt:10457-10460` (`[FAIL] test_golden_ffi_first_token`, `test_slm_golden.c:121`, expected 217, actual 242); `uefi-09.txt:10460-10463` (`[FAIL] test_golden_greedy_logits`, `test_slm_golden.c:168`). Neither test is on the UEFI list and neither is #1262/#1284/#1292. Result: 8 of 10 pass (a): 7 clean, 1 "pass (a), intermittent: test_golden_first_step_logits/#1292" (`uefi-02.txt:10460-10463`), 2 fail. | None by recount: the evidence is sound. The bar is not met as written. Changing which tests count as named intermittents is a bar decision, not a builder fix. |
| (b) kexec 10/10, same rule (reference only) | PASS | data | `kexec-01..10.txt`: summary header once each, `[FAIL] 10 total failure(s)` (e.g. `kexec-01.txt:10582`), 10 failing tests all on the kexec list, 0 halts; classify re-run exit 0, output identical to `classify-kexec.txt`. | None for the cell. See "Evidence to add" 1. |
| (c) `[slm-launch-path]` path=program on all 10 UEFI boots | PASS | data | 2 lines per boot, 20 of 20 `path=program`, `rc=0`: lines 8305 and 8310 in `uefi-01r/03/04/05/06/07/08/10.txt`, 8306 and 8311 in `uefi-02/09.txt`. | None. |
| (d) intermittents: UEFI count <= kexec count + 2 | PASS, with a follow-up flag | data | Per test (UEFI / kexec, of 10): #1124 0/0, #1262 0/0, #1284 0/0, #1292 1/0. No single test fails >= 2 times on UEFI. Both columns are in one table (`tables.md` section (d)). | Flag for follow-up (not a builder recount): the golden suite failed in 3 of 10 UEFI boots (02, 07, 09; three different tests) and 0 of 10 kexec boots, and the two arms do not run the same forward path there (see recount (d)). Counted as one defect, 3 vs 0 would exceed kexec + 2. `tables.md` (d) should state the 3/10 vs 0/10 suite-level count and the path difference. |
| (e) #1204 litmus, report only | PASS (numbers), text fixes needed | method/evidence (text only) | 20 lines, all `scale 10: 187 rows`; e.g. `uefi-02.txt:9794`, `kexec-01.txt:8722`. Recomputed ms/row: UEFI median 18.110, min 17.706, max 18.497; kexec median 20.187, min 20.021, max 20.925; ratio 0.897. All match `tables.md`. R = 187 on both arms. | (1) Add that the arms ran at different CPU clocks: kexec NDIV 105 / 1344 MHz (`kexec-01.txt:169-173`, all 10), UEFI NDIV 135 / 1728 MHz (`uefi-02.txt:1193-1197`, all 10). The 0.897 ratio is not at equal clock (1344/1728 = 0.778). (2) Remove or support "this ratio understates the cross-cluster gap #1204 describes": no capture line separates same- from cross-cluster time, so the direction is not shown. |
| Arms measured the same way, stated image | PASS | method | Banner `build 20261203070353 (23786ed9-dirty)` once in each of the 20 suite captures; that stamp is embedded in `test.bin` and `test.elf` and in neither `production.bin` (20261203065925) nor `sshd.bin` (20261203070115) (`strings` on the image files; hashes of `test.bin`/`test.elf` recomputed and equal to the expected values). UEFI install: `esp-02-deploy.txt` `EFI/SLMOS/SLMOS.efi sha256=4581a0ec85cfa507`. Boot source `UEFI-direct (EFI stub)` x10, `direct load` x10. Same capture stop pattern on both arms (`All test suites passed\|total failure`). Interleaving UEFI n, kexec n confirmed by `power-ups.tsv` and capture file times. Same 116 tally blocks and 2906 tests on both arms. | See "Evidence to add" 1. |
| Board restored | PASS | data | `diff before-check.txt after-check.txt`: only the header comment line differs. `SLMOS.efi 9193472 e639471193f089e7`, BootCurrent 0001, BootOrder and both SLM-OS entries identical; `esp-03-restore.txt` shows `.prev` absent after the restore; all four ESP transactions exit 0, fsck clean. | None. |

## Recomputed counts

### (a) UEFI arm

| Capture | Lines | Summary header | Summary line | Failing tests (classify) | Unlisted | Halts | classify exit |
|---|---|---|---|---|---|---|---|
| uefi-01 | 0 (timeout 540 s) | 0 | none | 0 | none | 0 | 0 |
| uefi-01r | 11653 | 1 | 9 total | 9 | none | 0 | 0 |
| uefi-02 | 11660 | 1 | 10 total | 10 | `test_golden_first_step_logits` (#1292) | 0 | 1 |
| uefi-03 | 11650 | 1 | 9 | 9 | none | 0 | 0 |
| uefi-04 | 11653 | 1 | 9 | 9 | none | 0 | 0 |
| uefi-05 | 11651 | 1 | 9 | 9 | none | 0 | 0 |
| uefi-06 | 11649 | 1 | 9 | 9 | none | 0 | 0 |
| uefi-07 | 11655 | 1 | 10 | 10 | `test_golden_ffi_first_token` | 0 | 1 |
| uefi-08 | 11651 | 1 | 9 | 9 | none | 0 | 0 |
| uefi-09 | 11656 | 1 | 10 | 10 | `test_golden_greedy_logits` | 0 | 1 |
| uefi-10 | 11650 | 1 | 9 | 9 | none | 0 | 0 |

- All counts agree with `tables.md` and `classify-uefi.txt` (re-run output identical, whole-arm exit 1).
- Halts: 0 for `System halted|PAGE FAULT|KERNEL PANIC`, and 0 for a wider pattern
  (`Unhandled Exception|Synchronous Exception|SError|data abort`); the only `panic` hits are
  four `[PASS]` test names per capture.
- classify matches only lines starting `  [FAIL] `. Interleaved output exists in the captures
  (e.g. `uefi-08.txt:1465` `Lua 5.4 scripting initialized  [PASS] test_pi_boost_kept...`), so a
  merged `[FAIL]` line could be missed. Cross-check done: the per-suite `Tests/Passed/Failed`
  tallies sum to 8 failed (9 in boots 02, 07, 09) plus the separate `GPU compute tests had
  failures` line, which equals the summary total in every boot. No hidden failure.
- Captures stop at the summary line (the capture pattern), so nothing after
  `[INFO] Task 'main' (id=7) exiting` is recorded. The bar asks only for reaching the summary.
- Silent first attempt: 11 UEFI power-ups, 10 reached the summary. `uefi-01.txt` has 0 lines
  (no firmware output either) after the SD Linux `systemctl poweroff` + 15 s `power_cycle`;
  the result counted as boot 1 is the recovery boot `uefi-01r.txt`. This replacement is
  reported in `tables.md` (index, deviation 1), not hidden. It is not the reason for the (a)
  FAIL, but the 10/10 "reach summary" figure holds only with the silent power-up excluded
  under the #1329 rule the tables cite; that rule is outside the critic's inputs and was not
  checked.

### (b) kexec arm

All 10 captures: 10581-10586 lines, summary header once, `[FAIL] 10 total failure(s)`,
identical `[FAIL]` line set (one hash across the 10 files), 10 failing tests = the UEFI
always-failing 9 + `test_net_driver_registered` (#1273), unlisted none, halts 0, classify
exit 0 per file and whole-arm. Agrees with `tables.md`.

### (c)

20 of 20 UEFI lines `path=program`, two distinct line texts, 10 occurrences each, `note=""`.
kexec reference: 10 x `path=per-op`, 10 x `rc=-1 path=none`. Agrees with `tables.md`.

### (d)

| Test | Issue | UEFI pass / fail / skip | kexec pass / fail / skip |
|---|---|---|---|
| `test_slm_uptime_us` | #1124 | 10 / 0 / 0 | 10 / 0 / 0 |
| `test_wake_during_switch_out` | #1262 | 10 / 0 / 0 | 10 / 0 / 0 |
| `test_preempt_flag_follows_migrated_task` | #1284 | 10 / 0 / 0 | 10 / 0 / 0 |
| `test_golden_first_step_logits` | #1292 | 9 / 1 (uefi-02) / 0 | 10 / 0 / 0 |
| `test_golden_ffi_first_token` | none | 9 / 1 (uefi-07) / 0 | 10 / 0 / 0 |
| `test_golden_greedy_logits` | none | 9 / 1 (uefi-09) / 0 | 10 / 0 / 0 |
| `test_golden_ffi_greedy` | none | 10 / 0 / 0 | 10 / 0 / 0 |
| `test_net_driver_registered` | #1273 | 10 / 0 / 0 | 0 / 10 / 0 |

Agrees with `tables.md`. Every named test ran (pass or fail) in every boot; none was skipped.

Not in `tables.md`: the golden tests do not exercise the same path on the two arms. UEFI
captures print `[slm] GPU: the GPU program is built at slm launch ...` before each golden
logits test (`uefi-07.txt:10454-10463`); kexec captures print `[slm] GPU: no weights pool and
no GPU program on this boot; forward path stays on CPU` (`kexec-01.txt`, SLM Golden Tests
block). The kexec column's 0 for the three golden tests is therefore a CPU-path result.

### (e)

| Arm | n | R | X (ms), boots 1..10 | ms/row median | min | max |
|---|---|---|---|---|---|---|
| UEFI | 10 | 187 | 3370 3400 3416 3383 3390 3360 3311 3459 3349 3393 | 18.110 | 17.706 | 18.497 |
| kexec | 10 | 187 | 3913 3766 3794 3749 3780 3770 3830 3744 3758 3870 | 20.187 | 20.021 | 20.925 |

Ratio of medians 0.8971. One litmus line per boot, scale 10 only. CPU clock during the suite:
UEFI `cpu0..5=135/1728`, kexec `cpu0..5=105/1344` (the `CPU clock requests` line and the
`cpufreq:` boot lines), the same in all 10 boots of each arm.

## Evidence to add (does not change a verdict)

1. `tables.md` says `sha256sum` of `/root/slmos-parity2-test.elf` on the board matched in full
   after the scp and before each of the 10 kexecs, and that it was removed at the end. No
   file among the inputs records those commands or the `slmos-kexec` invocation (flags
   included). Identity rests on the banner build stamp instead, which was checked here. Save
   the board-side transcript (scp, `sha256sum`, the exact `slmos-kexec` command line) for at
   least one kexec boot, or say in `tables.md` that it was not saved.
2. The F11 tallies (12 of 12) and the end-of-run board state (SD Linux running; the run
   started from board off per `power-ups.tsv` row 1) rest on `power-ups.tsv` notes only.
