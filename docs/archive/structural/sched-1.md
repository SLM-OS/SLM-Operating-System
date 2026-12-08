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

(pending)

## Progress

| Component | State | Critic round | Cells passed/failed | Open fixes | Issues filed |
|---|---|---|---|---|---|
| S0 #1396 cross-CPU wake | building | - | - | - | - |
| S1 #1287 PD_WITNESS, #1284 | building | - | - | - | - |
| S2 #1216 #139 #1210 #1122 | building | - | - | - | - |
| S3 #1241 #1147 | building | - | - | - | - |
| S4 #1262 | waiting (T11) | - | - | - | - |
| S5 L6 unsafe rows | building | - | - | - | - |
| S6 #1233 #1260 #1184 | building | - | - | - | - |
| Integration | - | - | - | - | - |

## Critic rounds

(One entry per round, newest last.)

## Context-switch ledger rows

(pending)

## Integration

(pending)

## Board changes

(pending)

## Dissent

(Every point where a critic and a builder, or the integration critic and the
orchestrator, disagreed, with both positions.)
