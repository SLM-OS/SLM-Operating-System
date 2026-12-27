# Claude Code Notes for SLM-OS Project

Project-wide notes and reminders. See also:
- `kernel/CLAUDE.md` — Kernel-specific (C, assembly)
- `runtime/CLAUDE.md` — Runtime-specific (Rust)

---

## Documentation

Ignore files under `docs/archive/` unless specifically told to look at them. Archived documents are outdated and may contradict current state.

---

## Build, Deploy, and Test

Use the `/deploy-and-test` skill (`.claude/skills/deploy-and-test/SKILL.md`) when building, deploying to Pi 5 or Jetson hardware, and capturing boot/test output. This skill orchestrates the labctl MCP tools (sdwire_update, power_cycle, serial_capture, boot_test) for the full deploy cycle; on a Jetson it runs `scripts/jetson-uefi-deploy.sh` on the host, which copies the image over SSH to the board's SD Linux and onto the NVMe ESP (the one SSH exception, see "labctl Is the Only Hardware Interface").

For iterative hardware debugging between skill deploys, use the labctl MCP tools directly:
- `sdwire_update` — flash kernel + rename/delete files on SD card
- `boot_test` — automated multi-boot reliability testing
- `serial_capture` — capture boot output with pattern matching
- `serial_send` — send commands to the shell and capture responses

---

## Git Commits and Merges

Work on a branch, never on `main`: commit there and open a PR into `main`. An agent merges the PR only when its task's instructions say to merge and all four gates below have passed; otherwise it opens the PR and stops.

1. the task's critics pass: the reviewers the task's instructions name (for example blind critic agents); a task that names none has only the other three gates;
2. `make test` passes on the PR's final head, run through a login shell (`bash -lc 'make test'`);
3. CI passes on the PR;
4. hardware verification has passed, where the Post-Change Checklist requires it (step 4, and the boot series under "Reliability Testing"). A series that is incomplete or had a failed boot has not passed: report it and leave the PR open.

Merge with a squash merge. A PR merges with the latest `origin/main` merged in: gates 2 and 3 must pass on that result. Hardware verification is repeated only if the incoming `main` changes touch code the hardware test exercised (defined in the Post-Change Checklist, step 4).

- **Bringing an open PR up to date:** merge `origin/main` into the branch and push with a plain `git push`. A rebased branch that is already pushed would need a force push, which agents don't do; the squash merge drops the merge commit anyway.
- **Required checks:** the checks required on `main` are set in a GitHub ruleset by job name: `summary`, `host-test`, `qemu-test-default`, `qemu-test-NET_SSHD=ON`, `qemu-test-steal-races`, `qemu-test-board-config`, `qemu-test-el0-preempt`, `qemu-test-X86_64`, `test-sched-wake-QEMU_VIRT`, `test-sched-wake-X86_64`. Renaming or removing one of these jobs blocks every PR until the owner updates the ruleset, so a PR that does so says so in its description and asks the owner to update it.
- **Later commits on the PR** (review fixes) are code changes like any other: the Post-Change Checklist applies to them, so a fix that affects Pi 5 or a Jetson is verified on the hardware again (step 4), and one that touches only docs, comments, host tools, CI or tests that are not in the image is not.

---

## Agent File Edits and Shell Output

- Agents change tracked files with the Edit tool, never with shell writes (`cat`, heredocs, redirects, `sed -i`, scripts). The rule covers changes to existing tracked files: copying new raw evidence files (captures, logs) into `docs/evidence/` with `cp` is allowed.
- **If a command is refused, stop and ask** (a denied permission, the auto-mode check, a tool that declines the call). Never redo it with another tool, script, wrapper or subagent. Put this rule in the brief of every agent started.
- Never print shell startup files or the environment; grep for the specific line needed.
- **Evidence scrub:** before committing files under `docs/evidence/`, replace MAC addresses with `<mac>` and home-directory paths (`/home/<user>`) with `~`: `python3 scripts/check-evidence-scrub.py --fix <file>...`, run while the files are new and before any manifest or `SHA256SUMS` is written over them. The script is the sanctioned tool for removing MAC addresses and home paths from evidence, and an exception to the no-shell-writes rule above: `--fix` may also change evidence files that are already tracked. `make check-evidence-scrub` (in `make test` and CI's `host-test`) fails on either pattern, archive members included; it does not know every form (`docs/testing.md` lists what it misses, such as bare 12-digit MACs and `-home-<user>-` directory names), so look for those by eye. A new `.log` file is ignored by git: `git add -f` it before the check. Copies in git history stay as they are (no history rewrite).

---

## Formatting Issues

### ASCII Box Diagrams

**Issue:** When creating ASCII art boxes with text, sometimes an extra space is added on lines with text, causing misalignment with the box borders.

**Example of correct formatting:**
```
┌─────────────────────────────────────────────────────────────────────┐
│  EL3 - Secure Monitor                                    (Highest)  │
│  - Only level that can switch security states                       │
├─────────────────────────────────────────────────────────────────────┤
│  EL2 - Hypervisor                                                   │
└─────────────────────────────────────────────────────────────────────┘
```

**Watch for:** Inconsistent spacing between the `│` border and the text content. All lines within a box should have consistent left padding.

### TODO File Formatting

Use emoji markers for task status:

| Status | Marker | Example |
|--------|--------|---------|
| Completed | ✅ | `- ✅ Task completed` |
| Pending | ☐ | `- ☐ Task pending` |
| Blocked | 🔗 | `- ☐🔗 Task — requires M4` |
| Deferred | ⏸️ | `- ⏸️ Task — deferred to Phase 4` |
| Tracked in issue | 🎫 | `- ☐🎫 Task — #42` |

**Definitions:**
- **Pending** ☐ — Ready to work on now
- **Blocked** 🔗 — Waiting on dependency within this phase (combine with ☐ or ⏸️)
- **Deferred** ⏸️ — Postponed to a future phase (e.g., "deferred to Phase 5")
- **Tracked in issue** 🎫 — Covered by an open GitHub issue; append `— #N` with the issue number (combine with ☐/⏸️/🔗). For documents that describe a whole feature in one section (like `FUTURE.md`), put `**Tracking:** 🎫 #N` at the section level instead of on every bullet.

**Correct:**
```markdown
- ✅ Task completed
- ☐ Task pending
- ☐🔗 Task — requires M4 (pending, has dependency)
- ⏸️ Task — deferred to Phase 5
- ⏸️🔗 Task — deferred, had dependency when deferred
- ☐🎫 Task — #42 (pending, GitHub issue opened)
- ☐🔗🎫 Task — requires M4, tracked in #47
```

**Incorrect:**
```markdown
- [x] Task completed  ← Don't use this
- [ ] Task pending    ← Use ☐ instead
- ✓ Task completed    ← Don't use plain check symbol
- Deferred: Task      ← Use ⏸️ emoji instead
```

---

## Writing Style

### Avoid Second Person

Documentation will be submitted to an academic advisor. Avoid "you/your" language.

**Instead of:** "Your code runs here"
**Use:** "SLM-OS code runs here"

**Instead of:** "You must set the stack pointer"
**Use:** "The stack pointer must be set by boot code"

---

## Build System

### Prerequisites

- ARM GNU Toolchain (aarch64-none-elf-gcc) — for ARM64 platforms
- GCC (x86_64-linux-gnu) — for x86-64 platform
- GNU make
- CMake 3.20+
- QEMU (qemu-system-aarch64 for ARM, qemu-system-x86_64 for x86)
- grub-mkrescue — for x86-64 ISO creation (test and boot)
- clang-tidy — for `make check-braces`
- Rust toolchain with `aarch64-unknown-none` and `x86_64-unknown-none` targets — pinned by `rust-toolchain.toml` (rustup installs it automatically on first build)

### Build Commands

```bash
# From an agent's Bash tool or a script, run these through a login shell,
# e.g. bash -lc 'make test' (see Common Build Issues 2 below).
# Standard build targets (from project root):
make kernel          # Build kernel (default: QEMU_VIRT ARM64)
make kernel-clean    # Clean kernel build
make run             # Build and run in QEMU
make debug           # Build and run with GDB server
make test            # Build test kernel and run in QEMU; on ARM64 also runs
                     #   make runtime-test (host cargo tests, own target dir;
                     #   RUNTIME_TEST=OFF skips, =ON forces on X86_64); on
                     #   every platform runs make host-unit-tests (GA10B,
                     #   VBIOS, nvfw, Falcon, GSP, RPC, GSP-extract script,
                     #   brace-checker and CI-apt host tests; docs/testing.md)
                     #   and test-oplib-shaders (toolkit-free checks always; the
                     #   real shader build only when nvcc is found); checker
                     #   self-tests rerun only when their inputs changed
                     #   (SELFTESTS=all runs them all)
make check-braces    # clang-tidy brace rule on changed C lines, all platforms
                     #   (BRACES_BASE=<ref>; BRACES_ARGS=--all for the whole tree)
make test-sched-wake # forced cross-CPU wake tests that `make test` cannot
                     #   run (#1396; QEMU ARM64 or PLATFORM=X86_64; builds its
                     #   own test kernels with RACE_INJECT, SWITCH_WINDOW_TEST
                     #   and XWAKE_STRICT; docs/testing.md). On x86-64 its
                     #   apstart step (AP_NO_BOOT_TICK) also checks how the
                     #   secondary CPUs enter the scheduler (#1550). Run it
                     #   after a change to the idle loop, smp_notify_cpu(), the
                     #   reschedule interrupt handlers or x86-64 AP start-up
make test-x86-memmap PLATFORM=X86_64  # page allocator against the memory map,
                     #   in guests with RAM above 4 GB (#1553); an unfiltered
                     #   `make test PLATFORM=X86_64` runs it first
make test-user-copies # QEMU ARM64: the two user-copy runs `make test` cannot
                     #   hold (#1673, docs/testing.md "The two extra runs"): a
                     #   SLOT_TRACE=ON test kernel (a copy fault from EL0 leaves
                     #   TPIDR_EL0 alone) and a kernel that must panic when a
                     #   kernel level-1 slot is filled after the first user
                     #   process; CI runs it in the qemu-test-el0-preempt job
make test-sshd-jitter-only  # QEMU ARM64: boots a NET_SSHD=ON autostart kernel
                     #   jitter-only (dtb-randomness=off) and checks sshd and
                     #   host-key generation are refused, then seeded and
                     #   checks sshd starts (#1648, docs/security.md
                     #   "Jitter-only boots"); not part of `make test`, CI
                     #   runs it in the qemu-test-NET_SSHD=ON job

# x86-64 platform:
make kernel PLATFORM=X86_64    # Build for x86-64 (bare-metal, linked at 0x100000)
make test PLATFORM=X86_64      # Run x86-64 tests (creates GRUB ISO, uses isa-debug-exit)
make run PLATFORM=X86_64       # Run in QEMU (uses q35 machine, multiboot2 via ISO)
make test PLATFORM=X86_64 X86_ACCEL=kvm  # The same on the host CPU (KVM), also
                               #   for run/debug/test-sched-wake; default tcg,
                               #   as in CI (docs/building.md)

# x86-64 kexec paths (lab-only GPU research harness until #185, ADR 0018;
# Linux→SLM-OS handoff — for SEC2 unlock inheritance; not used on Jetson):
make kernel-kexec PLATFORM=X86_64     # Multiboot2 kexec build (linked at 0x20000000)
make kernel-bzimage PLATFORM=X86_64   # Linux-bzImage wrapper variant
make kexec-verify PLATFORM=X86_64     # 29-check structural validator for all 3 x86 builds
make kexec-deploy PLATFORM=X86_64     # scp ELF to test-pc + fire kexec (mb2 mode);
                                      #   agents don't run it (#1405)
# See docs/x86-64-gpu-inference-status.md §4.2.k for kexec investigation trail.

# Other platforms:
make kernel PLATFORM=RASPI5            # Raspberry Pi 5 (AI_SCHED ON by default)
make kernel PLATFORM=JETSON_ORIN_NANO  # Jetson Orin Nano (HW timer preempt
                                       #   ON by default; pass JETSON_HW_TICK=OFF
                                       #   on stock-BL31 dev kits — see #755;
                                       #   AI_SCHED ON by default; boots
                                       #   UEFI-direct only: deploy slmos.bin
                                       #   with scripts/jetson-uefi-deploy.sh)

# AI scheduler (adds MLP/PPO policies; default ON for Pi 5 and Jetson,
# OFF for QEMU and x86-64; AI_SCHED=OFF turns it off):
make kernel AI_SCHED=ON                        # QEMU ARM64 with AI scheduler
make test AI_SCHED=ON                          # Run tests with AI scheduler
make kernel PLATFORM=X86_64 AI_SCHED=ON        # x86-64 with AI scheduler (SSE)

# Lockdep-lite for C spinlocks (#1365, docs/lockdep.md): OFF in production
# images, ON by default in test kernels (both arches):
make test LOCKDEP=OFF                          # test kernel without lockdep
make kernel LOCKDEP=ON                         # production image with lockdep
make kernel PLATFORM=RASPI5 USER_BENCH=ON      # adds `ubench` (EL0 call and round trip cost, ARM64 only)

# SLM weight pager (#1534, docs/eviction.md): `slm pager`, for measuring
# eviction policies on real inference. OFF in production images, ON in test kernels:
make kernel PLATFORM=RASPI5 WEIGHT_PAGER=ON

# Coherency gauntlet switch (#1193, Pi 5 and Jetson only; default ON = current behavior):
make kernel PLATFORM=RASPI5 SETWAY_INVAL=OFF   # no post-MMU set/way loop on secondaries
```

The Makefile automatically selects the correct toolchain, QEMU binary, and QEMU machine settings based on `PLATFORM`. For x86-64, the test target creates a bootable GRUB ISO and uses `isa-debug-exit` for clean test termination.

**QEMU safeguards:** `make test` wraps QEMU in `systemd-run --user --scope` with `MemoryMax=3G` (prevents OOM crashes) and `CPUQuota=200%` (prevents runaway busy-spin tests from pegging all host cores), plus `timeout $(TEST_TIMEOUT)` for automatic termination: 600 s on every platform, CI's value (a hang guard, not a time budget: #1446, #1628). These are defined in the Makefile as `QEMU_GUARD` and `TEST_TIMEOUT`; on a host without a user systemd session `QEMU_GUARD` is empty and QEMU runs unwrapped. At most `TEST_CONCURRENCY` (default 2, `0` = no limit) of its QEMU runs execute at once on the host, over all of the user's worktrees; a run that prints `qemu-slot: ... waiting` is queued, not stuck, and the wait does not count against `TEST_TIMEOUT` (`docs/testing.md`, "Parallel runs").

**Which tests to run locally:** while iterating, run only the relevant tests (`make test TEST_FILTER=<test_a,test_b>`, or the one host-test target concerned); run the full `make test` once, on the final head before merging. CI runs the full suites on every PR.

**Don't rebuild the test kernel in a worktree whose `make test` is queued** (`qemu-slot: ... waiting`) or running. QEMU boots whatever image is in the build directory when its turn comes, so the queued run would test the other build and report it as its own. Wait for the run to end, or build with another `BUILD_DIR`.

**Always wrap direct QEMU invocations in `systemd-run` — `-m` alone is not sufficient to cap host memory.** On x86-64 TCG hosts the translation buffer (JIT code cache) defaults to ~1 GB and can grow further under heavy translation pressure. A CPU-bound test kernel (e.g. work-stealing benchmarks with many tasks and many iterations) has been observed to push the QEMU host process past **40 GB RSS** even with `-m 1G` — enough to OOM-kill unrelated processes and hang the machine. The `-m` flag only limits **guest** RAM; it does not limit the TCG code cache, device mappings, or QEMU's own heap.

Use the same wrapper `make test` uses:

```bash
systemd-run --user --scope -q \
    -p MemoryMax=3G -p CPUQuota=200% \
    timeout 600 \
    qemu-system-aarch64 -machine virt -cpu cortex-a76 \
    -smp cores=4 -m 1G -nographic -semihosting \
    -kernel build/kernel-test/slmos.elf < /dev/null
```

`< /dev/null` keeps keys typed in the terminal away from the test guest. `MemoryMax=3G` caps total process memory (the cgroup OOM-kills on overrun, producing exit code 137). `CPUQuota=200%` stops runaway busy loops from pegging every host core. `timeout` provides a wall-clock ceiling (600 s here, `make test`'s value). **Always prefer the Makefile targets (`make test`, `make run`, `make debug`)**: `make test` applies all three guards (the `systemd-run` cap only where a user systemd session exists), `make run` the `systemd-run` cap only (no timeout, it is interactive), and `make debug` none — hand-crafted QEMU commands are reserved for reproducing specific scenarios the Makefile can't express.

Caps to apply when QEMU must be run directly:

- `-m 1G` (ARM64 and x86-64) — guest RAM. Match `QEMU_MEMORY` in the Makefile.
- `-accel tcg,tb-size=128` — cap the TCG translation buffer at 128 MB (the second line of defense if systemd-run is unavailable for some reason).
- The `systemd-run` wrapper above — the *only* reliable hard cap on total process memory.

If `make test` fails with exit code **137** and the log contains only `Killed`, the cgroup OOM-killed QEMU. If it seems stuck, look for QEMU with `pgrep -af qemu-system`; a QEMU process this session started that uses more than a few GB RSS should be killed immediately by its PID (`kill -TERM <pid>`; escalate to `-KILL` if needed). Kill only QEMU processes this session started; report any other to the user.

### Clean Build Targets

Always use the Makefile's clean targets instead of manual `rm -rf`:

```bash
make kernel-clean            # Clean kernel build directory (build/kernel)
make kernel-test-clean       # Clean test kernel build directory (build/kernel-test)
```

When switching platforms or after significant changes, a clean rebuild ensures no stale objects:
```bash
make kernel-clean && make kernel PLATFORM=JETSON_ORIN_NANO
```

### Common Build Issues

1. **"Permission denied" during link**
   - Usually caused by stale QEMU process holding a lock on `slmos.elf`
   - **First step:** Look for running QEMU processes and kill the ones this session started, by PID (report any other to the user)
   - List them with `pgrep -af qemu-system` (the development host is native Linux)
   - The Makefile's `check-build-dir` target tries to detect this, but may not catch all cases
   - Manual fix: kill this session's QEMU processes by PID, then `make kernel-clean` and rebuild

2. **`make test` fails at once with a missing compiler or `cargo: command not found`**
   - Background and non-interactive shells (an agent's Bash tool, a script) don't load the login profile, so the ARM toolchain and `~/.cargo/bin` are not on PATH. The tests never run.
   - Run make through a login shell: `bash -lc 'make test'` (the same for `make runtime-test`, `make test-ga10b-bringup` and other targets).

---

## Jetson Hardware

**Board:** Jetson Orin Nano Super Developer Kit

**Status:** 🟢 Working — Boots UEFI-direct to the shell on both nano-1 and nano-2 at EL2 + VHE, console on UARTC. UEFI-direct is the only supported Jetson entry (ADR 0018, #1252); any other entry halts at the "unsupported entry" line (see "Boot: UEFI-direct only" below).

### Known Issues

**Spinlock / LSE Atomics (Solved):** On Cortex-A78AE, ARM LSE atomics (SWPALB) and exclusive operations (LDAXR/STXR) cause a Synchronous External Abort on pre-MMU, non-cacheable memory. Jetson originally defined `SPINLOCK_SKIP_LOCKING` unconditionally in `platform.h`, making every cacheable spinlock a no-op even after SMP + MMU were live — this surfaced as issue #166 (a `pmm_free_pages` free-list page fault during `bench stealing` with WORK_STEALING=ON). Jetson now shares Pi 5's runtime model: the `spinlock_hw_enabled` flag stays 0 until `vmm_init` finishes, keeping spinlocks barrier-only pre-MMU, then flips to 1 so real LDAXR/STXR run post-MMU and provide cross-CPU mutual exclusion on cacheable memory.

**GPU BAR0 (0x17000000):** reachable from NS EL2 once the GPU is powered. Early reads of NV_PMC_BOOT_0 took an external abort and were blamed on the CBB firewall; SLM-OS now powers GA10B up itself (`ga10b_cold_run`, #1088) and drives it through the GA10B driver in `kernel/gpu/nvidia/`.

**Exceptions Masked at Entry:** `boot.S` masks all exceptions (`msr daifset, #0xF`) as the first instruction at `primary_cpu`, before stack setup or BSS clear, so no interrupt left pending by the previous boot stage can be taken before VBAR is valid. (Added for stale Linux timer interrupts after kexec; kept as a boot invariant.)

**UART LSR Barrier:** `uart_tegra.c` issues `dsb sy` before each UARTC LSR (Line Status Register) read. Without it a speculative MMIO read returned stale LSR data, overran the TX FIFO and garbled the console (first seen after kexec; kept).

**SPAN/PAN Boot Invariant (#1079, #29):** Since ADR 0019 stage 1 part (a) (#1673) the kernel runs with PAN on, on every ARM64 platform: SCTLR.SPAN=0 and PSTATE.PAN=1. The Jetson block in `boot.S` sets both on the boot CPU (UEFI-direct enters with SPAN=1 and PAN=0, so the instructions change both), and `cpu_security_init_this_cpu()` (`kernel/arch/arm64/cpu_security.c`) sets them again on every CPU, secondaries included. The PAN state stays SLM-OS's own decision, not whatever the previous firmware left. **Kernel code never reads or writes a user pointer directly:** a direct access takes a permission fault (that was #1079 in reverse: a kexec from VHE Linux entered with PAN=1 while handlers still read user pointers). User memory is reached only through `copy_from_user()`, `copy_to_user()` and `strncpy_from_user()` (`kernel/include/uaccess.h`), which range-check and use `LDTR`/`STTR`; an index taken from a task is masked with `array_index_nospec()` (`kernel/include/nospec.h`) after its bounds check, at the place that indexes; in the Rust runtime with `nospec::index_nospec()` (`runtime/src/nospec.rs`: the model index in `loader::registry`, the block id in `mm::model_mem`). A handler's kernel buffer that must outlive a sleep is owned by the task (`sys_buf_alloc()` in `syscall.c`, freed by `task_destroy`), never by a local alone: a killed task runs no cleanup. `docs/security.md` "User memory and speculation" has the rest (CSV3, branch-history loop, the closed kernel level-1 table).

**MPIDR Boot-CPU Check Skipped on Jetson:** `boot.S` does not send an entering CPU other than MPIDR 0 to `secondary_spin` on Jetson, so the "unsupported entry" refusal is printed by whichever CPU a non-UEFI loader enters on instead of that CPU hanging silently. SMP bring-up resolves every CPU through `cpu_logical_map[]`, built from the CPU that entered, so nothing needs the entering CPU to be MPIDR 0.

**GPU Semaphore Fired Before Kernels Finished (Solved, #1145/#1338/#1292):** On GA10B a REPORT_SEMAPHORE release with FLUSH_DISABLE=0 does not wait for launched grids: in the v7 inline dispatcher (oplib, MNIST/sched/eviction v7 pipelines) NV_PGRAPH_STATUS read at the moment the semaphore matched was busy (0x01242001) on 140 of 140 dispatches, and after a GPU-program run 23 of 80 RMSNorm smokes read the 0xcafe prefill (correct 20 µs later). **Fix:** the trailing entry is WAIT_FOR_IDLE + INVALIDATE_SHADER_CACHES(DATA|FLUSH_DATA) + release (`ga10b_build_compute_drain_sema_release_pushbuffer`, the same drain as `ga10b_prog.c`'s `emit_drain`); GR idle at match on 140 of 140, 0 stale. Any new "launch then semaphore" pushbuffer must drain first (host test `test_v7_trailing_semaphore_is_drained`). `slm outcheck <handle>` compares 16 greedy tokens of the GPU program with the CPU path on one boot (`docs/deploy/jetson-uefi-direct.md`).

**CPU Cluster Frequency Sync (#1053, #26):** A Tegra234 cluster runs at its highest core's request. After a UEFI-direct boot the PSCI-booted cores request NDIV (CPU PLL multiplier) 157 (2009 MHz, above the table), so `tegra234_cpufreq_sync_to_boot_cpu()` (`kernel/drivers/tegra_cpufreq.c`, called from `smp_init`) moves every core to CPU 0's NDIV. The registers are at `0x0E002000 + 8 * (cluster * 4 + MPIDR.Aff1)`, 12.8 MHz per NDIV step. **Only touch those `id * 8` words: the `+4` words in between are unbacked, and reading one SErrors into EL3 ("Unhandled Exception in EL3"), which stops the board.** The `cpu` shell command prints each core's NDIV/MHz.

### History (kexec, removed in ADR 0018)

Jetson booted by kexec from L4T Linux until ADR 0018 (#1252). Issues specific to that path, kept as one-line history:

- **nvgpu RAS error (#9):** stale GPU DMA left by Linux's nvgpu made TF-A power off the CPU core; the kexec helper runtime-PM suspended the GPU first. UEFI-direct never runs nvgpu.
- **Stale interrupts, UART LSR, SPAN/PAN (#1079):** first seen after kexec; the fixes stay as the boot invariants above.
- **GPU L2 stale dirty lines (#1207):** nvgpu's dirty GA10B L2 lines were written back over PMM free-list heads at the first L2 flush; `ga10b_kexec_l2_flush_early()` flushed before `pmm_init`. Removed with the kexec path.
- **Cluster 1 at 115.2 MHz (#1053):** kexec offlined CPUs 1-5 and cluster 1 dropped to the NDIV floor (~12x slower); the NDIV sync above came from it.
- **Camera and RJ45 after kexec:** RCE rejected `CH_SETUP` with status=130 (#1296, cause never established), and the RJ45 was always refused (-21).

### CBB Firewall — Partially Bypassed

The CBB firewall has per-peripheral permissions. By running at **EL2 with VHE** enabled, SLM-OS can access UARTC, GICv3, and timer — enough to boot to the shell; GPU BAR0 (0x17000000) is reachable too once the GPU is powered (#1088). UARTA (40-pin header) remains blocked.

**Working approach (first reached in April 2026 through a kexec from Linux; UEFI-direct since #26):**
- UEFI hands control to SLM-OS's EFI stub at NS EL2
- Enable VHE (HCR_EL2.E2H=1, TGE=1) → transparent EL1 register redirection
- Use UARTC (0x0C280000) for serial console (input through the TCU HSP mailbox; in the lab, a CP2102 USB-serial adapter on the lab host)
- OP-TEE carveout at 0xBE-0xC2 skipped; ~6.7 GB usable across 3 regions

**SMP:**
- 6-core boot working via PSCI CPU_ON
- Root cause of prior failure: wrong MPIDR encoding. Jetson uses dual-cluster Aff2.Aff1: 0x000, 0x100, 0x200, 0x300, 0x10200, 0x10300
- All CPU-id resolution goes through `cpu_logical_map[]` (asm via `ARM64_GET_LOGICAL_CPU`, C via `cpu_logical_id()`); regression coverage in `kernel/tests/test_mpidr_lookup.c` (PR #647)
- A secondary CPU counts as running only once it has reported in itself; a PSCI CPU_ON success alone is not enough (#1692). One that does not report within 500 ms gets a WARN and no tasks until it does; the caches are coherent (#1193), so that WARN is a failure signal
- VHE set up on all secondary CPUs in `smp_boot.S`
- NC memory at 0xBDE00000 (2 MB, last block of region 1 before OP-TEE) for device DMA; cross-CPU shared data is cacheable (#1193, `docs/adr/0007-cross-cpu-coherency.md`)
- Cross-CPU task dispatch working — `bench smp` dispatches to all 6 CPUs. Under default `JETSON_HW_TICK=ON` build (PR #746/#755), secondaries WFI and wake from per-CPU PPI 26 timer IRQs and from the SGI_RESCHED that `smp_notify_cpu()` sends when work is queued to them (#1396). Under `JETSON_HW_TICK=OFF` cooperative fallback, secondaries WFE and wake from cross-CPU SEV.
- No cache maintenance on CPU-shared state (#1193); `cache.h` DC CVAC/CIVAC serves DMA, page tables and the caches-off `secondary_mmu_*` reads before secondary boot

**Preemptive multitasking:** Default `JETSON_HW_TICK=ON` build runs
true hardware quantum preemption at 100 Hz on every CPU under the
patched tegra234 BL31 (`tools/tfa-patches/0004-*`). Override with
`make kernel PLATFORM=JETSON_ORIN_NANO JETSON_HW_TICK=OFF` for
stock-BL31 / production-fused boards. Both lab Jetsons have the
patched BL31 (jetson-nano-1 confirmed 2026-12-15 by a live
hardware-tick check: `timer_handler_count` advancing at 100 Hz on a
`COOP_PREEMPT=OFF` build), so the default `JETSON_HW_TICK=ON` build
is right for both. `timdiag`'s "WFI timer wake: NOT VIABLE" line is
a fixed string, wrong on patched boards (#1537). Hardware verification on
UEFI-direct: the default image reached `slmos>` on 20/20 cold
`boot_test` boots on jetson-nano-2 (2026-12-03, kexec sunset parity
run, `docs/archive/structural/parity-2.md` C2). The earlier
10/10 `boot_test` result (2026-05-09) was on the former kexec
boot. See `docs/fact-sheets/preemption.md`.

**Boot: UEFI-direct only (#26, ADR 0018):** `make kernel PLATFORM=JETSON_ORIN_NANO` + `scripts/jetson-uefi-deploy.sh <ip>` (run from the host against the board's SD Linux over SSH, the one exception in "labctl Is the Only Hardware Interface") boots `slmos.bin` from the NVMe ESP (one-shot BootNext); the `/deploy-and-test` skill wraps it. On jetson-nano-2 UEFI-direct SLM-OS is also the persistent default since 2026-11-30 (BootOrder `0009,0001,...`, #25): a plain power cycle boots SLM-OS, and SD Linux is reached with F11 → "UEFI SD Device" (deploy guide, "Ways back to SD Linux"); jetson-nano-1's cold boot still reaches SD Linux. Full guide: `docs/deploy/jetson-uefi-direct.md`.
- Any other entry is refused: `kernel_main` calls `jetson_refuse_unsupported_entry()` right after `uart_init()`, before `dtb_parse`; it checks `boot_entry_supported(slmos_boot_source)` (`kernel/include/boot_source.h`), and on Jetson anything but `BOOT_SOURCE_UEFI` prints the banner, then `unsupported entry: Jetson boots UEFI-direct only (boot source: <direct load|unknown N>); halting`, masks DAIF and loops on `wfe` (no PSCI call, no reset). Only `boot.S`, CLREX/SEVL/WFE, the Tegra watchdog disable (kept so a refused boot stays halted) and `uart_init()` run before it; `make check-jetson-entry-order` keeps it there.
- UEFI loads the PE image anywhere (never at `0x80000000`); `efi_stub_entry` checks the UEFI memory map, runs ExitBootServices, copies the image to the link address and zeroes the BSS with the caches on (#25; only if `efi_prereloc_allowed()` finds the destination all EfiConventionalMemory and the stack outside it, else `boot.S` copies and clears caches off as the fallback; `prerelocated flag: 2|1` at boot), cleans by VA, and `boot.S` turns the MMU off. An unsafe destination returns `EFI_LOAD_ERROR` to the firmware instead of hanging.
- **Never use set/way cache maintenance or touch the stack after the MMU goes off on this path** — set/way does not reach the PoC; that was the old "RAS error in IOB" blocker. The RAS `ADDR` field shows PA bit 31 as bit 63.
- Every cold bring-up (EMC floor, GA10B, XUSB, PCIe C8 and the RJ45, camera I2C) runs on every Jetson boot, because the refusal guarantees a UEFI entry. ExitBootServices leaves those blocks unpowered, and touching an unpowered block's MMIO raises "Unhandled Exception in EL3", so each driver powers its block, or checks the power state its own bring-up recorded, before the first register access. BPMP `MRQ_PG`/`MRQ_CLK` state queries can't stand in for that check — they have read "off" for an XUSB that was running.
- USB networking works after a UEFI-direct boot (#1084): `xusb_t234_cold.c` powers XUSB through BPMP, programs the pads from fuses and waits for CNR (falcon boots from IFR firmware, nothing to load); the driver then enumerates the hub with `ADDRESS_DEVICE` BSR=0. **The lab Jetsons have no `usb0`:** the USB network dongles were removed from both in December 2026. Reach a board over the onboard RJ45, `eth0`, at labctl's `primary_ip`.
- The onboard RJ45 works after a UEFI-direct boot (#25): it is an RTL8168H on PCIe C8 (not EQOS), driven as `eth0`; DHCP, telnet and iperf3 (`iperf3 -s`) TCP/UDP at or above stock Linux (iperf3 TCP to / from the board: SLM-OS 941.5 / 940.6 Mbit/s, 2026-11-30; stock Linux 941.4 / 931.5; both on jetson-nano-2 with the same switch and server; link at 1000 Mb/s on 10/10 cold boots on each OS); 1 GiB `bulk` to-DUT about 0.2 % behind the Linux best case (Linux 9.127-9.320 s by boot). UEFI's ExitBootServices tears C8 down, so `tegra_pcie_c8_boot_hook()` (after `bpmp_init`) brings it up from cold: BPMP power first, then `vpcie3v3` (`VDD_3V3_PCIE`, AON GPIO PAA.05) on before PERST# (with it off the link stalls at LTSSM 0x03, the old April stall), REFCLK un-overridden, and Type 0 config for bus 1 (`make check-pcie-c8-cold-order`). **Never touch C8 or NIC MMIO without `tegra_pcie_c8_is_powered()` / `tegra_pcie_c8_link_is_up()` and a `tegra_pcie_c8_access_begin()/_end()` bracket** (root-port-only reads such as dumps and snapshots: `tegra_pcie_c8_powered_begin()`/`_end()`; `make check-c8-guard`): an unpowered C8 raises "Unhandled Exception in EL3". Refusals touch nothing and return -20 not powered, -21 not a UEFI boot (reachable only on QEMU DIRECT, since a non-UEFI Jetson boot halts at the refusal), -22 no BPMP; -23/-24 are failed bring-up / link (`pcie_c8_guard.h`). After a link loss the 8168 sends nothing until the MAC is reset and restarted, so the driver does that on every link up before opening the carrier. Not done: Realtek's PHY RAM code is not loaded (#1301, ROM code measured no worse), scatter-gather TX is off because the copy path is faster (#1302); `rtl ethtool` shows SG and RX VLAN offload as `[fixed]`, and Wake-on-LAN is disarmed at open and reported `d` (no wake-capable shutdown path). jetson-nano-2 boots UEFI-direct SLM-OS by default (BootOrder `0009,0001,...`; back to SD Linux with F11 → "UEFI SD Device"). Docs: `docs/networking.md` ("Onboard RJ45"), `docs/jetson-pcie-investigation.md`, `docs/deploy/jetson-uefi-direct.md`; evidence `docs/evidence/nic-25/`.
- The IMX219 camera works after a UEFI-direct boot (#1235): CHIP_ID, `csidiag`, Lua capture, sweep, flat-field and the MNIST demo. cam_i2c (`0x03180000`) is I2C3, not I2C2. `tegra_i2c_cam_boot_hook(bpmp_rc)` (`kernel/drivers/i2c/i2c_tegra_cold.c`), called from `main.c` after `bpmp_init`, runs `tegra_i2c_cold_run`, which sets the PLLP_OUT0 parent and the 136 MHz rate, enables the clock, pulses the reset and runs `tegra_i2c_init`. **Never touch cam_i2c MMIO before `tegra_i2c_bus_is_powered`**: `tegra_i2c_init` is not guarded and must only be reached through that cold run; the transfer entry points refuse, through `i2c_bus_acquire`, an unpowered bus with -6 (`TEGRA_I2C_ERR_NOT_POWERED`); a timed-out init sticks as -7 (`IMX219_ERR_BUS_WEDGED`); `camera_open` returns -4 (`slm.camera.ERR_NOT_POWERED`). `imx219_session.c` tracks the RCE channel and the sensor state separately, so a capture after `csidiag` or `imx219` streams again instead of failing with status=14 (hardware-shown for both, `31c64b4d`). It also holds a sleeping session mutex and the single register-write funnel `imx219_session_write_table`. `camstate` prints the camera clocks and power domains from BPMP queries only. Host checks: `make check-cam-i2c-cold-order`, `make check-imx219-session`.
- GPU compute works after a UEFI-direct boot (#1088): `main.c` runs `ga10b_cold_run()` (`kernel/gpu/nvidia/ga10b_cold.c`, steps follow nvgpu's power-on; `nvgpu cold [step]` from the shell) and the MNIST pipeline runs on an SLM-OS-created channel. FECS/GPCCS must be bootstrapped by the LS PMU RTOS: ACR-only bootstrap halts the ctxsw ucode with mailbox6=0x98 (Linux nvgpu without the LS PMU fails the same way).
- The sched/eviction GPU consumers and the operator library also work after a UEFI-direct boot (#1092): `step_policies` builds their v7 pipelines on the cold channel (`ga10b_cold_pipelines.c`, per-kind handoffs swapped in by `ensure_bringup` with the GPFIFO cursor carried over) and attaches the operator library to the channel's VM (`oplib_cold.c`). `nvgpu cold check` compares both pipelines with the CPU reference. **Never put an unconditional UART line on the per-dispatch path** (IRQs are masked under the dispatch lock): the #844 recovery prints cost ~146 ms per v7 dispatch until they moved behind `gpu debug on`. `make test` checks it (`scripts/check-gpu-lock-print.py`: no print reachable under `g_gpu_dispatch_lock` beyond `scripts/gpu-lock-print-allowlist.txt`), and `LOCKDEP=ON` test kernels print `LOCKDEP: uart-under-gpu-dispatch-lock ...` after a hold that printed (docs/testing.md). A silent board with live power was CPU 0 deadlocked in `net_pump` on a Rust spinlock held by a preempted task (#1093, fixed): Rust locks reached from IRQs-off paths must be IRQ-saving or try-locked (runtime/CLAUDE.md). `thermal` / `thermal log <ms>` print BPMP temperatures and per-CPU liveness. SLM-OS drives the fan (#1105, `kernel/drivers/tegra_fan.c`): nvfancontrol's quiet curve every 2 s from a task on the last CPU; `thermal fan [auto | <0-255>]` shows or overrides it.
- UEFI leaves the DTB above the RAM identity map (`0x2679DF000`); `vmm_map_firmware_dtb()` maps it read-only. Any PORTSC read-modify-write must start from `xhci_portsc_neutral()` — carrying PED (write-1-to-disable) disables the port.
- Models reach the kernel without a block driver (ADR 0002, `kernel/arch/arm64/efi_model.c`, `kernel/src/boot_models.c`): the stub reads `\slmos\models\*.gguf` through the firmware, NVMe first (780 ms, SD 68 s), and `slm load /boot/models/<name>.gguf` borrows the reserved pages.
- UEFI leaves EMC at 204 MHz; `main.c` asks BPMP's bandwidth manager for a 3199 MHz floor (`MRQ_BWMGR_INT`) right after `bpmp_init` (#1161). **Never set EMC with MRQ_CLK `set_rate`:** the next bandwidth-manager recompute (inside BPMP about 250 ms after the first request, or any `MRQ_BWMGR_INT` request) puts it back to 204 MHz; `make check-emc-rate-path` rejects it. Once the shell is up, the clock governor (`kernel/sched/cpu_boost.c`, `cpu_boost_tegra.c`, #39) owns that floor, the CPU clock and the GPU clock: CPU 730 MHz, GPU 306 MHz, EMC 204 MHz when idle; 1728 / 1020 / 3199 MHz during a prompt, an ONNX inference or an `slm` GPU check; CPU and EMC only (the GPU stays low) during a model load or while a CPU is busy. The clocks come down at least 1 s after the work ends, up to 30 s when a CPU keeps getting busy again within 10 s, and BPMP may hold the EMC up a few seconds longer; neither is a failed restore.
- **Run `clocks fixed` before any benchmark or power measurement on a Jetson.** In auto mode a short benchmark runs at the idle clocks (`bench context` reads 365 ns, not 161 ns), and the sched and eviction GPU dispatches never raise them. Confirm that it took effect: the command must not print `FAILED`, and `clocks` must show the mode as `fixed` (the line is padded: `mode       fixed`), `cpu ran at` about 1728 MHz on every core, `emc` 3199 MHz and `gpc0clk` 1020 MHz. Run `clocks` again after the measurement: the same rates and `0 clock changes since it was set`, or the figures don't count. The mode is lost at a reboot, so set it on every boot; `clocks auto`, `clocks emc <MHz>` and `cpu ndiv <n>` end it. The only exception is a measurement of what the governor does: idle power, the time a raise takes, the first second of a transfer, or energy per token in auto mode when the report gives the `clocks fixed` figure beside it. It runs in auto mode, and its report says so. Details: `docs/shell.md` "clocks (Jetson)"; the EMC drop counters are in `kernel/drivers/emc_hold.c`.
- **Before any measurement on a Jetson's SD Linux, check the power mode with `nvpmodel -q` and record it with the result.** The board keeps its mode across power cycles, so it may still be in the mode an earlier session set. A session that changes the mode for a measurement sets it back afterwards.
- Host checks: `make check-jetson-entry-order` (the refusal stays between `uart_init()` and `dtb_parse`), `make test-qemu-uefi` (QEMU AArch64 UEFI, in place + forced relocation, model delivery and its failure paths), `make test-jetson-uefi-layout`.

**Documentation:** `docs/jetson-boot.md`, `docs/deploy/jetson-uefi-direct.md`, `docs/adr/0018-jetson-uefi-direct-only.md`; history in `docs/archive/investigations/jetson-nvidia-support.md` and `docs/archive/investigations/jetson-el2-bringup.md`

### Reference Documentation

- [Carrier Board Specification (PDF)](https://developer.nvidia.com/downloads/assets/embedded/secure/jetson/orin_nano/docs/jetson_orin_nano_devkit_carrier_board_specification_sp.pdf) — Definitive pinouts for J14, J12, etc.
- [Developer Kit User Guide](https://developer.nvidia.com/embedded/learn/jetson-orin-nano-devkit-user-guide/howto.html)
- [JetsonHacks GPIO Pinout](https://jetsonhacks.com/nvidia-jetson-orin-nano-gpio-header-pinout/)
- [Orin TRM](https://developer.nvidia.com/orin-series-soc-technical-reference-manual) — Requires NVIDIA developer login
  - Local copy: `~/NVidiaDocs/Orin-TRM/` (`Orin-TRM_DP10508002_v1.2p_Part1.pdf` to `_Part9.pdf`)

### Serial Console Options

| Port | Address | Type | Connection | Status |
|------|---------|------|------------|--------|
| UARTA | 0x03100000 | NS16550 | 40-pin header pins 8/10 | BLOCKED by CBB (even at EL2) |
| UARTC | 0x0C280000 | NS16550 | Debug UART → CP2102 USB-serial adapter on the lab host | ✅ TX+RX working at EL2 |
| TCU | HSP mailbox 0x03C10000 | Combined UART (SPE firmware) | Console input path | Delivers console RX to SLM-OS |

**UARTC (Working):** UARTC at 0x0C280000 is accessible from EL2. TX writes directly to UARTC THR. RX arrives via the TCU HSP mailbox at 0x03C10000, which the SPE firmware fills with the bytes typed on the console. Both directions fully functional.

**Lab console:** each Jetson's console is a CP2102 USB-to-UART adapter on the lab host, registered in labctl as the board's console port (2026-12-08: jetson-nano-1 `port-2-3`, jetson-nano-2 `port-2-1`, 115200; port names from labctl `lab://ports`, or pass the board name as `port_name`). It is not the board's USB-C port, which is a device-mode port wired for USB Force Recovery. Details: `docs/jetson-boot.md` "Serial Console", `docs/lab-operations.md` "Serial console".

**UARTA (Blocked):** The 40-pin header UART at 0x03100000 remains blocked by the CBB firewall even at EL2.

**TCU:** SPE firmware keeps running after UEFI hands over and feeds console input to the HSP mailbox.

### Button Header (J14) Quick Reference

| Pins | Function |
|------|----------|
| 5-6 | Jumper for power button mode (remove for auto power-on) |
| 7-8 | Reset (momentary short) |
| 9-10 | USB Force Recovery (hold during power-on) |
| 11-12 | Power button (momentary short) |

### Remote Lab Access

Lab hardware is managed by **labctl** (Embedded Lab Control).

**Documentation:** [github.com/johnjezl/Embedded-Lab-Control](https://github.com/johnjezl/Embedded-Lab-Control)

Check documentation for features and capabilities.
SLM-OS sessions use labctl through its MCP server only, never its CLI (see "labctl Is the Only Hardware Interface").

**Note:** The old `lab-tools/` scripts (jetson-power.py, jetson-uart.sh, etc.) have been replaced by labctl. Use labctl for all lab operations.

---

## Raspberry Pi 5 Hardware

Two lab boards, deployed through SDWire (`sdwire_update`) by the `/deploy-and-test` skill. Read the card layout with `sdwire_info` before a run; the full record is `docs/lab-operations.md` "Raspberry Pi 5 boards".

- **pi-5-1:** single boot: its card boots SLM-OS only.
- **pi-5-2:** dual boot: SLM-OS on `p1`, Pi OS on `p2`/`p3`, switched by `autoboot.txt` on `p1` (as set up it is renamed `autoboot.txt.disabled`, so a plain power-on boots SLM-OS; `docs/pi5-dual-boot-setup.md`). The patched TF-A BL31 is installed as the armstub (`armstub8-2712.bin`, `armstub=` in `config.txt`, since 2026-12-08).
- **Supply and cooling:** both boards run on official 27 W supplies. pi-5-2 has an active cooler, pi-5-1 has none. SLM-OS has no Pi 5 fan control (#1859), so the fan runs at full speed (about 1 W at the wall). A benchmark report states the cooling and the fan's state for both sides, as `docs/evidence/pi5-cpu-final/METHOD.md` does.
- Read or write a card only with the board powered off: `power_off` before `sdwire_info`, `sdwire_ls`, `sdwire_cat` or `sdwire_hash`; `sdwire_update` powers the board off itself.
- The TF-A build for that armstub (`make tfa-pi5`) does not build as checked in: #1508.

---

## Post-Change Checklist (Mandatory)

After EVERY code change — no exceptions — complete all applicable steps before reporting completion:

1. Write or update regression tests that would catch the defect/behavior if it regressed
2. Update any documentation affected by the change (docs/, status files, TODO lists, inline comments)
3. Run `make test` (QEMU) and confirm all tests pass: `TEST_FILTER=...` with the relevant tests while iterating, the full suite once on the final head
4. If the change affects Pi 5 or a Jetson: build with `PLATFORM=RASPI5` or `PLATFORM=JETSON_ORIN_NANO` and verify on the hardware with the `/deploy-and-test` skill (it claims the board first, deploys and runs the shell commands). Deploy a build of a committed head: commit the change on the task branch before this step's build. The skill checks the image: on a Jetson the `kernel status` sha against the build's git sha, on a Pi 5 the `sdwire_hash` of the kernel on the card against the build's sha256
   - **Code the hardware test exercised** means anything built into the board image (the kernel, platform code, the runtime linked into the image) plus the boot files and scripts used on the board. It does not mean docs, host tools, CI, or tests that are not in the image.
5. Commit whatever is still uncommitted on the task branch with a descriptive message, push, open a PR, and merge it only as "Git Commits and Merges" allows (the task says to merge, critics pass, the latest `origin/main` is merged in, `make test` and CI pass on that result, required hardware verification has passed); otherwise stop at the open PR. Hardware checks are repeated after merging `main` in only if the incoming changes touch code the hardware test exercised (step 4)

Do NOT wait for the user to ask for tests or documentation. Do NOT report a change as complete until steps 1-4 are done. If a step is not applicable (e.g., change is QEMU-only), note why it was skipped.

---

## Build-Deploy-Test Workflow

Use the `/deploy-and-test` skill (`.claude/skills/deploy-and-test/SKILL.md`) for deploying to and testing on Pi 5 and Jetson hardware. Do NOT manually sequence individual `make`, `sdwire_update`, `serial_capture` calls when the skill can orchestrate them. Anything else on a board (health and state checks, reading card files, power readings, iterative debugging between deploys) uses the raw labctl MCP tools. If the skill is not working or missing, inform the user immediately — do not fall back to manual steps silently.

**Claim first, always.** Claiming the board (`claim_sbc` with a task-scoped `custody_id`, then reading its `custody` block) comes before any power, console, card, deploy or boot action on it, with the skill or with raw tools. Only `list_claims` and the read-only state checks that decide whether to claim (`run_health_check`, `bindings_list`, `actuation_status`) may come before it, as in the skill's Step 1b; a fix those checks call for (such as releasing a Jetson `recovery_mode` binding left asserted) comes after the claim.

For quick single-command hardware verification:
```
/deploy-and-test pi-5-N [build flags] --cmd "<shell cmd>"
```
This should be ONE logical operation, not four separate user-visible steps. All of it goes through the labctl MCP server; never the labctl CLI.

**Two-board runs: one build output directory per board,** never a shared `build/kernel/slmos.bin`. Pass `KERNEL_BUILD_DIR` on the make command line (an environment variable does not override the Makefile):
```bash
bash -lc 'make kernel PLATFORM=JETSON_ORIN_NANO KERNEL_BUILD_DIR=build/kernel-jetson-nano-1'
bash -lc 'make kernel PLATFORM=RASPI5 KERNEL_BUILD_DIR=build/kernel-pi-5-2'
```
Each image is then `build/kernel-<board>/slmos.bin`; `make kernel-clean` takes the same `KERNEL_BUILD_DIR`. The builds share `runtime/target`, and the Makefile's lock runs two `make kernel` calls one after the other. `make test` uses another lock: don't run it beside them. Don't set a per-board `BUILD_DIR` instead: it moves the lock too. labctl can't read these directories, so the Pi 5 image is copied into the main checkout's `build/kernel/` under a unique name (skill Step 1). Order of work: commit, `make test` on its own, both board builds one after the other, then the boards, simplest one from claim to release and then the other (either first). To overlap them, keep to "One labctl server runs one call at a time" below.

---

## Hardware Debugging Methodology

When debugging hardware issues, follow this order:

0. **Verify live state before trusting docs.** Board state drifts from what the docs record. Before debugging an unresponsive board or starting a hardware verification run, check labctl: health (power/ping/serial), `bindings_list` + `actuation_status` for every binding on the board (a Jetson `recovery_mode` binding left `asserted` holds the board in USB Force Recovery — silent console, no network), and serial port ownership. Checklist: `docs/lab-operations.md` §"Verify live board state first".
1. **Identify the boundary.** What is the last known-working state and the first known-broken state? (e.g., "RX works before MMU enable, fails after" — test this FIRST before exploring baud rates, pad configs, or adapter hardware)
2. **Change one variable at a time.** Do not combine multiple hypotheses in one deploy.
3. **Use binary search.** If boot works at step A and fails at step Z, test at step M — don't test A+1, A+2, A+3 sequentially.
4. **Exhaust software causes before suspecting hardware.** Adapter swaps, multimeter tests, and oscilloscope checks come AFTER software hypotheses are eliminated.
5. **Document each hypothesis, test, and result** in the relevant status doc so work isn't repeated across sessions.

---

## Reference File Cache

Third-party reference material (NVIDIA L4T nvgpu, Mesa/NVK, nouveau, HailoRT, Linux kernel, RPi firmware, ARM Trusted Firmware, etc.) lives in a local-only reference library at `~/slmos-ref/`. This is no longer a git repo — it's a flat reference tree on the developer's machine.

In-tree citations use the form `~/slmos-ref/<vendor>/<filename>:<line>`. Vendor folders include `nvidia/`, `nouveau/`, `mesa/`, `hailo/`, `tegra-l4t/`, `linux/`, `rpi/`, `circle/`, `uboot/`, `kexec/`, `tf-a/`, `arm/`, `qemu/` and the SSH/TLS libraries (`dropbear/`, `wolfssh/`, `mbedtls/`, ...). SLM-OS-authored investigation notes and lab traces live under `derivatives/`.

Before launching a subagent to fetch source files from GitHub, check `~/slmos-ref/` first. If the file has been fetched before, use the local copy. If fetching new files, save them to the appropriate vendor folder there (not into the public repo). `~/slmos-ref/README.md` documents the layout.

Do NOT re-fetch the same GitHub raw URLs across multiple subagents in the same session. Fetch once, read from disk afterward.

Do NOT add third-party source files to this public repo's `docs/` tree. The reference cache is intentionally outside the repo to keep the public repo's git history clean of vendored upstream material.

---

## Reliability Testing

The 10-boot series is required for changes to boot, platform init, firmware, the timer, interrupts, the scheduler or SMP. It is not required for docs, host tools or runtime-only changes. The series is at least 10 cold boots, reached across several `boot_test` MCP calls: one call uses `runs` of 3 or less (labctl serializes calls, see "One labctl server runs one call at a time"), repeated until the total is reached, for example `boot_test(sbc_name="pi-5-2", expect_pattern="slmos>", runs=1, timeout=90)` (until Embedded-Lab-Control#137 is fixed, `runs=1` per call, or wait for a multi-run call that finishes as a background task: "Interim labctl guidance" under "labctl Is the Only Hardware Interface"). Use `boot_test` rather than asking the user to reboot by hand and count; the deploy skill's `--runs N` mode drives it. The exception is the jetson-nano-1 cold series, which `boot_test` can't drive (its power cycle lands in SD Linux): each of its boots is run one at a time through labctl tools (`--session --no-reboot`, `power_off`, at least 45 s, `power_on`, `serial_capture`), as the skill's `--runs N` mode for that board does.

- **A boot passes** when the `slmos>` prompt appears and the boot printed no `[ERROR]` line other than those on the deploy skill's known-errors list ("Known `[ERROR]` lines"), where every entry has an issue. A boot that reaches `slmos>` but prints a new `[ERROR]` line has failed. `boot_test` matches only its pattern, so pass it an `output_dir` and scan each run's file; a run with no file printed nothing on the console, and the run count comes from the tool's result, not the files (Embedded-Lab-Control#137).
- **A series stops at the first failed boot.** Capture diagnostics, report, and after a fix run the whole series again. A series with a failure has failed. `boot_test` does not stop by itself inside a call: start no further call after a failure, and don't count the runs that followed it in the same call.
- **Cold boot means a cold power-on boot of SLM-OS.** jetson-nano-1 cold boots count when they use `--no-reboot` (#1539): each boot is `scripts/jetson-uefi-deploy.sh --session --no-reboot` from SD Linux, then `power_off`, at least 45 s, `power_on`. The jetson-nano-1 hook series does not count: its SLM-OS boots are warm reboots from SD Linux (#1541 shows a warm reset changes behaviour). Use jetson-nano-2, or jetson-nano-1 with `--no-reboot`. A hook series may be added as extra evidence.

jetson-nano-1's power-on boot lands in SD Linux, not SLM-OS, so SLM-OS boots there go through a session slot (BootNext to the "SLM-OS Session" entry) and leave the board's boot state (BootOrder, `SLMOS.efi`) as found. The cold series sets BootNext with `scripts/jetson-uefi-deploy.sh --session --no-reboot` before each boot; the skill's `--runs` mode for jetson-nano-1 does this. The hook series sets it with `scripts/jetson-uefi-deploy.sh --session` for the first boot, then the `scripts/jetson-uefi-loop.sh` hook on SD Linux for each later one; say in the report that those SLM-OS boots were warm reboots from SD Linux.

Report how many boots passed and, for a failed series, which boot failed and how (e.g., "failed at boot 4 of 10: garbled output after line 4").

---

## labctl Is the Only Hardware Interface

NEVER bypass labctl to interact with hardware. Use its MCP tools only, never the labctl CLI. This includes:
- NEVER manually mounting SD cards or running `mount`/`cp`/`umount`
- NEVER directly accessing `/dev/sd*` block devices
- NEVER running `nc` or `picocom` directly for serial console access
- NEVER stopping/restarting `ser2net`

**The one exception (SSH to a Jetson's SD Linux).** The deploy skill's ssh/scp to a Jetson's SD Linux is allowed: the Jetson UEFI-direct deploy runs `scripts/jetson-uefi-deploy.sh` on the host, which copies the image over SSH onto the NVMe ESP and sets the boot variables, plus the skill's read-only ssh checks, clean `systemctl poweroff`, and `scripts/jetson-uefi-loop.sh` (the jetson-nano-1 warm-reboot boot hook that sets BootNext). ESP writes and boot-variable changes go only through those two scripts. The sanctioned way to cold-boot a session image is `scripts/jetson-uefi-deploy.sh --session --no-reboot` (#1539): it stages `SESSION.efi`, sets BootNext to "SLM-OS Session" and shuts SD Linux down cleanly; the board is then powered on through labctl after at least 45 s off (`power_off`, `power_on`; never `power_cycle` after an OS poweroff, #1329). Never set BootNext by hand for this. Every other board action goes through labctl.

**x86-64 make targets agents don't run.** `make kexec-deploy` scp's to test-pc outside this exception: it belongs to the lab-only x86-64 kexec harness, which ADR 0018 keeps until #185 is answered (removing the target after that: #1405). `make x86-hw-validate` is owner-only until #1405 moves it to the MCP tools: its script drives the labctl CLI, which treats a claim made through MCP as another holder's.

If labctl lacks a needed capability, inform the user and request the feature. Do not work around it — workarounds cause device conflicts with other projects sharing the lab infrastructure.

Hard limits on every board: no BL31/TF-A flashing (#976), and never read `files.lfs` through labctl (an `sdwire_cat` of it dropped the session's labctl connection; `sdwire_hash` it instead).

**Custody, release statements and power (custody live since 2026-12-08; tool list checked 2026-12-14).** `claim_sbc` returns a `custody` block: what labctl recorded about the board since this task's last claim ended (`activity_since_your_release`, `holders_since` with their release statements, `actions_since`, `last_fingerprint`, `warning`); `get_custody` has the full record. Pass a task-scoped `custody_id` (branch or issue), and an `agent_name` unique to the session, `claude-code-<task>` (such as `claude-code-docs-13`), never the bare `claude-code`: under a shared name one session's claim looks like another's own. On `activity_since_your_release: true`, or a `warning`, verify the board (Jetson `scripts/jetson-uefi-deploy.sh --check`, Pi 5 `sdwire_info`/`sdwire_hash`) against `last_fingerprint` before relying on it; custody does not see changes made over SSH or at the bench. Board policy: modify as the task needs, leave the board functional, declare every change, state its power-on behaviour; `release_sbc` takes that as `summary`, `functional_state`, `functional` (yes/no/unknown) and a `fingerprint` (the `--check` output on a Jetson, kernel `sdwire_hash` digests on a Pi 5). End power state: the one the task specifies, or as found when the task doesn't say. Claim duration: `hold="session"` on a Jetson; on a Pi 5 a fixed claim, `duration_minutes=30` for a single run and 2 per boot + 10 for a boot series (each labctl call on the board restarts the clock). `sdwire_hash` hashes a card file on the lab host (board off). `power_read` gives a board's wall watts at its plug outlet with labctl's `server_time`; bracket a measured run with two reads. It skips labctl's hardware lock, so reads issued alongside a long serial or `boot_test` call sample during it. The server has `record_change` (Embedded-Lab-Control#86) and windowed power sampling (`power_watch`, `power_samples`, Embedded-Lab-Control#94) as of 2026-12-14: the skill calls `record_change` at each change, a revert included, and the release summary still lists every change; a measured run starts `power_watch` and then asks `power_samples` for the window between the two `server_time` values, which returns `energy_joules`, mean/min/max watts and `coverage`. Not on the server yet: a board-info tool (Embedded-Lab-Control#103; read `lab://sbcs/<sbc>`), serial expect-and-send (Embedded-Lab-Control#83). The skill and `docs/lab-operations.md` ("Claims, custody and release", "Measuring power") have the procedure.

**One labctl server runs one call at a time, across boards.** A session's stdio labctl MCP server appears to serialize every call, whichever board it targets, so a long call on one board stalls every other labctl call in the session. Measured in coherency run 2 (#1193, `gauntlet/coherency-2:docs/archive/coherency-gauntlet/coherency-2.md` Entries 10 and 17): while a 10- and then a 20-boot `boot_test` ran on pi-5-1, jetson-nano-2 serial calls stalled 26 to 30 min; a 240 s Jetson `serial_capture` issued at 09:19:01Z returned at 09:31:19Z with 0 lines, having started after the boot it was meant to capture; and pi-5-1 switch phases that normally took 21 to 40 s took about 4 min twice while Jetson calls were in flight. When two boards are driven from one session, serialize board time, or keep every call short (`boot_test` with `runs` of 3 or fewer) and start a Jetson boot capture only when no other long labctl call is in flight.

**Interim labctl guidance (Embedded-Lab-Control#137, until labctl's fixes land):**
- **After the lab host's labctl is updated,** reconnect the labctl MCP server (`/mcp`, then reconnect labctl) or start a new session before hardware work: a long-lived session keeps its old server process, and with it the old labctl. Never kill labctl processes on the lab host; that is the operator's job.
- **`boot_test`:** use `runs=1` per call and loop in the agent's own steps, or expect a multi-run call to outlive the MCP client's call limit and finish as a background task, and wait for it. Never start a second `boot_test` on a board while one is running.
- **`boot_test` output files:** a file is written only for a run that printed something, so a run with no file printed nothing on the console. Take the run count from the tool's result, not from the files.
- **`serial_send` with `capture_until`:** the result header names the wrong pattern (`pattern 'None' matched`) and the capture can stop mid-line at the match. Trust that the capture matched, not the pattern name; when the rest of the matched line is needed, follow with a short `serial_capture` or match on a string that ends that line.

---

## Issue Tracking

All issues are tracked in GitHub Issues via `gh` CLI. This is the single source of truth for known bugs, investigations, enhancements, and technical debt.

### Filing Issues

- Use `gh issue create` with the appropriate template (`--template bug_report.md`, `--template investigation.md`, or `--template enhancement.md`)
- Always set platform and subsystem labels on creation: `--label "platform:jetson" --label "sub:smp"`
- Always set a priority label: `--label "P1-high"`
- Assign a milestone: `--milestone "Backlog"` for committed work, `--milestone "Icebox"` for ideas with no timeline. (The `Capstone` milestone is closed and kept only as the record of the original capstone; don't assign new work to it.)
- For quick filing without the template form: `gh issue create --title "..." --body "..." --label "..." --label "..."`

### Before Starting Work

- Run `gh issue list --label "sub:<subsystem>"` to check for known issues in the area being worked on
- Check for blockers: `gh issue list --label "blocker"`

### During Implementation

- When a bug or problem is discovered during implementation, file an issue immediately rather than leaving a TODO comment
- Reference issues in commit messages: `Fix #42: correct MPIDR encoding for A78AE dual-cluster`
- If work is blocked, create or update an issue with the `blocked` label and document what it's blocked on

### Closing Issues

- Close through commits when possible: the commit message `Fix #N` or `Closes #N` auto-closes on merge
- For manual closes: `gh issue close N --comment "Fixed in <commit-hash>, verified with 10/10 boots on pi-5-2 (run 1 by hand, then boot_test runs=3,3,3)"`
- Include verification details — test results, boot_test counts, UART output

### Priority Escalation

- P0-critical and P1-high issues should be flagged to John immediately in the session summary
- If an issue's priority is upgraded, add a comment explaining why

### Investigation Issues

- Capture the current hypothesis and what's been ruled out
- Update the issue during probing — don't let investigation context live only in conversation history
- When an investigation resolves into a concrete bug or enhancement, file the new issue and link it, then close the investigation

### Useful Queries

```bash
# All open issues by priority
gh issue list --state open --label "P0-critical"
gh issue list --state open --label "P1-high"

# Issues for a specific platform
gh issue list --label "platform:jetson"

# Blockers
gh issue list --label "blocker" --state open

# Everything in a milestone
gh issue list --milestone "Backlog"

# Search by keyword
gh issue list --search "MPIDR"
```

---

*Last updated: 25 December 2026*
