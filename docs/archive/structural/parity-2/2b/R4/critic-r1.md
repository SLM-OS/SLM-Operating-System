# R4 critic, round 1 (blind)

Inputs read: `R4/tables.md`, `classify-uefi.txt`, `classify-kexec.txt`, `power-ups.tsv`,
`esp-transactions.tsv`, `esp-01..04-*.txt`, `after-check.txt`, `checklists.md` (Amendment 1), the 20
raw captures in `~/slmos-ref/derivatives/parity-2b/R4/`, the two known-failure lists, `classify.sh`,
and `~/slmos-ref/derivatives/parity-2b/images/` (hashes and `build-summary.txt`, to check identity).
Every number below was recomputed from the raw captures. `classify.sh` was re-run on both arms.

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
| No unreported re-run (`power-ups.tsv` vs captures and tallies) | **FAIL** | method/evidence | `power-ups.tsv` has **24** rows: 1 `power_off`+`power_on` and **23** `power_cycle`; **14** F11 rows, 12 reaching `L4TLauncher`, 2 not (kexec boots 4 and 7, first attempts). `tables.md` "Tallies" says **25** power-ups, **24** `power_cycle`, F11 "**13 of 13**" opened and "**11 of 13**" reached `L4TLauncher`. The two files disagree by one in both counts, so one of them is wrong, or a power-up row is missing. Timing leaves no room for a hidden suite boot: UEFI power-ons are 11:56 to 12:01 apart except 05:19:22 to 05:32:23 and 05:56:25 to 06:09:27 (13:01, 13:02), which are the two declared F11 retries, and every gap is filled by a 259-263 s plus a 320-323 s capture. So this does not change (a) to (d), but the record as written is inconsistent. | Reconcile: either correct the tallies in `tables.md` to 24 power-ups (1 + 23 `power_cycle`), 14 F11 entries, 12 of 14 to `L4TLauncher`, or add the missing row to `power-ups.tsv` with its time and purpose. |
| ESP before/after | **PASS** | - | `tables.md` before/after table matches `esp-01-check.txt` and `after-check.txt` line for line (BootOrder identical, no `BootNext` line, `SLMOS.efi` 9193472 e639471193f089e7 and no `.prev` after). 5 transactions in `esp-transactions.tsv`, each output file shows a clean fsck; the deployed image is e311b3b3df3ecb7d with `.prev` e639471193f089e7, restored at the end. | none |

Bar cells: (a) PASS, (b) PASS (reference), (c) PASS, (d) PASS, (e) report-only, builder's numbers accurate.

## Observations that do not change a verdict

1. **The two declared misfired F11 boots are not evidenced.** They were UEFI-direct boots of the same
   `test.bin` that ran about 83 s (05:24:00 to 05:25:23) and 61 s (06:01:04 to 06:02:05) before the
   next power cycle. A suite run takes at least 258 s, so neither can have been a discarded suite
   result, and they were abandoned for a reason unrelated to the suite. But the call-B captures that
   showed `[slmos] A efi_entry` were not saved, so their first minute cannot be checked. Saving those
   two tool results would close it.
2. **The on-board `sha256sum` of `test.elf` before each kexec is asserted in `tables.md` but is in no
   file.** Identity of the kexec image rests on the banner build stamp, which is unique to the test
   build (see Identity row). That is enough; the hash claim itself is unverifiable.
3. **End-of-run board state** (SD Linux, `/root/slmos-parity2b-*` removed, `/root/slmos.elf` hash) is
   asserted without a file.
4. Caveat wording in (e): the UEFI arm's 1728 MHz is CPU 0's firmware-left NDIV 135, to which
   `tegra234_cpufreq_sync_to_boot_cpu` moves CPUs 1-5; the sync does not choose the value. The kexec
   arm's 1344 MHz comes from `slmos-kexec`'s pin, as stated.
5. The two arms' suites are not line-identical beyond the failures: one 8-test suite reads
   `Passed: 5 ... Ignored: 3` on UEFI and `Passed: 8` on kexec, and `[PASS]` lines number 3326 (UEFI)
   and 3327 (kexec) in every boot. These are boot-path-dependent skips, not failures; `tables.md` does
   not mention them.

## Recomputed numbers

Suite (identical in all 10 boots of each arm):

| | UEFI | kexec |
|---|---|---|
| Summary line | `[FAIL] 9 total failure(s)` x10 | `[FAIL] 10 total failure(s)` x10 |
| `  [FAIL] ` lines per boot | 10 (9 tests + 1 check line) | 11 (10 tests + 1 check line) |
| `Tests: ... Failed: N` lines | 116; non-zero: 5, 2, 1 (sum 8) + GPU block 1 = 9 | 116; non-zero: 5, 2, 1, 1 (sum 9) + GPU block 1 = 10 |
| classify exit (own run) | 0 | 0 |
| Not in known list | none x10 | none x10 |
| Halt / exception words | 0 x10 | 0 x10 |
| #1262 / #1284 / ex-#1292 failures | 0 / 0 / 0 | 0 / 0 / 0 |
| `path=program` lines | 20 of 20 | 0 of 20 |
| `[WARN]` / `[ERROR]` lines per boot | 435-438 / 5 | 436-441 / 5 |

Litmus, `coherency litmus scale 10: 187 rows in X ms` (one line per capture):

| Boot | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 |
|---|---|---|---|---|---|---|---|---|---|---|
| UEFI X (ms) | 3389 | 3363 | 3378 | 3417 | 3412 | 3270 | 3256 | 3452 | 3297 | 3301 |
| kexec X (ms) | 3820 | 3696 | 3817 | 3772 | 3768 | 3914 | 3749 | 3738 | 3788 | 3810 |

| Path | n | ms/row median | min | max | total ms median |
|---|---|---|---|---|---|
| UEFI | 10 | 18.0241 | 17.4118 | 18.4599 | 3370.5 |
| kexec | 10 | 20.2139 | 19.7647 | 20.9305 | 3780.0 |

UEFI/kexec ratio of medians: 0.8917. Clocks: UEFI `NDIV 157 (2009 MHz) -> 135 (1728 MHz)` for CPUs
1-5 in 10 of 10; kexec `NDIV 9 (115 MHz) -> 105 (1344 MHz)` for CPUs 1-5 in 10 of 10 (clock ratio
1344/1728 = 0.778). Spec runs: `MP weak rows: 0`, `P4 weak rows: 0`, fewest straddles 500-503 (UEFI)
and 501-507 (kexec), target 500; S1 relaxed 95647-97470 (UEFI), 93175-96467 (kexec); S2 0 or 1. All
as in `tables.md`.

Timing: kexec captures begin at Linux uptime 38.5-42.8 s and show `Starting new kernel` at
47.0-51.3 s. `power-ups.tsv`: 24 rows (1 off/on, 23 `power_cycle`), 14 F11 rows.
