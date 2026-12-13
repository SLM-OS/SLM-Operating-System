# Testing Strategy for SLM-OS

This document describes the testing approach for SLM-OS, including current implementation and planned progression toward full CI/CD integration.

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
| `make kernel-test` | `ENABLE_BOOT_TESTS=ON` | Runs all tests at boot, exits via semihosting |
| `make kernel` | `ENABLE_BOOT_TESTS=OFF` | Boots directly to interactive shell |

### `make test` Target

The primary testing mechanism is `make test`, designed for CI/CD automation:

1. Builds a separate test kernel with `ENABLE_BOOT_TESTS=ON`
2. Runs QEMU with semihosting enabled (clean exit codes)
3. Captures output to `build/test-output.log`
4. Returns QEMU exit code: 0 = all tests passed, 1 = failure

```bash
make test                    # Build and run all tests
make kernel-test-clean test  # Clean rebuild and test
```

Example output:
```
Running kernel tests...

Test Results:
=============
PASSED - All tests passed (exit code 0)
```

The test kernel executes all Unity test suites, Rust FFI tests, and multi-core integration tests, then exits via ARM semihosting.

The ARM64 `make test` also runs `make runtime-test` (#1365 L5), the Rust
runtime's host `cargo test`, twice (`--features slm`, then
`--features slm,ai_eviction_models`), before the QEMU suite; a failing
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

Every `make test`, on every platform, also runs the cheap host unit tests
(`make host-unit-tests`, #1470). They need only the host compiler (and
clang-tidy for the brace checker's tests), use synthetic inputs, and are
independent of `PLATFORM`:

| Target | Covers |
|--------|--------|
| `test-ga10b-bringup` | GA10B pushbuffer and QMD layout, ACR plumbing, the v7 dispatcher's trailing drain (#1345), the GPU program's `test_prog_drain_*` tests (#1371) |
| `test-vbios` | VBIOS parser (BIT, PCIR, FWSEC discovery) on a synthetic image |
| `test-nvfw` | NVIDIA firmware wrapper parser, both `bin_magic` variants and every rejection path |
| `test-bringup` | GSP-RM bring-up pure functions (sig-index, DMEMMAPPER patcher, booter layout) |
| `test-falcon` | Falcon driver on a mock BAR0, including the per-page IMEMT re-arm (kernel/CLAUDE.md) |
| `test-gsp-platform` | Jetson GSP platform shim (firmware dispatch, `dma_alloc` alignment) |
| `test-rpc` | GSP-RM RPC ring arithmetic and channel init |
| `test-gsp-extract` | `extract-gsp-firmware.sh` failure modes (the happy path only with `/lib/firmware/nvidia/ga107`) |
| `test-check-braces` | the brace checker itself (`scripts/check-c-braces.py`); prints SKIP without clang-tidy |

The C tests compile the driver sources with the host compiler into
`$(BUILD_DIR)/host-tools`, so two `make test` runs in different `BUILD_DIR`s
don't overwrite each other's binaries; the two script tests work in `mktemp`
directories. A failing one fails `make test` before the QEMU suite runs.
The group added to `make test` by #1470 (all but `test-ga10b-bringup`)
takes about 11 s, 8 to 10 s of it `test-check-braces`; `test-ga10b-bringup`
takes about 7 s. CI also runs them all as their own gating job, `host-test`
(`make -k host-unit-tests`, so every failing one shows; clang-tidy is
required there, so `test-check-braces` cannot pass as SKIP).
`make check-runtime-test-wiring` checks this wiring as well.
`test-oplib-shaders` is not wired in yet (it fails with nvcc 12.0, #1479),
nor is `test-jetson-uefi-layout`, which builds a Jetson kernel that
`make test` doesn't produce.

### `make shell` Target

For interactive use, `make shell` boots directly to the shell without running tests:

```bash
make shell
```

The shell is immediately available:
```
SLM-OS Debug Shell
Type 'help' for available commands.

slm> help
slm> mem
slm> tasks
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
| Exit code 0 | Semihosting exit success |
| Exit code 1 | Semihosting exit failure |

The Makefile primarily uses the semihosting exit code to determine pass/fail, with fallback to output parsing for crash detection.

### Known Failures on Hardware

On hardware the suite does not yet end with zero failures. Each test that is
known to fail is listed, with the issue that owns it, in one file per
platform under `scripts/hw-suite/`, and `scripts/hw-suite/classify.sh <list>
<capture>...` classifies saved suite captures against it:

| File | Platform | Tests |
|------|----------|-------|
| `known-failures-jetson.txt` | Jetson, UEFI-direct (its only boot path, #1252) | 16 (17 in the `test_slm_uptime_us` window, #1124); six are the network tests #1383-#1388 |
| `known-failures-pi5-1109.txt` | Pi 5 | 3, whether or not the SD card probes |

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
  production kernel logs `PHY auto-negotiate timed out — no link` too.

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
| Kernel command line (`/chosen/bootargs`, ARM64) | `slmos.test=<a,b> slmos.test_repeat=<N>` | Pi 5 `cmdline.txt`. Tokens may sit anywhere in the line. QEMU boots the ELF with no device tree (`DTB parsing failed`), and x86-64 reads no command line: use the build-time filter there. |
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
make test TEST_TIMEOUT=600 TEST_FILTER=... TEST_REPEAT=...   # long runs
```

**Deviation from a boot argument (switch gauntlet run 5).** Run 5's brief
asked for a filter passed as a kernel command line or boot argument on all
three hardware paths. The command-line source exists and Pi 5 can use it
(`cmdline.txt`), but the Jetson boot paths of the time (kexec, removed
since in ADR 0018, and UEFI-direct) could not carry it without changing
the board (the installed kexec helper and the ESP boot entry), which run
5's rules forbid, so Jetson uses the build-time filter instead. The
command-line parser is covered by `kernel/tests/test_test_filter.c`; it has
not been exercised on hardware by run 5's C1.

### Fault Dumps

Exception and panic dumps are serialized (`kernel/include/fault_dump.h`,
`kernel/src/fault_dump.c`). Each dump path calls `fault_dump_begin()` with
IRQs masked and `fault_dump_end()` after its last line, right before the
CPU halts: `panic()`, the ARM64 EL1 synchronous handler (page-fault dump,
SLOT_TRACE fault lines), the SLOT_TRACE bad-SP dump, and the x86-64
exception dump.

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
  not (a CPU faulted while printing), the dump prints without it.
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
  The lock-primitive tests run in the x86-64 suite; the forced double
  fault below is ARM64 only, so concurrent x86-64 dumps are untested.

`kernel/tests/test_fault_dump.c` tests the lock on private instances (free,
nested, silent holder times out at the stall bound, printing holder holds
until the cap, release hand-off, frozen counter). `make test
FAULT_DUMP_SELFTEST=ON` (ARM64, default OFF, no code when OFF) builds a test
kernel that faults CPU 1 (data abort) and CPU 2 (BRK) at the same instant
and checks that both dumps complete, then faults CPU 3 and stops it for good
12 lines into its dump (holding both locks) and checks that CPU 0 still
prints within 1 s. The harness runs only those two tests, because CPUs 1 to
3 stay halted. With `SLOT_TRACE=ON` as well, the first fault goes through
`slot_trace_dump()`, which ends the run through semihosting.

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
range has unmapped holes on Jetson, which are marked allocated like pages
in use (`test_verify_dump_reads_only_free_heap_pages`).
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

### LOCKDEP (Spinlock Discipline Checks)

Test kernels (`make test`, `kernel-test`, both arches) build with
`LOCKDEP=ON` by default; `make test LOCKDEP=OFF` builds without it, and
production `make kernel` images leave it off. Each violation prints one
`LOCKDEP: <check>: ...` line, once per distinct class pair or site, and
the kernel continues. `test_suite_lockdep` (first suite) seeds one
violation per check on test-only classes; `test_suite_lockdep_final`
(last suite) prints `[LOCKDEP] summary: ...` and fails if any report came
from a class outside the seeded tests. Design and checks:
`docs/lockdep.md`.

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
on Pi 5 and Jetson (`SECONDARY_PREEMPT` is not built for QEMU).

```bash
make test RACE_INJECT=ON WORK_STEALING=ON \
    TEST_FILTER=test_pdmf_unpinned_read_gap,test_pdmf_masked_read_gap,test_pdmf_steal_window \
    TEST_REPEAT=30 TEST_TIMEOUT=550
```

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

## Current Test Suites

### VMM Tests (`kernel/tests/test_vmm.c`)

Validates the Virtual Memory Manager including TLB invalidation. Tests run via Unity framework (10 tests total).

#### Page Table Verification

| Test | Description |
|------|-------------|
| test_virt_to_phys_accuracy | vmm_virt_to_phys() returns correct physical address |
| test_va_pa_coherency | Write via VA is visible when read via PA |

#### TLB Invalidation Correctness (Functional Tests)

These tests actually remap pages and verify the new mapping is used after TLB invalidation:

| Test | Description |
|------|-------------|
| test_remap_requires_invalidation | Remap VA→PA2, invalidate TLB, verify PA2 data read |
| test_remap_with_full_flush | Same as above using vmm_invalidate_tlb_all() |
| test_remap_with_range_invalidation | Same as above using vmm_invalidate_tlb_range() |
| test_sequential_remaps | Remap VA to PA1→PA2→PA3→PA1, verify each |
| test_rapid_remap_stress | 50 rapid remap cycles with verification |

#### ASID and Multi-CPU Tests

| Test | Description |
|------|-------------|
| test_asid_invalidation_executes | ASID-specific TLB invalidation executes |
| test_asid_all_invalidation_executes | Full ASID flush executes |
| test_tlb_broadcast_all_cpus | TLB operations broadcast to all CPUs |

**Test Notes:**
- Uses test helper functions to manipulate page tables without auto-TLB invalidation
- Proves TLB invalidation is actually necessary and working
- Not just smoke tests — actual page remapping verified

Early VMM validation tests also run during `vmm_init()` after MMU is enabled.

### Spinlock Tests (`kernel/sched/smp.c`)

Validates synchronization primitives on a single core:

| Test | Description |
|------|-------------|
| Spinlock initialized | Verify lock starts unlocked |
| spin_lock acquires | Lock state changes after acquire |
| spin_trylock (held) | Returns 0 when lock is held |
| spin_unlock releases | Lock state changes after release |
| spin_trylock (free) | Returns 1 when lock is free |
| Ticket lock | Basic acquire/release cycle works |
| IRQ save/restore | DAIF manipulation works correctly |
| IRQ-safe spinlock | Combined lock+IRQ disable works |
| Memory barriers | dmb/dsb/isb execute without fault |

Tests run automatically at start of `smp_init()` before secondary cores boot.

### SMP Tests (`kernel/sched/smp.c`)

Validates multi-core boot via PSCI:

| Test | Description |
|------|-------------|
| All CPUs online | Verify `cpus_online` equals `cpu_count` |
| CPU online flags | Each CPU's `online` flag is set |
| CPU logical map | Logical ID lookup returns correct value |
| Boot CPU MPIDR | CPU 0's MPIDR matches actual register |

Tests run automatically at the end of `smp_init()` after all cores boot.

### Scheduler Tests (`kernel/tests/test_scheduler.c`)

Validates the deadline-aware scheduler with priority ordering, deadline boost, core isolation, and scheduling performance. Tests run via Unity framework (29 tests total).

#### Unit Tests: Deadline Boost Logic

| Test | Description |
|------|-------------|
| test_no_deadline_no_boost | Task with no deadline has effective_priority = base priority |
| test_deadline_field_set | task_set_deadline() correctly sets deadline_ns field |
| test_distant_deadline_no_boost | Deadline > 100ms gets no boost |
| test_deadline_100ms_boost_plus_one | Deadline 50-100ms gets +1 priority boost |
| test_deadline_50ms_boost_to_high | Deadline 10-50ms boosts to HIGH (6) |
| test_deadline_10ms_boost_to_critical | Deadline < 10ms boosts to CRITICAL (7) |
| test_missed_deadline_boost_to_critical | Deadline in past boosts to CRITICAL (7) |

#### Unit Tests: Priority and FFI

| Test | Description |
|------|-------------|
| test_set_priority_updates_field | task_set_priority() updates both priority fields |
| test_priority_clamped_to_max | Priority values > 7 clamped to CRITICAL (7) |
| test_ffi_task_create_returns_id | slm_task_create() returns valid task ID |
| test_ffi_set_priority | slm_task_set_priority() works via FFI |
| test_ffi_set_deadline | slm_task_set_deadline() works via FFI |
| test_ffi_invalid_task_id | FFI functions return -1 for invalid task IDs |

#### Unit Tests: Inherited Priority (#1103)

| Test | Description |
|------|-------------|
| test_inherited_priority_is_floor_on_recompute | `pi_priority` is a floor on every recompute; a deadline boost above it still wins |
| test_reposition_only_moves_queued_task | `sched_reposition_task` leaves an unqueued task out of the run queue and moves a queued one |
| test_reposition_keeps_place_when_order_holds | A change that doesn't affect the queue order keeps the task's place; a real one still moves it |
| test_reposition_moves_task_queued_on_other_cpu | With the holder queued on CPU 1 behind a higher-priority task, a raised floor moves it to the head of CPU 1's queue. Skipped on one CPU |
| test_ai_priority_action_skipped_while_inheriting | An AI decision on a borrowed priority sets no level and traces log the task's own priority, or a deadline boost above it; a floor below its base borrows nothing (AI_SCHED=ON only) |
| test_blocking_input_releases_shell_mutex | `getchar`, `shell_session_read_raw`, `slm.read_line` and `slm stream` wait for input without `shell_mutex`, and take it back afterwards (`test_shell_session.c`) |

#### Unit Tests: Core Isolation

| Test | Description |
|------|-------------|
| test_isolate_core_marks_isolated | sched_isolate_core() sets isolation flag |
| test_cannot_isolate_cpu0 | CPU 0 (boot CPU) cannot be isolated |
| test_isolate_invalid_cpu | Invalid CPU ID returns error |
| test_affinity_any_avoids_isolated | Tasks with CPU_AFFINITY_ANY skip isolated cores |
| test_pinned_task_runs_on_isolated | Pinned tasks still run on isolated cores |
| test_set_affinity_updates_field | sched_set_task_affinity() updates task field |
| test_set_affinity_invalid_cpu | Invalid CPU returns error |
| test_multiple_cores_isolated | Multiple cores can be isolated simultaneously |

#### Integration Tests: Priority Ordering

| Test | Description |
|------|-------------|
| test_high_priority_runs_first | HIGH priority task runs before LOW (tracks execution order) |
| test_priority_ordering_multiple_levels | 5 tasks (CRITICAL/HIGH/NORMAL/LOW/IDLE) run in priority order |
| test_deadline_boost_affects_order | LOW task with urgent deadline runs before unboosted LOW |

#### Stress Tests

| Test | Description |
|------|-------------|
| test_no_starvation | HIGH and LOW priority tasks both complete all iterations; HIGH runs first |
| test_stress_mixed_priorities | 5 tasks with mixed priorities including deadline boost, verifies execution order |

#### Latency and Benchmark Tests

| Test | Description |
|------|-------------|
| test_task_destroy_gen_skips_reused_slot | The zombie reaper's generation check leaves a reused slot alone (#1213) |
| test_task_slot_reuse_under_switch | Destroy and re-create a CPU 1 task in the same slot as fast as possible while CPU 1 switches out and reaps (#1213 stress) |
| test_isolated_core_latency | Compares wake-to-run latency on isolated vs non-isolated cores; each task must finish within a 1 s wall-clock wait (#1213) |
| test_benchmark_context_switch | Measures 100 context switches between two ping-pong tasks |
| test_benchmark_queue_operations | Measures add/remove latency for queue operations |

**Test Notes:**
- Priority ordering tests verify actual execution order, not just completion
- Stress tests verify both priority ordering AND starvation prevention
- Tests use CPU 0 with IRQ protection for deterministic ordering
- Benchmark tests log results with assessment (Excellent < 10µs, Good < 50µs, etc.)

### Cooperative-Preemption Tests (`kernel/tests/test_coop_preempt.c`)

Validates cooperative-preemption infrastructure on platforms where the
hardware timer IRQ doesn't deliver to the kernel (Pi 5, Jetson — see
`docs/scheduler.md` §"Preemption Model"). Tests run via Unity
framework (5 tests total).

| Test | Description |
|------|-------------|
| test_cntpct_monotonic | `timer_get_count()` (CNTPCT_EL0) advances across a 1,000-iteration nop loop |
| test_pit_ticks_advances_over_time | After ~50 ms of yields, `pit_ticks` advanced ≥4 times (one per ~10 ms quantum) |
| test_timer_handler_count_advances | After ~50 ms of yields, `timer_handler_count` advanced ≥4 times |
| test_slm_preempt_point_callable | `slm_preempt_point()` macro invoked 1,024 times must not fault (all platforms) |
| test_slm_preempt_point_drives_schedule | (`COOP_PREEMPT` only) 50 ms tight loop of `slm_preempt_point()` calls produces ≥`PREEMPT_POINT_TEST_MIN_SCHED` (4) `schedule()` entries via the slow path |

**Test Notes:**
- The fast/slow path counters (`slm_preempt_point_calls` /
  `slm_preempt_point_schedule_calls`) are extern `volatile uint64_t`
  declared in `kernel/include/preempt_point.h`.
- A `_Static_assert(PREEMPT_POINT_TEST_WINDOW_MS / (1000UL / TIMER_HZ) >= 2, ...)`
  guards the test's tolerance math at compile time so a future tweak
  to `TIMER_HZ` or the window size can't silently underflow the
  schedule-count expectation.
- The "drives schedule" test verifies the Track A contract from #635
  / PR #636: an in-tree CPU-bound loop that calls `slm_preempt_point()`
  cooperates with the scheduler instead of monopolizing its CPU.

### CPU Supervisor Tests (`kernel/tests/test_cpu_supervisor.c`)

Validates parameter handling and diagnostic API surface for the
secondary-CPU resurrection path (#216 Tier 2,
`kernel/sched/cpu_supervisor.c`). Tests run via Unity framework (5
tests total).

| Test | Description |
|------|-------------|
| test_resurrect_rejects_cpu_zero | `cpu_supervisor_resurrect(0)` returns negative — CPU 0 hosts the supervisor itself |
| test_resurrect_rejects_out_of_range | `cpu_supervisor_resurrect(MAX_CPUS+1)` returns negative |
| test_resurrect_rejects_unconfigured_cpu | `cpu_supervisor_resurrect(cpu_count)` returns negative (rejects ids in the unconfigured tail) |
| test_get_stats_zero_baseline | After `memset(stats, 0xAA)` + `cpu_supervisor_get_stats(&stats)`, the snapshot fields are no longer the pre-fill pattern (proves the call is not a no-op) |
| test_get_stats_null_safe | `cpu_supervisor_get_stats(NULL)` does not fault — mirrors the contract of other diagnostic snapshot APIs |

**Test Notes:**
- Pi 5–only coverage of the actual recovery cycle (kill CPU → wait
  for dormancy detection → verify resurrected) lives in the Pi 5
  hardware boot-test workflow, not as Unity tests — faulting a CPU
  is a destructive side effect that disrupts every following test's
  run-queue assumptions. The harness-driven path is documented in
  the Integration Tests section above.
- The non-Pi5 stub returns `-1` for any input. The
  `kernel/include/cpu_supervisor.h` header documents this so callers
  treat any negative return as "feature not supported on this
  platform" rather than reading the per-code enum.

### PI Mutex Tests (`kernel/tests/test_pi_mutex.c`)

Validates the priority-inheriting mutex implementation. Tests run via Unity framework.

| Test | Description |
|------|-------------|
| test_pi_mutex_init | Mutex initializes to unlocked state with NULL owner |
| test_pi_mutex_lock_unlock | Basic lock/unlock cycle updates locked flag and owner |
| test_pi_mutex_trylock_success | trylock succeeds when mutex is unlocked |
| test_pi_mutex_trylock_fail | trylock returns 0 when mutex is already locked (simulates held lock) |
| test_pi_mutex_priority_preserved | An uncontended lock and unlock leaves the owner's priority unchanged |
| test_pi_boost_survives_requeue | Real tasks: a holder boosted by a blocked waiter keeps the priority across `yield()` re-queues, and loses it on unlock (#1103) |
| test_pi_boosted_holder_runs_before_medium | Real tasks: with a HIGH task blocked on the mutex, the holder unlocks before a NORMAL task runs (#1103) |
| test_pi_boost_kept_until_last_mutex_released | A holder of two mutexes keeps the boost through the inner release and loses it with the last (#1103) |
| test_pi_floor_recorded_when_holder_not_below_waiter | A holder already at the waiter's level, then lowered, stays at the waiter's level after a re-queue (#1103) |
| test_pi_floor_set_on_handoff_for_remaining_waiters | A new owner by hand-off, then lowered, stays at the level of the waiters still queued (#1103) |
| test_pi_mutexes_held_count | lock, trylock and unlock keep `task->pi_mutexes_held` in step |
| test_inversion_count | Verify lock/unlock cycle without waiters doesn't increment inversion count |

**Test Notes:**
- The #1103 tests run the real `pi_mutex_lock` path with real tasks
- Verifies priority boost occurs (`effective_priority` changes from LOW to HIGH)
- Verifies priority restoration on unlock
- Logs PI events: `"PI: Boosting task 'X' (pri N->M) for waiter 'Y'"`

### IPC Tests (`kernel/tests/test_ipc.c`)

Validates message queues, shared buffers, and priority-based messaging. Tests run via Unity framework (17 tests total).

#### Basic Queue Operations

| Test | Description |
|------|-------------|
| test_queue_create_destroy | Create queue, verify ID, destroy and verify lookup returns NULL |
| test_queue_nonblocking_send_recv | Send message, receive and verify contents |
| test_queue_lookup_by_id | Find queue by ID |
| test_recv_empty_queue_nonblocking | Receive on empty queue fails |

#### Shared Buffer Tests

| Test | Description |
|------|-------------|
| test_buffer_create_destroy | Create shared buffer, destroy and verify lookup returns NULL |
| test_buffer_map_unmap | Map buffer, write/read test pattern, unmap |
| test_buffer_lookup_by_id | Find buffer by ID |

#### Timeout and Blocking Tests

| Test | Description |
|------|-------------|
| test_recv_timeout | Receive on empty queue times out correctly |
| test_send_timeout_full_queue | Send on full queue times out correctly |

#### Statistics and Stress Tests

| Test | Description |
|------|-------------|
| test_no_memory_leak | Create/destroy IPC objects, verify memory reclaimed |
| test_queue_statistics | Verify per-queue stats (sent, recv, high_water) |
| test_global_ipc_statistics | Verify global IPC stats tracking |
| test_queue_stress | High-throughput send/recv stress test |

#### Priority-Based Message Queue Tests

These tests validate the priority queue implementation with 8 priority levels (0=lowest, 7=highest) and starvation prevention.

| Test | Description |
|------|-------------|
| test_priority_fifo_within_level | Messages at same priority level are received in FIFO order |
| test_priority_interleaved_operations | High-priority messages inserted between lows are received in correct order |
| test_priority_skip_empty_levels | Higher priority levels skip empty lower levels correctly |
| test_starvation_threshold_boundary | After 16 high-priority messages, one low-priority is served to prevent starvation |

**Test Notes:**
- Priority tests use `msg_send_priority()` API with explicit priority levels
- FIFO test verifies ordering by encoding sequence numbers in messages
- Starvation test verifies the threshold (16) by counting dequeue order

### Model Memory Tests (`kernel/tests/test_model_mem.c`)

Validates the Rust model memory allocator via FFI. These tests verify actual behavior, not just that calls succeed.

| Test | Description |
|------|-------------|
| weight_alloc_returns_valid_pointer | Allocate weight block, verify pointer is 2MB-aligned |
| allocated_memory_is_writable | Write patterns to start and end of block, read back |
| different_allocs_different_addresses | Two allocations return different, non-overlapping addresses |
| size_returns_block_size | Get size returns 2MB block size |
| pools_are_separate | Weight and workspace pools have different pool IDs and address ranges |
| refcount_prevents_premature_free | share() increments refcount, free() only releases when count reaches 0 |
| statistics_accuracy | Pool stats reflect actual allocations and frees |
| pool_exhaustion | Allocating more than pool capacity returns null handle |
| freed_memory_reused | After free, next alloc returns same block address |

Tests run via Unity framework during boot, called from `test_harness_run_all()`.

### GPU Tests (`kernel/tests/test_gpu.c`)

Validates the GPU platform abstraction layer. Since QEMU has no GPU hardware, these tests verify the stub driver implementation, cache coherency code paths, and API contracts. Tests run via Unity framework (22 tests total).

#### Initialization Tests

| Test | Description |
|------|-------------|
| test_gpu_available_after_init | GPU is available after kernel initialization |
| test_gpu_get_info_valid | gpu_get_info() returns valid driver info (stub driver) |
| test_gpu_get_info_null_returns_error | NULL parameter returns GPU_ERR_INVALID_PARAM |

#### Buffer Allocation Tests

| Test | Description |
|------|-------------|
| test_gpu_alloc_returns_valid_buffer | Allocation returns non-NULL cpu_addr and gpu_addr |
| test_gpu_alloc_memory_is_accessible | Allocated memory can be read and written |
| test_gpu_alloc_multiple_buffers_distinct | Multiple allocations return different, non-overlapping addresses |
| test_gpu_alloc_2mb_alignment | GPU_MEM_ALIGN_2MB flag returns 2MB-aligned address |
| test_gpu_alloc_zero_size_returns_error | Zero size returns GPU_ERR_INVALID_PARAM |
| test_gpu_alloc_null_buffer_returns_error | NULL buffer returns GPU_ERR_INVALID_PARAM |

#### Buffer Deallocation Tests

| Test | Description |
|------|-------------|
| test_gpu_free_releases_memory | Free returns pages to PMM (verified via pmm_get_free_pages()) |
| test_gpu_free_null_is_safe | gpu_free(NULL) doesn't crash and PMM state unchanged |
| test_gpu_free_clears_buffer | After free, buffer fields are zeroed |

#### Cache Coherency Tests

| Test | Description |
|------|-------------|
| test_cache_clean_executes | DC CVAC cache clean executes without fault |
| test_cache_invalidate_executes | DC IVAC cache invalidate executes without fault |
| test_cache_flush_executes | DC CIVAC cache flush executes without fault |
| test_gpu_sync_for_gpu_executes | gpu_sync_for_gpu() (clean) executes correctly |
| test_gpu_sync_for_cpu_executes | gpu_sync_for_cpu() (invalidate) executes and data still readable |
| test_cache_ops_null_safe | Cache ops with NULL address don't crash (verifies PMM unchanged) |
| test_cache_ops_zero_size_safe | Cache ops with zero size don't corrupt memory (writes pattern, verifies unchanged) |

#### Integration Tests

| Test | Description |
|------|-------------|
| test_gpu_buffer_workflow | Full workflow: alloc → write → sync_for_gpu → sync_for_cpu → read → free |
| test_gpu_alloc_free_cycle | Allocate, free, reallocate — verifies memory reuse |
| test_gpu_alloc_large_buffer | Allocate and use 1MB buffer |

**Test Notes:**
- Cache coherency tests verify code paths execute without exceptions, but cannot fully validate cache behavior without real DMA hardware
- 2MB alignment test verifies the stub driver's over-allocation strategy for alignment
- Integration tests simulate typical GPU buffer lifecycle patterns

### PMM Tests (`kernel/tests/test_pmm.c`)

Comprehensive validation of the buddy allocator physical memory manager. Tests run via Unity framework (60 tests in the suite on Pi 5 and Jetson, 55 in QEMU, which has no NC allocator; the count includes the reserve-carving, DTB-reservation, NC-allocator and user-reserve tests that are not listed below).

These tests verify actual buddy allocator behavior, not just page counts. Key tests prove coalescing works by allocating larger blocks after freeing smaller ones.

#### Basic Allocation

| Test | Description |
|------|-------------|
| test_single_page_alloc | Allocate/free single page, verify page count |
| test_power_of_two_alloc | Allocate exact power-of-2 pages (4 pages) |
| test_non_power_of_two_rounds_up | Verify 3 pages rounds up to 4 |

#### Alignment Verification

| Test | Description |
|------|-------------|
| test_alignment_all_orders | Orders 0-8 return properly aligned addresses |

#### Buddy Address Calculation

| Test | Description |
|------|-------------|
| test_buddy_address_calculation | Verify XOR-based buddy address math |

#### Coalescing Verification (Critical)

| Test | Description |
|------|-------------|
| test_coalesce_enables_larger_allocation | **Proves coalescing works** by allocating 4-page block after freeing 4 singles |
| test_recursive_coalescing | Free 8 pages → verify 4+ merges → allocate 8-page block |
| test_coalesce_with_lone_free_pages | The first proof with eight free single pages on the order-0 list (the state the former Jetson kexec boot left, removed in ADR 0018, #1109) |
| test_recursive_coalescing_with_lone_free_pages | The second proof in the same state |
| test_coalesce_any_free_order | Coalescing works regardless of free order (forward, reverse, interleaved) |

The two proofs count splits and merges of single pages, so they run with
the order-0 list emptied first (`order0_drain()` holds every free single
page and gives them back afterwards). Without that, free single pages
whose buddies are in use are handed out first: no split, and nothing to
merge with. A Jetson kexec boot (removed in ADR 0018) had about a hundred
such pages (104 to 132 in five captures, left by the carve-outs for the
inherited GPU state); QEMU has none and Pi 5 one. That is why both proofs
failed on every Jetson kexec suite boot (two of the #1109 known failures)
and passed in QEMU, on Pi 5 and after a Jetson UEFI-direct boot until
#1207. The `_with_lone_free_pages` tests create that state in QEMU.

#### Split Verification

| Test | Description |
|------|-------------|
| test_split_tracking | Verify split_count increases during allocation |
| test_split_creates_buddies | Splitting order N requires exactly N splits |

#### Merge Statistics

| Test | Description |
|------|-------------|
| test_merge_counting | Verify merge_count tracks coalescing operations |

#### Free List Integrity

| Test | Description |
|------|-------------|
| test_free_list_integrity | After alloc/free cycles, free counts sum correctly |

#### Fragmentation and Recovery

| Test | Description |
|------|-------------|
| test_fragmentation_recovery_large | 100 single pages → free all → allocate 64-page block |
| test_checkerboard_fragmentation | Checkerboard free pattern still coalesces fully |

#### Exhaustion and Recovery

| Test | Description |
|------|-------------|
| test_exhaustion_recovery | Allocate until OOM, free all, verify full recovery |

#### Edge Cases

| Test | Description |
|------|-------------|
| test_zero_alloc | Zero pages returns NULL |
| test_double_free_detected | Double-free warns but doesn't crash |
| test_memory_is_writable | Allocated memory can be written |
| test_large_allocation_writable | 16-page block is fully writable |

#### Statistics

| Test | Description |
|------|-------------|
| test_statistics_sane | Basic PMM stats are consistent |
| test_buddy_stats_operations | alloc_count and free_count track correctly |
| test_free_counts_sum_correctly | Sum of free_counts[order] × 2^order = total free pages |

#### Stress Tests

| Test | Description |
|------|-------------|
| test_no_memory_leak | 500 alloc/free cycles don't leak memory |
| test_mixed_workload_stress | Complex allocation pattern with proper size tracking |

#### Free-List Consistency (#1207)

| Test | Description |
|------|-------------|
| test_add_region_leaves_out_partial_last_page | A region whose end is not page-aligned does not list the page holding the end |
| test_free_does_not_merge_with_split_buddy | A free does not merge with a buddy range that is free page by page but is two smaller blocks |
| test_free_rejects_range_holding_a_free_page | A free whose range holds an already-free page is rejected |
| test_verify_reports_a_cleared_link | The free-list verifier reports a cleared next link once, and nothing once it is restored |
| test_verify_dump_reads_only_free_heap_pages | The verifier's dump reads only free pages inside the heap |

On the allocator before #1207's fix, the second test followed by a run of
single-page allocations reproduces the #1207 halt in QEMU (data abort,
ESR 0x96000044, FAR `&block_state[...]` computed from `PMM_ALLOC_FAIL`).

**Test API:**
- `pmm_get_buddy_stats()` exposes internal buddy state for testing
- `pmm_test_add_region()` and `pmm_free_block_order()` (`pmm_internal.h`, for `kernel/tests` only) add a region the way `pmm_init` does and report the order of the listed block at an address
- Tests verify actual behavior (coalescing enables larger allocations), not just page counts

### LittleFS Tests (`kernel/tests/test_littlefs.c`)

Validates the filesystem stack including block device abstraction, RAM disk driver, LittleFS wrapper, and VFS mount point integration. Tests run via Unity framework (26 tests total).

#### RAM Disk Tests

| Test | Description |
|------|-------------|
| test_ramdisk_create | Create RAM disk with specified geometry, verify block size/count |
| test_ramdisk_read_write | Write pattern to block, read back and verify contents match |
| test_ramdisk_erase | Erase block, verify memory reset to 0xFF (flash erased state) |

#### LittleFS Mount Tests

| Test | Description |
|------|-------------|
| test_lfs_format_mount | Format device, mount LittleFS, unmount |
| test_lfs_remount | Format, mount, unmount, remount without format |
| test_lfs_stat | Get filesystem statistics (total blocks, used blocks) |

#### File Operation Tests

| Test | Description |
|------|-------------|
| test_lfs_file_create_write | Create file with LFS_O_CREAT, write content, close |
| test_lfs_file_read | Write file, reopen for read, verify contents |
| test_lfs_file_seek_size | Test file size and seek (SET, CUR) operations |
| test_lfs_file_truncate | Truncate file to smaller size, verify content preserved up to size |
| test_lfs_rename | Rename file, verify old path gone and new path exists |
| test_lfs_append_mode | Multiple opens with LFS_O_APPEND, verify content accumulates |
| test_lfs_offset_read | Seek to offsets, read partial content, verify streaming reads |

#### Directory Operation Tests

| Test | Description |
|------|-------------|
| test_lfs_mkdir | Create directory, verify via stat |
| test_lfs_dir_list | Create files/dirs, list directory, verify entries found |
| test_lfs_remove | Create file, verify exists, remove, verify gone |

#### VFS Mount Point Tests

| Test | Description |
|------|-------------|
| test_vfs_mount_lookup | Verify /mnt and /mnt/files nodes exist with correct types |
| test_vfs_mount_read_file | Read file via vfs_read_path() through mount point |
| test_vfs_mount_list_dir | List directory via vfs_list_path() through mount point |

#### VFS Mount Context Tests

| Test | Description |
|------|-------------|
| test_vfs_get_mount_ctx | Retrieve mount context and subpath from VFS path |
| test_vfs_read_with_offset | Read file at different offsets via vfs_read_path() |

#### Write Through Mount Point Tests

| Test | Description |
|------|-------------|
| test_write_through_mount | Create file via mount context, read back through VFS |
| test_mkdir_through_mount | Create directory via mount context, verify via stat |
| test_rename_through_mount | Rename file via mount context, verify old/new paths |
| test_truncate_through_mount | Truncate file via mount context, verify size changed |
| test_append_through_mount | Append to file via mount context, verify content accumulated |

**Test Notes:**
- Each test creates its own isolated RAM disk and LittleFS mount
- Tests verify actual data round-trips, not just API success
- VFS tests use the mount created during kernel boot in main.c
- RAM disk tests verify flash semantics (erase-before-write, 0xFF erased state)
- Write tests clean up created files after verification

### Shell Tests (`kernel/tests/test_shell.c`)

Validates shell command dispatch, argument parsing, working directory management, path resolution, file utility commands, and the file-driven help system. Tests run via Unity framework (238 tests total).

#### Scheduler Runtime Model Tests

| Test | Description |
|------|-------------|
| test_shell_cmd_sched_model_lifecycle | `sched model` load, activate, rollback and clear for the `mlp`, `ppo` and `config` kinds (`AI_SCHED=ON`) |
| test_shell_cmd_sched_thresholds_lifecycle | The same commands for the `thresholds` kind (`AI_SCHED=ON`) |
| test_shell_cmd_sched_rebalance_lifecycle | The same commands for the `rebalance` kind (`AI_SCHED=ON`) |
| test_sched_gpu_path_skipped_with_runtime_model | With `gpu use sched` on, an active runtime MLP serves the pass with no GPU attempt and `sched stats` says so; after clearing, the pass tries the GPU (`AI_SCHED=ON`, #1113) |

#### Command Dispatch Tests

| Test | Description |
|------|-------------|
| test_shell_empty_command | Empty command returns 0 |
| test_shell_whitespace_only | Whitespace-only returns 0 |
| test_shell_unknown_command | Unknown command returns -1 |

#### Basic Commands

| Test | Description |
|------|-------------|
| test_shell_cmd_clear | `clear` executes successfully |
| test_shell_cmd_uptime | `uptime` executes successfully |

#### VFS Command Error Cases

| Test | Description |
|------|-------------|
| test_shell_cmd_ls_nonexistent | `ls /nonexistent` returns -1 |
| test_shell_cmd_cat_no_args | `cat` with no args returns -1 |
| test_shell_cmd_cat_nonexistent | `cat /nonexistent` returns -1 |
| test_shell_cmd_cat_directory | `cat /sys` (directory) returns -1 |

#### VFS Command Success Cases

| Test | Description |
|------|-------------|
| test_shell_cmd_ls_root | `ls /` lists root directory |
| test_shell_cmd_ls_sys | `ls /sys` lists sys directory |
| test_shell_cmd_cat_sys_memory | `cat /sys/memory` reads file |
| test_shell_cmd_cat_sys_cpus | `cat /sys/cpus` reads file |

#### Verbose Status Commands

| Test | Description |
|------|-------------|
| test_shell_cmd_help | `help` lists commands |
| test_shell_cmd_mem | `mem` shows memory stats |
| test_shell_cmd_tasks | `tasks` shows task list |
| test_shell_cmd_cpu | `cpu` shows CPU info |
| test_shell_cmd_vmm | `vmm` shows virtual memory |
| test_shell_cmd_ipc | `ipc` shows IPC stats |
| test_shell_cmd_model | `model` shows model memory |
| test_shell_cmd_dtb | `dtb` shows device tree |

#### Component Command Tests

| Test | Description |
|------|-------------|
| test_shell_cmd_component_help | `component` shows help |
| test_shell_cmd_component_list_empty | `component list` shows empty list |
| test_shell_cmd_component_register_missing_args | Missing args returns -1 |
| test_shell_cmd_component_register_valid | Valid registration succeeds |
| test_shell_cmd_component_register_invalid_type | Invalid type returns -1 |
| test_shell_cmd_component_unregister_missing_args | Missing args returns -1 |
| test_shell_cmd_component_unregister_invalid | Invalid index returns -1 |
| test_shell_cmd_component_unregister_valid | Valid unregister succeeds |
| test_shell_cmd_component_status_missing_args | Missing args returns -1 |
| test_shell_cmd_component_status_by_index | Status by index works |
| test_shell_cmd_component_status_not_found | Nonexistent name returns -1 |
| test_shell_cmd_component_unknown_subcmd | Unknown subcommand returns -1 |

#### Run and Kill Commands

| Test | Description |
|------|-------------|
| test_shell_cmd_run_unknown_program | Unknown program returns -1 |
| test_shell_cmd_kill_no_args | No args returns -1 |
| test_shell_cmd_kill_invalid_pid | Invalid PID returns -1 |
| test_shell_cmd_kill_nonexistent_pid | Nonexistent PID returns -1 |

#### Argument Parsing Tests

| Test | Description |
|------|-------------|
| test_shell_extra_whitespace | Extra whitespace handled correctly |
| test_shell_args_with_spaces | Args with spaces between handled |
| test_shell_register_external_command | External command registration works |

#### Working Directory Tests (pwd, cd)

| Test | Description |
|------|-------------|
| test_shell_cmd_pwd | `pwd` prints current directory |
| test_shell_cmd_cd_root | `cd /` goes to root |
| test_shell_cmd_cd_no_arg | `cd` (no arg) goes to root |
| test_shell_cmd_cd_valid_dir | `cd /sys` changes to /sys |
| test_shell_cmd_cd_nonexistent | `cd /nonexistent` returns -1 |
| test_shell_cmd_cd_file | `cd /sys/memory` (file, not dir) returns -1 |
| test_shell_cmd_cd_dotdot | `cd ..` goes to parent |
| test_shell_cmd_cd_dotdot_at_root | `cd ..` at root stays at root |
| test_shell_cmd_cd_dot | `cd .` stays in current dir |

#### Relative Path Resolution Tests

| Test | Description |
|------|-------------|
| test_shell_cmd_ls_cwd | `ls` (no arg) lists cwd |
| test_shell_cmd_ls_relative | `ls sys` from root lists /sys |
| test_shell_cmd_ls_dot | `ls .` lists cwd |
| test_shell_cmd_ls_dotdot | `ls ..` lists parent |
| test_shell_cmd_cat_relative | `cat memory` from /sys reads /sys/memory |
| test_shell_path_complex | Complex path `/sys/../proc/../sys` resolves correctly |
| test_shell_path_trailing_slash | Trailing slashes handled |
| test_shell_path_double_slash | Double slashes `//` handled |

#### Mount Point Path Tests

| Test | Description |
|------|-------------|
| test_shell_cmd_cd_mount_subdir | `cd /mnt/files` works |
| test_shell_mount_relative_path | `cat hello.txt` from /mnt/files works |
| test_shell_cmd_df_cwd | `df` with cwd in mount shows filesystem stats |

#### File Utility Command Tests

Tests for the file utility commands verify actual functionality, not just return codes. For example, `cp` tests verify file content is identical after copying, and `touch` tests verify file size is 0 bytes.

| Test | Description |
|------|-------------|
| test_shell_cmd_touch | `touch` creates empty file with verified 0-byte size |
| test_shell_cmd_touch_existing | `touch` on existing file does NOT truncate content |
| test_shell_cmd_cp | `cp` copies file contents (verified via VFS read) |
| test_shell_cmd_cp_binary | `cp` preserves binary content byte-for-byte (memcmp) |
| test_shell_cmd_cp_not_found | `cp` nonexistent file returns -1 |
| test_shell_cmd_cp_missing_args | `cp` without args returns -1 |
| test_shell_cmd_stat_file | `stat` shows file info with verified size > 0 |
| test_shell_cmd_stat_dir | `stat` shows directory info |
| test_shell_cmd_stat_not_found | `stat` nonexistent path returns -1 |
| test_shell_cmd_stat_virtual | `stat` works on virtual files (/sys/memory) |
| test_shell_cmd_stat_missing_args | `stat` without args returns -1 |
| test_shell_cmd_tree | `tree` shows recursive directory listing |
| test_shell_cmd_tree_subdir | `tree` lists nested subdirectories |
| test_shell_cmd_tree_depth | `tree` respects depth limit |
| test_shell_cmd_tree_virtual | `tree /sys` lists virtual directory |
| test_shell_cmd_tree_root | `tree /` with depth limit works |
| test_shell_cmd_wc | `wc` counts lines, words, bytes |
| test_shell_cmd_wc_known_content | `wc` on known file executes correctly |
| test_shell_cmd_wc_not_found | `wc` nonexistent file returns -1 |
| test_shell_cmd_wc_missing_args | `wc` without args returns -1 |
| test_shell_cmd_hexdump | `hexdump` shows hex and ASCII output |
| test_shell_cmd_hexdump_offset | `hexdump` respects offset parameter |
| test_shell_cmd_hexdump_middle | `hexdump` with offset in middle of file |
| test_shell_cmd_hexdump_not_found | `hexdump` nonexistent file returns -1 |
| test_shell_cmd_hexdump_missing_args | `hexdump` without args returns -1 |
| test_shell_cmd_grep | `grep Hello` finds pattern at start |
| test_shell_cmd_grep_middle | `grep from` finds pattern in middle |
| test_shell_cmd_grep_case | `grep hello` (lowercase) shows 0 matches |
| test_shell_cmd_grep_no_match | `grep NOTFOUND` shows "(0 matches)" |
| test_shell_cmd_grep_not_found | `grep` on nonexistent file returns -1 |
| test_shell_cmd_grep_missing_args | `grep` without pattern/file returns -1 |
| test_shell_cmd_grep_multiline | `grep` on multiline file works |
| test_shell_cmd_find | `find hello.txt` locates exact match |
| test_shell_cmd_find_wildcard | `find *.txt` matches with trailing wildcard |
| test_shell_cmd_find_leading_wildcard | `find *lo.txt` matches with leading wildcard |
| test_shell_cmd_find_no_match | `find *.xyz` shows "(0 files found)" |
| test_shell_cmd_find_question | `find hell?.txt` matches single char wildcard |
| test_shell_cmd_find_subdir | `find` recursively searches subdirectories |
| test_shell_cmd_find_missing_args | `find` without args returns -1 |
| test_shell_cmd_find_nonmount | `find /sys` returns -1 (not a mounted FS) |

#### Help System Tests

Tests for the file-driven help system that stores help text in `/mnt/files/help/*.txt`:

| Test | Description |
|------|-------------|
| test_shell_cmd_help_list | `help` lists all commands |
| test_shell_cmd_help_valid | `help cp` shows detailed help (verified for cp, ls, grep) |
| test_shell_cmd_help_unknown | `help nonexistent_command` returns -1 |
| test_shell_help_files_exist | Help files exist at `/mnt/files/help/cp.txt`, etc. |
| test_shell_help_file_content | Help files contain substantial content (>50 bytes) |
| test_shell_help_dir_listing | `ls /mnt/files/help` shows help files |

**Test Notes:**
- Tests reset cwd to `/` after each test to avoid state leakage
- Path resolution tests verify both virtual directories and mount points
- Error cases verify proper error codes and messages
- Each test uses `shell_execute()` for programmatic command execution

### Integration Tests (`kernel/tests/test_integration.c`)

Multi-core integration tests that exercise the scheduler with actual tasks running across CPUs. Unlike unit tests, these require the full scheduler infrastructure to be running. Tests run via Unity framework (5 tests total).

| Test | Description |
|------|-------------|
| test_multicore_basic | Distribute 3 tasks to CPUs 1, 2, 3 and verify all complete |
| test_task_migration | Create task on CPU 1, migrate to CPU 3 while blocker runs, verify runs on CPU 3 |
| test_stress_multicpu | Create 6 tasks across CPUs 1, 2, 3 (2 per CPU), verify all complete |
| test_lock_contention | 3 tasks contending on same spinlock, verify no race conditions |
| test_task_lifecycle | Rapid create/destroy of 8 tasks, verify memory reclaimed |

**Test Notes:**
- Tests create real tasks on secondary CPUs (not CPU 0 where main runs)
- Uses spinlock-protected test state for cross-core coordination
- Task migration test verifies `sched_migrate_task()` moves READY tasks between run queues
- Lock contention test counts atomic increments to detect race conditions
- Lifecycle test checks PMM free pages before/after to detect memory leaks

#### Harness-driven dormancy recovery (#216 Tier 3, Pi 5 only)

`tearDown()` in `test_integration.c` watches `sched_diag[c].idle_loops`
for every secondary CPU after each test completes. If a CPU's idle
counter is unchanged across `DORMANCY_STALL_THRESHOLD` (default 3)
consecutive `tearDown` calls, the harness:

1. Emits `[dormancy-enter] CPU N dormant at <test_name>` to UART so
   the log pins which test wedged the CPU.
2. Calls `cpu_supervisor_resurrect((uint32_t)c)` inline to drain the
   dormant CPU's run queue and re-issue PSCI CPU_ON.
3. Emits `[dormancy-recover-attempt] CPU N rc=<code>` so the recovery
   outcome is in the log.
4. On a later `tearDown` where the CPU's idle counter resumes, emits
   `[dormancy-recover] CPU N resumed at <test_name>`.

The auto-recovery exists because the always-on Tier 2 CPU supervisor
task (`kernel/sched/cpu_supervisor.c`) is gated on `!ENABLE_BOOT_TESTS`
— scheduler tests assert exact CPU 0 ready-counts and the
supervisor's CPU 0 background task would perturb them. The harness
fires the same recovery driver inline so multi-CPU test suites
survive a per-test fault without losing the rest of the run.

**Effect on test reproducibility:** if test N wedges CPU 1, tests
N+1 through N+4 see CPU 1 dormant before recovery fires. Cross-CPU
tests in that window may exit early reporting "no progress on CPU 1"
but won't false-fail the suite. Runs are reproducible enough for
regression detection but exact per-test cycle counts are not.

**Tasks left on a dormant CPU's queue are leaked**, not migrated —
the fault that killed the CPU may have left them in indeterminate
state; auto-migration would risk propagating corruption. The
diagnostic UART line above pins the culprit test before recovery
scrubs the queue.

See `kernel/sched/cpu_supervisor.c`, `kernel/include/cpu_supervisor.h`,
and the `cpu resurrect <N>` shell subcommand in `docs/shell.md` for
the manual recovery path used by hardware operators.

### FFI Tests (`runtime/src/lib.rs`)

Validates the Rust/C FFI boundary by exercising all FFI functions from the Rust side:

| Test | Description |
|------|-------------|
| alloc_pages/free_pages | Allocate 1 page via FFI, free it |
| alloc_pages (4 pages) | Allocate multiple pages, free them |
| slm_print | Print via FFI (verified by output appearing) |
| get_time_ns | Call time function without crash |
| slm_task_create | Create task with Rust entry function |
| msg_send | Send message to test queue |
| msg_recv | Receive message, verify content matches |

**Test Implementation Details:**

- Tests run from `rust_run_tests()` called from C after IPC tests
- Uses `slm_ffi_get_test_queue()` to get a message queue for IPC testing
- Task creation test spawns a real task with a Rust `extern "C"` entry point
- FFI type validation runs during `rust_init()` before these tests

**Additional Validation:**

The Rust runtime also validates FFI types at two levels:

1. **Compile-time**: `const _: () = { assert!(...) }` blocks verify type sizes
2. **Runtime**: `rust_ffi_validate()` verifies error codes and flag values match C

---

## Writing New Tests

### Adding Tests to Existing Suites

Follow the pattern in `vmm_run_tests()`:

```c
{
    /* Test description */
    bool condition = /* test logic */;

    if (condition) {
        uart_printf("  [PASS] Test description\n");
    } else {
        uart_printf("  [FAIL] Test description - details\n");
        errors++;
    }
}
```

### Creating New Test Suites (C)

1. Create a test function: `static int <subsystem>_run_tests(void)`
2. Use `[PASS]`/`[FAIL]` markers for individual tests
3. Print `[INFO] <name> tests passed` on success
4. Call from the subsystem's init function or main
5. Update this document

### Adding FFI Tests (Rust)

Add tests to `rust_run_tests()` in `runtime/src/lib.rs`:

```rust
// Test N: Description
{
    let result = /* call FFI function */;
    let passed = /* verify result */;
    print_test_result(b"test name\0", passed);
    if !passed { failures += 1; }
}
```

Use the `print_test_result()` helper to maintain consistent output format.

---

## Testing Progression Plan

### Phase 1: Inline Tests (Manual + `make test`)

- **Status**: Complete
- Tests ran inline during subsystem initialization
- `make test` provides automated pass/fail detection
- Manual verification via `make run` for debugging

### Phase 2: Unity Test Framework

- **Status**: Complete (December 2025)
- Unity test framework added to `kernel/tests/`
- Test suites separated into individual files
- Centralized test harness runs all suites
- Test result summary (X passed, Y failed) per suite

### Phase 3: Test Runner Script

- **Trigger**: When test configuration becomes complex
- Create `scripts/run-tests.sh` or `scripts/run-tests.py`
- Support test filtering, verbose output, timing
- Generate machine-readable results (JSON/JUnit XML)

### Phase 4: CI/CD Integration

- **Status**: Local CI via `/ci` Claude Code slash command
- `.claude/commands/ci.md` — clean-build + test sweep across ARM64 and x86-64 QEMU targets, plus a Jetson build with real AI weights, the test suite again with `AI_SCHED=ON`, runtime host tests, the C brace check, `make test-build-order` for the configure order under `make -j`, and `make test-jetson-uefi-layout` for boot invariants in the Jetson build that the QEMU test suite doesn't cover
- Uses ARM semihosting (ARM64) / `isa-debug-exit` (x86-64) for clean QEMU exit
- The prior GitHub Actions workflow was retired; the workflow YAMLs were removed from the tree (there is no `.github/workflows/` directory) and the config is archived at `docs/archive/ci-cd.md`.

---

## Design Decisions

### Separate Test and Shell Builds

**Decision**: Tests are enabled via compile-time flag `ENABLE_BOOT_TESTS`, creating two distinct kernel builds.

**Rationale**:
- Interactive shell should not be delayed by test execution
- Test failures should be caught by CI, not observed during manual testing
- Semihosting exit requires knowing in advance whether tests will run
- Separate builds allow optimization of each use case

**Implementation**:
- `CMakeLists.txt` defines `option(ENABLE_BOOT_TESTS ...)` (default OFF)
- `make test` builds with `-DENABLE_BOOT_TESTS=ON`
- `make shell` builds without the flag (default OFF)
- Separate build directories prevent conflicts: `build/kernel` vs `build/kernel-test`

### QEMU-Based Testing

**Decision**: All automated tests run in QEMU, not on real hardware.

**Rationale**:
- Reproducible environment
- No hardware required for CI
- Fast iteration

**Trade-off**: May miss hardware-specific bugs. Real hardware testing should be added in Phase 4.

### Semihosting for Test Exit

**Behavior**:
- Test kernel always exits via ARM semihosting after tests complete
- Exit code 0 = all tests passed
- Exit code 1 = one or more tests failed

This enables two distinct usage modes:

| Target | Use Case | Behavior |
|--------|----------|----------|
| `make test` | CI/CD automation | QEMU exits with pass/fail exit code |
| `make shell` | Interactive use | Boots directly to shell (no tests) |

**`make test` Implementation**:
1. Builds test kernel with `ENABLE_BOOT_TESTS=ON`
2. Runs QEMU with `-semihosting` flag
3. Captures output to `build/test-output.log`
4. Uses QEMU exit code to determine pass/fail
5. Falls back to output parsing for crash detection

**`make shell` Implementation**:
1. Builds normal kernel (no `ENABLE_BOOT_TESTS`)
2. Runs QEMU without timeout
3. Shell is immediately available
4. User interacts, exits via `Ctrl-A X`

**Note**: Semihosting is only compiled for QEMU builds (`ENABLE_SEMIHOSTING=1` when `PLATFORM=QEMU_VIRT`). On real hardware (Jetson), the HLT instruction would cause a fault, so semihosting calls are compile-time disabled.

---

## Test Output Location

- **Log file**: `build/test-output.log`
- Contains full kernel output from test run
- Useful for debugging test failures

---

## Troubleshooting

### Tests timeout but don't complete

- Increase `TEST_TIMEOUT` in Makefile
- Check if kernel is hanging before tests run
- Run `make run` to see full output interactively

### "UNKNOWN - Could not determine test status"

- Tests may not have run (crash before reaching them)
- Check `build/test-output.log` for panic or exception output
- Ensure test suite prints `[INFO] <name> tests passed`

### Tests pass locally but fail in CI

- Check for timing-sensitive tests
- Ensure CI environment matches local (QEMU version, CPU count)
- Add debug output to identify differences

---

*Created: December 2025*
*Last updated: December 2025*
