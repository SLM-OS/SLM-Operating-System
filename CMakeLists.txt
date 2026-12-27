cmake_minimum_required(VERSION 3.20)

# Project definition
project(slm-os
    VERSION 0.1.0
    LANGUAGES C ASM
)

# Require out-of-source builds
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR "In-source builds are not allowed. Use: cmake -B build")
endif()

# Build configuration
set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# Compiler flags - strict warning level (warnings are errors)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -Wextra -Wpedantic -Werror")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wshadow -Wcast-align -Wstrict-prototypes")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wformat=2 -Wno-format-nonliteral")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wunused -Wunreachable-code")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -ffreestanding -nostdlib")
# Note: -mgeneral-regs-only is added to kernel target only (not lua library)

# CPU selection - platform-specific
if(PLATFORM STREQUAL "X86_64")
    # x86-64: no -mcpu, use x86-specific flags
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -fno-stack-protector -fno-pic")
    set(CMAKE_ASM_FLAGS "${CMAKE_ASM_FLAGS} -mno-red-zone")
elseif(PLATFORM STREQUAL "JETSON_ORIN_NANO")
    set(TARGET_CPU "cortex-a78ae")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -mcpu=${TARGET_CPU}")
    set(CMAKE_ASM_FLAGS "${CMAKE_ASM_FLAGS} -mcpu=${TARGET_CPU}")
elseif(PLATFORM STREQUAL "RASPI5")
    set(TARGET_CPU "cortex-a76")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -mcpu=${TARGET_CPU}")
    set(CMAKE_ASM_FLAGS "${CMAKE_ASM_FLAGS} -mcpu=${TARGET_CPU}")
else()
    # QEMU_VIRT - use cortex-a76 (common modern ARM core)
    set(TARGET_CPU "cortex-a76")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -mcpu=${TARGET_CPU}")
    set(CMAKE_ASM_FLAGS "${CMAKE_ASM_FLAGS} -mcpu=${TARGET_CPU}")
endif()

# Debug/Release configurations
set(CMAKE_C_FLAGS_DEBUG "-g -O0 -DDEBUG")
set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG")

# Platform selection
set(PLATFORM "QEMU_VIRT" CACHE STRING "Target platform (QEMU_VIRT, JETSON_ORIN_NANO, RASPI5, or X86_64)")
set_property(CACHE PLATFORM PROPERTY STRINGS "QEMU_VIRT" "JETSON_ORIN_NANO" "RASPI5" "X86_64")

# Add platform define
add_compile_definitions(PLATFORM_${PLATFORM}=1)

# Full 40-character git SHA the build is being compiled from.
# Consumed by the Hailo RE replay-step shell command (#795 Phase 0
# Task 0.4), which emits the SHA verbatim into the
# `HAILO_RE_CORPUS_RESPONSE` line for the driver script to copy into
# the corpus entry's `validated_at_commit` field. The abbreviation
# round-trip in the driver is what the full SHA exists to skip — do
# NOT shorten this to --short or rev-list-7.
#
# Falls back to the literal string `unknown` when git is unavailable
# (out-of-tree builds, source tarballs). The fallback intentionally
# does not match the 40-hex shape so the driver script can reject it
# as a non-validated build.
execute_process(
    COMMAND git rev-parse HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE _slmos_git_sha
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
    RESULT_VARIABLE _slmos_git_sha_rc
)
if(NOT _slmos_git_sha_rc EQUAL 0 OR _slmos_git_sha STREQUAL "")
    set(_slmos_git_sha "unknown")
endif()
add_compile_definitions(SLMOS_GIT_SHA="${_slmos_git_sha}")

# Force a reconfigure whenever HEAD changes — without this, the SHA
# captured above gets baked into the cached compile_definitions at
# the first `cmake -B build` and silently goes stale after every
# subsequent commit. CMake's CMAKE_CONFIGURE_DEPENDS is the documented
# way to add files whose mtime triggers a reconfigure.
#
# `git rev-parse --git-path <path>` resolves to the canonical location
# regardless of whether the build is a normal clone (`.git/HEAD`) or a
# worktree (`.git` is a file pointing at `.git/worktrees/<name>/HEAD`).
# We watch three files:
#
#   - `HEAD`: changes on branch checkout
#   - the active branch's ref (e.g. `refs/heads/main`): changes on commit
#   - `packed-refs`: changes when refs are repacked
function(_slmos_add_git_path_dep relpath)
    execute_process(
        COMMAND git rev-parse --git-path ${relpath}
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE _abs
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _rc
    )
    if(_rc EQUAL 0 AND NOT "${_abs}" STREQUAL "" AND EXISTS "${_abs}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${_abs}"
        )
    endif()
endfunction()
if(NOT _slmos_git_sha STREQUAL "unknown")
    _slmos_add_git_path_dep(HEAD)
    _slmos_add_git_path_dep(packed-refs)
    execute_process(
        COMMAND git rev-parse --symbolic-full-name HEAD
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE _slmos_git_ref
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _slmos_git_ref_rc
    )
    if(_slmos_git_ref_rc EQUAL 0 AND _slmos_git_ref MATCHES "^refs/")
        _slmos_add_git_path_dep("${_slmos_git_ref}")
    endif()
endif()

# Deferred-scheduling preemption (ELR-trampoline) for secondary CPUs.
# Calling switch_to() directly from an exception handler hangs on real
# ARM64 hardware (abandoned exception frame); the trampoline runs
# schedule() in task context after eret. See issue #57 and
# docs/archive/investigations/pi5-secondary-cpu-preemption.md.
#
# Capability-neutral name — works on any ARM64 platform that has this
# problem. Pi 5 historically used `PI5_SECONDARY_PREEMPT`; that spelling
# is kept as a backward-compatible alias below so existing Pi 5
# Makefile / CMake invocations keep working.
#
# Needed on platforms that have the exception-frame problem: Pi 5 and
# Jetson. The trampoline's per-CPU state is cacheable BSS. QEMU virt does
# not need it (its emulated timer IRQ allows schedule-from-ISR) and has it
# OFF by default; ON there is an explicit opt-in that lets tests run the
# boards' path (#1673, CI job qemu-test-el0-preempt). x86-64 has no ELR:
# there SECONDARY_PREEMPT=ON is ignored, with a status message for
# diagnosability.
#
# Default OFF here because turning it on requires functional timer IRQ
# delivery on all CPUs. The Makefile turns it on where that holds:
# `SECONDARY_PREEMPT ?= ON` for PLATFORM=RASPI5 (#742/#777) and for
# Jetson when JETSON_HW_TICK=ON (#1050). Tasks are
# unmasked at entry on every CPU when it is ON (task_entry_unmasks_irq,
# #1047); otherwise only CPU 0 unmasks.
option(SECONDARY_PREEMPT "Enable deferred-scheduling preemption on secondary CPUs (ARM64, NC-memory platforms)" OFF)
# Backward-compat alias: users can still pass -DPI5_SECONDARY_PREEMPT=ON.
option(PI5_SECONDARY_PREEMPT "Deprecated alias for SECONDARY_PREEMPT" OFF)
if(PI5_SECONDARY_PREEMPT)
    set(SECONDARY_PREEMPT ON)
endif()
if(SECONDARY_PREEMPT)
    if(NOT PLATFORM STREQUAL "X86_64")
        add_compile_definitions(SECONDARY_PREEMPT=1)
    else()
        message(STATUS "SECONDARY_PREEMPT=ON ignored on PLATFORM=${PLATFORM} "
                       "(the ELR trampoline is ARM64 only)")
    endif()
endif()

# Coherency gauntlet switch (#1193). Pi 5 and Jetson only; ON by
# default, which is the existing behaviour and adds no definition.
#
# SETWAY_INVAL=OFF defines SETWAY_INVAL_OFF, which removes the post-MMU
# DC ISW L1/L2 loop that Pi 5 and Jetson secondaries run in smp_boot.S,
# so its necessity can be measured on its own.
option(SETWAY_INVAL "Post-MMU set/way L1/L2 invalidate on Pi 5 / Jetson secondaries" ON)
if(NOT SETWAY_INVAL)
    if(PLATFORM STREQUAL "RASPI5" OR PLATFORM STREQUAL "JETSON_ORIN_NANO")
        add_compile_definitions(SETWAY_INVAL_OFF=1)
        message(STATUS "SETWAY_INVAL=OFF: no set/way loop on secondaries (#1193)")
    else()
        message(STATUS "SETWAY_INVAL=OFF ignored on PLATFORM=${PLATFORM} "
                       "(only Pi 5 and Jetson run the set/way loop)")
    endif()
endif()

# Jetson hardware-tick mode — enables the per-CPU CNTHP path on Jetson
# Orin Nano. Pairs with the patched BL31 from
# tools/tfa-patches/0004-SLM-OS-Jetson-IRQ-routing-patches.patch which
# promotes PPIs/SGIs to Group 1 NS in NVIDIA's downstream TF-A. Without
# the patched BL31, this option produces a kernel that programs CNTHP
# but never receives the IRQ — symptom is CPU 0 deadlock when shell
# task_sleep_ms's, since the post-#739 yield-spin fallback (active
# under stock BL31) gets bypassed.
#
# CMake default is OFF (safe for non-Jetson builds and for direct
# CMake users on stock-BL31 dev kits). The build-system default for
# `make kernel PLATFORM=JETSON_ORIN_NANO` is ON — driven from the
# Makefile, which conditionally forwards `-DJETSON_HW_TICK=ON` for
# the Jetson platform once #750 / #752 / #753 (NULL-bail + FP/SIMD
# trap-frame save) landed. Stock-BL31 boards must override:
#
#   make kernel PLATFORM=JETSON_ORIN_NANO JETSON_HW_TICK=OFF
option(JETSON_HW_TICK "Drive Jetson preemption via per-CPU CNTHP / PPI 26 (requires patched BL31)" OFF)
if(JETSON_HW_TICK)
    if(PLATFORM STREQUAL "JETSON_ORIN_NANO")
        add_compile_definitions(JETSON_HW_TICK=1)
    else()
        message(STATUS "JETSON_HW_TICK=ON ignored on PLATFORM=${PLATFORM} "
                       "(Jetson-only)")
    endif()
endif()
# Pi 5 FIQ-routed timer (Phase 2 of issue #99): el1_fiq_handler dispatches
# GICC_AIAR on IRQ 30 to timer_handler(), because non-secure IGROUPR writes
# cannot promote Group 0 → Group 1 on this GICv2 and the timer therefore
# arrives as FIQ rather than IRQ. Implies SECONDARY_PREEMPT because the
# trampoline is required to avoid switch_to from exception context.
option(PI5_FIQ_TIMER "Route timer IRQ through the FIQ vector on Pi 5 (experimental, not active for coop preempt)" OFF)
if(PLATFORM STREQUAL "RASPI5" AND PI5_FIQ_TIMER)
    add_compile_definitions(PI5_FIQ_TIMER=1)
endif()

# Verbose per-load / per-submit Hailo context-switch wire dumps.
# Default ON for the active Phase 8 investigation (#253) because the
# full-context hex dump + per-descriptor VDMA state are what drive
# byte-level diffs against HailoRT's reference capture. Default OFF
# (audit F-09, 2026-04-24) — verbose polling and descriptor readback
# can perturb the timing/cache behavior #253 is trying to measure.
# Single-line error paths (timeouts, submit_and_wait rc, load-stage
# markers) stay unconditional regardless of this flag. Enable
# explicitly with `make kernel HAILO_WIRE_DEBUG=ON` for byte diffs.
option(HAILO_WIRE_DEBUG "Emit verbose Hailo context-switch + VDMA diagnostic dumps" OFF)
if(HAILO_WIRE_DEBUG)
    add_compile_definitions(HAILO_WIRE_DEBUG=1)
endif()

# Boundary trace framework — initial mask values at kernel start.
# Both default to 0 (silent). Override at build time to capture phases
# that run before the shell can take input (PCIe link train, fw boot,
# post-boot RPC handshake). Runtime override via cmdline.txt
# (hailo_trace.phase=...) is preferred when possible since it doesn't
# require a rebuild.
if(NOT DEFINED HAILO_TRACE_PHASE_DEFAULT)
    set(HAILO_TRACE_PHASE_DEFAULT 0)
endif()
if(NOT DEFINED HAILO_TRACE_MECH_DEFAULT)
    set(HAILO_TRACE_MECH_DEFAULT 0)
endif()
add_compile_definitions(
    HAILO_TRACE_PHASE_DEFAULT=${HAILO_TRACE_PHASE_DEFAULT}
    HAILO_TRACE_MECH_DEFAULT=${HAILO_TRACE_MECH_DEFAULT}
)

# Replicate Linux hailo_pcie's post-boot D0->D3hot->D0 power-state
# round-trip. Linux does this between firmware load and user open;
# SLM-OS's tests (2026-04-25) show it shifts the bit-12 CPU_ECC
# trigger out of the load + pre-submit paths (cleaner state) but
# does not by itself unblock the boundary submit. Default ON because
# it brings SLM-OS closer to Linux's expected init flow at trivial
# cost; turn OFF for A/B comparison or on platforms where the PCI
# PM cap is unreliable. See kernel/ai_accel/hailo/hailo_core.c at
# the post-boot site for the call-out, hailo_pi5.c:pi5_set_power_state
# for the actual transition.
option(HAILO_D3HOT_AT_BOOT "Replicate Linux's D0->D3hot->D0 cycle after fw boot" ON)
if(HAILO_D3HOT_AT_BOOT)
    add_compile_definitions(HAILO_D3HOT_AT_BOOT=1)
endif()

# Replicate Linux hailo_pcie's enable->fw_load->DISABLE->...->enable
# IRQ-mask cycle around the post-boot D3hot transition. SLM-OS used to
# pre-arm IMASK_HOST + per-channel SRC/DST masks before the fw trigger
# and leave them armed forever; Linux instead writes 0 to IMASK_HOST
# after load_firmware completes, then re-arms it later from the
# user-space open() path. #682 hypothesis (2026-05-07): the missing
# disable cycle leaves an IRQ-state divergence that prevents fw from
# advancing `proc` on the boundary IN VDMA channel during runmodel.
# Default ON to match Linux's order; turn OFF for A/B comparison.
# See kernel/ai_accel/hailo/hailo_core.c hailo_boot post-trigger site.
option(HAILO_IRQ_CYCLE_AT_BOOT "Disable IMASK_HOST after fw load and re-arm post-D3hot (Linux parity)" ON)
if(HAILO_IRQ_CYCLE_AT_BOOT)
    add_compile_definitions(HAILO_IRQ_CYCLE_AT_BOOT=1)
endif()

# Pi 5 IRQ-delivery diagnostics (issue #99 Phase 1). Adds EL2 register
# snapshot in boot.S, per-CPU per-vector exception counters in vectors.S,
# a real el1_fiq handler that captures the FIQ source, and the `diag`
# shell command. Behavior-preserving; turn OFF once #99 is root-caused
# and the Phase 2 fix is in place.
option(PI5_IRQ_DIAG "Pi 5 IRQ-delivery diagnostics (issue #99 Phase 1)" ON)
if(PLATFORM STREQUAL "RASPI5" AND PI5_IRQ_DIAG)
    add_compile_definitions(PI5_IRQ_DIAG=1)
endif()

# Pi 5 Stage 2.5+ trace markers — emit single ASCII chars from the
# exception vectors and resched_trampoline directly to the RP1 PL011
# DR. Bypasses the kernel UART driver so traces survive even when
# higher-level logging is wedged. See `STAGE25_TRACE_CHAR` in
# kernel/arch/arm64/vectors.S. Off by default; enable with
# -DSTAGE25_TRACE_PI5=ON when debugging the trampoline path (#672).
# Task-slot lifecycle trace (#1213): per-CPU rings of task_create /
# task_destroy / switch_to / zombie events, dumped on the first EL1
# synchronous exception or panic. ARM64 only, debug only; with it off the
# kernel's .text is unchanged. See kernel/include/slot_trace.h.
option(SLOT_TRACE "Per-CPU task-slot lifecycle trace (#1213, debug only)" OFF)
if(SLOT_TRACE)
    if(PLATFORM STREQUAL "X86_64")
        message(FATAL_ERROR "SLOT_TRACE is ARM64-only")
    endif()
    add_compile_definitions(CONFIG_SLOT_TRACE=1)
endif()

# Switch-in window instruments (#1234). SWITCH_CHECK: per-task generation
# check at switch-in (restored before its save completed, or switched in
# while another CPU owns it), read by the R3 test. SWITCH_WINDOW_TEST: the
# run-4 critic's window patch as a test hook (R1), holds the outgoing
# switch window open 25 ms. Debug only; with both off the kernel's .text is
# unchanged. See kernel/include/switch_check.h.
option(SWITCH_CHECK "Switch-in generation/owner check (#1234, debug only)" OFF)
if(SWITCH_CHECK)
    add_compile_definitions(CONFIG_SWITCH_CHECK=1)
endif()
# SWO_DIAG (#1262): when an R3 iteration does not finish, dump the stuck
# tasks and every CPU's scheduler state, poll 1 s more, and log each
# "Cannot migrate running task" with ids (rate-limited). Debug only; off,
# the kernel's .text is unchanged.
option(SWO_DIAG "R3 NOT-FINISHED scheduler state dump (#1262, debug only)" OFF)
if(SWO_DIAG)
    add_compile_definitions(CONFIG_SWO_DIAG=1)
endif()
# PROMOTE_STRETCH_MS (#1552, hardware validation only): wait this long
# before every block write that FatFs or `kernel promote` makes during a
# promote, and print a marker before and after it, so that power cuts can
# be aimed at a known step. 0 (default) compiles it out.
set(PROMOTE_STRETCH_MS "0" CACHE STRING "Delay per block write in kernel promote, ms (validation builds)")
if(PROMOTE_STRETCH_MS GREATER 0)
    add_compile_definitions(CONFIG_PROMOTE_STRETCH_MS=${PROMOTE_STRETCH_MS})
endif()
# With PROMOTE_STRETCH_MS: before the write that switches kernels, rewrite
# that sector for 4 times the delay, alternately with the new and the old
# contents, so that a cut can land inside a real write of it.
option(PROMOTE_HAMMER_SWITCH "Rewrite the switch sector during its delay (validation builds)" OFF)
if(PROMOTE_HAMMER_SWITCH)
    add_compile_definitions(CONFIG_PROMOTE_HAMMER_SWITCH=1)
endif()

# RACE_INJECT (epic #1365, scheduler-correctness gauntlet): debug-only delay
# injection at racing points (kernel/include/race_inject.h). Off, the
# RACE_INJECT_POINT() macro is empty and race_inject.c is not built.
option(RACE_INJECT "Delay injection at scheduler racing points (debug only)" OFF)
if(RACE_INJECT)
    add_compile_definitions(CONFIG_RACE_INJECT=1)
endif()
# PD_WITNESS (#1287, #1284): checks of the preempt_disabled[] protocol at
# schedule()'s resume and exit, a new task's first run, schedule()'s early
# return and every store to the flag (the storing CPU must own the slot);
# violations are counted per kind and CPU, the test harness prints the totals
# at the end of a run and fails the suite on any report outside the seeded
# test. Debug only: OFF in production images, ON by default in boot-test
# kernels (the Makefile passes -DPD_WITNESS=ON for `make test` unless
# PD_WITNESS=OFF). Off, the hooks are empty macros and pd_witness.c is not
# built. See kernel/include/pd_witness.h.
option(PD_WITNESS "preempt_disabled[] witness (#1287, debug only)" OFF)
if(PD_WITNESS)
    add_compile_definitions(CONFIG_PD_WITNESS=1)
    message(STATUS "PD_WITNESS=ON: preempt_disabled[] witness")
endif()
# USER_BENCH (#1673, ADR 0019 stage 1): the `ubench` shell command, which
# measures a system call from EL0 and a round trip between two EL0 tasks, and
# the bench-only system calls it needs. ARM64 only. OFF in production images,
# ON by default in ARM64 boot-test kernels (the Makefile). Off, none of its
# sources is built and no bench system call number is answered. See
# kernel/include/bench_user.h.
option(USER_BENCH "EL0 system call and round trip bench (#1673)" OFF)
if(USER_BENCH)
    if(PLATFORM STREQUAL "X86_64")
        message(FATAL_ERROR "USER_BENCH is ARM64-only: x86-64 has no user mode")
    endif()
    add_compile_definitions(CONFIG_USER_BENCH=1)
    message(STATUS "USER_BENCH=ON: ubench and its bench-only system calls")
endif()
# XWAKE_STRICT (#1396): the cross-CPU wake tests allow no slow wake. For runs
# under deterministic virtual time (make test-sched-wake); real-time QEMU
# cannot pass it on a busy host. Hardware builds are strict without it.
option(XWAKE_STRICT "Cross-CPU wake tests fail on any slow wake (icount runs)" OFF)
if(XWAKE_STRICT)
    add_compile_definitions(XWAKE_STRICT=1)
endif()
option(SWITCH_WINDOW_TEST "Hold the switch window open 25 ms for the R1 test (#1234, test only)" OFF)
if(SWITCH_WINDOW_TEST)
    add_compile_definitions(CONFIG_SWITCH_WINDOW_TEST=1)
endif()
# AP_NO_BOOT_TICK (#1550, x86-64): an AP does not start its LAPIC timer in
# timer_percpu_init() while it waits, masked, for the scheduler. No tick is
# then pending when it enters the scheduler, as when scheduler_init() ends
# within one period of the AP coming up. scheduler_start() starts the timer.
# Test only; `make test-sched-wake PLATFORM=X86_64` builds with it.
option(AP_NO_BOOT_TICK "x86-64 APs enter the scheduler with no tick pending (#1550, test only)" OFF)
if(AP_NO_BOOT_TICK)
    add_compile_definitions(CONFIG_AP_NO_BOOT_TICK=1)
endif()
# PMM free-list and count assertions (#1207): every free-list operation
# checks its preconditions (count zero on remove, block not on that order's
# list, empty list with a non-zero count, a buddy range that is free but is
# not one block, an over-sized free) and panics with the list state at the
# operation that finds them broken; the test harness walks every free list
# after each suite. Debug only; with it off pmm.c compiles to the same
# code. See kernel/mm/pmm.c and docs/testing.md.
option(PMM_CHECK "PMM free-list and count assertions (#1207, debug only)" OFF)
if(PMM_CHECK)
    add_compile_definitions(CONFIG_PMM_CHECK=1)
endif()

# Lockdep-lite for C spinlock_t (#1365 L2, docs/lockdep.md): lock classes,
# per-CPU held-lock stacks and the order / IRQ-unsafe / sleep-under-lock /
# cross-CPU unlock / held-at-exit / recursion checks. Debug only: OFF in
# production images, ON by default in boot-test kernels (the Makefile passes
# -DLOCKDEP=ON for `make test` unless LOCKDEP=OFF). With it off no lockdep
# source is built and spinlock.h compiles exactly as without it.
# The Rust half is the runtime's `lockdep` cargo feature, which the Makefile
# passes with the same setting (#1365 L3, sync::RtLock).
option(LOCKDEP "Lock checks: C lockdep-lite and the Rust lockdep feature (debug only)" OFF)
if(LOCKDEP)
    add_compile_definitions(CONFIG_LOCKDEP=1)
    message(STATUS "LOCKDEP=ON: lock-discipline debug checks")
endif()

# SLM weight pager (#1534, `slm pager`, docs/eviction.md): OFF in production
# images. The Rust half is the runtime's `weight_pager` cargo feature, which
# the Makefile passes with the same setting.
option(WEIGHT_PAGER "Page SLM weights through the 2 MB weight pool (measurement only)" OFF)
if(WEIGHT_PAGER)
    if(DISABLE_EVICTION)
        message(FATAL_ERROR "WEIGHT_PAGER=ON needs the eviction policies (DISABLE_EVICTION=OFF)")
    endif()
    add_compile_definitions(CONFIG_WEIGHT_PAGER=1)
    message(STATUS "WEIGHT_PAGER=ON: slm pager")
endif()

option(STAGE25_TRACE_PI5 "Pi 5 vector + trampoline trace markers (debug only)" OFF)
if(PLATFORM STREQUAL "RASPI5" AND STAGE25_TRACE_PI5)
    add_compile_definitions(STAGE25_TRACE_PI5=1)
endif()

# Cooperative-preemption fallback — for ARM64 platforms where the GIC
# security configuration prevents timer IRQs from reaching the kernel.
# See docs/pi5-preemption-resolution.md for the Pi 5 diagnostic chain
# and docs/jetson-capstone-execution-plan.md revision v4 for the
# identical issue on Jetson Orin Nano.
#
# Symptom on both platforms: NS writes to the GIC's group registers
# (GICD_IGROUPR on Pi 5's GICv2, GICR_IGROUPR0 on Jetson's GICv3) are
# silently ignored by the hardware because the GIC runs with two
# security states and the group config is owned by EL3 firmware. Timer
# PPIs therefore stay in Group 0 and arrive as FIQ rather than IRQ; the
# EL1 IRQ vector never fires.
#
# Workaround: `schedule()` checks `CNTPCT_EL0` on every entry and
# synthesizes a `scheduler_tick()` call whenever ≥10 ms has elapsed on
# that CPU since the last synthetic tick. This gives "cooperative
# preemption" — scheduling decisions (AI policy, deadline boosts,
# migration) take effect at the next yield for any workload that yields
# at all, which covers all tasks that poll UART / message queues / locks.
# A pure CPU-bound loop with no yield still monopolizes its CPU.
#
# Default ON only where hardware timer-IRQ delivery is unavailable.
# Pi 5 ships SECONDARY_PREEMPT=ON by default (timer IRQs deliver at
# EL2/VHE on PPI 26), so the cooperative path is OFF there. Jetson is
# OFF when the hardware tick and the trampoline are both on, which is
# the Makefile default (JETSON_HW_TICK=ON implies SECONDARY_PREEMPT=ON,
# #1050). JETSON_HW_TICK=OFF (stock BL31), or SECONDARY_PREEMPT=OFF,
# keeps it ON so secondary CPUs still get cooperative ticks.
if(PLATFORM STREQUAL "RASPI5")
    set(_default_coop OFF)
elseif(PLATFORM STREQUAL "JETSON_ORIN_NANO" AND JETSON_HW_TICK AND SECONDARY_PREEMPT)
    set(_default_coop OFF)
else()
    set(_default_coop ON)
endif()
option(COOP_PREEMPT "Cooperative preemption via CNTPCT-driven scheduler_tick (ARM64 NC-memory platforms)" ${_default_coop})
option(PI5_COOP_PREEMPT "Deprecated alias for COOP_PREEMPT" ${_default_coop})
# Alias propagation: either knob being OFF disables the feature. If a
# user sets only one explicitly, respect that.
if(NOT PI5_COOP_PREEMPT)
    set(COOP_PREEMPT OFF)
endif()
if(COOP_PREEMPT AND (PLATFORM STREQUAL "RASPI5" OR PLATFORM STREQUAL "JETSON_ORIN_NANO"))
    add_compile_definitions(COOP_PREEMPT=1)
endif()

# Enable semihosting for QEMU (used for clean test exit)
if(PLATFORM STREQUAL "QEMU_VIRT")
    add_compile_definitions(ENABLE_SEMIHOSTING=1)
endif()

# Boot tests - run all tests at kernel startup (for CI/testing)
# Default OFF for interactive use; `make test` enables this
option(ENABLE_BOOT_TESTS "Run tests at boot instead of interactive shell" OFF)
if(ENABLE_BOOT_TESTS)
    add_compile_definitions(ENABLE_BOOT_TESTS=1)
endif()
# Forced concurrent faults on CPUs 1 and 2, to show that two dumps stay
# readable (kernel/tests/test_fault_dump.c). Boot-test kernels only; the
# harness then runs that test alone. Default OFF; adds no code when OFF.
#   make test FAULT_DUMP_SELFTEST=ON
option(FAULT_DUMP_SELFTEST "Boot tests: force two concurrent faults and check both dumps" OFF)
if(FAULT_DUMP_SELFTEST AND ENABLE_BOOT_TESTS)
    add_compile_definitions(FAULT_DUMP_SELFTEST=1)
endif()
# Hardware measurement set for #1193: a boot-test kernel that runs only
# the coherency and multi-core integration suites. Use with
#   make kernel-test PLATFORM=<P> EXTRA_KERNEL_CMAKE_ARGS=-DBOOT_TESTS_HW_SET=ON
option(BOOT_TESTS_HW_SET "Boot tests: run only the coherency + integration suites" OFF)
if(BOOT_TESTS_HW_SET)
    add_compile_definitions(BOOT_TESTS_HW_SET=1)
endif()

# Embed Lua demo scripts (scripts/demo.lua, scripts/demo_menu.lua) into the
# kernel image via .incbin (#13, #14). When ON (the default), the scripts
# are written to /mnt/files at boot so users can `lua-admin /mnt/files/demo.lua`.
# When OFF, demo_init() becomes a no-op and no demo content is embedded,
# saving kernel binary size. The Lua interpreter and slm.* bindings remain
# fully functional in either case.
option(EMBED_DEMO_SCRIPTS "Embed scripts/*.lua demo scripts in the kernel image" ON)
if(EMBED_DEMO_SCRIPTS)
    add_compile_definitions(EMBED_DEMO_SCRIPTS=1)
endif()

# Networking: ON for platforms with drivers (QEMU_VIRT virtio-mmio,
# X86_64 virtio-pci, RASPI5 Cadence MACB via RP1, JETSON_ORIN_NANO
# RTL8168 via PCIe C8). Default OFF for platforms still awaiting a
# native NIC driver.
#
# JETSON_ORIN_NANO (#25): eth0 is the onboard RTL8168 on PCIe C8
# (UEFI-direct boots; Jetson boots no other way, ADR 0018) beside usb0
# (CDC-ECM); see
# docs/networking.md "Onboard RJ45".
if(PLATFORM STREQUAL "QEMU_VIRT" OR PLATFORM STREQUAL "X86_64"
   OR PLATFORM STREQUAL "RASPI5" OR PLATFORM STREQUAL "JETSON_ORIN_NANO")
    option(ENABLE_NETWORKING "Enable TCP/IP networking stack (lwIP)" ON)
else()
    option(ENABLE_NETWORKING "Enable TCP/IP networking stack (lwIP)" OFF)
endif()
if(ENABLE_NETWORKING)
    add_compile_definitions(ENABLE_NETWORKING=1)
endif()

# Jetson EL1 smoke test — one-shot diagnostic that drops to EL1 at boot
# and reads PCIe APPL + XHCI MMIO. Used to answer whether CBB firewall
# gates by EL (Path 1 viable) or kernel signature (Path 1 dead). See
# docs/jetson-pcie-investigation.md.
option(JETSON_EL1_SMOKE "Run Jetson EL1-drop smoke test at boot (one-shot)" OFF)
if(JETSON_EL1_SMOKE)
    add_compile_definitions(JETSON_EL1_SMOKE=1)
endif()

# Auto-start DHCP at boot (issue #197).
#
# When ON, net_init() calls dhcp_start() before returning; the shell
# comes up with a DHCP-assigned IP without user intervention. If DHCP
# doesn't answer within the compile-time timeout, lwip_slm.c falls
# back to the static IP (10.0.2.15 in the QEMU default config). Set
# to OFF to restore the previous manual-ifconfig-dhcp behavior.
option(NET_DHCP_AT_BOOT "Auto-start DHCP during net_init (lwIP)" ON)
if(ENABLE_NETWORKING AND NET_DHCP_AT_BOOT)
    add_compile_definitions(NET_DHCP_AT_BOOT=1)
endif()

# Telnetd auto-start at boot (plan Phase 3 §3.2).
#
# When ON, shell_init calls telnetd_autostart at the end of boot.
# That function reads /etc/telnetd.conf (if present) or uses the
# compile-time default (enabled=true when NET_TELNETD_AUTOSTART=ON);
# if the resolved config says enabled it calls net_init + starts
# the TCP listener on port 2323.
#
# Default is ON for Pi 5 + Jetson lab/demo images and OFF elsewhere.
# This is a cache default only: an explicit -DNET_TELNETD_AUTOSTART=OFF
# must win, especially on real hardware where the listener is
# unauthenticated. Jetson is in the demo set because telnet is the
# primary way the demo runbook (`docs/demo-admin.md`) reaches the
# shell: the board's only serial console is the TCU on the USB-C debug
# port, which needs a host cabled to it.
if(PLATFORM STREQUAL "RASPI5" OR PLATFORM STREQUAL "JETSON_ORIN_NANO")
    if(NOT DEFINED NET_TELNETD_AUTOSTART)
        set(NET_TELNETD_AUTOSTART ON CACHE BOOL
            "Start telnetd at boot (unauthenticated TCP shell)")
    endif()
else()
    option(NET_TELNETD_AUTOSTART "Start telnetd at boot (unauthenticated TCP shell)" OFF)
endif()
if(ENABLE_NETWORKING AND NET_TELNETD_AUTOSTART)
    add_compile_definitions(NET_TELNETD_AUTOSTART=1)
endif()

# Telemetry feed TCP server (port 2325). Bridges the in-process `tel.*`
# msg_router topics out to the network so a host-side monitor can
# subscribe over plain TCP. Default OFF — explicit opt-in for lab /
# demo builds. Same trust-the-LAN posture as telnetd.
option(NET_TELEMETRYD_AUTOSTART "Start telemetryd at boot (unauthenticated TCP telemetry feed)" OFF)
if(ENABLE_NETWORKING AND NET_TELEMETRYD_AUTOSTART)
    add_compile_definitions(NET_TELEMETRYD_AUTOSTART=1)
endif()

# iperf3-compatible server on TCP/UDP 5201 (#25). Default OFF: start it
# with `iperf3 -s` / `iperf3d start`, or build with ON for unattended
# benchmark boots. Same trust-the-LAN posture as telnetd.
option(NET_IPERF3D_AUTOSTART "Start the iperf3 server at boot (unauthenticated)" OFF)
if(ENABLE_NETWORKING AND NET_IPERF3D_AUTOSTART)
    add_compile_definitions(NET_IPERF3D_AUTOSTART=1)
endif()

# SSH daemon (Phase 3 of #199). When ON, pulls the vendored
# wolfSSH + wolfCrypt libraries under kernel/lib/{wolfssh,wolfcrypt}/
# into the image and exposes the `sshd` shell command family. The
# crypto-quality RNG infrastructure (`kernel/include/rng.h`) is built
# unconditionally — the SSH server is the primary consumer but the
# RNG is useful elsewhere (host-key generation, password salts,
# session token derivation) and the `rng` shell command is a
# diagnostics primitive.
#
# Default OFF for now: the wolfSSH vendoring + integration lands
# across follow-up commits on the #893 branch. Until those land, the
# option only controls compile-time gating of the `sshd` shell verb
# and the placeholder `kernel/net/ssh/` sources — turning it ON
# without the vendored libraries in place will fail to link, which
# is the intended signal.
option(NET_SSHD "Enable SSH daemon (wolfSSH+wolfCrypt; #199 Phase 3)" OFF)
if(ENABLE_NETWORKING AND NET_SSHD)
    add_compile_definitions(NET_SSHD=1)
endif()

# SSH daemon auto-start at boot. Flipped to default ON in #199e
# (#895) — the bootstrap gate from #199d (#896) makes this safe:
# `sshd_userauth_passwd` refuses every connection until at least one
# user has been provisioned via `adduser` on the console (see
# `kernel/net/ssh/passwd.c::passwd_any_users`). A boot with
# NET_SSHD=ON but no /etc/passwd exposes only a listening port that
# rejects every login — there's no exploit window.
#
# Only flipped ON for the RASPI5 + JETSON lab/demo images so the
# demo runbook can `ssh root@<ip>` without an extra serial-console
# step. Everywhere else (QEMU_VIRT, X86_64) keeps it OFF so CI
# images stay quiet. Operators can still override either way via
# -DNET_SSHD_AUTOSTART=ON/OFF.
if(PLATFORM STREQUAL "RASPI5" OR PLATFORM STREQUAL "JETSON_ORIN_NANO")
    set(_sshd_autostart_default ON)
else()
    set(_sshd_autostart_default OFF)
endif()
option(NET_SSHD_AUTOSTART
       "Start sshd at boot (bootstrap-gated: refuses connections until first console-side `adduser` / `passwd`)"
       ${_sshd_autostart_default})
unset(_sshd_autostart_default)
if(ENABLE_NETWORKING AND NET_SSHD AND NET_SSHD_AUTOSTART)
    add_compile_definitions(NET_SSHD_AUTOSTART=1)
endif()

# Selects which user-auth callback wolfSSH sees:
#   OFF (default since #199d landed) — scrypt-against-/mnt/files/etc/passwd
#                                      via `sshd_userauth_passwd`. Bootstrap
#                                      gate refuses every attempt until the
#                                      operator runs `passwd <name> <pw>`.
#   ON  (#199c demo path / debugging) — `sshd_userauth_allow_all` accepts
#                                      every login; sshd_autostart prints
#                                      a loud WARNING on every boot.
option(NET_SSHD_DEMO_ALLOW_ALL "wolfSSH allow-all user-auth stub (debugging only)" OFF)
if(ENABLE_NETWORKING AND NET_SSHD AND NET_SSHD_DEMO_ALLOW_ALL)
    add_compile_definitions(NET_SSHD_DEMO_ALLOW_ALL=1)
endif()

# Linker script - platform-specific
if(PLATFORM STREQUAL "X86_64")
    # Three x86-64 layouts — KEXEC_BUILD and BZIMAGE_BUILD are mutually
    # exclusive (the Makefile's kernel-kexec and kernel-bzimage targets
    # use separate build directories to keep them that way). Setting
    # both is a configuration error:
    #
    # * BZIMAGE_BUILD=1 — link at 0x20000000 AND place a Linux-bzImage
    #   entry stub at file offset 0x200 (where kexec's bzImage64
    #   loader jumps). Produces an ELF suitable for wrapping into a
    #   bzImage via scripts/make-bzimage.py.
    # * KEXEC_BUILD=1 — link at 0x20000000 for Multiboot2 kexec
    #   handoff (old kexec_load syscall). No bzImage stub.
    # * neither — link at 0x100000 for bare-metal UEFI/GRUB
    #   Multiboot2 boot (the default build).
    if(KEXEC_BUILD AND BZIMAGE_BUILD)
        message(FATAL_ERROR
            "KEXEC_BUILD and BZIMAGE_BUILD are mutually exclusive. "
            "BZIMAGE_BUILD already implies the kexec load address; "
            "pass only one of the two.")
    endif()
    if(BZIMAGE_BUILD)
        set(LINKER_SCRIPT ${CMAKE_SOURCE_DIR}/kernel/kernel-x86_64-bzimage.ld)
        message(STATUS "X86_64 BZIMAGE_BUILD=1: linking at 0x20000000 "
                       "with bzImage entry stub at offset 0x200")
    elseif(KEXEC_BUILD)
        set(LINKER_SCRIPT ${CMAKE_SOURCE_DIR}/kernel/kernel-x86_64-kexec.ld)
        message(STATUS "X86_64 KEXEC_BUILD=1: linking at 0x20000000 for kexec")
    else()
        set(LINKER_SCRIPT ${CMAKE_SOURCE_DIR}/kernel/kernel-x86_64.ld)
    endif()
elseif(PLATFORM STREQUAL "JETSON_ORIN_NANO")
    set(LINKER_SCRIPT ${CMAKE_SOURCE_DIR}/kernel/kernel-jetson.ld)
elseif(PLATFORM STREQUAL "RASPI5")
    set(LINKER_SCRIPT ${CMAKE_SOURCE_DIR}/kernel/kernel-raspi5.ld)
    # Note: -march=armv8.2-a causes compiler to emit SWPAB/CASALB etc.
    # which may trap on BCM2712 if TF-A doesn't enable LSE pass-through.
    # Use inline assembly for explicit LSE atomics where needed instead.
else()
    set(LINKER_SCRIPT ${CMAKE_SOURCE_DIR}/kernel/kernel.ld)
endif()

# Rust runtime library
# Built by `make runtime` before `make kernel`
if(PLATFORM STREQUAL "X86_64")
    set(RUST_TARGET "x86_64-unknown-none")
else()
    set(RUST_TARGET "aarch64-unknown-none")
endif()
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    set(RUST_LIB_DIR ${CMAKE_SOURCE_DIR}/runtime/target/${RUST_TARGET}/release)
else()
    set(RUST_LIB_DIR ${CMAKE_SOURCE_DIR}/runtime/target/${RUST_TARGET}/debug)
endif()
set(RUST_LIB ${RUST_LIB_DIR}/libslm_runtime.a)

# Kernel source files
set(KERNEL_SOURCES
    # ==========================================================================
    # Architecture-specific
    # ==========================================================================
    # ARM64 architecture files (excluded for x86-64)
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/arch/arm64/boot.S>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/arch/arm64/context.S>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/arch/arm64/mmu.S>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/arch/arm64/vectors.S>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/arch/arm64/smp_boot.S>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/arch/arm64/user_entry.S>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/arch/arm64/user_copy.S>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/arch/arm64/cpu_security.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/arch/arm64/exceptions.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/arch/arm64/pmu.c>
    $<$<AND:$<NOT:$<STREQUAL:${PLATFORM},RASPI5>>,$<NOT:$<STREQUAL:${PLATFORM},X86_64>>>:kernel/arch/arm64/efi_stub.c>
    $<$<AND:$<NOT:$<STREQUAL:${PLATFORM},RASPI5>>,$<NOT:$<STREQUAL:${PLATFORM},X86_64>>>:kernel/arch/arm64/efi_model.c>
    $<$<AND:$<NOT:$<STREQUAL:${PLATFORM},RASPI5>>,$<NOT:$<STREQUAL:${PLATFORM},X86_64>>>:kernel/arch/arm64/efi_rng.c>
    # Per-arch RNG TRNG probes (FEAT_RNG / RDRAND). Compiled unconditionally —
    # rng_init's jitter path is useful even without SSH and is what the
    # boot banner reports. See `kernel/include/rng.h`. #199a / #893.
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/arch/arm64/rng.c>
    # x86-64 architecture files (trampoline32.S handled by custom command below)
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/entry64.S>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/idt.S>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/context.S>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/idt.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/acpi.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/lapic.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/ioapic.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/pic.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/timer_x86.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/platform_x86.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/x86_memmap.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/vmm_x86.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/pci.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/nvidia_gpu.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/ap_trampoline.S>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/tss.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/sse_kernels.c>
    # Per-arch RNG TRNG probe (RDRAND). Compiled unconditionally — see
    # the matching ARM64 entry above. #199a / #893.
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/rng.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/nvidia_gsp_platform.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/arch/x86_64/nvidia_gsp_firmware.S>
    # GSP-RM shared core (x86-64 + Jetson — same Ampere architecture)
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/gpu/nvidia/gsp.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/gsp.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/gpu/nvidia/nvidia_vbios.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/nvidia_vbios.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/gpu/nvidia/falcon.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/falcon.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/gpu/nvidia/nvfw.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/nvfw.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/gpu/nvidia/bringup.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/bringup.c>
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/gpu/nvidia/rpc.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/rpc.c>
    # Jetson-only: nvgpu-native bringup skeleton (parallel to bringup.c's
    # GSP-RM path, for GA10B's ACR+FECS+GPCCS+PMU boot model).
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/ga10b_bringup.c>
    # Jetson-only: GA10B bring-up from cold after a UEFI-direct boot,
    # without Linux (#1088). Driven by `nvgpu cold`.
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/ga10b_cold.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/ga10b_gr_init_table.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/ga10b_cg.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/ga10b_cg_table.c>
    # Per-dispatch QMDV03_00 encoder (issue #558 fix): built on every
    # platform below (pure code; the cold MNIST pipeline and its unit
    # tests use it).
    # Jetson-only: cold-boot MNIST pipeline sources + install (#1088).
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/ga10b_mnist_embed.c>
    # Jetson-only: cold-boot sched-MLP / eviction-MLP pipeline sources,
    # build and per-kind install (#1092).
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/nvidia/ga10b_cold_pipelines_embed.c>
    # Jetson: full GSP platform shim — MMIO at GPU_BASE, unified memory
    # DMA, cache maintenance, firmware via .incbin. Replaces the old
    # nvidia_gsp_platform_stub.c now that CBB firewall is bypassed.
    # NOTE: nvidia_gsp_firmware.S is added via target_sources() below,
    # gated by ENABLE_GSP_FIRMWARE, since it requires firmware blobs.
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/arch/arm64/nvidia_gsp_platform.c>

    # ==========================================================================
    # Memory Management
    # ==========================================================================
    kernel/mm/pmm.c
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/mm/vmm.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/mm/ncmem.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/mm/kbuf.c>

    # ==========================================================================
    # Scheduler
    # ==========================================================================
    kernel/sched/task.c
    kernel/sched/task_sleep.c
    kernel/sched/sched.c
    kernel/sched/sched_heuristic.c
    kernel/sched/steal_deque.c
    kernel/sched/slot_trace.c
    kernel/sched/switch_check.c
    kernel/src/sched_trace.c
    kernel/src/latency_hist.c
    kernel/src/rate_ewma.c
    kernel/src/gpu_consumer.c
    kernel/src/gpu_tier.c
    kernel/gpu/operator_library.c
    # GA10B ACR/ctxsw blob builders and the LS PMU host driver (#1088):
    # pure code (the PMU driver reaches MMIO only through an ops table),
    # built on every platform so the unit tests run under QEMU.
    kernel/gpu/nvidia/ga10b_netlist.c
    kernel/gpu/nvidia/ga10b_ctxsw_ucode.c
    kernel/gpu/nvidia/ga10b_acr_blob.c
    kernel/gpu/nvidia/ga10b_pmu.c
    # GA10B channel / GR context built without Linux (#1088): pure code,
    # hardware reached only through struct ga10b_gpu_ops.
    kernel/gpu/nvidia/ga10b_chan.c
    kernel/gpu/nvidia/ga10b_grctx.c
    # MNIST GPU pipeline on an SLM-OS-made channel (#1088) and the QMD
    # encoder it uses: pure code, memory reached through ga10b_gpu_ops.
    kernel/gpu/nvidia/ga10b_mnist_pipeline.c
    kernel/gpu/nvidia/ga10b_qmd.c
    kernel/gpu/nvidia/ga10b_prog.c
    kernel/gpu/slm_prog.c
    # Cold channel state for dispatchers (#1171): pure.
    kernel/gpu/gpu_chan_state.c
    # Circuit breaker for pipeline dispatches (#552, #1870): pure.
    kernel/gpu/gpu_breaker.c
    # Sched-MLP / eviction-MLP GPU pipelines on the same channel + the
    # per-kind handoff store (#1092): pure code. The eviction weights
    # are generated from the Rust model (see the generator block below).
    kernel/gpu/nvidia/ga10b_cold_pipelines.c
    kernel/gpu/nvidia/ga10b_eviction_weights.c
    kernel/gpu/oplib_pool.c
    kernel/gpu/oplib_weights_pool.c
    kernel/gpu/operator_dispatch.c
    kernel/gpu/oplib_dispatch.c
    kernel/gpu/oplib_probe.c
    # Operator library on the SLM-OS-built (UEFI-direct) channel (#1092):
    # address-space interface + cold-VM backend (pure) and the attach glue.
    kernel/gpu/oplib_gpu_as.c
    kernel/gpu/oplib_cold.c
    kernel/src/admin_telemetry.c
    kernel/src/model_engine.c
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/sched/smp.c>
    # preempt.c body is guarded by #if defined(SECONDARY_PREEMPT); compile
    # for any ARM64 platform so the Jetson SECONDARY_PREEMPT=ON build
    # (post Jetson plan P3) and the Pi 5 SECONDARY_PREEMPT=ON build both
    # link. On X86_64 the trampoline is not needed.
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/sched/preempt.c>
    # cpu_supervisor.c has its real body on the Pi 5 and in QEMU ARM64 test
    # kernels, and stubs elsewhere. Always compile it, so that shell
    # commands referencing it stay platform-neutral.
    kernel/sched/cpu_supervisor.c
    # Clocks during inference (#1544, #39): platform-neutral, only the Pi 5
    # and the Jetson install a backend.
    kernel/sched/cpu_boost.c
    kernel/sched/cpu_boost_tegra.c

    # ==========================================================================
    # Inter-Process Communication
    # ==========================================================================
    kernel/ipc/ipc.c
    kernel/ipc/pi_mutex.c

    # ==========================================================================
    # Drivers
    # ==========================================================================
    # UART - platform-specific
    $<$<STREQUAL:${PLATFORM},QEMU_VIRT>:kernel/drivers/uart_pl011.c>
    $<$<STREQUAL:${PLATFORM},RASPI5>:kernel/drivers/uart_rp1.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/drivers/uart_tegra.c>
    kernel/drivers/tegra_cpufreq.c
    kernel/drivers/tegra_fan.c
    kernel/drivers/emc_hold.c
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/drivers/uart_x86.c>

    # BPMP IPC stack — Jetson only.
    # kernel/drivers/bpmp/bpmp.c provides stubs on non-Jetson platforms,
    # so it is always compiled. The HSP/IVC/MRQ internals are Jetson-
    # specific and gated on PLATFORM_JETSON_ORIN_NANO inside each file.
    kernel/drivers/bpmp/bpmp.c
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/drivers/bpmp/hsp.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/drivers/bpmp/ivc.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/drivers/bpmp/mrq.c>

    # Tegra234 HSI2C controller driver (#396 Hardware Task 1) — single
    # file, gated on PLATFORM_JETSON_ORIN_NANO inside via #ifdef so a
    # cross-platform build links a stub. Used for IMX219 sensor
    # control over the cam_i2c bus.
    kernel/drivers/i2c/i2c_tegra.c
    # cam_i2c cold bring-up after a UEFI-direct boot (#1235); the
    # sequence is built on every platform so QEMU tests run it on a mock.
    kernel/drivers/i2c/i2c_tegra_cold.c
    # Packet-mode transfer engine + the "bus powered" guard every
    # register-access entry point goes through (#1235). Built on every
    # platform so QEMU tests drive the real guard and engine against a
    # RAM register file.
    kernel/drivers/i2c/i2c_tegra_xfer.c

    # Tegra234 per-pin GPIO driver (#396 Hardware Task 2) — same
    # cross-platform-stub pattern. Used by the IMX219 sensor driver
    # to release the sensor reset, enable the regulator GPIO, and
    # position the cam_i2cmux selector.
    kernel/drivers/gpio/gpio_tegra.c

    # IMX219 camera sensor driver (#396 Hardware Task 2) — wraps
    # HSI2C + GPIO + extperiph1 XCLK to power up the IMX219 and
    # verify CHIP_ID = 0x0219. Cross-platform stub branch returns
    # -1 from every function.
    kernel/drivers/camera/imx219.c
    # Capture-session state machine (#1235): RCE channel vs sensor
    # state. Platform-independent so the QEMU suite tests it.
    kernel/drivers/camera/imx219_session.c

    # NVCSI receiver driver (#396 Hardware Task 3) — direct-MMIO
    # bring-up of the Tegra234 MIPI CSI-2 receiver for the IMX219's
    # 2-lane DPHY RAW10 stream. Mirrors the historical T194 csi4_fops
    # programming sequence; T234 keeps the same hardware register
    # layout despite L4T R35 routing everything through RTCPU.
    kernel/drivers/camera/nvcsi.c

    # Camera RTCPU (RCE) HSP-VM transport (#396 Hardware Task 3
    # Option B) — the IPC layer SLM-OS needs to ask the camera
    # firmware to do anything (NVCSI bring-up, VI capture, etc.).
    # camrtc.c does HELLO/PROTOCOL/RESUME + CH_SETUP; camrtc_ivc.c
    # rides on top, exposing tegra-IVC ring read/write helpers
    # for the capture-control / capture / etc. channels CH_SETUP
    # binds.
    kernel/drivers/camrtc/camrtc.c
    kernel/drivers/camrtc/camrtc_ivc.c
    kernel/drivers/camrtc/camrtc_capture.c

    # Interrupt controller and timer (ARM64 only — x86-64 uses pic.c + timer_x86.c)
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/drivers/gic.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/drivers/timer.c>

    # Block device abstraction and RAM disk
    kernel/drivers/blkdev.c
    kernel/drivers/ramdisk.c

    # PCIe host-controller subsystem (ARM64 only — x86-64 has its own pci.c)
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/drivers/pcie/pcie_core.c>
    $<$<STREQUAL:${PLATFORM},QEMU_VIRT>:kernel/drivers/pcie/pcie_qemu_gpex.c>
    $<$<STREQUAL:${PLATFORM},RASPI5>:kernel/drivers/pcie/pcie_bcm2712.c>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/drivers/pcie/pcie_stub.c>
    # Tegra234 PCIe C8 cold bring-up (#25): the sequence and its real ops
    # build on every ARM64 platform (off Jetson the ops refuse) so the QEMU
    # suite runs the sequence against a mock (test_pcie_tegra_cold.c).
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/drivers/pcie/pcie_tegra194.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/drivers/pcie/pcie_tegra234_c8_cold.c>
    # PCIe C8 / RJ45 power guard and boot decision (#25). Every platform,
    # so test_c8_guard.c runs the refusal paths on QEMU; no MMIO.
    kernel/drivers/pcie/pcie_c8_guard.c
    # RTL8168H chip core (#25): portable, every platform, so the QEMU
    # suite drives it through a fake register file (test_rtl8168_hw.c).
    kernel/drivers/eth_rtl8169_hw.c

    # Inference-device abstraction (dispatcher always compiled;
    # CPU-MLP backend added under the ai_sched library when AI_SCHED=ON)
    kernel/inference/inference_device.c
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/inference/inference_device_hailo.c>

    # Hailo NPU driver (platform-independent core + shell cmd always
    # compiled on ARM64; Pi 5 platform shim only on RASPI5; stub
    # elsewhere so `hailo_platform_install` always links)
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/ai_accel/hailo/hailo_core.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/ai_accel/hailo/hailo_control.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/ai_accel/hailo/hailo_trace.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/ai_accel/hailo/hailo_cs_builder.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/ai_accel/hailo/hailo_cs_translator.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/ai_accel/hailo/hailo_tensor.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/ai_accel/hailo/hailo_vdma.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/ai_accel/hailo/hailo_infer.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/ai_accel/hailo/hailo_re_corpus.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/ai_accel/hailo/hailo_shell.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/ai_accel/hailo/hef_header.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/ai_accel/hailo/hef_parser.c>
    $<$<STREQUAL:${PLATFORM},RASPI5>:kernel/ai_accel/hailo/hailo_pi5.c>
    $<$<AND:$<NOT:$<STREQUAL:${PLATFORM},X86_64>>,$<NOT:$<STREQUAL:${PLATFORM},RASPI5>>>:kernel/ai_accel/hailo/hailo_stub.c>

    # ==========================================================================
    # Core Kernel
    # ==========================================================================
    kernel/src/main.c
    kernel/src/panic.c
    kernel/src/kprintf.c
    kernel/src/lockdep_gpu_uart.c   # LOCKDEP: UART under g_gpu_dispatch_lock
    kernel/src/fault_dump.c     # serialized exception/panic dumps
    kernel/src/string.c

    # Shell (core + command modules)
    kernel/src/shell.c
    kernel/src/shell_history.c
    kernel/src/shell_io.c
    kernel/src/shell_io_uart.c
    kernel/src/shell_session.c
    kernel/src/session_reap.c
    kernel/src/shell_sys.c
    # bench context/irq/ipc/shared measurement core (#1394); timer.c and
    # timer_x86.c call its tick hook, so every build needs it
    kernel/src/bench_kernel.c
    kernel/src/timdiag_pi5_probes.c
    # `coherency` verb + litmus driver (#1193). ARM64 only (inline asm).
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/src/coherency.c>
    kernel/src/shell_fs.c
    kernel/src/boot_models.c
    kernel/src/shell_clocks.c
    kernel/src/shell_exec.c
    kernel/src/kill_defer.c
    kernel/src/bg_task.c
    kernel/src/model_preload.c
    kernel/src/cpu_par.c
    kernel/src/input_wait.c
    kernel/src/shell_component.c
    kernel/src/shell_top.c
    # NOTE: kernel/src/slm_shell.c is built as a separate static
    # library `slm_shell` (linked further down) so it can compile
    # WITHOUT -mgeneral-regs-only — rust_slm_session_open /
    # rust_slm_prompt take f32 by value (AAPCS64 V0/V1) which the
    # kernel's default FP-disable forbids. Same pattern as `lua` /
    # `ai_sched`.
    kernel/src/component_runtime.c
    # msg_router: Rust implementation in runtime/src/msg_router.rs
    # (linked via --whole-archive from Rust staticlib)
    kernel/src/help.c
    kernel/src/demo_init.c
    kernel/src/blob_autoload.c
    kernel/src/runtime_blob_file.c
    # .incbin'ed Lua demo scripts (gated on EMBED_DEMO_SCRIPTS)
    $<$<BOOL:${EMBED_DEMO_SCRIPTS}>:kernel/src/demo_scripts.S>

    # Scheduler MLP .hef embed (gated on SCHEDULER_HEF_BLOB). Stub
    # sched_hef_init.c always links so main.c doesn't need #ifdef on
    # the call site; the .S file compiles only when the blob is set.
    kernel/src/sched_hef_init.c
    $<$<BOOL:${SCHEDULER_HEF_BLOB}>:kernel/src/sched_hef_embed.S>
    # Phase 8: user .hef embed (gated on USER_HEF_BLOB). Same stub
    # pattern as the scheduler HEF above. Writes to /mnt/files/user.hef.
    # NOTE: the .S embed file is added later via target_sources() so it
    # can see the auto-detected USER_HEF_BLOB value (the gen-expression
    # form expands ${USER_HEF_BLOB} at parse time, which is before the
    # auto-detect block runs).
    kernel/src/user_hef_init.c
    # MNIST test-digit fixtures (gated on MNIST_DIGITS_DIR). Same stub
    # pattern. Writes 10 fp32 digit binaries to /mnt/files/digits/ so
    # slm.model_infer_file() has a known-good demo set out of the box.
    kernel/src/mnist_digit_init.c
    $<$<BOOL:${MNIST_DIGITS_DIR}>:kernel/src/mnist_digit_embed.S>
    # Camera capture API + mock backend. The mock RAW10 frame embed
    # itself (camera_mock_embed.S) is added later via target_sources
    # because the MOCK_CAMERA_FRAME option is defined further down.
    kernel/src/camera.c
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/src/dtb.c>
    # x86-64 stubs for dtb_get_memreserves / dtb_get_chosen — needed
    # because kernel/mm/pmm.c and kernel/src/main.c call those
    # symbols unconditionally, and kernel/src/dtb.c is excluded from
    # the x86-64 build.
    $<$<STREQUAL:${PLATFORM},X86_64>:kernel/src/dtb_x86_stub.c>
    # General-purpose FDT reader — path + property lookup for any
    # driver. Built on every ARM64 target; x86-64 builds skip it
    # because there's no DTB there.
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/lib/fdt/fdt.c>
    kernel/src/elf.c
    kernel/src/vfs.c

    # ==========================================================================
    # Utility libraries
    # ==========================================================================
    # MD5 (public domain, Solar Designer). Used by the Hailo firmware
    # control channel for request/response stamping. NOT a security
    # primitive.
    kernel/lib/md5.c
    kernel/lib/sha256.c

    # SHA-256 (public domain, Brad Conte / B-Con/crypto-algorithms).
    # Used by the dynamic-kernel-replace `kernel stage` command (#370)
    # to compute the `tryboot.sha` sidecar. Stored alongside the
    # staged kernel image; not validated end-to-end today, so this is
    # a content-checksum primitive, not a security boundary.
    kernel/lib/sha256.c

    # ==========================================================================
    # Filesystem
    # ==========================================================================
    # LittleFS library
    kernel/lib/littlefs/lfs.c
    kernel/lib/littlefs/lfs_util.c

    # LittleFS wrapper and VFS adapter
    kernel/fs/fs_lock.c
    kernel/fs/littlefs_slm.c
    kernel/fs/littlefs_vfs.c
    kernel/fs/files_mount.c

    # Sessions on FatFs volume "0:" (#802)
    kernel/fs/boot_fat.c

    # FatFs library (Elm-Chan R0.16 vendored under kernel/lib/fatfs/).
    # Used by the dynamic-kernel-replace path (#368) to read/write
    # the FAT32 boot partition. Single-disk binding lives in
    # diskio.c, which forwards FatFs sectors to a `struct blkdev`.
    kernel/lib/fatfs/ff.c
    kernel/lib/fatfs/ffunicode.c
    kernel/lib/fatfs/diskio.c

    # SDHCI / SD Host Controller driver (#369, dynamic-kernel-replace
    # Stage 3). Targets QEMU `-device sdhci-pci` and BCM2712 EMMC2.
    # Presents a `struct blkdev` so FatFs's diskio shim plugs in
    # unchanged. PIO data path; ADMA2 + BCM2712 cfginit deferred to
    # Stage 5 (#371).
    kernel/drivers/sdhci.c
    kernel/drivers/persistent_lfs_store.c
    kernel/src/boot_media.c

    # `kernel` admin shell command (#370, dynamic-kernel-replace
    # Stage 4). Wires the Stage 1/2/3 building blocks into a
    # status / stage / activate / promote / rollback subcommand
    # surface. Compiles on every platform; non-Pi-5 platforms get
    # the no-op activate path.
    kernel/src/kernel_cmd.c
    kernel/src/fat_entry.c

    # Component system and FFI (x86-64 provides stubs in platform_x86.c)
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/src/component.c>
    kernel/src/slm_ffi.c
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/src/syscall.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/src/uaccess.c>

    # User-mode smoke (#697 PR-4) — single EL0 entry point that
    # logs and exits, used by the `usertest` shell command.
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/src/user_smoke.c>

    # ELF loader for EL0 user-mode tasks: maps PT_LOAD segments
    # into a per-task user L1 with the right RWX bits. elf.c has
    # the header check it uses.
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/src/elf_user.c>

    # Semihosting (for QEMU test exit)
    kernel/src/semihosting.c

    # ==========================================================================
    # GPU Integration
    # ==========================================================================
    kernel/gpu/gpu.c
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/gpu/cache.c>
    kernel/gpu/gpu_stub.c
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:kernel/gpu/gpu_nvidia.c>

    # ==========================================================================
    # Networking (enabled on platforms with drivers)
    # ==========================================================================
    # VirtIO-Net MMIO driver (ARM64 QEMU only)
    $<$<AND:$<BOOL:${ENABLE_NETWORKING}>,$<STREQUAL:${PLATFORM},QEMU_VIRT>>:kernel/drivers/virtio_net.c>
    # VirtIO-Net PCI driver (x86-64 only)
    $<$<AND:$<BOOL:${ENABLE_NETWORKING}>,$<STREQUAL:${PLATFORM},X86_64>>:kernel/drivers/virtio_net_pci.c>
    # Cadence MACB/GEM driver (Pi 5 only, via RP1 southbridge) — #202
    $<$<AND:$<BOOL:${ENABLE_NETWORKING}>,$<STREQUAL:${PLATFORM},RASPI5>>:kernel/drivers/macb.c>
    # BCM2712 VideoCore mailbox. Not tied to networking (#1246): besides the
    # board MAC for macb.c (#250) it serves the SD clock, the shell's clock
    # commands and the tryboot reboot.
    $<$<STREQUAL:${PLATFORM},RASPI5>:kernel/drivers/bcm_mailbox.c>
    # Realtek RTL8169/RTL8168 driver (Jetson Orin Nano, via Tegra PCIe C8) — #25
    $<$<AND:$<BOOL:${ENABLE_NETWORKING}>,$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>>:kernel/drivers/eth_rtl8169.c>
    # USB core (Phase 1 of #266). Platform-neutral; HCD drivers
    # (Phase 3A XHCI) register against it and are gated separately.
    kernel/usb/core/usb_core.c
    # CDC-ECM class driver (Phase 2 of #266). Gated on networking so
    # it stays linked out on platforms that don't build lwIP.
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/usb/class/cdc_ecm.c>
    # Tegra XHCI host-controller driver (Phase 3A of #266). File
    # itself is always compiled for layout-consistency; the body
    # is #if'd behind PLATFORM_JETSON_ORIN_NANO so non-Jetson
    # platforms link a harmless stub.
    kernel/drivers/usb/xhci/xhci.c
    kernel/drivers/usb/xhci/xhci_device.c
    kernel/drivers/usb/xhci/xhci_ring.c
    kernel/drivers/usb/xhci/xhci_xfer.c
    # UEFI-direct cold bring-up of XUSB (#1084); Jetson-only body.
    kernel/drivers/usb/xhci/xusb_t234_cold.c
    # Jetson EL1 smoke test (one-shot diagnostic) — JETSON_EL1_SMOKE
    $<$<AND:$<BOOL:${JETSON_EL1_SMOKE}>,$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>>:kernel/tests/jetson_el1_smoke.S>
    # Platform-independent networking stack
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/net/sys_arch.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/net/lwip_slm.c>
    # iperf3-compatible server + raw-TCP bulk transfer (#25)
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/net/iperf3_proto.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/net/iperf3d.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/net/bulk_xfer.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/net/slm_chksum.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/src/net_http.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/src/net_shell.c>
    # TCP shell (multi-session) — requires lwIP; Plan §1.3 + §2
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/src/shell_io_tcp.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/src/tcp_shell_server.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/src/tcp_telemetry_server.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/src/telnet.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/src/telnetd_config.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/src/telnetd_autostart.c>

    # Crypto-quality RNG (jitter-pool common path). The arch-side
    # TRNG probes live next to the rest of the per-arch source. #893.
    kernel/src/rng.c
    kernel/src/boot_entropy.c
    kernel/src/rng_shell.c

    # ==========================================================================
    # Lua Scripting - Lua library includes all FP-using code
    # lua_slm.c and lua_shell.c are compiled as part of lua library
    # ==========================================================================
)

# Test sources (Unity framework)
set(TEST_SOURCES
    kernel/tests/unity.c
    kernel/tests/test_harness.c
    # Boot-test filter and repeat (docs/testing.md "Running selected tests")
    kernel/tests/test_filter.c
    kernel/tests/test_test_filter.c
    # Serialized fault dumps (kernel/include/fault_dump.h)
    kernel/tests/test_fault_dump.c
    # Wall-clock bounded waits shared by the tests (#1202, #1205)
    kernel/tests/test_wait.c
    kernel/tests/test_ipc.c
    kernel/tests/test_pi_mutex.c
    # Migration and task lifecycle: #1241, #1147 (gauntlet S3, #1365)
    kernel/tests/test_sched_lifecycle.c
    kernel/tests/test_steal_deque.c
    kernel/tests/test_steal_shares.c
    kernel/tests/test_steal_races.c
    kernel/tests/test_sched_trace.c
    kernel/tests/test_latency_hist.c
    kernel/tests/test_bench_kernel.c
    # Cross-CPU wake of an idle CPU (#1396)
    kernel/tests/test_cross_cpu_wake.c
    kernel/tests/test_gpu_consumer.c
    kernel/tests/test_gpu_tier.c
    kernel/tests/test_operator_library.c
    kernel/tests/test_oplib_pool.c
    kernel/tests/test_oplib_weights_pool.c
    kernel/tests/test_operator_dispatch.c
    kernel/tests/test_oplib_probe.c
    kernel/tests/test_gpu_dispatch_breaker.c
    kernel/tests/test_lockdep_gpu_uart.c
    kernel/tests/test_admin_telemetry.c
    kernel/tests/test_telemetry_feed.c
    kernel/tests/test_rtlock.c
    kernel/tests/test_s5_l6.c
    kernel/tests/test_lua_task_kill.c
    kernel/tests/test_cpu_boost.c
    kernel/tests/test_prompt_kill.c
    kernel/tests/test_kill_latch.c
    kernel/tests/test_cpu_par.c
    kernel/tests/test_input_wait.c
    kernel/tests/test_model_engine.c
    kernel/tests/test_gpu.c
    kernel/tests/test_vfs.c
    kernel/tests/test_shell.c
    kernel/tests/test_shell_session.c
    kernel/tests/test_shell_history.c
    kernel/tests/test_blob_autoload.c
    kernel/tests/test_boot_media.c
    kernel/tests/test_boot_fat.c
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_telnet.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_telnetd_config.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_telnetd_cmd.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_tcp_telemetry_server.c>
    kernel/tests/test_pmm.c
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_pmu.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_kbuf.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_pcie.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_bpmp.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_inference_device.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_hailo.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_hailo_trace.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_hailo_replay.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_hef.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_hef_parser.c>
    kernel/tests/test_littlefs.c
    kernel/tests/test_files_store.c
    # Writers report a failed close or sync (#1579)
    kernel/tests/test_fs_write_errors.c
    # SDHCI driver against a controller in software: busy card, errors (#1594)
    kernel/tests/test_sdhci_busy.c
    kernel/tests/test_x86_boot.c
    kernel/tests/test_elf.c
    # Platform-neutral protocol tests (the proto helpers are pure
    # buffer construction and compile on every platform, even though
    # the bcm_mailbox.c MMIO transport is RASPI5-only).
    kernel/tests/test_bcm_mailbox.c
    # FatFs / FAT32 integration tests — exercises the diskio shim
    # against the ramdisk stub block driver. Stage 2 of #368.
    # Intentionally NOT platform-gated: FatFs and the ramdisk are
    # platform-neutral (no MMIO, only PMM + memcpy), so the same
    # tests are valuable on every test target including x86-64.
    kernel/tests/test_fat32.c
    # SDHCI block driver tests — exercise the QEMU `-device sdhci-pci`
    # path. ARM64-only (uses `pcie.h`, not the legacy x86 `pci.h`).
    # Skips cleanly if QEMU is started without `-device sdhci-pci`.
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_sdhci.c>
    # `kernel` admin command surface tests — Stage 4 of #370. Same
    # ARM64-only gate as test_sdhci.c (it's the same backend stack).
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_kernel_cmd.c>
    # Camera C-API tests + Tegra234 clock-id static_asserts (#396).
    # Pure compile-time + small-buffer tests; runs on every platform.
    kernel/tests/test_camera.c
    # PCIe C8 cold bring-up sequence against a mock (#25).
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_pcie_tegra_cold.c>
    # SHA-256 NIST-vector tests for the vendored library — Stage 4
    # of #370 too, but platform-neutral (pure computation, no MMIO).
    kernel/tests/test_sha256.c
    # Crypto-quality RNG tests (#199a / #893). Platform-neutral —
    # the per-arch TRNG probes are exercised indirectly via the
    # source-dispatch test; the jitter pool is covered everywhere.
    kernel/tests/test_rng.c
    kernel/tests/test_boot_entropy.c
    # SSH daemon tests (#199a / #893). Gated on the same NET_SSHD
    # condition that compiles the daemon itself; the test_harness side
    # adds an #if defined(NET_SSHD) around the suite call so non-SSH
    # builds keep linking.
    $<$<AND:$<BOOL:${ENABLE_NETWORKING}>,$<BOOL:${NET_SSHD}>,$<NOT:$<STREQUAL:${PLATFORM},X86_64>>>:kernel/tests/test_sshd.c>
    # SSH host-key persistence tests (#199b / #892). Gated on
    # NET_SSHD at the source level (whole TU is #if NET_SSHD).
    kernel/tests/test_host_key.c
    # Password DB + scrypt verify tests (#199d / #896). Same TU-level
    # NET_SSHD gate; round-trips through the wolf_heap-backed scrypt.
    kernel/tests/test_passwd.c
    # Dedicated wolfssl heap tests (wolf_heap.c) — alloc / free /
    # realloc paths + magic-stamp + double-free regression.
    kernel/tests/test_wolf_heap.c
    # AES-GCM known answers + throughput through the hardened wolfCrypt
    # (#1559). Same TU-level NET_SSHD gate.
    kernel/tests/test_wolf_aes_gcm.c
    # /etc/sshd.conf parser tests (sshd_autostart.c) — decimal / bool
    # / line parsers exercised in isolation via the test-hook header.
    kernel/tests/test_sshd_autostart.c
    # DTB is ARM64 only (x86-64 doesn't build kernel/src/dtb.c)
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_dtb.c>
    # FDT general-purpose reader (kernel/lib/fdt) — ARM64 only for
    # the same reason as test_dtb.c above
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_fdt.c>
    # ARM64-specific test files (use inline asm not available on x86-64)
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_scheduler.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_model_mem.c>
    # Cross-platform model_mem init smoke test (runs on every target —
    # the larger test_model_mem.c suite is ARM64-only because some of
    # its tests don't fit the x86-64 256 MB QEMU memory budget).
    kernel/tests/test_model_mem_smoke.c
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_eviction.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_slm_load.c>
    # SLM shell verb tests (Phase SLM, M7.1). ARM64-only because the
    # `slm` shell command family compiles against the Rust FFI which
    # is ARM64-gated like the rest of the SLM stack.
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_slm_shell.c>
    # SLM runner component tests (Phase SLM, M8.1). Same ARM64 gate
    # as test_slm_shell.c — the slm_runner library only links on ARM64
    # because rust_slm_session_open / rust_slm_prompt are ARM64-only.
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_slm_runner.c>
    # Dynamic-batching shell verb tests (#55 / PR #917). ARM64-only —
    # the underlying rust_infer_batch_* / rust_infer_stress_run FFI
    # is gated like the rest of the inference stack.
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_infer_shell.c>
    # SLM GPU dispatch counter FFI tests (PR #831). Cross-platform —
    # `slm_runtime_dispatch_stats` / `_reset` are defined for every
    # platform (Jetson has the real impl, others share the stub at
    # the bottom of slm_ffi.c), and the test asserts post-reset zeros
    # + out-of-range safety which holds on both paths. No Rust deps.
    kernel/tests/test_slm_dispatch_stats.c
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_model_loader.c>
    # Files for the refusal tests in test_shell.c and test_lua.c (#1726).
    kernel/tests/test_onnx_files.c
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_model_swap.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_syscall.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_uaccess.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_component.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_vmm.c>
    # Coherency litmus suite + negative controls (#1193). ARM64 only.
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_coherency.c>
    # CPU-shared scheduler state is cacheable; NC block serves DMA (#1193).
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_nc_axis.c>
    # One cache line per per-CPU lock / word (#1263). Every platform.
    kernel/tests/test_percpu_layout.c
    kernel/tests/test_el0_preempt.c
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_net.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_net_http.c>
    # A killed or stopped telnet or SSH session (#1802, #1578, #1427).
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_session_end.c>
    # Carrier contract between NIC drivers and the net layer (#25).
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_net_link.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_net_require.c>
    # iperf3 framing, bulk protocol, several netifs + route policy (#25).
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_iperf3.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_bulk_xfer.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_netif_multi.c>
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_tcp_paws.c>
    # USB core tests (Phase 1 of #266). Platform-neutral — the mock
    # HCD has no real hardware dependency.
    kernel/tests/test_usb_core.c
    # CDC-ECM class driver tests (Phase 2 of #266). Gated on networking
    # because the class driver itself is.
    $<$<BOOL:${ENABLE_NETWORKING}>:kernel/tests/test_cdc_ecm.c>
    # XHCI ring primitive tests (Phase 3A of #266, mothballed). The
    # init-with-buffer ring variants don't pull ncmem, so tests drive
    # them with stack-allocated TRB arrays on every target.
    kernel/tests/test_xhci_ring.c
    # Tegra234 XHCI wrapper + CSB-paging offset tests (Phase 3A.2 of
    # #266). Pure-logic CSB paging math + Linux-reference register
    # offset pinning; runs on every target since xhci_tegra.h is
    # platform-neutral.
    kernel/tests/test_xhci_tegra.c
    # PORTSC decode + context layout (Phase 3A Step 5 of #266).
    kernel/tests/test_xhci_device.c
    # TRB builders for control / bulk (Phase 3A Step 6 + 7b of #266).
    kernel/tests/test_xhci_xfer.c
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_lua.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_integration.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_msg_router.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_gic.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_coop_preempt.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_cpu_supervisor.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_mpidr_lookup.c>
    $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/tests/test_event_wait.c>
    # UEFI-direct relocation decision (#26) — same platforms as efi_stub.c
    $<$<AND:$<NOT:$<STREQUAL:${PLATFORM},RASPI5>>,$<NOT:$<STREQUAL:${PLATFORM},X86_64>>>:kernel/tests/test_efi_reloc.c>
    $<$<AND:$<NOT:$<STREQUAL:${PLATFORM},RASPI5>>,$<NOT:$<STREQUAL:${PLATFORM},X86_64>>>:kernel/tests/test_boot_models.c>
    kernel/tests/test_tegra_cpufreq.c
    kernel/tests/test_tegra_fan.c
    kernel/tests/test_emc_hold.c
    # PCIe C8 / RJ45 power guard and boot decision (#25). Every platform.
    kernel/tests/test_c8_guard.c
    # Jetson UEFI-only entry decision (#1252, ADR 0018). Every platform.
    kernel/tests/test_boot_entry.c
    # RTL8168 descriptor ring logic (#25). Pure, every platform.
    kernel/tests/test_rtl8168_ring.c
    # RTL8168H chip core against a fake register file (#25). Every platform.
    kernel/tests/test_rtl8168_hw.c
    kernel/tests/test_ga10b_netlist.c
    kernel/tests/test_ga10b_ctxsw_ucode.c
    kernel/tests/test_ga10b_acr_blob.c
    kernel/tests/test_ga10b_pmu.c
    kernel/tests/test_ga10b_chan.c
    kernel/tests/test_ga10b_grctx.c
    kernel/tests/test_ga10b_mnist_pipeline.c
    kernel/tests/test_ga10b_cold.c
    kernel/tests/test_ga10b_cold_pipelines.c
    kernel/tests/test_oplib_gpu_as.c
    kernel/tests/test_gpu_chan_state.c
)

# lwIP library sources (QEMU networking only)
set(LWIP_SOURCES
    kernel/lib/lwip/src/core/altcp.c
    kernel/lib/lwip/src/core/altcp_alloc.c
    kernel/lib/lwip/src/core/altcp_tcp.c
    kernel/lib/lwip/src/core/init.c
    kernel/lib/lwip/src/core/def.c
    kernel/lib/lwip/src/core/dns.c
    kernel/lib/lwip/src/core/inet_chksum.c
    kernel/lib/lwip/src/core/ip.c
    kernel/lib/lwip/src/core/mem.c
    kernel/lib/lwip/src/core/memp.c
    kernel/lib/lwip/src/core/netif.c
    kernel/lib/lwip/src/core/pbuf.c
    kernel/lib/lwip/src/core/raw.c
    kernel/lib/lwip/src/core/stats.c
    kernel/lib/lwip/src/core/sys.c
    kernel/lib/lwip/src/core/tcp.c
    kernel/lib/lwip/src/core/tcp_in.c
    kernel/lib/lwip/src/core/tcp_out.c
    kernel/lib/lwip/src/core/timeouts.c
    kernel/lib/lwip/src/core/udp.c
    kernel/lib/lwip/src/core/ipv4/autoip.c
    kernel/lib/lwip/src/core/ipv4/dhcp.c
    kernel/lib/lwip/src/core/ipv4/etharp.c
    kernel/lib/lwip/src/core/ipv4/icmp.c
    kernel/lib/lwip/src/core/ipv4/igmp.c
    kernel/lib/lwip/src/core/ipv4/ip4.c
    kernel/lib/lwip/src/core/ipv4/ip4_addr.c
    kernel/lib/lwip/src/core/ipv4/ip4_frag.c
    kernel/lib/lwip/src/apps/http/http_client.c
    kernel/lib/lwip/src/netif/ethernet.c
)

# Lua 5.4 library sources
set(LUA_SOURCES
    kernel/lib/lua/src/lapi.c
    kernel/lib/lua/src/lauxlib.c
    kernel/lib/lua/src/lbaselib.c
    kernel/lib/lua/src/lcode.c
    kernel/lib/lua/src/lcorolib.c
    kernel/lib/lua/src/lctype.c
    kernel/lib/lua/src/ldblib.c
    kernel/lib/lua/src/ldebug.c
    kernel/lib/lua/src/ldo.c
    kernel/lib/lua/src/ldump.c
    kernel/lib/lua/src/lfunc.c
    kernel/lib/lua/src/lgc.c
    kernel/lib/lua/src/linit.c
    kernel/lib/lua/src/llex.c
    kernel/lib/lua/src/lmathlib.c
    kernel/lib/lua/src/lmem.c
    kernel/lib/lua/src/lobject.c
    kernel/lib/lua/src/lopcodes.c
    kernel/lib/lua/src/lparser.c
    kernel/lib/lua/src/lstate.c
    kernel/lib/lua/src/lstring.c
    kernel/lib/lua/src/lstrlib.c
    kernel/lib/lua/src/ltable.c
    kernel/lib/lua/src/ltablib.c
    kernel/lib/lua/src/ltm.c
    kernel/lib/lua/src/lundump.c
    kernel/lib/lua/src/lvm.c
    kernel/lib/lua/src/lzio.c
)

# Include directories
set(KERNEL_INCLUDES
    ${CMAKE_SOURCE_DIR}/kernel/include
    ${CMAKE_SOURCE_DIR}/kernel/tests
    ${CMAKE_SOURCE_DIR}/kernel/gpu
    ${CMAKE_SOURCE_DIR}/kernel/sched/ai
    ${CMAKE_SOURCE_DIR}/kernel/inference
    ${CMAKE_SOURCE_DIR}/kernel/ai_accel/hailo
    ${CMAKE_SOURCE_DIR}/kernel/lib/littlefs
    ${CMAKE_SOURCE_DIR}/kernel/lib/lwip/src/include
    ${CMAKE_SOURCE_DIR}/kernel/lib/lua/src
    ${CMAKE_SOURCE_DIR}/kernel/drivers/usb/xhci
    ${CMAKE_SOURCE_DIR}/kernel/drivers/bpmp
    ${CMAKE_SOURCE_DIR}/kernel/drivers/pcie
)

# Per-platform arch include paths so test code under kernel/tests
# can pull arch-private headers (e.g. x86_lapic_consts.h) without
# resorting to relative includes.
if(PLATFORM STREQUAL "X86_64")
    list(APPEND KERNEL_INCLUDES ${CMAKE_SOURCE_DIR}/kernel/arch/x86_64)
else()
    list(APPEND KERNEL_INCLUDES ${CMAKE_SOURCE_DIR}/kernel/arch/arm64)
endif()

# Build kernel ELF — include lwIP when networking is enabled
if(ENABLE_NETWORKING)
    add_executable(slmos.elf ${KERNEL_SOURCES} ${TEST_SOURCES} ${LWIP_SOURCES})
else()
    add_executable(slmos.elf ${KERNEL_SOURCES} ${TEST_SOURCES})
endif()
target_include_directories(slmos.elf PRIVATE ${KERNEL_INCLUDES})

# Lockdep sources only when the option is on, so LOCKDEP=OFF images link the
# same objects as before (docs/lockdep.md).
if(RACE_INJECT)
    target_sources(slmos.elf PRIVATE kernel/src/race_inject.c)
endif()

if(PD_WITNESS)
    target_sources(slmos.elf PRIVATE kernel/sched/pd_witness.c)
    if(ENABLE_BOOT_TESTS)
        target_sources(slmos.elf PRIVATE kernel/tests/test_pd_witness.c)
    endif()
endif()

if(USER_BENCH)
    target_sources(slmos.elf PRIVATE kernel/src/bench_user.c kernel/src/user_bench.c)
    if(ENABLE_BOOT_TESTS)
        target_sources(slmos.elf PRIVATE kernel/tests/test_bench_user.c)
    endif()
    # Optimised in every build type, like Release: at -O0 the EL0 programs
    # outgrow the one page of .text.user, and the figures would be those of
    # other code. Release builds get no extra flag.
    set_source_files_properties(kernel/src/bench_user.c kernel/src/user_bench.c
        PROPERTIES COMPILE_OPTIONS "$<$<NOT:$<CONFIG:Release>>:-O2>")
endif()

# The EL0 smoke programs share the one page of .text.user (the linker scripts
# assert it). At -O0 the programs of a test kernel are 6,228 bytes, so a Debug
# test kernel did not link. They are optimised in every build type, like the
# bench programs above; Release builds get no extra flag. The Debug test-kernel
# cell of CI's build matrix (scripts/ci/build_matrix.py, QEMU only) links such
# a kernel.
if(NOT PLATFORM STREQUAL "X86_64")
    set_source_files_properties(kernel/src/user_smoke.c
        PROPERTIES COMPILE_OPTIONS "$<$<NOT:$<CONFIG:Release>>:-O2>")
endif()

# Fails the build of any ARM64 kernel whose system call path lost a hardening
# step (ADR 0019 stage 1 part (a), #1673): the branch-history loop in the EL0
# vectors, the masked call number, the LDTR/STTR copies; with USER_BENCH=ON
# also the steps of the measured calls. slmos.bin is made after it; an old
# one must not outlive a failure.
if(NOT PLATFORM STREQUAL "X86_64")
    string(REGEX REPLACE "objcopy" "objdump" USER_BENCH_OBJDUMP "${CMAKE_OBJCOPY}")
    if(USER_BENCH)
        set(USER_PATH_CHECK_MODE "")
    else()
        set(USER_PATH_CHECK_MODE "--kernel-only")
    endif()
    add_custom_command(TARGET slmos.elf POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -f slmos.bin
        COMMAND python3 "${CMAKE_SOURCE_DIR}/scripts/check-ubench-code.py"
                --objdump "${USER_BENCH_OBJDUMP}" ${USER_PATH_CHECK_MODE}
                $<TARGET_FILE:slmos.elf>
        VERBATIM)
endif()

if(LOCKDEP)
    target_sources(slmos.elf PRIVATE kernel/src/lockdep.c)
    if(ENABLE_BOOT_TESTS)
        target_sources(slmos.elf PRIVATE kernel/tests/test_lockdep.c)
    endif()
endif()

# ---------------------------------------------------------------------------
# build_info.h — version + UTC stamp + git SHA, regenerated every build.
# Emitted under ${CMAKE_BINARY_DIR}/include/ so parallel multi-platform
# builds (e.g. simultaneous QEMU_VIRT and RASPI5 from separate build dirs)
# never race-write the same file. The custom target depends on no inputs,
# so CMake re-runs the generator on every invocation; the script itself
# only rewrites the file when the content changes (avoids no-op relinks
# inside the same UTC second). Both `slmos.elf` and the `lua` static lib
# pick it up via the build-dir include path added below.
#
# Cost: when the UTC second has advanced since the previous build, the
# stamp changes, the header is rewritten, and the three consumer TUs
# (main.c, vfs.c, lua_slm.c) recompile, forcing a relink. That is by
# design — the whole purpose of the stamp is to embed a fresh build
# identity into the kernel image — and is the reason for the
# copy-if-different write above (so back-to-back builds inside the same
# UTC second do not pay the relink cost).
# ---------------------------------------------------------------------------
set(BUILD_INFO_DIR    ${CMAKE_BINARY_DIR}/include)
set(BUILD_INFO_HEADER ${BUILD_INFO_DIR}/build_info.h)
file(MAKE_DIRECTORY ${BUILD_INFO_DIR})
add_custom_target(generate_build_info ALL
    COMMAND ${CMAKE_COMMAND}
        -DSRC_DIR=${CMAKE_SOURCE_DIR}
        -DOUT_FILE=${BUILD_INFO_HEADER}
        -P ${CMAKE_SOURCE_DIR}/cmake/gen_build_info.cmake
    BYPRODUCTS ${BUILD_INFO_HEADER}
    COMMENT "Generating build_info.h"
    VERBATIM
)
add_dependencies(slmos.elf generate_build_info)
target_include_directories(slmos.elf PRIVATE ${BUILD_INFO_DIR})

if(PLATFORM STREQUAL "X86_64")
    # x86-64: no -mgeneral-regs-only (ARM64-only flag)
    target_include_directories(slmos.elf PRIVATE ${CMAKE_SOURCE_DIR}/kernel/include/compat)
    target_compile_definitions(slmos.elf PRIVATE SLM_INTEGRATED_BUILD=1)

    # Build trampoline32.S with -m32, then objcopy to elf64-x86-64
    set(TRAMPOLINE_OBJ ${CMAKE_BINARY_DIR}/trampoline32.o)
    add_custom_command(
        OUTPUT ${TRAMPOLINE_OBJ}
        COMMAND gcc -c -m32 -I${CMAKE_SOURCE_DIR}/kernel/include -DPLATFORM_X86_64=1
                -o ${CMAKE_BINARY_DIR}/trampoline32_temp.o
                ${CMAKE_SOURCE_DIR}/kernel/arch/x86_64/trampoline32.S
        COMMAND objcopy -O elf64-x86-64
                ${CMAKE_BINARY_DIR}/trampoline32_temp.o
                ${TRAMPOLINE_OBJ}
        COMMAND ${CMAKE_COMMAND} -E rm -f ${CMAKE_BINARY_DIR}/trampoline32_temp.o
        DEPENDS ${CMAKE_SOURCE_DIR}/kernel/arch/x86_64/trampoline32.S
        COMMENT "Assembling trampoline32.S (32-bit → 64-bit)"
    )
    add_custom_target(trampoline32 DEPENDS ${TRAMPOLINE_OBJ})
    add_dependencies(slmos.elf trampoline32)
    target_link_options(slmos.elf PRIVATE ${TRAMPOLINE_OBJ})

    # BZIMAGE_BUILD: include the 64-bit bzImage entry stub. The linker
    # script (kernel-x86_64-bzimage.ld) places its .bzimage_entry
    # section at exactly KERNEL_PHYS + 0x200 — where kexec's bzImage64
    # loader jumps after copying the payload. The section is empty in
    # non-bzImage builds so leaving it out of the source list would
    # produce an "empty section" at 0x200 followed by .text drifting
    # down; we include it only when BZIMAGE_BUILD so the other two
    # x86-64 builds stay byte-identical to before.
    if(BZIMAGE_BUILD)
        target_sources(slmos.elf PRIVATE
            kernel/arch/x86_64/bzimage_entry.S)
    endif()

    # Disable PIE (bare-metal kernel loaded at fixed address)
    # -Wl,-n (--nmagic): don't page-align sections — keeps all sections in a
    # single LOAD segment, which is required for QEMU's Multiboot2 loader
    target_link_options(slmos.elf PRIVATE -no-pie -Wl,-n)
else()
    # ARM64: -mgeneral-regs-only avoids FP register pollution
    # -fno-pie: bare-metal kernel at fixed address doesn't need PIE.
    # On the former Jetson kexec boot (removed in #1252), PIE's
    # GOT-relative symbol lookups failed because the GOT page might not
    # be cache-coherent.
    target_compile_options(slmos.elf PRIVATE -mgeneral-regs-only -fno-pie)
endif()

# Boot-test filter (docs/testing.md "Running selected tests"): the test name
# -> suite index, generated from the RUN_TEST lists, and the build-time
# default filter. Boot-test kernels only; other images keep the weak empty
# index in test_filter.c.
if(ENABLE_BOOT_TESTS)
    set(TEST_INDEX_GEN "${CMAKE_BINARY_DIR}/generated/test_index_gen.c")
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated")
    # Every test file, compiled on this platform or not: a name indexed but
    # not built simply never runs (the run reports it as not found).
    file(GLOB TEST_INDEX_INPUTS CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/kernel/tests/*.c")
    add_custom_command(
        OUTPUT  "${TEST_INDEX_GEN}"
        COMMAND python3 "${CMAKE_SOURCE_DIR}/scripts/gen-test-index.py"
                "${TEST_INDEX_GEN}" ${TEST_INDEX_INPUTS}
        DEPENDS "${CMAKE_SOURCE_DIR}/scripts/gen-test-index.py" ${TEST_INDEX_INPUTS}
        COMMENT "Generating boot-test index"
        VERBATIM)
    target_sources(slmos.elf PRIVATE "${TEST_INDEX_GEN}")

    set(TEST_FILTER "" CACHE STRING "Boot tests: run only these tests (comma-separated)")
    set(TEST_REPEAT "" CACHE STRING "Boot tests: passes over TEST_FILTER")
    if(NOT TEST_FILTER STREQUAL "")
        target_compile_definitions(slmos.elf PRIVATE
            "SLMOS_TEST_FILTER_DEFAULT=\"${TEST_FILTER}\"")
    endif()
    if(NOT TEST_REPEAT STREQUAL "")
        target_compile_definitions(slmos.elf PRIVATE
            "SLMOS_TEST_REPEAT_DEFAULT=\"${TEST_REPEAT}\"")
    endif()
endif()

if(WEIGHT_PAGER)
    target_sources(slmos.elf PRIVATE kernel/src/slm_pager_sd.c)
endif()

# SLM golden tests against llama.cpp (#475). On every platform, since the
# runtime takes different code paths per architecture, but only in boot-test
# kernels: TEST_SOURCES go into every image, and these fixtures are about 1.1 MB.
if(ENABLE_BOOT_TESTS)
    target_sources(slmos.elf PRIVATE
        kernel/tests/test_slm_golden.c
        kernel/tests/test_slm_prog.c
        kernel/tests/slm_golden_embed.S)
    if(WEIGHT_PAGER)
        target_sources(slmos.elf PRIVATE kernel/tests/test_slm_pager.c)
    endif()
    set(SLM_GOLDEN_DIR ${CMAKE_SOURCE_DIR}/scripts/fixtures/slm)
    set_source_files_properties(
        kernel/tests/slm_golden_embed.S
        PROPERTIES
        COMPILE_DEFINITIONS "SLM_GOLDEN_OPS_PATH=${SLM_GOLDEN_DIR}/golden_ops.rec;SLM_GOLDEN_QKV_BIAS_PATH=${SLM_GOLDEN_DIR}/golden_qkv_bias.rec;SLM_GOLDEN_TINY_PATH=${SLM_GOLDEN_DIR}/tiny_qwen2.gguf;SLM_GOLDEN_GREEDY_PATH=${SLM_GOLDEN_DIR}/tiny_qwen2_greedy.rec"
        OBJECT_DEPENDS      "${SLM_GOLDEN_DIR}/golden_ops.rec;${SLM_GOLDEN_DIR}/golden_qkv_bias.rec;${SLM_GOLDEN_DIR}/tiny_qwen2.gguf;${SLM_GOLDEN_DIR}/tiny_qwen2_greedy.rec"
    )
endif()

# SLM kernels' registers and shared memory, from the manifest of their cubins.
# Every platform: the table is pure data and the tests read it.
set(SLM_KERNELS_GEN "${CMAKE_BINARY_DIR}/generated/slm_kernels_gen.h")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated")
add_custom_command(
    OUTPUT  "${SLM_KERNELS_GEN}"
    COMMAND python3 "${CMAKE_SOURCE_DIR}/scripts/cuda/gen-slm-kernel-table.py"
            "${CMAKE_SOURCE_DIR}/scripts/cuda/slm/MANIFEST.json" "${SLM_KERNELS_GEN}"
    DEPENDS "${CMAKE_SOURCE_DIR}/scripts/cuda/gen-slm-kernel-table.py"
            "${CMAKE_SOURCE_DIR}/scripts/cuda/slm/MANIFEST.json"
    VERBATIM)
# Named so `make tidy-db` can generate the header without building the kernel:
# clang-tidy has to parse the files that include it.
add_custom_target(slm_kernels_header DEPENDS "${SLM_KERNELS_GEN}")
add_dependencies(slmos.elf slm_kernels_header)
target_sources(slmos.elf PRIVATE "${SLM_KERNELS_GEN}")
target_include_directories(slmos.elf PRIVATE "${CMAKE_BINARY_DIR}/generated")

# `slm gpu golden`: the tiny model and llama.cpp's logits in a production
# image, to compare the GPU program on hardware (#475). About 790 KB.
option(SLM_GPU_GOLDEN "Embed the SLM golden fixture for `slm gpu golden`" OFF)
if(SLM_GPU_GOLDEN)
    target_sources(slmos.elf PRIVATE kernel/src/slm_gpu_golden_embed.S)
    target_compile_definitions(slmos.elf PRIVATE SLM_GPU_GOLDEN)
    set(SLM_GOLDEN_DIR ${CMAKE_SOURCE_DIR}/scripts/fixtures/slm)
    set_source_files_properties(
        kernel/src/slm_gpu_golden_embed.S
        PROPERTIES
        COMPILE_DEFINITIONS "SLM_GOLDEN_TINY_PATH=${SLM_GOLDEN_DIR}/tiny_qwen2.gguf;SLM_GOLDEN_GREEDY_PATH=${SLM_GOLDEN_DIR}/tiny_qwen2_greedy.rec"
        OBJECT_DEPENDS      "${SLM_GOLDEN_DIR}/tiny_qwen2.gguf;${SLM_GOLDEN_DIR}/tiny_qwen2_greedy.rec"
    )
endif()

# `slm golden`: the real-model golden (#1165). llama.cpp's tokens and the exact
# CPU reference's logits for Qwen2.5-1.5B; the model comes from /boot/models.
# About 3.6 MB. `make jetson-real-golden` builds a Jetson image with it.
option(SLM_REAL_GOLDEN "Embed the real-model golden fixture for `slm golden`" OFF)
if(SLM_REAL_GOLDEN)
    target_sources(slmos.elf PRIVATE kernel/src/slm_real_golden_embed.S)
    set(SLM_REAL_GOLDEN_REC ${CMAKE_SOURCE_DIR}/scripts/fixtures/slm/qwen25_real_golden.rec)
    set_source_files_properties(
        kernel/src/slm_real_golden_embed.S
        PROPERTIES
        COMPILE_DEFINITIONS "SLM_REAL_GOLDEN_PATH=${SLM_REAL_GOLDEN_REC}"
        OBJECT_DEPENDS      "${SLM_REAL_GOLDEN_REC}"
    )
endif()

# The `kernel activate` tests check the tryboot.txt that the repo ships.
set_source_files_properties(
    kernel/tests/test_kernel_cmd.c
    PROPERTIES
    COMPILE_DEFINITIONS "DEPLOY_TRYBOOT_TXT=\"${CMAKE_SOURCE_DIR}/deploy/pi5/tryboot.txt\""
    OBJECT_DEPENDS      "${CMAKE_SOURCE_DIR}/deploy/pi5/tryboot.txt"
)

# Feed absolute paths of the demo Lua scripts to demo_scripts.S so GAS's
# .incbin can resolve them regardless of the assembler's working directory.
# OBJECT_DEPENDS makes the .S file rebuild when the scripts change so the
# embedded blob stays in sync with the repo source of truth.
if(EMBED_DEMO_SCRIPTS)
    set_source_files_properties(
        kernel/src/demo_scripts.S
        PROPERTIES
        COMPILE_DEFINITIONS "DEMO_LUA_PATH=${CMAKE_SOURCE_DIR}/scripts/demo.lua;DEMO_MENU_LUA_PATH=${CMAKE_SOURCE_DIR}/scripts/demo_menu.lua;DEMO_AUTO_LUA_PATH=${CMAKE_SOURCE_DIR}/scripts/demo_auto.lua;DEMO_MULTIPROC_LUA_PATH=${CMAKE_SOURCE_DIR}/scripts/multiproc_demo.lua;DEMO_HAILO_LUA_PATH=${CMAKE_SOURCE_DIR}/scripts/demo_hailo.lua;DEMO_ADMIN_LUA_PATH=${CMAKE_SOURCE_DIR}/scripts/admin.lua;DEMO_IMX219_MNIST_LUA_PATH=${CMAKE_SOURCE_DIR}/scripts/demo_imx219_mnist.lua;DEMO_CAMERA_HEATMAP_LUA_PATH=${CMAKE_SOURCE_DIR}/scripts/camera_heatmap.lua;DEMO_CAMERA_SWEEP_LUA_PATH=${CMAKE_SOURCE_DIR}/scripts/camera_sweep.lua;DEMO_CAMERA_FLATFIELD_LUA_PATH=${CMAKE_SOURCE_DIR}/scripts/camera_flatfield.lua;DEMO_CAMERA_METRICS_LUA_PATH=${CMAKE_SOURCE_DIR}/scripts/camera_metrics.lua"
        OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/scripts/demo.lua;${CMAKE_SOURCE_DIR}/scripts/demo_menu.lua;${CMAKE_SOURCE_DIR}/scripts/demo_auto.lua;${CMAKE_SOURCE_DIR}/scripts/multiproc_demo.lua;${CMAKE_SOURCE_DIR}/scripts/demo_hailo.lua;${CMAKE_SOURCE_DIR}/scripts/demo_imx219_mnist.lua;${CMAKE_SOURCE_DIR}/scripts/camera_heatmap.lua;${CMAKE_SOURCE_DIR}/scripts/camera_sweep.lua;${CMAKE_SOURCE_DIR}/scripts/camera_flatfield.lua;${CMAKE_SOURCE_DIR}/scripts/camera_metrics.lua"
    )
endif()

# ============================================================================
# Scheduler MLP .hef (optional .incbin — Phase 6.2c delivery path)
# ============================================================================
#
# Set -DSCHEDULER_HEF_BLOB=path/to/scheduler_mlp_pi5.hef to embed the
# compiled scheduler MLP into the kernel image. sched_hef_init.c writes
# the bytes into /mnt/files/scheduler_mlp.hef at boot so
# `hailo load /mnt/files/scheduler_mlp.hef sched` can reach them. The
# .hef is produced by scripts/hailo/compile_hef.sh (see docs/setup.md
# §Hailo Toolchain).
set(SCHEDULER_HEF_BLOB "" CACHE FILEPATH
    "Path to scheduler_mlp_*.hef to embed via .incbin (Phase 6.2c)")
if(SCHEDULER_HEF_BLOB)
    if(NOT EXISTS "${SCHEDULER_HEF_BLOB}")
        message(FATAL_ERROR "SCHEDULER_HEF_BLOB set but file does not exist: "
                            "${SCHEDULER_HEF_BLOB}")
    endif()
    add_compile_definitions(ENABLE_SCHEDULER_HEF_EMBED=1)
    set_source_files_properties(
        kernel/src/sched_hef_embed.S
        PROPERTIES
        COMPILE_DEFINITIONS "SCHEDULER_HEF_PATH=${SCHEDULER_HEF_BLOB}"
        OBJECT_DEPENDS "${SCHEDULER_HEF_BLOB}"
    )
    message(STATUS "Embedding scheduler MLP .hef: ${SCHEDULER_HEF_BLOB}")
endif()

# ============================================================================
# MNIST test-digit fixtures (optional .incbin — demo / model_infer_file)
# ============================================================================
#
# Set -DMNIST_DIGITS_DIR=path/to/digits/ to embed 10 fp32 digit binaries
# (one per class 0..9, named digit_<class>_idx<N>.bin and produced by
# scripts/mnist-extract-test-digits.py). mnist_digit_init.c writes them
# to /mnt/files/digits/digit_<n>.bin at boot so slm.model_infer_file()
# has a known-good demo set as soon as the shell is up.
set(MNIST_DIGITS_DIR "" CACHE PATH
    "Path to a directory of digit_<class>_idx<N>.bin fp32 fixtures to embed")
if(MNIST_DIGITS_DIR)
    if(NOT IS_DIRECTORY "${MNIST_DIGITS_DIR}")
        message(FATAL_ERROR "MNIST_DIGITS_DIR set but is not a directory: "
                            "${MNIST_DIGITS_DIR}")
    endif()
    add_compile_definitions(ENABLE_MNIST_DIGITS_EMBED=1)
    set_source_files_properties(
        kernel/src/mnist_digit_embed.S
        PROPERTIES
        COMPILE_DEFINITIONS "MNIST_DIGITS_DIR=${MNIST_DIGITS_DIR}"
    )
    message(STATUS "Embedding MNIST test digits from: ${MNIST_DIGITS_DIR}")
endif()

# ============================================================================
# Mock camera frame (.incbin — QEMU-side CI for camera Lua bindings)
# ============================================================================
#
# Generated at build time by scripts/generate-mock-camera-frame.py from
# scripts/fixtures/mock_camera_digit.bin (a 28x28 fp32 MNIST digit).
# Output is 1640x1232 RAW10 RGGB packed, 2,525,600 bytes. The mock
# backend in kernel/src/camera.c returns pointers into this .rodata
# region so Lua scripts can exercise the capture + preprocess +
# inference path on QEMU without IMX219 hardware
# (docs/jetson-camera-imx219-plan.md "QEMU-Side Tasks").
#
# Default ON — production hardware builds that don't need the QEMU
# coverage can drop the 2.5 MB by passing -DMOCK_CAMERA_FRAME=OFF.
option(MOCK_CAMERA_FRAME
    "Embed the QEMU mock camera RAW10 frame (default ON, ~2.5 MB)" ON)
if(MOCK_CAMERA_FRAME)
    set(MOCK_CAMERA_FRAME_DIGIT
        "${CMAKE_SOURCE_DIR}/scripts/fixtures/mock_camera_digit.bin"
        CACHE FILEPATH
        "28x28 fp32 source digit for the mock camera frame")
    set(MOCK_CAMERA_FRAME_BIN "${CMAKE_BINARY_DIR}/mock_camera_frame.bin")
    if(NOT EXISTS "${MOCK_CAMERA_FRAME_DIGIT}")
        message(FATAL_ERROR
            "MOCK_CAMERA_FRAME_DIGIT does not exist: "
            "${MOCK_CAMERA_FRAME_DIGIT}")
    endif()
    # The OBJECT_DEPENDS on camera_mock_embed.S below is what wires the
    # generation into the build — CMake will fire this custom_command
    # whenever the .bin output is missing or older than the digit
    # fixture / the generator script.
    add_custom_command(
        OUTPUT  "${MOCK_CAMERA_FRAME_BIN}"
        COMMAND ${CMAKE_COMMAND} -E echo
                "[gen] mock_camera_frame.bin ← ${MOCK_CAMERA_FRAME_DIGIT}"
        COMMAND python3
                "${CMAKE_SOURCE_DIR}/scripts/generate-mock-camera-frame.py"
                --digit  "${MOCK_CAMERA_FRAME_DIGIT}"
                --output "${MOCK_CAMERA_FRAME_BIN}"
        DEPENDS "${MOCK_CAMERA_FRAME_DIGIT}"
                "${CMAKE_SOURCE_DIR}/scripts/generate-mock-camera-frame.py"
        VERBATIM
    )
    target_sources(slmos.elf PRIVATE kernel/src/camera_mock_embed.S)
    set_source_files_properties(
        kernel/src/camera_mock_embed.S
        PROPERTIES
        COMPILE_DEFINITIONS "MOCK_CAMERA_FRAME_PATH=${MOCK_CAMERA_FRAME_BIN}"
        OBJECT_DEPENDS      "${MOCK_CAMERA_FRAME_BIN}"
    )
    message(STATUS "Embedding mock camera frame from: ${MOCK_CAMERA_FRAME_DIGIT}")
endif()

# ============================================================================
# Operator library blob (.incbin — packed (op_kind,tier,dtype) → SASS table)
# ============================================================================
#
# Set -DOPLIB_BLOB=path/to/operator_library.bin to embed a pre-built
# library produced by `python3 scripts/build-operator-library.py`.
#
# When unset (the default), CMake generates a tiny stub (32 B —
# valid OPLB header with op_count=0) via
# `scripts/build-operator-library-stub.py`. The kernel-side parser
# accepts the stub; every dispatch lookup returns NOT_FOUND so callers
# fall through to CPU. This keeps QEMU and dev builds working without
# Jetson access while preserving a single embedding code path.
#
# The Jetson workflow that produces a real blob is:
#   1. Build each scripts/cuda/*.cu kernel on Jetson (nvcc -arch=sm_87)
#   2. Extract SASS via cuobjdump + dd into scripts/cuda/operator_library/
#   3. Run scripts/build-operator-library.py to pack into a .bin
#   4. Configure CMake with -DOPLIB_BLOB=<path-to-bin>
#
# Steps 1-3 are codified by `scripts/cuda/<op>.cu` header comments.
set(OPLIB_BLOB "" CACHE FILEPATH
    "Path to operator_library.bin to embed. Empty = auto-detect: pack the SASS files in scripts/cuda/operator_library/ via the manifest if any exist, else fall back to a 32-byte op_count=0 stub.")

# Auto-detection: if at least one *_shader.sass file exists in the
# manifest directory we can pack a real operator library (the build
# script's --skip-missing flag handles partial sets). This keeps the
# QEMU stub working on hosts that haven't extracted SASS, and turns
# the Jetson dev loop into one less manual step (no -DOPLIB_BLOB to
# pass on every reconfigure). The presence-check uses CMake's GLOB
# at configure time, so a freshly-built SASS triggers reconfigure
# via CONFIGURE_DEPENDS.
file(GLOB OPLIB_SASS_FILES CONFIGURE_DEPENDS
     "${CMAKE_SOURCE_DIR}/scripts/cuda/operator_library/*_shader.sass")

if(OPLIB_BLOB)
    if(NOT EXISTS "${OPLIB_BLOB}")
        message(FATAL_ERROR "OPLIB_BLOB set but file does not exist: "
                            "${OPLIB_BLOB}")
    endif()
    set(OPLIB_BLOB_FINAL "${OPLIB_BLOB}")
    message(STATUS "Embedding operator library from: ${OPLIB_BLOB}")
elseif(OPLIB_SASS_FILES)
    # Real-SASS path. Pack whatever's in scripts/cuda/operator_library/
    # via the manifest, skipping entries whose SASS hasn't been
    # extracted yet (build-operator-library.py --skip-missing prints
    # one line per skip to stderr so an unexpectedly-empty library
    # is visible without grovelling through build logs).
    set(OPLIB_BLOB_FINAL "${CMAKE_BINARY_DIR}/operator_library.bin")
    set(OPLIB_MANIFEST
        "${CMAKE_SOURCE_DIR}/scripts/cuda/operator_library/MANIFEST.json")
    # SASS that is not what slm/MANIFEST.json describes stops a Jetson build.
    # Other platforms never launch it, and nothing rebuilds it for them after a
    # branch switch, so they leave it out with a warning.
    set(OPLIB_STALE_OPT "--omit-stale")
    if(PLATFORM STREQUAL "JETSON_ORIN_NANO")
        set(OPLIB_STALE_OPT "")
    endif()
    add_custom_command(
        OUTPUT  "${OPLIB_BLOB_FINAL}"
        COMMAND ${CMAKE_COMMAND} -E echo
                "[gen] operator_library.bin (auto-detected SASS)"
        COMMAND python3
                "${CMAKE_SOURCE_DIR}/scripts/build-operator-library.py"
                --skip-missing ${OPLIB_STALE_OPT}
                --slm-manifest "${CMAKE_SOURCE_DIR}/scripts/cuda/slm/MANIFEST.json"
                "${OPLIB_MANIFEST}"
                "${OPLIB_BLOB_FINAL}"
        DEPENDS "${CMAKE_SOURCE_DIR}/scripts/build-operator-library.py"
                "${CMAKE_SOURCE_DIR}/scripts/cuda/gen-slm-kernel-table.py"
                "${CMAKE_SOURCE_DIR}/scripts/cuda/slm/MANIFEST.json"
                "${OPLIB_MANIFEST}"
                ${OPLIB_SASS_FILES}
        VERBATIM
    )
    message(STATUS "Embedding operator library: auto-detected ${OPLIB_MANIFEST} (set OPLIB_BLOB to override)")
else()
    set(OPLIB_BLOB_FINAL "${CMAKE_BINARY_DIR}/operator_library_stub.bin")
    add_custom_command(
        OUTPUT  "${OPLIB_BLOB_FINAL}"
        COMMAND ${CMAKE_COMMAND} -E echo
                "[gen] operator_library_stub.bin (op_count=0)"
        COMMAND python3
                "${CMAKE_SOURCE_DIR}/scripts/build-operator-library-stub.py"
                "${OPLIB_BLOB_FINAL}"
        DEPENDS "${CMAKE_SOURCE_DIR}/scripts/build-operator-library-stub.py"
        VERBATIM
    )
    message(STATUS "Embedding operator library: stub (no SASS files in scripts/cuda/operator_library/; set OPLIB_BLOB to override or extract SASS via the .cu source recipe)")
endif()
# ============================================================================
# Cold-boot MNIST GPU pipeline inputs (.incbin, #1088)
# ============================================================================
#
# models/test/mnist.onnx (weights, read from the protobuf at runtime by
# kernel/gpu/nvidia/ga10b_mnist_pipeline.c) and the synthetic input
# fixture. Both are tracked in git, so no generation step and no
# optional path: every build embeds them (~29 KB). All platforms, so the
# unit tests check the ONNX walk against the real model.
target_sources(slmos.elf PRIVATE kernel/src/mnist_gpu_embed.S)
set_source_files_properties(
    kernel/src/mnist_gpu_embed.S
    PROPERTIES
    COMPILE_DEFINITIONS "MNIST_ONNX_PATH=${CMAKE_SOURCE_DIR}/models/test/mnist.onnx;MNIST_INPUT_SYNTH_PATH=${CMAKE_SOURCE_DIR}/scripts/fixtures/mnist_input_synth.bin"
    OBJECT_DEPENDS      "${CMAKE_SOURCE_DIR}/models/test/mnist.onnx;${CMAKE_SOURCE_DIR}/scripts/fixtures/mnist_input_synth.bin"
)

# ============================================================================
# Cold-boot eviction GPU pipeline weights (#1092)
# ============================================================================
#
# runtime/src/mm/eviction/generated/mlp_policy_f32.rs (the model the Rust
# eviction policy runs) -> a C header of float literals, consumed by
# kernel/gpu/nvidia/ga10b_eviction_weights.c. Plain CMake script, no
# Python; regenerated when the .rs changes. Every platform, so the unit
# tests pin the bytes against the helper's eviction-weights/ files.
set(EVICT_MLP_RS      "${CMAKE_SOURCE_DIR}/runtime/src/mm/eviction/generated/mlp_policy_f32.rs")
set(EVICT_MLP_GEN_DIR "${CMAKE_BINARY_DIR}/generated")
set(EVICT_MLP_GEN_H   "${EVICT_MLP_GEN_DIR}/ga10b_eviction_mlp_weights_gen.h")
file(MAKE_DIRECTORY "${EVICT_MLP_GEN_DIR}")
add_custom_command(
    OUTPUT  "${EVICT_MLP_GEN_H}"
    COMMAND ${CMAKE_COMMAND}
            -DRS_FILE=${EVICT_MLP_RS}
            -DOUT_FILE=${EVICT_MLP_GEN_H}
            -P ${CMAKE_SOURCE_DIR}/cmake/gen_eviction_mlp_weights.cmake
    DEPENDS "${EVICT_MLP_RS}" "${CMAKE_SOURCE_DIR}/cmake/gen_eviction_mlp_weights.cmake"
    COMMENT "Generating ga10b_eviction_mlp_weights_gen.h"
    VERBATIM
)
target_sources(slmos.elf PRIVATE "${EVICT_MLP_GEN_H}")
target_include_directories(slmos.elf PRIVATE "${EVICT_MLP_GEN_DIR}")
set_source_files_properties(
    kernel/gpu/nvidia/ga10b_eviction_weights.c
    PROPERTIES OBJECT_DEPENDS "${EVICT_MLP_GEN_H}"
)

target_sources(slmos.elf PRIVATE kernel/src/oplib_embed.S)
set_source_files_properties(
    kernel/src/oplib_embed.S
    PROPERTIES
    COMPILE_DEFINITIONS "OPLIB_BLOB_PATH=${OPLIB_BLOB_FINAL}"
    OBJECT_DEPENDS      "${OPLIB_BLOB_FINAL}"
)

# ============================================================================
# EL0 hello ELF (user/hello/) — built stand-alone with the ARM64
# toolchain and embedded into the kernel image via .incbin so the
# `run hello` and `userelf` can load it without a filesystem.
# ============================================================================
#
# Built only on ARM64 platforms (the EL0 path is not yet wired on
# x86-64). Uses the same aarch64-none-elf-gcc the kernel uses, but
# with stand-alone user-binary flags: no kernel includes (just
# kernel/include/ for syscall.h + user_syscall.h), no PIC, page-
# aligned segments via -z max-page-size=0x1000 so the loader can
# map each segment with one vmm_user_map_page call per 4 KB page.
# objcopy --strip-all keeps the embedded blob small (<10 KB).
if(NOT PLATFORM STREQUAL "X86_64")
    set(USER_HELLO_ELF "${CMAKE_BINARY_DIR}/user_hello.elf")
    set(USER_HELLO_SRC "${CMAKE_SOURCE_DIR}/user/hello/start.S"
                       "${CMAKE_SOURCE_DIR}/user/hello/main.c")
    set(USER_HELLO_LD  "${CMAKE_SOURCE_DIR}/user/user.ld")

    # Resolve the ARM64 cross compiler / objcopy. CMake's
    # CMAKE_C_COMPILER points at this when PLATFORM is an ARM64
    # variant; we use it directly so the user binary is always built
    # with the same toolchain version as the kernel (avoids weird
    # ABI skew between user and kernel ELFs).
    add_custom_command(
        OUTPUT  "${USER_HELLO_ELF}"
        COMMAND ${CMAKE_C_COMPILER}
                -ffreestanding -nostdlib -static -fno-pic -fno-pie
                -fno-stack-protector -fno-builtin
                -O2 -Wall -Wextra -std=c2x
                -mgeneral-regs-only
                -I ${CMAKE_SOURCE_DIR}/kernel/include
                -T ${USER_HELLO_LD}
                -Wl,-no-pie
                -Wl,-z,max-page-size=0x1000
                -Wl,-z,common-page-size=0x1000
                ${USER_HELLO_SRC}
                -o "${USER_HELLO_ELF}.unstripped"
        COMMAND ${CMAKE_OBJCOPY} --strip-all
                "${USER_HELLO_ELF}.unstripped" "${USER_HELLO_ELF}"
        DEPENDS ${USER_HELLO_SRC} ${USER_HELLO_LD}
        COMMENT "Building EL0 hello ELF (${USER_HELLO_ELF})"
        VERBATIM
    )

    target_sources(slmos.elf PRIVATE kernel/src/user_hello_embed.S)
    set_source_files_properties(
        kernel/src/user_hello_embed.S
        PROPERTIES
        COMPILE_DEFINITIONS "USER_HELLO_ELF_PATH=${USER_HELLO_ELF}"
        OBJECT_DEPENDS      "${USER_HELLO_ELF}"
    )
endif()

# ============================================================================
# User .hef (optional .incbin — Phase 8 real-inference deploy path)
# ============================================================================
#
# Set -DUSER_HEF_BLOB=path/to/model.hef to embed a user-supplied Hailo HEF
# into the kernel image. user_hef_init.c writes the bytes to
# /mnt/files/user.hef at boot so Lua and the shell can reach them without
# a FAT driver. Used for Phase 8 hardware bring-up with a real compiled
# HEF (e.g. resnet_v1_18 for Hailo-8L).
set(USER_HEF_BLOB "" CACHE FILEPATH
    "Path to a user HEF to embed via .incbin (Phase 8)")
# Auto-detect: if no path is passed and the canonical build-time
# output exists, default to it. Keeps "no HEF" builds working when
# the file is absent; opt-out by passing -DUSER_HEF_BLOB="" explicitly
# only matters here when overriding the default with empty string.
if(NOT USER_HEF_BLOB)
    set(_user_hef_default "${CMAKE_SOURCE_DIR}/build/hailo/mnist.hef")
    if(EXISTS "${_user_hef_default}")
        set(USER_HEF_BLOB "${_user_hef_default}")
        message(STATUS "USER_HEF_BLOB auto-detected: ${USER_HEF_BLOB}")
    endif()
endif()
if(USER_HEF_BLOB)
    if(NOT EXISTS "${USER_HEF_BLOB}")
        message(FATAL_ERROR "USER_HEF_BLOB set but file does not exist: "
                            "${USER_HEF_BLOB}")
    endif()
    add_compile_definitions(ENABLE_USER_HEF_EMBED=1)
    target_sources(slmos.elf PRIVATE kernel/src/user_hef_embed.S)
    set_source_files_properties(
        kernel/src/user_hef_embed.S
        PROPERTIES
        COMPILE_DEFINITIONS "USER_HEF_PATH=${USER_HEF_BLOB}"
        OBJECT_DEPENDS "${USER_HEF_BLOB}"
    )
    message(STATUS "Embedding user .hef: ${USER_HEF_BLOB}")
endif()

# ============================================================================
# Hailo-8 boot firmware (optional .incbin)
# ============================================================================
#
# Set -DHAILO_FW_BLOB=path/to/hailo8_fw.bin to embed the Hailo boot
# firmware into the kernel image. Without the option, hailo_shell.c's
# weak externs resolve to NULL and `hailo boot` reports "firmware not
# embedded". The blob is distributed with the Linux HailoRT driver
# (open redistribution) and lives at `hailo8_fw.bin` in that tree.
set(HAILO_FW_BLOB "" CACHE FILEPATH "Path to hailo8_fw.bin to embed via .incbin")
# Auto-detect: search canonical install paths shipped by Hailo's
# Linux driver package, then the build/hailo/ staging dir, then
# ~/Downloads. First-existing wins.
if(NOT HAILO_FW_BLOB)
    foreach(_fw_candidate
        "/usr/lib/firmware/hailo/hailo8_fw.4.23.0.bin"
        "/usr/lib/firmware/hailo/hailo8_fw.bin"
        "${CMAKE_SOURCE_DIR}/build/hailo/hailo8_fw.bin"
        "$ENV{HOME}/Downloads/hailo8_fw.bin")
        if(EXISTS "${_fw_candidate}")
            set(HAILO_FW_BLOB "${_fw_candidate}")
            message(STATUS "HAILO_FW_BLOB auto-detected: ${HAILO_FW_BLOB}")
            break()
        endif()
    endforeach()
endif()
if(HAILO_FW_BLOB)
    if(NOT EXISTS "${HAILO_FW_BLOB}")
        message(FATAL_ERROR
            "HAILO_FW_BLOB=${HAILO_FW_BLOB} does not exist. "
            "Point it at a valid hailo8_fw.bin or leave it unset.")
    endif()
    target_sources(slmos.elf PRIVATE kernel/ai_accel/hailo/hailo_fw.S)
    set_source_files_properties(
        kernel/ai_accel/hailo/hailo_fw.S
        PROPERTIES
        COMPILE_DEFINITIONS "HAILO_FW_BLOB_PATH=${HAILO_FW_BLOB}"
        OBJECT_DEPENDS "${HAILO_FW_BLOB}"
    )
    message(STATUS "  Hailo firmware blob: ${HAILO_FW_BLOB}")
endif()

# Configure LittleFS for freestanding use (no libc)
# - LFS_NO_MALLOC: We use static buffers
# - LFS_NO_ASSERT: No __assert_func in freestanding
# - LFS_NO_DEBUG/WARN/ERROR: No printf in freestanding
set_source_files_properties(
    kernel/lib/littlefs/lfs.c
    kernel/lib/littlefs/lfs_util.c
    PROPERTIES COMPILE_FLAGS "-Wno-unused-parameter -Wno-shadow -Wno-cast-align -DLFS_NO_MALLOC -DLFS_NO_ASSERT -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR"
)

# Configure lwIP for freestanding use
if(ENABLE_NETWORKING)
    set_source_files_properties(
        ${LWIP_SOURCES}
        PROPERTIES COMPILE_FLAGS "-Wno-unused-parameter -Wno-unused-variable -Wno-type-limits -Wno-cast-align -Wno-sign-compare -Wno-strict-prototypes -Wno-redundant-decls"
    )
endif()

# Per-file override: the x86-64 SSE inference kernels need -msse -msse2
# to access SSE intrinsics. The rest of the kernel keeps -mno-sse
# for safety. CR4.OSFXSR / CR4.OSXMMEXCPT / CR0.MP / CR0.EM=0 are set
# in trampoline32.S / ap_trampoline.S (C2 / P3-1) so the SSE
# instructions execute at CPL=0 without #UD / #NM.
if(PLATFORM STREQUAL "X86_64")
    set_source_files_properties(
        kernel/arch/x86_64/sse_kernels.c
        PROPERTIES COMPILE_FLAGS "-msse -msse2"
    )
endif()

# Lua library - uses floating-point so it doesn't get -mgeneral-regs-only
# setjmp.S is architecture-specific (saves callee-saved FP regs on ARM64)
if(PLATFORM STREQUAL "X86_64")
    set(LUA_SETJMP kernel/arch/x86_64/setjmp.S)
else()
    set(LUA_SETJMP kernel/arch/arm64/setjmp.S)
endif()

add_library(lua STATIC ${LUA_SOURCES} kernel/src/lua_stubs.c kernel/src/lua_slm.c kernel/src/lua_shell.c kernel/tests/test_lua_stubs.c ${LUA_SETJMP})
target_include_directories(lua PRIVATE ${KERNEL_INCLUDES} kernel/lib/lua/src ${BUILD_INFO_DIR})
add_dependencies(lua generate_build_info)

# Lua-specific compile flags (relaxed warnings for C99 Lua code, except the
# missing-prototype class below)
if(PLATFORM STREQUAL "X86_64")
    # Lua needs SSE for double (x86-64 ABI returns doubles in xmm0).
    # Override the global -mno-sse flags; only -mno-red-zone for kernel safety.
    target_compile_options(lua PRIVATE
        -std=gnu11
        -ffreestanding
        -nostdlib
        -mno-red-zone -fno-stack-protector -fno-pic
        -msse -msse2
        -Wno-unused-parameter -Wno-unused-variable -Wno-type-limits
        -Wno-cast-align -Wno-sign-compare -Wno-strict-prototypes
        -Wno-redundant-decls -Wno-shadow -Wno-implicit-fallthrough
        -Wno-unused-but-set-variable -Wno-missing-field-initializers
        -Wno-float-conversion -Wno-conversion -Wno-error
        # A call without a prototype returns int: on AArch64 the result is
        # sign-extended into a pointer and faults on Jetson, whose heap is
        # above 0x80000000 (#1199, memchr in lstrlib.c). Keep these errors.
        -Werror=implicit-function-declaration -Werror=int-conversion
        -Werror=int-to-pointer-cast
    )
    target_include_directories(lua PRIVATE ${CMAKE_SOURCE_DIR}/kernel/include/compat)
else()
    target_compile_options(lua PRIVATE
        -std=gnu11
        -ffreestanding
        -nostdlib
        -mcpu=${TARGET_CPU}
        -Wno-unused-parameter -Wno-unused-variable -Wno-type-limits
        -Wno-cast-align -Wno-sign-compare -Wno-strict-prototypes
        -Wno-redundant-decls -Wno-shadow -Wno-implicit-fallthrough
        -Wno-unused-but-set-variable -Wno-missing-field-initializers
        -Wno-float-conversion -Wno-conversion -Wno-error
        # A call without a prototype returns int: on AArch64 the result is
        # sign-extended into a pointer and faults on Jetson, whose heap is
        # above 0x80000000 (#1199, memchr in lstrlib.c). Keep these errors.
        -Werror=implicit-function-declaration -Werror=int-conversion
        -Werror=int-to-pointer-cast
    )
endif()

# Lua configuration defines
target_compile_definitions(lua PRIVATE
    LUA_USE_C89=1
    LUA_32BITS=1
    LUA_USE_LOCALE=0
    LUAI_MAXSTACK=15000
    LUA_MINBUFFER=32
    $<$<STREQUAL:${PLATFORM},X86_64>:PLATFORM_X86_64=1>
)

# Pin the radix character to '.' (ASCII 46) so the float-to-string
# path in lobject.c doesn't deref localeconv()->decimal_point. The
# freestanding stub returns a static lconv with decimal_point=".",
# but a runtime memory-corruption bug has been observed (#544)
# overwriting default_lconv with a bogus pointer between boot and
# the first Lua "%f" formatting call. Bypassing the deref entirely
# makes Lua immune regardless of whether default_lconv is intact.
#
# Function-like macro defines aren't supported by
# target_compile_definitions (CMake silently strips the parens), so
# pass the -D directly via target_compile_options. The right-hand
# side is the character literal `'.'` (C 6.4.4.4 — an integer
# constant of type int), kept readable instead of the equivalent
# decimal 46. CMake list-mode element passes the string verbatim
# without shell interpretation, so the single quotes survive into
# the gcc command line.
target_compile_options(lua PRIVATE
    "-Dlua_getlocaledecpoint()='.'"
)

# Link with Lua library
target_link_libraries(slmos.elf PRIVATE lua)

# ==========================================================================
# SLM Shell library (Phase SLM, M7.1)
#
# `slm` shell verb family. Compiled WITHOUT -mgeneral-regs-only so it
# can call rust_slm_session_open / rust_slm_prompt — both take f32 by
# value (AAPCS64 V0/V1) which the kernel's default FP-disable forbids.
# Same isolation pattern as the `lua` and `ai_sched` libraries above.
# ==========================================================================
add_library(slm_shell STATIC kernel/src/slm_shell.c)
if(SLM_GPU_GOLDEN)
    target_compile_definitions(slm_shell PRIVATE SLM_GPU_GOLDEN)
endif()
if(SLM_REAL_GOLDEN)
    target_compile_definitions(slm_shell PRIVATE SLM_REAL_GOLDEN)
endif()
target_include_directories(slm_shell PRIVATE ${KERNEL_INCLUDES} ${BUILD_INFO_DIR})
add_dependencies(slm_shell generate_build_info)

# Inherit CMAKE_C_STANDARD (set to 23 above) via CMake's per-target
# property — the global -std flag is auto-selected to whichever spelling
# (-std=c23 / -std=c2x / -std=gnu2x) the active toolchain accepts.
set_target_properties(slm_shell PROPERTIES
    C_STANDARD ${CMAKE_C_STANDARD}
    C_STANDARD_REQUIRED ON)

if(PLATFORM STREQUAL "X86_64")
    target_compile_options(slm_shell PRIVATE
        -ffreestanding
        -nostdlib
        -mno-red-zone -fno-stack-protector -fno-pic
        -msse -msse2
    )
    target_include_directories(slm_shell PRIVATE
        ${CMAKE_SOURCE_DIR}/kernel/include/compat)
else()
    # ARM64: omit -mgeneral-regs-only so f32 args can land in V0/V1.
    target_compile_options(slm_shell PRIVATE
        -ffreestanding
        -nostdlib
        -mcpu=${TARGET_CPU}
        -fno-pie
    )
endif()
# Optimization level inherits from CMAKE_BUILD_TYPE (Debug → -O0,
# Release → -O2). Earlier versions hardcoded -O2 here, which forced
# `-O0` Debug kernels to link against an `-O2` slm_shell.o; the Lua
# / nanopb sibling libraries already inherit, so match that pattern.

target_compile_definitions(slm_shell PRIVATE
    $<$<STREQUAL:${PLATFORM},X86_64>:PLATFORM_X86_64=1>
    $<$<STREQUAL:${PLATFORM},QEMU_VIRT>:PLATFORM_QEMU_VIRT=1>
    $<$<STREQUAL:${PLATFORM},RASPI5>:PLATFORM_RASPI5=1>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:PLATFORM_JETSON_ORIN_NANO=1>
)

target_link_libraries(slmos.elf PRIVATE slm_shell)

# ==========================================================================
# SLM Runner library (Phase SLM, M8.1)
#
# `slm-runner` built-in component. Compiled WITHOUT -mgeneral-regs-only
# so it can call rust_slm_session_open / rust_slm_prompt — both take
# f32 by value (AAPCS64 V0/V1) which the kernel's default FP-disable
# forbids. Same isolation pattern as the slm_shell library above.
# The component registers itself via builtin_components[] in
# kernel/src/component_runtime.c (pure C, FP-free) which calls into
# slm_runner_entry through an extern declaration.
# ==========================================================================
add_library(slm_runner STATIC kernel/src/slm_runner.c)
target_include_directories(slm_runner PRIVATE ${KERNEL_INCLUDES} ${BUILD_INFO_DIR})
add_dependencies(slm_runner generate_build_info)

set_target_properties(slm_runner PROPERTIES
    C_STANDARD ${CMAKE_C_STANDARD}
    C_STANDARD_REQUIRED ON)

if(PLATFORM STREQUAL "X86_64")
    target_compile_options(slm_runner PRIVATE
        -ffreestanding
        -nostdlib
        -mno-red-zone -fno-stack-protector -fno-pic
        -msse -msse2
    )
    target_include_directories(slm_runner PRIVATE
        ${CMAKE_SOURCE_DIR}/kernel/include/compat)
else()
    # ARM64: omit -mgeneral-regs-only so f32 args can land in V0/V1.
    target_compile_options(slm_runner PRIVATE
        -ffreestanding
        -nostdlib
        -mcpu=${TARGET_CPU}
        -fno-pie
    )
endif()

target_compile_definitions(slm_runner PRIVATE
    $<$<STREQUAL:${PLATFORM},X86_64>:PLATFORM_X86_64=1>
    $<$<STREQUAL:${PLATFORM},QEMU_VIRT>:PLATFORM_QEMU_VIRT=1>
    $<$<STREQUAL:${PLATFORM},RASPI5>:PLATFORM_RASPI5=1>
    $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:PLATFORM_JETSON_ORIN_NANO=1>
)

target_link_libraries(slmos.elf PRIVATE slm_runner)

# ==========================================================================
# wolfCrypt + wolfSSH (Phase 3 SSH — #199, #893)
#
# Vendored under kernel/lib/{wolfcrypt,wolfssh}/. See VENDOR.md in
# each directory for the pinned upstream tags. SLM-OS local config
# lives in kernel/lib/wolfcrypt/user_settings.h — it's pulled in via
# -DWOLFSSL_USER_SETTINGS=1 on the wolf static-library compile lines.
#
# Built as two separate static libraries so they get relaxed warnings
# (upstream code uses patterns SLM-OS's -Werror would reject) and
# their own include path. Same isolation pattern as the `lua` and
# `nanopb` static libraries above.
#
# ARM64 only (matches the rest of the networking story today). x86-64
# remains "build-clean" but is not the SSH demo target.
# ==========================================================================
if(ENABLE_NETWORKING AND NET_SSHD AND NOT PLATFORM STREQUAL "X86_64")
    set(WOLFCRYPT_SOURCES
        kernel/lib/wolfcrypt/src/random.c
        kernel/lib/wolfcrypt/src/chacha.c
        kernel/lib/wolfcrypt/src/poly1305.c
        kernel/lib/wolfcrypt/src/chacha20_poly1305.c
        kernel/lib/wolfcrypt/src/sha256.c
        kernel/lib/wolfcrypt/src/sha.c
        kernel/lib/wolfcrypt/src/sha512.c
        kernel/lib/wolfcrypt/src/aes.c
        kernel/lib/wolfcrypt/src/hash.c
        kernel/lib/wolfcrypt/src/hmac.c
        kernel/lib/wolfcrypt/src/ed25519.c
        kernel/lib/wolfcrypt/src/fe_operations.c
        kernel/lib/wolfcrypt/src/ge_operations.c
        kernel/lib/wolfcrypt/src/curve25519.c
        kernel/lib/wolfcrypt/src/coding.c
        kernel/lib/wolfcrypt/src/error.c
        kernel/lib/wolfcrypt/src/logging.c
        kernel/lib/wolfcrypt/src/memory.c
        kernel/lib/wolfcrypt/src/wc_port.c
        kernel/lib/wolfcrypt/src/wc_encrypt.c
        kernel/lib/wolfcrypt/src/kdf.c
        kernel/lib/wolfcrypt/src/misc.c
        kernel/lib/wolfcrypt/src/asn.c
        kernel/lib/wolfcrypt/src/sp_int.c
        kernel/lib/wolfcrypt/src/wolfmath.c
        kernel/lib/wolfcrypt/src/pwdbased.c
        # SLM-OS file: #error unless wolfCrypt is built hardened (#1559,
        # kernel/lib/wolfcrypt/slmos_harden.h).
        kernel/lib/wolfcrypt/src/slmos_harden_check.c
    )

    add_library(wolfcrypt STATIC ${WOLFCRYPT_SOURCES})
    target_include_directories(wolfcrypt PUBLIC
        ${CMAKE_SOURCE_DIR}/kernel/lib/wolfcrypt
        ${CMAKE_SOURCE_DIR}/kernel/lib/wolfcrypt/include)
    target_include_directories(wolfcrypt PRIVATE ${KERNEL_INCLUDES})
    target_compile_definitions(wolfcrypt PUBLIC
        WOLFSSL_USER_SETTINGS=1)
    target_compile_options(wolfcrypt PRIVATE
        -std=gnu11
        -ffreestanding
        -nostdlib
        -mcpu=${TARGET_CPU}
        -mgeneral-regs-only
        -fno-pie
        -Wno-unused-parameter -Wno-unused-variable -Wno-type-limits
        -Wno-cast-align -Wno-sign-compare -Wno-strict-prototypes
        -Wno-redundant-decls -Wno-shadow -Wno-implicit-fallthrough
        -Wno-unused-but-set-variable -Wno-missing-field-initializers
        -Wno-conversion -Wno-pointer-arith -Wno-pedantic
        -Wno-cast-function-type -Wno-error
    )

    set(WOLFSSH_SOURCES
        kernel/lib/wolfssh/src/internal.c
        kernel/lib/wolfssh/src/io.c
        kernel/lib/wolfssh/src/log.c
        # wolfssh's misc.c duplicates ForceZero/ConstantCompare/min/c32toa/ato32
        # which wolfcrypt's misc.c already defines; including both produces
        # multiple-definition link errors. wolfcrypt's set is a superset, so
        # we drop the wolfssh one and let wolfssh inline the helpers from
        # wolfcrypt at link time.
        # kernel/lib/wolfssh/src/misc.c
        kernel/lib/wolfssh/src/port.c
        kernel/lib/wolfssh/src/ssh.c
        kernel/lib/wolfssh/src/keygen.c
    )

    add_library(wolfssh STATIC ${WOLFSSH_SOURCES})
    target_include_directories(wolfssh PUBLIC
        ${CMAKE_SOURCE_DIR}/kernel/lib/wolfssh/include)
    target_include_directories(wolfssh PRIVATE ${KERNEL_INCLUDES})
    target_compile_definitions(wolfssh PUBLIC
        WOLFSSL_USER_SETTINGS=1)
    target_compile_options(wolfssh PRIVATE
        -std=gnu11
        -ffreestanding
        -nostdlib
        -mcpu=${TARGET_CPU}
        -mgeneral-regs-only
        -fno-pie
        -Wno-unused-parameter -Wno-unused-variable -Wno-type-limits
        -Wno-cast-align -Wno-sign-compare -Wno-strict-prototypes
        -Wno-redundant-decls -Wno-shadow -Wno-implicit-fallthrough
        -Wno-unused-but-set-variable -Wno-missing-field-initializers
        -Wno-conversion -Wno-pointer-arith -Wno-pedantic
        -Wno-cast-function-type -Wno-error
    )
    target_link_libraries(wolfssh PRIVATE wolfcrypt)

    # SLM-OS-side glue: time, RNG seed, lwIP IO callbacks, listener,
    # accept loop, host-key persistence, shell-session binding,
    # autostart, shell verb.
    target_sources(slmos.elf PRIVATE
        kernel/net/ssh/wolf_os.c
        kernel/net/ssh/wolf_heap.c
        kernel/net/ssh/sshd.c
        kernel/net/ssh/sshd_shell.c
        kernel/net/ssh/host_key.c
        kernel/net/ssh/shell_io_ssh.c
        kernel/net/ssh/sshd_autostart.c
        kernel/net/ssh/passwd.c
        kernel/net/ssh/passwd_shell.c
    )
    target_include_directories(slmos.elf PRIVATE
        ${CMAKE_SOURCE_DIR}/kernel/net/ssh)
    target_link_libraries(slmos.elf PRIVATE wolfssh wolfcrypt)
endif()

# ==========================================================================
# nanopb — freestanding protobuf runtime (for .hef parsing)
# ==========================================================================
# Built as a separate static library so it can take its own compile
# flags: relaxed warnings (nanopb is upstream code, SLM-OS treats
# warnings as errors) and `-DPB_SYSTEM_HEADER="pb_syshdr.h"` so nanopb
# skips <string.h> / <stdlib.h> / <limits.h> and uses the freestanding
# glue in kernel/lib/nanopb/pb_syshdr.h.
#
# ARM64 only for now: x86-64 has its own GPU driver path and doesn't
# need .hef parsing. Enable when a consumer appears.
if(NOT PLATFORM STREQUAL "X86_64")
    # hef.pb.c is the nanopb-generated schema for hef.proto; it links
    # into the same static library as the runtime so it picks up the
    # relaxed-warnings compile options (generated code uses patterns
    # SLM-OS's -Werror would otherwise reject).
    add_library(nanopb STATIC
        kernel/lib/nanopb/pb_common.c
        kernel/lib/nanopb/pb_decode.c
        kernel/lib/nanopb/pb_encode.c
        kernel/ai_accel/hailo/hef.pb.c
    )
    target_include_directories(nanopb PUBLIC
        kernel/lib/nanopb
        kernel/ai_accel/hailo)
    target_compile_options(nanopb PRIVATE
        -ffreestanding
        -nostdlib
        -mcpu=${TARGET_CPU}
        -mgeneral-regs-only
        -fno-pie
        -Wno-unused-parameter -Wno-unused-variable
        -Wno-redundant-decls -Wno-error
    )
    target_compile_definitions(nanopb PRIVATE
        "PB_SYSTEM_HEADER=\"pb_syshdr.h\""
        $<$<STREQUAL:${PLATFORM},QEMU_VIRT>:PLATFORM_QEMU_VIRT=1>
        $<$<STREQUAL:${PLATFORM},RASPI5>:PLATFORM_RASPI5=1>
        $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:PLATFORM_JETSON_ORIN_NANO=1>
    )
    target_link_libraries(slmos.elf PRIVATE nanopb)
    target_include_directories(slmos.elf PRIVATE
        kernel/lib/nanopb
        kernel/ai_accel/hailo)
    target_compile_definitions(slmos.elf PRIVATE
        "PB_SYSTEM_HEADER=\"pb_syshdr.h\""
    )
endif()

# ==========================================================================
# AI Scheduler Library (optional)
# Uses floating-point/NEON — compiled WITHOUT -mgeneral-regs-only.
# Same pattern as Lua library.
# ==========================================================================
# ==========================================================================
# kprintf_float — freestanding %f/%g/%e formatter for kprintf.
#
# Compiled WITHOUT -mgeneral-regs-only so it can do real `double`
# arithmetic. Linked into slmos.elf so the rest of the kernel can
# stay under the FP-register ban (no save/restore on context switch
# or IRQ entry). Float formatting fires only from diagnostic /
# Lua-driven output paths, where the FP-register touch is acceptable.
# ==========================================================================
add_library(kprintf_float STATIC kernel/src/kprintf_float.c)
target_include_directories(kprintf_float PRIVATE ${KERNEL_INCLUDES})

if(PLATFORM STREQUAL "X86_64")
    target_compile_options(kprintf_float PRIVATE
        -ffreestanding
        -nostdlib
        -mno-red-zone -fno-stack-protector -fno-pic
        -msse -msse2
        -O2
    )
else()
    # ARM64: omit -mgeneral-regs-only so FP/NEON is available.
    target_compile_options(kprintf_float PRIVATE
        -ffreestanding
        -nostdlib
        -mcpu=${TARGET_CPU}
        -fno-pie
        -O2
    )
endif()
target_link_libraries(slmos.elf PRIVATE kprintf_float)

option(ENABLE_AI_SCHEDULER "Include AI scheduling models (MLP/PPO)" OFF)

# AI scheduler weight set (#884, sub-ticket of #61).
#   synthetic — Plan A synthetic-trained MLP/PPO weights (default; preserves
#               current behaviour).
#   real      — SLM-OS-fine-tuned weights from sibling repo's --weights-suffix
#               _real export. Requires ai_weights_*_real.c to be present
#               (run scripts/import_ai_weights.sh --include-real). Per #848,
#               both sets are options; neither is "the winner". Switching is
#               build-time, not runtime — the same vtable, just different
#               trained values in the const float arrays.
set(AI_WEIGHTS "synthetic" CACHE STRING "AI scheduler weight set (synthetic|real)")
set_property(CACHE AI_WEIGHTS PROPERTY STRINGS synthetic real)
if(NOT AI_WEIGHTS MATCHES "^(synthetic|real)$")
    message(FATAL_ERROR
        "AI_WEIGHTS must be 'synthetic' or 'real'; got '${AI_WEIGHTS}'. "
        "The STRINGS property is advisory for ccmake — this guard "
        "rejects typos (e.g., 'Real', 'realtime') at configure time "
        "rather than letting them silently fall through to the "
        "synthetic baseline.")
endif()

# Work-stealing scheduler (#59 Phase B, S4 default flip).
#
# Default is ON for the platforms where hardware evidence in
# docs/work-stealing-bench.md supports it; OFF elsewhere. Per
# platform:
#
#   - x86-64: cache-coherent SMP, working reschedule IPI (B1) +
#     TSS IST (A1). Safe by construction. Default ON since Phase B.
#   - Raspberry Pi 5: 3.12× speedup on bench stealing 16 real
#     hardware after the external-lock fix (#158 closed). Default
#     ON.
#   - QEMU ARM64: 1.7× speedup on bench stealing. Default OFF; CI's
#     qemu-test-board-config job runs the suite with it ON (#1702).
#     Turn it on with `make kernel WORK_STEALING=ON` /
#     `make test WORK_STEALING=ON`.
#   - Jetson Orin Nano: 3 consecutive clean `bench stealing 16` runs
#     on jetson-nano-2 (20.9 ms, 2/4/4/4/1/1 distribution across all
#     6 CPUs) after #166 was resolved by moving Jetson onto the Pi 5
#     runtime `spinlock_hw_enabled` model. Default ON.
#
# Override path (either direction) is the Makefile `WORK_STEALING=ON`
# / `WORK_STEALING=OFF` variable, which maps to
# `-DENABLE_WORK_STEALING=ON/OFF`.
if(PLATFORM STREQUAL "X86_64" OR PLATFORM STREQUAL "RASPI5" OR
   PLATFORM STREQUAL "JETSON_ORIN_NANO")
    option(ENABLE_WORK_STEALING "Enable per-CPU work-stealing (#59 Phase B)" ON)
else()
    option(ENABLE_WORK_STEALING "Enable per-CPU work-stealing (#59 Phase B)" OFF)
endif()
if(ENABLE_WORK_STEALING)
    add_compile_definitions(CONFIG_WORK_STEALING=1)
endif()

# ============================================================================
# GSP-RM firmware embedding (Phase E / #28 / x86-64 + Jetson)
# ============================================================================
# NVIDIA GSP-RM firmware is proprietary and lives in /lib/firmware/nvidia/
# on any machine with the NVIDIA driver (or JetPack BSP). Build-time
# extraction via scripts/tools/extract-gsp-firmware.sh produces raw
# binaries under ${CMAKE_BINARY_DIR}/gsp_fw/, which kernel/arch/x86_64/
# nvidia_gsp_firmware.S embeds via `.incbin`. Zero proprietary bytes
# live in the repo.
#
# Default: ON for X86_64 and JETSON_ORIN_NANO; OFF otherwise. Also
# auto-off when the firmware source directory is missing, so CI and
# dev machines without NVIDIA drivers still build.
if(PLATFORM STREQUAL "X86_64")
    set(GSP_CHIP "ga107")
    set(_gsp_default ON)
elseif(PLATFORM STREQUAL "JETSON_ORIN_NANO")
    # GA10B does NOT ship the discrete-Ampere GSP-RM firmware stack
    # (gsp-535.113.01.bin et al.). L4T R36.4.7 /lib/firmware/nvidia/ga10b/
    # contains only nvgpu-native blobs (acr-gsp, FECS/GPCCS, PMU). The
    # 7-phase GSP bringup therefore does not apply on Jetson. Default OFF
    # to keep the build quiet and make the architectural difference
    # explicit. GSP_CHIP is still set so the shared-code paths that
    # reference it compile, but the firmware extraction block is skipped.
    set(GSP_CHIP "ga10b")
    set(_gsp_default OFF)
else()
    set(GSP_CHIP "")
    set(_gsp_default OFF)
endif()
option(ENABLE_GSP_FIRMWARE "Embed NVIDIA GSP firmware blobs (discrete Ampere only)" ${_gsp_default})

if(ENABLE_GSP_FIRMWARE AND GSP_CHIP)
    if(NOT EXISTS "/lib/firmware/nvidia/${GSP_CHIP}/gsp")
        message(WARNING
            "ENABLE_GSP_FIRMWARE=ON but /lib/firmware/nvidia/${GSP_CHIP}/gsp not found. "
            "Install the NVIDIA driver (apt install linux-firmware) or pass "
            "-DENABLE_GSP_FIRMWARE=OFF. Disabling automatically."
        )
        set(ENABLE_GSP_FIRMWARE OFF)
        # Configure again when the firmware is installed (#1247). A missing
        # path can't be watched (it would reconfigure on every build), so watch
        # the nearest directory that exists: its mtime changes when the next
        # one down is created in it.
        set(_gsp_watch "/lib/firmware/nvidia/${GSP_CHIP}")
        while(NOT EXISTS "${_gsp_watch}")
            get_filename_component(_gsp_watch "${_gsp_watch}" DIRECTORY)
        endwhile()
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_gsp_watch}")
    endif()
endif()

if(ENABLE_GSP_FIRMWARE AND GSP_CHIP)
    set(GSP_FW_DIR "${CMAKE_BINARY_DIR}/gsp_fw")
    set(GSP_FW_STAMP "${GSP_FW_DIR}/.stamp")

    add_custom_command(
        OUTPUT ${GSP_FW_STAMP}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${GSP_FW_DIR}
        COMMAND ${CMAKE_SOURCE_DIR}/scripts/tools/extract-gsp-firmware.sh
                ${GSP_FW_DIR} ${GSP_CHIP}
        COMMAND ${CMAKE_COMMAND} -E touch ${GSP_FW_STAMP}
        DEPENDS ${CMAKE_SOURCE_DIR}/scripts/tools/extract-gsp-firmware.sh
        COMMENT "Extracting NVIDIA GSP firmware (${GSP_CHIP}) from /lib/firmware"
        VERBATIM
    )
    add_custom_target(gsp_firmware DEPENDS ${GSP_FW_STAMP})

    # Feed per-blob absolute paths as preprocessor defines into
    # the .S file. GAS's `.incbin` takes a string literal — we
    # can't concatenate "<dir>" "/gsp.bin" the way C does, so each
    # blob gets its own fully-qualified define.
    set(GSP_FW_COMPILE_DEFS "ENABLE_GSP_FIRMWARE=1;GSP_FW_GSP_PATH=${GSP_FW_DIR}/gsp.bin;GSP_FW_BOOTLOADER_PATH=${GSP_FW_DIR}/bootloader.bin;GSP_FW_BOOTER_LOAD_PATH=${GSP_FW_DIR}/booter_load.bin;GSP_FW_BOOTER_UNLOAD_PATH=${GSP_FW_DIR}/booter_unload.bin")

    if(PLATFORM STREQUAL "X86_64")
        set_source_files_properties(
            kernel/arch/x86_64/nvidia_gsp_firmware.S
            PROPERTIES
            COMPILE_DEFINITIONS "${GSP_FW_COMPILE_DEFS}"
            OBJECT_DEPENDS "${GSP_FW_STAMP}"
        )
    elseif(PLATFORM STREQUAL "JETSON_ORIN_NANO")
        # Firmware .S is not in the main source list (requires firmware
        # blobs to exist). Add it here, gated behind ENABLE_GSP_FIRMWARE.
        target_sources(slmos.elf PRIVATE kernel/arch/arm64/nvidia_gsp_firmware.S)
        set_source_files_properties(
            kernel/arch/arm64/nvidia_gsp_firmware.S
            PROPERTIES
            COMPILE_DEFINITIONS "${GSP_FW_COMPILE_DEFS}"
            OBJECT_DEPENDS "${GSP_FW_STAMP}"
        )
    endif()
    add_compile_definitions(ENABLE_GSP_FIRMWARE=1)

    message(STATUS "  GSP firmware: ${GSP_FW_DIR} (chip ${GSP_CHIP})")
endif()

# ============================================================================
# GA10B nvgpu-native firmware (Jetson Orin Nano — integrated Ampere)
# ============================================================================
#
# GA10B does NOT use the discrete-Ampere GSP-RM stack. It uses nvgpu-native
# firmware: ACR-GSP, FECS/GPCCS, PMU, NET runtime images, safety scheduler.
# The firmware lives on the Jetson at /lib/firmware/nvidia/ga10b/; pull it
# to the build host with scripts/tools/fetch-ga10b-firmware.sh.
#
# Gate: set -DGA10B_FIRMWARE_DIR=<path> at configure time. Without
# firmware the tree builds fine; the bringup code detects the missing
# blobs and fails Phase 0 cleanly.
#
# First-configure auto-detect (Jetson only): if the user has not
# already provided GA10B_FIRMWARE_DIR via -D or a prior cache entry,
# and the canonical fetch-script destination
# ($ENV{HOME}/jetson-ga10b-firmware, matching the default in
# scripts/tools/fetch-ga10b-firmware.sh) exists on the build host,
# seed the cache with that path so the canonical demo build picks it
# up automatically. Explicit `-DGA10B_FIRMWARE_DIR=` (empty) keeps
# the firmware embed disabled because the cache entry already exists
# at that point — `DEFINED CACHE{NAME}` (CMake ≥ 3.14; this project
# pins ≥ 3.20 at the top of the file) guards the auto-pick to the
# truly-fresh-configure case. The else branch only runs when the
# cache already holds a value, in which case the trailing
# `set(... CACHE PATH ...)` without FORCE is a no-op — i.e. the
# `_ga10b_initial = ""` assignment can never clobber a user override.
if(PLATFORM STREQUAL "JETSON_ORIN_NANO" AND NOT DEFINED CACHE{GA10B_FIRMWARE_DIR})
    set(_ga10b_default_dir "$ENV{HOME}/jetson-ga10b-firmware")
    if(IS_DIRECTORY "${_ga10b_default_dir}")
        set(_ga10b_initial "${_ga10b_default_dir}")
        message(STATUS "  GA10B firmware: auto-detected at ${_ga10b_default_dir}")
    else()
        set(_ga10b_initial "")
    endif()
else()
    set(_ga10b_initial "")
endif()
# CACHE without FORCE: writes only when the cache entry doesn't exist
# yet, so a user-supplied -DGA10B_FIRMWARE_DIR=... (even empty) is
# preserved across reconfigures.
set(GA10B_FIRMWARE_DIR "${_ga10b_initial}" CACHE PATH
    "Directory containing ga10b nvgpu firmware (see scripts/tools/fetch-ga10b-firmware.sh)")

if(PLATFORM STREQUAL "JETSON_ORIN_NANO" AND GA10B_FIRMWARE_DIR)
    # Verify the required files exist. If the user points us at an empty or
    # incomplete dir, fail fast with a clear message rather than produce a
    # build that's missing ucode.
    set(_ga10b_required
        "acr-gsp.text.encrypt.bin.prod"
        "acr-gsp.data.encrypt.bin.prod"
        "acr-gsp.manifest.encrypt.bin.out.bin.prod"
        "fecs_encrypt_prod.bin"
        "fecs_pkc_sig_encrypt.bin"
        "gpccs_encrypt_prod.bin"
        "gpccs_pkc_sig_encrypt.bin"
        "gpmu_ucode_next_prod_image.bin"
        "gpmu_ucode_next_prod_desc.bin"
        "pmu_pkc_prod_sig.bin"
        "NETA_img_prod_encrypted.bin"
        "NETB_img_prod_encrypted.bin"
        "NETC_img_prod_encrypted.bin"
        "NETD_img_prod_encrypted.bin"
        "safety-scheduler.text.encrypt.bin.prod"
        "safety-scheduler.data.encrypt.bin.prod"
        "safety-scheduler.manifest.encrypt.bin.out.bin.prod")
    set(_ga10b_missing "")
    foreach(_f ${_ga10b_required})
        if(NOT EXISTS "${GA10B_FIRMWARE_DIR}/${_f}")
            list(APPEND _ga10b_missing "${_f}")
        endif()
    endforeach()
    if(_ga10b_missing)
        message(WARNING
            "GA10B_FIRMWARE_DIR=${GA10B_FIRMWARE_DIR} is set but required "
            "files are missing: ${_ga10b_missing}. "
            "Run scripts/tools/fetch-ga10b-firmware.sh to pull from the Jetson. "
            "Disabling GA10B firmware embedding.")
    else()
        target_sources(slmos.elf PRIVATE kernel/arch/arm64/nvidia_ga10b_firmware.S)
        set(_ga10b_defs
            "GA10B_FW_ACR_TEXT_PATH=${GA10B_FIRMWARE_DIR}/acr-gsp.text.encrypt.bin.prod"
            "GA10B_FW_ACR_DATA_PATH=${GA10B_FIRMWARE_DIR}/acr-gsp.data.encrypt.bin.prod"
            "GA10B_FW_ACR_MANIFEST_PATH=${GA10B_FIRMWARE_DIR}/acr-gsp.manifest.encrypt.bin.out.bin.prod"
            "GA10B_FW_FECS_PATH=${GA10B_FIRMWARE_DIR}/fecs_encrypt_prod.bin"
            "GA10B_FW_FECS_SIG_PATH=${GA10B_FIRMWARE_DIR}/fecs_pkc_sig_encrypt.bin"
            "GA10B_FW_GPCCS_PATH=${GA10B_FIRMWARE_DIR}/gpccs_encrypt_prod.bin"
            "GA10B_FW_GPCCS_SIG_PATH=${GA10B_FIRMWARE_DIR}/gpccs_pkc_sig_encrypt.bin"
            "GA10B_FW_PMU_IMAGE_PATH=${GA10B_FIRMWARE_DIR}/gpmu_ucode_next_prod_image.bin"
            "GA10B_FW_PMU_DESC_PATH=${GA10B_FIRMWARE_DIR}/gpmu_ucode_next_prod_desc.bin"
            "GA10B_FW_PMU_SIG_PATH=${GA10B_FIRMWARE_DIR}/pmu_pkc_prod_sig.bin"
            "GA10B_FW_NET_A_PATH=${GA10B_FIRMWARE_DIR}/NETA_img_prod_encrypted.bin"
            "GA10B_FW_NET_B_PATH=${GA10B_FIRMWARE_DIR}/NETB_img_prod_encrypted.bin"
            "GA10B_FW_NET_C_PATH=${GA10B_FIRMWARE_DIR}/NETC_img_prod_encrypted.bin"
            "GA10B_FW_NET_D_PATH=${GA10B_FIRMWARE_DIR}/NETD_img_prod_encrypted.bin"
            "GA10B_FW_SAFETY_TEXT_PATH=${GA10B_FIRMWARE_DIR}/safety-scheduler.text.encrypt.bin.prod"
            "GA10B_FW_SAFETY_DATA_PATH=${GA10B_FIRMWARE_DIR}/safety-scheduler.data.encrypt.bin.prod"
            "GA10B_FW_SAFETY_MANIFEST_PATH=${GA10B_FIRMWARE_DIR}/safety-scheduler.manifest.encrypt.bin.out.bin.prod")
        set_source_files_properties(
            kernel/arch/arm64/nvidia_ga10b_firmware.S
            PROPERTIES
            COMPILE_DEFINITIONS "${_ga10b_defs}"
        )
        add_compile_definitions(ENABLE_GA10B_FIRMWARE=1)
        message(STATUS "  GA10B firmware: ${GA10B_FIRMWARE_DIR}")
    endif()
endif()

if(ENABLE_AI_SCHEDULER)
    add_compile_definitions(CONFIG_AI_SCHEDULER=1)

    # Weight-set selection (#884). Same C symbols (ai_mlp_w0, …) across
    # synthetic and real variants — only the .c filename differs.
    # Compile-time mutually exclusive: linking both would yield duplicate
    # symbol errors. The default `synthetic` preserves existing behaviour;
    # operators opt into `real` via `make kernel AI_WEIGHTS=real` after
    # `scripts/import_ai_weights.sh --include-real`.
    if(AI_WEIGHTS STREQUAL "real")
        # Configure-time existence check for MLP. The MLP fine-tune is
        # the load-bearing path — without it, `AI_WEIGHTS=real` is
        # meaningless. PPO is treated per the import script's
        # documented "optional even with --include-real" stance: fall
        # back to the synthetic PPO when the _real variant isn't
        # present, so an MLP-only sibling-repo export still builds.
        if(NOT EXISTS
           "${CMAKE_CURRENT_SOURCE_DIR}/kernel/sched/ai/ai_weights_mlp_real.c")
            message(FATAL_ERROR
                "AI_WEIGHTS=real but kernel/sched/ai/ai_weights_mlp_real.c "
                "is not present. Run: ./scripts/import_ai_weights.sh "
                "--include-real (after the sibling-repo --weights-suffix "
                "_real export). See docs/fact-sheets/ai-scheduler.md.")
        endif()
        set(_ai_mlp_src kernel/sched/ai/ai_weights_mlp_real.c)
        # Lets test_ga10b_cold_pipelines skip its synthetic-weight
        # checksums (#1092).
        add_compile_definitions(SLMOS_AI_WEIGHTS_REAL=1)
        if(EXISTS
           "${CMAKE_CURRENT_SOURCE_DIR}/kernel/sched/ai/ai_weights_ppo_real.c")
            set(_ai_ppo_src kernel/sched/ai/ai_weights_ppo_real.c)
            message(STATUS "  AI weights: real MLP + real PPO (SLM-OS-fine-tuned, #879)")
        else()
            set(_ai_ppo_src kernel/sched/ai/ai_weights_ppo.c)
            message(STATUS
                "  AI weights: real MLP + synthetic PPO "
                "(no ai_weights_ppo_real.c — PPO fine-tune is optional per "
                "scripts/import_ai_weights.sh --help; build will still link)")
        endif()
    else()
        set(_ai_mlp_src kernel/sched/ai/ai_weights_mlp.c)
        set(_ai_ppo_src kernel/sched/ai/ai_weights_ppo.c)
        message(STATUS "  AI weights: synthetic (Plan A baseline)")
    endif()

    add_library(ai_sched STATIC
        kernel/sched/ai/ai_inference.c
        kernel/sched/ai/ai_state.c
        kernel/sched/ai/sched_ai.c
        kernel/sched/ai/sched_xgb.c
        kernel/sched/ai/runtime_model.c
        kernel/sched/ai/inference_cpu.c
        ${_ai_mlp_src}
        ${_ai_ppo_src}
        kernel/sched/ai/ai_test_helpers.c
        kernel/sched/ai/workloads.c
        kernel/sched/ai/sched_trace_ai.c
        $<$<NOT:$<STREQUAL:${PLATFORM},X86_64>>:kernel/sched/ai/fp_context.S>
        $<$<STREQUAL:${PLATFORM},X86_64>:kernel/sched/ai/fp_context.S>
    )

    target_include_directories(ai_sched PRIVATE
        ${KERNEL_INCLUDES}
        ${CMAKE_SOURCE_DIR}/kernel/sched/ai
    )

    if(PLATFORM STREQUAL "X86_64")
        target_compile_options(ai_sched PRIVATE
            -ffreestanding
            -nostdlib
            -mno-red-zone -fno-stack-protector
            -msse -msse2
            -O2
        )
    else()
        # ARM64: omit -mgeneral-regs-only so FP/NEON is available
        target_compile_options(ai_sched PRIVATE
            -ffreestanding
            -nostdlib
            -mcpu=${TARGET_CPU}
            -fno-pie
            -O2
        )
    endif()

    target_compile_definitions(ai_sched PRIVATE
        $<$<STREQUAL:${PLATFORM},X86_64>:PLATFORM_X86_64=1>
        $<$<STREQUAL:${PLATFORM},QEMU_VIRT>:PLATFORM_QEMU_VIRT=1>
        $<$<STREQUAL:${PLATFORM},RASPI5>:PLATFORM_RASPI5=1>
        $<$<STREQUAL:${PLATFORM},JETSON_ORIN_NANO>:PLATFORM_JETSON_ORIN_NANO=1>
    )

    target_link_libraries(slmos.elf PRIVATE ai_sched)
    message(STATUS "  AI Scheduler: ENABLED (AI_WEIGHTS=${AI_WEIGHTS})")
else()
    message(STATUS "  AI Scheduler: disabled")
endif()

# ==========================================================================
# Eviction Policies (optional model weights)
#
# Policies live entirely in the Rust runtime; CMake only threads the
# feature flags through to cargo via the top-level Makefile. The
# compile definitions are exported so C shell/test code can guard
# calls to the Rust FFI on `CONFIG_AI_EVICTION`.
# ==========================================================================
option(DISABLE_EVICTION "Disable the pluggable eviction-policy framework" OFF)
option(ENABLE_EVICTION_MODELS "Include trained XGBoost + MLP weights (~1.3 MB)" OFF)
set(EVICTION_DEFAULT_POLICY "lru" CACHE STRING
    "Compiled-in default eviction policy when eviction is enabled")
set_property(CACHE EVICTION_DEFAULT_POLICY PROPERTY STRINGS
    lru lfu arc slm xgboost mlp cacheus cacheus_all5 first_candidate)

if(ENABLE_EVICTION_MODELS AND DISABLE_EVICTION)
    message(FATAL_ERROR
        "ENABLE_EVICTION_MODELS requires eviction to be enabled. "
        "Remove -DDISABLE_EVICTION=ON or use DISABLE_EVICTION=OFF EVICTION_MODELS=ON.")
endif()

if(NOT DISABLE_EVICTION)
    add_compile_definitions(CONFIG_AI_EVICTION=1)
    if(ENABLE_EVICTION_MODELS)
        add_compile_definitions(CONFIG_AI_EVICTION_MODELS=1)
        message(STATUS "  Eviction: ENABLED (default=${EVICTION_DEFAULT_POLICY}, trained models)")
    else()
        message(STATUS "  Eviction: ENABLED (default=${EVICTION_DEFAULT_POLICY}, classical + stub ML policies)")
    endif()
else()
    message(STATUS "  Eviction: disabled")
endif()

# Link with Rust runtime (weak C stubs provide fallback if not built)
# --whole-archive forces all Rust symbols to be included, overriding weak C stubs
if(EXISTS ${RUST_LIB})
    target_link_libraries(slmos.elf PRIVATE -Wl,--whole-archive ${RUST_LIB} -Wl,--no-whole-archive)
    message(STATUS "  Rust lib:   ${RUST_LIB}")
else()
    message(STATUS "  Rust lib:   (not built yet - run 'make runtime' first, using C stubs)")
endif()

target_link_options(slmos.elf PRIVATE
    -T${LINKER_SCRIPT}
    -nostdlib
)
# lua_slm.c runs code before each protected call that Lua makes, such as a
# finalizer's: __wrap_luaD_pcall() (#1695).
target_link_options(slmos.elf PRIVATE -Wl,--wrap=luaD_pcall)
# -lgcc must come after object files (provides __popcountdi2 etc.)
target_link_libraries(slmos.elf PRIVATE gcc)

# #1559: WOLFSSL_AES_TOUCH_LINES hides AES table indices only if the tables
# start on 64-byte lines (aes.c aligns them). Check the linked image; on a
# failure delete it, and any slmos.bin from an earlier build, so the next
# build relinks and no deployable image survives the failed build.
if(ENABLE_NETWORKING AND NET_SSHD AND NOT PLATFORM STREQUAL "X86_64")
    add_custom_command(
        TARGET slmos.elf POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E env NM_ARM64=${CMAKE_NM}
                bash ${CMAKE_SOURCE_DIR}/scripts/check-wolfcrypt-harden.sh --elf slmos.elf
                || (${CMAKE_COMMAND} -E rm -f slmos.elf slmos.bin && false)
        COMMENT "Checking wolfCrypt AES table alignment (#1559)"
    )
endif()

# Create binary image from ELF (for booting)
add_custom_command(
    TARGET slmos.elf POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary slmos.elf slmos.bin
    COMMENT "Creating slmos.bin"
)

# ============================================================================
# x86-64 UEFI disk image (for bare-metal boot via SD card / USB)
# ============================================================================
# Produces build/kernel/slmos-x86.img: a 128 MB GPT disk with a single
# 64 MB EFI System Partition containing GRUB (as BOOTX64.EFI) and the
# kernel ELF. Flash to test-pc with `labctl sdwire flash test-pc ...`.
# Replaces the standalone kernel/arch/x86_64/Makefile.test disk-int
# target (deleted in favour of this) — keeps the kernel source list, C
# standard, and Rust staticlib link in a single place.
if(PLATFORM STREQUAL "X86_64")
    find_program(GRUB_MKIMAGE grub-mkimage)
    find_program(MFORMAT mformat)
    find_program(MCOPY mcopy)
    find_program(MMD mmd)
    find_program(SGDISK sgdisk)

    if(GRUB_MKIMAGE AND MFORMAT AND MCOPY AND MMD AND SGDISK)
        set(X86_DISK_IMG      ${CMAKE_BINARY_DIR}/slmos-x86.img)
        set(X86_GRUB_EFI      ${CMAKE_BINARY_DIR}/bootx64.efi)
        set(X86_GRUB_CFG      ${CMAKE_BINARY_DIR}/grub-embed.cfg)

        # ESP partition layout: 1 MB alignment (sector 2048) + 64 MB ESP.
        # FAT32 requires > 65535 total sectors for a well-formed BPB
        # (otherwise mformat / mkfs.vfat stuff the count into the legacy
        # 16-bit TotSec16 field and leave TotSec32 = 0, which UEFI
        # FAT drivers may reject). 64 MB = 131072 sectors, safely above
        # the FAT32 minimum.
        set(X86_ESP_FIRST_SECTOR 2048)
        set(X86_ESP_LAST_SECTOR  133119) # 2048 + 64*2048 - 1
        set(X86_ESP_SECTOR_COUNT 131072) # 64 MB

        # grub.cfg baked into the EFI binary — loads the kernel as
        # multiboot2 from the /slmos/ directory on the ESP.
        file(WRITE ${X86_GRUB_CFG}
"set timeout=0
set default=0
insmod part_gpt
insmod fat
insmod multiboot2
insmod all_video
set gfxpayload=text
search --file --set=root /slmos/kernel.elf
multiboot2 /slmos/kernel.elf
boot
")

        add_custom_command(
            OUTPUT ${X86_GRUB_EFI}
            COMMAND ${GRUB_MKIMAGE} -O x86_64-efi -o ${X86_GRUB_EFI}
                    -p /boot/grub -c ${X86_GRUB_CFG}
                    part_gpt fat multiboot2 search serial all_video
            DEPENDS ${X86_GRUB_CFG}
            COMMENT "Building GRUB x86_64-efi binary"
            VERBATIM
        )

        # Build a 128 MB GPT disk with one 64 MB ESP formatted in-place
        # via mtools — no sudo / no losetup. `mformat -H` sets the BPB
        # hidden_sectors field so UEFI firmware (which probes the FAT
        # header at the partition offset) finds a correctly-described
        # filesystem; without it OVMF drops into the PXE fallback.
        add_custom_command(
            OUTPUT ${X86_DISK_IMG}
            # 1. Zeroed 128 MB disk, GPT with one 64 MB EFI System
            #    Partition starting at 1 MB (sector 2048).
            COMMAND ${CMAKE_COMMAND} -E rm -f ${X86_DISK_IMG}
            COMMAND dd if=/dev/zero of=${X86_DISK_IMG} bs=1M count=128 status=none
            COMMAND ${SGDISK} --clear
                    --new=1:${X86_ESP_FIRST_SECTOR}:${X86_ESP_LAST_SECTOR}
                    --typecode=1:EF00 --change-name=1:EFI
                    ${X86_DISK_IMG}
            # 2. Format the partition in place at byte offset 1 MB.
            #    -H records the partition start (hidden_sectors); -T is
            #    the FAT total sector count. With 131072 sectors (> 65535)
            #    mformat writes TotSec32 correctly for FAT32.
            COMMAND ${MFORMAT} -i ${X86_DISK_IMG}@@1M
                    -F -v SLMOS -H ${X86_ESP_FIRST_SECTOR} -T ${X86_ESP_SECTOR_COUNT} ::
            COMMAND ${MMD} -i ${X86_DISK_IMG}@@1M ::/EFI
            COMMAND ${MMD} -i ${X86_DISK_IMG}@@1M ::/EFI/BOOT
            COMMAND ${MMD} -i ${X86_DISK_IMG}@@1M ::/slmos
            COMMAND ${MCOPY} -i ${X86_DISK_IMG}@@1M ${X86_GRUB_EFI} ::/EFI/BOOT/BOOTX64.EFI
            COMMAND ${MCOPY} -i ${X86_DISK_IMG}@@1M $<TARGET_FILE:slmos.elf> ::/slmos/kernel.elf
            DEPENDS ${X86_GRUB_EFI} slmos.elf
            COMMENT "Building UEFI disk image ${X86_DISK_IMG}"
            VERBATIM
        )

        add_custom_target(slmos-x86-disk DEPENDS ${X86_DISK_IMG})
        message(STATUS "  x86 disk:   make slmos-x86-disk → ${X86_DISK_IMG}")
    else()
        message(STATUS "  x86 disk:   disabled (missing grub-mkimage / mtools / sgdisk)")
    endif()
endif()

# Print configuration summary
message(STATUS "")
message(STATUS "SLM-OS Build Configuration")
message(STATUS "  Version:    ${PROJECT_VERSION}")
message(STATUS "  Platform:   ${PLATFORM}")
message(STATUS "  C Compiler: ${CMAKE_C_COMPILER}")
message(STATUS "  Build Type: ${CMAKE_BUILD_TYPE}")
message(STATUS "")
