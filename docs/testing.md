# Testing Strategy for SLM-OS

How SLM-OS is tested: the Unity framework inside the test kernel, what `make test` runs, CI, and the hardware suite runs on the lab boards. The build side of `make test` (targets, guards, timeouts) is in [`building.md`](building.md#what-make-test-runs).

---

## Unity Test Framework

SLM-OS uses a bare-metal compatible subset of the [Unity Test Framework](https://github.com/ThrowTheSwitch/Unity) for C tests.

### Test Directory Structure

```
kernel/tests/
├── unity.h            # Unity API (macros, assertions)
├── unity.c            # Unity implementation
├── test_harness.h     # Test suite declarations
├── test_harness.c     # UART output, suite runner, semihosting exit
├── fixtures/          # Local HEF fixtures (*.hef, gitignored)
└── test_*.c           # One file per suite
```

The suite list has outgrown any hand-maintained listing here.
`test_harness_run_all()` in `kernel/tests/test_harness.c` is the
source of truth for which suites run. Some suites are gated on build
flags (`ENABLE_NETWORKING`, `NET_SSHD`, `CONFIG_AI_SCHEDULER`), and
x86-64 runs a reduced set: every suite inside an
`#if !defined(PLATFORM_X86_64)` block there is skipped on x86-64. Check
those blocks before relying on x86-64 results for a subsystem.

### Available Assertions

```c
TEST_ASSERT(condition)                    /* condition is true */
TEST_ASSERT_TRUE(condition)               /* same as above */
TEST_ASSERT_FALSE(condition)              /* condition is false */
TEST_ASSERT_NULL(ptr)                     /* ptr == NULL */
TEST_ASSERT_NOT_NULL(ptr)                 /* ptr != NULL */
TEST_ASSERT_EQUAL_INT(expected, actual)
TEST_ASSERT_EQUAL_UINT64(expected, actual)
TEST_ASSERT_EQUAL_PTR(expected, actual)
TEST_ASSERT_EQUAL_HEX64(expected, actual) /* hex output on failure */
TEST_ASSERT_GREATER_OR_EQUAL(threshold, value)
```

### Writing a New Test Suite

1. Create `kernel/tests/test_<feature>.c`:

```c
#include "unity.h"
#include "../include/<headers>.h"

static void test_something_works(void)
{
    int result = function_under_test();
    TEST_ASSERT_EQUAL_INT(42, result);
}

int test_suite_feature(void)
{
    UnityBegin("Feature Tests");
    RUN_TEST(test_something_works);
    return UnityEnd();
}
```

2. Add declaration to `test_harness.h`:
```c
int test_suite_feature(void);
```

3. Add call to `test_harness_run_all()` in `test_harness.c`

4. Add source to `CMakeLists.txt`:
```cmake
set(TEST_SOURCES
    ...
    kernel/tests/test_feature.c
)
```

### Waiting for Another Task

A test that waits for a task or CPU to set a flag bounds the wait by wall
clock, with the helpers in `kernel/tests/test_wait.h`, never by a count of
`yield()` calls or loop iterations. A yield that finds nothing to run cost
2.3 us on Pi 5 with the NC axis and 0.07 to 0.13 us without it (#1193), so a
count expires about 20 times sooner once a context switch gets faster, while
the work being waited for takes as long as before. That is what failed
`test_slm_stats_live_from_second_session` in 2 of 20 Pi 5 boots (#1202).

```c
#include "test_wait.h"

TEST_ASSERT_TRUE(test_wait_flag("helper", &helper_done, TEST_WAIT_S(1)) >= 0);
long long us = test_wait_task_terminated("worker", t, TEST_WAIT_S(1));
```

`test_wait_until()` takes any condition function; `test_wait_until_v()` also
logs a value (for example a free-page count). Each returns the elapsed
microseconds, or -1 on a timeout. On a timeout the helper keeps yielding for
1 s and logs whether the condition holds 1, 10, 100 and 1000 ms after the
bound, which separates a slow helper (it holds late) from one that never
finished. Bound a wait at no less than what it needs on the slowest kernel,
rounded up, and at 1 s or more unless measured: a pass returns as soon as the
condition holds. `test_wait.h` gives the rule.

### Reading Where the Scheduler Put a Task

Under `WORK_STEALING=ON` an unpinned task added to a CPU's queue is also on
that CPU's steal deque, and any idle CPU may take it, and change its
`assigned_cpu`, before the test reads it. Masking IRQs on the test's own CPU
does not stop the other CPUs. Several scheduler tests failed this way in
QEMU `WORK_STEALING=ON` runs (#1233). A test that checks the placement of an
unpinned task reads it inside a CPU fence (`test_wait.h`):

```c
irq_flags_t flags;
bool fenced = test_cpu_fence_begin("what", TEST_WAIT_S(5), &flags);
uint32_t placed = UINT32_MAX;
if (fenced) {
    scheduler_add_task(t);
    placed = t->assigned_cpu;
    scheduler_remove_task(t);
    fenced = test_cpu_fence_end(flags);
}
TEST_ASSERT_TRUE(fenced);
TEST_ASSERT_EQUAL_UINT32(0, placed);
```

`test_cpu_fence_begin()` masks IRQs on the caller and runs a pinned,
IRQs-masked spinner on every other CPU, and returns once each one is
spinning; until `test_cpu_fence_end()` no other CPU enters `schedule()`, so
nothing can steal, run or move a queued task. Inside the window: no
`TEST_ASSERT` (an assert returns from the test and would leave the other CPUs
spinning), no yield or sleep, nothing that waits on another CPU. Record the
values and assert after the end. A task the test must keep on one CPU for
its whole life, rather than just read, is pinned instead
(`task_set_affinity()`), as `test_benchmark_context_switch` does.

Create the tasks before the fence (`task_create` allocates and may wait;
`test_cpu_fence_begin()` itself creates its spinners before it masks IRQs),
and reclaim a task that was queued and removed but never ran with
`t->state = TASK_TERMINATED; task_destroy(t);` after the fence. The older
`t->id = 0` frees the slot but leaks the 256 KB stack, and on a task another
CPU had taken it freed a slot still queued or running elsewhere (the #1213
class). `test_scheduler.c` notes each task's slot id and generation with
`unrun_note(t)` right after `task_create` and reclaims through
`reap_unrun(t, queued_on)`. It returns false, prints `[reap_unrun]` and
leaves the slot untouched if the slot no longer holds the noted task (id
or generation changed: the run-queue reaper destroyed it, or the slot was
reused), if the task ran (`switches`, `on_cpu`, state no longer
`TASK_READY`), or if it is no longer on the CPU read right after the add;
only when all of that holds does it reclaim, with `task_destroy_gen()` and
the noted generation. Each test asserts the result after the fence, so a
test whose fence stopped working fails, and does not destroy a task that
ran elsewhere or a slot the reaper already freed. `reap_unrun` cannot see
a task a thief holds mid-steal (off the queue, not yet queued or run: it
still reads as never run), so a reclaim that could race a steal also
checks, inside the fence, that the task is still on its queue right before
the remove (`test_multiple_cores_isolated`,
`test_migrate_stolen_task_no_double_queue`); `test_multiple_cores_isolated`
also requires that the remove took it off (`ready_count` one lower and the
task gone from the queue), since the walk and the remove are two steps. Isolating every other CPU is
not enough on its own: a CPU already inside a steal when it was isolated
can still take the task, so `test_multiple_cores_isolated` uses the fence
too (pinned spinners run on isolated CPUs). A test needs no fence only when
no other CPU can steal or run the task: when the task is pinned to the
caller's own CPU, which has IRQs masked. A
task pinned to another CPU can be run there at once (it is queued on that
CPU, which is notified), so `test_pinned_task_runs_on_isolated` uses the
fence too: its spinner holds that CPU. The fence is exercised only on ARM64; it compiles
on x86-64 but no x86-64 test calls it.

### Test Output Format

```
[TEST] Model Memory Tests
  [PASS] test_weight_alloc_returns_valid_pointer
  [PASS] test_allocated_memory_is_writable
  [FAIL] test_something
    FAILED at kernel/tests/test_model_mem.c:42
      Expected: 100
      Actual:   99

----------------------------------------
Tests: 3  Passed: 2  Failed: 1
```

---

## Current Testing Infrastructure

SLM-OS uses a compile-time flag `ENABLE_BOOT_TESTS` to separate test and interactive modes:

| Build | Flag | Behavior |
|-------|------|----------|
| `make kernel-test` | `ENABLE_BOOT_TESTS=ON` | Runs all tests at boot, then exits QEMU through semihosting (ARM64) or `isa-debug-exit` (x86-64); on a board it ends at the shell |
| `make kernel` | `ENABLE_BOOT_TESTS=OFF` | Boots directly to interactive shell |

### `make test` Target

`make test` is the gate for every change. Run it through a login shell, so
the ARM toolchain and `~/.cargo/bin` are on `PATH` (a non-interactive shell,
such as an agent's, does not load the profile and the build stops at once):

```bash
bash -lc 'make test'                    # QEMU ARM64
bash -lc 'make test PLATFORM=X86_64'    # QEMU x86-64
bash -lc 'make test NET_SSHD=ON'        # with the SSH suites (ARM64)
bash -lc 'make kernel-test-clean test'  # clean test-kernel rebuild
```

It runs its prerequisites (every `test:` line in the `Makefile`; PR #1487
lists them in run order, before `test-check-tools`, `check-deploy-skill`
and `check-lua-admin-usage` were added after them) and stops at the first
that fails, then boots the test kernel. [`building.md`](building.md#what-make-test-runs) has
the ordered list; in short:

1. **Host checks** (most `check-*` targets): build signatures, deploy
   configs, preemption flags, the GPU dispatch-lock print rule, the PCIe C8,
   camera I2C, EMC and Jetson entry-order guards, the cache-maintenance and
   trylock rules, and others.
2. **The test kernel** (`make kernel-test`, `build/kernel-test`), with
   `ENABLE_BOOT_TESTS=ON` and lockdep-lite on (`LOCKDEP=OFF` turns it off;
   [`lockdep.md`](lockdep.md)).
3. **Host tests**: `test-boot-entropy-host`, `test-slm-modelctl-host`, the
   host unit tests (`make host-unit-tests`, #1471, #1482; table below) and
   `test-oplib-shaders-if-nvcc`.
4. **`make runtime-test`** (ARM64 by default): the Rust runtime's host
   `cargo test`, twice, then `check-runtime-test-wiring`.
5. **Deploy- and lab-script tests** with stub boards
   (`test-jetson-uefi-deploy`, `test-jetson-uefi-net-smoke`,
   `test-jetson-uefi-loop`, `test-slm-xload`, `test-fetch-slm`), then
   `check-rust-locks`, `check-c8-guard`, `test-check-tools`,
   `check-deploy-skill`, `check-lua-admin-usage`, `check-wolfcrypt-harden`
   and `test-ssh-handshake-time`.
6. **The QEMU suite**: the test kernel boots under QEMU (4 CPUs, 1 GB, the
   `systemd-run` memory and CPU caps, `TEST_TIMEOUT` 600 s on every
   platform, the value CI uses) with virtio-net on QEMU user-mode
   networking, runs every Unity suite and exits. Output goes to
   `build/test-output.log`.

**Parallel runs.** At most `TEST_CONCURRENCY` (default 2) of these QEMU runs
execute at once on a host, counted over every worktree of the same user; the
others print `qemu-slot: all 2 QEMU test slots on this host are in use ...`
with the holders, and wait. The wait comes before `timeout` starts, so it does
not count against `TEST_TIMEOUT`. Builds and host tests are not limited.
**While a run waits, its test kernel must not be rebuilt:** QEMU boots the image
that is in the build directory when its turn comes, not the one that was there when
the run was queued. Another build in the same worktree needs another `BUILD_DIR`.
`TEST_CONCURRENCY=0` turns the limit off; a run with another value looks only
at the first `TEST_CONCURRENCY` slots, so runs that share a host should use the
same value. The slots are locks in `/tmp/slmos-qemu-slots-<uid>/`, held by the
recipe's shell and by QEMU itself (`scripts/qemu-slot.sh`), so a killed run
leaves none behind. Each QEMU start of `make test` takes its own slot (on
x86-64 also those of `test-x86-memmap`); `test-files-persist` holds one for its
six boots, and `test-sched-wake` takes one per kernel. `make run`,
`test-task-current-ri` and `test-qemu-uefi` are not limited. Do not rebuild
the test kernel in a worktree whose `make test` is waiting: QEMU starts
whatever image is there when the slot frees up.

The last line is the verdict:

```
Test Results:
=============
PASSED - All tests passed (exit code 0)
```

(`PASSED - All tests passed (isa-debug-exit code 1 = success)` on x86-64.)
The verdict (`scripts/test-verdict.sh`) needs both QEMU's pass exit code and
the suite's `[PASS] All test suites passed!` line, since QEMU exits 1 (x86-64's
pass code) when it cannot start and 0 (ARM64's) when the guest powers off.

**Time.** About 5 to 6 minutes on ARM64. In PR #1487's measurements (full
`make test` after `make kernel-test-clean`, warm caches, a shared host at
load average 1.3 to 11) ARM64 took 296.5 s on average (runs of 281.7, 339.0
and 268.7 s) and x86-64 174.1 s; a cold run with no self-test stamps took
388.3 s on ARM64 and 228.3 s on x86-64. Those runs include
`test-oplib-shaders-if-nvcc` with nvcc installed. In the reference container
a run from `git clone` took 7 min 8 s and a second run 4 min 37 s
([`building.md`](building.md#build-times)).

The ARM64 `make test` also runs `make runtime-test` (#1365 L5), the Rust
runtime's host `cargo test`, twice (`--features slm`, then
`--features slm,ai_eviction_models,weight_pager`), before the QEMU suite; a failing
runtime test fails `make test`. The host tests use their own cargo target
dir, `$(BUILD_DIR)/runtime-host-test`, not `runtime/target`, so they never
build in the kernel's target dir, and the host tests of two `make test` runs
in different `BUILD_DIR`s do not share a target dir. The kernel's own
`cargo build` still uses `runtime/target` for every build dir, so two
concurrent runs still serialize there (#941). They build at
opt-level 1 (`CARGO_PROFILE_TEST_OPT_LEVEL=1`, debug assertions and overflow
checks still on): unoptimized, the numeric suites take about two minutes per
feature set instead of about 15 s.
`make test PLATFORM=X86_64` skips them by default, since the host binaries
are identical whatever the platform; `RUNTIME_TEST=OFF` skips them and
`RUNTIME_TEST=ON` forces them. `make check-runtime-test-wiring` (part of
`make test`) checks this wiring with dry runs.
`runtime-test` is a prerequisite of `test`, so a runtime-test failure stops
`make test` before the QEMU suite runs.

The runtime tests include the tokenizer corpus (#1486,
`runtime/src/slm/tokenizer_corpus.rs`): 516 strings with llama.cpp's token
ids and pre-tokenizer chunks for Llama 3, Qwen2 and SmolLM2, from
`scripts/tools/slm-gen-tokenizer-corpus.py` (provenance in
`scripts/fixtures/slm/PROVENANCE.md`). `make runtime-test` checks every
chunk list and the Qwen2 and SmolLM2 ids; the Llama 3 ids need the
Llama-3.2-1B GGUF, whose vocabulary is not in the tree, so that one test is
ignored there and runs with `make test-tokenizer-corpus`
(`SLMOS_LLAMA3_GGUF`, default `build/slm-models/llama-3.2-1b-instruct-q4_k_m.gguf`).
Known gap the corpus cannot hold yet: plain text containing a USER_DEFINED
token name (Qwen's `<tool_call>`), which llama.cpp matches as one token and
SLM-OS splits
([#1501](https://github.com/SLM-OS/SLM-Operating-System/issues/1501)).

`runtime/src/slm/tokenizer_diff.rs` compares the encoder with the one main had
before #1744 (kept as test code): the corpus, seeded random and adversarial
UTF-8, long words, and 400 small random vocabularies; and it encodes 1 MiB
without a break to catch a quadratic step. The Llama 3 part is in
`make test-tokenizer-corpus` too. Its `report` test, ignored, prints times and
table sizes of both.

Every `make test`, on every platform, also runs the cheap host unit tests
(`make host-unit-tests`, #1470). They need only the host compiler (and
clang-tidy for the brace checker's tests), use synthetic inputs, and are
independent of `PLATFORM`:

| Target | Covers |
|--------|--------|
| `test-ga10b-bringup` | GA10B pushbuffer and QMD layout, ACR plumbing, the v7 dispatcher's trailing drain (#1345), the GPU program's `test_prog_drain_*` tests (#1371) |
| `test-ga10b-cg` | GA10B clock gating (#1543): the register table against nvgpu's groups (and, with the nvgpu trace in `~/slmos-ref`, write by write; it prints SKIP without it), enable, read-back, off, the reload after a GSP reset and a recovery with the clocks ungated on a simulated register file; `scripts/tests/test-ga10b-cg-wiring.py` checks the call sites in Jetson-only code |
| `test-vbios` | VBIOS parser (BIT, PCIR, FWSEC discovery) on a synthetic image |
| `test-nvfw` | NVIDIA firmware wrapper parser, both `bin_magic` variants and every rejection path |
| `test-bringup` | GSP-RM bring-up pure functions (sig-index, DMEMMAPPER patcher, booter layout) |
| `test-falcon` | Falcon driver on a mock BAR0, including the per-page IMEMT re-arm (kernel/CLAUDE.md) |
| `test-gsp-platform` | Jetson GSP platform shim (firmware dispatch, `dma_alloc` alignment) |
| `test-rpc` | GSP-RM RPC ring arithmetic and channel init |
| `test-event-wait` | `event_wait()` (`kernel/include/event_wait.h`, #1543), the WFE pause of the GPU completion wait, on a model of the Arm event register: a leftover event is consumed before the wait, and an interrupt or a move to another CPU before any instruction never leaves a WFE without an event stream; `scripts/tests/test-gpu-wait-wiring.py` checks that the Jetson-only `jb_relax()` calls it on builds with `SMP_NOTIFY_SGI` and spins only on the others. QEMU's WFE does not sleep, so the length of the real wait is only visible on a board (`nvgpu wait`) |
| `test-clock-governor` | the Jetson clocks of the clock governor (`kernel/sched/cpu_boost_tegra.c`, #39) against a fake BPMP and fake CPU registers: every core gets the CPU rate and one that asks for another is reported, both GPU clocks are set and one that lags is reported, the EMC goes through `emc_hold.c`, no governor without BPMP, no GPU domain without a powered GPU. The governor itself is tested in the kernel, with several fake clocks (`test_jet_*`, and `test_busy_*` for the CPU clock and busy CPUs, in `kernel/tests/test_cpu_boost.c`) |
| `test-gsp-extract` | `extract-gsp-firmware.sh` failure modes (the happy path only with `/lib/firmware/nvidia/ga107`) |
| `test-check-braces` | the brace checker itself (`scripts/check-c-braces.py`); prints `check-braces: self-test SKIP: clang-tidy not installed` without clang-tidy |
| `test-ci-apt` | `scripts/ci/apt_install.sh` (#1549): `packages.microsoft.com` sources removed in both apt formats, others kept, a stop if one is still active, the retries; an `apt-get` that hangs is stopped and retried, and a package left half installed is repaired or fails the step (#1716); also fails when a workflow or `scripts/ci` script calls apt directly |
| `test-ci-cells` | the gate on CI's build cells (#1570): the workflow's allowed-to-fail list is valid (every entry an existing cell with an issue number), `build_cell.sh` fails when the build fails and still writes its results, and `summarize.py` fails for a failed or missing cell that is not on the list and for a `build` job that did not succeed (#1619); the `qemu-test` jobs keep their written-out names and `make` arguments, and nothing in their verdict steps can skip them or swallow the exit code (#1616); each job's `--download-tries` fit its time limit (#1716); `scripts/check-el0-preempt-hook.py` reports a kernel whose `el0_irq` or `el0_fiq` does not preempt, and the build cells run it on every Pi 5 and Jetson kernel (#1673) |
| `test-verdict` | `make test`'s QEMU verdict, `scripts/test-verdict.sh` (#1616 review), against a fake QEMU: the pass exit code without the `[PASS] All test suites passed!` line fails on both platforms, the failure summary keeps the shape `make_test_quarantine.sh` reads; with `qemu-system-x86_64` installed, a real QEMU that cannot start (exit 1) fails; the Makefile hands both platforms' runs to the script, checked by whole lines so an ignored exit status fails (#1630); and `make test-task-current-ri`, run with the fake QEMU, fails when its tests did not run or were ignored (#1629) |
| `test-qemu-slot` | the host-wide limit on `make test`'s QEMU runs (`scripts/qemu-slot.sh`, `TEST_CONCURRENCY`), with a fake QEMU and its own lock directory: never more than the limit at once, the wait is outside the timeout and says so, 0 turns it off, a QEMU that outlives its recipe keeps the slot, a recipe whose `make` was killed stops waiting, bad values stop the run; and the four Makefile recipe lines that start `make test`'s QEMUs take a slot (a new one has to be added to the check) |
| `test-bcm-mailbox` | the Pi 5 firmware mailbox driver (`kernel/drivers/bcm_mailbox.c`) against a fake firmware, clock and cache (#1280): replies that are late, lost or meant for another request, two callers at once, a send side that stays full, the 8 buffers, the 1 s limit, and how long interrupts are off |
| `test-bpmp-mrq` | the Jetson BPMP request driver (`kernel/drivers/bpmp/mrq.c`) against a fake BPMP and clock (#1691): a reply that arrives after its request timed out is dropped and never taken as the answer to the next request, also when the request was only taken late or its doorbell failed; with a BPMP that never answers, one more caller waits and the later ones fail at once, temperature reads (`bpmp.c`) included; and a caller's own time limit |
| `test-camrtc` | the Jetson camera firmware (RCE) drivers (`camrtc.c`, `camrtc_ivc.c`, `camrtc_capture.c` in `kernel/drivers/camrtc/`) against a fake RCE and clock (#1874): a capture, control or mailbox reply that arrives after its request timed out is dropped and never taken as the answer to the next one; the wait for a capture covers the descriptor's own timeouts; with an RCE that never answers, one more caller waits, the later ones fail at once and the session reset ends that, for a capture only if RCE confirms that the VI channel is halted; and a CH_SETUP that RCE answered late counts as bound. `imx219.c` is not covered |
| `test-slm-trace-to-evt` | `scripts/slm-trace-to-evt.py` (#1534): SAT1 versions 1 and 2 to EVT1, models kept apart, runs of one block joined per pool, bad files refused |
| `check-evidence-scrub` | no MAC address and no `/home/<user>` path in any file under `docs/evidence/`, members of tar, zip and gzip archives included (`scripts/check-evidence-scrub.py`): the whole tree, not only changed files, tracked and new ones. Files git ignores are not seen until they are added with `git add -f`. Made-up and broadcast addresses count too. Not caught: a MAC inside a longer hex run (a DHCP client id, an EUI-64), 12 bare hex digits without `MAC` or `enx`/`wlx` in front, dotted or space-separated forms, escaped or dash-joined home paths (`-home-<user>-`), and archives inside archives; new evidence is checked for these by eye. `--fix <file>...` replaces them with `<mac>` and `~` |
| `check-slm-default-threads` | `SLM_DEFAULT_THREADS` (`kernel/include/config.h`, #1170) is 3 on the Pi 5, 1 on the Jetson and x86-64 and 4 on QEMU ARM64, expanded by the host preprocessor with each platform's define. The kernel tests only compare a session with the macro, so they pass with any value. A new measured default needs a change in the script too |
| `check-boot-fat` | only `kernel/fs/boot_fat.c` attaches a card to FatFs and mounts the volume (#802), in every file of `kernel/` that is not a test or vendored, built or not. `fat_entry.c` may remount inside its caller's session. The run-time half is `kernel/tests/test_boot_fat.c` |

The C tests compile the driver sources with the host compiler into
`$(BUILD_DIR)/host-tools`, so two `make test` runs in different `BUILD_DIR`s
don't overwrite each other's binaries; the script tests work in `mktemp`
directories. A failing one fails `make test` before the QEMU suite runs.
Each C source is compiled to its own object (`$(BUILD_DIR)/host-tools/obj/<binary>/`)
with `-MMD -MP`, so a rerun compiles only the sources that changed or that
include a changed header, and links only when an object changed; the
compiler and flags are kept in `obj/<binary>/cflags`, so changing them
rebuilds the test (the `host_c_test` template in the Makefile;
`test-boot-entropy-host` uses it too).
The group added to `make test` by #1470 (all but `test-ga10b-bringup`)
takes 14 to 23 s from a clean `build/` on a loaded host (10 to 18 s of it the
`test-check-braces` self-test) and under 1 s on a rerun with nothing
changed (measured for #1479, 2026-12-08). `test-ga10b-bringup` takes about
4.5 s even with nothing to compile: its timeout-path tests busy-poll the
real `CLOCK_MONOTONIC` until each timeout expires. CI also runs them all as their own gating job, `host-test`
(`make -k host-unit-tests`, so every failing one shows; clang-tidy is
required there, so `test-check-braces` cannot pass as SKIP).
`make check-runtime-test-wiring` checks this wiring as well.
`test-jetson-uefi-layout` is not wired in: it builds a Jetson kernel that
`make test` doesn't produce.

`make test` also runs `test-oplib-shaders` (step
`test-oplib-shaders-if-nvcc`, #1479). Its toolkit-free checks run on every
host and in CI: the missing-toolkit and version-pin stops, the extractor on a
synthetic cubin, the CPU reference against the ggml goldens, and every block
shape in the checked-in `MANIFEST.json`. The GQA HMMA kernels' shape
(`slm_gqa_hmma_dec` and `_dec_hd64` (32, 8, 1), `slm_gqa_hmma_pf` and
`_pf_hd64` (32, 4, 1)) comes from `slm_gqa_hmma.cu`
(`__launch_bounds__(32 * warps)`, the warp in `threadIdx.y`) and must equal
the `block_y` that `kernel/gpu/slm_prog.c` launches them with; the decode
kernels' row limit and output dims per CTA are compared the same way. When
nvcc is on `PATH` or at `/usr/local/cuda/bin/nvcc`, it also builds every
shader (about 40 s; with a toolkit other than the pinned 12.0 it says so and sets
`ALLOW_CUDA_MISMATCH=1`) and checks each manifest entry, block shapes
included, against the build. Without nvcc the step ends with
`real build SKIP: no nvcc ...`; CI's runners have no toolkit.

Two GPU kernels can be run lane by lane on the host, each against an exact
reference and with mutants that must fail: `make test-gqa-emu` (attention,
#1167) and `make test-mm-b1s-emu` (the one-row Q6_K matmul for large N,
#1488). Neither is part of `make test`; run the one whose kernel changed.

Three sets of CUDA kernels also run on the host, lane by lane, against an exact
reference: `make test-gqa-emu` (HMMA attention, #1167),
`make test-mm-bs16-emu` (the prefill matmuls with 16 rows per tile, #1166) and
`make test-mm-pf-emu` (those of a prompt step of up to 256 rows, #1744).
Each then checks that deliberately broken copies of the source fail, and with
nvcc that the cubin is launchable by SLM-OS. They take minutes and are not
part of `make test`: run the one whose kernel source changed. The emulation
adds in FP32 and does not model how the tensor core truncates, so it does not
replace the kernel's benchmark on the board, which repeats the same cases.

Each `check-*` target in `make test` runs its checker over the real tree
every time, and its self-test (`scripts/tests/test-check-*.sh`, and
`test-check-braces`) only when one of the self-test's inputs changed since
its last pass: the test script, the checker, any real source the test copies
as a fixture (`imx219.c` and `imx219.h` for check-imx219-session; `shell_sys.c`,
`eth_rtl8169.c` and `main.c` for check-c8-guard; `kernel/include` headers for
check-trylock-strong; the allowlist for check-rust-locks) and the tools it
calls (path and version). A pass writes a stamp under
`$(BUILD_DIR)/test-stamps` (kept by `make kernel-test-clean`); a failure
writes none, so it runs again. Each target prints
`<name>: self-test passed` or
`<name>: self-test skipped, inputs unchanged since its last pass`, then any
`SKIP:` line the self-test printed on its last pass.
`make test SELFTESTS=all` runs every self-test regardless. CI starts from a
fresh checkout, so it runs them all.

Three of these guard the developer path rather than kernel code.
`check-deploy-skill` fails when `.claude/skills/deploy-and-test/SKILL.md`
is missing any marker of SLM-OS's own skill (its header, the Jetson
UEFI-direct deploy script and session image, the #1329 and #976 rules, the
`files.lfs` rule, custody, the release fingerprint, `sdwire_hash`,
`power_read`) or contains labctl's generic skill text: labctl's installer
replaced the file once (Embedded-Lab-Control#106), and the fix is
`git checkout -- .claude/skills/deploy-and-test/SKILL.md`.
`check-lua-admin-usage` (#1483) reads the admin-only binding names from
`slm_lib_admin[]` in `kernel/src/lua_slm.c` and fails on any
`lua /mnt/files/<script>.lua` in `scripts/`, `kernel/src/`, `docs/` or
`CMakeLists.txt` whose script calls one without testing for it first; such a
script is shown as `lua-admin`. `test-check-tools` (#1484) has no tree run: it
is the self-test of `scripts/check-tools.sh`, the body of `make check-tools`,
run against stub PATHs, `make check-tools` itself included, to check that a
missing required tool fails with its name and an optional one only warns.
`check-wolfcrypt-harden` (#1559) compiles `kernel/lib/wolfcrypt/slmos_harden.h`
with libwolfcrypt's include path and `WOLFSSL_USER_SETTINGS`, as a NET_SSHD=ON
build does, and fails on any `#error` in it: `WC_NO_HARDEN`,
`WC_NO_CACHE_RESISTANT`, `WC_NO_RNG` or `CUSTOM_RAND_GENERATE_BLOCK` defined;
`WOLFSSL_AES_TOUCH_LINES`, `TFM_TIMING_RESISTANT`, `ECC_TIMING_RESISTANT`,
`WC_RSA_BLINDING`, `HAVE_HASHDRBG` or the seed hook missing; `WC_CACHE_LINE_SZ`
not 64; `SLMOS_AES_TABLE_ALIGN` set from outside `aes.c`
([`security.md`](security.md#timing-and-side-channel-hardening)). A
missing or broken compiler exits 2 with "the check did not run". Its
self-test feeds it the settings from before #1559 and one mutated
`user_settings.h` per requirement, and checks the script's `--elf` mode
(which every NET_SSHD=ON link runs on `slmos.elf`: the AES tables must start
on 64-byte lines) on fixtures: aligned, `Te` misaligned, `Te` aligned with
`Td` misaligned, and no `Te`. In NET_SSHD=ON test
kernels, the `wolf_aes_gcm` suite (`kernel/tests/test_wolf_aes_gcm.c`) runs
NIST GCM known answers and an SP 800-38A CBC decrypt known answer (the
decrypt tables) through the hardened AES and prints an
`[AES-GCM bench]` encrypt rate. `test-ssh-handshake-time` runs
`scripts/ssh-handshake-time.sh` (the SSH login timer for the boards) against
stub `ssh` and `sshpass`: phase times and median, a non-ed25519 host key, a
fingerprint mismatch, no prompt, no `SSHPASS`.

**The SLM decoder's NEON kernels (#1544)** are tested in three places:

- The boot tests (`rust_run_tests`, ARM64) compare each kernel with its scalar
  reference bit for bit: random rows, unaligned weights, 1 block to 1,536
  elements, zero, subnormal, huge, infinite and NaN scales, extreme weights and
  activations, all 65,536 FP16 patterns one way and every FP32 exponent with
  the rounding cases the other way. Each prints
  `NEON self-test: N compared (at least N expected), 0 mismatches` and fails on
  fewer comparisons than expected.
- `make runtime-test` checks the scalar references, the dispatch by weight type
  and the error bounds on the host.
- `check-neon-kernels` (ARM64 `make test`) disassembles the test kernel. In
  each kernel's loop it requires the expected vector instructions and a vector
  load, and rejects a byte load or store, a stack access or a call. That is how
  the kernels were slow before: the results were right, so no other test could
  see it. `python3 scripts/check-neon-kernels.py <slmos.elf>` checks any other
  ARM64 image.

**The forward pass on several CPUs (#1170)** is tested in three places:

- `test_suite_cpu_par` (`kernel/tests/test_cpu_par.c`, ARM64 and x86-64) tests
  the worker pool: every item once for any split, callers on any CPU, workers
  that are slow, preempted, killed, terminated or on a CPU that stops (the last
  is simulated: the task masks IRQs and spins), and a caller that is terminated
  in begin, in a loop, while it creates a worker, and in end. `slm unload` must
  keep a model's pages while a terminated caller's worker is in a chunk, and the
  rest of a terminated caller's loop must not be done. One
  test kills a real prompt by force (#1641) while its workers are held inside a
  forward step: another session's prompt must run, and the unload must wait.
  It then runs the first 4 steps of the small golden model and compares every
  logit bit for bit with one thread, also while its workers are killed, and
  stops and kills threaded prompts. These runs split the ops down to single
  rows and heads; one more, of 2 steps, uses the real 16 KiB per chunk, which
  gives the larger matrices of this model 56 to 113 rows per chunk and a shorter
  last one. Its `cpu_par:` WARN lines are expected. Except for the test that
  runs both wait modes, the tests use the mode that is set, spin by default.
  To run them with WFE on a board, use `slm threads wait wfe` and then `ktest`
  in the test kernel's shell, with at most 16 names per call
  ([a Jetson run](evidence/cpu-par-1170/jetson/README.md)).
- `test_workers_on_cpus_that_stop` really stops CPUs 1 to 3, each with a worker
  in the middle of a loop: a page fault, a breakpoint (which ends in `panic()`)
  and the stack-overflow panic inside `schedule()`. They stay stopped, so it is
  only in `FAULT_DUMP_SELFTEST=ON` kernels and runs alone, on ARM64 and x86-64:
  `make test FAULT_DUMP_SELFTEST=ON TEST_FILTER=test_workers_on_cpus_that_stop`.
  No CI job runs this test, so it is a manual check: run it on both
  architectures after a change to `cpu_par.c`, `fault_dump.c` or an exception
  or panic path.
- `make runtime-test` splits each op, and the golden model, over 1 to 9 real
  threads, again bit for bit: down to single rows, and with several rows per
  chunk and a shorter last chunk. Attention is split with 3, 4 and 8 query heads
  per KV head. In a group of 4, three heads go through the 3-head kernel and one
  alone, or all four go one at a time, depending on the number of threads. That
  the two NEON kernels agree follows from their ARM64 self-tests, which compare
  each with the same scalar functions bit for bit (`kv_attn_neon_self_test`,
  `fp16_neon_self_test`).

The host tests for `scripts/jetson-uefi-deploy.sh` and
`scripts/tests/jetson-uefi-net-smoke.sh` run them with stub ssh and board
commands, so the waits a real board needs are set near zero there through
environment variables the scripts default to the real values:
`SSH_CMD_WAIT` (3 s) and `SSH_EXIT_WAIT` (1 s) in the net smoke test,
`JUD_ESP_TICK` (one step of the `ESP_WAIT_SECS` wait, 1 s) and
`JUD_REBOOT_DELAY` (1 s) in the deploy script. The two `JUD_` ones are read
on the board side, which ssh does not pass the environment to, so a real
deploy always uses 1 s. Each test checks that the defaults are unchanged.

### CI

One GitHub Actions workflow, `.github/workflows/build-matrix.yml`, runs on
every pull request to `main`, nightly at 11:17 UTC and on demand
([`building.md`](building.md#ci) has the detail):

| Job | Runs | Gates the PR |
|---|---|---|
| `build` (one per cell, from `scripts/ci/build_matrix.py`) | every platform's kernel, test kernel and production kernel with `LOCKDEP=ON PD_WITNESS=ON` (`debug-checks`, #1701), the QEMU ARM64 test kernel as a Debug build (`test-kernel-Debug`), the x86-64 kexec variants, the "wide" configurations, each build option flipped one at a time | **Yes**, except the cells on the workflow's `ALLOWED_TO_FAIL` list, whose checks are named `<cell> (allowed to fail)` |
| `summary` | lists every cell's result and new warnings; fails if a cell that is not on the list failed or left no result | **Yes** |
| `qemu-test-default` | `make test` on QEMU ARM64 with `TEST_TIMEOUT=600`, runtime host tests included | **Yes** |
| `qemu-test-NET_SSHD=ON` | the same with `NET_SSHD=ON` and `RUNTIME_TEST=OFF` (the SSH suites) | **Yes** |
| `qemu-test-steal-races` | the same with `STEAL_RACES=ON` (the forced-window race tests, "Forced-window race tests" below) | **Yes** |
| `qemu-test-board-config` | the same with `AI_SCHED=ON WORK_STEALING=ON` and `RUNTIME_TEST=OFF` (the scheduler options both boards ship, #1702) | **Yes** |
| `qemu-test-el0-preempt` | only the EL0 preemption tests, with `SECONDARY_PREEMPT=ON`, the boards' preemption path ("Preemption of EL0 code" below, #1673) | **Yes** |
| `qemu-test-X86_64` | `make test PLATFORM=X86_64` on QEMU x86-64 (GRUB ISO, `isa-debug-exit`) with `TEST_TIMEOUT=600`, `make test-x86-memmap` included (#1616) | **Yes** |
| `test-sched-wake-QEMU_VIRT`, `test-sched-wake-X86_64` | `make test-sched-wake` ("Cross-CPU Wake Tests" below) and `make test-fault-dump` ("Fault Dumps"); the X86_64 job also `make test-x86-memmap` | **Yes** |
| `host-test` | `make -k host-unit-tests` | **Yes** |

Every `qemu-test` job goes through `scripts/ci/make_test_quarantine.sh`,
whose quarantine list is empty, so any failing test fails the job. Each
job's check name is the `id` written in the workflow's matrix, so it stays
the same when other entries change and can be made a required check
(`main` requires all six `qemu-test` jobs, `qemu-test-board-config` and
`qemu-test-el0-preempt` since 2026-12-25, as well as `summary`, `host-test` and
the two `test-sched-wake` jobs). CI does not run any hardware; a pull
request into a branch other than `main` gets no CI run unless one is
dispatched by hand. The local sweep of every target and both QEMU suites is the `/ci` command
(`.claude/commands/ci.md`).

### Hardware suite runs

The test kernel also runs on the boards: built with `make kernel-test
PLATFORM=...` and deployed like a normal kernel (the `/deploy-and-test`
skill; on the Jetson `scripts/jetson-uefi-deploy.sh` and
`scripts/jetson-uefi-loop.sh` for repeated boots). It ends at the
shell instead of exiting, and the capture is read with
`scripts/hw-suite/classify.sh` against the known-failures list (below).
The networking smoke test of a normal Jetson image
(`scripts/tests/jetson-uefi-net-smoke.sh`) is described in
[`lab-operations.md`](lab-operations.md#jetson-networking-smoke-test).

### `make shell` Target

For interactive use, `make shell` boots directly to the shell without running tests:

```bash
make shell
```

The shell is immediately available:
```
SLM-OS Debug Shell
Type 'help' for available commands.

slmos> help
slmos> mem
slmos> tasks
```

Exit QEMU with `Ctrl-A X`.

### Build Directories

Tests use a separate build directory to avoid conflicts:

| Target | Build Directory | Notes |
|--------|-----------------|-------|
| `make kernel` | `build/kernel` | Interactive shell kernel |
| `make kernel-test` | `build/kernel-test` | Test kernel with ENABLE_BOOT_TESTS |

### Test Result Detection

Tests use consistent markers for pass/fail detection:

| Marker | Meaning |
|--------|---------|
| `[PASS]` | Individual test passed |
| `[FAIL]` | Individual test failed |
| `[PASS] All test suites passed!` | All tests completed successfully |
| Exit code 0 / 1 | ARM64: semihosting exit, success / failure |
| `isa-debug-exit` code 1 | x86-64: success (QEMU reports `(value << 1) | 1`) |

The Makefile uses the exit code first, then the output: a `KERNEL PANIC`
line reports `CRASHED`, any `[FAIL]` line `FAILED`, and no exit within
`TEST_TIMEOUT` `TIMEOUT`.

### Known Failures on Hardware

On hardware the suite does not yet end with zero failures. Each test that is
known to fail is listed, with the issue that owns it, in one file per
platform under `scripts/hw-suite/`, and `scripts/hw-suite/classify.sh <list>
<capture>...` classifies saved suite captures against it:

| File | Platform | Entries |
|------|----------|-------|
| `known-failures-jetson.txt` | Jetson, UEFI-direct (its only boot path, #1252) | 13 tests and 1 `check:` line: the GPU stub and capability tests (#1270, #1271), the help-table tests (#1268, #1269), `test_timer_irq_is_physical` (#1267), `test_slm_uptime_us` (#1124, only in its window), and three network tests: `test_net_driver_registered` (#1340), `test_net_init_live` (#1384) and `test_net_shutdown_clears_in_tree_listeners` (#1383) |
| `known-failures-pi5-1109.txt` | Pi 5 | 3 tests (#1267, #1268, #1269) and 1 `check:` line, whether or not the SD card probes |

The file is the authority; its header comment still says 11 tests (12 in
the window), and #1383 and #1384 are closed though their entries remain
(#1519). A suite run at `fbbd0ebf` had 10 Jetson failures the list does not
name (#1506), and `classify.sh` misses a failure that prints no `[FAIL]`
line (#1463). `classify.sh` exits 0 when every failure in the captures is
listed, 1 when one is not, and 2 on an entry with no issue number.

The Jetson list's `test_net_driver_registered` entry (#1340) is expected to
fail only on jetson-nano-1, on a boot where the RJ45 cold bring-up stops at
MSI (`pcie-c8: cold bring-up stopped at msi ... rc=-35`); on
jetson-nano-2 it passes (#1347). `classify.sh` has no per-board entries, so
it accepts that failure on either board: a failure outside that condition
is read by hand.

### Network Requirement (#1347)

On every board with a NIC the suite requires two things, checked by
`test_suite_net_require` (`kernel/tests/test_net_require.c`), which runs
right after `test_suite_net`:

- `test_net_require_dhcp_bound`: at least one interface reaches a DHCP
  bind (non-zero address) within 20 s. It prints one
  `[net-require] <if>: link .., dhcp .., inet ..` line per interface.
- `test_net_require_loopback_tcp_round_trip`: a 1460-byte TCP echo over
  127.0.0.1 through lwIP's loopback interface, printed as
  `[net-require] loopback: connected=.. echoed=.. got=.. match=..`.

A skip is allowed only with a named reason. The code has two:

- `no NIC driver on this platform`: a build with no network driver
  registered.
- `NIC present, no link at init: no carrier (cable or switch port)`:
  `net_init()` returned `NET_E_LINK_DOWN`, which it does only when every
  driver that failed reported no link at init
  (`net_init_failure_code()`, checked by `test_net_init_failure_code`).
  The MACB driver returns it when PHY auto-negotiation times out. In
  that case `test_net_init_live` and the DHCP requirement skip by this
  name, and the loopback round trip still runs on the stack alone: lwIP
  and its loopback interface are up even when no NIC attached
  (`net_stack_initialized()`), and the test drives the loopback
  interface itself, printing
  `[net-require] loopback: no NIC link, round trip on the stack alone`.
  pi-5-1 has been in this state since at least 2026-12-06: its
  production kernel logs `PHY auto-negotiate timed out — no link` too
  (#1393).

pi-5-2 has a carrier but failed the DHCP requirement in PR #1496's suite
boot (2026-12-08): `eth0` had bound a lease earlier in the run, yet
`[net-require] eth0: link up, dhcp off, inet 10.0.2.15` showed the
placeholder address and no bind came within 20 s; the cause was not
established ([`evidence/pi5-2-armstub/suite-boot-2026-12-08.txt`](evidence/pi5-2-armstub/suite-boot-2026-12-08.txt)).

Any other `net_init()` failure on a board that has a NIC driver fails
these tests and `test_net_init_live`, with the driver error in the
message. `test_net_init_live` then waits up to 10 s for some interface to
report a link (a Jetson eth0 carrier comes about 3 s after the RTL8168
opens) and fails by name if none does. The live tests after it skip only
with a named reason (`NET_NOT_UP_SKIP` in `kernel/tests/test_net_skip.h`,
"network not up: see test_net_init_live", used by `test_net.c`,
`test_net_link.c` and `test_bulk_xfer.c`). Before #1347 that failure was
printed as the skip "network not initialized", and every live network
test after it was skipped.

On Jetson that hidden failure came from `test_suite_pcie_tegra_cold`. Its
mock-ops cold runs and mock power-off rewrote the real C8 driver's state
(powered and link-up cleared, generation advanced) while the RTL8168
stayed up, so `rtl8169_drv_init_locked` was refused by
`tegra_pcie_c8_access_begin`. The suite now saves the C8 state with
`tegra_pcie_c8_test_save()` before its first test and puts it back with
`tegra_pcie_c8_test_restore()` after its last. A
failed restore is counted as a suite failure.

`test_slm_uptime_us` fails only when it runs 36 to 72 minutes after power-on
(and in every later second half of a 71.6-minute cycle): Lua is built with
`LUA_32BITS`, so `slm.uptime_us()` wraps (#1124).

Tests whose expected state depends on the boot path branch on it instead of
assuming one boot's state (#1231): a Jetson boots UEFI-direct, while QEMU,
Pi 5 and x86-64 load the kernel directly. `kernel/tests/test_boot_path.h`'s
`boot_expects_cold_channel()` is true on a Jetson UEFI-direct boot, where
the cold GPU channel with the operator library attached must be up
(`slm_prog_available()` is 1, and `slm launch` with `--gpu auto` or
`--gpu on` must build a GPU program: path `program`, banner
`backend=GPU program(`, rc 0). The two `slm launch` tests load
`build_program_test_fixture` (#1327, `runtime/src/slm/registry.rs`), the
smallest model a program can be built from: one block, hidden and
intermediate 256, two heads of 128 on one KV head, vocab 256, Q4_K with a
Q6_K `ffn_down`, zero weights, 284,000 bytes (it prints
`[slm-launch-fixture] program fixture: <n> bytes`). The prompt-path tests
keep the `cli` fixture (hidden 16), which no program can be built from.
Each launch test prints its path as `[slm-launch-path] <test>: rc=...
path=... banner=... note=...`.
On every other boot (QEMU, Pi 5, x86-64) it is false and the tests assert the
no-channel state. The
Jetson UEFI-direct suite therefore needs a test kernel built with the
operator library's SASS (nvcc, `make oplib-shaders`). Without it the cold
bring-up stops at MNIST and those tests fail with `SLM_PROG_WHY_NO_SASS`.
`test_boot_models.c` asserts the real `/boot/models` mount after a UEFI-direct
boot that read models. It saves the boot's model table and mount before its
fixtures replace them and restores both afterwards, so the shell keeps its
`/boot/models` after a suite run. `slm_prog_backend_set_none()` turns off
every slm_prog backend, the cold channel included, so the "no channel" error
path is tested on every boot.

Suites that must not touch the board's boot media turn on
`boot_media_test_set_no_device()` around their tests (`kernel/include/boot_media.h`);
`boot_media_acquire()` then returns only a device installed with
`boot_media_test_set_device()`. The blob_autoload suite does this (#1274), so
its tests use RAM disks and never the real SD card.

Each entry is `<test name><TAB>#<issue>`. A `check:<text><TAB>#<issue>` entry
names a `[FAIL]` line that a listed test prints as a sub-check; it is not a
test and is not counted. An entry without an issue number is rejected, and an
entry is removed when its issue closes.

`scripts/hw-suite/classify.sh <list> <capture>...` reads saved suite captures
and prints, per capture, the failing tests per issue, any failing test that is
not in the list, and listed tests that did not fail. It exits 1 when a capture
has a failure that is not in the list.

### Running Selected Tests (Filter and Repeat)

A boot-test kernel can run only some tests, many times. The filter is a
comma-separated list of exact `RUN_TEST` names (letters, digits and `_`, at
most 16 names of at most 95 characters); the repeat count is the number of
passes over those names, 1 to 1000000 (default 1). Each pass enters the
suites that hold the named tests in the usual suite order and runs each named
test once, so `a,b` with repeat 3 runs `a b a b a b`. Tests that are not
named are skipped without output; the Rust FFI tests are skipped.

The filter comes from the first of these that is set:

| Source | Syntax | Notes |
|--------|--------|-------|
| Kernel command line (`/chosen/bootargs`, ARM64) | `slmos.test=<a,b> slmos.test_repeat=<N>` | Pi 5 `cmdline.txt`. Tokens may sit anywhere in the line. On QEMU ARM64, `-append "slmos.test=..."` on a hand-run QEMU command line: QEMU writes it into its DTB, which the kernel copies from address 0 since #1788 (`source=cmdline`); `make test` passes no `-append`. x86-64 reads no command line: use the build-time filter there. |
| Build time | `make kernel-test TEST_FILTER=<a,b> TEST_REPEAT=<N>` (also `make test ...`) | Baked into the image; used when the command line has no `slmos.test=`. The flags are part of the build signature, so a later build without them re-configures and drops the filter. |
| Shell of a boot-test kernel | `ktest <a,b> [N]` | After the boot run has finished (hardware only; QEMU exits after the run). |

A filtered run prints, in place of the per-suite `[TEST]` headers and
counts:

```
[FILTER] tests=test_preempt_flag_follows_migrated_task repeat=50 source=cmdline index=2879
  [ITER 1/50]  [PASS] test_preempt_flag_follows_migrated_task (41210 us)
  ...
  [ITER 50/50]  [PASS] test_preempt_flag_follows_migrated_task (40877 us)

[FILTER] Summary
[FILTER] [PASS] test_preempt_flag_follows_migrated_task: runs=50 passed=50 failed=0 ignored=0 us min=... avg=... max=...

========================================
Test Suite Summary
========================================
[PASS] All test suites passed!
```

One `[ITER k/N]` line is printed when each run of a test finishes, with its
result and elapsed time (generic timer counter on ARM64, TSC on x86-64). A
fault inside run k therefore shows `[ITER k-1/N]` as the last line before the
dump. Assertion messages print as usual above the iteration line. A name
that never ran (a typo, or a test compiled out on this platform) is a
`[FAIL] ... not found (0 runs)` line and counts as a failure; an unparseable
filter fails the run before any test (`[FILTER] [FAIL] ... unparseable`).
With no filter, the output is unchanged.

Suite selection uses an index from test name to suite, generated at build
time from the `RUN_TEST` lists by `scripts/gen-test-index.py`
(`build/kernel-test/generated/test_index_gen.c`). A name missing from the
index makes the run enter every suite (slower, still correct) and says so.
Suite code outside `RUN_TEST` (setup lines, `migrate_spin_cleanup()` at the
end of the scheduler suite) runs once per pass in the selected suites.

**How each hardware boot path passes it.** Jetson cannot pass a command
line without changing the board: its only boot path, UEFI-direct, boots
`SLMOS.efi` with the firmware's device tree. Use the build-time filter
there, and on Pi 5 too unless the card's `cmdline.txt` is to be edited:

```bash
# Jetson (UEFI-direct): build (plus any flags the image needs, such as the
# operator library); deploy build/kernel-test/slmos.bin with
# scripts/jetson-uefi-deploy.sh and boot with BootNext as usual.
make kernel-test PLATFORM=JETSON_ORIN_NANO \
    TEST_FILTER=test_checkerboard_fragmentation,test_exhaustion_recovery TEST_REPEAT=100

# Pi 5: the same build-time flags (deploy the test image as kernel_2712.img
# and kernel8.img), or leave the image unfiltered and append to the single
# line of cmdline.txt on the boot partition:
#   slmos.test=test_preempt_flag_follows_migrated_task slmos.test_repeat=200
make kernel-test PLATFORM=RASPI5 \
    TEST_FILTER=test_preempt_flag_follows_migrated_task TEST_REPEAT=200
```

The banner line `[FILTER] tests=... repeat=... source=build|cmdline|shell`
records which filter the kernel ran. In QEMU:

```bash
make test TEST_FILTER=test_preempt_flag_follows_migrated_task TEST_REPEAT=50
make test TEST_TIMEOUT=1200 TEST_FILTER=... TEST_REPEAT=...   # long runs
```

**Race-forcing targets are manual.** `make test-task-current-ri` (ARM64;
#1262, #1505, #1512) builds the test kernel with `RACE_INJECT=ON
WORK_STEALING=ON SWO_DIAG=ON` and runs the five `task_current()` / sleep
queue forcing tests 20 times each (`TASK_CURRENT_RI_REPEAT`); the log is
`build/test-task-current-ri.log`. A test that fails, is ignored or never runs
fails the target (#1629). Neither `make test` nor the
CI skill runs it, and the same tests in the default suite hold no window
open, so they do not exercise the race: run it by hand after changes to
`task_current()`, the sleep queue or task exit.

The #1512 sleep-queue tests that need no injection run in the default
suite (boot-test kernels): `test_task_exit_leaves_sleep_queue`,
`test_destroyed_sleeper_leaves_sleep_queue`,
`test_sleep_wake_skips_terminated_sleeper`,
`test_destroyed_linked_task_leaves_sleep_queue` and
`test_sleep_wake_skips_terminated_linked_task`. Two more run only under
`make test-task-current-ri`: `test_sleep_queue_slot_reuse_after_misread`
(the #1262 chain) and `test_wake_in_flight_skips_exited_task` (a waker
holding an exited task, point 501).

**Deviation from a boot argument (switch gauntlet run 5).** Run 5's brief
asked for a filter passed as a kernel command line or boot argument on all
three hardware paths. The command-line source exists and Pi 5 can use it
(`cmdline.txt`), but the Jetson boot paths of the time (kexec, removed
since in ADR 0018, and UEFI-direct) could not carry it without changing
the board (the installed kexec helper and the ESP boot entry), which run
5's rules forbid, so Jetson uses the build-time filter instead. The
command-line parser is covered by `kernel/tests/test_test_filter.c`; it has
not been exercised on hardware by run 5's C1.

### Forced-window race tests (`STEAL_RACES=ON`, #1365)

`kernel/tests/test_steal_races.c` holds four work-stealing race tests:
`test_steal_aba_recycled_slot` (#139), `test_steal_midswitch_outgoing_task`
(#1216), `test_pi_mutex_waiter_steal` (#1122) and
`test_task_current_migration` (#1505). They need `WORK_STEALING=ON` and
are skipped without it. On x86-64 the platform default is on, so plain `make test` builds them;
on QEMU ARM64 only `make test WORK_STEALING=ON` builds them.

In a plain `make test` they run as short natural-rate stress. The forced
configuration holds the racing windows open with delay points
(`RACE_INJECT=ON`, `kernel/include/race_inject.h`, S2 points 301, 302, 310
and 320 in `kernel/include/steal_race.h`) and adds the switch-in
generation/owner check (`SWITCH_CHECK=ON`):

```bash
make test-steal-races                    # ARM64, own build dir build/steal-races
make test-steal-races PLATFORM=X86_64    # x86-64, where every CPU takes ticks
make test STEAL_RACES=ON STEAL_RACE_REPEAT=350   # same, in build/, more repeats
```

`STEAL_RACES=ON` sets `WORK_STEALING=ON RACE_INJECT=ON SWITCH_CHECK=ON
RUNTIME_TEST=OFF`, filters to the four tests and
`test_stress_mixed_priorities` (`kernel/tests/test_scheduler.c`), and repeats each
`STEAL_RACE_REPEAT` times (default 20). The fifth test is not a stealing race. It is
there because this build has `RACE_INJECT=ON`, which holds its CRITICAL task between
the switch-in and its record for two tick periods, so the tick race of #1515 is
forced on every PR. `make test-steal-races` builds in
`build/steal-races`, so the cached `RACE_INJECT`/`SWITCH_CHECK` options do
not leak into `build/kernel-test`. CI runs it as the `qemu-test-steal-races`
row of the qemu-test job (ARM64).

What each configuration detects, measured on the scheduler-gauntlet S2
mutants (the switch-in `on_cpu` check in `pick_ready_locked` bypassed; the
generation check in `sched_try_steal` removed):

| Configuration | `on_cpu` check bypassed | generation check removed |
|---|---|---|
| `STEAL_RACES=ON`, ARM64 and x86-64 | fails on the first iteration: `switch_check bad_gen` (SWITCH_CHECK), workers did not finish | fails every iteration: "earlier life's deque entry accepted" (the test's own check) |
| `make test WORK_STEALING=ON` (ARM64) | fails on the first iteration: the test's "workers did not finish" assertion (the task resumed on a stack another CPU was still using; one iteration also tripped the test's stale-context check) | fails 20 of 20 iterations, the test's own check |
| `make test PLATFORM=X86_64` | fails: "workers did not finish" for the mid-switch test, and the test's own stale-context check ("task resumed from a stale context") for the pi-waiter test | fails 20 of 20 iterations with `STEAL_RACES=ON`; plain x86-64 not measured |
| `make test` (QEMU ARM64 default) | not built (`WORK_STEALING` off) | not built |

The tests' double-run detectors (a per-task running-on word and a
generation stamp) seldom fire on their own: a task resumed from a stale
context usually crashes or hangs before it reaches the check, so most
detections come from SWITCH_CHECK or from the "did not finish" assertion.
`test_task_current_migration` prints `WINDOW-NOT-EXERCISED` when no call
migrated between its two `cpu_id()` reads (the usual case without
`RACE_INJECT` on ARM64 QEMU, where only CPU 0 takes ticks): such a run did
not test the #1505 window. With `RACE_INJECT=ON` it fails instead after
`TC_UNEXERCISED_MAX` (10) consecutive iterations in which no call migrated
(a 350-iteration forced run on ARM64 QEMU at c690886b had 55 unexercised
iterations, at most 2 in a row), so `STEAL_RACES=ON` cannot pass
without testing the window.

`test_steal_deque_push_cost` (`kernel/tests/test_steal_deque.c`, runs in
every test kernel) is a measurement, not a check: it prints `dq-cost:`
lines with the ns per `steal_deque_push` at 1, 16, 32 and 64 entries
(task absent, task present) and for a push into a full index range with
`NULL` holes (the compaction path) in two layouts: holes at the oldest
slots ("no-move", no entry moves) and at the newest ("move", up to 63
entries move). It asserts only the state the sequence leaves: the deque
size and, for compaction, the new `top` and the oldest surviving entry,
which check that each layout is the one it claims. Each timed loop runs
after an untimed warm-up pass, and the timing functions are page-aligned
with one shared rebuild function, because QEMU TCG does not chain jumps
across a guest 4 KiB page and a page-straddling loop distorted the
x86-64 compaction figures by up to 12 us. Figures and their limits: `docs/scheduler.md`,
"Work stealing".
`test_pi_mutex_waiter_steal` also checks the owner the mutex recorded:
on return from `pi_mutex_lock` it must be the caller. A wrong owner is
the #1505 signature (`task_current()` read as another CPU's task); on the
pre-fix code it accompanied every failing iteration of the test on
x86-64.

### Fault Dumps

Exception and panic dumps are serialized (`kernel/include/fault_dump.h`,
`kernel/src/fault_dump.c`). Each dump path calls `fault_dump_begin()` with
IRQs masked and `fault_dump_end()` after its last line, right before the
CPU halts: `panic()`, the ARM64 EL1 synchronous handler (page-fault dump,
SLOT_TRACE fault lines), the SLOT_TRACE bad-SP dump, and the x86-64
exception dump. `fault_dump_end()` also tells the CPU pool that this CPU has
stopped (`cpu_par_cpu_lost()`, #1170), so a caller must not return to the task
after it. Only a restart of the CPU takes that back (`cpu_par_cpu_back()`, Pi 5).

- **A fault inside a dump ends it (#1866).** `fault_dump_begin()` returns
  `FAULT_DUMP_NESTED` when this CPU is dumping already, and every caller then
  calls `fault_dump_nested_halt()`: one line with ESR, ELR and FAR (the vector,
  RIP and CR2 on x86-64), the locks released, the CPU offline and halted. It
  does not start a new dump and does not print `fault_dump_end()`'s line, so a
  fault that repeats cannot use up the stack. A `panic()` inside a dump, such
  as a failed `ASSERT` in a helper, ends the same way. If printing that line
  faults, the CPU releases the locks without printing and halts. The ARM64
  synchronous handler, which begins its dump and then panics for everything but
  an abort, calls `panic_in_dump()` for that reason. So does the SError handler,
  whose nested line gives FAR as 0, because an SError sets none. The other results
  (`STALLED`, `CAPPED`, `NOLOCK`) mean that the dump goes on without the lock,
  as below. On Pi 5 a CPU halted this way stays in WFI and is not switched off,
  so the CPU supervisor does not restart it. Should PSCI wrongly report it as
  off, the supervisor can retire it, and the record of its lost task is dropped
  before the task's slot is reused (`cpu_par_cpu_settling()`,
  `test_retired_cpu_does_not_name_a_reused_slot`).
- **One dump at a time.** A CPU that faults while another dumps waits for
  the dump lock until the holder finishes, or until the holder has printed
  nothing for 50 ms, measured on the generic timer counter (TSC on x86-64),
  or 5 s in all. Then it dumps anyway and its first line says why
  (`fault_dump: cpu1 holds the dump lock and printed nothing for 50 ms;
  dumping without it`). A holder that faulted or hung mid-dump therefore
  delays another dump by about 50 ms and never blocks it. A healthy dump
  prints a line every few milliseconds, so a second dump waits for it to
  finish instead of interleaving.
- **Every line carries its CPU.** While a CPU dumps, every line it prints
  through `uart_puts`/`uart_printf` (locked or not) starts with `[cpuN] `,
  including lines printed by helpers such as the stack-canary check and the
  SLOT_TRACE dump.
- **No lock can block a dump.** The dumping CPU's own prints skip the UART
  lock. The dump takes the UART lock itself if it is free within 20 ms, so
  other CPUs' ordinary prints wait instead of splitting dump lines; if it is
  not, the dump prints without it. A CPU that faulted while it was printing
  has the lock already: its dump keeps it, and gives it back at the end.
- **A stopped dump cannot silence the console.** An ordinary print waits for
  the UART lock only while the dump's holder keeps printing. Once the holder
  has printed nothing for 50 ms (it hung, or parked without ending its
  dump), prints from other CPUs go out without the lock. Every dump path
  calls `fault_dump_end()` before it halts or parks, including both exits
  of `slot_trace_dump()`.
- **Early boot.** Before `vmm_init` sets `spinlock_hw_enabled` (MMU off, only
  the boot CPU running) the dump lock is skipped, because exclusive accesses
  to non-cacheable memory abort on Cortex-A78AE; the dump prints
  `fault_dump: no dump lock (MMU off or no timer)` and still prefixes lines.
  A counter that stops moving cannot turn the wait into a hang: after 10^6
  polls with no change the wait ends.
- **x86-64.** The exception handler in `kernel/arch/x86_64/idt.c` and
  `panic()` use the same lock and prefixes, with the TSC as the counter.
  The lock-primitive tests run in the x86-64 suite and the nested-fault test
  below runs on x86-64 too; the two concurrent dumps below are ARM64 only,
  so concurrent x86-64 dumps are untested.

`kernel/tests/test_fault_dump.c` tests the lock on private instances (free,
nested, silent holder times out at the stall bound, printing holder holds
until the cap, release hand-off, frozen counter). `make test
FAULT_DUMP_SELFTEST=ON` (default OFF, no code when OFF; these two tests are ARM64
only, the CPU pool's own test above runs on x86-64 too) builds a test
kernel that faults CPU 1 (data abort) and CPU 2 (BRK) at the same instant
and checks that both dumps complete, then faults CPU 3 and stops it for good
12 lines into its dump (holding both locks) and checks that CPU 0 still
prints within 1 s. The harness runs only those two tests, because CPUs 1 to
3 stay halted. With `SLOT_TRACE=ON` as well, the first fault goes through
`slot_trace_dump()`, which ends the run through semihosting.

`make test-fault-dump` (QEMU ARM64, or `PLATFORM=X86_64`) runs these with
real faults, and the `test-sched-wake` CI jobs run it on both platforms.
Its first boot is `test_fault_dump_nested_halts_with_one_line` (#1866): CPUs 1
to 3 each dump and go wrong inside the dump (one data abort, a data abort at
the end of every line, one `panic()`), and each must stop after one dump with
its locks released and without having read its task slot again.
`scripts/check-nested-dump-log.py` then checks the log: one line per CPU, with
the register values of the nested fault, and nothing after it. On ARM64 a second boot runs the two tests above.

### PMM Free-List Verification (every build)

`pmm_verify_free_lists(where)` (`kernel/mm/pmm.c`, #1207) walks every
free list: each link inside the heap and aligned for its order, each
element marked in `block_state[]` as the head of a listed block of that
order, prev links, and the length against `free_counts[]`. It keeps no
table (about 200 bytes of `.bss`), so it does not move the heap the way
`PMM_CHECK` does. An inconsistency is printed once and the kernel keeps
running:

```
[pmm-verify] FINDING 1 at 13489 ms (after test_suite_x; last suite boundary: after test_suite_w)
  order 5: list ends early: next link is NULL with blocks still counted
  count 48, walked 1, head 0x..., bad link value 0x0, held by 0x...
  the element holding the bad link:
  block 0x...: page state 0x85, page before 0x1, page after 0x0
  first 64 bytes at 0x...: <8 words>
  64 bytes before, at 0x...: <8 words>
  order: count / walked length / head
  ...
[pmm-verify] end of finding
```

It runs at the end of `pmm_init`; in a test kernel also before the first
suite, after every suite, and once a second from CPU 0's timer tick on
ARM64 (`timer_handler`, try-lock only, silent unless it finds something).
`free_list_pop` makes the same report when it takes a head whose `next`
is NULL while more blocks are counted, or is not a listed block of that order, before
it clears the block's header, and then panics (the blocks left behind
would still point at a block that is about to be handed out). The "count
without a list" panic prints every order's count against its walked
length first. The dump reads only free pages inside the heap: the heap
range has unmapped holes on Jetson, which are marked reserved
(`test_verify_dump_reads_only_free_heap_pages`).
`test_verify_reports_a_cleared_link` clears a link under the lock, checks
that it is reported exactly once, and restores it; the `FINDING` block
labelled `verifier self-test` in every suite log is that test's.

### PMM_CHECK (Free-List Assertions)

`make kernel PMM_CHECK=ON` (also `kernel-test` and `test`; CMake
`-DPMM_CHECK=ON`, default OFF, nothing compiled when OFF) builds the
allocator with assertions on its own free lists (#1207). They exist to
catch a free-list or count inconsistency at the operation that causes or
first meets it, instead of at a later allocation's data abort.

Each check panics with `[pmm-check] <what>`, the address and order, the
caller's PC, the raw first words of the block, the first eight elements of
the failing list and every order's count and head:

| Where | Reported |
|-------|----------|
| `free_list_add` | block already on a free list; list head not a listed block of that order |
| `free_list_remove` | count is zero; block not listed at that order; neighbours do not link back |
| `free_list_pop` | list empty with a non-zero count (the #1207 signature); head not listed at that order; head's links are not list elements |
| `buddy_free` | buddy range free page by page but not one listed block of that order |
| `pmm_free_pages` | a page of the range is not allocated; order larger than the block's allocation order |
| `pmm_init` (printed, not fatal) | the reserve list (totals, each firmware `/memreserve/` entry, entries that are not page-aligned); free blocks and pages, free pages by page state, unmerged free buddy pairs, regions that were not page-aligned |

A free with a smaller order than the allocation (a partial free) is
printed once per caller and allowed. The per-operation checks are O(1)
apart from the page-state scan of a freed range; the option keeps one tag
byte per page (2 MB of `.bss` on Jetson), which moves the start of the
heap.

In a test kernel the harness also calls `pmm_check_walk()` before the
first suite and after every suite. The walk checks every list (links,
order tags, page state, length against the count, the page total) and
prints `[pmm-check] after test_suite_x: ok (N free blocks, M free pages)`.
A list link overwritten by something other than the PMM is therefore
reported at the first suite boundary after the write, which names the
suite to look in.

### x86-64 Memory Map Test (`make test-x86-memmap`, #1553)

`test_pmm_free_memory_is_usable_ram` compares the page allocator's free lists
with the Multiboot2 memory map of the running boot: no free block may overlap
a range that is not usable RAM, and there may not be more free pages than
usable ones. It can fail only in a guest with a hole between the kernel and
the end of RAM, and the plain 1 GB guest has none.
`test_free_in_memory_hole_rejected` frees a page of such a hole, which must be
refused (#1574); it is ignored where there is no hole. `make test-x86-memmap
PLATFORM=X86_64` runs these two alone in two guests that have one: 1 GB with half of
it above the 4 GB device window (`max-ram-below-4g=512M`), and 8 GB. An
unfiltered `make test PLATFORM=X86_64` runs that target first.

A third guest, `highbar` (#1564), checks PCI registers above the identity map:
with RAM above 4 GB the firmware puts 64-bit BARs at 768 GB. virtio-net must
start and get a DHCP lease there, and a 2 GB shared-memory BAR (`ivshmem-plain`,
the shape of a GPU's VRAM aperture) is written and read back.
`test_net_pci_high_bar_mapped` and `test_pci_map_large_high_bar` are ignored in
other guests; in this one an ignored test fails the target.

The `test_memmap_regions_*` tests feed synthetic maps to the code that builds
the regions, in every x86-64 run.

### `/mnt/files` across boots (`make test-files-persist`, #1551, #1561)

The last step of the ARM64 `make test`. `scripts/test-files-persist.sh` makes a
512 MB SD card image laid out like a Pi 5 card and boots a production kernel with
it six times in QEMU. Each boot writes files with random texts and the next one
reads them. Between boots QEMU is stopped like a power cut, or ended by
`shutdown` (with and without a `sync` before it) or `reboot`. From the second
boot on one of the files is an `xput` upload that is still open, so only a sync
saves it. The script also checks that the kernel image and `config.txt` on
the card are unchanged and that `slmstore/files.lfs` is the only file the kernel
added. A
kernel that cannot read the card at all is a setup error (exit 2). The target
needs `mtools`, builds its own kernel in `build/kernel-files-persist`, and leaves
the logs and the card in `build/files-persist/`. It does not run with
`STEAL_RACES=ON`, or on x86-64, which has no SD card driver.

The power-cut, damage and card-error cases are in the test kernel,
`kernel/tests/test_files_store.c`. At a power cut its card model loses a random
part of the sectors written since the last sync. The same file tests `sync`, the
freeze before a reset, and that the commands refuse to go on after a failed sync.

### Interrupt during EL0 entry (#1580)

`test_el0_enter_irq_after_elr_write` and `test_el0_enter_irq_after_spsr_write`
(`kernel/tests/test_syscall.c`, ARM64, part of `make test`) start an EL0 task
with an interrupt pending inside `user_task_enter`. Boot-test kernels call a
hook at two points there (`TEST_IRQ_WINDOW` in `user_entry.S`, empty in
production images). For an armed point the hook waits with interrupts masked
until `ISR_EL1` shows one pending; `user_task_enter` then restores its own
mask, so the interrupt is taken at that point if interrupts are open there.
Without the mask in `user_task_enter` both tests fail on every run: the first
task faults at a kernel address, the second never reaches EL0. Each prints an
`[el0-enter]` line. They need no build option, so a hardware test kernel with
the full suite, or a `TEST_FILTER` that names them, runs them too. A
`BOOT_TESTS_HW_SET=ON` kernel does not: it has only the coherency and
integration suites. On a Jetson kernel with `JETSON_HW_TICK=OFF` they are
ignored, because no timer interrupt reaches the kernel there.

### Preemption of EL0 code (#1673)

`kernel/tests/test_el0_preempt.c` runs an EL0 program that loops without a
system call: a kernel task on the same CPU must get its turns, `task_kill()`
must end the loop and leak nothing, and the program must find its registers
unchanged after each preemption, also on another CPU. On QEMU the tick calls
`schedule()` inside the ISR by default, so the tests pass there even without
`preempt_el0_irq_exit()`. `SECONDARY_PREEMPT=ON` builds the boards' path into
the QEMU kernel, and then they fail without that call. A fourth test kills a
loop that waits preempted in a run queue. All of them, on QEMU the way the CI
job `qemu-test-el0-preempt` runs them, and as a board image
(`PLATFORM=RASPI5` likewise):

```bash
EL0_TESTS=test_el0_loop_shares_its_cpu,test_el0_loop_can_be_killed,test_el0_loop_killed_while_queued,test_el0_registers_kept_when_preempted
make test SECONDARY_PREEMPT=ON TEST_FILTER=$EL0_TESTS
make kernel-test PLATFORM=JETSON_ORIN_NANO TEST_FILTER=$EL0_TESTS
```

QEMU does not show what a `schedule()` in the wrong place does to a real CPU,
so the evidence for the boards is board runs. On jetson-nano-1 and on pi-5-1
(2026-12-23, `0d527738a`, the three tests of that commit) all three passed at
boot and again in `ktest`, in 10 of 10 repeats of each test on each board; with
only the call removed all three failed. The captures are in
`docs/evidence/el0-preempt-1673/`.

The tests cannot see from the outside what `preempt_el0_irq_exit()` does with
the pending flag and the interrupt mask. A test kernel therefore counts, inside
that function (`struct preempt_el0_counts`), the calls of `schedule()` with the
flag still set, the calls with interrupts still masked, and the returns after
`schedule()` with interrupts open or with any DAIF bit (FIQ and SError too)
other than in `daif_entry`, the value the function saved before it changed DAIF.
`test_el0_registers_kept_when_preempted` requires all three to be 0. It prints
them in an `[el0-preempt] exit path` line.

`scripts/check-el0-preempt-hook.py <slmos.elf>` checks in the disassembly that
the call is in `el0_irq` and `el0_fiq`, as the last one before the registers
are restored, and that `preempt_el0_irq_exit()` masks interrupts again on every
path from `schedule()` to its return. After `schedule()` the task may be on
another CPU, and clearing `reschedule_pending` with the old CPU number would drop
that CPU's request, which no test sees. So the script rejects every instruction
after `schedule()` that it does not know to leave memory alone, calls included.
There are two exceptions: a store addressed through `sp` (a store to the stack
through another register, such as `x29`, is rejected), and, only in a kernel with
the symbol `preempt_el0_counts`, that is, in test kernels, the 64-bit atomic add
of the counters. CI runs the script on every Pi 5 and Jetson kernel it builds and
on the kernel of `qemu-test-el0-preempt`. Test kernels are checked at the Release
level (`-O2`) that CI builds: at `-O0`, `-O1` or `-Og`, or without inline LSE
atomics, the counting is done by calls, and a correct test kernel is rejected.

### Cross-CPU Wake Tests (`make test-sched-wake`, #1396)

`kernel/tests/test_cross_cpu_wake.c` checks that a wake sent to an idle CPU
ends its WFI instead of waiting for its tick. `make test` runs the idle and
ping-pong latency tests, but real-time QEMU also measures the host there, so
they fail only when more than 75% of the graded wakes take 1 ms or longer.
With six busy loops on the 8-core build host the worst run of a fixed tree was
46.5% (57.5% came from `8197e79b`, the tree before the lost-wake fix); with
the wake reverted to SEV only, the best run was 88%. `make test` therefore
catches a wake that never ends WFI, not a rare lost one.

A `BUILD_TYPE=Debug` kernel in real-time QEMU does not grade the ping-pong
latency: it prints a console line for every wake, which alone takes the round
trip over 1 ms (#1618). The idle test is still graded there.

For a rare lost wake there is the second target:

```bash
make test-sched-wake                        # QEMU ARM64
make test-sched-wake PLATFORM=X86_64        # QEMU x86-64, forced and apstart steps
make test-sched-wake SCHED_WAKE_REPEAT=50   # more passes of the forced tests
```

| Step | Test kernel | Tests | Fails when |
|------|-------------|-------|------------|
| `forced`, both platforms | `SWITCH_WINDOW_TEST=ON`, real time | `test_wake_in_switch_window` | more than 5% of 1000 wakes forced into the switch window of a CPU going idle wait for its tick (x86-64 with the idle loop's drop-record check removed, before #1558: 50%; with it 1 of 50,000 under the 200% CPU quota described below and 0 of 100,000 at 400%) |
| `forced`, both platforms | same kernel | `test_tick_wake_in_own_switch_window`, `test_irq_wake_in_own_switch_window` (#1558) | more than 5 of 100 wakes that a CPU makes for itself in its switch window, while it goes idle, wait for its tick. The first raises the CPU's own timer interrupt there, the second makes a device handler's `task_sleep_wake()` call there with interrupts masked. Without the run-queue test in `idle_may_wait()` at least 99 of 100 wait |
| `forced`, both platforms | also `RACE_INJECT=ON`, same kernel | `test_kill_waker_of_sleeper`, `test_kill_waker_of_mutex_waiter` (#1772) | a task is lost because its waker was killed after making it READY and before queueing it, or the mutex handed to it stays locked. Three kills per pass, each aimed at that window; with interrupts restored before the enqueue, every kill that lands in it loses the task |
| `forced`, both platforms | same kernel | `test_caller_killed_while_it_wakes_a_worker` (#1772) | a `cpu_par` worker sleeps on because the caller of a loop was killed after taking the worker's `asleep` flag and before waking it. Three kills per pass; without the fix the first one leaves the worker out of every loop for the rest of its 60 s sleep |
| `forced`, ARM64 | same kernel | `test_wake_in_idle_pre_wfi_window`, `test_spawn_returns_id_of_finished_task`, `test_release_of_picked_task` | a wake forced into the idle loop's pre-WFI window is lost; a spawn returns id 0 for a task that already exited; a task picked between a test's add and remove is freed while it runs |
| `icount`, ARM64 | `XWAKE_STRICT=ON`, `-icount shift=0,sleep=off` | `test_wake_of_idle_cpu_is_well_under_a_tick`, `test_wake_ping_pong_between_secondaries` | any wake takes 1 ms or longer |
| `apstart`, x86-64 | `AP_NO_BOOT_TICK=ON`, real time | `test_ap_scheduler_start_own_cpu`, `test_ap_pending_boot_tick_does_not_switch` | a secondary CPU that enters the scheduler with no tick pending does it under another CPU's id, or takes no tick afterwards (#1550; in the 30-boot QEMU TCG series run on the code before the fix, all three secondaries used CPU 0's id in every boot) |

`idle_may_wait()` tests both the wake record (#1396) and the CPU's own run
queue (#1558), and a wake that left a record has also queued its task. So the
`test_wake_in_switch_window` and `test_wake_in_idle_pre_wfi_window` latency
bounds still pass with the record test alone removed (5 of 5 runs each, the first
on both platforms); `test_wake_in_switch_window` still checks that the handler sets
the record.

A named test that fails, is ignored or never runs fails the target. The logs
are `build/sched-wake-forced.log` and `build/sched-wake-icount.log`
(`build/sched-wake-forced-x86_64.log` and
`build/sched-wake-apstart-x86_64.log` on x86-64), and each step keeps its own
build directory. `make test` does not run it: it builds two more test kernels
(3 to 4 minutes in all from clean, about 15 s of that in QEMU per step at the
default 5 passes). The `test-sched-wake` jobs of
`.github/workflows/build-matrix.yml` run it for both platforms on every pull
request to main and nightly, and a failure fails the job. Run it by hand when a change touches the idle
loop, `smp_notify_cpu()`, the resched interrupt handlers or the point where a
task becomes visible to another CPU. On Pi 5 and Jetson the same tests are
strict in any test kernel; build it with `RACE_INJECT=ON` and `TEST_FILTER`
for the forced ones.

Each slow ping-pong trip prints `ticks=A/B`, the timer ticks the two CPUs
took during it, and `dropped_ipis=A/B`, the x86-64 reschedule IPIs dropped in
the switch window. A lost wake ends at the waiting CPU's own tick, so a slow
trip with `ticks=0/0` is not one. On x86-64 under `make test` a few trips per
1000 are slow for another reason, the `CPUQuota=200%` that `make test` puts on
QEMU: in 200,000 trips at 200% 313 and 287 took 2 ms or longer, and at 400%
none did (5 trips over 1 ms, 1.4 ms at most). In the full suite 10 of 10 runs
at 400% had no slow trip, against one in each of 6 runs at 200%. With the idle
loop's check removed, 1,304 of 20,000 were slow at 400%, every one with a tick.

### LOCKDEP (Spinlock Discipline Checks)

Test kernels (`make test`, `kernel-test`, both arches) build with
`LOCKDEP=ON` by default; `make test LOCKDEP=OFF` builds without it, and
production `make kernel` images leave it off. Each violation prints one
`LOCKDEP: <check>: ...` line, once per distinct class pair or site, and
the kernel continues. `test_suite_lockdep` (first suite) seeds one
violation per check on test-only classes; `test_suite_lockdep_final`
(last suite) prints `[LOCKDEP] summary: ...` and fails if any report came
from a class outside the seeded tests. A production image built with
`make kernel LOCKDEP=ON` prints the same lines, with no limit on their
number, but has neither suite, so it prints no summary and nothing fails.
Design and checks: `docs/lockdep.md`.

### USER_BENCH (EL0 System Call and Round Trip Bench, #1673)

ARM64 test kernels build with `USER_BENCH=ON` by default; `make test
USER_BENCH=OFF` builds without it, and production `make kernel` images leave
it off (`make check-build-signatures` checks both). `USER_BENCH=ON` with
`PLATFORM=X86_64` is an error: x86-64 has no user mode. What `ubench` measures
is in [`benchmarks.md`](benchmarks.md#user-mode-system-call-and-round-trip-ubench).

`BUILD_TYPE=Debug` compiles `bench_user.c` and `user_bench.c` with `-O2` as well:
without it the EL0 programs outgrow their page, and the figures would be those of
other code. `kernel/src/user_smoke.c`, the EL0 programs of every kernel, is compiled
with `-O2` in a Debug build for the same reason: with the programs the #1673 tests
added, a Debug test kernel's `.text.user` was 6,228 bytes and the link stopped at the
linker scripts' one-page assertion. CI's build cell `qemu-test-kernel-Debug`
(`scripts/ci/build_matrix.py`) links a QEMU test kernel with `BUILD_TYPE=Debug`, so
the page limit is checked at `-O0` on every pull request. Pi 5 and Jetson Debug test
kernels link too, but have no cell: `scripts/check-el0-preempt-hook.py` does not
accept their unoptimised `el0_irq` (#1920).

`test_suite_bench_user` (`kernel/tests/test_bench_user.c`) runs `ubench` and checks, for
every line with a figure, what the run made for it did: how many system calls of each
kind, on which CPU, how many of them between the time stamps, and with which steps
(rounds of the branch-history loop, handle lookups, bytes copied). Test kernels record
these, and no other image does. It works the printed figures out again from the time
stamps and compares the whole line. It also checks which lines print a `[stop rule]`
verdict, with which limit, and the verdict just below, at and just above each limit;
the refusals of the bench system calls, the timeout paths, the kill of a caller in the middle of a run,
and that no run leaves a task, page, address-space id or queue behind. It checks no
latency. The build looks for the hardening steps in the disassembly of every
ARM64 image, production ones included (`scripts/check-ubench-code.py`;
`make check-ubench-code` runs its self-test): the kernel's own steps in every
image, the bench handlers' as well in a `USER_BENCH=ON` one
([below](#user-copies-pan-and-speculation-set-up-1673)).
Test kernels do not register the `ubench` command, because `help.c` has no
entry for it; the suite calls it directly.

The EL0 programs share one page with those of `user_smoke.c`; the linker
scripts fail the build if they outgrow it, because the EL0 stack is mapped
right after it.

### User copies, PAN and speculation set-up (#1673)

`test_suite_uaccess` (`kernel/tests/test_uaccess.c`, ARM64 only, after
`test_suite_syscall`) covers stage 1 part (a) of
[ADR 0019](adr/0019-user-mode-isolation.md); what the code does is in
[`security.md`](security.md#user-memory-and-speculation). It runs in QEMU and,
in a board test kernel, on the Pi 5 and the Jetson (`ktest <names>` from the
shell reruns it).

| Test | What it shows |
|---|---|
| `test_nospec_index_mask` | `array_index_nospec()` returns the index below the bound and 0 from the bound up |
| `test_user_range_ok_bounds` | the range check at both ends of the user window, for length 0 and for a length that wraps |
| `test_copy_user_copies_every_length` | lengths from 0 to 300 bytes (every one up to 70) at nine alignments arrive whole, in both directions, and nothing beside it is written |
| `test_copy_user_refuses_ranges_outside_the_window` | NULL, kernel addresses and a range that leaves the window return -1 and copy nothing |
| `test_copy_user_fault_returns_an_error` | an unmapped page, a read-only page (for a write) and a range that straddles into an unmapped page return -1, and the kernel continues |
| `test_strncpy_from_user` | the string copy: length, a missing NUL (-2), a fault (-1) |
| `test_syscalls_refuse_bad_pointers` | every call that takes a pointer, called from kernel context under a user task's address space with NULL, kernel, unmapped, read-only and page-straddling pointers, returns an error; the task is a component with a message waiting, so `SYS_RECV`'s cases reach its argument checks, and the message is still there afterwards |
| `test_sys_recv_keeps_the_message_when_the_copy_faults` | `SYS_RECV` into a bad buffer fails and the message is still in the queue |
| `test_direct_user_read_faults_under_pan` | a test-only handler that reads its pointer argument without the copy routines takes a permission fault, which the test catches |
| `test_el0_bad_pointers_return_errors` | an EL0 program makes the same bad calls through `SVC` and reports each result; its last call still works |
| `test_el0_copy_fault_keeps_the_thread_pointer` | an EL0 program sets `TPIDR_EL0`, makes three calls whose copy faults and is fixed up (`SYS_LOG`, `SYS_SEND`, the test-only direct read) and finds its value after each. The default test kernel never writes that register on the way in; the `SLOT_TRACE=ON` kernel does, and the first of the two extra runs below runs the test there |
| `test_sys_infer_copies_its_output` | `SYS_INFER` from EL0 on a model whose output is known: the exact output arrives and the bytes after it are untouched; an unmapped, a read-only and a page-straddling output buffer each return -1 with one fixed-up fault and after the inference has run (counted); the next good call works; a call with good buffers for a model index that is not loaded returns -2 (made from EL0, because the engine's lock sleeps) |
| `test_sys_infer_killed_caller_leaks_nothing` | an EL0 caller blocked in `SYS_INFER` on the engine lock holds its two kernel buffers on its task; killing it there returns the free-page count to what it was before the task existed |
| `test_kernel_l1_is_closed_after_the_first_process` | every user table has all kernel level-1 entries; an attempt to fill an empty one afterwards reaches the panic site (the test replaces the panic with a hook; the second extra run below takes the panic itself) |
| `test_cpu_security_on_every_cpu` | the record each CPU wrote during its own bring-up, copied before the test runs anything: its `CSV3` field, `SCTLR.SPAN` = 0, `DSSBS` = 0, `PSTATE.PAN` = 1 and the loop's round count. A task on each CPU then reads the live registers and `PSTATE.SSBS` = 0 (from the state a fault saves). Nothing in the test runs the set-up again, so a CPU whose bring-up skipped it fails |
| `test_cpu_setup_clears_store_bypass` | on each CPU a task sets `PSTATE.SSBS`, calls the CPU's set-up and finds the bit clear |
| `test_no_user_process_when_csv3_is_zero` | first both constructors make a process from valid input (the built-in entry and an embedded ELF). Then, under the board rule, each CPU in turn is made to report `CSV3` = 0 inside the per-CPU decision and both constructors refuse, with the same input; with the switch off they work again. On QEMU's own rule (`CSV3` not required) the same report does not refuse |
| `test_late_unfit_cpu_stays_offline` | a CPU that reports in after a user process was allowed is admitted only if it is fit; an unfit one is refused, and one that reports in before any process was allowed goes online and makes the next request refuse |
| `test_no_user_table_after_a_failed_l1_prepare` | after `vmm_kernel_l1_prepare()` has failed (test switch), `vmm_create_user_l1()` and both task constructors refuse; a later complete run allows them again |
| `test_el0_vectors_clear_the_branch_history` | the code of each of the four EL0 vectors contains the history loop before its first call, and the loop counts the register loaded from `spectre_bhb_rounds` just before it |

`[ERROR]` lines these tests print on purpose: `... refused, a CPU is not fit
for user processes` (`test_no_user_process_when_csv3_is_zero`,
`test_late_unfit_cpu_stays_offline`), and `vmm: kernel level-1 table not
complete ...`, `vmm_create_user_l1: refused ...` and `task_create_user[_elf]:
vmm_create_user_l1 failed` (`test_no_user_table_after_a_failed_l1_prepare`).

**The two extra runs (`make test-user-copies`, QEMU ARM64).** `make test`
cannot hold either of them, so this target builds two more test kernels and
boots each once; CI runs it in the `qemu-test-el0-preempt` job.

1. A `SLOT_TRACE=ON` kernel runs `test_el0_copy_fault_keeps_the_thread_pointer`,
   `test_el0_bad_pointers_return_errors`, `test_copy_user_fault_returns_an_error`
   and `test_direct_user_read_faults_under_pan`. With `SLOT_TRACE` the synchronous
   vector checks the kernel stack pointer on entry and uses `TPIDR_EL0` as its
   scratch register on the bad-stack path only; the target also requires the
   line `EL0 thread pointer: ... SLOT_TRACE on`, so a kernel built without the
   option cannot pass for it.
2. A kernel filtered to `test_late_l1_fill_panics` fills an empty kernel
   level-1 slot after the first user process, with no hook.
   `scripts/test-l1-panic.sh` requires the test's marker line, then the panic
   `vmm: kernel level-1 slot N filled after the first user process` for the
   same slot, then 5 s in which QEMU is still running (a panic halts its CPU,
   it does not exit) and nothing of the test (`L1-PANIC-TEST: RETURNED`, a
   `[FILTER]` result, a summary) is printed. The test is in the suite's list
   only when the filter names it, so an unfiltered run never panics.

`test_suite_syscall` makes its pointer arguments from a user task's stack page
(`sc_user_begin()` in `test_syscall.c`): a kernel address is now refused by
every call.

**Build check.** `scripts/check-ubench-code.py` reads the disassembly of every
linked ARM64 image and fails the build (the image is deleted) when one of these
is missing:

- the branch-history loop before the first call in `el0_sync`, `el0_irq`,
  `el0_fiq` and `el0_serror`;
- a masked index in `syscall_dispatch`, `sys_send_handler`, `sys_recv_handler`
  and `sys_log_handler`, and in `copy_from_user()`, `copy_to_user()` and
  `strncpy_from_user()` (the address). A masked index is the whole sequence:
  `cmp`, `sbc <mask>, xzr, xzr` (printed as `ngc`), `csdb`, and an `and` that
  takes the mask before the register is written again. A `csdb` outside such
  a sequence is itself a failure;
- the calls from the three wrappers to `__user_copy_in`, `__user_copy_out`
  and `__user_strncpy_in`;
- in those routines, word and byte accesses counted apart: at least 5 `LDTR`
  and one `LDTRB` in `__user_copy_in` and no ordinary load, at least 5 `STTR`
  and one `STTRB` in `__user_copy_out` and no ordinary store, an `LDTRB` and
  no ordinary load in `__user_strncpy_in`;
- for the two Rust entry points that take an index from a process, a masked
  index in the entry point or in a function of the indexing module at most 6
  calls away: `rust_infer` in `loader::registry`, `rust_model_touch` in
  `mm::model_mem`.

An unoptimised kernel (`BUILD_TYPE=Debug`, which CI builds for QEMU and Pi 5)
has the same steps in another shape, and the check follows it: the mask is
stored to a stack slot after the `csdb` and loaded again for the `and`, so the
mask is followed through that slot; and the helpers are not inlined, so a call
of a function with `nospec` in its name that holds a complete sequence (and
no `csdb` outside one) counts as a masked index of the caller. The Rust mask
is 3 and 2 calls from its entry point in an optimised kernel, 5 and 3 in an
unoptimised one.

A `USER_BENCH=ON` image gets the same check for the bench dispatcher and
handlers. Its self-test (`scripts/tests/test-check-ubench-code.sh`,
`make check-ubench-code`) takes each part out of a copy of a disassembly in
turn and expects the refusal: each instruction of the mask sequence, its use,
a mask register that is overwritten first, a byte access turned into an
ordinary one while the word accesses stay, each wrapper's call, the string
copy, and a Rust mask in another module or too far away. What the check
cannot see (whether the masked value is the one that indexes, whether every
index on a Rust path is masked) is listed at the top of the script.

**Each test fails without its change.** The runs with the change taken out,
one group at a time, are in
[`evidence/user-copies-1673/`](evidence/user-copies-1673/README.md).

### PD_WITNESS (preempt_disabled[] Protocol Checks, #1287)

Test kernels build with `PD_WITNESS=ON` by default (both arches);
`make test PD_WITNESS=OFF` builds without it, and production `make kernel`
images leave it off (`make kernel PD_WITNESS=ON` turns it on there). Off,
the hooks are empty macros and `kernel/sched/pd_witness.c` is not built.
The checks, all read with the tick masked (`kernel/include/pd_witness.h`):
W1 the flag of the CPU a task resumes on in `schedule()` is 1 before the
post-switch clear, W2 it is 0 after it, W1F/W2F the same around
`task_entry_trampoline`'s clear, W3 every store to `preempt_disabled[idx]`
(every C store outside `kernel/tests/`, including the Pi 5 `irqtest single`
diagnostic, goes through `PD_STORE`; `resched_trampoline` calls the check
from assembly) is made by CPU `idx`, and W4 `schedule()`'s no-switch return
leaves the flag as it was when the run-queue lock was taken. A violation
prints `[PDW] violation <kind>: cpu=... task ... expected=... observed=...
detail=<site>` (the first 8; printed without the UART lock, since some
checks run under `rq_lock` with IRQs masked, so a line can interleave with
other output). The end-of-run report also counts W3 violations per store
site (`site<N>` = `PDW_SITE_*` in `pd_witness.h`; the seeded test's site 99
shows as `site>=15`). A report reads every counter once and the verdict
uses the same read, so its lines agree even while violations keep
arriving: the site counts never exceed the owner total, and the per-CPU
lines sum to the totals. At the end of every run (full suite, filtered
run, `ktest`) the harness prints

```
[PDW] end of run: checks resume=... exit=... first-run=... first-exit=... owner=... early-ret=...
[PDW] end of run: violations resume=0 ... seeded=6 unexpected=0
[PDW] end of run: owner violations by site: site>=15:1
[PDW] [PASS] no unexpected witness report
```

and fails the run (`[PDW] [FAIL] N unexpected witness report(s)`, one
failure in the total) on any violation outside `test_suite_pd_witness`,
which seeds one per kind inside `pd_witness_seed_begin()`/`_end()`.

A production image built with `make kernel PD_WITNESS=ON` prints only the
violation lines, and only the first 8 since boot, all kinds and CPUs
together (`PDW_PRINT_MAX`). Later violations are counted but nothing
prints the counts: the totals and the end-of-run report come from the
harness, which runs only in test kernels. So silence after the eighth line
does not mean that the violations stopped.

**Forcing tests (`RACE_INJECT=ON`, ARM64).** `test_pdmf_*` in
`kernel/tests/test_scheduler.c` run the worker loop of
`test_preempt_flag_follows_migrated_task` under delays armed at the points
of `kernel/include/pd_race_points.h` (schedule()'s resume, clear, switch
window and early return, the steal after the victim's flag check, the first
run, both sides of `resched_trampoline`'s `bl schedule`, and the worker's
own read gap), in one of two load designs:

- mover (`test_pdmf_unpinned_*`, `_masked_read_gap`, `_resume`, `_clear`,
  `_window_steal`, `_first_run`, `_early_ret`, `_tramp`, `_all`): spinners
  on CPUs 1 and 2, the unpinned workers woken there and moved to CPU 3 with
  `sched_migrate_task()` when found READY. The mover takes nearly every
  requeued worker, so these runs move workers by migration; they steal
  about once per run (`steals=` in the printed line), and
  `test_pdmf_window_steal` covers the held switch window with migrations,
  not with steals in it.
- steal (`test_pdmf_steal`, `_steal_window`, `_steal_unpinned`): no mover;
  the workers stay unpinned and loop on `task_sleep_ms(1)`, so every
  wake-up publishes them for stealing on the CPU the policy picks, with one
  spinner on each busy CPU (1-2, or 1-3 with 6 or more CPUs) and the other
  CPUs idle as thieves. The line prints each CPU's steals, its steals of a
  task whose `on_cpu` was still 1 (`oncpu_steals=`, taken inside the
  previous CPU's switch window; counted only in `RACE_INJECT` builds) and
  the reads per CPU. `_steal_window` forces the steal into the window
  (thief delayed 3 ms after the victim's flag check, window held 2 ms).
  With `WORK_STEALING=ON` the steal tests also assert that the run stole
  tasks and that the workers read on a thief CPU. Without it (QEMU's
  default) nothing is stolen: they still check the reads and the witness,
  then end as IGNORE ("no work stealing in this build"), not as a pass.

Each nonzero flag read is classified from the task's switch count read
before `cpu_id()`, right after the flag load and again (masked, with the
CPU id and that CPU's flag) after it: `fresh` (no switch between the two
reads: the task read its own CPU's flag as nonzero, a kernel defect),
`bad_moved` (switched between the reads and on another CPU at the flag
load: the test race), `same_cpu` (switched and back on the CPU it read
before the flag load: a kernel defect), `indet` (switched again after the
flag load) and `pd2` (the masked re-read of the current CPU's flag is
nonzero: a kernel defect). Every test asserts `fresh`, `same_cpu` and `pd2`
are 0 and no unexpected witness report; the masked shape asserts no
nonzero read at all. `test_pdmf_unpinned_read_gap` and
`test_pdmf_steal_unpinned` use the read of the test as it was when #1284
was seen (IRQs open between the two reads) and read moved flags by design;
those counts are printed, not asserted. The trampoline points are hit only
in a kernel with `SECONDARY_PREEMPT`: the default on Pi 5 and Jetson, off by
default on QEMU ARM64 (`SECONDARY_PREEMPT=ON` turns it on there).

```bash
make test RACE_INJECT=ON WORK_STEALING=ON \
    TEST_FILTER=test_pdmf_unpinned_read_gap,test_pdmf_masked_read_gap,test_pdmf_steal_window \
    TEST_REPEAT=30 TEST_TIMEOUT=550
```

### Boot-Test Hooks (Lock Holds and Rescues)

Some regression tests reproduce a hang: a task holds a lock and then
cannot run, and after a timeout the harness frees the stuck waiter so
the suite can report the failure (`kernel/tests/test_s5_l6.c`, epic
#1365 S5). The hooks that hold and force-release locks for them (the
Rust heap and inference-engine locks, `lua_msg_subs_lock`, the
`ai_hailo` fake-device and counter hooks) exist only in boot-test
builds: C code under `ENABLE_BOOT_TESTS`, Rust code under the runtime's
`boot_test_hooks` cargo feature, which `runtime-kernel-test` turns on
for every test kernel and `make runtime` (production) leaves off. Every
image compiles the test sources, so a test that needs a hook sits under
`#if defined(ENABLE_BOOT_TESTS)`. The holder's release and the rescue
go through one compare-exchange (`sync::test_hold::Handoff`), so only
one of them clears the lock word. `runtime-kernel-test` also turns on
the runtime's `heap_stats` feature (the Rust heap's lock-section timing
that `test_s5_heap_section_stats` reads); production images build
without it unless `HEAP_STATS=ON`.

### LOCKDEP: No UART Output Under the GPU Dispatch Lock (#1365 L4)

`g_gpu_dispatch_lock` (`kernel/src/slm_ffi.c`) is held with IRQs masked
for about 5 ms per GPU dispatch, and a UART line takes the UART lock and
about 7 ms at 115200 baud. The root `CLAUDE.md` rule against
unconditional UART lines on the per-dispatch path is checked twice.

**Statically, by `make test`** (`make check-gpu-lock-print`,
`scripts/check-gpu-lock-print.py`). It builds a name-based call graph of
`kernel/` (function definitions, named by the identifier before the
head's parameter list, so macro calls or `__attribute__((...))` earlier in
the head and a function-pointer return type are handled, also inside
`extern "C" { }`; function-like macros; object-like macros
that alias one name, such as `#define LOG uart_printf`. `kernel/lib/` and
the three generated tables `kernel/sched/ai/ai_weights_{mlp,mlp_real,ppo}.c`
are not read) and walks it from every `g_gpu_dispatch_lock` section,
every `*_locked_cb` and every function named in the first argument of
`slm_gpu_call_locked` (`fn`, `&fn` or a cast). A section runs from a
`spin_lock[_irqsave]`/`spin_trylock` on the lock, or a call to a helper
that returns with it held (`dispatch_lock_take`, `dispatch_lock_acquire`,
or any function or function-like macro found to do so), to the matching
release (`spin_unlock[_irqrestore]`, or a release helper such as
`dispatch_lock_release`); calls in the release call's own arguments are in
the section, and lock calls split over lines or with extra parentheses
(`&(g_gpu_dispatch_lock)`) are matched. A release in a nested block or in a
brace-less `if (x) release(..)` / `if (x) return release(..)` on one line
is an early exit and does not end the section. When a function that took
the lock meets a release while not holding it, some path reached that
release with the lock held (a `goto` error path: `release; return; fail:
print; release`), so the calls since the previous release count as in the
section. A release
helper is scanned with the lock held on entry, so what
`dispatch_lock_release` does before its `spin_unlock_irqrestore` is
checked, callees included, and so is the tail of `dispatch_lock_take`
after its acquire. A call resolves to the caller's own file first, else
to every non-static definition and every `static inline` in a header; a
macro or header function resolves in the `.c` file that uses it as well,
so a header macro that calls a static of that file is followed. Every
`uart_printf`, `uart_printf_unlocked`, `uart_vprintf`, `uart_puts`,
`uart_puts_unlocked`, `uart_putc`, `shell_printf`, `shell_puts`,
`shell_putc`, `shell_io_printf`, `shell_io_vprintf`, `shell_io_puts` or
libc-style (`printf`, `puts`, `putchar`, `fprintf`, `fputs`, `fputc`,
`vprintf`, `vfprintf`; the Lua stubs define them on the UART) call it
reaches must be in `scripts/gpu-lock-print-allowlist.txt`, which gives each
function its exact count of such calls and a reason that names an issue.
One more call fails the check, and so does a count that is too high; the
key is the function and its count, not the call site. `--list` prints
every reachable call with the chain that reaches it. Only `panic()` and the
fault-dump functions are exempt; `lockdep_gpu_uart_report()` is not, so
moving the report above the unlock in `dispatch_lock_release` fails the
check.

The check cannot see: calls through function pointers (ops tables such as
`ops->rd32`, the per-operator `build_cbuf`/`launch_shape` callbacks, #1454; a
callback passed on through a wrapper of `slm_gpu_call_locked`); the lock
reached through a pointer (`spinlock_t *l = &g_gpu_dispatch_lock`); an
object-like macro that expands to more than one token (`#define SAY
uart_puts("x")`), a print name built by token pasting (`uart_##kind`), and
the statement argument of a macro that takes and drops the lock in one
body; a call whose name and `(` are on different lines (other than the lock
calls and `slm_gpu_call_locked`); a release in a brace-less `if` arm on its
own line with no release after it; a backward `goto` (a print after the
function's last release that jumps back to an earlier unlock: `out:
release; return; fail: print; goto out;`); library code; Rust code;
assembly. It
reads every `#if` branch and every path, so dead code counts, and a
release inside a nested block does not end the section (false
positives). A print after the success path's unlock is also flagged when
an error label below the function's `return` has its own unlock
(`release; print; return; out_unlock: release;`): the `goto` rule cannot
tell which path reached that print (a false positive on correct code). The script's docstring has the full definition;
`scripts/tests/test-check-gpu-lock-print.sh` tests each case it catches
and pins each listed blind spot.

**At run time, with `LOCKDEP=ON`** (CMake `-DLOCKDEP=ON`, macro
`CONFIG_LOCKDEP`). A debug option: on by default in test kernels
(`make test`, `make kernel-test`, both architectures), off in images
(`make kernel`); `make test LOCKDEP=OFF` and `make kernel LOCKDEP=ON`
override it. Every acquire of the lock records the holding CPU, and every
print through `kprintf.c` or a UART shell session on that CPU before the
release is counted. The print still goes out. After the release, with
IRQs back on, one line reports the hold:

```
LOCKDEP: uart-under-gpu-dispatch-lock cpu=0 prints=2 total=2 site=0x400a1b2c "first print's text or format"
```

`site` is the return address of the first print call of the hold (map it
with `addr2line -e build/kernel-test/slmos.elf`), `prints` the prints of
this hold, `total` the prints counted since boot. A hold through the
try-lock dispatch path (sched-MLP, whose caller may have IRQs masked) is
reported at the next blocking release, with the counts added up. Prints
during a fault dump, direct `uart_putc` calls and shell sessions on other
transports are not counted, and neither is a print in the two windows
where the lock is held but no owner is recorded: between the spinlock
call and `lockdep_gpu_uart_acquired()` in `dispatch_lock_take`, and
between `lockdep_gpu_uart_releasing()` and the unlock in
`dispatch_lock_release` (the owner has to be cleared before the unlock).
The static check covers both windows. Without `CONFIG_LOCKDEP` the hooks compile to
nothing, so images behave and print exactly as before.
`kernel/tests/test_lockdep_gpu_uart.c` takes the real lock through a
test seam (`slm_gpu_dispatch_lock_test_run`) on every platform and checks
the count, the report and the try-lock deferral. Its two callbacks print
under the lock on purpose (6 prints, 2 report lines). At the end of every
boot-test run the harness takes and releases the lock once, which reports
any record a try-lock hold left, and prints

```
LOCKDEP-SUMMARY: uart-under-gpu-dispatch-lock total=6 reports=2
```

so a capture shows the count even when nothing else was found:
`total=6 reports=2` with the seeded test in the run means no other print
under the lock. On Jetson every other report line in a boot capture is a
print under the lock: file it, or link it to the allowlist entry's issue.

---

## Test Suites

Every suite is a `test_suite_<name>()` in `kernel/tests/` (Unity, above),
called from `test_harness_run_all()` in `kernel/tests/test_harness.c` in a
fixed order; a few suites are platform- or option-gated there and in
`CMakeLists.txt` (`NET_SSHD` for the SSH suites, `ENABLE_NETWORKING` for
the network ones, `PLATFORM_*` for driver suites). The Rust runtime's host
tests are under `runtime/src/` (`make runtime-test`). The current counts are
in [`results.md`](results.md#code-size-and-test-suite): 119 suites and 2870
tests on ARM64, 76 suites and 1771 tests on x86-64, at `602a5e55` (the suite
has grown since).

The network suites are mapped in
[`networking.md`](networking.md#testing), the SSH suites in
[`ssh.md`](ssh.md#tests). An earlier per-suite inventory in this file
had gone stale (its counts were months old) and was removed; the source
files are the inventory.

---

## Writing New Tests

Use Unity ([Writing a New Test Suite](#writing-a-new-test-suite)): one
`static void test_*` per case, a `test_suite_<feature>()` that runs them,
a declaration in `test_harness.h`, a `RUN_SUITE(...)` line in
`test_harness_run_all()` and the source in `CMakeLists.txt`. A test that
cannot run where it is built skips with `TEST_IGNORE_MESSAGE` and a reason,
never a silent pass. A test that creates a task it expects to finish
terminates it on the timeout branch before destroying it
(`kernel/CLAUDE.md`).

---

## Test Output Location

- **Log file**: `build/test-output.log` (`build/kernel-test/`'s kernel, the
  last `make test` run): the full kernel output, Unity lines and the final
  summary.

---

## Troubleshooting

### `make test` stops at once with a missing compiler or `cargo: command not found`

The shell did not load the login profile: run `bash -lc 'make test'`.

### `TIMEOUT - Tests did not complete within <n>s`

QEMU hit `TEST_TIMEOUT` (600 s by default). On a very loaded host raise it
(`make test TEST_TIMEOUT=1200`); otherwise look at the end of
`build/test-output.log` for the last suite that started, or run the suite
alone with the test filter ([Running Selected Tests](#running-selected-tests-filter-and-repeat)).

### Exit code 137 and `Killed`

The `systemd-run` scope's 3 GB memory cap stopped QEMU (root `CLAUDE.md`,
"QEMU safeguards").

### `FAILED - Test failures detected:`

The lines after it are every `[FAIL]` line in `build/test-output.log`.
`CRASHED - Kernel panic` instead prints the panic; a fault inside a test
prints a fault dump ([Fault Dumps](#fault-dumps)).

---

*Last updated: 23 December 2026*
