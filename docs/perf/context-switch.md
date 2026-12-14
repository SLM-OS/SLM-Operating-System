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
| Jetson UEFI-direct (jetson-nano-1) | 162.5 ns | 162.5 ns | 0 (the #1104 row measured no change on jetson-nano-2 and pi-5-1; this board not re-measured) |
| Pi 5 (pi-5-2) | 236.3 ns | 236.3 ns | 0 (the #1104 row measured no change on jetson-nano-2 and pi-5-1; this board not re-measured) |

## Rows

| PR | Change | Jetson before → after | Pi 5 before → after | Accepted by, and why |
|---|---|---|---|---|
| #1394 (this PR) | Adds the per-CPU `sched_diag[cpu].switches` counter (one increment per `switch_to` in `schedule()` and `scheduler_start`), which the new verb checks against its timed samples | no "before" exists: the new verb is introduced here, and the old verb does not run the switch path | same | The baseline above includes the increment. Accepted by the user as part of the D1-prep #1394 task (2026-12-06); the increment is one store to a CPU-local cache line already written on that path (`sched_diag[cpu].schedule`, `.picked`). |
| #1241 / #1147 (sched-1 S3) | `struct task` gains `wait_lock` (own cache line at the end, #1263), `wait_obj`, `wait_kind` and `in_transit`. Final production code (round 5): `task_block_begin` is one compare-and-swap on `state` (`casl`); `task_wake_locked` marks the task in transit, release-stores READY and runs `task_wait_quiesce` (one `dmb ish` plus a load of `wait_lock`); `add_to_cpu_queue_locked` clears `in_transit` with an unconditional release store (`add` + `stlrb`). Only the inspectors (`task_kill`, `scheduler_terminate_task`, `sched_migrate_task`) take `wait_lock`, and they back off between attempts (`task_inspect_backoff`, off the block, wake and switch paths). The `pi_mutex` fast path adds an atomic add, the quiesce and a TERMINATED check (no lock). On the `bench context` path, single-stepped under QEMU with gdb from the stamping task's `yield()` to the partner's next clock read (`docs/evidence/sched1-s3-r4/`): fbbd0ebf 444 instructions, round 3 446 (the same code on this path as the final production), and the only difference is `add_to_cpu_queue_locked`'s `add` + `stlrb`; with WORK_STEALING=ON 661 against 663, the same two. `yield`, `pick_next_task`, `pick_ready_locked`, `switch_to`, `ctx_task`, `cpu_logical_id`, `task_current`, `task_set_current` and `sched_trace_record_switch` are instruction-for-instruction the same in the QEMU_VIRT and RASPI5 images; in the RASPI5 image `schedule()` is 5 instructions longer, all inside the inlined `sched_try_steal`, which runs only when the CPU's queue is empty, never on this path. **Not delta 0**: final production costs +53.92 ns (Jetson) and +40.75 ns (Pi) per `bench ipc same` round trip (block and wake) and +1.42 ns (Jetson) and +2.42 ns (Pi) per `bench context` switch (the `in_transit` release store), against +107.5 to +145 ns per round trip for round 2's locked design | **Final production (207b0fc8), jetson-nano-2, one session, 8 alternating boots (final, base, ...), mean of 4 boot means per side, Welch t on boot means (n = 4 + 4): `bench context` 161.25 ns (161.00, 161.33, 161.33, 161.33) → 162.67 ns (163.67, 162.00, 161.67, 163.33), +1.42 ns, +0.88 %, t 2.85; `bench ipc same 1000` 621.17 ns (619.67, 623.00, 620.33, 621.67) → 675.08 ns (675.00, 675.33, 674.67, 675.33), +53.92 ns, +8.68 %, t 71.3.** History: `bench context`, round 1 (194ab2df): fbbd0ebf 159.83 ns (6 runs) → 160.17 ns, +0.21 %, Welch t 0.53. Round 2 (7d6d37bb), jetson-nano-2, interleaved base boot: `bench context` 161.2 (n=6) vs 160; `bench ipc same 1000` 728.8 ns (729, 729, 728, 731, 728, 728) vs base 621.3 (622, 621, 621), +107.5 ns, +17.3 %. Round 3 (1db0da4e, unconditional clear), jetson-nano-2, 4 interleaved boots (base, S3, base, S3), 6 run means per side: `bench context` 160.50 ns (160, 160, 159, 163, 160, 161) → 162.67 ns (165, 162, 161, 163, 163, 162), +2.17 ns, +1.35 %, Welch t 2.73 (round 3, on runs, n = 6 + 6); `bench ipc same 1000` 622.67 ns (625, 623, 621, 622, 623, 622) → 673.33 ns (674, 674, 673, 673, 673, 673), +50.67 ns, +8.14 %, Welch t 85.0 (round 3, on runs, n = 6 + 6). `pi_mutex` lock+unlock pair: 67 → 94 ns (+27). Round 4 (1594e5d2, conditional clear), jetson-nano-2, 8 alternating boots (S3, base, ...): `bench context` 160.33 ns (160.00, 160.67, 161.00, 159.67) → 161.75 ns (161.33, 162.00, 162.67, 161.00), +1.42 ns, +0.88 %, t 2.96 (round 4, boot means, n = 4 + 4); `bench ipc same 1000` 622.25 ns (622.00, 621.00, 622.67, 623.33) → 683.08 ns (683.67, 684.00, 682.00, 682.67), +60.83 ns, +9.78 %, t 89.9 (round 4, boot means, n = 4 + 4). Round 5 A/B, jetson-nano-2, one session, 8 alternating boots, (a) 1594e5d2 conditional clear against (b) cd00dfea unconditional clear: `bench context` 161.42 → 162.08 ns, +0.67 ns, t 1.89 (boot spread of (a) 1.33 ns); `bench ipc same 1000` 682.83 → 675.67 ns, −7.17 ns, t −13.4 (round 5, boot means, n = 4 + 4) | **Final production (207b0fc8), pi-5-1, one session, 8 alternating boots, same statistic: `bench context` 237.42 ns (237.67, 237.67, 237.00, 237.33) → 239.83 ns (240.00, 238.67, 240.00, 240.67), +2.42 ns, +1.02 %, t 5.39; `bench ipc same 1000` 860.00 ns (860.00, 859.67, 860.33, 860.00) → 900.75 ns (899.00, 900.67, 903.33, 900.00), +40.75 ns, +4.74 %, t 43.5.** History: `bench context`, round 1: 237.17 → 237.67 ns, +0.21 %, Welch t 0.96. Round 2, pi-5-1, interleaved base boot: `bench context` 237.2 (n=6) vs 238.3; `bench ipc same 1000` 1004.5 ns (1005, 1004, 1005, 1005, 1004, 1004) vs base 859.3 (859, 860, 859), +145.2 ns, +16.9 %. Round 3 (1db0da4e, unconditional clear), pi-5-1, 4 interleaved boots (S3, base, S3, base): `bench context` 237.83 ns (240, 237, 238, 238, 236, 238) → 240.33 ns (240, 239, 239, 241, 241, 242), +2.50 ns, +1.05 %, Welch t 3.41 (round 3, on runs, n = 6 + 6); `bench ipc same 1000` 859.83 ns (861, 860, 858, 861, 860, 859) → 899.50 ns (904, 896, 897, 904, 897, 899), +39.67 ns, +4.61 %, Welch t 25.6 (round 3, on runs, n = 6 + 6). `pi_mutex` lock+unlock pair: 82 → 112 ns (+30). Round 4 (1594e5d2, conditional clear), pi-5-1, 8 alternating boots: `bench context` 237.75 ns (236.67, 238.00, 239.00, 237.33) → 239.42 ns (238.67, 239.67, 240.00, 239.33), +1.67 ns, +0.70 %, t 2.91 (round 4, boot means, n = 4 + 4); `bench ipc same 1000` 859.75 ns (859.33, 859.00, 859.67, 861.00) → 898.50 ns (898.33, 896.67, 901.00, 898.00), +38.75 ns, +4.51 %, t 38.4 (round 4, boot means, n = 4 + 4) | Not yet accepted. Final figures: measured by the orchestrator at 207b0fc8 against fbbd0ebf on 2026-12-14 (Jetson 12:41 to 12:59Z, Pi 13:02 to 13:10Z; `kernel status` sha checked on every boot; raw captures in `docs/evidence/sched1-s3-r5/ledger/`). Jetson `bench ipc same` fell from round 4's +60.83 to +53.92 ns, matching the round-5 A/B (about −7 ns). Pi `bench ipc same` is +40.75 against round 4's +38.75 ns; that comparison crosses sessions and the A/B was run on Jetson only, so no Pi gain or loss from the form of the clear is claimed. The `bench context` rise is now supported on Pi (t 5.39) and moderately on Jetson (t 2.85); its only instruction change on the path is the `add` + `stlrb`. Cause of the round-2 cost: QEMU with `-icount shift=0` (1 instruction = 1 ns) gives `bench ipc same` 1733 (base) / 1839 (round 2) / 1803 (round 3) instructions per round trip, so round 2 added 106 instructions (+6.1 %) but about 350 A76 cycles: the cost is the four `ldaxr`/`stxr`/`stlr` lock pairs and their barriers, not instruction count. Round 3 replaces them with 2 `casl` + 2 `dmb ish` + 2 `stlr` + 2 `stlrb` per round trip (objdump of the RASPI5 images: `task_block_begin` 45 → 16 instructions, `task_wake_locked` 28 → 14). The `dmb ish` in the wake is the price of correctness (it orders the READY store before the read of `wait_lock` against an inspector that holds it; with the quiesce removed, `test_migrate_blocked_hint_vs_wake` reports a stale hint in 16 of 50 iterations in QEMU). `pi_mutex` lock+unlock pair, QEMU icount, LOCKDEP=OFF: 117 → 133 instructions (`test_pi_mutex_fast_path_cost`); on hardware +27 ns (Jetson) and +30 ns (Pi). Round 3 removes about 73 % of the round-2 block/wake cost on pi-5-1 (+145.2 → +39.7 ns) and about 53 % on jetson-nano-2 (+107.5 → +50.7 ns); what remains (the wake's full barrier and the CAS on block) is the price of the lock-free kill/migrate protocol. QEMU's `bench context` means (469 / 468 / 480) are samples quantized to its 16 ns counter tick (every sample read 464 or 480), so they cannot resolve a few instructions; the single-step trace gives the exact path (444 / 446). The `in_transit` clear: round 4 made it conditional (a load and a branch, the store only for a task in transit) to take the store-release off the `bench context` path. Round 4 then read `bench context` +1.67 ns (Pi, t 2.91) and +1.42 ns (Jetson, t 2.96), and Jetson `bench ipc same` about 10 ns above round 3, across two sessions 3.7 h apart. The round-5 A/B in one Jetson session settled it: the conditional form cost 7.17 ns per `bench ipc same` round trip (t −13.4, n = 4 + 4) and saved nothing measurable on `bench context` (+0.67 ns for the unconditional form, inside the 1.33 ns boot spread), so the final code stores unconditionally (rule set by the round-4 critic: keep the faster on `bench ipc same` unless `bench context` differs by more than its boot spread). Most of the round-3 → round-4 Jetson rise was therefore this change; the code-layout explanation in `docs/evidence/sched1-s3-r4/jetson-ipc-r3-vs-r4-note.md` is superseded for that part. Design notes: round 3 had 2 boots per side and its Welch t values (on runs, n = 6 + 6) treat runs of one boot as independent; on boot means its `bench context` t was 2.24 (Pi) and 2.60 (Jetson), n = 2 + 2, and `bench ipc same` t 75 (Pi) and 107 (Jetson). Rounds 4 and 5 use 4 boots per side and boot means. Measured by the sched-1 gauntlet orchestrator at 1db0da4e (round 3), 1594e5d2 (round 4) and 1594e5d2 / cd00dfea (round 5 A/B); raw captures in `docs/evidence/sched1-s3-r3/`, `docs/evidence/sched1-s3-r4/hw/` and `docs/evidence/sched1-s3-r5/`. Boards differ from the baseline rows (jetson-nano-1, pi-5-2), so the running total is not changed. Acceptance at merge rests with the owner. |
| #1104 Rust lock type (L3, this PR) | `kernel/sched/task.c`: `task_entry_trampoline` records `entry_masked` (a former padding byte; no `struct task` offset moves); task creation and `task_destroy` zero `flags`. `kernel/sched/task_sleep.c`: `task_sleep_ms` and the new `task_backoff_sleep_ms` share one body; `task_sleep_wake` sets `TASK_FLAG_SLEEP_WOKEN`. Expected delta **0**: none of it is on the timed `yield()` → `schedule()` → `switch_to` path; L3 itself leaves `schedule()`, `sched.c` and `context.S` unchanged, and the changed code runs at task entry, create/destroy and sleep/wake, which the verb does not sample | jetson-nano-2 UEFI-direct, NDIV 135 all CPUs, production images: main 776c2a82 162 / 160 ns → integration a31af45c 161 / 159 ns (boot 1), 165 / 159 ns (boot 2) | pi-5-1 production images: main 776c2a82 239 / 239 ns → integration a31af45c 236 / 236 ns (boot 1), 236 ns (boot 2) | No change beyond run-to-run spread, as expected (none of the change is on the timed path). Measured by the gauntlet orchestrator at integration (whole lock/integration branch, all components). On that branch `sched.c` also carries L2's lockdep hooks around `switch_to`, `LOCKDEP_MIGHT_SLEEP` in `yield()` and one `spin_lock_nested` (all empty with LOCKDEP=OFF, the production setting measured here), and both `context.S` files changed (L1: offsets from `task_layout.h`, objects identical to main) with the fixed `bench context`; boards differ from the baseline rows (jetson-nano-1, pi-5-2). Acceptance at merge rests with the owner. |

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
