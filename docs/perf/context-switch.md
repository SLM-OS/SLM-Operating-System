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
| #1104 Rust lock type (L3, this PR) | `kernel/sched/task.c`: `task_entry_trampoline` records `entry_masked` (a former padding byte; no `struct task` offset moves); task creation and `task_destroy` zero `flags`. `kernel/sched/task_sleep.c`: `task_sleep_ms` and the new `task_backoff_sleep_ms` share one body; `task_sleep_wake` sets `TASK_FLAG_SLEEP_WOKEN`. Expected delta **0**: none of it is on the timed `yield()` → `schedule()` → `switch_to` path; L3 itself leaves `schedule()`, `sched.c` and `context.S` unchanged, and the changed code runs at task entry, create/destroy and sleep/wake, which the verb does not sample | jetson-nano-2 UEFI-direct, NDIV 135 all CPUs, production images: main 776c2a82 162 / 160 ns → integration a31af45c 161 / 159 ns (boot 1), 165 / 159 ns (boot 2) | pi-5-1 production images: main 776c2a82 239 / 239 ns → integration a31af45c 236 / 236 ns (boot 1), 236 ns (boot 2) | No change beyond run-to-run spread, as expected (none of the change is on the timed path). Measured by the gauntlet orchestrator at integration (whole lock/integration branch, all components). On that branch `sched.c` also carries L2's lockdep hooks around `switch_to`, `LOCKDEP_MIGHT_SLEEP` in `yield()` and one `spin_lock_nested` (all empty with LOCKDEP=OFF, the production setting measured here), and both `context.S` files changed (L1: offsets from `task_layout.h`, objects identical to main) with the fixed `bench context`; boards differ from the baseline rows (jetson-nano-1, pi-5-2). Acceptance at merge rests with the owner. |
| #1365 S5 lock-section rows (branch `sched/S5-l6-rows`) | `kernel/sched/ai/sched_ai.c`: the `ai_hailo` policy's `assign_cpu` posts its state to a one-slot request and returns the decision of a new `ai_hailo` worker task (#1448; only when `ai_hailo` is the active policy), places the worker itself without a post (recognised by task id), drops results of an earlier generation and serves a cached decision for at most 20 ms. A `fiq_tick` field appended to the per-CPU `struct sched_diag_cpu` (written only on `PI5_FIQ_TIMER` builds; the struct still fits its cache line); `PI5_FIQ_TIMER`-only F masking in `arch_irq_disable`/`enable` and `resched_trampoline`; `sched.c` changes in a comment only. Outside `kernel/sched/`: the Rust heap lock is IRQ-saving (#1435; since round 3 the lock-section timing is behind the `heap_stats` cargo feature, off in production images), an EL0 syscall runs with the DAIF a kernel task on its CPU runs with (#1439; since round 5: D, A and F from SPSR on every build, and I from SPSR too unless the task runs masked by design, `task_runs_masked`, when I stays masked), `irq_save` masks FIQ on `PI5_FIQ_TIMER` builds only (#1440). `bench context` exercises none of the changed paths: its two pinned `TASK_PRIORITY_HIGH` tasks `yield()` to each other on CPU 1 through `schedule()` and `switch_to`, with the default policy (not `ai_hailo`), no allocation, no syscall from EL0 and no `PI5_FIQ_TIMER` code in the image | jetson-nano-2 UEFI-direct, production images, 1000 switches per run: Step 0 baseline fbbd0ebf 159.83 ns (3 boots x 2: 161, 159, 161, 161, 158, 159; sd 1.33). Round 1 head 61ccf4ec (SLMOS.efi sha256 fd8418286d1e1dfd): 161.17 ns (2 boots x 3), +1.33 ns (+0.83 %), Welch t = 1.74. Round 2 head 657bfcf3 (sha256 b56eb010c6ec4785): **161.33 ns** (2 boots x 3: 163, 160, 161, 162, 161, 161; sd 1.03), +1.50 ns (+0.94 %), Welch t = 2.18. Both rounds measured the head above the baseline. Round 3 head 7f5768bf (code 36cfc80c; banner build 20261213092217), interleaved session 2026-12-13, NDIV 135 (1728 MHz) on all CPUs every boot, base and head alternating with two other branch heads, 3 boots x 3 runs per image: base-jet-prod fbbd0ebf (SLMOS.efi sha256 87678fa5d793e5c0) **160.00 ns** (161, 160, 160 / 160, 160, 159 / 161, 161, 158; sd 1.00; boot means 160.3, 159.7, 160.0) → S5 head **160.89 ns** (161, 160, 160 / 161, 161, 160 / 163, 162, 160; sd 1.05; boot means 160.3, 160.7, 161.7), **+0.89 ns (+0.56 %)**, Welch t = 1.84 over 9 runs per side (runs within one boot are not independent) | pi-5-1 production images, 1000 switches per run: Step 0 baseline fbbd0ebf 237.17 ns (3 boots x 2: 238, 239, 236, 237, 236, 237; sd 1.17). Round 1 head 61ccf4ec (kernel_2712.img sha256 435d56dd4e4105ed): 237.83 ns, +0.67 ns (+0.28 %), Welch t = 1.32. Round 2 head 657bfcf3 (sha256 5bbb7fc5a70117ab): **237.67 ns** (2 boots x 3: 238, 238, 238, 238, 237, 237; sd 0.52), +0.50 ns (+0.21 %), Welch t = 0.96. Round 3 head 7f5768bf (banner build 20261213092556), interleaved session 2026-12-13 as on Jetson, 3 boots x 3 runs per image: base fbbd0ebf (banner build 20261213092727) **238.33 ns** (238, 239, 238 / 239, 239, 238 / 238, 238, 238; sd 0.50) → S5 head **237.78 ns** (238, 238, 238 / 237, 239, 239 / 237, 237, 237; sd 0.83), **-0.56 ns (-0.23 %)**, Welch t = -1.71 | Round 4 (head after `7f5768bf`) changes production code only in `el0_sync_handler` (the DAIF an EL0 syscall runs with): building `make kernel` for RASPI5 and JETSON_ORIN_NANO at `7f5768bf` and at the round 4 code head in one checkout path with `__LINE__` neutralised, the only objects that differ are `exceptions.c` (one function, `el0_sync_handler`) and objects that embed build-time data (see the file), so the round 3 figures stand for the round 4 head (S5 round 4 package `evidence/objcmp-7f5768bf-vs-head.txt`). Round 5 head `1972a13d` again changes production code only in `el0_sync_handler` (a `csel` picks the masked or unmasked DAIF mask; frame 32 to 48 bytes): against `37862693`, 6 objects differ of 387 (RASPI5) and 408 (JETSON_ORIN_NANO), 5 of them build-stamp objects with identical disassembly, and `sched.c`, `task.c`, `context.S` and `syscall.c` are identical; `bench context` makes no EL0 syscall, so the round 3 figures stand for `1972a13d` (S5 round 5 package `evidence/objcmp-37862693-vs-head.txt`). The round 6 head changes comments and docs only. Pi 5, interleaved session at the round 3 head: **no difference** (-0.56 ns, below one run sd of either side; each side's boot means lie within 1.3 ns of each other and the ~18.5 ns counter step quantizes the run means to about 1 ns). Jetson, interleaved session at the round 3 head: **+0.89 ns (+0.56 %) measured**. It is within one run sd (1.00 / 1.05 ns) and Welch t = 1.84 is below 2, and the boot means overlap (base 159.7 to 160.3, head 160.3 to 161.7), so it does not separate from run-to-run spread. It is not recorded as zero either: all three Jetson sessions put the head above base (+1.33, +1.50 and +0.89 ns, the first two against a baseline from an earlier session). The figure for this row is therefore an upper estimate of about +0.9 ns (+0.6 %) on Jetson, with the changed code off the timed path; in the same session another sched-touching branch head measured +3.78 ns (t = 8.13, no boot-mean overlap) against the same base, so the session could resolve a delta of that size. Measured by the gauntlet orchestrator (round 1 2026-12-08: S5 round 1 package `hw/H3-pi5-1-ledger.txt`, `hw/H3-nano2-ledger.txt`; round 2 2026-12-08: S5 round 2 package `hw/R3R4-pi5-1.txt`, `hw/R3R4-nano2.txt`; round 3 2026-12-13: S5 round 3 package `evidence/hw-orch/nano2-ledger.tsv`, `nano2-stats.txt`, `pi51-ledger.tsv`, `pi51-stats.txt`). Pending the user's acceptance with the S5 branch |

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
