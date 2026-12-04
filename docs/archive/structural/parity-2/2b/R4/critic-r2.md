# R4 critic, round 2 (blind)

Scope: the row that failed in round 1 ("No unreported re-run / tally"), and anything it touches.
Read for this round: the corrected "Tallies" section of `R4/tables.md`, `R4/power-calls-log.txt`,
`scripts/extract-power-calls.py`, `R4/power-ups.tsv`. The script was re-run on the builder's JSONL
log (script only; the transcript itself was not read). All other rows are carried forward from
`critic-r1.md` unchanged: the captures, classify outputs and cells (a) to (e) were not altered.

## Verdicts

| Cell | Verdict | Kind | Evidence | Fix |
|---|---|---|---|---|
| (a) UEFI: summary reached, no halt, every failure listed or named | **PASS** | - | 10 of 10 `uefi-NN.txt` end `[FAIL] 9 total failure(s)` (last line but one, e.g. `uefi-01.txt:11655`) followed by `Task 'main' exiting`. Own classify run against `known-failures-jetson-uefi-1109-1231.txt`: exit 0, "not in known list: none", halts 0 in all 10; output byte-identical to `classify-uefi.txt`. The set of all lines containing `FAIL` is identical across the 10 captures (one md5). No `System halted`, `PAGE FAULT`, `KERNEL PANIC`, `Unhandled Exception`, `Synchronous Exception`, `SError`, `data abort` or `RAS error`; the only `panic` matches are four `[PASS]` test names. `test_golden_first_step_logits` (ex-#1292): `[PASS]` 10 of 10. | none |
| (b) kexec, same rule (reference) | **PASS** | - | 10 of 10 `kexec-NN.txt` end `[FAIL] 10 total failure(s)`. Own classify run against `known-failures-jetson-1109.txt`: exit 0, none unlisted, halts 0; identical to `classify-kexec.txt`. FAIL-line set identical across the 10 captures; it is the UEFI set plus `test_net_driver_registered` (#1273, `test_net.c:1039 - drv expected not NULL`). Same exception-word result as (a). | none |
| (c) `path=program` on all 10 UEFI boots | **PASS** | - | Each UEFI capture has exactly 2 `[slm-launch-path]` lines; across the arm, 10 x `test_slm_launch_defaults_to_gpu_auto: rc=0 path=program ...` and 10 x `test_slm_launch_gpu_on_requires_a_program: rc=0 path=program ...`, `note=""`, byte-identical. 20 of 20. (kexec: `path=per-op` / `rc=-1 path=none`, 0 x `path=program`, as the table says.) | none |
| (d) intermittents UEFI <= kexec + 2; no test 2+ on UEFI vs 0 on kexec | **PASS** | - | `test_wake_during_switch_out` (#1262): `[PASS]` 10/10 UEFI, 10/10 kexec. `test_preempt_flag_follows_migrated_task` (#1284): `[PASS]` 10/10 and 10/10. 0 <= 0 + 2 for both. The UEFI failing set is a strict subset of the kexec failing set in every boot, so no test fails on UEFI and not on kexec. The one path difference is the other way: `test_net_driver_registered` 0/10 UEFI, 10/10 kexec (listed, #1273). `test_slm_uptime_us` (#1124) `[PASS]` 20 of 20. | none |
| (e) #1204 litmus timing (report only) | **numbers accurate; caveat accurate, one sentence unsupported** | - | All 20 per-boot values, R = 187, scale 10 only, medians/min/max and the ratio 0.892 match my recomputation (below). The clock lines quoted in the caveat are in the captures exactly as stated, 50 of 50 per arm. | Optional: the sentence "this ratio understates the cross-cluster gap #1204 describes" is an inference; no capture prints per-row or per-cluster times. Mark it as not measured here, or drop it. |
| Identity (build, boot kind) | **PASS** | - | Banner `SLM-OS v0.4.0 build 20261204034745 (94f8d160)` exactly once in each of 20 captures; no `-dirty` (the `dirty` matches are test names, a feature name and the `[ga10b-l2-early]` line). The stamp `20261204034745` is in `images/test.bin` and `images/test.elf` only (production 034309, sshd 034434, eviction 034619), and those two files hash to e311b3b3...5819 and f94716a3...aca9. ESP deploy printed `SLMOS.efi sha256=e311b3b3df3ecb7d` (`esp-03-deploy.txt:4`). UEFI: `Boot source: UEFI-direct (EFI stub)` and `Boot-mode : Coldboot` in 10 of 10, one MB1 header and one `A efi_entry` per file, no `L4TLauncher`. kexec: `Boot source: direct load`, one `kexec_core: Starting new kernel` per file, no MB1 header. | none |
| Interleaving | **PASS** | - | Capture mtimes alternate U1, K1, U2, ... K10 from 04:47:53Z to 06:45:13Z. For all 20, mtime minus (stated start + labctl duration) is 7 to 15 s, so the stated power-on / kexec times agree with the files. | none |
| Pre-registration | **PASS** | - | `checklists.md` Amendment 1 (image shas; named intermittents #1262 and #1284 only) committed 14553c2c at 2026-12-04T03:49:50Z; first power-up 04:39:49Z, first capture start 04:43:24Z. | none |
| No unreported re-run (`power-ups.tsv` vs captures and tallies) | **PASS** (was FAIL in r1) | - | `tables.md` "Tallies" now reads 24 power-ups (1 `power_off`+`power_on`, 23 `power_cycle`), 14 F11 entries, 12 of 14 to `L4TLauncher`, with a correction note; this equals `power-ups.tsv` (24 rows, 23 `power_cycle`, 14 F11 rows, 12 `L4TLauncher`). Own run of `scripts/extract-power-calls.py` on the builder's JSONL log: 53 calls, output byte-identical to `power-calls-log.txt`: 23 `power_cycle` (each result `Power cycled: jetson-nano-2 (delay: 15.0s)`), 1 `power_off`, 1 `power_on`, 28 F11 `serial_send` (14 `confirmation_required` previews + 14 sends). The 24 power events map one to one, in order, onto the 24 tsv rows; tsv time minus call time is -3 to +20 s. No power call falls outside a tsv row, so no suite boot was run and dropped. | none |
| ESP before/after | **PASS** | - | `tables.md` before/after table matches `esp-01-check.txt` and `after-check.txt` line for line (BootOrder identical, no `BootNext` line, `SLMOS.efi` 9193472 e639471193f089e7 and no `.prev` after). 5 transactions in `esp-transactions.tsv`, each output file shows a clean fsck; the deployed image is e311b3b3df3ecb7d with `.prev` e639471193f089e7, restored at the end. | none |

Bar cells: (a) PASS, (b) PASS (reference), (c) PASS, (d) PASS, (e) report-only, builder's numbers
accurate. No row fails.

## Round 2 check

| | `power-ups.tsv` | `power-calls-log.txt` (own extraction, identical) | `tables.md` Tallies (corrected) |
|---|---|---|---|
| Power-ups | 24 rows | 23 `power_cycle` + 1 `power_off`/`power_on` pair = 24 | 24 |
| `power_cycle` | 23 | 23 | 23 |
| F11 entries | 14 rows | 14 sends (plus 14 token previews) | 14 |
| Reached `L4TLauncher` | 12 | not shown (the script keeps only the F11 call, not call B) | 12 of 14 |

tsv time minus log call time, per power event in order (the `power_on` call for the off/on pair): +3, +1, +16, +11, +18, +14, +20, +18, +2, +19, +17, +0, +18, -1, +17, -1, -1, +18, +0, +17, +0, +14, -3, +8 s. Range -3 to +20 s; same order, 24 against 24.

## Remarks that do not change a verdict

1. **The tsv times are not one kind of time.** `tables.md` says power-on times are "when
   `power_cycle` / `power_on` returned (about +-3 s)". Against the log, the UEFI rows sit 11 to 18 s
   after the call (consistent with the return of a 15 s cycle), while most kexec F11 rows from boot 5
   on sit within 1 to 3 s of the call (the call time, not the return). The spread is -3 to +20 s, not 3 s. It does not affect interleaving or any cell; the r1 mtime check (7 to 15 s
   residual) already bounded it.
2. **What the script cannot show.** It matches `power_cycle` / `power_off` with a `confirm_token`,
   any `power_on`, and `serial_send` containing `F11`. A power action through another tool
   (`boot_test`, `enter_recovery`, `actuate`) would not be listed. The timing argument from r1 still
   covers that: every gap between suite boots is filled by a 259-263 s and a 320-323 s capture, apart
   from the two declared F11 retries.
3. The r1 observations stand: the two misfired F11 boots' call-B captures, the on-board `sha256sum`
   of `test.elf` before each kexec, and the end-of-run board state are asserted without a file; the
   "understates the cross-cluster gap" sentence in (e) is an inference.
