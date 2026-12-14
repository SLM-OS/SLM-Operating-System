# sched-1 S3 round 5: the `in_transit` clear, conditional against unconditional (#1241, epic #1365)

Round 4 made `add_to_cpu_queue_locked` store `in_transit = 0` only when the flag was set, to take a store-release off the `bench context` path. Round 4's hardware then showed Jetson `bench ipc same` about 10 ns above round 3, across two sessions. This A/B measures the change alone, in one session.

- (a) 1594e5d2: conditional clear (round 4 production).
- (b) cd00dfea (branch `sched/S3-r5-uncond-clear`): 1594e5d2 with the unconditional release store restored; one source change.

The sched-1 gauntlet orchestrator captured these on 2026-12-14 (about 11:40 to 12:02Z) through labctl, on jetson-nano-2, UEFI-direct. There were 8 boots in the order a b a b a b a b. Each boot ran `kernel status` (sha checked), `bench context` x3 and `bench ipc same 1000` x3.

| | (a) conditional | (b) unconditional | b − a | Welch t (boot means, n = 4 + 4) | boot spread a / b |
|---|---|---|---|---|---|
| `bench context` | 161.42 ns | 162.08 ns | +0.67 ns | 1.89 | 1.33 / 0.67 |
| `bench ipc same 1000` | 682.83 ns | 675.67 ns | −7.17 ns | −13.4 | 1.67 / 1.67 |

The rule was set by the round-4 critic: keep whichever is faster on `bench ipc same`, unless `bench context` differs by more than its boot spread. (b) is 7.17 ns faster per round trip, and the `bench context` difference (0.67 ns) is inside (a)'s spread (1.33 ns). The final code therefore stores unconditionally (comment at `add_to_cpu_queue_locked`). This change accounts for most of the round-3 → round-4 Jetson rise. The code-layout explanation in `../sched1-s3-r4/jetson-ipc-r3-vs-r4-note.md` is superseded for that part.

| File | What |
|---|---|
| `jet-ab-raw.txt` | Raw serial of every run (console bytes: `grep -a`). |
| `quick.tsv` | Run values per boot, with the sha `kernel status` reported. |
| `ctmap.tsv` | `capture_timeout` tag to boot. |
| `NOTES.txt` | The orchestrator's summary. |
| `PROVENANCE.txt` | Image builds and hashes. |

The means and t values were recomputed from `quick.tsv`.

## The final production `bench context` path

`trace-switch-r5-207b0fc8-qemu{,-ws}.sym.txt` hold the first of 5 gdb single-step samples of one `bench context` switch on the final production QEMU_VIRT image (207b0fc8), taken as in `../sched1-s3-r4/README.md`. All 5 samples are 446 instructions (663 with WORK_STEALING=ON). With addresses masked, the path matches round 3's (731bf2ce) instruction for instruction: against fbbd0ebf the only difference is `add` + `stlrb` in `add_to_cpu_queue_locked`.

## Final ledger (`ledger/`)

The orchestrator measured base fbbd0ebf against the final production head 207b0fc8 on 2026-12-14. Each board had one session of 8 alternating boots (final, base, ...). Each boot ran `kernel status` (sha checked), `bench context` x3 and `bench ipc same 1000` x3. Images: Jetson 5496a1cc, Pi 5fe081dc, both clean builds of 207b0fc8 (`ledger/PROVENANCE.txt`).

| Board | Bench | Base | Final | Delta | Welch t (boot means, n = 4 + 4) |
|---|---|---|---|---|---|
| jetson-nano-2 | `bench context` | 161.25 | 162.67 | +1.42 (+0.88 %) | 2.85 |
| jetson-nano-2 | `bench ipc same 1000` | 621.17 | 675.08 | +53.92 (+8.68 %) | 71.3 |
| pi-5-1 | `bench context` | 237.42 | 239.83 | +2.42 (+1.02 %) | 5.39 |
| pi-5-1 | `bench ipc same 1000` | 860.00 | 900.75 | +40.75 (+4.74 %) | 43.5 |

The figures were recomputed from `ledger/quick.tsv`. One Jetson call (ct 640) returned an MCP error with no output, and an extra run (ct 642) replaced it (`ledger/NOTES.txt`, `ledger/ctmap.tsv`). Raw serial: `ledger/jet-ledger-raw.txt` (console bytes, `grep -a`) and `ledger/pi-ledger-raw.txt`.

## FM with WORK_STEALING=ON in QEMU (`fm-steal/`)

The defect-1 runs at 207b0fc8 passed everywhere except one cell. With FM x10 and WORK_STEALING=ON, `test_migrate_follows_unlocked_mover` failed 5 of 10 times (`fm-wsON-207b0fc8.txt`). It passed 10/10 with stealing off (`fm-wsOFF-207b0fc8.txt`). Every failing iteration printed `T left on cpu2 (target 2), A rc=1`.

This was the first QEMU run of FM with stealing on; the QEMU default is off. Hardware FM, where stealing is on by default, passed 10/10 on both boards in rounds 3 and 4. The failure was not new in round 5. The same test with stealing on fails at the round-4 head 1594e5d2 (6 of 10, `unlocked-wsON-1594e5d2.txt`) and at the round-3 head 731bf2ce (5 of 10, `unlocked-wsON-731bf2ce.txt`).

**Cause: a tick steal, which is correct production behaviour.**
- In the test, CPUs 2 and up run HIGH holders, and a running task is not on its CPU's run queue, so their queues are empty.
- `schedule()` with WORK_STEALING calls `sched_try_steal` when the local queue is empty, before it re-queues the running task.
- A timer tick on CPU 2 can therefore steal T off CPU 3 while mover A is inside its delay. A then locks CPUs 3 and 2, finds T in the thief's hands (not on CPU 3's queue) and returns 1, "not moved". That is the correct result.
- The thief lands T on its own CPU, so T ends on CPU 2 with rc 1, which the test counted as `not_moved`.

**Diagnostic.** A build that counts steals per iteration (`diagU-vs-207b0fc8.patch`, `diagU-wsON.txt`, x5: 3 failures) shows `steals cpu2 +1 cpu3 +0` in every failing iteration.

**Test changes (`kernel/tests/test_sched_lifecycle.c`, test code only; production is byte-identical to 207b0fc8).**
- `s3_fill_held`: with WORK_STEALING=ON, both forced migrate tests queue one pinned LOW filler on each held CPU. Their queues are then never empty and no tick steals T. The holders are HIGH, so the fillers never run while the test runs. Each test asserts that the fillers started and stopped.
- `test_migrate_third_cpu_keeps_assigned_cpu` gets the same fillers. The tick steal can reach it too: T is queued on CPU 1, then CPU 2, while CPUs 2 and 3 have empty queues. A steal does not fail that test's assertions, but such an iteration no longer runs the #1241 interleaving.
- `test_migrate_follows_unlocked_mover` now proves the window was hit.
  - An iteration counts as `in_delay` only if CPU 0's move returned less than `S3_1241_DELAY_US` after CPU 0 armed A's delay, which starts after the arm.
  - Misses are retried, up to 200 attempts. The test needs 100 in-delay iterations, and `followed` (T on CPU 2, `assigned_cpu` 2, A's rc 0) must equal `in_delay`.
  - In `fm-fix-wsON.txt` and `fm-fix-wsOFF.txt`, all 20 repeats show `in_delay=100 followed=100`, with 0 to 2 missed attempts and a largest move time of 3086 us against the 5000 us delay.
- New `test_migrate_stolen_mid_migration` (WORK_STEALING=ON, no fillers on the held CPUs) checks the stolen outcome.
  - `RI_S3_STEAL_IN_HAND` holds a real thief 5 ms between its dequeue and its enqueue, and A's `sched_migrate_task(T, 2)` runs inside that window. The bound is the last time CPU 0 read the point's delay count as 0, since `race_inject_hit` counts a delay before timing it.
  - Each in-window iteration must give A rc 1 (`rc_not_moved`). After the thief's enqueue, T must be on exactly one queue: taken off the queue found, it is on no other (`double_queued`), and `assigned_cpu` names that queue, read under its lock (`mismatch`).
  - With stealing on it passed 10/10: `in_window=50 rc_not_moved=50` in every repeat, 1 to 6 missed attempts, `thief_cpu_mask=0xc` (CPUs 2 and 3). With stealing off it is ignored.

**Mutants (production changed, scratch trees only).**
- `mutN-vs-207b0fc8.patch` removes the re-check of `assigned_cpu` under the locks in `sched_migrate_task`. `test_migrate_follows_unlocked_mover` fails 3 of 3 with `followed=0 not_moved=99..100` (`mutN-wsON.txt`). As expected, `test_migrate_stolen_mid_migration` passes, because that path does not depend on the re-check. This run used an earlier draft of the stolen test; the unlocked test is unchanged since.
  Rerun against the committed test file (8e273dc1's, blob c8120e3d), x10 with stealing on and x10 with stealing off (`mutN-x10-wsON.txt`, `mutN-x10-wsOFF.txt`). `test_migrate_follows_unlocked_mover` fails 10 of 10 both ways on "A did not follow T in every in-delay iteration", with `in_delay=100 followed=0 not_moved=100` in every repeat. The fillers do not hide the mutant. Under the mutant `test_migrate_third_cpu_keeps_assigned_cpu` passes 10/10 both ways (its assertions do not depend on A's rc), and `test_migrate_stolen_mid_migration` passes 10/10 with stealing on and is ignored with it off.
- `mutD-vs-207b0fc8.patch` ignores the remove result (the April 2026 double-queue bug). `test_migrate_stolen_mid_migration` fails 3 of 3 on "A did not return 1 for a task in a thief's hands", with `rc_moved=50 double_queued=50` and `mismatch` 21 to 26 (`mutD-wsON.txt`).

At 8e273dc1: `make test` rc=0 with "All test suites passed" on arm64, x86_64 and WORK_STEALING=ON, and `make check-braces BRACES_BASE=fbbd0ebf` reports 0 violations. The kernel logs carry the same 8 informational `coherency: FAIL` row-summary lines as at 207b0fc8; they are not test failures.

The fix runs were built from the worktree at 207b0fc8 plus the uncommitted test change. The test file had blob c8120e3d54326eebd6964433c54620448612625f, the same file committed after 207b0fc8.
