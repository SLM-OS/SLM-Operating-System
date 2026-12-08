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
| S0 #1396 cross-CPU wake | building (head rerun) | - | - | - | - |
| S1 #1287 PD_WITNESS, #1284 | building (mutations M1-M3) | - | - | - | #1499 |
| S2 #1216 #139 #1210 #1122 | building | - | - | - | #1505 (P1) |
| S3 #1241 #1147 | delivered r1; hardware ledger + tests running | - | - | - | #1500 |
| S4 #1262 | waiting (T11) | - | - | - | - |
| S5 L6 unsafe rows | critic r1 running | 1 | - | - | #1497, #1498 |
| S6 #1233 #1260 #1184 | critic r1 running | 1 | - | - | - |
| Integration | - | - | - | - | - |

## Critic rounds

(One entry per round, newest last.)

## Context-switch ledger rows

(pending)

## Integration

(pending)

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

## Dissent

(Every point where a critic and a builder, or the integration critic and the
orchestrator, disagreed, with both positions.)
