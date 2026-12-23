# A killed waker must not lose the task it wakes (#1772)

Everything here was run in QEMU or read from built images on 2026-12-23, except the results
marked as board results. `fix-proof/runs.txt` has the lines of each QEMU run.

Two windows were closed. In both, a task that was killed, and then preempted by the tick,
left a wake undone.

| Window | Left behind |
|---|---|
| `task_sleep_wake()` and `pi_mutex_unlock()`: interrupts were on between making the task READY and queueing it | the task is READY on no run queue until a reboot; a mutex handed to it stays locked |
| `cpu_par.c`, `post()`: interrupts were on between taking a sleeping worker's `asleep` flag and waking it | the worker sleeps on, and no later caller wakes it, until its own 60 s sleep ends |

## Forced

The waker is held in the window for 50 ms and killed there. The three tests are part of
`make test-sched-wake`; each patch in `fix-proof/` takes one part of the fix out.

| Code | Sleeper lost | Mutex waiter lost (mutex stuck) | Worker not woken |
|---|---|---|---|
| fixed | 0 of 15 | 0 of 15 (0) | 0 of 15 |
| `revert-sleep.patch` | 15 of 15 | 0 of 15 | not run |
| `revert-mutex.patch` | 0 of 15 | 15 of 15 (15) | not run |
| `revert-post.patch` | 0 of 15 | 0 of 15 | 5 of 5 (each pass ends at the first) |

`post-window.patch` measured the third window before it was closed: the worker was out for
60 s, 2 of 2.

**Board result:** the three tests passed 20 of 20 runs each on pi-5-2 and on jetson-nano-1,
with 5bdb352b (this fix, #1692 and #1731). Captures:
[`offline-cpu-1692/series/`](../offline-cpu-1692/series/), `*-kill-tests.txt`.

## Unforced

`natural.patch`: start a threaded loop, kill its caller, look at the workers. 4 CPUs under
`CPUQuota=60%`.

| | `WORK_STEALING=ON` | `WORK_STEALING=OFF` |
|---|---|---|
| before, main e55f3228 | 11 lost in 2000 | 9 lost in 2000 |
| only the first window closed (`revert-post.patch`) | 0 lost, 4 workers out for 60 s in 12000 | not run |
| fixed | 0 lost, 0 workers out in 21000 | 0 lost, 0 workers out in 3000 |

A worker counts as out when it is not back asleep 3 s after its last loop. The version of the
patch used for "before" (`before-tests.patch`) did not look for that. Each of the four had its
`asleep` flag clear while the task was BLOCKED on the sleep queue, which is the state the
`post()` window leaves. At 4 in 12000 the 3000 rounds with `WORK_STEALING=OFF` say nothing
about this window; the 21000 with ON do (about 7 would be expected). The slowest pass of 50
rounds took 61 s without the `post()` change and 1.9 s with it.

## How long a wake masks interrupts

`masked.patch` stamps the wake where interrupts are masked, where the lock is released
(they came back on there before) and where they come back on now. QEMU ran with
`-icount shift=0`, so the figures are instructions, not time, with a step of 16.
1000 wakes per row.

| Wake | Before, mean (max) | Now, mean (max) |
|---|---|---|
| sleeper, pinned | 54 (304) | 271 (912) |
| sleeper, any CPU | 54 (336) | 895 (1920) |
| mutex waiter | 208 (1072) | 630 (1744) |
| sleeper, any CPU, policy `ai_mlp` | 57 (160) | 184933 (187952) |

With `ai_mlp`, which is not the default policy, the model picks the CPU inside the masked
stretch. That was already so for sleeps that end by deadline and for messages. No lock is held
there, and the order of the locks did not change. `ai_ppo` and `ai_xgb` also run a model
there and were not measured.

**Board result**, in microseconds, mean (longest) of 3 × 1000 wakes on pi-5-2 at 1500 MHz and
on jetson-nano-1 (`*-masked.txt` in the same folder):

| Wake | Pi 5 before | Pi 5 now | Jetson before | Jetson now |
|---|---|---|---|---|
| sleeper, pinned | 0.26 (0.30) | 0.55 (0.74) | 0.22 (0.29) | 0.47 (0.54) |
| sleeper, any CPU | 0.27 (0.31) | 0.90 (1.85) | 0.42 (0.86) | 1.29 (1.98) |
| mutex waiter | 0.30 (0.41) | 0.71 (1.20) | 0.40 (0.90) | 0.99 (2.11) |
| sleeper, any CPU, policy `ai_mlp` | 0.27 (0.30) | 40.8 (50.4) | 0.22 (0.29) | 31.3 (53.5) |

#1796 would shorten the last row: queue the task on its last CPU instead of asking the policy.

## Task-switch code

`compare.py` from [`supervisor-1686`](../supervisor-1686/README.md) compared the production
images of the base 5019728a and of d275de39, with the same operator library.
**`schedule`, `switch_to`, `yield` and the other functions of the switch path are the same on
both boards**, apart from relocated addresses (`pi-5/`, `jetson/`). `objects.txt` lists every C
object outside the tests that differs: once string positions are masked (the two source
directories have names of different length), only `task_sleep.c`, `pi_mutex.c` and `cpu_par.c`
are left. `task_sleep_wake` has 85 instructions before and after, `pi_mutex_unlock` 154 and
150, `cpu_par_for` (with `post()` inlined) 274 and 278.

| | Board | `slmos.bin` sha256 |
|---|---|---|
| before | Pi 5 | `eaad949f038ed0ffd08194089aea7a4c022254de0c27b805cbb4680f23119f40` |
| after | Pi 5 | `8ba3401e2d74139d5e5d18320ad81a94b8a3f59308a67efc41de8edc23a2bd2c` |
| before | Jetson | `8a67d26d44d2ccb93c2c2eea9ab598ab9b56ab157e1127b70c47530f63d0b882` |
| after | Jetson | `1c451116f9e76d16778242ea05fd2ee32e717645df4aefc520ce04f9bca88996` |

## Two tests that fail with and without this change

- `test_wake_in_idle_pre_wfi_window` (ARM64) needs 180 of 200 sends inside its window and does
  not get them on a loaded host. In alternation the base passed 27 of 100 and the branch 26 of
  100, at a load of 7 to 15.
- `test_pi_floor_set_on_handoff_for_remaining_waiters` (x86-64) failed once in `make test`. It
  assumes that the first of two tasks also blocks first. Alone, the base failed 3 of 4000 and
  the branch 0 of 4000.
