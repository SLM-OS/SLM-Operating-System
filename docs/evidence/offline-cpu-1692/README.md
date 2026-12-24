# No task on a CPU that is not running (#1692)

Three things are recorded here: that the task-switch code did not change, which test
fails when each part of the fix is taken out, and the board series. The first two were
run in QEMU or read from built images on 2026-12-22.

## Task-switch code

`compare.py` from [`supervisor-1686`](../supervisor-1686/README.md) compared the
production images of `main` bf4ad37a (before) and of the branch at 29610197 (after),
both built from `git archive` exports with the same options, compiler and GPU operator
library. The method and its limits are described there. The branch's later commits
change nothing in `kernel/sched/` or `kernel/arch/`.

| | Board | `slmos.bin` sha256 |
|---|---|---|
| before | Jetson | `f4e18e7aca0ed637586548c2a97e04fc04e3f4f31150dbad26f3e354d085cd74` |
| after | Jetson | `609a333fdd2d9397a5cafc84b9636e568dee5829eee73bce439b56787c4fe4c4` |
| before | Pi 5 | `b8f8eddc2abaa9f3e1fe0d43ddb0dcf854cc554577e8690d3cf7999c786a07a0` |
| after | Pi 5 | `4b1bbe471e3bd4da1f2f0d7e65e68c542f4b324476815fa555339eee88be85ff` |

**Result: `schedule`, `switch_to`, `sched_finish_switch`, `yield`, the run-queue helpers
and the block and wake functions of `task.c` are the same on both boards**, apart from
branch distances, string positions and one data address: `schedule` and `scheduler_tick`
load the variable `reschedule_pending`, which moved by 64 bytes with the data of `smp.c`
(third row). The script exits with 1, because six entries differ:

| Entry | Why |
|---|---|
| `scheduler_add_task`, `scheduler_add_task_to_cpu.part.0` | changed on purpose: the check for a running CPU, and the code split into `place_task()`, `enqueue_task()` and `running_cpu_for()` |
| `panic` | changed on purpose: it marks its CPU as not running |
| data layout of `smp.c` | `cpus_online` moved in front of `cpu_boot_flag`, so `cpu_boot_flag`, `cpu_logical_map`, `cpu_stacks` and `smp_wake_trace_on` moved by up to 64 bytes. `cpu_data` and the scheduler's arrays keep their places. `cpu_id()` reads `cpu_logical_map`; an effect on timing is not excluded |
| `sched_trace_ai_record_completion`, `sched_trace_ai_record_decision` | one `adrp` each. It names the same symbol; the encoded page distance differs because the function or the data moved |

`schedule` moved by 0x2e0 bytes on the Pi 5. An effect of that placement on timing is
not excluded.

Not covered: the cost of placing or waking a task, which did change. `bench context`
does not measure it; `bench ipc` does.

## Board series

One series on pi-5-2 and jetson-nano-1 on 2026-12-23 covers #1692, #1772 and #1731
together. The image is 5bdb352b: this branch at 9736a198, #1772 at 65c4ebeb and #1731
at 3f611ce3c. "Before" is `main` 69667443. The files are in `series/`.

| Check | pi-5-2 | jetson-nano-1 |
|---|---|---|
| Cold boots (`*-boots.txt`) | 10 of 10 | 10 of 10 |
| A CPU switched off and on again, nine tests, 10 runs each (`pi-5-2-cpu-off-tests.txt`) | all pass | not run: the Jetson has no supervisor to bring the CPU back |
| #1772: a waker killed inside the window, three tests, 20 runs each (`*-kill-tests.txt`) | all pass | all pass |
| #1772: time with interrupts masked per wake (`*-masked.txt`) | measured | measured |
| `bench context`, `bench ipc`, `bench smp` (`*-before.txt`, `*-after.txt`) | measured | measured |

The figures are in the row of [`context-switch.md`](../../perf/context-switch.md). They
come from one boot per side. The files hold the parts of the console and telnet output
that belong to each check, not whole boot logs.

### Second series

`main` then took #1792 and #1793, which change `kernel_main`, `rng_init` and `dtb.c`. That
is boot code, so the full series was repeated the same day on 5ab2e260: the same three
changes on `main` 514ae3f0, with the scheduler code of 5bdb352b. The files are in
`series-2/`.

| Check | pi-5-2 | jetson-nano-1 |
|---|---|---|
| Cold boots, all with firmware-seeded entropy | 10 of 10 | 10 of 10 |
| The nine CPU-off tests, 10 runs each | all pass | not run |
| The three kill tests of #1772, 20 runs each | all pass | all pass |
| #1731: `test_set_affinity_in_transit` and `test_set_affinity_held_up` | 10 of 10 runs each | 20 of 20 runs each |
| `bench context` / `ipc same` / `ipc cross`, mean | 234.8 / 940.8 / 2934 ns | 161.7 / 689.0 / 2087 ns |
| Interrupts masked per wake of an unpinned sleeper, default policy, before → now, mean (longest now) | 0.27 → 0.90 us (1.70) | 0.42 → 1.29 us (2.05) |
| The same with `ai_mlp` | 0.24 → 40.9 us (48.6) | 0.22 → 31.3 us (52.3) |

The longer load tests were not repeated, because the scheduler code is the same.

## Fix-proof

`fix-proof/fixproof-switches.patch` adds a word of switches to a test kernel, each of
which takes out one part of the fix. `fix-proof/experiment-dead-cpus.patch` makes CPUs
really fail. Neither is part of the branch. `fix-proof/runs.txt` has the lines of each
run. The guests have 4 CPUs unless the name says otherwise. The runs named `ws-*` and
`bench` have `WORK_STEALING=ON`; all but the last three have `AI_SCHED=ON`. They were
made while the branch was being written, on d4073ffa and df77e304 (the last three on
b47721fd and 29610197), not on its final head.

| Run | Taken out | Tests that fail |
|---|---|---|
| `green-ai`, `ws-green` | nothing | none |
| `all-off`, `ws-all-off` | everything (the old behaviour) | all five placement tests: the four `test_not_running_cpu_*` and `test_cpu_that_is_off_gets_no_tasks` |
| `policy` | the running-CPU check on a policy's answer | `..._gets_no_unpinned_task`, `..._wakeups` |
| `s5`, `heur-deadline`, `heur` | the check in one scan of the heuristic | `..._gets_no_unpinned_task` (`heur` also `test_cpu_that_is_off_gets_no_tasks`) |
| `refuse-add` | the refusal of a pinned task | `..._refuses_pin`, `test_cpu_that_is_off_gets_no_tasks` |
| `migrate`, `affinity` | the refusal in `sched_migrate_task()`, `sched_set_task_affinity()` | `..._refuses_pin` |
| `ws-rebalance` | the check on the rebalancer's destination | `..._gets_no_rebalanced_task` (tasks keep moving). The older run `rebalance` passes: the test did not look for that yet |
| `wake-refused`, `wake-on` | the wake-up rules | `..._wakeups` |
| `cpu-off-flag` | the mark in `psci_cpu_off()` | `test_cpu_that_is_off_gets_no_tasks` |
| `bench` | the check in `bench context` | `test_benches_refuse_cpu_that_is_not_running` |
| `governor` | the handling of a refused governor task | `test_jet_respawn_waits_for_its_cpu` |
| [`worker`](fix-proof/worker.txt) (0bd50452) | the handling of a refused `cpu_par` worker | `test_worker_refused_by_its_cpu` |

CPUs that really do not run:

| Run | What happens | Result |
|---|---|---|
| `ws-green-2cpu` | 4-CPU kernel, 2-CPU guest | the seven tests it ran pass. It did not run the `cpu_par` suite, where tests failed on this guest because they took every configured CPU for a running one |
| [`guests`](fix-proof/guests.txt) (2026-12-23, after those tests were corrected) | 4-CPU kernel on guests with 2, 3 and 4 CPUs: the whole `cpu_par` suite and eight tests of this change | no failure. With 2 CPUs, 24 of the 41 tests are ignored, because they need three or more running CPUs; with 3 and 4, all 41 run |
| `green-2cpu`, `all-off-2cpu` | the same, before a test's choice of CPU was corrected | `test_supervisor_restarts_cpu_that_is_off` fails in both; with the old behaviour the five new tests too |
| `ws-dead-cpu` | CPU 3 starts and stops before it reports | WARN after 500 ms, 3 CPUs, all pass |
| `ws-late-cpu` | CPU 3 reports after 2.5 s | WARN, then it joins. `test_cpu_that_is_off_gets_no_tasks` fails, because the CPU count changes under it |
| `ws-fault` | CPU 3 takes a page fault | 4 to 3 CPUs, all pass |
| `exp-arm-panic` | CPU 3 calls `panic()` | 4 to 3 CPUs, all pass |
| `exp-x86-dead.qemu` | x86-64: CPU 3 gets no start-up interrupt, CPU 2 takes a page fault | WARN, 3 CPUs, then 2, all pass |
