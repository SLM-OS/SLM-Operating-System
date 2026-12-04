# Kexec sunset Phase 3: integration critic, round 1

## 1. Header

- **Graded tree:** `origin/kexec-sunset/phase-3` at `0b8915ca4ed98d150db729f1fdb92f7991725397`.
- **Benchmark:** main at `2d6d4d0193b18db9e38deb6b1190cb0f30959ee2`.
- **Overall: FAIL** (one cell, I2, on the residue record; no functional defect found). I1 and I3 to I8 PASS with small items.
- **Method.** Blind: `sunset-3.md`, the other critic files and the `P*/brief.md` files were not read. Read: the tree at the graded sha, `P2/residue.md`, `P3/test-map.md`, `P4/refs.md`, `P5/touched.md`, `P6/{tables,checklist,images,board-states}.md`, raw captures under `~/slmos-ref/derivatives/{sunset-3,parity-2,parity-2b,sunset-entry}`, `parity-0.md` §6 and §3.3, ADR 0010 and ADR 0018, and GitHub through `gh` (read-only).
- **Builds and tests** ran in a detached scratch worktree at `0b8915ca`, sequentially, under `nice -n 10`. No lab hardware was used. Logs: `/tmp/claude-1000/s/616464702231/scratchpad/ilog/` (`summary.txt` holds every command, start time and exit code).
- **Not checked:** the hardware cells were audited from captures only (no boot was repeated); the P6 images were built at `6ccbc328`, and `git diff --stat 6ccbc328 0b8915ca -- . ':!docs'` is empty, so no code changed after the hardware-tested sha. The CI run named in the package (`47360584405`) is at `a8ebc124`, not at the graded head; `git diff --stat a8ebc124 0b8915ca -- . ':!docs'` is empty, so only docs changed after it.

## 2. Verdict table

| Cell | Verdict | Evidence | Fix |
|------|---------|----------|-----|
| I1 ADR 0018 | PASS | `docs/adr/0018-jetson-uefi-direct-only.md` (440 lines) supersedes 0010; `docs/adr/0010-kexec-vs-uefi-direct.md:3` "Superseded by ADR 0018"; `docs/adr/README.md:25,33`. Item by item at the head: every file the ADR lists as deleted is gone; every deleted symbol has 0 hits (`ga10b_bringup_inherit`, `ga10b_bringup_channel`, `slm_gpu_get_handoff_phys`, `try_from_kernel`, `HandoffHeader`, `JETSON_XHCI_REBOOT_ON_NOOP`, per-op timing `g_last_pipeline_op_ticks` / `ga10b_bringup_last_pipeline_op_ns` / `print_last_pipeline_ops`, `ga10b_build_launch_kernel_with_sema_pushbuffer`). Kept as stated: `BackendError::NoHandoff` (`runtime/src/inference/gpu_slm.rs:75`), `ForwardPath::PerOp` (`runtime/src/slm/session.rs:76,283`), `oplib_cold_wpool`, `PMM_MAX_USER_RESERVES 2048` (`kernel/include/pmm_internal.h:24`), `NC_MEM_RESERVED_BYTES 0x1000` (`kernel/include/ncmem.h:44`). | Small items S1 to S3. |
| I2 Inventory | **FAIL** | Functional inventory is complete: every parity-0 §6.1 Dead item and §6.2 file is gone (37 name greps; hits only in `docs/archive/`, ADR 0010/0018 and labelled history comments), the §6.2/§3.3 keeps are present, x86-64 kexec is intact (`make kexec-verify` 29 of 29). The failure is the residue record: (1) `P2/residue.md` reports 451 hits; its own pattern over `kernel/ runtime/ host-tools/` at `0b8915ca` gives 405, and 36 current hit lines are not in it (section 4); ADR 0018:415 nevertheless says every remaining mention is classified there. (2) Unlabelled present-tense kexec statements remain in live build and kernel files (section 4, "unjustified"), one of them wrong on a fact: `kernel/mm/pmm.c:638` "(#1207, open)", and #1207 is CLOSED. | Regenerate `residue.md` at the integrated head (or reword ADR 0018:415 to "at the P2 head"), and fix the lines in section 4, "unjustified". About 15 comment edits; no code. |
| I3 Refusal | PASS | `kernel/include/boot_source.h:67-81`; `kernel/src/main.c:128-146` (banner, one line, `msr daifset, #0xf`, `wfe` loop), called at `main.c:278` after `uart_init()` (`:273`), before `dtb_parse`. `make check-jetson-entry-order` rc=0; five own mutations of `main.c` rejected (call after `dtb_parse`, extra MMIO write before, PSCI call inside, call inside `if`, call under an extra `#if` term). `test_boot_entry.c` 4 of 4 PASS in QEMU. Hardware: `P6/f/refusal.txt` shows `kexec_core: Starting new kernel`, banner `(6ccbc328)`, the refusal line last, nothing more in 170 s; all 10 cell (a) I boots print `boot source 2 (UEFI-direct), jetson build 1`. Before the refusal only the entry stamp, CLREX/SEVL/WFE, the Tegra watchdog disable (2 MMIO writes) and `uart_init()` run; both are stated in ADR 0018 §2 and on the checker's allowlist. | Small items S4, S5. |
| I4 Builds and tests | PASS | All rc=0 at `0b8915ca`: `make test TEST_TIMEOUT=400` (3342 PASS, 0 FAIL, 23 IGNORE, "All test suites passed"); `make test PLATFORM=X86_64` (1845 PASS, 0 FAIL); `make runtime-test` (313 + 333 passed, 0 failed); `make test-ga10b-bringup` ("all OK"); `make kernel`; `make test-qemu-uefi` (PASS, all variants); `make kernel PLATFORM=JETSON_ORIN_NANO`; `make test-jetson-uefi-layout` ("All checks passed"); `make check-braces BRACES_BASE=2d6d4d01` (0 violations, 0 unparsed); `make kernel PLATFORM=RASPI5`; `make kernel-kexec` and `kernel-bzimage PLATFORM=X86_64`; `make kexec-verify PLATFORM=X86_64` (29 of 29). The first `make test` at the default 120 s ended rc=2 on the wall-clock timeout, after "batch: stress workload", with no `[FAIL]`; re-run as allowed. Test names, benchmark vs head: 55 dropped (47 host, 5 kernel incl. 1 rename, 3 runtime), all 55 mapped to removed code in `P3/test-map.md`; added 4 `test_boot_entry_*` and 2 runtime tests. CI: `scripts/ci/build_matrix.py` lost only the `JETSON_XHCI_REBOOT_ON_NOOP` cell and keeps `x86-kexec` and `x86-bzimage`; `gh run view 47360584405`: success, 121 jobs, none failed, head `a8ebc124`. | Small items S6, S7. |
| I5 Hardware parity | PASS | Every capture's first line names an image and sha that match `P6/images.md`. (a) 10 I and 3 B boots: `[FAIL] 9 total failure(s)` each, same nine (#1267, #1268, #1269, #1270 ×3, #1271 ×3), 0 halts, 0 PAGE FAULT, interleaved order per `esp-transactions.tsv`. (b) `b/runs.tsv`: B 12 of 12 median 38.6 s, I 20 of 20 median 38.4 s. (c) decode mean B 53.687, I 53.726 tok/s (+0.07 %); `outcheck` PASS on both; iperf3 from the JSON: `eth0` B 941.3 / 940.4, I 941.3 / 940.5; `usb0` B 312.9 / 326.4, I 311.7 / 326.5 Mbit/s. (d) nano-1: 3 suites `[FAIL] 10` (the nine plus #1273), camera 3 of 3 boots. (e) Pi 5: I 5 of 5 and B 2 of 2 `[FAIL] 3` (same three), `boot_test` 10 of 10. (f) as I3. Judge rulings: e5 accepted (below); g13/g14/g15/g22 accepted as not measured: `docs/work-stealing-bench.md:98`, `docs/eviction.md:692,724` and `docs/performance.md:7-9` label those rows as kexec-era and not re-measured, and no 2026-12-04 figure is given for them. | Small items S8 to S11. |
| I6 Docs | PASS | Root `CLAUDE.md` Jetson section: "Boot: UEFI-direct only (#26, ADR 0018)", refusal bullet, "History (kexec, removed in ADR 0018)"; x86 kexec labelled lab-only. Every 2026-12-04 figure checked against the raw capture matches: 77.0 ns, 90 ns, 45.2 / 88.6 GB/s, 1,308 ns, 2.058 ms, 38.4 s, 4.101 GFLOPS / 1.022 ms, FP16 16.756 ms / 0.250, INT8 2.516 ms / 1.666 GOPS, conv 0.632 ms, 0.154 ms, 5,982 MB, 64 / 64 / 512 / 480 ns, 8,914 KB, the sched-policy rows (`g08`, medians of 3), the infer-stress table (`g09-g16`, all 10 rows), the profile PMU columns (`g07:88-95`), the SSH fingerprints (`g17`). Remaining kexec figures carry "former kexec boot" with a date. | Small items S12 to S15. |
| I7 Merges | PASS | `git merge-tree --write-tree` re-done for all six: `73939038`, `be7ade19`, `a553448f` equal the automatic merge. `dece724e`: one conflict, `kernel/include/boot_source.h`, resolved to the P2 side, code identical, comments a superset. `bb7fd1b4`: one conflict, `Makefile` (adjacent deletions of `test-mnist-shaders` and `test-ga10b-ce`), both removed. `996e1922`: `docs/testing.md` and `kernel/src/shell_sys.c` hand-resolved; the P5 strings are at `shell_sys.c:5261,5282,11057`. No file where one side's non-conflicting change is missing from the result (scripted check, 0 hits). `a8ebc124` comment-only in `kernel/` and `runtime/` plus the ADR per-op paragraph; `fb35726b` and `736089d8` docs only, figures confirmed against `P6/a` and `P6/g`. | None. |
| I8 Issues | PASS | Twelve open issues carry `kexec-sunset` (#564, #583, #657, #819, #1031, #1090, #1094, #1189, #1291, #1294, #1296, #1344); for each the code or path named is gone at the head, so "not planned: kexec sunset" is correct. #1139 and #1228: 0 occurrences in 41 complete UEFI suite boots (section 4); closing is defensible with the wording in S16. #1315, #1316, #1353, #1357, #1252 correctly stay open. | Small items S16 to S18. |

## 3. Findings

### (a) Failures to block on

1. **I2: the residue record does not describe the integrated tree.** `P2/residue.md` was written at the P2 head; P3, P5 and the orchestrator commit `a8ebc124` changed kernel comments afterwards. Its pattern (`kexec|inherit|handoff_v1|helper channel|slmos-kexec` over `kernel/ runtime/ host-tools/`) gives 405 lines at `0b8915ca` against the 451 it reports, its rows are keyed by line numbers that have moved, and 36 current lines are absent from it (`kernel/CLAUDE.md:822-880`, `kernel/mm/pmm.c:1274,1277`, `kernel/include/pmm.h:108-109`, `kernel/tests/test_boot_entry.c:55`, `kernel/tests/test_gpu.c`, `kernel/tests/test_pmm.c`, `runtime/src/slm/registry.rs:1575`, `host-tools/gsp-harness/test_ga10b_bringup.c:979,1013,2116`, others). All 36 read as history, but ADR 0018:415 states that every remaining mention is classified in that file. Fix: regenerate at the integrated head, or scope the ADR sentence to the P2 head and add the 36 lines.
2. **I2: unlabelled present-tense kexec text in live files.** Listed in section 4, "unjustified". Fix each line; none needs a code change.

### (b) Small items

- **S1 (I1).** ADR 0018:45 cites `docs/archive/structural/sunset-entry.md`, which is not in the graded tree; it is on `origin/main` (`84aeed15`), which the branch does not contain. `git merge-tree origin/main HEAD` is clean, so the link resolves on merge. Merge main before the PR.
- **S2 (I1).** The ADR does not state that `ga10b_validate_handoff` (`kernel/gpu/nvidia/ga10b_bringup.c:1170`) still accepts versions 2 to 9 while only v7 has a pipeline to launch; only `residue.md` and the code comment say so. One sentence.
- **S3 (I1).** `kernel/include/pmm_internal.h:21-24` still explains `PMM_MAX_USER_RESERVES` by "the GA10B weights-pool extents list" without saying which pool (the helper pool is gone, the cold pool is kept).
- **S4 (I3).** `check-jetson-entry-order.py` accepts a refusal function made a no-op: with `return;` inserted as the first statement of `jetson_refuse_unsupported_entry()` the checker exits 0, and `test_boot_entry.c` tests only the predicate. Only the hardware cell would catch it. Add a checker rule (first statement must be the `boot_entry_supported` test, and the halt loop must be present) and a self-test case.
- **S5 (I3).** Cell (f) is one trial on one board. The header of `kernel/tests/test_boot_entry.c` says the refusal is "right after the banner"; it is right after `uart_init()`, and the banner is printed inside the refusal.
- **S6 (I4).** The CI run cited is at `a8ebc124`; no matrix run exists for `0b8915ca`. The later commits are docs-only, so the risk is low; a run at the head closes it.
- **S7 (I4).** `make kexec-verify` checks `build/kernel/slmos.elf` as the bare-metal x86 build without checking the platform it was built for: after `make kernel PLATFORM=RASPI5` it fails 7 checks with "ELF entry = 0x80000" (own first attempt, rc=2). Pre-existing; an explicit "not an x86 build" message would help.
- **S8 (I5).** Cell (d): `cam-02.steps.txt` and `cam-03.steps.txt` are transcriptions of `serial_send` results, not raw captures (disclosed in the files). Cell (d) has no B arm; it is compared with sunset-entry K5.
- **S9 (I5, e5).** `P6/tables.md` says there is no B boot to compare for Pi 5 networking. The B suite captures (`e/bench-01.txt`, `e/bench-02.txt`) show the same `PHY auto-negotiate timed out` / `Failed to initialize network driver` as every I boot, so the arms agree and the cable is the cause; say that. `git diff 2d6d4d01 0b8915ca -- kernel/net` is empty and `kernel/drivers/macb.c` differs in comments only, so the ruling stands, but Pi 5 networking was exercised on neither arm.
- **S10 (I5).** Cell (b) ran all B boots, then all I boots (not interleaved); the 0.2 s difference is inside the spread.
- **S11 (I5).** g13, g14, g15 and g22 were not measured (extra builds not made). The docs say so; an issue should track the re-measurement if those rows are to be kept.
- **S12 (I6).** `kernel/CLAUDE.md:127` still lists "the Jetson handoff pages at the front of the block" among the NC region's users.
- **S13 (I6).** `docs/jetson-camera-imx219-plan.md:129` "SLM-OS inherits that state via kexec" (present tense, under a correct status banner).
- **S14 (I6).** `docs/design/slm-integration.md:60` says the Jetson ramdisk was "raised to 1.25 GB"; the 2026-12-04 UEFI boot prints `Created RAM disk 'ramdisk0': 65536 KB` (`P6/g/g-boot2.boot.txt`). This is #1191's first bullet, and it is not kexec-specific.
- **S15 (I6).** Root `CLAUDE.md:481` still reads "Last updated: 4 November 2026" after the Jetson section rewrite.
- **S16 (I8).** #1139 and #1228: the root cause of neither was established, and the kexec captures of the same runs also show 0 of 20, so the data say "not reproduced", not "kexec-specific". Close with "trigger path removed; 0 of 41 UEFI suite boots (upper bound about 7 % at 95 %); reopen if seen", not with a claimed cause.
- **S17 (I8).** #1128 (SCTLR EL0 controls differ by CPU and boot path) names "Jetson kexec CPU 0" in its title but also covers Pi 5; keep it open and retitle. #1191: the second bullet is moot, the first is S14; keep open or narrow.
- **S18 (I8).** #702 (`compute_ready` hardcoded to 1 on Jetson, "decoupled from handoff state") should be re-read against the cold channel; it is neither closed by the sunset nor labelled.

## 4. Residue classification and #1139/#1228 counts

### Residue, whole tree at `0b8915ca`

Own pattern: `kexec`, `slmos-kexec`, the deleted helper and launcher names, handoff v3 to v6, `inherit`, "Linux left", pre/post-kexec, `noshutdown`, `keepalive`, `autokexec`. Excluded: `.git`, `docs/archive`, build output.

| Scope | Hit lines | Lines with "kexec" | Files |
|-------|-----------|--------------------|-------|
| Code, build and scripts | 907 | 478 | 109 |
| Docs outside `docs/archive` | 751 | 579 | 70 |

Classification of the 478 "kexec" lines in code:

| Class | Lines | Where |
|-------|-------|-------|
| x86-64 kexec harness (kept by ADR 0018) | about 260 | `Makefile` (67), `scripts/x86-kexec-*.sh`, `scripts/tests/verify-kexec-build.sh`, `scripts/make-bzimage*`, `CMakeLists.txt` `KEXEC_BUILD`, `kernel/arch/x86_64/`, x86 linker scripts, `kernel/tests/test_x86_boot.c`, `scripts/ci/`, x86 sections of `kernel/CLAUDE.md` |
| False positive ("key exchange") | 10 | `kernel/lib/wolfssh` |
| QEMU direct load (`BOOT_SOURCE_DIRECT`) | 13 | as in `P2/residue.md` |
| Dated or labelled history | about 185 | Jetson-side comments marked "removed in #1252 / ADR 0018", "former kexec boot" |
| Unjustified | about 15 | below |

Unjustified (present tense, no history label on the line or its paragraph):

- `CMakeLists.txt:438`: "(UEFI-direct boots; refused after kexec)". A kexec entry now halts in `kernel_main` before any driver; -21 (`PCIE_C8_REFUSED_NOT_UEFI`, `kernel/drivers/pcie/pcie_c8_guard.h:43`) is now documented as the QEMU direct-load case.
- `CMakeLists.txt:1641`: "known-good demo set immediately after kexec".
- `kernel/mm/pmm.c:637-638`: "On jetson-nano-2 after kexec, 1 to 2 suite boots in 10 end with ... (#1207, open)". #1207 is CLOSED (completed).
- `kernel/mm/pmm.c:1035`: "the halt persists with it fixed (3 of 20 kexec suite boots)".
- `kernel/gpu/nvidia/ga10b_channel_handoff.h:164,204,277,336`: field comments describe the Linux helpers in the present tense (the file header does label the history).
- `scripts/cma-probe.c:13`, `scripts/{eviction,mnist,sched}-extract-weights.py`, `scripts/cuda/add_bias_relu_fp32.cu:14`, `gemm_fp32.cu:16`, `conv2d_hmma_fp16.cu:19` ("matches MNIST launcher today"), `matmul4x4_mt_fp32.cu:14`, `scripts/cuda/MANIFEST.json:25`: refer to "the launcher" or "the channel helper" as current. #1353 tracks removing the tools; until then the text is wrong.
- `kernel/CLAUDE.md:127` (S12), `docs/jetson-camera-imx219-plan.md:129` (S13).

Comparison with `P2/residue.md` (its pattern, `kernel/ runtime/ host-tools/`):

| | Hits |
|--|------|
| `residue.md` total (QEMU DIRECT 13, comment history 211, other 175, x86 harness 52) | 451 |
| Same grep at `0b8915ca` | 405 |
| Current hit lines not found in `residue.md` | 36 |

### #1139 and #1228 over UEFI suite captures

Rules: #1139 is a `task never ran` line or a `[FAIL]` of `test_task_entry_unmasks_irq`, `test_kernel_pan_not_armed` or `test_multicore_basic`; #1228 is a PAGE FAULT whose ELR is in `pmm_alloc_pages`. Counted with `grep -a`.

| Capture set | Files | Complete suite boots | #1139 | #1228 | PAGE FAULT lines |
|-------------|-------|----------------------|-------|-------|------------------|
| `parity-2/C1/uefi-*` | 11 | 10 (`uefi-01` has no summary; `uefi-01r` replaces it) | 0 | 0 | 0 |
| `parity-2b/R4/uefi-*` | 10 | 10 | 0 | 0 | 0 |
| `sunset-entry/K5/uefi-*` | 5 | 5 | 0 | 0 | 0 |
| `sunset-3/P6/a/integ-*.txt` | 10 | 10 | 0 | 0 | 0 |
| `sunset-3/P6/a/bench-*.txt` | 3 | 3 | 0 | 0 | 0 |
| `sunset-3/P6/d/suite-*.txt` | 3 | 3 | 0 | 0 | 0 |
| **Total** | 42 | **41** | **0** | **0** | **0** |

For contrast, the kexec captures of the same runs (`parity-2/C1/kexec-*` 10, `parity-2b/R4/kexec-*` 10) also show 0 and 0. The three #1139 tests are present and `[PASS]` in the sampled captures, so a zero is a real pass and not a missing test. The only `pmm-verify FINDING` lines in any capture are the verifier's own self-test (2 lines per boot).

Closing #1139 (seen once, after a kexec from a Linux up 7.4 h) and #1228 (1 of 3 kexec test-kernel boots) is justified on "trigger path removed and not reproduced in 41 UEFI boots". It is not shown that either was caused by kexec.
