# Context-Switch Cost Ledger

A running record of what each scheduler change costs in `bench context`:
two `TASK_PRIORITY_HIGH` tasks pinned to CPU 1 hand the CPU to each other
with `yield()`, and each sample is the time from one task's call to
`yield()` to the other task's resumption, one real `switch_to` per sample
(nanoseconds per switch, mean of the run means; 1000 switches per run).

**This method dates from #1394 (2026-12-06).** Until then `bench context`
timed a `schedule()` call that did not switch: the scheduler picked the
calling task again and returned. Every figure in this ledger before #1394
(the 77.0, 88.0 and 100.7 ns baselines, the rows and the running totals
under "Before #1394" below) measured that path, not a context switch. They
stay as the record of what each change cost on the `schedule()` path, which
#1234's prelude does run on, but none of them is a switch cost and they are
not comparable with the figures above them.

**Baseline** (fixed `bench context`, branch `fix/1394-bench-verbs` afe1c604,
2026-12-06/07, 3 boots x 2 runs per board):

| Board | Boot path | Baseline | Runs (run means, ns) |
|---|---|---|---|
| Jetson Orin Nano (jetson-nano-1) | UEFI-direct | **162.5 ns** | 164, 163, 162, 163, 161, 162 |
| Raspberry Pi 5 (pi-5-2) | SD | **236.3 ns** | 236, 236, 237, 237, 235, 237 |

These are new boards for the ledger: the earlier rows were measured on
jetson-nano-2 and pi-5-1, which belong to other work. To check that the
boards are comparable, the old verb was run on them too:

- pi-5-2, main be65419f (slmos.bin sha256 026b4ad7d31c12db): 111.3 ns
  (3 runs, 114 / 113 / 107), against 108.7 ns, pi-5-1's last total on the
  same verb;
- jetson-nano-1, its default image b905ae9e-dirty (2026-11-30): 76 ns
  (2 runs, 76 / 76), CPU NDIV 135 (1728 MHz) on all six CPUs, against
  77.0 ns, jetson-nano-2's 2026-12-04 baseline at the same clock.

Both agree within 2.5 %. The fix images are slmos.bin sha256
2792c81401dd5105 (pi-5-2, deployed as `kernel_2712.img`) and
bb972cc0fdd1a6db (jetson-nano-1, booted as the UEFI session image; boot 1
after `jetson-uefi-deploy.sh --session`, boots 2 and 3 through
`jetson-uefi-loop.sh` with `ENTRY_LABEL="SLM-OS Session"`). Per-run min
222 ns and p50 241 ns on every Pi 5 run; min 128 ns and p50 160 ns on every
Jetson run. Raw captures: `docs/evidence/bench-1394/`.

The baseline was measured on afe1c604. The merged verb (72581507) adds the
review fixes: the stamp and its owner are one store, so a tick in the
bookkeeping drops a sample instead of timing two switches as one. The
timed path is the same code apart from a shift and an OR on the stamp. On
one boot per board with 72581507: jetson-nano-1 162 and 161 ns, pi-5-2 237
and 236 ns, inside each baseline's run spread, so the baseline stands for
the merged verb.

## Rule

Every pull request that touches `kernel/sched/`, the context switch
(`kernel/arch/*/context.S`, `switch_to`, the exception-return trampoline) or
the task lifecycle (`task_create`, `task_exit`, `task_destroy`, wake and
sleep paths) adds one row to the table below, with:

- `bench context` **before and after, on both boards** (Jetson UEFI-direct
  and Pi 5, naming the board), at least **5 raw runs per side**, the raw
  capture files linked; a "before" measured with the pre-#1394 verb is not
  a valid "before";
- the delta, in ns and percent;
- **who accepted the cost and why**.

The running total below is updated in the same pull request. A change that
measures no difference still adds its row (delta 0, files linked). The
counter resolution is 32 ns per sample on Jetson and about 18.5 ns on Pi 5,
so p50 and p95 move only in whole steps; compare the means of the run
means and state the spread.

## Running total since the baseline

| Board | Baseline | Now | Total change |
|---|---|---|---|
| Jetson UEFI-direct (jetson-nano-1) | 162.5 ns | 162.5 ns | 0 (the #1104 row measured no change on jetson-nano-2; the #1365 S5 row measured +0.89 ns (+0.56 %) on jetson-nano-2 in an interleaved session, within one run sd, not counted here; this board not re-measured) |
| Pi 5 (pi-5-2) | 236.3 ns | 236.3 ns | 0 (the #1104 and #1365 S5 rows measured no change on pi-5-1, the S5 row in an interleaved session at its round 3 head; this board not re-measured) |

## Rows

| PR | Change | Jetson before → after | Pi 5 before → after | Accepted by, and why |
|---|---|---|---|---|
| #1394 (this PR) | Adds the per-CPU `sched_diag[cpu].switches` counter (one increment per `switch_to` in `schedule()` and `scheduler_start`), which the new verb checks against its timed samples | no "before" exists: the new verb is introduced here, and the old verb does not run the switch path | same | The baseline above includes the increment. Accepted by the user as part of the D1-prep #1394 task (2026-12-06); the increment is one store to a CPU-local cache line already written on that path (`sched_diag[cpu].schedule`, `.picked`). |
| S2 steal races (#1210, #1216, #139, #1122, #1505; scheduler gauntlet #1365) | `kernel/sched/steal_deque.c`: `steal_deque_push` scans the deque for an existing entry of the same task (refreshes its generation instead of adding one) and compacts `NULL` slots when the index range is full; `STEAL_DEQUE_CAPACITY` 32 → 64 (deque 0.4 → 0.8 KiB per CPU). `kernel/sched/sched.c`: the `preempt_disabled[victim]` early-out is read with `__atomic_load_n(..., __ATOMIC_RELAXED)` (same load as the volatile read); `RACE_INJECT_POINT`s and counters empty without `RACE_INJECT`. `kernel/sched/task.c` (#1505): `task_current()` reads `cpu_id()` and `current_task[id]` between an IRQ save and restore (DAIF I, plus F under `PI5_FIQ_TIMER`; RFLAGS.IF on x86-64). Expected delta: the deque and steal changes **0** (the push runs on wake and add paths, `scheduler_add_task_to_cpu`, not on the timed `yield()` → `schedule()` → `switch_to` path; the steal probe bound is reached only by an idle thief); `task_current()` was on the timed path in round 1 (`schedule()` read `current` through it), which cost +3.78 ns on Jetson; since round 2 (78cd61cd) `schedule()` and `scheduler_tick()` read `task_current_on_cpu(this_cpu)` (IRQs already masked, CPU id pinned), so the timed path has no DAIF writes from it and the expected delta is **0**. The deque push scan (up to 64 entries under `steal_deque_lock`) runs only when an unpinned task (`CPU_AFFINITY_ANY`) is added to a run queue; `bench ipc` creates its two tasks pinned, so `bench ipc same` never runs it, and its cost is measured on its own by `test_steal_deque_push_cost`: QEMU TCG, shape only, not measured on Pi 5 or Jetson; the benchmark's push is flat (absent task, 65-80 ns), S2's is linear in the entries (one `TEST_FILTER` kernel per architecture at 844af752, untimed warm-up before each timed loop, no timed loop across a 4 KiB page; medians of 3: ARM64 63 / 160 / 243 / 424 ns at 1 / 16 / 32 / 64 entries, single runs at 64 entries 409-432, about 6 ns per entry; x86-64 65 / 129 / 204 / 357 ns, single runs at 64 entries 326-593, the upper ends being the first repeat; full suite at 64 entries ARM64 432, x86-64 366; before that change isolated ARM64 medians reached 667 at 64 entries); a push into a full index range with `NULL` holes also compacts, timed in two layouts with one hole: no-move (holes at the oldest slots, no entry moves) ARM64 median 865 ns [864-897], x86-64 758 [710-882]; 63-move (hole at the newest slot, every live entry moves) ARM64 1060 [957-1069], x86-64 874 [837-921], about 2 to 3 ns per moved entry; earlier x86-64 compaction figures (690-12658 ns over four kernels; 6042 / 6422 were the b71b25c5 `TEST_FILTER` kernels only) are not usable as a cost: there the rebuild loop inlined into the timed loop crossed a 4 KiB page, which QEMU TCG does not chain across, while the subtracted copy did not; the hardware cost of either layout is unmeasured; figures and limits in `docs/scheduler.md`, "Work stealing". `bench ipc same` is recorded because the IPC round trip calls `task_current()` (for example in `block_on_queue`), which is masked since #1505 (base figures 865.6 ns Pi 5, 634.3 ns Jetson) | Round 2 (78cd61cd, 2026-12-13, 3 base / 3 S2 boots interleaved, 9 runs per side): `bench context` 160.78 → 158.78 ns, **-2.00 ns / -1.2%**, below base (why is not established) (Welch t -3.9; boot means 160.3 / 160.7 / 161.3 → 159.0 / 158.3 / 159.0); `bench ipc same` 634.33 → 639.89 ns, +5.56 ns / +0.9%, not resolved (t 1.4; boot means overlap). Round 1 (4887b616, `schedule()` through `task_current()`): jetson-nano-2 UEFI-direct: 160.00 → 163.78 ns, **+3.78 ns / +2.4%** (9 runs per side, 3 boots × 3 `bench context`, interleaved with other images in one session; sd 1.00 / 0.97, Welch t 8.1; boot means 160.3 / 159.7 / 160.0 → 164.0 / 164.0 / 163.3, no overlap). The change is measurable: the DAIF save, mask and restore in `task_current()` on the `schedule()` path. This +3.78 ns is the net of the masking and the deque change, which round 3 found to act in opposite directions on Pi 5 `bench context` (Jetson not isolated). Raw captures: scheduler gauntlet run 1 hardware evidence, `nano2-ledger.tsv`, `nano2-stats.txt` (2026-12-13) | Round 2 (78cd61cd, same protocol): `bench context` 238.11 → 230.33 ns, **-7.78 ns / -3.3%**, below base (t -13.8; boot means 237.7 / 238.0 / 238.7 → 231.3 / 231.0 / 228.7); `bench ipc same` 865.56 → 884.56 ns, **+19.0 ns / +2.2%** (t 9.8; boot means 866.0 / 865.3 / 865.3 → 885.0 / 883.7 / 885.0, no overlap). Isolation, pi-5-1, 12 boots interleaved (base, 78cd61cd, isoA = 78cd61cd with only the `task_current()` masking reverted, isoB = 78cd61cd with only `steal_deque.c`/`.h` reverted; 3 boots each, Welch t on boot means): `bench ipc same` base 865.3, 78cd61cd 887.3 (+22.0, t 18.8), isoA 859.4 (not distinguishable from base, t -1.4), isoB 888.6 (same as 78cd61cd, t -0.9): **the `task_current()` IRQ masking (#1505) accounts for the ipc cost**; `bench context` base 237.6, 78cd61cd 231.0 (-6.6, t -10.1), isoA 230.7, isoB 236.0, s2r2 - isoB **-5.0 ns (t -5.8)**: **the deque change (#1210, struct and code layout; the timed path never runs the scan) accounts for the context speedup**, mechanism not established. The attribution rests on the comparisons among 78cd61cd, isoA and isoB, built in one directory; the base image was built in another (different `__FILE__` strings and rodata size), so isoB - base (-1.6, t -1.5) is not used as the size of the deque effect. A same-directory rebuild of fbbd0ebf (baseO), 3 boots alternating with 3 more 78cd61cd boots: `bench context` baseO 237.9 (original base 237.6), 78cd61cd 230.7 (-7.2, t -10.7); `bench ipc same` baseO 864.8 (original base 865.3), 78cd61cd 886.0 (+21.2, t 15.0): the build directory made no measurable difference, and the second set of boots repeats the result. One board, one session (18 boots); two silent boots retried (#1195). Raw: S2 round-3 evidence `hw-orch-r3/`. Raw: `s2r2-ledger.tsv`, `s2r2-ledger-stats.txt`. Round 1 (4887b616): pi-5-1: 238.33 → 238.89 ns, +0.56 ns / +0.2% (9 runs per side, 3 boots × 3, interleaved; sd 0.50 / 1.17, Welch t 1.3; boot means 238.3 / 238.7 / 238.0 → 238.3 / 240.0 / 238.3, overlapping: within noise, the difference rests on one boot). This is also the net of the masking and the deque change (round 3). Raw captures: `pi51-ledger.tsv`, `pi51-stats.txt` (2026-12-13) | Decided by the owner (2026-12-13), each with a follow-up issue: (1) The `task_current()` IRQ masking (#1505): Pi 5 `bench ipc same` +22 ns (round-3 isolation; +19.0 ns in round 2), about 11 ns per masked call, two per round trip (`block_on_queue`). Decision: narrow it, #1517: `task_current()` stays masked by default; callers that already run with IRQs masked (for example `block_on_queue` under its queue lock) read `task_current_on_cpu(cpu_id())` through a helper that asserts IRQs are masked; `bench ipc same` is re-measured on Pi 5 and Jetson after the change. Not done yet. (2) The `steal_deque_push` duplicate scan (#1210) on an unpinned wake: linear in the entries (QEMU only, figures in the second column); a push into a full range also compacts, no-move 865 ns and 63-move 1060 ns on ARM64, 758 and 874 ns on x86-64 (medians, QEMU; hardware unmeasured, so the upper cost on a board is not known). The scan and the compaction run under `steal_deque_lock` with IRQs masked (`spin_lock_irqsave` in `scheduler_add_task_to_cpu`, `kernel/sched/sched.c`), so both, the moving compaction included, are IRQ-off time. Decision: accepted, with follow-up #1516: count scan lengths and compactions (with their move counts) on real wakes and, if long scans or moving compactions occur, keep a per-task deque slot index (O(1) check); the issue says the scan and compaction are IRQ-off time. `bench context` is below base on both boards (Jetson -2.0 ns, Pi 5 -7.8 ns; on the Pi the deque change accounts for it), so the round-1 Jetson +3.8 ns figure is no longer seen. Open limits: Jetson `bench ipc same` +5.6 ns not resolved (t 1.4); no hardware figure for the deque scan or the compaction (either layout); the round-2 `bench stealing` evidence is verdict lines plus `cpu` (no full serial per run), and Jetson stealing throughput per run is not reported |
| #1241 / #1147 (sched-1 S3) | `struct task` gains `wait_lock` (own cache line at the end, #1263), `wait_obj`, `wait_kind` and `in_transit`. Final production code (round 5): `task_block_begin` is one compare-and-swap on `state` (`casl`); `task_wake_locked` marks the task in transit, release-stores READY and runs `task_wait_quiesce` (one `dmb ish` plus a load of `wait_lock`); `add_to_cpu_queue_locked` clears `in_transit` with an unconditional release store (`add` + `stlrb`). Only the inspectors (`task_kill`, `scheduler_terminate_task`, `sched_migrate_task`) take `wait_lock`, and they back off between attempts (`task_inspect_backoff`, off the block, wake and switch paths). The `pi_mutex` fast path adds an atomic add, the quiesce and a TERMINATED check (no lock). On the `bench context` path, single-stepped under QEMU with gdb from the stamping task's `yield()` to the partner's next clock read (`docs/evidence/sched1-s3-r4/`): fbbd0ebf 444 instructions, round 3 446 (the same code on this path as the final production), and the only difference is `add_to_cpu_queue_locked`'s `add` + `stlrb`; with WORK_STEALING=ON 661 against 663, the same two. `yield`, `pick_next_task`, `pick_ready_locked`, `switch_to`, `ctx_task`, `cpu_logical_id`, `task_current`, `task_set_current` and `sched_trace_record_switch` are instruction-for-instruction the same in the QEMU_VIRT and RASPI5 images; in the RASPI5 image `schedule()` is 5 instructions longer, all inside the inlined `sched_try_steal`, which runs only when the CPU's queue is empty, never on this path. **Not delta 0**: final production costs +53.92 ns (Jetson) and +40.75 ns (Pi) per `bench ipc same` round trip (block and wake) and +1.42 ns (Jetson) and +2.42 ns (Pi) per `bench context` switch (the `in_transit` release store), against +107.5 to +145 ns per round trip for round 2's locked design | **Final production (207b0fc8), jetson-nano-2, one session, 8 alternating boots (final, base, ...), mean of 4 boot means per side, Welch t on boot means (n = 4 + 4): `bench context` 161.25 ns (161.00, 161.33, 161.33, 161.33) → 162.67 ns (163.67, 162.00, 161.67, 163.33), +1.42 ns, +0.88 %, t 2.85; `bench ipc same 1000` 621.17 ns (619.67, 623.00, 620.33, 621.67) → 675.08 ns (675.00, 675.33, 674.67, 675.33), +53.92 ns, +8.68 %, t 71.3.** History: `bench context`, round 1 (194ab2df): fbbd0ebf 159.83 ns (6 runs) → 160.17 ns, +0.21 %, Welch t 0.53. Round 2 (7d6d37bb), jetson-nano-2, interleaved base boot: `bench context` 161.2 (n=6) vs 160; `bench ipc same 1000` 728.8 ns (729, 729, 728, 731, 728, 728) vs base 621.3 (622, 621, 621), +107.5 ns, +17.3 %. Round 3 (1db0da4e, unconditional clear), jetson-nano-2, 4 interleaved boots (base, S3, base, S3), 6 run means per side: `bench context` 160.50 ns (160, 160, 159, 163, 160, 161) → 162.67 ns (165, 162, 161, 163, 163, 162), +2.17 ns, +1.35 %, Welch t 2.73 (round 3, on runs, n = 6 + 6); `bench ipc same 1000` 622.67 ns (625, 623, 621, 622, 623, 622) → 673.33 ns (674, 674, 673, 673, 673, 673), +50.67 ns, +8.14 %, Welch t 85.0 (round 3, on runs, n = 6 + 6). `pi_mutex` lock+unlock pair: 67 → 94 ns (+27). Round 4 (1594e5d2, conditional clear), jetson-nano-2, 8 alternating boots (S3, base, ...): `bench context` 160.33 ns (160.00, 160.67, 161.00, 159.67) → 161.75 ns (161.33, 162.00, 162.67, 161.00), +1.42 ns, +0.88 %, t 2.96 (round 4, boot means, n = 4 + 4); `bench ipc same 1000` 622.25 ns (622.00, 621.00, 622.67, 623.33) → 683.08 ns (683.67, 684.00, 682.00, 682.67), +60.83 ns, +9.78 %, t 89.9 (round 4, boot means, n = 4 + 4). Round 5 A/B, jetson-nano-2, one session, 8 alternating boots, (a) 1594e5d2 conditional clear against (b) cd00dfea unconditional clear: `bench context` 161.42 → 162.08 ns, +0.67 ns, t 1.89 (boot spread of (a) 1.33 ns); `bench ipc same 1000` 682.83 → 675.67 ns, −7.17 ns, t −13.4 (round 5, boot means, n = 4 + 4) | **Final production (207b0fc8), pi-5-1, one session, 8 alternating boots, same statistic: `bench context` 237.42 ns (237.67, 237.67, 237.00, 237.33) → 239.83 ns (240.00, 238.67, 240.00, 240.67), +2.42 ns, +1.02 %, t 5.39; `bench ipc same 1000` 860.00 ns (860.00, 859.67, 860.33, 860.00) → 900.75 ns (899.00, 900.67, 903.33, 900.00), +40.75 ns, +4.74 %, t 43.5.** History: `bench context`, round 1: 237.17 → 237.67 ns, +0.21 %, Welch t 0.96. Round 2, pi-5-1, interleaved base boot: `bench context` 237.2 (n=6) vs 238.3; `bench ipc same 1000` 1004.5 ns (1005, 1004, 1005, 1005, 1004, 1004) vs base 859.3 (859, 860, 859), +145.2 ns, +16.9 %. Round 3 (1db0da4e, unconditional clear), pi-5-1, 4 interleaved boots (S3, base, S3, base): `bench context` 237.83 ns (240, 237, 238, 238, 236, 238) → 240.33 ns (240, 239, 239, 241, 241, 242), +2.50 ns, +1.05 %, Welch t 3.41 (round 3, on runs, n = 6 + 6); `bench ipc same 1000` 859.83 ns (861, 860, 858, 861, 860, 859) → 899.50 ns (904, 896, 897, 904, 897, 899), +39.67 ns, +4.61 %, Welch t 25.6 (round 3, on runs, n = 6 + 6). `pi_mutex` lock+unlock pair: 82 → 112 ns (+30). Round 4 (1594e5d2, conditional clear), pi-5-1, 8 alternating boots: `bench context` 237.75 ns (236.67, 238.00, 239.00, 237.33) → 239.42 ns (238.67, 239.67, 240.00, 239.33), +1.67 ns, +0.70 %, t 2.91 (round 4, boot means, n = 4 + 4); `bench ipc same 1000` 859.75 ns (859.33, 859.00, 859.67, 861.00) → 898.50 ns (898.33, 896.67, 901.00, 898.00), +38.75 ns, +4.51 %, t 38.4 (round 4, boot means, n = 4 + 4) | Not yet accepted. Final figures: measured by the orchestrator at 207b0fc8 against fbbd0ebf on 2026-12-14 (Jetson 12:41 to 12:59Z, Pi 13:02 to 13:10Z; `kernel status` sha checked on every boot; raw captures in `docs/evidence/sched1-s3-r5/ledger/`). Jetson `bench ipc same` fell from round 4's +60.83 to +53.92 ns, matching the round-5 A/B (about −7 ns). Pi `bench ipc same` is +40.75 against round 4's +38.75 ns; that comparison crosses sessions and the A/B was run on Jetson only, so no Pi gain or loss from the form of the clear is claimed. The `bench context` rise is now supported on Pi (t 5.39) and moderately on Jetson (t 2.85); its only instruction change on the path is the `add` + `stlrb`. Cause of the round-2 cost: QEMU with `-icount shift=0` (1 instruction = 1 ns) gives `bench ipc same` 1733 (base) / 1839 (round 2) / 1803 (round 3) instructions per round trip, so round 2 added 106 instructions (+6.1 %) but about 350 A76 cycles: the cost is the four `ldaxr`/`stxr`/`stlr` lock pairs and their barriers, not instruction count. Round 3 replaces them with 2 `casl` + 2 `dmb ish` + 2 `stlr` + 2 `stlrb` per round trip (objdump of the RASPI5 images: `task_block_begin` 45 → 16 instructions, `task_wake_locked` 28 → 14). The `dmb ish` in the wake is the price of correctness (it orders the READY store before the read of `wait_lock` against an inspector that holds it; with the quiesce removed, `test_migrate_blocked_hint_vs_wake` reports a stale hint in 16 of 50 iterations in QEMU). `pi_mutex` lock+unlock pair, QEMU icount, LOCKDEP=OFF: 117 → 133 instructions (`test_pi_mutex_fast_path_cost`); on hardware +27 ns (Jetson) and +30 ns (Pi). Round 3 removes about 73 % of the round-2 block/wake cost on pi-5-1 (+145.2 → +39.7 ns) and about 53 % on jetson-nano-2 (+107.5 → +50.7 ns); what remains (the wake's full barrier and the CAS on block) is the price of the lock-free kill/migrate protocol. QEMU's `bench context` means (469 / 468 / 480) are samples quantized to its 16 ns counter tick (every sample read 464 or 480), so they cannot resolve a few instructions; the single-step trace gives the exact path (444 / 446). The `in_transit` clear: round 4 made it conditional (a load and a branch, the store only for a task in transit) to take the store-release off the `bench context` path. Round 4 then read `bench context` +1.67 ns (Pi, t 2.91) and +1.42 ns (Jetson, t 2.96), and Jetson `bench ipc same` about 10 ns above round 3, across two sessions 3.7 h apart. The round-5 A/B in one Jetson session settled it: the conditional form cost 7.17 ns per `bench ipc same` round trip (t −13.4, n = 4 + 4) and saved nothing measurable on `bench context` (+0.67 ns for the unconditional form, inside the 1.33 ns boot spread), so the final code stores unconditionally (rule set by the round-4 critic: keep the faster on `bench ipc same` unless `bench context` differs by more than its boot spread). Most of the round-3 → round-4 Jetson rise was therefore this change; the code-layout explanation in `docs/evidence/sched1-s3-r4/jetson-ipc-r3-vs-r4-note.md` is superseded for that part. Design notes: round 3 had 2 boots per side and its Welch t values (on runs, n = 6 + 6) treat runs of one boot as independent; on boot means its `bench context` t was 2.24 (Pi) and 2.60 (Jetson), n = 2 + 2, and `bench ipc same` t 75 (Pi) and 107 (Jetson). Rounds 4 and 5 use 4 boots per side and boot means. Measured by the sched-1 gauntlet orchestrator at 1db0da4e (round 3), 1594e5d2 (round 4) and 1594e5d2 / cd00dfea (round 5 A/B); raw captures in `docs/evidence/sched1-s3-r3/`, `docs/evidence/sched1-s3-r4/hw/` and `docs/evidence/sched1-s3-r5/`. Boards differ from the baseline rows (jetson-nano-1, pi-5-2), so the running total is not changed. Acceptance at merge rests with the owner. |
| #1104 Rust lock type (L3, this PR) | `kernel/sched/task.c`: `task_entry_trampoline` records `entry_masked` (a former padding byte; no `struct task` offset moves); task creation and `task_destroy` zero `flags`. `kernel/sched/task_sleep.c`: `task_sleep_ms` and the new `task_backoff_sleep_ms` share one body; `task_sleep_wake` sets `TASK_FLAG_SLEEP_WOKEN`. Expected delta **0**: none of it is on the timed `yield()` → `schedule()` → `switch_to` path; L3 itself leaves `schedule()`, `sched.c` and `context.S` unchanged, and the changed code runs at task entry, create/destroy and sleep/wake, which the verb does not sample | jetson-nano-2 UEFI-direct, NDIV 135 all CPUs, production images: main 776c2a82 162 / 160 ns → integration a31af45c 161 / 159 ns (boot 1), 165 / 159 ns (boot 2) | pi-5-1 production images: main 776c2a82 239 / 239 ns → integration a31af45c 236 / 236 ns (boot 1), 236 ns (boot 2) | No change beyond run-to-run spread, as expected (none of the change is on the timed path). Measured by the gauntlet orchestrator at integration (whole lock/integration branch, all components). On that branch `sched.c` also carries L2's lockdep hooks around `switch_to`, `LOCKDEP_MIGHT_SLEEP` in `yield()` and one `spin_lock_nested` (all empty with LOCKDEP=OFF, the production setting measured here), and both `context.S` files changed (L1: offsets from `task_layout.h`, objects identical to main) with the fixed `bench context`; boards differ from the baseline rows (jetson-nano-1, pi-5-2). Acceptance at merge rests with the owner. |
| #1287 PD_WITNESS (scheduler-correctness gauntlet S1, #1365) | Debug option `PD_WITNESS` (OFF in production, ON in test kernels): checks of the `preempt_disabled[]` protocol in `schedule()`, `scheduler_start`, `task_entry_trampoline`, the cooperative tick and `resched_trampoline`; C stores to the flag go through `PD_STORE`; `RACE_INJECT` points 200-209 (empty without `RACE_INJECT`). Expected delta **0**: with both options off (production) the RASPI5 and JETSON_ORIN_NANO objects are byte-identical to main fbbd0ebf except the build-stamp objects (object compare in the S1 evidence, `__LINE__` neutralised) | jetson-nano-2 UEFI-direct, production images, 3 boots per image, `bench context` 3 runs per boot, interleaved: main fbbd0ebf 160.00 ns → S1 a91613a5 160.33 ns (n=9 each, sd 1.00; boot means 161 / 160 / 160 ns) | pi-5-1 production images, same protocol: main fbbd0ebf 238.33 ns → S1 a91613a5 238.00 ns (n=9 each, sd 0.50; boot means 238 / 238 / 238 ns) | No change: +0.33 ns on Jetson (Welch t=0.71), −0.33 ns on Pi 5 (t=−1.41), within run-to-run spread, as expected from identical production objects. Measured by the gauntlet orchestrator at the round-1 head a91613a5; the object compare was run at 61e42bff and repeated at the round-3 code commit; the commits after 61e42bff change only `pd_witness.c`, `pd_witness.h` (declarations and comments; the `PD_STORE` expansion is unchanged), a definition inside `#if defined(CONFIG_RACE_INJECT)` in `sched.c`, the tests, the brace-check configuration and docs, none of which changes a production object (S1 evidence). |
| #1396 cross-CPU wake (gauntlet S0, this PR) | `smp_notify_cpu()` sends SGI_RESCHED instead of SEV on WFI-idle builds (default Pi 5 and Jetson, QEMU), counting each send in the sender's row with IRQs masked; new `SGI_RESCHED` case in `el1_irq_handler` (counts and sets `smp_wake_sgi_seen[cpu]`); the idle loop's masked pre-WFI check also tests that flag and clears it before `yield()`; `gic_acknowledge()` returns the whole IAR so a GICv2 SGI is EOId with its source CPU; `gic_send_sgi` addresses GICv3 targets by affinity; `scheduler_tick` marks its sleeper wake and policy tick for the wake-source trace (two per-CPU stores each). Expected `bench context` delta **0**: the verb's two tasks share one CPU, `smp_notify_cpu` is a no-op for the own CPU, and none of the change is on `yield()` → `schedule()` → `switch_to` | jetson-nano-2 UEFI-direct, production images, NDIV 135, means of run means (baseline 3 boots × 2 runs, round 1 2 boots × 3 runs): Step 0 baseline (fbbd0ebf) 159.8 ns → round-1 head b7a867bd 160.2 ns (runs 159-162), +0.2 %; `bench ipc same` 624.0 → 612.3 ns (610-617), -1.9 %; `bench ipc cross` p99 10 ms → 2.11-2.14 us. Round-2 head 30bfe0e1, 2 boots × 3 runs: `bench context` 159.8 → 160.7 ns (159-164), +0.5 %; `bench ipc same` 624.0 → 620.2 ns (619-622), -0.6 %; `bench ipc cross` in the table below. Round-3 head 05148502, 1 boot × 3 runs: `bench context` 161.0 ns (160-162), +0.8 %; `bench ipc same` 619.7 ns (618-621), -0.7 % | pi-5-1 production images, same method: Step 0 baseline (fbbd0ebf) 238 ns → round-1 head b7a867bd 238.0 ns (236-239), +0.0 %; `bench ipc same` 860.8 → 867.0 ns (866-868), +0.7 %; `bench ipc cross` p50 10.000 ms → 2.85 us, one 10.003 ms round trip in 6,000 (the lost wake round 2 fixes). Round-2 head 30bfe0e1, 2 boots × 3 runs: `bench context` 237.2 → 238.3 ns (238-239), +0.5 % (the raw baseline runs average 237.2, not the 238 used for round 1); `bench ipc same` 860.8 → 859.7 ns (859-860), -0.1 %; `bench ipc cross` in the table below. Round-3 head 05148502, 1 boot × 3 runs: `bench context` 237.7 ns (237-238), +0.2 %; `bench ipc same` 865.3 ns (865-866), +0.5 % | Round 1 within 2 % of the baseline on both boards (gauntlet orchestrator, 2026-12-13). Round 2 adds the flag test and clear to every idle pass and a masked counter update to every cross-CPU notify; neither is on the timed path. Acceptance at merge rests with the owner. |
| #1365 S5 lock-section rows (branch `sched/S5-l6-rows`) | `kernel/sched/ai/sched_ai.c`: the `ai_hailo` policy's `assign_cpu` posts its state to a one-slot request and returns the decision of a new `ai_hailo` worker task (#1448; only when `ai_hailo` is the active policy), places the worker itself without a post (recognised by task id), drops results of an earlier generation and serves a cached decision for at most 20 ms. A `fiq_tick` field appended to the per-CPU `struct sched_diag_cpu` (written only on `PI5_FIQ_TIMER` builds; the struct still fits its cache line); `PI5_FIQ_TIMER`-only F masking in `arch_irq_disable`/`enable` and `resched_trampoline`; `sched.c` changes in a comment only. Outside `kernel/sched/`: the Rust heap lock is IRQ-saving (#1435; since round 3 the lock-section timing is behind the `heap_stats` cargo feature, off in production images), an EL0 syscall runs with the DAIF a kernel task on its CPU runs with (#1439; since round 5: D, A and F from SPSR on every build, and I from SPSR too unless the task runs masked by design, `task_runs_masked`, when I stays masked), `irq_save` masks FIQ on `PI5_FIQ_TIMER` builds only (#1440). `bench context` exercises none of the changed paths: its two pinned `TASK_PRIORITY_HIGH` tasks `yield()` to each other on CPU 1 through `schedule()` and `switch_to`, with the default policy (not `ai_hailo`), no allocation, no syscall from EL0 and no `PI5_FIQ_TIMER` code in the image | jetson-nano-2 UEFI-direct, production images, 1000 switches per run: Step 0 baseline fbbd0ebf 159.83 ns (3 boots x 2: 161, 159, 161, 161, 158, 159; sd 1.33). Round 1 head 61ccf4ec (SLMOS.efi sha256 fd8418286d1e1dfd): 161.17 ns (2 boots x 3), +1.33 ns (+0.83 %), Welch t = 1.74. Round 2 head 657bfcf3 (sha256 b56eb010c6ec4785): **161.33 ns** (2 boots x 3: 163, 160, 161, 162, 161, 161; sd 1.03), +1.50 ns (+0.94 %), Welch t = 2.18. Both rounds measured the head above the baseline. Round 3 head 7f5768bf (code 36cfc80c; banner build 20261213092217), interleaved session 2026-12-13, NDIV 135 (1728 MHz) on all CPUs every boot, base and head alternating with two other branch heads, 3 boots x 3 runs per image: base-jet-prod fbbd0ebf (SLMOS.efi sha256 87678fa5d793e5c0) **160.00 ns** (161, 160, 160 / 160, 160, 159 / 161, 161, 158; sd 1.00; boot means 160.3, 159.7, 160.0) → S5 head **160.89 ns** (161, 160, 160 / 161, 161, 160 / 163, 162, 160; sd 1.05; boot means 160.3, 160.7, 161.7), **+0.89 ns (+0.56 %)**, Welch t = 1.84 over 9 runs per side (runs within one boot are not independent) | pi-5-1 production images, 1000 switches per run: Step 0 baseline fbbd0ebf 237.17 ns (3 boots x 2: 238, 239, 236, 237, 236, 237; sd 1.17). Round 1 head 61ccf4ec (kernel_2712.img sha256 435d56dd4e4105ed): 237.83 ns, +0.67 ns (+0.28 %), Welch t = 1.32. Round 2 head 657bfcf3 (sha256 5bbb7fc5a70117ab): **237.67 ns** (2 boots x 3: 238, 238, 238, 238, 237, 237; sd 0.52), +0.50 ns (+0.21 %), Welch t = 0.96. Round 3 head 7f5768bf (banner build 20261213092556), interleaved session 2026-12-13 as on Jetson, 3 boots x 3 runs per image: base fbbd0ebf (banner build 20261213092727) **238.33 ns** (238, 239, 238 / 239, 239, 238 / 238, 238, 238; sd 0.50) → S5 head **237.78 ns** (238, 238, 238 / 237, 239, 239 / 237, 237, 237; sd 0.83), **-0.56 ns (-0.23 %)**, Welch t = -1.71 | Round 4 (head after `7f5768bf`) changes production code only in `el0_sync_handler` (the DAIF an EL0 syscall runs with): building `make kernel` for RASPI5 and JETSON_ORIN_NANO at `7f5768bf` and at the round 4 code head in one checkout path with `__LINE__` neutralised, the only objects that differ are `exceptions.c` (one function, `el0_sync_handler`) and objects that embed build-time data (see the file), so the round 3 figures stand for the round 4 head (S5 round 4 package `evidence/objcmp-7f5768bf-vs-head.txt`). Round 5 head `1972a13d` again changes production code only in `el0_sync_handler` (a `csel` picks the masked or unmasked DAIF mask; frame 32 to 48 bytes): against `37862693`, 6 objects differ of 387 (RASPI5) and 408 (JETSON_ORIN_NANO), 5 of them build-stamp objects with identical disassembly, and `sched.c`, `task.c`, `context.S` and `syscall.c` are identical; `bench context` makes no EL0 syscall, so the round 3 figures stand for `1972a13d` (S5 round 5 package `evidence/objcmp-37862693-vs-head.txt`). The round 6 head changes comments and docs only. Pi 5, interleaved session at the round 3 head: **no difference** (-0.56 ns, below one run sd of either side; each side's boot means lie within 1.3 ns of each other and the ~18.5 ns counter step quantizes the run means to about 1 ns). Jetson, interleaved session at the round 3 head: **+0.89 ns (+0.56 %) measured**. It is within one run sd (1.00 / 1.05 ns) and Welch t = 1.84 is below 2, and the boot means overlap (base 159.7 to 160.3, head 160.3 to 161.7), so it does not separate from run-to-run spread. It is not recorded as zero either: all three Jetson sessions put the head above base (+1.33, +1.50 and +0.89 ns, the first two against a baseline from an earlier session). The figure for this row is therefore an upper estimate of about +0.9 ns (+0.6 %) on Jetson, with the changed code off the timed path; in the same session another sched-touching branch head measured +3.78 ns (t = 8.13, no boot-mean overlap) against the same base, so the session could resolve a delta of that size. Measured by the gauntlet orchestrator (round 1 2026-12-08: S5 round 1 package `hw/H3-pi5-1-ledger.txt`, `hw/H3-nano2-ledger.txt`; round 2 2026-12-08: S5 round 2 package `hw/R3R4-pi5-1.txt`, `hw/R3R4-nano2.txt`; round 3 2026-12-13: S5 round 3 package `evidence/hw-orch/nano2-ledger.tsv`, `nano2-stats.txt`, `pi51-ledger.tsv`, `pi51-stats.txt`). Pending the user's acceptance with the S5 branch |

#1396, `bench ipc cross 1000` (1000 round trips, CPU 1 and CPU 2; two
cross-CPU wakes each), Step 0 baseline fbbd0ebf against 30bfe0e1 (2 boots,
3 runs each) and 05148502 (1 boot, 3 runs). Every baseline run is listed;
the runs after the change are given as ranges per commit.

| Board | Build | Runs | p50 | p99 | Max | SGIs sent = taken |
|---|---|---|---|---|---|---|
| pi-5-1 | before, boot 1 | 2 | 10.000 ms, 10.000 ms | 10.000 ms, 10.001 ms | 10.001 ms, 10.001 ms | n/a |
| pi-5-1 | before, boot 2 | 2 | 9.999 ms, 9.999 ms | 19.999 ms, 19.999 ms | 20.001 ms, 20.001 ms | n/a |
| pi-5-1 | before, boot 3 | 2 | 9.999 ms, 9.999 ms | 19.999 ms, 19.999 ms | 19.999 ms, 20.001 ms | n/a |
| pi-5-1 | after, 30bfe0e1 | 6 | 2.851-2.852 us | 2.889 us | 2.908-4.186 us | 6 of 6 runs |
| pi-5-1 | after, 05148502 | 3 | 2.852-2.870 us | 2.889 us | 2.907-3.723 us | 3 of 3 runs |
| jetson-nano-2 | before, boot 1 | 2 | 1.664 us, 9.998 ms | 10.001 ms, 10.001 ms | 10.012 ms, 10.001 ms | n/a |
| jetson-nano-2 | before, boot 2 | 2 | 1.152 us, 1.152 us | 10.000 ms, 10.000 ms | 10.001 ms, 10.001 ms | n/a |
| jetson-nano-2 | before, boot 3 | 2 | 1.536 us, 1.152 us | 10.000 ms, 9.810 ms | 10.001 ms, 9.998 ms | n/a |
| jetson-nano-2 | after, 30bfe0e1 | 6 | 1.888 us | 1.952-2.016 us | 2.016-2.720 us | 6 of 6 runs |
| jetson-nano-2 | after, 05148502 | 3 | 1.888-1.920 us | 1.952-2.112 us | 2.016-3.456 us | 3 of 3 runs |

On Jetson the baseline median was often a round trip in which the partner's
CPU was still awake, so it needed no wake (1.152-1.664 us); after the change
the median round trip is two real wakes from WFI, 1.888-1.920 us, and the
mean falls from 0.11-5.6 ms to 1.89-1.93 us.

## Before #1394: the `schedule()` call, not a switch

Everything below was measured with the old `bench context` (one task, 99
calls to `schedule()` that returned without switching) on jetson-nano-2 and
pi-5-1, under the old wording "one round trip between two tasks". The
figures are kept as measured.

Old baseline (main dc51107c, 2026-11-14, switch gauntlet run 5 close-out,
Entry 39's files): jetson-nano-2 UEFI-direct 77.0 ns (2026-12-04), kexec
88.0 ns, pi-5-1 100.7 ns.

The old Jetson UEFI-direct baseline was the old `bench context` × 6 on 2026-12-04: run
means 81, 79, 74, 74, 76, 78 ns, mean 77.0 ns, spread 74-81 ns (per-run
min/max 32-160 ns) on 2026-12-04, jetson-nano-2, UEFI-direct, image I-jetson-prod cae637f7 (sha 6ccbc328), CPU NDIV 135 (1728 MHz, all 6 CPUs), emc 3199 MHz, gpc0clk 1020 MHz;
raw files in `~/slmos-ref/derivatives/sunset-3/P6/g/` (kexec sunset P6, cell (g) row g02). It is the
first UEFI-direct entry and starts the UEFI-direct series. The kexec
baseline, its running total and the rows below were measured on kexec
boots, the Jetson boot path until ADR 0018 (#1252), and stay as the record.

### Old running total

| Board | Old baseline | Now | Total change |
|---|---|---|---|
| Jetson UEFI-direct | 77.0 ns | 77.0 ns | 0 (baseline 2026-12-04, no row since) |
| Jetson kexec (history) | 88.0 ns | 99.0 ns | +11.0 ns (+12.5%) |
| Pi 5 | 100.7 ns | 108.7 ns | **+8.0 ns (+7.9%)** |

"Now" is the previous total plus the delta of each row, since the rows are
measured in different sessions against their own same-session "before"
(97.3 + 1.7 and 109.0 - 0.3). The #1263 row's deltas are inside the
run-to-run spread on both boards.

### Old rows

| PR | Change | Jetson kexec before → after | Pi 5 before → after | Accepted by, and why |
|---|---|---|---|---|
| #1234 fix (this PR) | Switch-in only after the previous CPU has released the task; pinned CPU id in `schedule()` (ADR 0008) | 88.0 → 97.3 ns, **+9.3 ns / +10.6%** (6 runs per side, sd 2.7 / 2.0, Welch t 6.9) | 100.7 → 109.0 ns, **+8.3 ns / +8.3%** (6 runs per side, sd 1.0 / 1.4, Welch t 11.7) | The user (John Jezl), 2026-11-14: accepted as the cost of closing the switch-in window (#1234, #1238, #1242). |
| #1263 (#1285) | One cache line per per-CPU lock and scheduler word (placement only, which is what `bench context` measures; the layout also changed where a woken task runs, see `docs/scheduler.md`, "Observed effect on where a woken task runs", and its cost was not measured): padded `SPINLOCK_ARRAY` elements, `preempt_disabled[]`, `current_task[]`, `switch_in_waiting[]`, per-CPU `sched_diag[]` struct and the others in `docs/scheduler.md` "Per-CPU data layout" | 96.83 → 98.50 ns, **+1.67 ns / +1.7%** (6 runs per side, sd 3.19 / 2.81, Welch t 1.0, ranges overlap; p50 96 and p95 128 on every run of both sides) | 107.67 → 107.33 ns, **-0.33 ns / -0.3%** (6 runs per side, sd 1.37 / 0.82, Welch t -0.5, ranges overlap; p50 111 on every run) | Accepted by the user (2026-11-16). No difference is shown on either board at this sample size. |

### Raw files for the #1234 row

Before = main dc51107c, after = `c2/switch-window-r2` 6a4cfa93 (the fix's
kernel code; later commits on the branch add only a default-off debug
option and documents). Three boots per side, alternating, two runs per
boot, 99 round trips per run.

- Jetson: branch `gauntlet-5-hw-jetson` (aa080076),
  `docs/archive/switch-gauntlet/run5-hw/closeout/`:
  `bench-context-jetson-base-B1-run1.txt`, `-B1-run2.txt`,
  `-B2-runs1-2.txt`, `-B3-runs1-2.txt`;
  `bench-context-jetson-head-H1-run1.txt`, `-H1-run2.txt`,
  `-H2-runs1-2.txt`, `-H3-runs1-2.txt`.
- Pi 5: branch `gauntlet-5-hw-pi5` (62a7bbe6), same directory:
  `bench-context-pi5-base-B1-runs1-2.txt`, `-B2-runs1-2.txt`,
  `-B3-runs1-2.txt`; `bench-context-pi5-head-H1-runs1-2.txt`,
  `-H2-runs1-2.txt`, `-H3-runs1-2.txt`.
- Summary computed from the raw files: `bench-context-summary.txt`
  (script `bench-summary.py.txt`) in the same directory on either branch.

### Raw files for the #1263 row

Before = `c2/switch-window-r2` ae1399ba (the #1266 head, per-CPU words
packed), after = `fix/percpu-cacheline` c0612fa7. Three boots per side,
alternating U1, P1, U2, P2, U3, P3 (on Pi 5 one SD round trip per swap), two
runs per boot, 99 round trips per run; both sides measured in one session
(2026-11-15). Directory `docs/archive/switch-gauntlet/run5-hw/1263-1207/`.

- Jetson: branch `gauntlet-5-hw-jetson`,
  `A-bench-context-jetson-base-U1-runs1-2.txt`, `-U2-`, `-U3-`;
  `A-bench-context-jetson-head-P1-runs1-2.txt`, `-P2-`, `-P3-`; the boots
  are `A-kexec-bench-{U-ae1399ba,P-c0612fa7}-{U,P}{1,2,3}-boot.txt`;
  summary `A-bench-context-summary-jetson.txt`.
- Pi 5: branch `gauntlet-5-hw-pi5`,
  `A-bench-context-pi5-base-U1-runs1-2.txt`, `-U2-`, `-U3-`;
  `A-bench-context-pi5-head-P1-runs1-2.txt`, `-P2-`, `-P3-`; the boots are
  `A-pi5-bench-{U-ae1399ba,P-c0612fa7}-{U,P}{1,2,3}-boot.txt`; summary
  `A-bench-context-summary-pi5.txt`.
- Script: `A-bench-summary.py.txt` on either branch.

This session's "before" (96.83 ns Jetson, 107.67 ns Pi 5) is the same
kernel as the #1234 row's "after" (97.3 ns, 109.0 ns), measured again: the
two sessions differ by 0.5 ns on Jetson and 1.3 ns on Pi 5, which is the
size of difference this bench does not resolve.

Limits of the row: the 6 runs per side come from 3 boots per side. On
Jetson the standard error of the difference is 1.74 ns, so the interval
is about -2 to +5.5 ns: no difference is shown, and a cost of up to about
5% is not excluded. The running total above adds this row's delta
although the row itself says the delta is not shown; without it the
total stays at 97.3 ns and 109.0 ns.

What the row does not measure: `bench context` switches between two tasks
on one CPU while the other CPUs idle, so it shows the cost of the padded
layout on the switch path (37 more instructions in `schedule()`, more
lines touched) but not the benefit under cross-CPU contention; that is
the R3 wake result in the pull request (109 slow finishes in 6000
iterations before, 0 in 6000 after).
