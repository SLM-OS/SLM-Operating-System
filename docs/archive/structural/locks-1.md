# Lock discipline gauntlet, run 1 (epic #1365)

Structural review Recommendations 4 and 9. Bars: `triage-2.md` §7.2, amended by the owner's brief
(2026-12-07). Orchestrator on Opus; one Opus builder per component; blind critics on Fable, at most
4 rounds per component.

## Settled before fan-out (Step 0)

| # | Item | Settled |
|---|---|---|
| S1 | Benchmark sha | `776c2a82` (origin/main HEAD, 2026-12-07 09:40Z). Every component branches from it. |
| S2 | Host load | The host is shared (a docs-thread benchmark used about 6 of 8 cores; load 8-10 at start). QEMU runs from this gauntlet go through a slot limiter (2 shared slots, 1 reserved for L0's rate runs, 1 for the orchestrator), which logs the load average with each run. L0 interleaves commits round-robin so load falls on all of them alike. |
| S3 | Option names | Make `LOCKDEP=ON\|OFF`, CMake `LOCKDEP`, C `CONFIG_LOCKDEP`, cargo feature `lockdep`. OFF in production, ON by default in test kernels (owner). |
| S4 | Time cap | About 5 min for L2 + L5 together, **ARM64 and x86-64 `make test` deltas summed** (owner, 2026-12-07). Measured from a `kernel-test-clean` state with cargo caches warm, alternating base/head pairs; the cold figure is reported separately. |
| S5 | L2 bar (c) and #1367 | The #1367 trylock change is its own commit. The lockdep commits are compared with the benchmark plus that commit (zero difference expected with LOCKDEP=OFF); the objects the #1367 commit changes are listed separately. |
| S6 | Hardware | Only the orchestrator drives labctl (one labctl session, boards serialized). L0's cell (10 suite-boot passes per board) and L4's cell (one Jetson suite boot) run at the component stage with those branches' test kernels; the rest at integration. |
| S7 | L0 bar (e) | 100 consecutive ARM64 passes on the loaded host, at least 20 of them full `make test` runs, the rest coherency-suite-only filtered runs in the same QEMU configuration. The test is ARM64-only (no x86 cell). With the quarantine removed, the PR's CI `qemu-test` cells must pass. |
| S8 | Context-switch readings | Compared with the ledger baseline (jetson-nano-1 162.5 ns, pi-5-2 236.3 ns) and with main measured on the same board in the same session, since this run's boards are jetson-nano-2 and pi-5-1. |
| S9 | Qwen on jetson-nano-2 | Its ESP was 512 MiB, too small for the 1.1 GB GGUF. Owner chose to grow it to 4 GiB the way jetson-nano-1's was grown (board change, listed below). |
| S11 | #1230 during component rounds | Settled during round 1, after L1 saw ARM64 `make test` fail 5 of 5 runs, each only on `test_litmus_patterns_pass` (the benchmark control too, load 7-29). For every component except L0, an ARM64 `make test` cell is green when its only failure is that test, judged by `scripts/ci/make_test_quarantine.sh` (how CI gates today). The integration branch, which contains L0, must be green with no quarantine. The shared QEMU pool went from 2 to 3 slots at the same time, after the docs-thread benchmark ended. |
| S10 | PRs | Components that need CI (L0, L5) open draft PRs into main during their rounds; every component gets a PR into main after its critic passes. No merge before the integration bar and the integration critic pass. |

## Progress

| Component | State | Critic round | Cells passed/failed | Open fixes | Issues filed |
|---|---|---|---|---|---|
| L0 #1230 litmus | **passed** r2 (regrade of (f)+(g)); follow-ups at 5b7527e6 | 2 | 7/0 | - | #1232 (occurrence comment); #1230 closed |
| L1 ctx offset assert | **passed** r1 (doc follow-up) | 1 | 5/0 | kernel/CLAUDE.md + x86 comment (outside bar) | #1433 (filed); #1137 (occurrence added) |
| L2 lockdep-lite C, #1367 | **passed** r2; integration fix: cross-CPU test pinning (see Integration) | 2 | 5/0 | outside bar: lockdep_spin_wait test, uart_lock trylock loop, test-kernel builds per config, switch_in overflow | #1445, #1446 (filed); #1184, #1163 (occurrences); #1458 (integration) |
| L3 Rust lock type | **passed** r4; integration fix c7d00f44 (reused-slot test) | 4 | 3/0 | ledger row figures (measured at integration) | #1435, #1436, #1456, #1457 |
| L4 no UART under dispatch lock | **passed** r4; follow-ups at 74a730a8 | 4 | 5/0 | - | #1434, #1454, #1455 (filed); #1140 (57 sites listed); #1458 (integration) |
| L5 runtime-test in make test | **passed** r1 (follow-ups) | 1 | 4/0 | docs wording, wiring-check seeded break (outside bar) | #1432 (filed); #1137 (occurrence) |
| L6 #1047 audit | **passed** r2 (follow-ups) | 2 | 3/0 | outside bar: is_unlock off-by-one, hardcoded paths, deterministic witnesses | #1438, #1439, #1440, #1441, #1448, #1449, #1450 (filed); #1104, #1435, #1436 (reused/attached) |
| Integration | PASS (critic r2, 6/6); merged into main | 2 | 6/0 | none | #1458 (comment), #1459, #1462, #1463; #1220 (occurrences, test fixed) |

## Critic rounds

(One entry per round, newest last.)

- **L6 r1 delivered** (lock/L6-audit c3173946): 415 grep hits audited (G1 `spin_lock_irqsave(` 235, G2 `spin_lock(` 9, G3 `.lock()` 49 at 776c2a82, reproducing the review's 221/6/38 at c69438a2; G4 Rust guard acquisitions 122 added by the builder); 366 safe, 42 unsafe (all Rust), 7 n/a. Critic r1 (Fable) launched.
- **L1 r1 delivered** (lock/L1-ctx-offset 85635a3a): `kernel/include/task_layout.h` holds `TASK_CONTEXT_OFFSET` and the `CTX_*` offsets for both `context.S` files; `_Static_assert`s in `task.h`. Mutation fails the build on both arches; neutralised production objects identical on QEMU_VIRT, RASPI5, JETSON, X86_64; ARM64 `make test` failed only #1230 (S11), x86-64 green 2 of 3 (one #1137 flake). Critic r1 (Fable) launched.

- **L3 r1 delivered** (lock/L3-rust-lock 6715530e): `sync::RtLock` (modes `lock_irqsave`, `try_lock`, `lock_yielding`) with a lockdep IRQ-state check under the `lockdep` feature; 119 acquisition sites migrated (64 IRQ-saving, 2 one-shot try-lock, 53 try-lock + yield); `check-rust-locks.py` in `make test` with an allowlist. Its lockdep found a real #1093-shape bug (`slm::session` taken with IRQs masked from `test_runner_parks_without_a_lock`), fixed in scope by making `SESSION_LOCK` IRQ-saving. Critic r1 (Fable) launched.

- **L2 r1 delivered** (lock/L2-lockdep fa32d696): lockdep-lite (`kernel/src/lockdep.c`), classes from `DEFINE_SPINLOCK` / init-site compound literals, held stack moved with the task across `switch_to`, scheduler classes flagged `LOCKDEP_F_SCHED`; 7 seeded reports (6 checks + a 3-class cycle). **#1367: strong** (de1c7edf): ARM64 retries LDAXR/STXR when only the STXR failed; reason: `slm_gpu_try_run_with_input` and `pmm_verify_tick` treat a 0 as "busy", and tests assert a free lock is acquired; test forces STXR failure with a CLREX hook. One out-of-seed report (rq_lock recursion in `sched_migrate_task`, deliberate CPU-id-ordered pair) fixed by one annotation line, `spin_lock_nested(...,1)` (8bda1a19). Overhead ARM64 +7.4 s, x86 +0.8 s. Critic r1 (Fable) launched.

- **Critic deliveries.** The round-1 critics' SendMessage replies to "team-lead" never arrived; their gradings were taken from their transcripts and saved as `<Lx>/round1-critic.md` in the scratch dir. Later critics also write a file.
- **L1 r1 verdict: PASS (5/5).** x86-64 `make test` was green 2 of 3; the red run was `test_net_burst_8_sends_async` (#1137/#1163, predates the branch, test kernel byte-identical to the benchmark's): passed as a judgment call. Outside the bar: `kernel/CLAUDE.md` still describes the hardcoded offset; sent to L1 as a docs follow-up.
- **L5 r1 verdict: PASS (4/4).** ARM64 +26.4 s warm (pairs +10.0/+19.7/+49.7), x86-64 +0.6 s (noise), cold +62.7 s; CI run 47819659006 123/123 at the head. Outside the bar: docs overstate lock separation (kernel cargo builds still serialize, #941), the lock-demo comment claims a target-dir lock not shown, no seeded break of the wiring check; sent to L5 as follow-ups.
- **L6 r1 verdict: FAIL (b).** 20 sampled rows: 2 misclassified (ipc.c 95/96: `wake_one` -> `ai_xgb_assign_cpu` spins on the plain xgb lock under an IRQ-saving section, while the same shape at `msg_router.rs:1512` is unsafe), 2 with a wrong section extent (69, 204); `sections.py` ends a section at the first textual unlock (81 sections affected). Fixes sent verbatim for round 2.
- **L3 r1 verdict: FAIL (a), runtime half.** The runtime mutation sits in `get_ptr`, off the net_pump path, and both sides of the report ran with IRQs on; no suite test calls the telemetry path with IRQs masked, and changing `REGISTRY_LOCK.try_lock()?` to `lock_yielding()` escapes both checks. Static half, (b) and (c) passed (all 119 inventory rows matched). Outside the bar: `lock_yielding` reached with IRQs masked calls `schedule()`; strict-priority livelock; the `reset_seq` behaviour change. Fixes sent for round 2.
- **L2 r1 verdict: FAIL (b).** One of three default ARM64 runs hit the 120 s `TEST_TIMEOUT`; x86 OFF run 6 failed on #1445. (a), (c), (d) and #1367 passed; the `spin_lock_nested` fix judged obviously right. Outside the bar (reviewer-blocking): false `cross-cpu-unlock` after a preempted holder migrates; no test that the held stack follows the task; the sched-class exemption can hide a real `yield()` under `rq_lock`. Orchestrator settled the timeout as S12. Fixes sent for round 2.
- **S12 (orchestrator):** `TEST_TIMEOUT` is a hang guard, not the owner's budget; L2 may raise the ARM64 value to at most 180 s (x86-64 unchanged). The measured `make test` delta still counts against the ~5 min cap.
- **L4 r1 delivered** (lock/L4-gpu-uart 2d39d17f): `check-gpu-lock-print.py` (name-based call graph, allowlist with exact per-function print counts tied to issues) in `make test`, plus a LOCKDEP-only runtime counter (`LOCKDEP: uart-under-gpu-dispatch-lock`). Both mutations caught statically, one also at run time. Hardware cell (b): a Jetson LOCKDEP=ON suite boot, run by the orchestrator.
- **L5 r1 delivered** (lock/L5-runtime-test ea3b525d, draft PR #1437).

- **L4 r1 hardware cell (b):** test kernel from a `git archive` of 2d39d17f (with `make oplib-shaders`) booted UEFI-direct as a session image on jetson-nano-2: suite summary reached, 0 halts, 9 failures all listed (#1267-#1271); 2 `LOCKDEP:` lines, both from the seeded test (site `seed_print_cb` by addr2line). Nothing to file.
- **L4 r1 verdict: FAIL (a), static half.** Five escapes: the "weights" file filter dropped `oplib_weights_pool.*` (called under the lock), static inline header functions were not followed, and acquire / `slm_gpu_call_locked(` calls split over lines opened no section. Run-time half, (b) and both `make test` cells passed. Fixes sent for round 2.
- **L4 r2 delivered** (6dd23dfd): narrowed filter, header inlines followed, split calls joined, lock wrappers detected; every reproducer case caught; `LOCKDEP-SUMMARY` line added at suite end. Run-time code changed, so (b) is re-run before the r2 critic.
- **L6 r2 verdict: PASS (3/3).** 28 rows read (none from r1's sample, 10 changed in r2), 0 misclassified; one rule R1x for C and Rust (the five `ipc.c` `queue->lock` rows now unsafe, #1104/#1448); extents end at the dominating unlock; 415 rows: 360 safe, 48 unsafe, 7 n/a. Outside the bar: an off-by-one in `is_unlock` (no class change), hardcoded paths in the re-run scripts; sent as follow-ups.
- **L2 r2 verdict: PASS (5/5).** 6 ARM64 ON runs green under S11 (5 consecutive in one slot hold, 109.9-117.7 s), x86 ON 3/3, x86 OFF 4/5 (the red run is `test_net_burst_8_sends_async`, #1163, also seen in L1 and L5 logs without lockdep); objects stamp-neutral, 0 differing on 4 platforms with LOCKDEP=OFF; cost ARM64 +6.1 s, x86 none; ARM64 `TEST_TIMEOUT` 180 s (S12). Round-1 items 1-6 fixed (cross-CPU rule keyed on the held stack, migration test, sched-class exemption removed, trylock marks IRQ usage, `lockdep_spin_wait`, one shared trylock asm text with `check-trylock-strong`). Outside the bar: `lockdep_spin_wait` only in the SWO_DIAG build, `uart_lock_ordinary()`'s trylock loop has none, RASPI5/Jetson/NET_SSHD/AI_SCHED test kernels not built; sent as follow-ups.
- **x86-64 flake judgment (L1, L2):** the x86 cells were passed with one red run each on `test_net_burst_8_sends_async` (#1137/#1163), an open flake that predates the branches and recurs on kernels without them. No settlement was written for it; the integration run must be green on x86-64 without it, or the failure re-shown on main.

- **L0 r1 delivered** (lock/L0-litmus c50b2128, draft PR #1443). Rate history, 20 interleaved full suites per commit: 776c2a82 12/20, 43fffd44^ 13/20, 43fffd44 16/20, 1d65f826^ 14/19, 1d65f826 12/20, November baseline 6c1f4c9c 15/20: **no jump at any commit**; all 401 failures at `mp_weak_rows`, never a forbidden outcome. Cause measured: in every weak row the reader vCPU executed no observation during the writer's 1-4 ms store interval (23/23 weak rows, 0/193 passing rows); host CPU quota and guest IRQs ruled out; CNTPCT reads (QEMU global lock) a partial contributor. Fix: the MP writer holds before its last store until the reader has published progress (bounded). 100/100 consecutive at 1880b69d; quarantine removed; CI green.
- **L0 hardware cell (g) at c50b2128:** jetson-nano-2 10/10 and pi-5-1 10/10 suite boots: `test_litmus_patterns_pass` PASS and "MP weak rows: 0" in the litmus run every boot, failures all listed (#1267-#1271 nano-2, #1267-#1269 pi-5-1), 0 halts. The 30/12 weak-row lines are the injected negative controls.
- **L0 r1 verdict: FAIL (d).** (a), (b), (c), (e), (f) and the nano-2 half of (g) passed. (d): the hold makes the progress check pass rows in which no observation raced a store; it is on in hardware runs and `coherency litmus` too; a delayed-visibility defect shorter than the hold's budget now passes; nothing records that the hold engaged. Also: the cause wording over-states the CNTPCT lock; the November 3/20 is unexplained. Fixes sent for round 2; (g) will be re-run on the round-2 head.
- **L3 r2 verdict: PASS (3/3).** Runtime half now on the real net_pump path with IRQs masked; both seeded mutations fail `make test` with a report from a masked waiter; all six r1 static misses caught; inventory 119/119 at the new head; no context-switch row needed (nothing on the `bench context` path). Outside the bar: builds where secondary tasks run masked by design (no SECONDARY_PREEMPT) would take the masked branch on every contended `lock_yielding`; `task_sleep_ms` consumes a pending wake. Sent as follow-ups.
- **L4 r2 hardware cell (b)** at 6dd23dfd on jetson-nano-2: 2 seeded lines only, `LOCKDEP-SUMMARY ... total=6 reports=2`, 9 listed failures, 0 halts.
- **L4 r2 verdict: FAIL (a), static half.** Round-1 escapes all fixed; 29 new mutations, of which these escape unstated: prints inside release helpers before the unlock (`dispatch_lock_release`, `lockdep_gpu_uart_releasing`, new release wrappers; N1 also invisible at run time), `__attribute__((..))` before a function name drops the definition, the lock taken through function-like macros, `slm_gpu_call_locked(&cb, ..)` and cast forms, header macros calling statics, `extern "C"` blocks. Fixes sent for round 3.

- **Integration, first merges:** L1, L5, L2 and L6 merged into lock/integration without conflicts. A trial merge (`git merge-tree`) shows that L3 conflicts with L2 in `CMakeLists.txt`, `Makefile` and `runtime/Cargo.toml`: both add the same `LOCKDEP` option and `lockdep` cargo feature, so the conflict is resolved when L3 merges. L2 and L5 both edit the root `CLAUDE.md` (build commands); those edits reach main only through their PRs.
- **L3 follow-up** (80373c6a): `lock_yielding` and lockdep treat task context on CPUs whose tasks run masked by design as IRQs-on; `task_backoff_sleep_ms` keeps a pending wake; the release-side CAS exemption added.
- **L3 r3 verdict: PASS (3/3)**, with four defects outside the bar, all in the follow-up:
  - the masked-by-design predicate is per CPU, but the mask state moves with the task;
  - the idle exclusion tests `id != 0`, but idle tasks have ids 1-4;
  - `task_backoff_sleep_ms` drops a wake if the task resumes after its deadline;
  - the CAS exemption lets an inverted-polarity spin lock through (a regression from c0d6204b).
  All four were sent back. The component stays passed on its cells.
- **L4 r3 delivered** (5a58593d), static check only: release helpers walked with the lock held, `__attribute__` heads, lock macros, `&fn`/cast callbacks, header macros resolved per including `.c`, `extern "C"`; 55 host tests.
- **L4 r3 verdict: FAIL (a), static half.** All round-2 points are fixed. The (b) boot at 6dd23dfd stands, since only a comment changed in compiled code. Still missed:
  - a `goto` error-path print after a same-depth release (P1 family); the label's code is filed as not held, and the function then counts as a release helper;
  - the deferred report moved under the lock (`lockdep_gpu_uart_report` is in STOP by name);
  - function heads with an earlier parenthesised macro (four real definitions misparsed, none on the GPU path).
  Fixes were sent for round 4, the last.

- **L0 r2 delivered** (265d70f9).
  - A held MP row is now recorded (`held=1 held_us=<n>`), counted (`# MP held rows: N`) and judged: accepted only on QEMU (`COH_MP_ACCEPT_HELD`), weak on every other build, in the suite and in `coherency litmus`.
  - Tests cover both judgements.
  - 100/100 consecutive QEMU runs at 265d70f9; 65 of 3600 MP rows held, longest wait 12.6 ms.
  - Cause wording is now the measured fact plus a hypothesis.
  - The quiet-host re-run is 6c1f4c9c 7/20 vs 776c2a82 8/20, so the rate follows host conditions, not a commit. The November 3/20 is still not reproduced.
  - f4e7d2ff is 15/20.
- **L0 hardware cell (g) at 265d70f9:** jetson-nano-2 10/10, pi-5-1 10/10.
  - Litmus PASS in every boot, with `MP held rows 0 of 90` (nano-2) and `0 of 36` (pi-5-1), weak 0, and 0 halts.
  - One unlisted failure on pi-5-1 boot 2: `test_slm_stats_live_from_second_session` (`live_saw_header`), the open #1232; an occurrence comment was added there. It is unrelated to the litmus change.
- **L0 r2 verdict: FAIL (f)**, everything else PASS, (g) pending at grading time.
  - (f) failed because the PR body's sentence "the orchestrator closes #1230 after the hardware cell" linked #1230 as closed-on-merge.
  - The orchestrator reworded the sentence; `closingIssuesReferences` is now empty. No code change.
  - The critic was resumed to regrade (f) and (g).
- **L4 r4 verdict: PASS (5/5).**
  - The goto error path, the report call, head names, the parenthesised lock and brace-less early exits are all caught.
  - Both checkers compared on the real tree: identical sections and reachability, and the allowlist stays at 59.
  - The (b) boot at 6dd23dfd stands, since compiled code changed only in a comment.
  - Notes: a backward-goto blind spot and one false-positive shape (print after the success unlock with an error-label unlock) still to be listed. Sent as doc follow-ups.
- **L3 r4 verdict: PASS (3/3).**
  - All four round-3 defects are fixed: a per-task `entry_masked` byte, idle recognised by flag, early wake recorded under `sleep_queue_lock`, and a discard-only CAS exemption.
  - No lost or duplicated wake. A stale-`flags`-on-slot-reuse bug in `kernel/sched` (pre-existing; L3's test exposed it) was fixed with a test.
  - The critic judged the scope's ledger trigger not met (nothing on the `bench context` path changed), but the ledger's own Rule covers `kernel/sched` changes. So a row is added, with the figures measured at integration.

- **L0 r2 regrade: PASS (7/7).** (f) passes with the PR body reworded; (g) passes on the 20 hardware boots. #1230 closed by the orchestrator with the rate history and the hardware result.
- **Follow-ups after the passes (no regrade; text, tests or docs only):**
  - L0 5b7527e6: the per-build judgement is pinned with `_Static_assert`; QEMU fails if half or more of the MP rows are held; four summary labels; help text and `docs/shell.md`. 20/20 ARM64 `make test`, x86 pass, CI run 47890667418 green (123 checks).
  - L3 af57ca51: production `make kernel` fixed. It had failed at e8043db8: functions used only by the `lockdep` feature were unused under `deny(warnings)`. No critic round had built a production image; the integration bar builds and boots them.
  - L4 74a730a8: the backward-goto blind spot and the error-label false positive are documented and pinned by host tests; #1454 and #1455 filed.

## Integration (lock/integration)

### Merges

| Commit | Merge | Conflicts and resolution |
|---|---|---|
| b0061db2 | L1 | none |
| 40c1e851 | L5 | none |
| 7df4f70f | L2 | none |
| df258fcb | L6 | none |
| 5ac1254f | L4 | Makefile (L2's side, plus `check-gpu-lock-print` in the `test` prerequisites); `slm_ffi.c` (L4's placement with L2's `DEFINE_SPINLOCK`, so reports name the class); `docs/testing.md` (both); `scripts/gpu-lock-print-allowlist.txt` (three LOCKDEP-only report entries, #1458) |
| 0c8774d2 | L3 | CMakeLists (one `LOCKDEP` option, both comments); Makefile (L2's CMake arguments; **one** Rust-feature mechanism, L3's explicit `RUNTIME_LOCKDEP`, L2's goal-sniffing block removed because it added the feature a second time); `runtime/Cargo.toml` (L3's comment); `docs/architecture.md` (three checks listed) |
| a31af45c | L0 (5b7527e6) | `docs/building.md`: L5's runtime-test sentence kept with L0's empty quarantine list |
| feb937af | L3 integration fix (c7d00f44) | none |
| c9d8cebb | L2 integration fix (9899e77f) | none |
| e745569d | L3 ledger row figures (400b8ee0) | none |
| bbefe6da | L2 #1220 test fix (4875ed36) | none |

**#1458** (L2 x L4): with both merged, `check-gpu-lock-print` reached `ld_report`, `ld_report_internal` and a false `putc` resolution under `g_gpu_dispatch_lock`. These are LOCKDEP-only report paths, allowlisted with the issue number.

### Findings at integration

- **pi-5-1 suite boots 1-2 at a31af45c:** `test_rtlock_reused_slot_has_no_stale_flags` failed in both ("task slot not reused"). The test assumed the next `task_create` takes the slot just freed, and `task_destroy` on a never-run READY task leaked a slot each run. Sent back to L3: c7d00f44. The test now owns its slot (never runnable), puts the stale bits on the freed slot, reclaims it, and checks `flags == 0`. Seeded: with the `task_create` clearing removed it fails. Test only, so the production images are unchanged.
- **pi-5-1 suite boot 4 at feb937af:** `test_lockdep_cross_cpu_unlock_reported` failed. Expected lock CPU 1, got 3: the locker was queued on CPU 1 with no affinity, and work stealing moved it. The report itself was right (`locked on cpu 3 ... unlocked on cpu 2`). Sent back to L2: 9899e77f. It pins `ld_xlock`/`ld_xunlock` to CPUs 1 and 2, and `ld_exit` to its CPU. `ld_migrate` was already pinned and re-pins itself. No other L2 test creates tasks.
- **`make runtime-test` at a31af45c:** 1 failure in 4 runs, `telemetry::concurrent_reader_sees_coherent_pairs_and_never_stops_the_writer` ("no consistent read at all", load 11.5). `telemetry.rs` is unchanged since main, so this is a pre-existing host-load flake. Because L5 puts runtime-test inside ARM64 `make test`, it can now fail `make test`. Filed as **#1459**, linked from #1365.

- **Suite boots at 17b9c489 (LOCKDEP=ON test kernels):** pi-5-1 5 of 5 clean. jetson-nano-2: 10 boots, 0 halts, summary reached in all 10, `reports=11 unlisted=0` (all seeded) in all 10, but **2 of 10 failed `test_slm_stop_from_second_session_during_prompt`**. That is open #1220, which is not in the known list; its FAIL line is character-interleaved with the second session's output, so the classifier counted it only through the total/listed mismatch. The same board had 0 failures in the 20 boots at the L0 heads, which had no lockdep. Orchestrator's reading: the test is racy (the scripted prompt ends in about 27 ms while the second session first prints `slm stats`), and LOCKDEP=ON, now the test-kernel default, slows that path. That makes it L2's integration fix, and the orchestrator extended L2's scope to that one test. **Corrected by L2 (4875ed36):** lockdep is not the cause. On QEMU, `slm stop` arrives 2.3-2.8 ms into the prompt with LOCKDEP on and off alike. The failure needs the unpinned second task to be stolen onto another CPU, so that it runs in parallel with the prompt. With it pinned to another CPU and `--max 100`, 20 of 20 fail with the board's signature; on the prompt's CPU, 20 of 20 pass. The fix pins the second task and holds the prompt's first input poll (5 s wall-clock bound, asserted) until every verb has run, `slm stop` last. Result: 20/20 on QEMU LOCKDEP=ON; with `slm stop` seeded as a no-op it fails 20/20. Occurrence comment on #1220. #1262 and #1284 occurrences: 0 in all 15 boots.

### QEMU and CI (at a31af45c; benchmark 776c2a82)

| Run | Benchmark | Integration |
|---|---|---|
| ARM64 `make test` (2 timed pairs after warm-ups) | 193.2, 201.9 s | 232.6, 234.7 s |
| x86-64 `make test` (2 timed pairs after warm-ups) | 158.3, 156.3 s | 178.8, 165.7 s |

All 12 runs pass, the litmus included (no quarantine). `make test LOCKDEP=OFF` passes on both arches (checks compiled out); the LOCKDEP=ON runs show `reports=11 unlisted=0` (all seeded) on both arches. **Time delta:** ARM64 +36.1 s, x86-64 +15.0 s; **+51 s summed** against the 300 s cap. The x86 pairs ran at load 19-26.
CI: build-matrix run 47902081734 on a31af45c, 123 jobs, success.

### Production images (LOCKDEP=OFF) at a31af45c

| Board | Boot | Result |
|---|---|---|
| pi-5-1 | 1 | shell in 16.5 s; macb no link (as on main); `bench context` 236 / 236 ns |
| pi-5-1 | 2 | shell in 16.3 s; 236 ns |
| jetson-nano-2 | 1 | shell in 44.5 s; Qwen decode 53.662, 53.663 (p1), 53.693 (p2), 53.761 (p3) tok/s against main's 53.728-53.744, bytes identical (1376 / 1221 / 1277); `slm outcheck` PASS (identical, same 16 tokens as main); `bench context` 161 / 159 ns; NDIV 135 on all CPUs |
| jetson-nano-2 | 2 | shell in 44.3 s; 165 / 159 ns |

Context switch against the ledger baselines (jetson-nano-1 162.5 ns, pi-5-2 236.3 ns) and main on the same board (nano-2 162 / 160, pi-5-1 239 / 239): no regression. Qwen decode is within 0.2% of main. p2 and p3 ran once each instead of three times, because the repeat spread was 0.001 tok/s.

### Final head 48c5483a

The suite boots must run on the head that merges, so every integration fix restarted them. At 48c5483a (all fixes above merged):

| Run | Result |
|---|---|
| ARM64 `make test` (LOCKDEP=ON default) | pass, 395 s at load 33 |
| x86-64 `make test` (LOCKDEP=ON default) | pass, 244 s at load 18 |
| ARM64 `make test LOCKDEP=OFF` | pass, 336 s |
| x86-64 `make test PLATFORM=X86_64 LOCKDEP=OFF` | pass, 200 s |
| `make runtime-test` | pass (352 + 372 tests) |
| CI build-matrix run 47931028612 | success |
| jetson-nano-2, 10 suite boots (LOCKDEP=ON test kernel, sha256 9ff89bf855f18138) | 10/10: summary reached, 0 halts, 9 failures each, all listed (#1267 x1, #1268 x1, #1269 x1, #1270 x3, #1271 x3), none unlisted; `[LOCKDEP] summary: reports=11 unlisted=0` and `LOCKDEP-SUMMARY: uart-under-gpu-dispatch-lock total=6 reports=2` (all seeded) in every boot; litmus PASS; `test_slm_stop_from_second_session_during_prompt` PASS in all 10 |
| pi-5-1, 5 suite boots (LOCKDEP=ON test kernel, sha256 365609ed36b1f406) | 5/5: summary reached, 0 halts, 3 failures each, all listed (#1267, #1268, #1269); same LOCKDEP lines; litmus PASS; #1220 test PASS in all 5 |
| #1262 / #1284 occurrences | 0 / 0 in all 15 boots (report only) |

The wall times of the final QEMU runs are not a timing measurement (host load 18-33 while other runs shared the host); the time delta stays the paired measurement at a31af45c, and the later fixes are test-only changes of a few tests. Lockdep reports outside the seeded tests: none at any integration head on either board or arch. Production images were not rebuilt after a31af45c: every later change is under `kernel/tests/` or docs, which the LOCKDEP=OFF production build does not compile.

### Integration critic, round 1 (Fable, blind): FAIL (I6), 5 of 6 cells pass

- **I1-I5 PASS.** The critic re-derived the QEMU, CI and suite-boot facts from the raw files, tied the boot stamps to the images, and re-ran the host checks with each component's seeded mutation at 48c5483a: `check-gpu-lock-print`, `check-rust-locks`, `check-trylock-strong` (3 ARM64 platforms), the context-offset `_Static_assert`s (two mutations, both arches), runtime-test failing `make test`, and the Rust IRQ-state check (`cargo test sync::` fails 5 of 13 with the report disabled). All caught.
- **I6 FAIL.** The merge-time allowlist entry `putc 1` (#1458, mine) let a direct `putc()` under `g_gpu_dispatch_lock` pass `check-gpu-lock-print`: with `putc('x', 0);` added to `dispatch_lock_take()`, rc=1 at the L4 tip and rc=0 at 48c5483a. The entry existed because `fmt_vprintf`'s `out->putc(...)` member call resolved to the Lua stub `putc`.
- **Fix (31efc3a1):** the checker no longer resolves a member call to the global function of the same name (a call through a function pointer, already a stated blind spot); `putc` is a print-call name; the entry is removed; two host tests pin both behaviours. The critic's mutation now fails (`FAIL: dispatch_lock_take: 1 print call(s) ... allowlist has 0`). `--list` on the real tree differs from 48c5483a only by the removed false `putc` path.
- **Outside the bar, also done in 31efc3a1:** one `LOCKDEP` option in `CMakeLists.txt` (the L3 merge left two), one pair of LOCKDEP signature checks (three), `LOCKDEP` validated (ON, OFF or unset; before, `LOCKDEP=off` gave C lockdep on and the Rust feature off), the ledger row now states what else the measured branch changed in `sched.c` and `context.S`. Evidence packaging corrected (suite-boot MANIFEST names the trees the images were built in; production session log extracted with every deploy and power cycle; the stray banner labelled).
- **Outside the bar, filed or left to the owner:** unexpected Rust and UART lockdep reports do not fail the suite (#1462, sub-issue of #1365); `kernel/CLAUDE.md` still describes the hardcoded context offset (owner's file; L1's proposed text is in the final report); `make test` can now fail on the #1459 host flake; I4 ran a31af45c production images, not the final head's (the later changes are under `kernel/tests/` and docs; the critic accepted the cell).
- No file under `kernel/` or `runtime/` changed in 31efc3a1, so the test and production images are unchanged and the 15 suite boots at 48c5483a stand. QEMU and CI are re-run at 31efc3a1.

### Integration critic, round 2 (Fable, blind): PASS, 6 of 6 cells

- Graded 31efc3a1 (0d2ba4a1 differs only in this log, which was not used as evidence). I1 re-derived from the raw QEMU logs (ARM64 ON 3410 `[PASS]` / 0 `[FAIL]`, x86-64 ON 1905 / 0, ARM64 OFF 3389 / 0, x86-64 OFF 1884 / 0; runtime-test 352 + 372; LOCKDEP ON summaries `reports=11 unlisted=0`) and CI 47946759986 (123 of 123 jobs). I2-I4 carried: the critic expanded the Makefile's configure arguments for 16 platform/LOCKDEP combinations at 48c5483a and 31efc3a1 and found them byte-identical, and nothing under `kernel/` or `runtime/` changed. I5: 17 mutations of the changed checker, all caught as expected. I6: the round-1 mutation now fails; no test removed, no check narrowed on the real tree.
- Outside the bar (not blocking): the member-call rule widens the function-pointer blind spot in principle (no such site exists; documented and pinned by a host test); parenthesised and pointer calls (`(putc)(...)`, `p = putc; p(...)`) are not caught, as at the L4 tip; `kernel/CLAUDE.md` lines 11, 15 and 36 still describe the hardcoded `TASK_CONTEXT_OFFSET` (owner's file); the ledger's "Now" column carries the 162.5 / 236.3 ns baselines for boards not re-measured; I4 measured a31af45c images; #1458 stays open.

### Merge into main

Squash-merged in the brief's order L0, L1, L5, L2, L3, L4, L6 on top of main 9d4c7e4d (D1, #1444, additions only). Each squash took the integration branch's resolution for every file the component touches, minus the later components' changes, so main's tree after L6 equals lock/integration's plus D1, except for the three CLAUDE.md files: the component edits to `CLAUDE.md` (L5, L2, L4), `kernel/CLAUDE.md` (L4) and `runtime/CLAUDE.md` (L3) were left out of main for the owner (the patch is in the final report). `make test` (ARM64, LOCKDEP default ON) passed on every head; the last head also on x86-64.

## Board changes

| Board | Change | When | State at end |
|---|---|---|---|
| jetson-nano-2 | NVMe ESP grown 512 MiB → 4 GiB (owner-approved, S9): `p1` APP ext4 e2fsck'd (journal recovered, free counts fixed), shrunk, repartitioned to sectors 2048-241680383 (115.2 GiB) and grown to fill; `p2` SLMOS-ESP 241680384-250069646 (4.0 GiB), reformatted FAT32 with the same label and volume ID `CD0A-3B5C`; both PARTUUIDs and names kept; `\EFI\SLMOS\SLMOS.efi` (e639471193f089e7) and `\EFI\L4T\l4t.efi` restored byte-identical; `\slmos\models\qwen2.5-1.5b-instruct-q4_k_m.gguf` added (sha256 6a1a2eb6...e9407e, the fetch-slm pin); Boot0009 "SLM-OS Direct" and Boot000E "SLM-OS NVMe" recreated with the same numbers for the new start, BootOrder unchanged (`0009,0001,...`). Backups and logs: `~/slmos-ref/derivatives/nano2-esp/`. Verified: `jetson-uefi-deploy.sh --check` clean; reboot boots SLM-OS to `slmos>` and `ls /boot/models` lists the GGUF. | 2026-12-07 ~10:50Z | kept: ESP 4 GiB with the Qwen GGUF |
| jetson-nano-2 | Test and production images swapped onto `\EFI\SLMOS\SLMOS.efi` (original e639471193f089e7 kept as `SLMOS.efi.prev`) for the L0 hardware cell, the suite boots and the production checks; one-shot images through `SESSION.efi` / Boot000F "SLM-OS Session". Restored with `jetson-uefi-deploy.sh --restore`, `--session-clear` (Boot000F deleted) and `--check`: `SLMOS.efi` e639471193f089e7, no `.prev`, no session image, BootOrder `0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006`. | 2026-12-07 to 2026-12-08 00:20Z | on, at `slmos>`, `kernel status` build 20261201225356 sha c5e1e44e (the original). Power-on behaviour: boots this SLM-OS image (Boot0009). One silent boot during the restore, caused by a 12 s off time after the SD Linux poweroff (orchestrator error, #1329 pattern); after 55 s off it booted normally. |
| pi-5-1 | `kernel_2712.img` swapped to test and production images (original kept as `kernel_2712.img.prev`); restored by rename, test image deleted; `kernel_2712.img` is again the 2026-10-29 image (6935256 bytes, same as `kernel8.img`). | 2026-12-07 to 2026-12-08 00:15Z | off, as it started. Power-on behaviour: boots that SLM-OS image. |

## Dissent

(Every point where a critic and a builder, or the integration critic and the orchestrator, disagreed,
with both positions.)

1. **L0 r1, cell (d): does the writer's hold weaken the litmus test?**
   - Builder: the reader vCPU executed nothing during the writer's store interval in every weak row, a QEMU scheduling artefact, so holding the last store until the reader has published progress removes a false failure, not a check.
   - Critic: the hold passes rows in which no observation raced a store; it was on in hardware runs and in `coherency litmus` too; a delayed-visibility defect shorter than the hold's budget would pass; nothing recorded that the hold engaged.
   - Outcome: the builder accepted the finding. Held rows are recorded and counted, accepted only on QEMU, weak everywhere else (pinned by `_Static_assert` after r2), and r2 passed. The builder's cause stays a measured fact plus a hypothesis, not a proven QEMU mechanism.
2. **L0 r2, cell (f): PR text.** The critic failed (f) because the PR body linked #1230 as closed-on-merge. The orchestrator held that the substance was right (the orchestrator, not the merge, closes #1230 after the hardware cell) but accepted the fail on the wording and reworded the body; the regrade passed.
3. **L2 r1, cell (b): the 120 s timeout.** The critic failed (b) because one of three default ARM64 runs hit `TEST_TIMEOUT`. The orchestrator ruled (S12) that the timeout is a hang guard and not the owner's time budget, let L2 raise the ARM64 value to 180 s, and kept the measured delta under the 5-minute cap. The critic's r2 pass was graded under S12; the critic's r1 position (a timeout is a failure) is recorded here.
4. **L1 and L2, x86-64 cells: one red run each on `test_net_burst_8_sends_async` (#1137/#1163).** Critics passed the cells as a judgment call (a pre-existing flake seen on kernels without the branches). The orchestrator did not write a settlement and required the integration x86-64 runs to be green without it; they were.
5. **L3 r4: the context-switch ledger row.** The critic judged the brief's trigger not met (nothing on the `bench context` path changed). The orchestrator held that the ledger's own rule covers changes under `kernel/sched` (L3 changed `task_create` and the sleep/wake path) and had a row added with integration figures (Jetson 161/159 and 165/159 ns against main 162/160; Pi 236 ns against 239).
6. **#1220 at integration (orchestrator vs L2).** The orchestrator attributed the two nano-2 failures at 17b9c489 to LOCKDEP=ON slowing the second session. L2 measured that lockdep makes no difference (2.3-2.8 ms with it on and off) and that the failure needs the unpinned second task to be stolen onto another CPU; 20/20 reproductions pinned away, 20/20 passes on the prompt's CPU. L2's position was right; the test fix (4875ed36) follows it, and the 15 boots at 48c5483a pass the test.

