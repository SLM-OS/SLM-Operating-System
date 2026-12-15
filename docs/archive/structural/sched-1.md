# Scheduler-correctness gauntlet, run 1 (epic #1365)

The state races lockdep cannot find: `triage-2.md` §7.1 ("Scheduler correctness"
rows), the L6 audit's unsafe rows, and the test-only scheduler intermittents.
Orchestrator on Opus; one Opus builder per component; blind critics on Fable
(`claude-fable-5-2`, confirmed by a probe at hour 0), at most 4 rounds per
component.

## Settled before fan-out (Step 0)

| # | Item | Settled |
|---|---|---|
| T1 | Benchmark sha | `fbbd0ebf` (origin/main HEAD, 2026-12-08 11:17Z). Every component branches from it. |
| T2 | Shared delay-injection hook | One commit on top of the benchmark, identical on every component branch: `kernel/include/race_inject.h`, `kernel/src/race_inject.c`, option `RACE_INJECT=ON` (Make, CMake `RACE_INJECT`, C `CONFIG_RACE_INJECT`), default OFF everywhere. With it off, `RACE_INJECT_POINT()` is empty and the `.c` is not built. Point ids by range: S0 100-199 … S6 700-799. A component that wants the hook on in its own reproduction test kernel passes `RACE_INJECT=ON`; the default test kernel is unchanged. Reason: seven branches inventing seven hooks would conflict at integration. |
| T3 | #1216 and #139 are closed | #139 has a per-slot generation (`steal_deque.h` `gen_buf`, `task->generation`); #1216 was closed by #1225 (NC-axis removal) without its release/acquire change. S2 re-examines both at the benchmark: a race that still exists gets the method rule (reproduction failing on the benchmark, fix, reproduction passing); one that is already closed is shown closed by a reproduction that fails with the existing guard removed (a mutation) and passes at the benchmark. The critic decides whether that suffices. |
| T4 | #1216's stall vs S0 | #1216's thief stall (H3: idle thieves sleep in WFI until their own tick) is S0's wake-up defect; S0 owns it. S2 owns #1216's memory-ordering half (the `preempt_disabled[victim]` early-out read with no acquire against the victim's plain store). |
| T5 | Hardware | Only the orchestrator drives labctl and the boards (ssh/scp to nano-2's SD Linux included), one board at a time. Builders work in QEMU and on the host, and put hardware requests in their report; the orchestrator runs them and adds the raw captures to the component's evidence. |
| T6 | Baselines (Step 0) | Production images (`make kernel`, default flags) at the benchmark. Per board, 3 boots; per boot: `bench context` ×2 (1000 switches), `bench ipc same 1000` ×2, `bench ipc cross 1000` ×2. Reported: mean of run means, spread, and per-run median (p50) and p99 for ipc. |
| T7 | Ledger rows | A component that changes `kernel/sched/`, `smp`, the context switch or the task lifecycle gets a row measured on its own production images: per board 2 boots × 3 runs of `bench context` (6 runs, the ledger's minimum is 5), against the T6 baseline (6 runs). Delta in ns and %, with the spread and Welch t; above +5% is flagged for the owner. A component whose production objects are identical to the benchmark (checked with the `__LINE__`-neutral object compare) states that instead of measuring. |
| T8 | R3 stress | Test kernel with `TEST_FILTER=test_wake_during_switch_out,test_preempt_flag_follows_migrated_task TEST_REPEAT=1000`, PD_WITNESS on; 3 boots per board = 3000 iterations of each test per board. #1262 count: `NOT-FINISHED` lines; #1284 count: `pdm:` lines with `bad` ≠ 0 (plus any PD_WITNESS report). |
| T9 | Host | 8 cores, shared. Every `make test` / `make kernel-test` / QEMU run / kernel build by this run goes through one slot limiter (`qslot`, 3 slots, logs load). Each component builds in its own worktree (its own `runtime/target`). |
| T10 | PD_WITNESS default | ON in test kernels, OFF in production, as LOCKDEP (#1365 decision). Its option names: Make `PD_WITNESS=ON\|OFF`, CMake `PD_WITNESS`, C `CONFIG_PD_WITNESS`. |
| T11 | S4 start | S4 starts once S0 and S1 have delivered round 1 (it uses their wake path, PD_WITNESS and the hook); until then the orchestrator collects the existing #1262 record for it. |
| T12 | Critic package | The critic gets: the component's bar (from this log), the diff against the benchmark, each reproduction's old and new results, and the raw output files with a manifest (file, command, tree sha, host or board). Not the builder's report or reasoning. Code comments are part of the diff, so ordering arguments reach the critic there. |
| T13 | PRs | Each component opens a PR into main after its critic passes; nothing merges before the integration bar and the integration critic pass. |

## Step 0 measurements

Production images at the benchmark (`make kernel`, default flags), 3 boots per board, 2026-12-08
11:30-11:58Z. Raw: `sched-1/step0/`.

- pi-5-1: image sha256 `faddcaed…` (`kernel status`: sha fbbd0ebf), deployed as `kernel_2712.img`
  (original kept as `kernel_2712.img.prev`).
- jetson-nano-2 UEFI-direct: image sha256 `8d7b7565…`, deployed over `SLMOS.efi` (original
  e639471193f089e7 kept as `SLMOS.efi.prev`); NDIV 135 (1728 MHz) on all six CPUs. Its stamp reads
  `b81b2b9c-dirty`: the build was configured before the race_inject commit and stamped after it
  (RACE_INJECT off, `race_inject.c` not built, nothing includes the header), so its code is the
  benchmark's.

| Board | `bench context` (ns, 6 run means) | `bench ipc same` (ns, 6 run means) | `bench ipc cross` per run: p50 / p99 | idle-wakes at rest |
|---|---|---|---|---|
| pi-5-1 | **237.2** (238, 239, 236, 237, 236, 237; sd 1.2) | **860.8** (861, 862, 861, 860, 861, 860; sd 0.8) | 10.00 / 10.00 ms, 10.00 / 10.00 ms, 10.00 / 20.00 ms, 10.00 / 20.00 ms, 10.00 / 20.00 ms, 10.00 / 20.00 ms; min 1.6-1.7 µs (boots 2-3) | 100 wakes/s per CPU = tick rate, every CPU, every boot |
| jetson-nano-2 | **159.8** (161, 159, 161, 161, 158, 159; sd 1.3) | **624.0** (623, 621, 623, 633, 623, 621; sd 4.5) | 1.66 µs / 10.0 ms, 10.0 ms / 10.0 ms, 1.15 µs / 10.0 ms, 1.15 µs / 10.0 ms, 1.54 µs / 10.0 ms, 1.15 µs / 9.81 ms; min 1.0-1.1 µs | 100 wakes/s per CPU 1-5; CPU 0 101-102 (`idle` vs `ticks`) |

Cross-CPU round trips are tick-bound on both boards (#1396): every Pi 5 sample of boot 1 is one
10 ms tick, later boots split between one and two ticks; on Jetson the p50 is microseconds when the
receiver's CPU happened to be awake and the p99 is always one tick.

Observed on Jetson, for S0: CPU 0's `schedule()` count runs at about 1 M/s with the shell idle
(`cpu`: CPU 0 28,238,827 schedule calls after about 29 s, CPUs 1-5 about 5,850), i.e. CPU 0 is not a
WFI-idle CPU on this board while the serial shell waits for input.

Batched serial input (several commands in one send) loses characters while the shell is busy;
every measurement after the first batch was a single command per send (one batched `ipc same` run on
Pi boot 1 is kept: its output is complete).

## Progress

| Component | State | Critic round | Cells passed/failed | Open fixes | Issues filed |
|---|---|---|---|---|---|
| S0 #1396 cross-CPU wake | r1 FAIL; r2 FAIL 3/6 (c, e, f PARTIAL); r3 PASS 6/6 (05148502); r4 final head c03de56a reviewed by the orchestrator: ACCEPTED (ARM64 production: comments only); #1396 and #1515 commented | 1 | 2/4 (S0.a FAIL; b, c, e PARTIAL) | lost wake in the fix (SGI handler sets no resched flag; idle pre-WFI check ignores the run queue); strict test bound and ping-pong case; CPU 0 idle SGIs | - |
| S1 #1287 PD_WITNESS, #1284 | DONE: final head 739bcc3a (r4 critic PASS; r5 delta reviewed by orchestrator) | 4 | 5/5 | none | #1499 |
| S2 #1216 #139 #1210 #1122 | DONE: final head c6d976e8 (r5 critic PASS; r6 reviewed by orchestrator) | 6 | 5/5 | none | #1505 (P1), #1516, #1517 |
| S3 #1241 #1147 | r2 FAIL; r3 hw at 1db0da4e: ipc +39.7 ns pi / +50.7 ns jet (was +145/+108), FM/FK pass both, FN Jetson FAIL 3/4 at 1db0da4e (test setup: W stolen onto a held CPU), test-only fixes 33eac59c + cd52eb7b (2nd: post-wake scan raced a steal, lost=2 1/20 in QEMU); Jetson FN passes at cd52eb7b; r3 FAIL 2/3 (731bf2ce; S3.c PARTIAL: ledger's context-path explanation wrong, +10-12 instr/switch unexplained); r4 hw at 1594e5d2 (orchestrator builds): FM/FK/FN PASS both boards; ledger ctx +1.67 pi / +1.42 jet, ipc +38.75 pi / +60.83 jet (Jetson +10 ns vs r3, cause not established); s3_fill timeouts by design; delivered c404a761 (docs only after 1594e5d2); **r4 PASS 3/3**; final round r5 (orchestrator review): Jetson A/B (one session, 4+4): unconditional clear (cd00dfea) ipc 675.67 vs conditional 682.83 (-7.17 ns, t -13.4), context +0.67 (inside spread) -> unconditional kept; final production head 207b0fc8 ledger vs base (4+4, boot means): Jetson ctx +1.42 (t 2.85) / ipc +53.92 (t 71.3), Pi ctx +2.42 (t 5.39) / ipc +40.75 (t 43.5); r5 final head 6a6c8a2d (production = 207b0fc8) reviewed by the orchestrator: ACCEPTED; FM with WORK_STEALING=ON in QEMU exposed a test defect (a held CPU's tick stole T, failing 5-6/10 back to 731bf2ce), fixed in the tests with pinned LOW fillers plus a forced stolen-mid-migration test; FM 5 tests 10/10 on pi-5-1 and nano-2 at 6a6c8a2d | 2 | 2/1 (c PARTIAL) | ipc same +17 % both boards; terminate of in-transit READY and linked BLOCKED tasks; dirty-tree provenance | #1500 #1523 |
| S4 #1262 | r4 FAIL 2/3 (fd55b793); r5 PASS 3/3 (7f3c0f16); r6 final head 9340dbc7 reviewed by the orchestrator: ACCEPTED (wake loop CAS before field stores; R3 wake x200 3000/3000 on pi-5-1 and nano-2, #1512 suite 300/300 each); #1262, #1512 and #1500 comments posted | 4 | 2/1 (b PARTIAL) | wake-in-flight test proves only 696/1000 exits inside the window; smr 300 on round-4 code; task_sleep_wake CAS untested; wrong reachability claim (open cases do not need a misread) | #1512 |
| S5 L6 unsafe rows | r4 FAIL 10/11 (37862693); r5 FAIL 9/11 (1972a13d; S5.table and S5.z PARTIAL, docs/manifest only; H1 x1000 both boards and H1b masked branch live on Jetson HW_TICK=OFF all pass); r6 PASS 11/11 (00a0c85f, docs/comments only); r7 final head 53950cd5 (docs only) reviewed by the orchestrator: ACCEPTED | 4 | 10/1 (S5.1439 PARTIAL) | EL0 syscall DAIF rule holds only where every task unmasks; entry_masked tasks on non-preempt secondaries keep 0x080 and the syscall 0x3C0; texts and equality asserts claim every build | #1497, #1498, #1507 |
| S6 test flakes | r5 PASS 4/4 (8ac62f7c); r6 final head 75080321 reviewed by the orchestrator: ACCEPTED (tests and docs only) | 5 | 4/4 | none blocking | #1513 |
| Integration | PR #1545: 10 of 10 boots on both boards, merged 2026-12-15 as fb9adae1; fix-proof matrix complete (S1 M4c proven after the merge); same-CPU IPC cost (+10.2 % Jetson, +6.9 % Pi 5) accepted by the owner; final critic PASS | 2 | 6/1 (c, gates: PARTIAL until the final results were in; the orchestrator confirmed them, the critic did not re-read them) | none | #1546 |

## Pause (2026-12-08 ~18:55Z)

Paused at the user's request at a clean point: no labctl call in flight, both boards released, builders told to finish their current step, push, write STATE.md in their round dir and stop. In flight at the pause: S5 critic round 2 (read-only). Waiting to resume: S0, S1, S2 round 1 (not delivered); S3 and S6 round 2 (building); S4 not started (waits on S0 and S1).

Boards at the pause:
- pi-5-1: off; power-on boots S5 r2 production (657bfcf3); `kernel_2712.img.prev` is the original.
- jetson-nano-2: on at `slmos>` on the benchmark fbbd0ebf production image, which power-on boots; `SLMOS.efi.prev` is S5 r2 production; original `SLMOS.efi` (e6394711) on the host in the main checkout's build/kernel; BootOrder unchanged.

## Critic rounds

### S4 round 1 (head 9059f1eb, fix pointer S2 f189f2bd), Fable critic: FAIL, 1 of 3 cells pass

| Cell | Verdict | Fix required |
|---|---|---|
| S4.a cause | PARTIAL | The task_current() misread is real (tcm 199/200 forced) but not tied to the #1262 signature: the two signature iterations in the old unforced runs recorded no misread, forced R3 fails differently (runner asleep 60 s, task_exit panic), and the witness misses moves between cpu_id() and the filter load. Witness every misread; show signature and misread together or force the signature; write the causal chain. |
| S4.b method rule | PARTIAL | "New" runs were on an experiment tree with the older fix body; rerun on S4 merged with S2 >= 4887b616 (tcm x1000, forced R3 >= 1200, witness R3 >= 2500) and 3000 R3 wake on jetson-nano-2. |
| S4.c make test | PASS | none (no ledger row: production objects identical) |

Other defects 1-10: hooked runs mislabeled natural; witness placement; racy witness ring; wrong CPU-0-only comment; duplicate task_current hook with S2; forced tests fail without S2's fix; default-suite tcm test vacuous; docs overstate; dirty-tree evidence in manifest; evidence/hw absent. The orchestrator's #1262 comment was corrected from "cause found" to "candidate".

### S4 round 2 (head 3c33d1d3 = S4 merged with S2 4887b616; old control bda6381b), Fable critic: FAIL, 1 of 3 cells pass

| Cell | Verdict | Fix required |
|---|---|---|
| S4.a cause | PARTIAL | Every task_current() misread is now witnessed. The forced failure (boot03 ITER 14) is a three-CPU wedge, not the one-CPU #1262 form; the only exact-form event (hooked boot08 ITER 58) followed a misread in ITER 57, linked by an untraced step (exited mover left on the sleep queue, slot reused by task_create()). Trace it with a deterministic old-control test or a slot-still-on-sleep-queue record; reword the docs and test comment. |
| S4.b method rule | PARTIAL | Critic's counts match: old tcm 194/200, forced 8 FAIL + 3 hangs of 184, hooked 1 FAIL + 1 hang of 2517, plain 1 hang of 1593; new 0/1000, 0/1200, 0/6300, 0/1200. Method rule met for the #1505 misread, not for #1262: plain needs >= 7965, the signature-only hooked count >= 12600 unless S4.a closes, plus 3000 R3 on jetson-nano-2. |
| S4.c make test | PASS | none for S4; S2's ledger row still TBD |

Other defects 1-9: "old" control is not benchmark code (cite r1 benchmark-plus-hooks runs); task_create() reuses a slot still linked on the sleep queue, unfiled; stale "#1262 natural" label; #1262 not updated; forcing target in no gate; unmasked filter read undocumented; unexplained hangs counted without saying so; ledger text without a number; hw-request.md missing from the package (packager fixed).

### Resume (2026-12-12/13)

Session restarted for a new labctl version; builders respawned from STATE.md files (S1, S2 finishing round 1; S5 round 3; S6 round 3). After the restart every labctl call fails ("Error executing tool"), so hardware work (S0 and S3 runs, S5 interleaved ledger) waits on labctl. The cause was the shared labctl database migrated past the installed schema (SchemaTooNewError); fixed by the user on 2026-12-13, and the hardware session ran that day.

### Hardware session (2026-12-13, pi-5-1 and jetson-nano-2)

All images were built through the build queue with a clean tree, sha256 recorded in the provenance list and checked on the board with `kernel status`. Jetson images went in as one-shot UEFI session entries (`jetson-uefi-deploy.sh` session form, BootNext; production `SLMOS.efi` untouched); Pi images through `boot_test` deploys.

- **S0 (b7a867bd), cross-CPU wake.** Production on both boards: `bench ipc cross` round trip fell from the benchmark's tick-bound 10 ms p99 to about 2.85 us mean on pi-5-1 (p99 2889 ns) and about 2.06 us on jetson-nano-2 (p99 <= 2144 ns, max <= 2816 ns), with wake SGIs taken. `bench context` unchanged (pi 238, Jetson 160-162 ns); `ipc same` 867 / 612 ns. Test image 5/5 on all three S0 tests on both boards; Jetson `xwake` cpu0->5 0 of 2000 wakes over 1 ms. **One residual on pi-5-1:** in production boot 2, one round trip of 1000 took 10.003 ms and CPU 2 counted one SGI fewer than every other run: one wake not delivered (or not sent) and recovered by the next tick, 1 in about 12,000 cross wakes. Not seen on the Jetson. Raw: S0 r1 evidence/hw-orch.
- **S1 (a91613a5), PD_WITNESS.** Natural rate `test_preempt_flag_follows_migrated_task` x1000, 3 boots per board: 3000/3000 pass on each board, 0 witness violations. Forced (RACE_INJECT, x30): all pass on both boards.
- **S2 (4887b616), stealing.** `bench stealing --sustain 2500 --assert-shares` x5 per boot, 2 boots per board: all ASSERT-SHARES pass, every task completed, PushFull 0.
- **S3 r2 (7d6d37bb).** Migration test kernel (4 tests x10) and kill test kernel (15 tests x10) all pass on both boards; s3-1241 counters 0; LOCKDEP 0. **`bench ipc same` regressed +17 % on both boards:** jetson-nano-2 729 ns against 621.3 ns on a base control boot interleaved in the same session (+107.5 ns), pi-5-1 +144 ns (+16.8 %). `bench context` unchanged. Cause not diagnosed (the round-2 wait_lock change on the exit/kill path or a block/wake path change); given to the S3 round-2 critic and carried into S3 round 3. `ipc cross` is tick-bound on S3 (it has no S0 fix).
- **S4 r3 (5c7ec97a), R3 wake on Jetson.** `test_wake_during_switch_out` x200 on 15 boots: 3000/3000 pass, 0 NOT-FINISHED, 0 `[S4-slot]` records, no panic, LOCKDEP 0.
- **S5 r3 (7f5768bf).** H4: `ai_hailo` worker appears when the policy is switched in, goes away on switch back, no hang. Ledger below.

- **S2 r2 (78cd61cd), later in the session.** Natural rate, no RACE_INJECT, x500 per image per board:

  | Test | Board | old 0ef03ed9 | new 78cd61cd |
  |---|---|---|---|
  | `test_task_current_migration` | pi-5-1 | 34/500 fail ("task_current() returned another task") | 0/500 |
  | `test_task_current_migration` | jetson-nano-2 | 16/500 fail | 0/500 |
  | `test_pi_mutex_waiter_steal` | both | 500/500 pass | 500/500 pass |

  `bench stealing --sustain 2500 --assert-shares` passed on every run of both images on both boards. Each board ran 5 runs on a base boot and 5 on an S2 boot; Jetson base boot 3 had 2 more runs, to check a share difference that turned out to be between boots. PushFull was 0 on every CPU. Ledger rows below. Pi boot logs were saved in full. Jetson output was saved as the verbatim result lines: labctl's serial capture has no file output, and Jetson images can't go through `boot_test`, whose power cycle loses BootNext. The F11 menu's Down key landed late once. That base boot came up on the production entry, whose `SLMOS.efi` has the same sha256 as the base image (87678fa5d793e5c0).

- **S1 r2 (61e42bff, head later 9b0d9417), PD_WITNESS.** Forced steal tests x30 (7 tests): 30/30 each on both boards, 0 witness violations on every CPU, CPU 0 resume checks 119132 (Jetson) and 110131 (Pi 5). Natural rate on jetson-nano-2: 2 boots x3500, 7000/7000 pass, 0 violations (10000 with round 1). Trampoline mutation M4 on pi-5-1: caught (owner violations 778 at cc642f6c; 842 at 9b0d9417+M4, all at store site 5); the totals drift by a few counts between report lines because the mutated kernel keeps adding violations while the report prints.
- **S5 r4 (1acb5718).** Nine tests x1000 on both boards: 9000/9000 per board, every DAIF line 0x0, 0 RTLOCK, 0 LOCKDEP. Production on pi-5-1, no model: five `bench sched-policy --workload mixed` runs all 24/24; `--policy ai_hailo` runs log 24 decisions and 24 fallbacks, but after a run under `sched policy ai_hailo` `slm.ai_sched_stats()` read 0 and 0 (asked of S5).

For full Jetson test logs the image was written to the default `EFI/SLMOS/SLMOS.efi` from SD Linux and labctl `boot_test` (no image) saved the serial log; `serial_capture` cannot write a file. The default was restored to production fbbd0ebf afterwards (`--check` matches the pre-session record).

Board time: Jetson session boots failed to reach the session entry 3 times (F11 or Down lost on the console); a power cycle and retry fixed each.

### S2 round 2 (head 0553519a, code 78cd61cd), Fable critic: FAIL, 4 of 5 cells pass

S2.a to S2.d pass. The round-1 findings are met: x86-64 forced runs at head 0/1050 with the window reached every iteration; on_cpu and generation mutants fail; x86 natural 0/4400; ARM64 RI old 5/1750 against head 0/1750. On hardware, old code misreads `task_current()` on both boards; the head never fails.

S2.e is PARTIAL on the ledger row. The Pi 5 `bench ipc same` +19 ns had been put down to the #1210 deque duplicate scan, but `bench ipc` creates pinned tasks and the push runs only for unpinned tasks, so the benchmark never runs the scan; the cause is unidentified. Round 3: isolating Pi builds (task_current() mask only, deque change only), an unpinned-wake measurement of the scan, corrected ledger wording, an issue for the `test_stress_mixed_priorities` failure, and raw stealing captures.

S2 round 3 isolation ledger (orchestrator, pi-5-1, production images, 2026-12-13 20:00-20:31Z): 12 boots interleaved base fbbd0ebf, s2r2 78cd61cd, isoA 4388f04f (78cd61cd with only the `task_current()` masking reverted), isoB c790ba1c (78cd61cd with only `steal_deque.c/.h` reverted), 3 boots each, `bench context` x3 and `bench ipc same` x3 per boot. Per-boot means, Welch t on boot means:

| Image | context (ns) | ipc same (ns) |
|---|---|---|
| base | 237.6 | 865.3 |
| s2r2 | 231.0 (-6.6, t -10.1) | 887.3 (+22.0, t 18.8) |
| isoA (mask reverted) | 230.7 | 859.4 (-5.9 vs base, t -1.4) |
| isoB (deque reverted) | 236.0 (-1.6, t -1.5) | 888.6 (+23.2) |

The `task_current()` masking accounts for the whole Pi `ipc same` cost; the deque change accounts for the context-switch speedup. Two boots (b10 s2r2, b11 isoA) were silent 90 s timeouts with no output, and both passed when retried with the same image (#1195 pattern). Evidence: `$B/S2/r3/evidence/hw-orch-r3/`.

### S2 round 6 (head 77ee50cc): orchestrator review, accepted

The critic's page-crossing hypothesis is confirmed. In the f5167f79 TEST_FILTER x86-64 ELF, the inlined rebuild loop inside the timed compaction loop crosses page 0x17a000, while the subtracted copy stays inside one page. 844af752 changes test code only: one noinline rebuild function, page-aligned timing functions, and untimed warm-up passes. x86-64 compaction now reads 708-921 ns isolated. ARM64 reads no-move 865 ns and 63-move 1060 ns at holes=1. 77ee50cc changes docs only.

Checked by the orchestrator:
- `make test` at 844af752: 3421, 3426 and 1917 PASS, 0 FAIL;
- check-braces: 0 violations;
- diff.patch equals the git diff.

Final head c6d976e8 (docs only on 77ee50cc): the owner-decided follow-up issues are filed as #1516 (deque cost, accepted) and #1517 (narrow the `task_current()` masking), and the Pending cell and `docs/scheduler.md` record both decisions. Not for merge: `sched/S2-r3-isoA`, `sched/S2-r3-isoB`, `sched/S2-r3-dqbench-base`.

### Owner decisions (2026-12-13): S2 deque push cost accepted; masking to be narrowed

John accepted the #1210 deque push scan and compaction cost, with a follow-up issue: count scan lengths and compaction moves on real wakes, and add an O(1) per-task slot index if long scans turn up. S2 files the issue in its final round. Pi `bench ipc same` is 865 ns on base and 887 ns at 78cd61cd, +22 ns (+2.5 %), from two masked calls per round trip. For that `task_current()` masking cost, John chose to narrow it in a follow-up issue, also filed by S2: `task_current()` stays masked by default, and callers that already run with IRQs masked use an asserting helper. `bench ipc same` is measured again after the change.

### S2 round 5 (head f5167f79), Fable critic: PASS, 5 of 5 cells pass

The moving-compaction layout is measured: 63 entries move at holes=1, and the asserts tell the two layouts apart. On QEMU the two layouts overlap, so "about twice" is gone. The row, the Pending cell and the docs say the hardware cost is unmeasured, the upper cost is unknown, and the scan and the compaction run with IRQs masked. The critic reran `writeraw.py` and got 0 differences against all 18 raw files.

The other defects left are docs only:
- the x86-64 compaction figures come from the filtered kernels at one commit, and the head's own full suite reads 6-9 times lower; the critic suspects a QEMU page-crossing artefact, not verified;
- the scan table predates the newest runs;
- the upper ends of the single-run ranges are first iterations.

S2 is doing a final docs round, and the orchestrator will review it.

### S2 round 4 (head 8ec2da9f), Fable critic: FAIL, 4 of 5 cells pass

S2.a to S2.d pass. The critic recomputed the Pi ledger from the 18 raw serial files: 108 means, 0 mismatches, and every figure in the row reproduces. With that, the build-directory question is answered by measurement, and the masking cost is accepted as measured and stated.

S2.e is PARTIAL on the compaction push. The test places the holes at the oldest indices, so compaction moves no entry, and the "790-1060 ns, about twice" figure is the cheapest layout. A hole at the newest position moves all 63 entries, and that case is unmeasured.

One of the defects is the orchestrator's: the step that reformatted the raw serial files was not kept. `writeraw.py`, which reproduces all 18 files byte for byte, and the timestamped extractor output have now been added to `hw-orch-r3/`.

### S2 round 3 (head 57f7eeb1), Fable critic: FAIL, 4 of 5 cells pass

S2.a to S2.d pass, including the tc assertion and its mutant (fails at iteration 10). S2.e is PARTIAL. The critic recomputed the isolation figures from raw serial and they hold: about 11 ns per masked `task_current()` call, two calls per round trip. What's missing is the deque push cost: it is absent from the ledger row and from the row's Pending cell, the compaction-path push (full index range with NULL slots) is unmeasured, and the ARM64 spread (430-853 ns at 64 entries) is not given. Three defects are the orchestrator's:
- the cmds files were transcriptions; the unedited serial_send texts were recovered from the session transcript as `bNN-*-serial-raw.txt`;
- base was built in a different directory from the other three images;
- isoA and isoB were orchestrator rebuilds, not the builder's binaries.

On the directory question, fbbd0ebf was rebuilt in the same tree (baseO, eba6d5d8) and booted alternating with s2r2, 3 boots each (boots 13-18):
- baseO against the original base: context -0.3 ns, ipc same +0.6 ns, so the build directory has no measurable effect;
- s2r2 against baseO: context -7.2 ns (t -10.7), ipc same +21.2 ns (t 15.0).

Round 4 has gone to S2.

### S1 round 5 (head 739bcc3a): orchestrator review, final

The round-4 fixes are a 29-line delta: `docs/testing.md`, `pd_witness.h`, `pd_witness.c` (built only with `PD_WITNESS`), and `test_scheduler.c` inside the `RACE_INJECT` block. No production object changes, so the orchestrator reviewed it instead of running another critic round.
- Without work stealing, the steal-mode tests now IGNORE after the read and witness checks, which also run first when stealing is on.
- A violation with `cpu >= MAX_CPUS` is counted in `bad_cpu` and fails the gate.
- The manifest's production-object argument and the H5 attribution are corrected. H5 is the M4 mutation caught by the read check: unmutated runs are 0/4000 on pi-5-1 (including H6, 1000/1000 at 67552e48) and 0/7000 on the Jetson, against M4 1/60.
- Runs at 739bcc3a from a clean tree: ARM64 and x86-64 `make test` pass, the witness gate passes, T6 shows IGNORE 3/3 for each steal test, T7 (with stealing) passes 3/3 with steals nonzero, `check-braces` 0, the QEMU_VIRT and RASPI5 wide cells link.

Not for merge: `sched/S1-mut-tramp`, `sched/S1-mut-tramp-2`, `sched/S1-mut-tramp-3`.

### S1 round 4 (head 67552e48), Fable critic: PASS, 5 of 5 cells pass

Building the CI wide cells with `RACE_INJECT=ON` (round-3 item 4) found two bugs in debug-only code, both fixed:
- a kernel with `RACE_INJECT` on and work stealing off did not link, because `pd_ri_steal_oncpu` was defined inside the work-stealing block (824d98cc);
- the steal tests' asserts were guarded by `#if defined(CONFIG_WORK_STEALING)`, which is always true because `config.h` defines the macro as 0 when stealing is off (a6a7c52b).

All four wide cells now link. H5 on pi-5-1 (c280e9d8 + M4) shows every report agreeing with itself while violations keep arriving: 21 reports, site total = owner, per-CPU sums = totals, FAIL = unexpected. The round-3 object compare carries: every changed line is inside `RACE_INJECT` or `PD_WITNESS` blocks. Remaining:
- with stealing off, the steal tests pass with 0 steals; they should report IGNORE;
- a manifest paragraph and the H5 attribution need correcting. The H5 test failure (1/20) is M4 or a kernel defect, not the #1284 race, because the read is masked at this head.

### S1 round 3 (head 59237b39), Fable critic: PASS, 5 of 5 cells pass

A confirming pass on the round-2 fixes. M1 and M2 now reach end-of-run totals on the current tree, and their site, per-CPU and FAIL counts agree. Object compare at 59237b39 against fbbd0ebf: only the 5 build-stamp objects differ, and the `slmos.elf` disassembly is identical on both platforms. The release/acquire ordering of the site and seeded counters was checked. Remaining before merge:
- `-DRACE_INJECT=ON` in `TIDY_WIDE_CMAKE_ARGS` makes the CI wide cells build a production kernel with `race_inject.c`, and no build of it is shown;
- the one-snapshot report is not yet shown under a live violation stream (M4b);
- a site-counter bound gap for `cpu >= MAX_CPUS`, the unguarded shared snapshot, and doc and comment wording.

### S1 round 2 (head 9b0d9417), Fable critic: PASS, 5 of 5 cells pass

The critic recounted every forced and natural figure from the raw logs. Old read shape: bad reads in every forced iteration on QEMU, Jetson and Pi 5, all `bad_moved`. Masked shape: 0 bad reads under the same forcing, and 0 witness violations on every CPU, CPU 0 included. The trampoline mutation is caught on Pi 5 at store site 5. It accepted the 61e42bff hardware runs for 9b0d9417 because the delta is a violation-branch counter and one report line. Pre-merge fixes for a round 3:
- one counter snapshot per witness report (the H3b totals drift: 838, 842, 847, 850);
- M2 rerun on the current tree with end-of-run totals (it panics there with the round-2 filter);
- `RACE_INJECT` added to the wide brace check;
- doc and manifest labels that call 61e42bff the head, or the object compare final;
- STATE.md and the report text in the round dir.

### S6 round 4 (head 2a4b5089), Fable critic: FAIL, 3 of 4 cells pass

S6.a to S6.c pass, and all round-3 findings are fixed. The critic's counts from the raw logs match the manifest: 35,000 forced iterations with 0 failures; with the fence disabled, every fenced test fails 20 of 20 runs; on #1513, forced runs failed 100 of 100 on the old trees and 1000 of 1000 pass on the head. It accepted the attribution of the single 50-boot fault (run018, in `luaT_init`) to #1278.

S6.d is PARTIAL:
- the unforced WORK_STEALING x200 sets were dropped;
- the full suite ran 50 boots, below the 150 needed (5 times the benchmark's failure interval).

Defects outside the cells:
- `test_multiple_cores_isolated` can reclaim a task that a thief holds mid-steal (#1213 class);
- no mutation shows that test's new assertion can fail.

Round 5 has gone to S6.

### S4 round 4 (head fd55b793), Fable critic: FAIL, 2 of 3 cells pass

The critic accepted:
- the old controls (head minus one fix) as failing-befores;
- destroy-sleeper: old 50/50 fail, new 0/1000;
- the orchestrator's Jetson R3 wake run: 3000/3000, with slot records now checked, from 15 complete captures;
- the ledger, recomputed: pi-5-1 +0.33 ns, jetson-nano-2 -1.00 ns.

S4.b is PARTIAL:
- The wake-in-flight test cannot tell whether the task exited inside the held window when the delayed waker is the tick on the task's own CPU, so only 696 of 1000 iterations are proven.
- smr ran 300 on the round-4 code.
- The `task_sleep_wake()` CAS has no failing-before.
- The code comment, the docs and the #1512 draft call two open cases unreachable after #1505. They are not: an expired sleeper on a waker's private list can be terminated, or destroyed and its slot reused, before the loop reaches it.

### S5 round 4 (head 37862693), Fable critic: FAIL, 10 of 11 cells pass

The orchestrator ran H1 at 37862693, the nine tests x1000 on pi-5-1 and jetson-nano-2: all pass, with 1000 of 1000 DAIF lines equal at 0x0 on both boards. The critic accepts the bench-context ledger by object compare: only two `and` immediates in `el0_sync_handler` changed.

S5.1439 is PARTIAL. The DAIF rule "a syscall runs with the kernel task's DAIF on every ARM64 build" fails on RASPI5 and JETSON builds without SECONDARY_PREEMPT or PI5_FIQ_TIMER (the JETSON_HW_TICK=OFF stock-BL31 build). There, tasks started on secondaries keep DAIF 0x080, and the syscall's `task_runs_masked` branch keeps 0x3C0. The equality asserts would fail on such a test kernel.

Also non-blocking:
- a test comment claims an acquire/release pairing that does not exist;
- the orchestrator did not keep the raw serial of the H2 hardware run.

### S6 round 5 (head 8ac62f7c), Fable critic: PASS, 4 of 4 cells pass

`test_multiple_cores_isolated` now runs inside the CPU fence, and it checks that the task is on CPU 0's queue before the reclaim. Mutations reach the race round 4 named, a thief held between dequeue and run (race point 722):
- without the fence: 18 of 20 FAIL at the new check, with the slot untouched;
- with the fence: 20 of 20 PASS;
- on the round 4 test code: a destroyed task at a queue head, the #1213 class.

Other results:
- Unforced runs at x200: all nine sets pass. Set B forced at x1000: 9000 of 9000.
- 150-boot WORK_STEALING=ON full-suite loop, run fresh on the head: 149 of 150 clean.
  - The one failure is run105, `test_stress_mixed_priorities`. It is attributed to open #1515, and the critic accepted that: the test is identical to the benchmark's, its tasks are pinned to CPU 0, and S2's 9a25f5f3 shows the same failure without this branch.
  - The loop was not rerun or filtered.
- S6 tests: 0 failures in 150 boots, against 4 in 120 on the benchmark.

Non-blocking defects, now in a final round reviewed by the orchestrator:
- the reclaim step does not check its own result (a hardening);
- the manifest's mut-hold-r4 description is imprecise, and a TERM-killed run records exit 0;
- round-4 carry-over logs are cited outside the package.

### S6 round 3 (head 3a635d94), Fable critic: PASS, 4 of 4 cells pass

All round-2 fixes were done; QEMU only (test-only change). The no-op-fence mutation on head fails every fenced test 20/20 except migrate_stolen (12/20). Head forced x1000, 35 tests: 0 failures. Full WORK_STEALING=ON suite on head, 200 boots: 198 pass, 0 panics (benchmark: 3 S6-shape panics in 120). The 2 failures are run083 `test_ffi_task_create_returns_id`, filed by S6 as #1513 (a task-lifetime race in an unchanged test), and run096, the known net flake #1137/#1163. Mutation D: benchmark and round 2 hang to the 400 s timeout; head fails at 24.0 s with the state dump. Pre-merge defects sent back as round 4:
- `reap_unrun` destroys the slot even when its premise fails, a double destroy in the mutation logs; it needs an id/generation check;
- `test_migrate_stolen_task_no_double_queue` and `test_multiple_cores_isolated` have no premise assert;
- `uart_printf` runs under `regs_lock` (irqsave);
- #1513 needs forcing on both trees;
- mutations A and B need a run on head;
- the manifest's hook count is inflated.

### S2 round 1 (head 62070804, code 4887b616), Fable critic: FAIL, 3 of 5 cells pass

S2.b (#139), S2.c (#1210) and S2.e pass. S2.a PARTIAL: all forced evidence is ARM64 QEMU, where only CPU 0 ticks; the critic requires x86-64 RACE_INJECT runs of the mid-switch test and its mutant. S2.d PARTIAL:
- the fixed x86 natural run (1100) is only 1.8 times the 1-in-600 residual interval, so at least 3000 are needed;
- "89/118" includes 53 cascaded task_create failures;
- the ARM64 1/100 old failure is undiagnosed;
- there is no x86 RI run of the pi-waiter test.
Other defects:
- the tests' own detectors never fired in the mutant runs;
- RACE_INJECT is in no make target or CI;
- `bench ipc same` was not measured;
- the Jetson +3.78 ns has a zero-cost form that was named but not done;
- the stealing hardware record is a transcription.
Sent back for round 2.

### S4 round 3 (head 7b0b61dc, code 5c7ec97a), Fable critic: PASS, 3 of 3 cells pass

The chain from the #1505 misread to the one-CPU #1262 form is forced on old code: an exited mover left on the sleep queue, its slot reused, and the stale wake cuts tasks off the run queue, in 18 of 20 boots. The defect is #1512, fixed by the task_exit() unlink. After the fix: 0 failures in every reproduction, including jetson-nano-2 3000/3000. Ten other defects; 1, 3, 4 and 6 to fix before merge:
- (1) "0 [S4-slot]" outside the smr test means nothing (the records are not compiled in).
- (3) The #1512 unlink misses scheduler_terminate_task() + task_destroy() of a sleeper.
- (4) A wake in flight in task_wake_sleepers() escapes the unlink.
- (6) #1262 still carries the round-1 comment.
- (2) The hardware evidence is the orchestrator's summary, not raw serial; the orchestrator owns this.
Sent back for a round 4 limited to the defects.

### S3 round 2 (head 7d6d37bb), Fable critic: FAIL, 2 of 3 cells pass

S3.a (#1241) and S3.b (#1147) pass. S3.c PARTIAL: the ledger row says "expected delta 0" while the package's hardware runs show `bench ipc same` +145 ns (+16.9 %) on pi-5-1 and +107.5 ns (+17.3 %) on jetson-nano-2 (four wait_lock pairs per round trip). The row must carry the figures, and the cost must be removed or accepted. Other defects: `scheduler_terminate_task` still marks an in-transit READY task TERMINATED (steal enqueue at sched.c:2817 has no state check); its BUSY/INCONSISTENT fallback marks a still-linked BLOCKED task TERMINATED; the new-mig-x10 banner reads eb607a82-dirty against a manifest claim of a clean tree. Round 3 builder spawned 2026-12-13.

### S5 round 3 (head 0565e1fd, code 7f5768bf), Fable critic: FAIL, 10 of 11 cells pass

Only S5.1439 is PARTIAL. It meets acceptance on QEMU (1000/0 x2; D3 mutation 0/20 x2), but the DAIF argument is false. Kernel tasks start with `context.daif = 0x080` (task.c:410), so D, A and F are open in every kernel task; round 3 made the syscall mask them (saved DAIF 0x340 against 0x000), and four texts claim the opposite. Fix: make the texts true or take F from SPSR with a Jetson argument, add a test printing DAIF in a task and in the syscall, run the nine tests x1000 on both boards at the final head. Other defects: the 20 ms age-bound consequence is unstated; the H4 check used `bench smp`, which bypasses assign_cpu; no hardware run of the round-3 sched_ai.c changes beyond the lifecycle check; MANIFEST paths. The S5.z ledger row was recomputed by the critic and matches. Sent back for round 4.

### S0 round 1 (head b7a867bd), Fable critic: FAIL, 2 of 6 cells pass

S0.d (context and ipc-same unchanged) and S0.f (make test both arches) pass. S0.a FAIL: the critic found a lost wake in the fix. The resched SGI handler only counts and does not set `reschedule_pending`, and the idle loop's masked check before WFI reads `switch_in_waiting`, not the run queue, so an enqueue landing in that window waits for the next tick. That matches the one 10.003 ms round trip on pi-5-1. S0.b PARTIAL: the test sleeps 200 us before each wake, so it never enters that window, and its 10 % slow-wake budget would pass 20 tick-bound wakes of 200. S0.c PARTIAL: the Pi tick-bound trip is unexplained, the ledger row is TBD, and there are no raw production captures. S0.e PARTIAL: CPU 0's idle wake rate at rest rose 51 % (Pi) and 60-71 % (Jetson) from 50-70 resched SGIs/s with no named sender. Also: MANIFEST errors, no ping-pong wake test, incomplete Jetson capture, SGI count off by one unexplained. Round 2 builder spawned 2026-12-13.

### S1 round 1 (head a91613a5), Fable critic: FAIL, 2 of 5 cells pass

S1.b and S1.e pass. S1.a PARTIAL: `test_suite_pd_witness` is declared only under `CONFIG_LOCKDEP`, so `make test LOCKDEP=OFF` (PD_WITNESS on) should break the build (read from source, not built); needs LOCKDEP=OFF and PD_WITNESS=OFF runs. S1.c and S1.d PARTIAL: defects in the mutations and forced test (see `critic/S1-r1-part2.md`). Other defects include: a `pdmf_run` comment its own output contradicts, no W1/W2 hardware coverage on CPU 0 (the #1284 limit), and `pdw_record` printing under `rq_lock` with IRQs masked. Hardware: natural rate 3000/3000 per board, 0 witness violations. Round 2 builder spawned 2026-12-13.

### S6 round 2 (head 5eaff504), Fable critic: FAIL, 2 of 4 cells pass

| Cell | Verdict | Fix required |
|---|---|---|
| S6.a (#1233) | PARTIAL | 1. `reap_unrun()` checks nothing: assert never-ran/not-moved after the fence, no-op-fence mutation for sets B and C, rerun forced x1000. 2. Full WORK_STEALING=ON suite loop on head, >= 200 boots. 3. Fence `test_pinned_task_runs_on_isolated`; manifest list to match the scan. |
| S6.b (#1260) | PARTIAL | 4. Watchdog waits with `task_sleep_ms` (the primitive it bounds): use a yield-based wait. 5. Mutation D (delayed test-task sleep wake), old and new, 3 boots. |
| S6.c (#1184) | PASS | none |
| S6.d | PASS | none (see defect 1) |

Other defects: 1 four AI-only changed tests never executed; 2 abandoned collector can satisfy a later iteration (no run tag); 3 abandoned collector leaves `g_busy`/`g_dirty`, unattributed; 4 docs say spinners are created before the fence, code creates them after `irq_save`; 5 stale FFI test comments; 6 "steal" should be "steal or run".


### S5 round 2 (head 657bfcf3), Fable critic: FAIL, 10 of 11 cells pass

| Cell | Verdict | Fix required |
|---|---|---|
| S5.1435 | PASS | none (see D1, D2) |
| S5.1436 | PASS | none |
| S5.1438 | PASS (safe) | none |
| S5.1439 | PASS | none (see D3) |
| S5.1440 | PASS (safe, deviation stated) | none (see D4) |
| S5.1441 | PASS | none |
| S5.1448 | PASS | none (see D5, D6) |
| S5.1449 | PASS | none |
| S5.1450 | PASS (blocked on #1497) | none |
| S5.table | PASS | none (see D7) |
| S5.z | PARTIAL | ledger row still reports 61ccf4ec; replace with 657bfcf3 figures; settle the Jetson +0.94 % (t=2.18) with base and head interleaved in one session, at least 3 boots x 3 each |

Other defects: D1 record the 483 µs heap free figure and that the hole walk is unbounded; D2 measure the per-operation clock reads in `with_op` on an allocation-heavy path or gate them; D3 `el0_sync_handler` restores F as well as I; D4 `sched_diag.h` comment says PPI 30 only; D5 `ai_hailo_worker_task` never cleared; D6 worker never run on a real Hailo-8, cached decision has no age bound; D7 manifest cites round-1 hardware where head captures exist; D8 two lock checks have no output line.


(One entry per round, newest last. Verdicts verbatim in the run's scratch `critic/<S>-r<N>-part*.md`; summarised here.)

### S3 round 1 (head a890b007, 16:30Z): OVERALL FAIL, 2 of 3

Before the critic: the forced #1241 test failed 10/10 on jetson-nano-2 at 194ab2df ("T on no queue"). The builder showed it was test geometry (idle CPUs 4-5 stole T, which ran and exited; stealing off: 0 runs in 300); 7a1bc89e holds every spare CPU and passes 10/10 on nano-2 with lost=ran=mismatch=0 at cpus=6.

| Cell | Verdict | Main finding |
|---|---|---|
| S3.a (#1241) | PARTIAL | counts confirmed (forced 100/100 -> 0/1000; stress 57 per 2,000 checks -> 0); but no test reaches the snapshot retry that guards against a steal or rebalance (which take no wait_lock), the locking comment at sched.c:1655-1659 is false, the forced test tolerates ran<=50 |
| S3.b (#1147) | PARTIAL | counts confirmed (each wait kind 20/20 -> 0/1000); msg_send waiter untested; slm.task_kill still uses the buggy pattern; workloads.c and bench_kernel.c terminate possibly-blocked tasks; unlocked assigned_cpu write on a running task undermines the RUNNING-kill premise |
| S3.c | PASS | make test three variants at 7a1bc89e; ledger figures recomputed |

Other defects: false task.h comment, rebalance's unlocked stores against the new CLAUDE.md rule, migrate returns 0 when nothing moved, WARNs under an IRQ-masked lock repeated for 1 s, never-queued READY kill spins, wait_lock cache-line placement (#1263), suite not run on x86-64, no block/wake or pi_mutex cost figure, stale manifest, old runs on the stock platform with the head test file.

### S5 round 1 (head 61ccf4ec, 15:36Z): OVERALL FAIL, 5 of 11

| Cell | Verdict | Main finding |
|---|---|---|
| S5.1435 | PASS | old 20/20 FAIL on 2c9ca0c4, new 1000/0 QEMU and 1000/1000 on both boards |
| S5.1436 | PASS | host test freed_by_reader 1000 -> 0 |
| S5.1438 | PASS (safe) | all 7 REGISTRY_LOCK sites lock_irqsave at the benchmark |
| S5.1439 | PASS | RTLOCK/LOCKDEP inference::engine lines 20/20 -> 0 |
| S5.1440 | FAIL | no failing-before; H1 on pi-5-1 contradicts the FIQ premise; resched_trampoline still masks I only |
| S5.1441 | PASS | non-heap guards covered by RtLock at the benchmark, but not said in the package |
| S5.1448 | PARTIAL | worker's own sleep wake re-posts a request, so the device runs every 2 ms forever; sched_set_policy path untested; stale action across re-init |
| S5.1449 | PASS | 20/20 -> 0/1000 |
| S5.1450 | FAIL | blocked verdict was in report.md only, which the critic does not see |
| S5.table | FAIL | same cause: no verdict table in the package |
| S5.z | PARTIAL | ledger row TBD at the graded head |

Other defects: dirty QEMU build (D1), runner script not in tree (D2), tail-only hardware captures (D3, orchestrator), unnamed third Pi failure (D4, orchestrator), test back doors in production images (D5), heap IRQs-off time unmeasured (D6), retired cascades linger (D7), engine-lock rescue ordering (D8).
Orchestrator change after this round: builders put graded deliverables (tables, verdicts) in evidence/MANIFEST.md, not only in the report.

### S6 round 1 (head 3643c80b, 15:36Z): OVERALL FAIL, 2 of 4

| Cell | Verdict | Main finding |
|---|---|---|
| S6.a (#1233) | PARTIAL | "old" repro reverted benchmark logic for 3 tests; bench failure may be a CPU 0 tick, not a steal; 7 same-shape tests left unfenced (some `t->id = 0` on a task a thief may hold); no old/new assert table |
| S6.b (#1260) | PARTIAL | no run on benchmark code; 50 clean suites happen 27 % of the time at the observed 1/39 rate; watchdog covers only READY-never-run; nudge path untested |
| S6.c (#1184) | PASS | forced 20/20 -> 0/1000; mutation caught |
| S6.d | PASS | 200 consecutive passes in three configurations; make test both arches |

Other defects: manifest sha rows wrong for two logs; every banner "-dirty" (untracked build dirs); new-side mutations on b61b131b; fence spinner epoch; fence untested on x86-64.

### S3 round 3 hardware (head 1db0da4e, 2026-12-14 07:00-08:13Z), before the critic

Orchestrator builds (orchtree, tools/s3r3-builds.sh), raw captures in S3/r3/evidence/hw-orch/.

| Measure | pi-5-1 | jetson-nano-2 |
|---|---|---|
| `bench ipc same 1000`, S3 vs fbbd0ebf (4 interleaved boots, n=6 a side) | 899.5 vs 859.8 ns, +39.7 (+4.6 %) | 673.3 vs 622.7 ns, +50.7 (+8.1 %) |
| `bench context` | 240.3 vs 237.8 ns, +2.5 | 162.7 vs 160.5 ns, +2.2 |
| pi_mutex lock+unlock pair, head vs old3 | 112 vs 82 ns | 94 vs 67 ns |
| FM x10 / FK x10 | pass, all counters 0 | pass, all counters 0, cpus=6 |
| FN x4 | pass, 8 tests 4/4 | FAIL: test_migrate_blocked_hint_vs_wake 1/4 (setup_fail=1 in repeats 2-4; receiver never blocked within 1 s) |

Round 2 cost was +145.2 ns (Pi) and +107.5 ns (Jetson). The Jetson FN failure went back to S3; the critic is held until it is explained.

Cause (S3): the hint test's receiver had affinity ANY, so with WORK_STEALING=ON a held CPU stole it and it never ran; S3's QEMU FN runs had stealing off. Reproduced in QEMU with stealing on (4/4 setup_fail). Test-only fix 33eac59c pins W until it blocks; it still catches the old bug (mismatch 17/50 on old3). Jetson FN at 33eac59c: 8 tests 4/4, hint test in_window 50/50 in every repeat, mismatch 0.

S3's QEMU FN x20 with stealing on then showed lost=2 once at 33eac59c: the test scanned the queues twice and read assigned_cpu unlocked, so a steal to an already-scanned CPU hid W. Fixed in cd52eb7b with a test-only helper (sched_test_find_queued_assigned, additive in sched.c, called only by tests); QEMU FN x40 stealing on 0 failures, x20 off 0; still catches old3 (mismatch 10/50). Jetson FN at cd52eb7b: 8 tests 4/4, lost 0, mismatch 0. The 1db0da4e cost ledger stands (production diff additive only).

### S3 round 3 (head 731bf2ce): OVERALL FAIL, 2 of 3

| Cell | Verdict | Main finding |
|---|---|---|
| S3.a (#1241) | PASS | head and hardware counters all 0; old trees fail (hint 15-17/50, samecpu 49/50, affinity 50/50); store-buffering argument holds |
| S3.b (#1147) | PASS | 10 waiter kinds 0/1000 each, hardware 150 lines all 0; old3 kill-vs-pi-fast 50/50, unsettled 22/22 |
| S3.c | PARTIAL | ledger figures recounted and correct, but the row's "only change on the context path is +2 instructions" contradicts its own icount (468-470 to 480 per switch); Welch t treats runs of one boot as independent |

Other defects: production in_transit writers in steal and rebalance untested (tests set the flag through a test helper; deleting either line passes every test); lost=2 cause asserted not captured; old-tree patch and tree ids missing from the package; task_wait_quiesce has no fairness against inspector retry loops; affinity test margin widened on hardware; litmus flake attributed to load without a control; evidence headers.

### S3 round 4 (head c404a761, production 1594e5d2): OVERALL PASS, 3 of 3

S3.a, S3.b and S3.c all PASS. The critic recounted every hardware log and the ledger from the raw serial. It accepted the s3_fill timeout explanation (CPU 0's LOW filler starved by main_task) but called it a test defect. It ruled that the bar does not require the Jetson A/B/C session, though it is advised before acceptance. Other defects for the final round:
1. QEMU long runs predate the final production line (6f513042).
2. A ledger t value is unlabelled by round.
3. The conditional in_transit clear has no hardware support as a gain (Jetson ipc +60.83 vs +50.67 in r3).
4. s3_fill_stop_all waits 3 s for a known timeout.
5. Evidence hygiene.
6. The sched.c in_transit comment names a hand-off that does not exist.

The final round r5 is reviewed by the orchestrator, with no critic.

### S3 round 5 (final head 6a6c8a2d, production 207b0fc8): ACCEPTED by the orchestrator

Production code is unchanged from 207b0fc8 (`git diff 207b0fc8 6a6c8a2d -- kernel ':!kernel/tests'` is empty), so the final ledger measured at 207b0fc8 applies.
- Jetson A/B: the unconditional in_transit clear (cd00dfea) beat the conditional one (1594e5d2) on `bench ipc same` by 7.17 ns (t -13.4), with `bench context` +0.67 ns inside the boot spread. The unconditional clear was kept.
- Final ledger (4+4 alternating boots, boot means, Welch t): Jetson context +1.42 ns (t 2.85), ipc same +53.92 ns (t 71.3); Pi context +2.42 ns (t 5.39), ipc same +40.75 ns (t 43.5). The ledger row in docs/perf/context-switch.md carries these figures, with no TBDs.
- Round-4 defects 1-6 addressed: the CPU 0 filler is terminated directly, t values are labelled by round, the clear form has hardware support from the A/B, the comment is corrected, the evidence is tidied, and the QEMU long runs were repeated at the final production head (FK x50 and FN x20, stealing on and off, all pass).
- A new finding: FM had never run in QEMU with WORK_STEALING=ON. `test_migrate_follows_unlocked_mover` failed 5 of 10 there, and also at 1594e5d2 (6/10) and 731bf2ce (5/10). schedule() looks for a task to steal before it requeues the running task, so a timer tick on a held CPU with an empty queue stole T inside mover A's delay. A then correctly returned 1 (not moved). A steal-count diagnostic showed CPU 2 +1, CPU 3 +0 in every failing iteration. This is a test defect, not a production one.
- The fix is test only: pinned LOW fillers keep the held CPUs' queues non-empty in the follow test and in third_cpu (which the same steal could reach). The follow test now asserts in_delay == 100 and followed == in_delay. A new forced test, `test_migrate_stolen_mid_migration`, holds a real thief across A's migrate and checks rc_not_moved == in_window, with no mismatch, double queue, lost task or run.
- Mutant checks: with sched_migrate_task's re-check removed, the follow test fails 10/10 with stealing on and off (followed=0), so the fillers do not hide it. With the April remove-result-ignored bug restored, the stolen test fails 3/3 (double_queued=50).
- At 8e273dc1: make test passes on arm64, x86_64 and ws, and check-braces reports 0 violations.
- Orchestrator hardware at 6a6c8a2d (images built from a clean tree): FM, 5 tests x10, PASS on pi-5-1 (follow in_delay=100 followed=100 in all 10 repeats; stolen in_window=50 rc_not_moved=50, all bad counters 0) and PASS on jetson-nano-2. The Jetson per-repeat counter lines were not kept, because the capture kept only the summary tail. Evidence: S3 scratch r5/evidence/hw-orch-final.

### S6 round 6 (final head 75080321): ACCEPTED by the orchestrator

Changes since 8ac62f7c touch only kernel/tests/test_scheduler.c and docs/testing.md, so no production code changed (`git diff 8ac62f7c 75080321 -- kernel ':!kernel/tests'` is empty). diff.patch matches fbbd0ebf..75080321.
- test_multiple_cores_isolated now also requires, inside the fence, that scheduler_remove_task() took the task off CPU 0's queue: ready_count one lower and the task gone (the new `removed` assert). Otherwise the test prints [reap_unrun], leaves the slot alone and fails.
- Hold-nofence mutation (b44ef4f5) x20: 17/20 FAIL, all at the on_rq0 assert (:2183 in the mutant tree). Each failure has one [reap_unrun] line (on_rq0=0, ready 1->1), with no panic or page fault. The 3 passes had no steal.
- Fenced head x20: 20/20 PASS, with no [reap_unrun], panic or page fault. make test ARM64 and x86 pass, and check-braces reports 0 violations.
- MANIFEST corrected: the mut-hold-r4 row now records the iteration-5 PAGE FAULT and the iteration-6 panic as a kill, not a pass. The round-4 carry-over logs are copied with SHA1SUMS, and `sha1sum -c` passes.
- s6qemu.sh records QEMU_EXIT=TERM/KILL/INT for a run stopped by a signal. This was checked against stub logs only, not a live kill.
- Known limit: no run places a steal between the walk and the remove, so the `removed` check is a guard that no run has exercised on its own.

### S4 round 5 (head 7f3c0f16): OVERALL PASS, 3 of 3

S4.a, S4.b and S4.c all PASS. The critic recounted from the raw files:
- **Wake in flight:** the old control fails at its counted iteration in 10 of 10 boots. The head has 0 failures in 1367 counted iterations (3200 run).
- **task_sleep_wake:** old 50/50 fail; head 1000/1000.
- **Chain:** 1000 runs on round-4+ code.
- **Objects:** the round-5 non-test change is RACE_INJECT-only, and production objects match 6bb76867 apart from the five build-stamp objects. Round 4's hardware and ledger therefore stand.

Defects for the final round:
1. The open-case text omits two consequences of a reused task: the private wake list is dropped, or a task blocked on another wait is queued READY. This text appears in the posted #1500 comment.
2. task_sleep.c stores sleep_next and wake_time_ns before the CAS that takes ownership. This is a production ordering defect, to be fixed by doing the CAS first.
3. Stale figures in the #1262 and #1512 drafts.
4. The #1262 and #1512 comments are still unposted. The orchestrator posts them after the final round.
5. The chain configuration that drives the rewritten loop (oc3fix) has not been run on round-4/5 code.
6. The wake test can pass vacuously when no iteration is proven.
7. A stale comment, and the scope of the manifest's objcmp claim.

### S5 round 5 (head 1972a13d): OVERALL FAIL, 9 of 11

Every code cell passes, including S5.1439.
- **The fix:** the syscall DAIF value is (entry & ~m) | (spsr & m), with m = 0x340 for a task that runs masked and 0x3C0 otherwise.
- **Hardware**, run by the orchestrator from clean images at 1972a13d:
  - H1, nine tests x1000 on pi-5-1 and jetson-nano-2: all 1000/1000, with 1000 daif lines each, all 0x0.
  - H1b, on a Jetson JETSON_HW_TICK=OFF build: both DAIF tests 100/100, all at 0x80 (masked=1). This is the first live run of the masked branch, and SYS_INFER completes while ENGINE_LOCK is held.
- **Mutations:** both DAIF mutations fail 20/20.

S5.table and S5.z are PARTIAL, for documentation only:
- the nine-row table in the round-5 manifest is missing;
- "Hardware: none yet" is stale;
- the ledger row's #1439 clause and its objcmp statement are out of date for 1972a13d;
- the comment does not name task_irqs_on() as the reason a masked syscall still yields.

Round 6 is docs-only, with a short critic round.

### S4 round 6 (final head 9340dbc7): ACCEPTED by the orchestrator

The only production change is task_wake_sleepers(). It now does the BLOCKED -> READY CAS first, writes sleep_next and wake_time_ns only after the CAS succeeds, then calls scheduler_add_task(). The comment carries the ownership argument: schedule() re-queues only a RUNNING current. diff.patch matches fbbd0ebf..9340dbc7.
- objcmp of 7f3c0f16 against 9340dbc7 covers make kernel, kernel-test and kernel-test SWO_DIAG=ON, on RASPI5 and JETSON. Only task_sleep.c.obj and the five build-stamp objects differ.
- QEMU at 9340dbc7:
  - wake: 16 boots, 0 failures in 1177 counted iterations (3200 run);
  - tsw 1000/1000;
  - smr 1000/1000;
  - make test passes on ARM64 and x86-64, and check-braces reports 0 violations.
- The open slot-reuse case now names all three outcomes in the code, docs/scheduler.md and the issue texts.
- The wake test fails when 20 runs count none, and is ignored on one CPU.
- The oc6fix control (#1505 reverted): 1197 of 1200 pass, with 0 slots reused while linked. 3 phase-1 failures carry the new dump: M BLOCKED with WAKEUP_PENDING after task_exit(), on no queue, not reaped. The cause is not established. It is seen only with the #1505 misread present (0 in 2000 iterations with #1505 fixed) and is recorded as open with #1505.
- Orchestrator hardware at 9340dbc7, images built from a clean tree:
  - R3 wake x200, 15 boots per board: 3000/3000 on pi-5-1 and 3000/3000 on jetson-nano-2, with 0 NOT-FINISHED, 0 [S4-slot] records and 0 panics.
  - The three #1512 default-suite tests x100, 3 boots per board: 300/300 each.
  - The MCP client hit its 1800 s idle limit during the Jetson boot_test, but labctl finished boots 14 and 15 server-side and wrote them to the output directory.
- Posted: #1262 (issuecomment-7719419797), #1512 (issuecomment-7719420242) and a #1500 follow-up naming all three slot-reuse outcomes (issuecomment-7719420630).
- Merge note for S3: the merge must take the round-6 loop (CAS, then the stores, then scheduler_add_task()) and rerun the S3 R3 and terminate tests on top of it.

### S5 rounds 6 and 7 (final head 53950cd5): ACCEPTED by the orchestrator

Round 6 (00a0c85f, comments and docs only) passed 11 of 11. The critic confirmed the code is unchanged since 1972a13d: comment-stripped sources and exceptions.c.obj are identical. So the round-5 evidence and the orchestrator's H1/H1b hardware stand for the head.

Round 7 (53950cd5) is docs and evidence only: one syscalls.md rewrap, manifest path fixes, mut-status.txt renamed to objcmp-status.txt, and a supersede note in r5/MANIFEST.md. `git diff 00a0c85f 53950cd5 -- kernel runtime` is empty, and check-braces returns rc=0. One leftover nit, not worth another round: the rewrap moved the overlong line in syscalls.md to the next line, which is now 102 characters.

### S0 round 2 (head 30bfe0e1): Fable critic FAIL, 3 of 6 cells pass

Round 2 fixes the round-1 lost wake (the SGI handler records the wake and the idle loop's masked pre-WFI check reads it) and adds a forced pre-WFI test (RACE_INJECT 100). The full ARM64 `make test` then hung or panicked: 12 tests in `test_scheduler.c` freed a queued task's slot by hand (`->id = 0`), and with the SGI an idle CPU could start that task first, so a running task's slot was reused (CPU 3 "SP is outside current task's stack"). The fix moves them to `sched_test_release()`; `kernel/sched/ai/ai_test_helpers.c` had 10 more such frees in AI_SCHED=ON test kernels, fixed the same way. A loaded `make test` then found a production race of the same kind: `slm_task_create()` and Lua's `l_task_create` read the id after `scheduler_add_task()`, so a short task could exit and be reaped first (forced: old 400/400 returned 0, new 0/400; fix 8ce6e3e0). An audit lists all 219 add sites. The real-time QEMU wake grade (not icount, not hardware) moved from 0 slow wakes to a 75 % budget, set from per-run figures: reverted wake 88 % or more slow in every run, fixed tree at most 46.5 % under heavy host load.

Hardware on images the orchestrator built at 30bfe0e1 (2026-12-15): `bench ipc cross` 2842-2849 ns mean on pi-5-1 and 1888-1908 ns on jetson-nano-2, max 4186 ns over all 12 runs (no tick-bound trip; wake SGIs sent = taken in every run); `bench context` 238-239 / 159-164 ns and `ipc same` 859-860 / 619-622 ns (Step 0: 238 / 159.8, 860.8 / 624.0). Test images: the six wake/GIC tests 5/5 on both boards plus both `ktest` reruns 5/5, every strict grade 0 slow. Left for the critic: every forced pre-WFI attempt on hardware reports `unsettled=199` with each wake at about 1.0 ms. Raw: S0 r2 evidence/hw-orch.

Critic verdict: S0.a (mechanism), S0.b (reproduction) and S0.d (no regression) PASS. The critic checked the wake-record argument case by case and counted the must-fail and must-pass runs from raw lines. S0.c, S0.e and S0.f PARTIAL: the ledger cells still read TBD, there is no before/after table from the Step 0 raw files (the orchestrator's Jetson command logs were abridged; raw versions extracted from the session transcript were added afterwards), and the #1515 flake is called unrelated without a rate comparison. Other defects:
- x86-64 still loses about 5-9 % of ping-pong wakes to the tick (the x86 IPI handler drops the kick while preemption is off, and the HLT idle check reads no wake record), while a new `smp.h` sentence says it cannot.
- With the 75 % real-time budget, nothing routine catches a partial loss, because the forced and strict tests are not in any make target.
- The spawn-id and isolation repros fall short of the 1000-attempt rule.
- The hardware pre-WFI test does not show that the SGI was taken inside the delay.
- `sched_test_release()` has no generation check.
- A second fake-free idiom (TERMINATED set by hand) is in 3 tests.
- `workloads.c` destroys tasks by pointer with no generation.
- `SMP_WAKE_TRACE` reads the task after the rq unlock.
Round 3 asked to fix all of these; the orchestrator reruns the test images at the new head.

### S0 round 3 (head 05148502): Fable critic PASS, 6 of 6 cells

Final-head runs: ARM64 default `make test` 3 of 3 pass (3420/0), AI_SCHED=ON 2 of 2 (3508/0), x86-64 1910/0, the new `make test-sched-wake` target passes and fails on the SEV-only control. The x86-64 lost wake (round-2 D1) was a resched IPI dropped in the switch window; slow ping-pong trips per 1000 fell from 49-93 to 1-3 (746ba44b). Three remaining trips of 3.3-4.6 ms are unexplained.

Hardware on images the orchestrator built at 05148502, one production and one test boot per board: `bench context` 237-238 ns on pi-5-1 and 160-162 ns on jetson-nano-2; `bench ipc same` 865-866 ns (round 2: 859-860) and 618-621 ns; `bench ipc cross` means 2857-2860 ns and 1901-1933 ns, max 3723 ns; wake SGIs sent = taken in all 6 runs. All 6 wake tests pass 5/5 on both boards, and every captured forced pre-WFI line has 200 of 200 SGIs taken inside the injected delay (round-2 D4).

pi-5-1 was silent on two consecutive boots after the test image was written. The file on the card hashed equal to the build; power off, a read-only card round trip and a 20 s off time booted it (#1195).

The critic recounted the tables from raw lines and rechecked the ARM64 and x86-64 wake-record arguments. Defects to fix before merge, in a final round without a critic: the tables describe 30bfe0e1 and three round-3 figures fall outside their ranges; most x86-64 "after" runs came from uncommitted trees, its idle-loop check has no test that fails without it, and the 3-5 ms trips are unattributed; no routine job runs `make test-sched-wake`; stale x86-64 text. Left to others, accepted by the critic: `test_multiple_cores_isolated` (S6) and the shell `kill` (#1147).

### S0 round 4 (head c03de56a): accepted by the orchestrator

ARM64 production code changed in comments only (the two changed C files are identical after preprocessing for Pi 5 and Jetson), so the 05148502 hardware runs stand. Recounted from raw logs: the new forced x86-64 test loses 2,500 of 5,000 wakes and fails 5 of 5 runs with the idle-loop check removed, and none of 100,000 with it at a 400% QEMU quota. The slow x86-64 ping-pong trips come from `CPUQuota=200%`: full suites have 0 slow trips in 10 runs at 400% and one in each of 6 runs at 200%. Final runs at 1645d3a4 (the head adds one docs/testing.md correction): ARM64 `make test` pass (3420/0), x86-64 5 of 5 pass (1910/0), `make test-sched-wake` pass on both, braces 0.

Open: the new `test-sched-wake` CI job has not run on GitHub; CLAUDE.md wording for the target and for the x86-64 notify bullet is drafted and waits for the owner.

## Context-switch ledger rows

Method: production image of the component head; `bench context` (1000 timed switches, two HIGH tasks on CPU 1), 3 runs per boot x 2 boots; compared with the Step 0 baseline (fbbd0ebf, 6 runs over 3 boots); Welch t on run means. Flag above +5 %.

| Component (head) | Board | Head mean (6 runs) | Baseline | Delta | Welch t | Flag |
|---|---|---|---|---|---|---|
| S5 (61ccf4ec) | pi-5-1 | 237.83 ns | 237.17 ns | +0.28 % | 1.32 | no |
| S5 (61ccf4ec) | jetson-nano-2 | 161.17 ns | 159.83 ns | +0.83 % | 1.74 | no |
| S3 (194ab2df) | pi-5-1 | 237.67 ns (237,238,238,238,238,237) | 237.17 ns | +0.21 % | 0.96 | no |
| S3 (194ab2df) | jetson-nano-2 | 160.17 ns (161,159,160,161,160,160) | 159.83 ns | +0.21 % | 0.53 | no |
| S5 r2 (657bfcf3) | pi-5-1 | 237.67 ns (238,238,238,238,237,237) | 237.17 ns | +0.21 % | 0.96 | no |
| S5 r2 (657bfcf3) | jetson-nano-2 | 161.33 ns (163,160,161,162,161,161) | 159.83 ns | +0.94 % | 2.18 | no |

Interleaved session, 2026-12-13 (base fbbd0ebf and heads in turn, 3 boots x 3 runs per image; boot-level means in brackets; runs within a boot are not independent):

| Component (head) | Board | Head mean | Base mean (same session) | Delta | Welch t | Flag |
|---|---|---|---|---|---|---|
| S1 (a91613a5) | jetson-nano-2 | 160.33 ns [161, 160, 160] | 160.00 ns [160.3, 159.7, 160] | +0.33 ns | 0.71 | no |
| S1 (a91613a5) | pi-5-1 | 238.00 ns [238, 238, 238] | 238.33 ns [238.3, 238.7, 238] | -0.33 ns | -1.41 | no |
| S2 (4887b616) | jetson-nano-2 | 163.78 ns [164, 164, 163.3] | 160.00 ns | +3.78 ns (+2.4 %) | 8.13 | no (below 5 %, but boot means do not overlap: real) |
| S2 (4887b616) | pi-5-1 | 238.89 ns [238.3, 240, 238.3] | 238.33 ns | +0.56 ns | 1.31 | no |
| S5 r3 (7f5768bf) | jetson-nano-2 | 160.89 ns [160.3, 160.7, 161.7] | 160.00 ns | +0.89 ns | 1.84 | no |
| S5 r3 (7f5768bf) | pi-5-1 | 237.78 ns [238, 238.3, 237] | 238.33 ns | -0.56 ns | -1.71 | no |

S2 r2 (78cd61cd) against base fbbd0ebf, same interleaving (3 boots x 3 runs per image per board), with `bench ipc same` alongside:

| Board | Measure | S2 r2 mean [boots] | Base mean [boots] | Delta | Welch t |
|---|---|---|---|---|---|
| pi-5-1 | `bench context` | 230.33 ns [231.3, 231.0, 228.7] | 238.11 ns [237.7, 238.0, 238.7] | -7.78 ns (-3.3 %) | -13.79 |
| pi-5-1 | `bench ipc same` | 884.56 ns [885.0, 883.7, 885.0] | 865.56 ns [866.0, 865.3, 865.3] | +19.00 ns (+2.2 %) | 9.80 |
| jetson-nano-2 | `bench context` | 158.78 ns [159.0, 158.3, 159.0] | 160.78 ns [160.3, 160.7, 161.3] | -2.00 ns (-1.2 %) | -3.88 |
| jetson-nano-2 | `bench ipc same` | 639.89 ns [643.7, 637.3, 638.7] | 634.33 ns [629.0, 637.7, 636.3] | +5.56 ns (+0.9 %) | 1.38 |

Round 1's +3.78 ns Jetson context cost is gone, and both boards now switch faster than base. On pi-5-1, `ipc same` costs 19 ns more and the boot means do not overlap. On the Jetson the +5.6 ns is within boot-to-boot spread. Neither crosses the +5 % flag.

S4 r3 (5c7ec97a) against S2 (4887b616), the code it is built on: interleaved after/before x3 boots per board, 2 runs per boot. jetson-nano-2 164.33 against 164.00 ns (+0.33, t 0.67); pi-5-1 239.83 against 240.17 ns (-0.33, t -0.49). No change. pi-5-1 read about 240 ns for both images in this later session against about 238 earlier in the day, so only same-session comparisons hold.

S0 (b7a867bd) and S3 r2 (7d6d37bb) production boots, not interleaved with base except one Jetson base control for S3: S0 `bench context` pi 236-239, Jetson 159-162 ns (no change); S3 r2 Jetson 160-164 ns, base control 160 ns.

S5 r2 heap lock section (IRQs masked, new `mem` counter), jetson-nano-2 production, Qwen 1.5B: alloc max 768 ns throughout; free max 608 ns over 1,259,442 ops before any unload, 483,424 ns after one unload and reload. `slm unload` takes ~57 s on the benchmark image too (#1180, commented).

## Integration

Branch `sched/integration`, PR #1545, squash-merged on 2026-12-15 as fb9adae1. The component heads
and the integration head are kept as tags `sched/S0` to `sched/S6` and `sched/integration`. `main`
c4890b0e and the seven component heads were merged one at a time (S1, S2, S0, S5, S3, S4, S6),
conflicts resolved by hand. The merge commits in between were not built or tested on their own; every result below is for
the merged tree. Raw results: `docs/evidence/sched1-integration/`.

| Commit | Content |
|---|---|
| e086e396 | `main` c4890b0e |
| 5cdd1bd7, 10034ed0, df58787b, 5f36b675, 6429f9ea, a176db55, 880b05f2 | S1 739bcc3a, S2 c6d976e8, S0 c03de56a, S5 53950cd5, S3 6a6c8a2d, S4 9340dbc7, S6 75080321 |
| b19d8114 | `CLAUDE.md`: the `make test-sched-wake` entry; the Jetson wake line says SGI_RESCHED. `kernel/CLAUDE.md`: the x86-64 dropped-kick rule |
| 8c322b34 | `docs/`: cross-CPU wakes are an interrupt, not SEV (#1396) |
| ffbbd767 | `Makefile`: `make test-sched-wake` runs QEMU without a network card (the GitHub runner's QEMU has no `efi-virtio.rom`) |
| 2a2ba085 | `kernel/tests/test_steal_races.c`: the recycled-slot test isolates every CPU but 0 |

Production kernel code is unchanged since b19d8114.

### Conflicts

`main` and S1 merged without conflicts.

| File | Components | Resolution |
|---|---|---|
| `kernel/sched/sched.c`, switch window | S1, S2 | Both injection points kept |
| `CMakeLists.txt` | S1, S0 | `PD_WITNESS` and `XWAKE_STRICT` both kept |
| `docs/perf/context-switch.md` | S1, S2, S0, S5, S3, S4 | Every row kept once; an older copy of the S2 row dropped |
| `kernel/CLAUDE.md`, 2 places (Edit tool) | `main`, S0 | `main`'s WFE/WFI wording with S0's SGI; S0's notify rule replaces "open as #1396" |
| `kernel/arch/arm64/vectors.S`, `resched_trampoline` | S1, S5 | S1's injection point, then S5's `PI5_FIQ_TIMER` re-mask |
| `docs/testing.md`, `scripts/rust-lock-allowlist.txt` | S0, S5, S4 | Both sides kept |
| `sched.c`, `pi_mutex.c`, `task.c` includes | S0, S2, S3 | Both sides kept |
| `sched.c`, `sched_migrate_task` | S0, S3 | S3's retry loop and `wait_lock`; S0's wake trace moved under the locks and recorded only when the task moved; notify only when it moved |
| `kernel/sched/task_sleep.c` | S3, S4 | New `sleep_leave_wait_locked()`: wakes only a task that is BLOCKED in a sleep wait, through S3's `task_wake_locked()`. It replaces S4's compare-and-swap. S4's injection point kept |
| `kernel/sched/task.c` | S5, S4 | `task_current()` uses S5's `irq_save_tick()` |
| `Makefile` | S0, S4 | Both test targets kept |
| `kernel/include/task.h`, comment | S4 | Injection point 501's comment describes the merged sleep wake |
| `Makefile`, `docs/testing.md` | S0, S6 | `make test-sched-wake` runs the new `test_release_of_picked_task` instead of `test_isolation_excludes_from_dispatch`, which S6 fences, so S0's race can no longer happen in it |
| `docs/scheduler.md` | S3, S4 | Rewritten for the merged sleep wake |
| `kernel/tests/test_scheduler.c`, 64 places | S6, the rest | S6's fenced versions; `test_migrate_stolen_task_no_double_queue` keeps S3's expected result inside S6's fence |

The two resolutions that wrote new code are `sched_migrate_task` and `sleep_leave_wait_locked()`.
Tests added for them and for an S0 gap: `test_destroyed_linked_task_leaves_sleep_queue`,
`test_sleep_wake_skips_terminated_linked_task`, `test_release_of_picked_task`, and one more assert
in `test_wake_in_flight_skips_exited_task`.

### Fix-proof tests on the merged tree

Each component's tests pass on the merged tree. With one fix reverted in the merged tree, the tests
named for it fail:

| Component | Reverts that fail as required |
|---|---|
| S0 | SGI back to SEV; pre-WFI check; x86-64 dropped kick; `task_create` id of a finished task; release of a picked task (the old free put back in the test helper panics; the head passes 500 of 500) |
| S1 | #1229 window (10 of 14 tests fail, then a halt); wrong-CPU clear (panic); unpinned store (panic) |
| S2 | generation check; on-CPU check (panic); `task_current()` masking; duplicate scan; compaction; capacity 32 |
| S3 | #1241 with `main`'s function body (6 of 7 migration tests fail) and 4 single-step mutations; #1147 waiter detach (5 kill tests), mutex-holder refusal, and 5 mutations of the wait protocol (3 of them panic) |
| S4 | state check on wake; unlink on destroy; unlink on exit; both unlinks |
| S5 | #1439 (2 forms), heap lock, #1449, #1448 (5 forms); #1436 on the host (2 forms: 1 and 2 tests fail) |
| S6 | fence (24 tests; `.1` 11 of 12 and `.2` 12 of 12 fail), #1513, #1184, #1260 (the old test hangs under the same stall, the new one reports it); #1233 in `test_benchmark_context_switch` (CPU 0 pinning removed: fails 20 of 20, with it passes 20 of 20; run on d3d0ff15 after the merge) |

Limits:

- **Two proofs had to be redone.** The old free put back in `sched_test_release()` first passed 200
  of 200 runs of `test_release_of_picked_task`: the test released its tasks only after all eight had
  finished. It now releases each one while it may still run. Both are test code, and the test is
  built only with `RACE_INJECT`. At least one task was picked in 325 of 500 runs, so the 5 runs of
  `make test-sched-wake` can miss this fault. The first revert of #1505 passed S4's five tests
  because it left the first injected delay in place and the race was not forced; the corrected
  revert (`R-S4-chain-no1505`) fails both S4 tests it names, and S2's own test fails too.
- **S1's M4c was proven after the merge.** It makes `resched_trampoline` set the partner CPU's flag,
  and that code is built only with `SECONDARY_PREEMPT` (Pi 5 and Jetson), so it needs a broken image
  on a board. 6fb54a8e, which is `main` fb9adae1 plus the mutation, ran once on jetson-nano-2 on
  2026-12-15 (`TEST_FILTER=test_preempt_flag_follows_migrated_task`, 20 runs): 935 unexpected
  reports, all at site 5 (`PDW_SITE_TRAMP_SET`), and the run fails. The unbroken kernel reported 0 in
  all 10 suite boots on that board, each of which runs the same test. M4c tests the detector, not a
  fix. The branch was local and is deleted; the patch and the capture are in the evidence directory.
- S3's #1241 fix reverted only in its last assignment fails one test,
  `test_migrate_stolen_task_no_double_queue`; the other six need the whole old body.
- **S3 changes what one S4 test proves.** With #1505 undone, a misread marks a running task
  BLOCKED. S4 unlinks it on exit, then S3's terminate sees "BLOCKED but not linked in its wait",
  warns and leaves it: one task slot leaks, and no linked slot is reused. So
  `test_sleep_queue_slot_reuse_after_misread` now proves the #1505 fix; S4's unlinks are proven by
  their own tests above. By code reading the state is not reachable with #1505 fixed.
- The head runs except the steal tests, and the S0 reverts SEV, pre-WFI, x86-64 and id, ran on
  b19d8114; the rest on 2a2ba085. The production code is the same.

### Software gates

On b19d8114: `make test PLATFORM=X86_64` (1950 `[PASS]`), `make test AI_SCHED=ON` (3558),
`make test-sched-wake` on ARM64 and x86-64, `make test-task-current-ri`, and
`make check-braces BRACES_BASE=origin/main` (0 violations) all pass; lockdep reports 0 unlisted.
`make runtime-test` passes on 2a2ba085 (379 and 407), ARM64 `make test` (3468, 0 failed) and CI on
3afe1d9a. After the critic's review the changed forced test was run with `make test-sched-wake` on
both architectures, and the three `make test` gates and CI are repeated on the final head; those
results are in the PR.

### Hardware: 10 cold boots per board, full suite, lock checking on

Test images of 2a2ba085, clean trees. On every boot: 0 unlisted lockdep reports, 0 unexpected
PD_WITNESS reports, 0 panics.

| Board | Suite ran to its end | Passing tests per boot | Failing entries per boot | Compared with |
|---|---|---|---|---|
| jetson-nano-2 | 10 of 10 | 2980 | 9, the same on every boot | `main` c4890b0e test image, 1 boot: the same 9 |
| pi-5-1 | 10 of 10 | 2869 | 3, the same on every boot | Step 0 baseline fbbd0ebf, 1 boot: the same 3. `main`'s test image was not booted on this board |

The failing entries are older than this run: GPU-stub expectations, shell help and sort checks and
`test_timer_irq_is_physical`, which assume QEMU.

**The series was restarted once.** On 8c322b34, 1 of 4 Jetson boots failed
`test_steal_aba_recycled_slot`. The test isolated CPUs 1-3 only, so on a 6-CPU board CPU 4 or 5
could take the stale entry first; the kernel rejected it correctly. In QEMU with 6 CPUs and a 30 ms
hold the old test fails 40 of 40 and the fixed one passes 40 of 40. The 8c322b34 boots are not
counted. Their Jetson boots also have 16 failing entries (17 on that boot) instead of 9: that image was built
before the GPU shaders existed in its build tree, so the operator library was a stub and the GPU
tests failed.

The head after the series differs from 2a2ba085 only in documents, evidence and one test built only
with `RACE_INJECT`, which none of the booted images contain.

### Timing against `main`

Production images of c4890b0e and 2a2ba085, same boards, cold boots, 1000 switches or round trips
per run. Jetson: 5 boots per image in blocks (`main` 3, integration 3, `main` 2, integration 2), all
CPUs at 1728 MHz and EMC at 3199 MHz. Pi 5: 3 boots per image, alternating.

| Board | Measure | `main` mean [range], runs | Integration mean [range], runs | Delta | Above +5 % |
|---|---|---|---|---|---|
| jetson-nano-2 | `bench context` | 160.5 ns [158-165], 12 | 160.3 ns [159-164], 15 | -0.2 ns (-0.1 %) | no |
| jetson-nano-2 | `bench ipc same` | 619.7 ns [617-624], 12 | 682.7 ns [680-687], 15 | +63.0 ns (+10.2 %) | **yes** |
| jetson-nano-2 | `bench ipc cross`, p50 | 10.0 ms on 3 of 4 boots, 2.0 us on 1 | 2.0-2.2 us, 5 | about 5000 times faster | no |
| pi-5-1 | `bench context` | 237.8 ns [236-239], 9 | 231.4 ns [231-232], 9 | -6.3 ns (-2.7 %) | no |
| pi-5-1 | `bench ipc same` | 859.8 ns [859-861], 5 | 919.0 ns [914-925], 6 | +59.2 ns (+6.9 %) | **yes** |
| pi-5-1 | `bench ipc cross`, p50 | 10.0 ms, 3 | 2.9 us, 3 | about 3400 times faster | no |

One Jetson `main` boot has no timing: a long batch of commands overran the console input.

Same-CPU IPC is slower on both boards. The owner accepted the cost on 2026-12-15, with #1546 to
reduce it. Most of it was measured
earlier: S3 alone cost about 54 ns on Jetson and 41 ns on Pi 5, S2 about 19-22 ns on Pi 5. S3's part
is the wait protocol on each block and wake, which is what lets `task_kill` and migration act safely
on a blocked or waking task (#1147, #1241). The split was not re-measured on the merged code.

### Final critic (Fable, blind, head 3afe1d9a): PASS overall, record corrections required

| Item | Verdict |
|---|---|
| 10-boot series; timing; idle power; `CLAUDE.md` edits; the merged scheduler (by code reading) | PASS |
| Conflicts and fix-proof | PARTIAL: two proofs did not show what the record said; conflict rows missing |
| Gates | PARTIAL: x86-64 and `AI_SCHED=ON` ran before the last test change |

No kernel defect was found. The corrections are in the sections above. Left as notes, none shown to
fail:

- `kernel/CLAUDE.md` still says in its account of the April 2026 migrate fix that the target wakes
  from WFE; `main` has the same sentence. Not edited: only two `CLAUDE.md` edits were approved.
- `scheduler_add_task_to_cpu()` returns silently for an out-of-range CPU, which would strand a task
  in transit; it needs a corrupt `assigned_cpu`.
- `pi_mutex_unlock()` queues the new owner on its assigned CPU and ignores an affinity set while it
  was blocked.
- `wake_one()` in `ipc.c` assigns the CPU and sends the interrupt with the queue lock held.

### Idle power on jetson-nano-2 (baseline for #1543, does not gate)

Five 90-100 s windows per image at `slmos>`, one per cold boot, starting at least 45 s after the
prompt and before that boot's benches. Wall power at the plug, `power_watch` sampling (about 2.5 Hz),
windows bounded by labctl's `server_time`; coverage 1.0 and no gaps in every window. Equal clocks on
both images.

| Image | Windows (W) | Mean ± sd |
|---|---|---|
| `main` c4890b0e | 12.654, 12.747, 12.746, 12.700, 12.732 | 12.716 ± 0.039 W |
| integration 2a2ba085 | 12.703, 12.723, 12.717, 12.715, 12.728 | 12.717 ± 0.009 W |

Integration's second window starts 44 s after its opening power reading, which was taken too soon
after the prompt; nothing was sent to the board in between.

No difference is shown. CPU 0 polls for shell input on both images (Step 0), so this is not the
power of a fully idle board.

## Board changes

Starting state (2026-12-08 11:21Z): jetson-nano-2 on, at SLM-OS `SLMOS.efi` e639471193f089e7 (build
20261201225356), BootOrder `0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006`,
recovery relay released; pi-5-1 off, `kernel_2712.img` 6935256 bytes (2026-10-29), no `.prev`.

| Board | Change | When | State now |
|---|---|---|---|
| pi-5-1 | `kernel_2712.img` replaced by the Step 0 baseline image (original kept as `kernel_2712.img.prev`) | 11:29Z | off; power-on boots the baseline image |
| jetson-nano-2 | `SLMOS.efi` replaced by the Step 0 baseline image 8d7b7565 (original kept as `SLMOS.efi.prev`, `jetson-uefi-deploy.sh` replace form); BootOrder unchanged | 11:45Z | superseded |
| jetson-nano-2 | original `SLMOS.efi` (e639471193f089e7) copied to the host (`build/kernel/nano2-SLMOS.efi.orig-e6394711` in the main checkout); from then on each image goes in with `PREV=replace` (S5 test, suite and production images; the benchmark suite image) | 14:58-15:22Z | on, running the fbbd0ebf test kernel; power-on boots it (suite then shell) |
| pi-5-1 | S5 images in turn as `kernel_2712.img` (H1 repro, x1000, suite, production); `kernel_2712.img.prev` still the original | 14:31-14:55Z | off; power-on boots S5's production image |
| jetson-nano-2 | 2026-12-13 session: every image as a one-shot UEFI session entry (`EFI/SLMOS/SESSION.efi`, Boot000F, BootNext); `SLMOS.efi`, `.prev` and BootOrder untouched. `--session-clear` at the end deleted Boot000F and the session file; `--check` matched the record taken before the session | 2026-12-13 | on at `slmos>`, fbbd0ebf production (power-on boots it) |
| pi-5-1 | 2026-12-13 session: `boot_test` deploys of S0, S1, S2, S3 r2, S4 r3, S5 r3 images as `kernel_2712.img`; then S5 r2 production written back | 2026-12-13 | off; power-on boots S5 r2 production (657bfcf3); `.prev` is the original |
| pi-5-1 | 2026-12-14 and 2026-12-15: component, integration and `main` images as `kernel_2712.img`; then the original renamed back from `.prev` (6935256 bytes, sha256 8498d98b67e2dec7) | 2026-12-15 21:11Z | as found: off, original `kernel_2712.img`, no `.prev` |
| jetson-nano-2 | 2026-12-14 and 2026-12-15: component, integration and `main` images as `SLMOS.efi` and as the session image; BootOrder unchanged | 2026-12-15 | on, integration production image 2a2ba085; final image and `--check` in the PR report |
| jetson-nano-2 | M4c image 6fb54a8e booted once from the session slot after the merge, then `SESSION.efi` and Boot000F removed; `--check` output identical to before | 2026-12-15 22:40-22:44Z | released; on, running the 2a2ba085 production build (871cdb87ad13f53d), which a plain power-on boots |

## Dissent

(Every point where a critic and a builder, or the integration critic and the
orchestrator, disagreed, with both positions.)

- Integration critic: one integration run of `bench ipc cross` on the Jetson has a p95 of 10 ms.
  Orchestrator: that run is `main`'s (its `kernel status` in the session file reads c4890b0e); all
  five integration runs have a p99 of 2.3 us or less.
