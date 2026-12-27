# SLM-OS Top-Level Makefile
# Orchestrates C kernel (CMake) and Rust runtime (Cargo) builds

# ============================================================================
# Configuration
# ============================================================================

# Bare `make` builds the kernel. Pinned explicitly so a target defined
# above `all` can never become the default goal by accident.
.DEFAULT_GOAL := all

# Build type: Debug or Release
BUILD_TYPE ?= Release

# Platform: QEMU_VIRT, JETSON_ORIN_NANO, or RASPI5
PLATFORM ?= QEMU_VIRT

# AI Scheduler: ON for Pi 5 (trained MLP/PPO weights + the
# `hailo load ... sched` path that the inference workflow needs) and
# for Jetson (the ai_mlp weights the GA10B sched-MLP GPU pipeline runs,
# incl. the one the UEFI-direct cold bring-up builds, #1092); OFF
# elsewhere. Override on the command line (AI_SCHED=OFF) if needed.
ifneq ($(filter $(PLATFORM),RASPI5 JETSON_ORIN_NANO),)
    AI_SCHED ?= ON
else
    AI_SCHED ?= OFF
endif

# AI scheduler weight set (#884, sub-ticket of #61).
#   synthetic — Plan A synthetic-trained MLP/PPO weights (default).
#   real      — SLM-OS-fine-tuned weights from sibling repo's
#               --weights-suffix _real export. Requires
#               ai_weights_*_real.c to have been imported via
#               `scripts/import_ai_weights.sh --include-real`.
# Per #848, both sets are options; neither replaces the other.
AI_WEIGHTS ?= synthetic

# Verbose Hailo wire-format diagnostic dumps (context hex rows, VDMA
# register / descriptor dumps, per-submit chatter). Default OFF — the
# verbose polling and descriptor readback paths can perturb timing
# and cache ownership exactly where Phase 8 #253 is being measured.
# Audit F-09 (2026-04-24) flipped the default. Enable explicitly when
# capturing wire-byte diffs vs HailoRT: `make kernel HAILO_WIRE_DEBUG=ON`.
HAILO_WIRE_DEBUG ?= OFF

# Boundary trace framework default mask values. Both default to 0
# (silent at boot). For capture of pre-shell phases (PCIe link train,
# fw boot, post-boot RPC handshake) set non-zero values here, OR
# pass `hailo_trace.phase=...` / `hailo_trace.mech=...` on the
# kernel command line via cmdline.txt → /chosen/bootargs. See
# kernel/ai_accel/hailo/hailo_trace.h for the enum→bit mapping.
# Example: HAILO_TRACE_PHASE_DEFAULT=0x07 HAILO_TRACE_MECH_DEFAULT=0x03
# arms phases LINKUP|FW_BOOT|POSTBOOT for MMIO + PCI cfg.
HAILO_TRACE_PHASE_DEFAULT ?= 0
HAILO_TRACE_MECH_DEFAULT ?= 0

# Work-stealing scheduler (#59 Phase B).
#
# Empty default: let CMakeLists.txt pick the per-platform default
# (ON for x86-64, Pi 5 and Jetson; OFF for QEMU ARM64 — see the
# ENABLE_WORK_STEALING block in CMakeLists.txt). Override explicitly
# with `make kernel ... WORK_STEALING=ON` or `WORK_STEALING=OFF`;
# anything else leaves the platform default in place.
WORK_STEALING ?=

# STEAL_RACES=ON: the forced-window configuration of the scheduler race
# tests (scheduler gauntlet #1365, S2; docs/testing.md "Forced-window
# race tests"). It builds the test kernel with RACE_INJECT=ON (delay points
# hold the racing windows open) and SWITCH_CHECK=ON (the switch-in
# generation/owner check), and runs only the four race tests and
# test_stress_mixed_priorities, which RACE_INJECT=ON holds across two ticks
# (#1515), each STEAL_RACE_REPEAT times. CI runs it as its own qemu-test
# row; locally use `make test-steal-races`, which builds in a separate
# BUILD_DIR so the cached RACE_INJECT/SWITCH_CHECK options never leak into
# build/kernel-test.
STEAL_RACE_TESTS := test_steal_aba_recycled_slot,test_steal_midswitch_outgoing_task,test_pi_mutex_waiter_steal,test_task_current_migration,test_stress_mixed_priorities
STEAL_RACE_REPEAT ?= 20
ifeq ($(STEAL_RACES),ON)
WORK_STEALING := ON
RACE_INJECT := ON
SWITCH_CHECK := ON
RUNTIME_TEST := OFF
TEST_FILTER := $(STEAL_RACE_TESTS)
TEST_REPEAT := $(STEAL_RACE_REPEAT)
endif

# JETSON_HW_TICK=ON enables the per-CPU CNTHP / PPI 26 path on Jetson
# Orin Nano. Requires the patched BL31 from
# tools/tfa-patches/0004-SLM-OS-Jetson-IRQ-routing-patches.patch
# (`make tfa-jetson` + flash). Without that, this option produces a
# kernel that programs CNTHP but never receives the IRQ.
#
# Default flipped to ON for PLATFORM=JETSON_ORIN_NANO once the
# patched BL31 + #752 NULL-bail in maybe_arm_resched_trampoline +
# #753 FP/SIMD trap-frame save chain landed (closes #750). The
# lab Jetson boards (jetson-nano-1 / jetson-nano-2) ship with the
# patched BL31. Dev kits running stock BL31 must override:
#
#   make kernel PLATFORM=JETSON_ORIN_NANO JETSON_HW_TICK=OFF
#
# OFF on every other platform (the option is Jetson-only; CMakeLists
# silently ignores it elsewhere with a STATUS message).
ifeq ($(PLATFORM),JETSON_ORIN_NANO)
    JETSON_HW_TICK ?= ON
else
    JETSON_HW_TICK ?= OFF
endif

# Secondary-CPU preemption via ELR trampoline (timer-driven quantum
# preemption on every CPU). Default ON for Pi 5 (#742/#777) and for
# Jetson when JETSON_HW_TICK=ON (#1050, step 3.4 of
# docs/archive/plans/jetson-preemption-restoration-plan.md); OFF elsewhere.
# Defined after JETSON_HW_TICK because the Jetson default depends on
# it: JETSON_HW_TICK=OFF (stock BL31) keeps the cooperative path.
# CMake then defaults COOP_PREEMPT to OFF when both are ON. Override
# on the command line.
ifeq ($(PLATFORM),RASPI5)
    SECONDARY_PREEMPT ?= ON
else ifeq ($(PLATFORM)-$(JETSON_HW_TICK),JETSON_ORIN_NANO-ON)
    SECONDARY_PREEMPT ?= ON
else
    SECONDARY_PREEMPT ?= OFF
endif
# Legacy alias — still respected for back-compat.
PI5_SECONDARY_PREEMPT ?= $(SECONDARY_PREEMPT)
ifeq ($(PI5_SECONDARY_PREEMPT),ON)
    SECONDARY_PREEMPT := ON
endif

# Coherency gauntlet switch (#1193), Pi 5 and Jetson only. Defaults to
# the current behaviour (ON); empty means ON and passes nothing to CMake,
# so default builds are unchanged.
#
#   SETWAY_INVAL=OFF  Drops the post-MMU DC ISW L1/L2 loop that every
#                     Pi 5 / Jetson secondary runs in smp_boot.S.
#
#   make kernel PLATFORM=JETSON_ORIN_NANO SETWAY_INVAL=OFF
SETWAY_INVAL ?=

# Lockdep-lite for C spinlocks (#1365 L2, docs/lockdep.md). A debug option:
# OFF in production images, ON by default in boot-test kernels.
#
#   make kernel LOCKDEP=ON     production image with lockdep
#   make test LOCKDEP=OFF      test kernel without lockdep
#
# Empty (the default) passes nothing to the production configures, so their
# build signatures and objects are unchanged; the test kernel gets ON.
LOCKDEP ?=
ifneq ($(filter-out ON OFF,$(LOCKDEP)),)
    $(error LOCKDEP must be ON, OFF or unset (got '$(LOCKDEP)'))
endif
KERNEL_LOCKDEP_CMAKE_ARGS = $(if $(filter ON,$(LOCKDEP)),-DLOCKDEP=ON)
KERNEL_TEST_LOCKDEP := $(if $(filter OFF,$(LOCKDEP)),OFF,ON)

# preempt_disabled[] witness (#1287, #1284; kernel/include/pd_witness.h). A
# debug option like LOCKDEP: OFF in production images, ON by default in
# boot-test kernels, where an unexpected witness report fails the suite.
#
#   make kernel PD_WITNESS=ON     production image with the witness
#   make test PD_WITNESS=OFF      test kernel without it
#
# Empty (the default) passes nothing to the production configures, so their
# build signatures and objects are unchanged; the test kernel gets ON.
PD_WITNESS ?=
ifneq ($(filter-out ON OFF,$(PD_WITNESS)),)
    $(error PD_WITNESS must be ON, OFF or unset (got '$(PD_WITNESS)'))
endif
KERNEL_PD_WITNESS_CMAKE_ARGS = $(if $(filter ON,$(PD_WITNESS)),-DPD_WITNESS=ON)
KERNEL_TEST_PD_WITNESS := $(if $(filter OFF,$(PD_WITNESS)),OFF,ON)

# `ubench`: cost of a system call from EL0 and of a round trip between two EL0
# tasks (#1673; kernel/include/bench_user.h). ARM64 only. Like LOCKDEP it is
# OFF in production images and ON by default in (ARM64) boot-test kernels.
#
#   make kernel PLATFORM=RASPI5 USER_BENCH=ON     image with `ubench`
#   make test USER_BENCH=OFF                      test kernel without it
USER_BENCH ?=
ifneq ($(filter-out ON OFF,$(USER_BENCH)),)
    $(error USER_BENCH must be ON, OFF or unset (got '$(USER_BENCH)'))
endif
ifeq ($(PLATFORM)-$(USER_BENCH),X86_64-ON)
    $(error USER_BENCH=ON is ARM64-only: x86-64 has no user mode)
endif
KERNEL_USER_BENCH_CMAKE_ARGS = $(if $(filter ON,$(USER_BENCH)),-DUSER_BENCH=ON)
KERNEL_TEST_USER_BENCH_CMAKE_ARGS = $(if $(filter X86_64,$(PLATFORM)),,-DUSER_BENCH=$(if $(filter OFF,$(USER_BENCH)),OFF,ON))

# CMake arguments for the preemption flags. Every kernel configure rule
# (kernel, kexec, bzImage, test) passes this one variable, and
# print-preempt-config prints it, so scripts/check-preempt-config.sh
# checks the arguments the build really passes rather than a copy (#1050).
KERNEL_PREEMPT_CMAKE_ARGS = $(if $(filter ON,$(SECONDARY_PREEMPT)),-DSECONDARY_PREEMPT=ON) \
                            $(if $(filter ON,$(JETSON_HW_TICK)),-DJETSON_HW_TICK=ON)

# Eviction:
#   DISABLE_EVICTION=ON    — compile out the pluggable eviction framework.
#                            Default OFF, so LRU-style eviction is available.
#   EVICTION_MODELS=ON     — additionally pull in the trained XGBoost +
#                            int8 MLP weights. Run scripts/import_eviction_weights.sh
#                            first to stage the generated files from the sibling
#                            slm-os-page-sim project.
#   EVICTION_DEFAULT_POLICY=<name>
#                          — choose the compiled-in default policy when
#                            eviction is enabled. Default: lru.
DISABLE_EVICTION ?= OFF
EVICTION_MODELS ?= OFF
EVICTION_DEFAULT_POLICY ?= lru

# Back-compat aliases. Keep accepting the old names for now, but map
# them onto the clearer user-facing controls.
ifdef AI_EVICTION
$(warning AI_EVICTION is deprecated; use DISABLE_EVICTION=OFF or ON)
ifeq ($(AI_EVICTION),OFF)
    DISABLE_EVICTION := ON
else
    DISABLE_EVICTION := OFF
endif
endif
ifdef AI_EVICTION_MODELS
$(warning AI_EVICTION_MODELS is deprecated; use EVICTION_MODELS=ON)
EVICTION_MODELS := $(AI_EVICTION_MODELS)
endif

# Embed scripts/*.lua demo scripts via .incbin (#14). Default ON; pass
# EMBED_DEMO_SCRIPTS=OFF to leave them out of the kernel image (saves ~20KB).
# Lua interpreter + slm.* bindings remain functional when OFF.
EMBED_DEMO_SCRIPTS ?= ON

# NET_SSHD=ON builds the SSH daemon (wolfSSH + wolfCrypt) and, for
# `make test`, its suites (test_sshd, test_passwd, test_host_key,
# test_wolf_heap, test_sshd_autostart). NET_SSHD_AUTOSTART and
# NET_SSHD_DEMO_ALLOW_ALL (docs/building.md) refine it. Unset leaves
# CMake's defaults. Like every configure option they are part of the
# build signatures, so toggling one reconfigures (#1068, #1072).
NET_SSHD ?=
NET_SSHD_AUTOSTART ?=
NET_SSHD_DEMO_ALLOW_ALL ?=
ifeq ($(EVICTION_MODELS),ON)
    # Model weights require the base eviction framework.
    DISABLE_EVICTION := OFF
endif

# WEIGHT_PAGER=ON builds `slm pager` (#1534, docs/eviction.md): SLM weights on
# the CPU path are paged through the 2 MB weight pool. For measuring eviction
# policies; OFF in production images. The test kernels have it, unless
# WEIGHT_PAGER=OFF or DISABLE_EVICTION=ON is given. Both halves, the
# `weight_pager` cargo feature and CONFIG_WEIGHT_PAGER, follow the setting.
KERNEL_TEST_WEIGHT_PAGER := $(if $(filter ON,$(DISABLE_EVICTION))$(filter OFF,$(WEIGHT_PAGER)),OFF,ON)
WEIGHT_PAGER ?= OFF
ifneq ($(filter-out ON OFF,$(WEIGHT_PAGER)),)
    $(error WEIGHT_PAGER must be ON or OFF (got '$(WEIGHT_PAGER)'))
endif
ifeq ($(WEIGHT_PAGER)$(DISABLE_EVICTION),ONON)
    $(error WEIGHT_PAGER=ON needs the eviction policies; drop DISABLE_EVICTION=ON)
endif
RUNTIME_WEIGHT_PAGER ?= $(WEIGHT_PAGER)
KERNEL_PAGER_CMAKE_ARGS = $(if $(filter ON,$(WEIGHT_PAGER)),-DWEIGHT_PAGER=ON)

# Optional escape hatch for kernel-oriented CMake cache entries that do
# not yet have first-class Make variables. Intended for bring-up /
# one-shot diagnostics such as `-DJETSON_EL1_SMOKE=ON`.
#
# Example:
#   make kernel-clean
#   make kernel PLATFORM=JETSON_ORIN_NANO \
#       EXTRA_KERNEL_CMAKE_ARGS=-DJETSON_EL1_SMOKE=ON
#
# `slm gpu golden` (#475) is built the same way, with
# EXTRA_KERNEL_CMAKE_ARGS=-DSLM_GPU_GOLDEN=ON (embeds about 790 KB of
# fixtures; see docs/deploy/jetson-uefi-direct.md).
EXTRA_KERNEL_CMAKE_ARGS ?=

# Cargo feature list built from the flags above.
CARGO_FEATURES :=
ifeq ($(EVICTION_MODELS),ON)
    CARGO_FEATURES := ai_eviction_models
else ifeq ($(DISABLE_EVICTION),OFF)
    CARGO_FEATURES := ai_eviction
endif
ifeq ($(CARGO_FEATURES),)
    CARGO_FEATURES_FLAG :=
else
    CARGO_FEATURES_FLAG := --features $(CARGO_FEATURES)
endif

# Lock checks (epic #1365): a debug option, OFF in production images
# (`make kernel`) and ON in the test kernels (`make test`, `kernel-test`).
# LOCKDEP=ON|OFF on the command line sets both (validated above). The Rust
# half is the runtime's `lockdep` cargo feature (sync::RtLock, #1104); the C
# half is the CMake option LOCKDEP, which defines CONFIG_LOCKDEP. Both halves
# derive from the same setting, so they cannot disagree.
LOCKDEP_KERNEL := $(if $(filter ON,$(LOCKDEP)),ON,OFF)
LOCKDEP_KERNEL_TEST := $(KERNEL_TEST_LOCKDEP)
# Which setting `make runtime` builds; the test-kernel build passes its own.
RUNTIME_LOCKDEP ?= $(LOCKDEP_KERNEL)
# Kernel-test hooks in the runtime: OFF for `make runtime` (production);
# runtime-kernel-test turns them on for the boot-test kernels.
RUNTIME_TEST_HOOKS ?= OFF
# Rust heap lock-section timing (cargo feature heap_stats, `mem` "Max lock
# section"): off in production images unless HEAP_STATS=ON; the boot-test
# kernels always have it (runtime-kernel-test).
HEAP_STATS ?= OFF
RUNTIME_HEAP_STATS ?= $(if $(filter ON,$(HEAP_STATS)),ON,OFF)

# Directories
BUILD_DIR := build
KERNEL_BUILD_DIR := $(BUILD_DIR)/kernel
KERNEL_TEST_BUILD_DIR := $(BUILD_DIR)/kernel-test

# Per-build-dir lock files (#934). Two `make kernel PLATFORM=X` invocations
# against different platforms used to silently clobber each other in
# $(KERNEL_BUILD_DIR); the resulting ELF was whichever build finished
# last, regardless of which target the user thought they were building.
# Wrapping the build targets in `flock` on these files makes concurrent
# invocations serialise instead of race. Lock files live in $(BUILD_DIR)
# (parent of the build dirs) so `kernel-clean` and friends don't delete
# them mid-wait.
KERNEL_BUILD_LOCK         := $(BUILD_DIR)/.kernel.lock
KERNEL_TEST_BUILD_LOCK    := $(BUILD_DIR)/.kernel-test.lock
KERNEL_KEXEC_BUILD_LOCK   := $(BUILD_DIR)/.kernel-kexec.lock
KERNEL_BZIMAGE_BUILD_LOCK := $(BUILD_DIR)/.kernel-bzimage.lock
ifeq ($(PLATFORM),X86_64)
    RUNTIME_BUILD_DIR := runtime/target/x86_64-unknown-none
else
    RUNTIME_BUILD_DIR := runtime/target/aarch64-unknown-none
endif

# How QEMU runs x86-64 guests: tcg (emulation, what CI uses) or kvm (the host
# CPU's virtualization; needs an x86-64 Linux host and access to /dev/kvm).
# ARM64 guests always use tcg. docs/building.md "KVM for x86-64 guests".
X86_ACCEL ?= tcg
ifeq ($(filter tcg kvm,$(X86_ACCEL)),)
    $(error X86_ACCEL must be tcg or kvm (got '$(X86_ACCEL)'))
endif
# QEMU_ACCEL is empty for tcg, QEMU's default; the _sched-wake-run guests also
# cap its translation cache.
QEMU_ACCEL :=
QEMU_ACCEL_SW := -accel tcg,tb-size=128
ifeq ($(PLATFORM)-$(X86_ACCEL),X86_64-kvm)
    QEMU_ACCEL := -accel kvm
    QEMU_ACCEL_SW := -accel kvm
endif

# Tools - detect OS and use appropriate paths
ifeq ($(OS),Windows_NT)
    CMAKE := "C:/Program Files/CMake/bin/cmake.exe"
    QEMU := "C:/Program Files/qemu/qemu-system-aarch64.exe"
    MAKE_PROGRAM_ARG := -DCMAKE_MAKE_PROGRAM="C:/cygwin64/bin/make.exe"
else
    CMAKE := cmake
    ifeq ($(PLATFORM),X86_64)
        QEMU := qemu-system-x86_64
    else
        QEMU := qemu-system-aarch64
    endif
    MAKE_PROGRAM_ARG :=
endif

# Toolchain (select based on platform)
ifeq ($(PLATFORM),X86_64)
    TOOLCHAIN_FILE := cmake/toolchain-x86_64-none-elf.cmake
else
    TOOLCHAIN_FILE := cmake/toolchain-aarch64-none-elf.cmake
endif

# QEMU settings
ifeq ($(PLATFORM),X86_64)
    QEMU_MACHINE := q35
    QEMU_CPU := max
    # 1G, same as ARM64 QEMU: the shared test suite needs the default
    # 256 + 128 MB model-memory pools plus a 48 MB (order-14, 64 MB
    # buddy block) FAT32 ramdisk. 256M could satisfy neither (#237).
    QEMU_MEMORY := 1G
    QEMU_CORES := 4
else
    QEMU_MACHINE := virt
    QEMU_CPU := cortex-a76
    QEMU_MEMORY := 1G
    QEMU_CORES := 4
endif

# Output files
KERNEL_ELF := $(KERNEL_BUILD_DIR)/slmos.elf
KERNEL_BIN := $(KERNEL_BUILD_DIR)/slmos.bin
KERNEL_TEST_ELF := $(KERNEL_TEST_BUILD_DIR)/slmos.elf

# ============================================================================
# Default target
# ============================================================================

.PHONY: all
all: kernel
# Note: runtime is built as a dependency of kernel

# ============================================================================
# Kernel (C) targets
# ============================================================================

# AI_WEIGHTS only affects the build when AI_SCHED=ON, so omit it from the
# signature otherwise — keeps signature-driven rebuild detection from
# tripping on a no-op variable change in non-AI builds.
# CMake configure arguments, defined once (#1072). Every kernel build
# variant shares KERNEL_COMMON_CMAKE_ARGS; each adds its own flag. The
# build signatures that decide when a build directory is reconfigured
# are the full argument lists, so an option added here can't be left
# out of one variant's signature (STAGE25_TRACE_PI5 and the blob paths
# had drifted out of some). Recursive (=) so definition order below
# doesn't matter.
KERNEL_COMMON_CMAKE_ARGS = \
	-DCMAKE_TOOLCHAIN_FILE=$(TOOLCHAIN_FILE) \
	-DCMAKE_BUILD_TYPE=$(BUILD_TYPE) \
	-DPLATFORM=$(PLATFORM) \
	$(if $(filter ON,$(AI_SCHED)),-DENABLE_AI_SCHEDULER=ON -DAI_WEIGHTS=$(AI_WEIGHTS)) \
	$(if $(filter ON,$(HAILO_WIRE_DEBUG)),-DHAILO_WIRE_DEBUG=ON) \
	-DHAILO_TRACE_PHASE_DEFAULT=$(HAILO_TRACE_PHASE_DEFAULT) \
	-DHAILO_TRACE_MECH_DEFAULT=$(HAILO_TRACE_MECH_DEFAULT) \
	$(if $(filter ON,$(WORK_STEALING)),-DENABLE_WORK_STEALING=ON) \
	$(if $(filter OFF,$(WORK_STEALING)),-DENABLE_WORK_STEALING=OFF) \
	$(KERNEL_PREEMPT_CMAKE_ARGS) \
	$(if $(filter OFF,$(SETWAY_INVAL)),-DSETWAY_INVAL=OFF) \
	$(if $(filter ON,$(STAGE25_TRACE_PI5)),-DSTAGE25_TRACE_PI5=ON) \
	$(if $(filter ON,$(SLOT_TRACE)),-DSLOT_TRACE=ON) \
	$(if $(filter ON,$(SWITCH_CHECK)),-DSWITCH_CHECK=ON) \
	$(if $(filter ON,$(SWITCH_WINDOW_TEST)),-DSWITCH_WINDOW_TEST=ON) \
	$(if $(filter ON,$(SWO_DIAG)),-DSWO_DIAG=ON) \
	$(if $(filter ON,$(RACE_INJECT)),-DRACE_INJECT=ON) \
	$(if $(filter ON,$(XWAKE_STRICT)),-DXWAKE_STRICT=ON) \
	$(if $(filter ON,$(AP_NO_BOOT_TICK)),-DAP_NO_BOOT_TICK=ON) \
	$(if $(filter ON,$(PMM_CHECK)),-DPMM_CHECK=ON) \
	$(if $(filter ON,$(DISABLE_EVICTION)),-DDISABLE_EVICTION=ON) \
	$(if $(filter ON,$(EVICTION_MODELS)),-DENABLE_EVICTION_MODELS=ON) \
	-DEVICTION_DEFAULT_POLICY=$(EVICTION_DEFAULT_POLICY) \
	$(if $(filter OFF,$(EMBED_DEMO_SCRIPTS)),-DEMBED_DEMO_SCRIPTS=OFF) \
	$(if $(NET_SSHD),-DNET_SSHD=$(NET_SSHD)) \
	$(if $(NET_SSHD_AUTOSTART),-DNET_SSHD_AUTOSTART=$(NET_SSHD_AUTOSTART)) \
	$(if $(NET_SSHD_DEMO_ALLOW_ALL),-DNET_SSHD_DEMO_ALLOW_ALL=$(NET_SSHD_DEMO_ALLOW_ALL))

# Firmware / model blobs and the EL1 smoke switch: main kernel only.
KERNEL_BLOB_CMAKE_ARGS = \
	$(if $(filter ON,$(JETSON_EL1_SMOKE)),-DJETSON_EL1_SMOKE=ON) \
	$(if $(HAILO_FW_BLOB),-DHAILO_FW_BLOB=$(HAILO_FW_BLOB)) \
	$(if $(SCHEDULER_HEF_BLOB),-DSCHEDULER_HEF_BLOB=$(SCHEDULER_HEF_BLOB)) \
	$(if $(USER_HEF_BLOB),-DUSER_HEF_BLOB=$(USER_HEF_BLOB)) \
	$(if $(OPLIB_BLOB),-DOPLIB_BLOB=$(OPLIB_BLOB)) \
	$(if $(MNIST_DIGITS_DIR),-DMNIST_DIGITS_DIR=$(MNIST_DIGITS_DIR))

KERNEL_CMAKE_ARGS         = $(KERNEL_COMMON_CMAKE_ARGS) $(KERNEL_PAGER_CMAKE_ARGS) $(KERNEL_BLOB_CMAKE_ARGS) $(KERNEL_LOCKDEP_CMAKE_ARGS) $(KERNEL_PD_WITNESS_CMAKE_ARGS) $(KERNEL_USER_BENCH_CMAKE_ARGS) $(EXTRA_KERNEL_CMAKE_ARGS)
KERNEL_KEXEC_CMAKE_ARGS   = $(KERNEL_COMMON_CMAKE_ARGS) $(KERNEL_PAGER_CMAKE_ARGS) -DKEXEC_BUILD=1 $(KERNEL_LOCKDEP_CMAKE_ARGS) $(KERNEL_PD_WITNESS_CMAKE_ARGS) $(EXTRA_KERNEL_CMAKE_ARGS)
KERNEL_BZIMAGE_CMAKE_ARGS = $(KERNEL_COMMON_CMAKE_ARGS) $(KERNEL_PAGER_CMAKE_ARGS) -DBZIMAGE_BUILD=1 $(KERNEL_LOCKDEP_CMAKE_ARGS) $(KERNEL_PD_WITNESS_CMAKE_ARGS) $(EXTRA_KERNEL_CMAKE_ARGS)
# Boot-test filter (docs/testing.md "Running selected tests"):
#   make kernel-test TEST_FILTER=test_a,test_b TEST_REPEAT=50
# bakes the filter into the test kernel, for boot paths that cannot pass a
# kernel command line. A change re-configures the build directory (the
# signature below includes these flags), so an unfiltered build never
# inherits a cached filter.
KERNEL_TEST_FILTER_ARGS = \
	$(if $(TEST_FILTER),-DTEST_FILTER=$(TEST_FILTER)) \
	$(if $(TEST_REPEAT),-DTEST_REPEAT=$(TEST_REPEAT)) \
	$(if $(filter ON,$(FAULT_DUMP_SELFTEST)),-DFAULT_DUMP_SELFTEST=ON)
KERNEL_TEST_CMAKE_ARGS    = $(KERNEL_COMMON_CMAKE_ARGS) -DENABLE_BOOT_TESTS=ON -DWEIGHT_PAGER=$(KERNEL_TEST_WEIGHT_PAGER) -DLOCKDEP=$(KERNEL_TEST_LOCKDEP) -DPD_WITNESS=$(KERNEL_TEST_PD_WITNESS) $(KERNEL_TEST_USER_BENCH_CMAKE_ARGS) $(KERNEL_TEST_FILTER_ARGS) $(EXTRA_KERNEL_CMAKE_ARGS)

KERNEL_BUILD_SIGNATURE         = $(strip $(KERNEL_CMAKE_ARGS))
KERNEL_KEXEC_BUILD_SIGNATURE   = $(strip $(KERNEL_KEXEC_CMAKE_ARGS))
KERNEL_BZIMAGE_BUILD_SIGNATURE = $(strip $(KERNEL_BZIMAGE_CMAKE_ARGS))
KERNEL_TEST_BUILD_SIGNATURE    = $(strip $(KERNEL_TEST_CMAKE_ARGS))

# Each _kernel*-build rule configures from its recipe, in a sub-make, so that it
# happens after `runtime` and the config check have finished. Under `make -j`, a
# configure prerequisite would run beside them: CMake decides at configure time whether
# to link the Rust library, so it would link the C stubs on a tree without one (#1144).
# Make also records whether the build's Makefile exists when it first considers that
# file, so it would not reconfigure after the check had wiped the directory.
#
# Each config check also waits for its stale-lock check where the kernel has one: both
# write to the build directory, and either can delete it.
#
# Wipe and reconfigure a build directory when its signature changed.
# $(call kernel_config_check,<label>,<build dir>,<signature>)
define kernel_config_check
	@sig='$(3)'; \
	stamp="$(2)/.build-config"; \
	if [ -f "$$stamp" ] && [ "$$(cat "$$stamp")" = "$$sig" ]; then \
		:; \
	else \
		echo "$(1) build options changed; reconfiguring $(2)"; \
		rm -rf "$(2)"; \
		mkdir -p "$(2)"; \
		printf '%s\n' "$$sig" > "$$stamp"; \
	fi
endef

# Check for stale file locks in build directories (Windows issue with
# ungraceful QEMU/GDB termination). If we can't create slmos.elf, nuke the
# directory to clear the stale lock.
.PHONY: check-build-dir check-kernel-build-dir check-kernel-test-build-dir
check-build-dir: check-kernel-build-dir

check-kernel-build-dir:
	@if [ -d "$(KERNEL_BUILD_DIR)" ]; then \
		if ! touch "$(KERNEL_BUILD_DIR)/slmos.elf.test" 2>/dev/null; then \
			echo "WARNING: Stale lock detected in $(KERNEL_BUILD_DIR)"; \
			echo "         (Usually from ungraceful QEMU/GDB termination)"; \
			echo "         Cleaning build directory..."; \
			rm -rf "$(KERNEL_BUILD_DIR)"; \
		else \
			rm -f "$(KERNEL_BUILD_DIR)/slmos.elf.test"; \
		fi \
	fi

check-kernel-test-build-dir:
	@if [ -d "$(KERNEL_TEST_BUILD_DIR)" ]; then \
		if ! touch "$(KERNEL_TEST_BUILD_DIR)/slmos.elf.test" 2>/dev/null; then \
			echo "WARNING: Stale lock detected in $(KERNEL_TEST_BUILD_DIR)"; \
			echo "         (Usually from ungraceful QEMU/GDB termination)"; \
			echo "         Cleaning build directory..."; \
			rm -rf "$(KERNEL_TEST_BUILD_DIR)"; \
		else \
			rm -f "$(KERNEL_TEST_BUILD_DIR)/slmos.elf.test"; \
		fi \
	fi

.PHONY: kernel-config-check
kernel-config-check: check-build-dir
	$(call kernel_config_check,Kernel,$(KERNEL_BUILD_DIR),$(KERNEL_BUILD_SIGNATURE))

.PHONY: kernel
kernel:
	@mkdir -p $(BUILD_DIR)
	@flock --verbose $(KERNEL_BUILD_LOCK) \
	    $(MAKE) --no-print-directory _kernel-build

.PHONY: _kernel-build
_kernel-build: runtime kernel-config-check
	@# Jetson: build missing or stale SASS before CMake globs it, or warn that
	@# the GPU paths will be CPU-only (scripts/cuda/ensure-oplib-shaders.sh).
	$(if $(filter JETSON_ORIN_NANO,$(PLATFORM)),@bash scripts/cuda/ensure-oplib-shaders.sh)
	@test -f $(KERNEL_BUILD_DIR)/Makefile || $(MAKE) --no-print-directory $(KERNEL_BUILD_DIR)/Makefile
	@echo "Building kernel..."
	$(CMAKE) --build $(KERNEL_BUILD_DIR)

# ============================================================================
# Pi 5 EL3 armstub (Track C of #134)
# ============================================================================
#
# Builds kernel/arch/arm64/armstub8-2712.S into a flat binary that the
# Pi 5 firmware loads at EL3 (with `armstub=armstub8-2712.bin` in
# config.txt). The stub clears SCR_EL3.IRQ/FIQ so non-secure timer
# interrupts deliver to EL1 — see PR #639 for the diagnostic chain
# that pinned this register.
#
# Output: build/armstub/armstub8-2712.bin (~256 bytes)
#
# Tooling: re-uses the kernel ARM cross toolchain. Only available on
# ARM64 platforms (Pi 5 specifically — the source hardcodes BCM2712
# GIC-400 base address).
#
# WARNING: Deploying this binary REPLACES TF-A's BL31. PSCI stops
# working. See docs/archive/investigations/pi5-armstub-track-c.md for the integration plan.
ARMSTUB_BUILD_DIR := build/armstub
ARMSTUB_SRC      := kernel/arch/arm64/armstub8-2712.S
ARMSTUB_ELF      := $(ARMSTUB_BUILD_DIR)/armstub8-2712.elf
ARMSTUB_BIN      := $(ARMSTUB_BUILD_DIR)/armstub8-2712.bin
ARMSTUB_CC       := aarch64-none-elf-gcc
ARMSTUB_OBJCOPY  := aarch64-none-elf-objcopy

.PHONY: armstub-pi5
armstub-pi5: $(ARMSTUB_BIN)
	@echo "Built $(ARMSTUB_BIN) ($$(stat -c%s $(ARMSTUB_BIN)) bytes)"
	@echo "  Deploy: copy to Pi 5 boot partition + add 'armstub=armstub8-2712.bin' to config.txt"
	@echo "  WARNING: replaces TF-A; see docs/archive/investigations/pi5-armstub-track-c.md before booting"

$(ARMSTUB_BIN): $(ARMSTUB_ELF)
	@$(ARMSTUB_OBJCOPY) -O binary $< $@

$(ARMSTUB_ELF): $(ARMSTUB_SRC) | $(ARMSTUB_BUILD_DIR)
	@echo "Assembling Pi 5 armstub..."
	@$(ARMSTUB_CC) -nostdlib -nostartfiles \
		-Wl,--section-start=.text=0 \
		-o $@ $<

$(ARMSTUB_BUILD_DIR):
	@mkdir -p $(ARMSTUB_BUILD_DIR)

.PHONY: armstub-clean
armstub-clean:
	@rm -rf $(ARMSTUB_BUILD_DIR)

# ============================================================================
# Pi 5 custom TF-A bl31.bin (Track C Stage 2 of #134)
# ============================================================================
#
# Builds a patched Arm Trusted Firmware-A BL31 with the SLM-OS Pi 5 IRQ
# routing fixes applied (see tools/tfa-patches/README.md).
#
# Output: build/armstub/armstub8-2712.bin (~32 KB).
#
# Requires:
#   - ~/slmos-ref/tf-a/ (working tree of ARM-software/arm-trusted-firmware
#     in the local-only reference library — see CLAUDE.md "Reference File
#     Cache"). If absent, the target clones it. Patches are applied via
#     `git am` on a fresh `slmos-pi5-irq-routing` branch.
#   - aarch64-none-elf-gcc on PATH or via /opt/arm-gnu-toolchain.
#
# Conventions:
#   - The TF-A working tree lives outside this repo at ~/slmos-ref/tf-a.
#     Not committed.
#   - Patches in tools/tfa-patches/ are the canonical source of changes.
#   - Re-running `make tfa-pi5` is idempotent IF the patches already
#     applied. To re-apply after changes, `make tfa-pi5-reset` resets
#     the TF-A clone to upstream master and re-applies all patches.
TFA_DIR        := $(HOME)/slmos-ref/tf-a
TFA_REMOTE     := https://github.com/ARM-software/arm-trusted-firmware.git
TFA_BRANCH     := slmos-pi5-irq-routing
TFA_BUILD_DIR  := $(TFA_DIR)/build/rpi5/release
TFA_BL31_BIN   := $(TFA_BUILD_DIR)/bl31.bin
# Pi 5 patches are 0001/0002/0003. Jetson's 0004-* applies against
# NVIDIA's downstream TF-A and lives in TFA_JETSON_DIR; don't slurp
# it into the Pi 5 build.
TFA_PATCHES    := $(wildcard tools/tfa-patches/000[1-3]-*.patch)
TFA_TOOLCHAIN  := /opt/arm-gnu-toolchain/bin

# Jetson Orin Nano (tegra234) — uses NVIDIA's downstream TF-A from
# the L4T BSP. The source tree is part of the Linux_for_Tegra/source/
# layout that NVIDIA's flash.sh extracts.
TFA_JETSON_DIR        := $(HOME)/slmos-ref/nvidia/Linux_for_Tegra/source/arm-trusted-firmware
TFA_JETSON_BRANCH     := slmos-jetson-irq-routing
TFA_JETSON_BUILD_DIR  := $(TFA_JETSON_DIR)/build/tegra/t234/release
TFA_JETSON_BL31_BIN   := $(TFA_JETSON_BUILD_DIR)/bl31.bin
TFA_JETSON_PATCHES    := $(wildcard tools/tfa-patches/0004-*.patch)
# NVIDIA's downstream TF-A 4.0 + binutils >= 2.39 emits a fatal
# "RWX LOAD segment" warning at link time (BL31 historically packs
# code+data into one PROGBITS segment). Suppress with the same flag
# upstream TF-A landed in c97cba18d. Local-only — no source change.
TFA_JETSON_LDFLAGS    := --no-warn-rwx-segments

.PHONY: tfa-pi5
tfa-pi5: $(ARMSTUB_BIN)-from-tfa
	@echo "Built $(ARMSTUB_BIN) from patched TF-A ($$(stat -c%s $(ARMSTUB_BIN)) bytes)"

.PHONY: $(ARMSTUB_BIN)-from-tfa
$(ARMSTUB_BIN)-from-tfa: $(TFA_BL31_BIN) | $(ARMSTUB_BUILD_DIR)
	@cp $(TFA_BL31_BIN) $(ARMSTUB_BIN)
	@echo "Copied $(TFA_BL31_BIN) -> $(ARMSTUB_BIN)"

# Build TF-A bl31.bin. Depends on the TF-A clone existing AND patches
# being applied. We use the branch existing as the "patches applied"
# marker; tfa-pi5-reset wipes and re-creates it.
$(TFA_BL31_BIN): tfa-prepare
	@echo "Building TF-A bl31 for rpi5..."
	@PATH=$(TFA_TOOLCHAIN):$$PATH $(MAKE) -C $(TFA_DIR) \
		PLAT=rpi5 CROSS_COMPILE=aarch64-none-elf- \
		DEBUG=0 LOG_LEVEL=40 -j4 bl31

.PHONY: tfa-prepare
tfa-prepare: $(TFA_DIR)/.git
	@cd $(TFA_DIR) && \
	if ! git rev-parse --verify $(TFA_BRANCH) >/dev/null 2>&1; then \
		echo "Creating $(TFA_BRANCH) and applying patches..."; \
		git checkout -b $(TFA_BRANCH) master && \
		git -c user.email=slmos-build@example.com \
		    -c user.name=slmos-build \
		    am $(addprefix $(CURDIR)/,$(TFA_PATCHES)); \
	else \
		git checkout $(TFA_BRANCH) >/dev/null; \
	fi

$(TFA_DIR)/.git:
	@echo "Cloning TF-A to $(TFA_DIR) ..."
	@git clone $(TFA_REMOTE) $(TFA_DIR)

# DESTRUCTIVE: deletes the slmos-pi5-irq-routing branch in $(TFA_DIR)
# and any commits on it. Use after editing tools/tfa-patches/*.patch
# to re-apply; do NOT use if you've made local edits to TF-A you
# haven't yet captured into a patch file.
.PHONY: tfa-pi5-reset
tfa-pi5-reset:
	@echo "WARNING: This will delete branch $(TFA_BRANCH) in $(TFA_DIR)."
	@echo "Any local commits on that branch beyond tools/tfa-patches/"
	@echo "will be LOST. (5 second pause — Ctrl-C to abort.)"
	@sleep 5
	@cd $(TFA_DIR) && git checkout master && git branch -D $(TFA_BRANCH) 2>/dev/null || true
	@$(MAKE) tfa-prepare

.PHONY: tfa-pi5-clean
tfa-pi5-clean:
	@if [ -d $(TFA_DIR) ]; then $(MAKE) -C $(TFA_DIR) clean; fi
	@rm -f $(ARMSTUB_BIN)

# ============================================================================
# Jetson Orin Nano TF-A (tegra234) — see tools/tfa-patches/README.md
# ============================================================================
#
# Conventions parallel the Pi 5 flow above. The TF-A source tree is
# part of NVIDIA's L4T BSP — extracted from public_sources.tbz2's
# atf_src.tbz2 into Linux_for_Tegra/source/. Not a git repo by
# default; tfa-jetson-prepare initializes one so `git am` can apply
# the patches.
#
# Output: $(TFA_JETSON_BL31_BIN). Deploy via UEFI capsule update
# (preferred — runs from booted Linux) or `flash.sh -k A_bl31` over
# USB Force Recovery.
.PHONY: tfa-jetson
tfa-jetson: $(TFA_JETSON_BL31_BIN)
	@echo "Built Jetson bl31.bin: $(TFA_JETSON_BL31_BIN) ($$(stat -c%s $(TFA_JETSON_BL31_BIN)) bytes)"

$(TFA_JETSON_BL31_BIN): tfa-jetson-prepare
	@echo "Building TF-A bl31 for tegra234..."
	@# Mirror NVIDIA's L4T `source/nvbuild.sh` build invocation: the
	@# `SPD=opteed` selector wires up BL31's Secure Payload Dispatcher
	@# so OP-TEE's SMC calls (boot-time init incl. QSPI0 driver setup)
	@# resolve to handlers. Building without it produces a BL31 that
	@# silently breaks OP-TEE → first OP-TEE-side QSPI0 access faults
	@# at 0x03270000 → RAS Uncorrectable in IOB/ACI → core powers off.
	@# `BRANCH_PROTECTION=3 ARM_ARCH_MINOR=3` enables PAC, matching the
	@# stock build so any future cross-compare against `nvbuild.sh`
	@# output is meaningful.
	@PATH=$(TFA_TOOLCHAIN):$$PATH $(MAKE) -C $(TFA_JETSON_DIR) \
		PLAT=tegra TARGET_SOC=t234 CROSS_COMPILE=aarch64-none-elf- \
		SPD=opteed BRANCH_PROTECTION=3 ARM_ARCH_MINOR=3 \
		DEBUG=0 LOG_LEVEL=20 LDFLAGS="$(TFA_JETSON_LDFLAGS)" \
		-j4 bl31

# `safe.directory=*` because the L4T tree may live under a symlinked
# path (e.g. ~/slmos-ref → Dropbox-mounted dir) where git refuses
# operations citing "dubious ownership" otherwise.
TFA_JETSON_GIT := git -c safe.directory=* -c user.email=slmos-build@example.com -c user.name=slmos-build

.PHONY: tfa-jetson-prepare
tfa-jetson-prepare: $(TFA_JETSON_DIR)/.git
	@cd $(TFA_JETSON_DIR) && \
	if ! $(TFA_JETSON_GIT) rev-parse --verify $(TFA_JETSON_BRANCH) >/dev/null 2>&1; then \
		echo "Creating $(TFA_JETSON_BRANCH) and applying patches..."; \
		BASE=$$($(TFA_JETSON_GIT) rev-parse HEAD) && \
		$(TFA_JETSON_GIT) checkout -b $(TFA_JETSON_BRANCH) $$BASE && \
		$(TFA_JETSON_GIT) am $(addprefix $(CURDIR)/,$(TFA_JETSON_PATCHES)); \
	else \
		$(TFA_JETSON_GIT) checkout $(TFA_JETSON_BRANCH) >/dev/null; \
	fi

# Initialize a fresh git repo from the L4T-extracted tree so
# tfa-jetson-prepare's `git am` has a base to apply onto. The repo
# stays in $(TFA_JETSON_DIR); no network required.
$(TFA_JETSON_DIR)/.git:
	@if [ ! -d $(TFA_JETSON_DIR) ]; then \
		echo "ERROR: $(TFA_JETSON_DIR) does not exist."; \
		echo "Extract NVIDIA L4T public_sources/atf_src.tbz2 into"; \
		echo "Linux_for_Tegra/source/ first."; \
		exit 1; \
	fi
	@echo "Initializing git repo in $(TFA_JETSON_DIR)..."
	@cd $(TFA_JETSON_DIR) && \
		$(TFA_JETSON_GIT) init -q && \
		$(TFA_JETSON_GIT) add -A && \
		$(TFA_JETSON_GIT) commit -q -m "L4T atf_src baseline"

# DESTRUCTIVE: deletes the slmos-jetson-irq-routing branch in
# $(TFA_JETSON_DIR). See tfa-pi5-reset for the same warning.
.PHONY: tfa-jetson-reset
tfa-jetson-reset:
	@echo "WARNING: This will delete branch $(TFA_JETSON_BRANCH) in $(TFA_JETSON_DIR)."
	@echo "Any local commits on that branch beyond tools/tfa-patches/"
	@echo "will be LOST. (5 second pause — Ctrl-C to abort.)"
	@sleep 5
	@cd $(TFA_JETSON_DIR) && $(TFA_JETSON_GIT) checkout master 2>/dev/null || $(TFA_JETSON_GIT) checkout -b master
	@cd $(TFA_JETSON_DIR) && $(TFA_JETSON_GIT) branch -D $(TFA_JETSON_BRANCH) 2>/dev/null || true
	@$(MAKE) tfa-jetson-prepare

.PHONY: tfa-jetson-clean
tfa-jetson-clean:
	@if [ -d $(TFA_JETSON_DIR) ]; then $(MAKE) -C $(TFA_JETSON_DIR) clean; fi

$(KERNEL_BUILD_DIR)/Makefile:
	@echo "Configuring kernel build..."
	$(CMAKE) -G "Unix Makefiles" -B $(KERNEL_BUILD_DIR) \
		$(KERNEL_CMAKE_ARGS) \
		$(MAKE_PROGRAM_ARG)

# kernel-kexec: X86_64-only parallel build of slmos.elf linked at
# 0x20000000 (for Linux→SLM-OS kexec). Uses a separate build directory
# so it never clashes with the default 1 MB bare-metal build.
KERNEL_KEXEC_BUILD_DIR := $(BUILD_DIR)/kernel-kexec
KERNEL_KEXEC_ELF := $(KERNEL_KEXEC_BUILD_DIR)/slmos.elf

.PHONY: kernel-kexec
kernel-kexec:
ifneq ($(PLATFORM),X86_64)
	@echo "kernel-kexec requires PLATFORM=X86_64 (got $(PLATFORM))"; exit 1
endif
	@mkdir -p $(BUILD_DIR)
	@flock --verbose $(KERNEL_KEXEC_BUILD_LOCK) \
	    $(MAKE) --no-print-directory _kernel-kexec-build

.PHONY: _kernel-kexec-build
_kernel-kexec-build: runtime kernel-kexec-config-check
	@test -f $(KERNEL_KEXEC_BUILD_DIR)/Makefile || $(MAKE) --no-print-directory $(KERNEL_KEXEC_BUILD_DIR)/Makefile
	@echo "Building kernel (kexec variant, link address 0x20000000)..."
	$(CMAKE) --build $(KERNEL_KEXEC_BUILD_DIR)
	@echo "kexec ELF: $(KERNEL_KEXEC_ELF)"

.PHONY: kernel-kexec-config-check
kernel-kexec-config-check:
	$(call kernel_config_check,Kernel kexec,$(KERNEL_KEXEC_BUILD_DIR),$(KERNEL_KEXEC_BUILD_SIGNATURE))

$(KERNEL_KEXEC_BUILD_DIR)/Makefile:
	@echo "Configuring kexec kernel build..."
	$(CMAKE) -G "Unix Makefiles" -B $(KERNEL_KEXEC_BUILD_DIR) \
		$(KERNEL_KEXEC_CMAKE_ARGS) \
		$(MAKE_PROGRAM_ARG)

.PHONY: kernel-kexec-clean
kernel-kexec-clean:
	@echo "Cleaning kexec kernel build..."
	rm -rf $(KERNEL_KEXEC_BUILD_DIR)

.PHONY: kernel-clean
kernel-clean:
	@echo "Cleaning kernel build..."
	rm -rf $(KERNEL_BUILD_DIR)

.PHONY: kernel-rebuild
kernel-rebuild: kernel-clean kernel

# Build the x86-64 UEFI disk image (requires PLATFORM=X86_64).
# Produces $(KERNEL_BUILD_DIR)/slmos-x86.img for labctl sdwire flash.
.PHONY: x86-disk
x86-disk: kernel
ifneq ($(PLATFORM),X86_64)
	@echo "x86-disk requires PLATFORM=X86_64 (got $(PLATFORM))"; exit 1
endif
	@echo "Building x86-64 UEFI disk image..."
	$(CMAKE) --build $(KERNEL_BUILD_DIR) --target slmos-x86-disk
	@echo ""
	@echo "Disk image: $(KERNEL_BUILD_DIR)/slmos-x86.img"
	@echo "Flash with: labctl sdwire flash test-pc $(KERNEL_BUILD_DIR)/slmos-x86.img"

# Run structural checks on the built disk image. Used by CI and by the
# post-build checklist before flashing to test-pc. Validates GPT, FAT32
# BPB, and file presence — the regressions #82 caught.
.PHONY: x86-disk-verify
x86-disk-verify: x86-disk
	@scripts/tests/verify-x86-disk.sh $(KERNEL_BUILD_DIR)/slmos-x86.img

# Verify the kexec-build scaffolding is structurally intact. Checks the
# kexec ELF is linked at 0x20000000, both MB1 and MB2 headers are
# present, the MB2 ENTRY_ADDRESS tag points at _start, and the
# trampoline32.S UART diag ("KEX\r\n") is in the compiled entry. Also
# validates the bzImage wrapper (setup_header fields kexec-tools'
# bzImage64 probe reads) and shellchecks the Linux-side helper
# scripts.
.PHONY: kexec-verify
kexec-verify:
ifneq ($(PLATFORM),X86_64)
	@echo "kexec-verify requires PLATFORM=X86_64 (got $(PLATFORM))"; exit 1
endif
	@scripts/tests/verify-kexec-build.sh

# test-build-stamp: build twice with sleep 1 between, assert
# SLMOS_BUILD_STAMP advances. Exercises the gen_build_info.cmake
# always-runs custom target end-to-end. Issue #360.
#
# Pass BUILD_DIR through so `make BUILD_DIR=out test-build-stamp` finds
# the generated header in the right place. Invoke via `bash` so a missing
# +x bit on the script (rare, but happens with some VCS export workflows)
# does not break the target.
.PHONY: test-build-stamp
test-build-stamp:
	@BUILD_DIR=$(BUILD_DIR) bash scripts/tests/test-build-stamp-advances.sh

# test-build-defaults: configure-only matrix that locks in the Jetson
# default-build-flags policy (NET_TELNETD_AUTOSTART=ON for Pi 5 +
# Jetson, GA10B_FIRMWARE_DIR auto-detection at the canonical
# fetch-script destination, and the explicit-empty override path).
# Intentionally not part of `make test` — these are build-host
# concerns, not kernel-runtime regressions. Run after touching
# CMakeLists.txt's NET_TELNETD_AUTOSTART or GA10B_FIRMWARE_DIR
# logic.
.PHONY: test-build-defaults
test-build-defaults:
	@bash scripts/tests/test-jetson-build-defaults.sh

# kernel-bzimage: X86_64-only parallel build of a Linux-bzImage wrapper
# around the kernel. Used as the third kexec loader path alongside
# Multiboot2 (unblocked from "Invalid memory segment" but silent after
# --exec, see x86-64-gpu-inference-status §4.2.k). bzImage is
# kexec-tools' most thoroughly-tested x86 loader; this target is the
# next experiment for reaching SLM-OS's _start post-handoff.
KERNEL_BZIMAGE_BUILD_DIR := $(BUILD_DIR)/kernel-bzimage
KERNEL_BZIMAGE_ELF       := $(KERNEL_BZIMAGE_BUILD_DIR)/slmos.elf
KERNEL_BZIMAGE           := $(KERNEL_BZIMAGE_BUILD_DIR)/slmos.bzimage

.PHONY: kernel-bzimage
kernel-bzimage:
ifneq ($(PLATFORM),X86_64)
	@echo "kernel-bzimage requires PLATFORM=X86_64 (got $(PLATFORM))"; exit 1
endif
	@mkdir -p $(BUILD_DIR)
	@flock --verbose $(KERNEL_BZIMAGE_BUILD_LOCK) \
	    $(MAKE) --no-print-directory _kernel-bzimage-build

.PHONY: kernel-bzimage-config-check
kernel-bzimage-config-check:
	$(call kernel_config_check,Kernel bzImage,$(KERNEL_BZIMAGE_BUILD_DIR),$(KERNEL_BZIMAGE_BUILD_SIGNATURE))

.PHONY: _kernel-bzimage-build
_kernel-bzimage-build: runtime kernel-bzimage-config-check
	@test -f $(KERNEL_BZIMAGE_BUILD_DIR)/Makefile || $(MAKE) --no-print-directory $(KERNEL_BZIMAGE_BUILD_DIR)/Makefile
	@echo "Building kernel (bzImage variant)..."
	$(CMAKE) --build $(KERNEL_BZIMAGE_BUILD_DIR)
	@echo "Wrapping ELF as Linux bzImage..."
	python3 scripts/make-bzimage.py \
		$(KERNEL_BZIMAGE_ELF) $(KERNEL_BZIMAGE)
	@echo "bzImage: $(KERNEL_BZIMAGE)"

$(KERNEL_BZIMAGE_BUILD_DIR)/Makefile:
	@echo "Configuring bzImage kernel build..."
	$(CMAKE) -G "Unix Makefiles" -B $(KERNEL_BZIMAGE_BUILD_DIR) \
		$(KERNEL_BZIMAGE_CMAKE_ARGS) \
		$(MAKE_PROGRAM_ARG)

.PHONY: kernel-bzimage-clean
kernel-bzimage-clean:
	@echo "Cleaning bzImage kernel build..."
	rm -rf $(KERNEL_BZIMAGE_BUILD_DIR)

# Deploy + kexec SLM-OS onto a running Linux on test-pc. Alternative
# to the UEFI+SDWire bare-metal path (x86-disk → labctl sdwire flash
# → power_cycle), used when SEC2 needs to inherit its nouveau-unlocked
# state (issue #185 / the 2026-04-17 investigation).
#
# Flags (override at make invocation):
#   KEXEC_MODE=mb2|bzimage  — loader flavour (default mb2 = multiboot2).
#                             bzimage uses make-bzimage.py to wrap the
#                             kexec-linked ELF into a Linux bzImage so
#                             kexec-tools' --type=bzImage loader accepts
#                             it.
#   KEXEC_HOST=user@ip      — override default test-pc SSH target.
#   KEXEC_NO_EXEC=1         — scp the artefact but don't fire kexec.
#
# kexec-deploy depends on the kernel target matching KEXEC_MODE so the
# right artefact is always built before the deploy script runs. The
# per-mode variables are populated lazily via MAKECMDGOALS — bogus
# KEXEC_MODE in the environment shouldn't break unrelated targets
# like `make kernel`.
KEXEC_MODE ?= mb2

ifneq (,$(filter kexec-deploy,$(MAKECMDGOALS)))
  ifeq ($(KEXEC_MODE),bzimage)
    KEXEC_DEPLOY_DEP := kernel-bzimage
    KEXEC_DEPLOY_ARGS := --mode bzimage --bzimage $(KERNEL_BZIMAGE)
    KEXEC_DEPLOY_BUILD_DIR := $(KERNEL_BZIMAGE_BUILD_DIR)
  else ifeq ($(KEXEC_MODE),mb2)
    KEXEC_DEPLOY_DEP := kernel-kexec
    KEXEC_DEPLOY_ARGS := --mode mb2 --elf $(KERNEL_KEXEC_ELF)
    KEXEC_DEPLOY_BUILD_DIR := $(KERNEL_KEXEC_BUILD_DIR)
  else
    $(error KEXEC_MODE must be 'mb2' or 'bzimage' (got '$(KEXEC_MODE)'))
  endif
endif

.PHONY: kexec-deploy
kexec-deploy: $(KEXEC_DEPLOY_DEP)
ifneq ($(PLATFORM),X86_64)
	@echo "kexec-deploy requires PLATFORM=X86_64 (got $(PLATFORM))"; exit 1
endif
	@KERNEL_BUILD_DIR=$(KEXEC_DEPLOY_BUILD_DIR) \
	 scripts/x86-kexec-deploy.sh \
	    $(KEXEC_DEPLOY_ARGS) \
	    $(if $(KEXEC_HOST),--host $(KEXEC_HOST),) \
	    $(if $(KEXEC_NO_EXEC),--no-exec,)

# P1-2 real-hardware validation: flash slmos-x86.img to test-pc via
# labctl, run boot_test --count 10, run the 5× sleep-while-echo
# multi-task preemption check, and verify bench smp dispatch. Gated on
# SLMOS_LABCTL=1 so CI without lab access doesn't attempt it.
.PHONY: x86-hw-validate
x86-hw-validate: x86-disk-verify
ifneq ($(PLATFORM),X86_64)
	@echo "x86-hw-validate requires PLATFORM=X86_64 (got $(PLATFORM))"; exit 1
endif
ifneq ($(SLMOS_LABCTL),1)
	@echo "x86-hw-validate requires SLMOS_LABCTL=1 (lab hardware access)."; exit 1
endif
	@scripts/tests/x86-multitask-boot-test.sh

# ============================================================================
# gsp-harness — Linux userspace tool for GSP-RM development (Phase E).
# ============================================================================
# Builds a native Linux ELF that links the shared GSP-RM core
# (kernel/gpu/nvidia/gsp.c) with a Linux-userspace implementation of
# the gsp_platform_ops vtable. Requires the test-pc one-time setup in
# docs/testing/test-pc-linux-vfio-setup.md.

GSP_HARNESS_OUT := build/host-tools/gsp-harness
GSP_HARNESS_SRCS := \
    host-tools/gsp-harness/main.c \
    host-tools/gsp-harness/linux_platform.c \
    host-tools/gsp-harness/vfio.c \
    kernel/gpu/nvidia/gsp.c \
    kernel/gpu/nvidia/nvidia_vbios.c \
    kernel/gpu/nvidia/falcon.c \
    kernel/gpu/nvidia/nvfw.c \
    kernel/gpu/nvidia/bringup.c \
    kernel/gpu/nvidia/rpc.c

# Native CFLAGS — these differ substantially from the bare-metal
# kernel build. The shared GSP core uses `uart_puts`, `uart_printf`
# for diagnostics; we stub them with printf equivalents.
GSP_HARNESS_CFLAGS := \
    -std=c11 -Wall -Wextra -O2 -g \
    -Ihost-tools/gsp-harness \
    -Ikernel/gpu/nvidia \
    -D_GNU_SOURCE \
    -DSLM_HOST_HARNESS=1

.PHONY: gsp-harness
gsp-harness:
	@mkdir -p $(dir $(GSP_HARNESS_OUT))
	@echo "Building Linux GSP harness..."
	$(CC) $(GSP_HARNESS_CFLAGS) -o $(GSP_HARNESS_OUT) $(GSP_HARNESS_SRCS)
	@echo "Built $(GSP_HARNESS_OUT)"
	@echo "Run: sudo $(GSP_HARNESS_OUT) --probe"

.PHONY: gsp-harness-clean
gsp-harness-clean:
	rm -f $(GSP_HARNESS_OUT)

# ============================================================================
# hailo-ushim — Linux userspace shim for Hailo Phase 8 debugging
# ============================================================================
# Builds a native Linux ELF that drives hailo_pci's ioctl surface
# directly from userspace. Used to replay SLM-OS's exact boundary-
# submit byte sequence against real Hailo-8L hardware on Pi 5 from a
# debuggable Linux context, separating "bug is in our bytes" from
# "bug is in SLM-OS's bare-metal kernel execution". See
# host-tools/hailo-ushim/README.md for the motivation.

HAILO_USHIM_OUT := build/host-tools/hailo-ushim
HAILO_USHIM_SRCS := \
    host-tools/hailo-ushim/main.c \
    host-tools/hailo-ushim/hailo_dev.c

HAILO_USHIM_CFLAGS := \
    -std=c11 -Wall -Wextra -O2 -g \
    -Ihost-tools/hailo-ushim \
    -D_GNU_SOURCE

.PHONY: hailo-ushim
hailo-ushim:
	@mkdir -p $(dir $(HAILO_USHIM_OUT))
	@echo "Building hailo-ushim (Linux userspace)..."
	$(CC) $(HAILO_USHIM_CFLAGS) -o $(HAILO_USHIM_OUT) $(HAILO_USHIM_SRCS) -lcrypto
	@echo "Built $(HAILO_USHIM_OUT)"
	@echo "Run: sudo $(HAILO_USHIM_OUT) --identify"

.PHONY: hailo-ushim-clean
hailo-ushim-clean:
	rm -f $(HAILO_USHIM_OUT)

# Hailo toolchain artifacts (Phase 6.1). The three scripts under
# scripts/hailo/ produce .onnx, .npy, .har, and .hef files plus
# DFC-generated logs into $(HAILO_BUILD_DIR). No source files live
# there, so it's safe to wipe. See scripts/hailo/*.py for producers.
# The Python scripts carry the same default (REPO_ROOT/build/hailo) —
# keep the two in sync if either changes.
HAILO_BUILD_DIR := build/hailo

.PHONY: hailo-clean
hailo-clean:
	@echo "Cleaning Hailo toolchain artifacts..."
	rm -rf $(HAILO_BUILD_DIR)

# Jetson UEFI-direct boot layout regression test. Structural checks
# on the built Jetson kernel ELF that can't be expressed as linker
# ASSERTs — e.g. "efi_stub_entry contains an `msr vbar_el2`
# instruction that loads `jetson_early_vbar_el2`". Catches
# regressions that would only manifest as a silent hang on Jetson
# hardware. No hardware needed — runs on the host.
.PHONY: test-jetson-uefi-layout
test-jetson-uefi-layout:
	@bash scripts/test-jetson-uefi-layout.sh

# HMMA grouped-query attention (#1167, scripts/cuda/slm/slm_gqa_hmma.cu): the
# kernel source runs lane by lane on the host against the exact reference,
# deliberate mutants must fail, and with nvcc the cubin must be launchable by
# SLM-OS. No GPU needed. GQA_EMU_ARGS=--quick limits it to KV lengths up to
# 600: use it while iterating. Before head dim 64 (#1488) the full run was
# about fifteen minutes and --quick about one. Head dim 64 makes the full run
# about 1.8 times the work; on 8 CPUs at load 6 to 28 it took 98 minutes and
# --quick 19. Run both under nice on a shared host: they slow the timed QEMU
# tests of `make test`.
.PHONY: test-gqa-emu
test-gqa-emu:
	@bash scripts/cuda/harness/gqa-emu-test.sh $(GQA_EMU_ARGS)

# The 16-row prefill matmuls (#1166, scripts/cuda/slm/slm_mm_bs16.cu), the same
# way: lane by lane against the exact reference, 28 mutants that must fail, and
# the cubin's launch rules with nvcc. Several minutes on an idle host;
# MM_BS16_EMU_ARGS=--full adds the models' full shapes.
.PHONY: test-mm-bs16-emu
test-mm-bs16-emu:
	@bash scripts/cuda/harness/mm-bs16-emu-test.sh $(MM_BS16_EMU_ARGS)

# The matmuls of prompt steps of 2 rows and up, or 9 and up for N > 2048 (#1744,
# scripts/cuda/slm/slm_mm_pf.cu), the same way: 28 mutants that must fail, and
# the cubin's launch rules with nvcc. About ten minutes at JOBS=2 on a loaded
# host; MM_PF_EMU_ARGS=--mutants runs only the mutants and the cubin check.
.PHONY: test-mm-pf-emu
test-mm-pf-emu:
	@bash scripts/cuda/harness/mm-pf-emu-test.sh $(MM_PF_EMU_ARGS)

# The one-row Q6_K matmul for large N (#1488, scripts/cuda/slm/slm_mm_b1s.cu),
# checked the same way: lane by lane on the host against the exact reference,
# five deliberate mutants must fail, and with nvcc the cubin must be launchable
# by SLM-OS. No GPU needed; about a minute.
.PHONY: test-mm-b1s-emu
test-mm-b1s-emu:
	@bash scripts/cuda/harness/mm-b1s-emu-test.sh

# The real-model golden (#1165). The 1.1 GB Qwen2.5-1.5B GGUF is too big for
# CI, so the check runs on hardware: this builds a Jetson image with the
# fixture for `slm golden` embedded (scripts/fixtures/slm/
# qwen25_real_golden.rec). Deploy it UEFI-direct, `slm load` the model from
# /boot/models, then `slm golden <handle> [batch]`: see "Real-model golden"
# in docs/deploy/jetson-uefi-direct.md.
.PHONY: jetson-real-golden
jetson-real-golden:
	$(MAKE) kernel-clean
	$(MAKE) kernel PLATFORM=JETSON_ORIN_NANO EXTRA_KERNEL_CMAKE_ARGS="-DSLM_REAL_GOLDEN=ON $(EXTRA_KERNEL_CMAKE_ARGS)"

# The same check on the host: the real model on the software GPU, which runs
# the exact CPU reference, so it shows the fixture and the harness agree and
# that the `drop-bias` mutation fails. Needs the GGUF (sha256 in PROVENANCE.md).
SLM_GOLDEN_MODEL ?= $(HOME)/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
.PHONY: slm-real-golden-host
slm-real-golden-host:
	cd runtime && SLM_GOLDEN_MODEL="$(SLM_GOLDEN_MODEL)" cargo test --release \
		--target x86_64-unknown-linux-gnu --features slm golden_real_model_host \
		-- --ignored --nocapture --test-threads=1

# UEFI-direct boot under QEMU's AArch64 UEFI firmware (#26). Boots the
# QEMU_VIRT PE image (build/kernel/slmos.bin) from a FAT ESP three times:
#   1. as built — firmware honours ImageBase (= link address);
#   2. with ImageBase rewritten to a non-RAM address, so the firmware
#      loads it elsewhere and the EFI stub must relocate it — the
#      situation on Jetson, whose firmware never grants 0x80000000;
#      the stub copies with the caches on (#25, flag 2);
#   3. as 2 with the test-only veto set (PRERELOC_VETO=1), so boot.S
#      does the copy and BSS clear caches off (the fallback, flag 1).
# All three must reach the shell prompt; each boot's console log is
# checked before the next overwrites it. Boot entropy (#1308): boot 1 has
# no RNG device, so the firmware has no EFI_RNG_PROTOCOL and the stub must
# say so and leave the RNG jitter-plus-DTB as before (efi_rng=absent);
# boots 2 and 3 add virtio-rng-pci (QEMU_RNG=on), so the stub's 32-byte
# seed must reach rng_init through both relocation paths (efi_rng=32B).
# Then model delivery (ADR 0002): scripts/test-qemu-uefi-models.sh boots
# with a small GGUF on the virtual disk, and with each failure the real
# firmware can be made to produce.
# Needs the qemu-efi-aarch64 package (AAVMF firmware) and mtools. Build
# the kernel first (`make kernel`).
.PHONY: test-qemu-uefi
test-qemu-uefi:
	@test -f $(KERNEL_BIN) || { echo "build the QEMU_VIRT kernel first: make kernel"; exit 2; }
	@bash scripts/qemu-uefi-boot.sh $(KERNEL_BIN) $(TEST_TIMEOUT)
	@for pat in "prerelocated flag: 1" "prerelocated: not applicable" \
		"Boot source: UEFI-direct" \
		"rng: no EFI_RNG_PROTOCOL, jitter-only entropy" "efi_rng=absent"; do \
		grep -a -q "$$pat" build/qemu-uefi/console.log \
		|| { echo "test-qemu-uefi: in-place boot missing '$$pat'"; exit 1; }; \
	done
	@QEMU_RNG=on FORCE_IMAGE_BASE=0x1000 bash scripts/qemu-uefi-boot.sh $(KERNEL_BIN) $(TEST_TIMEOUT)
	@for pat in "reloc: copy to link address" "reloc: stub copy, caches on" \
		"prerelocated flag: 2" "prerelocated: stub copy, caches on" \
		"Boot source: UEFI-direct" \
		"rng: EFI_RNG_PROTOCOL seed, 32 bytes" "efi_rng=32B"; do \
		grep -a -q "$$pat" build/qemu-uefi/console.log \
		|| { echo "test-qemu-uefi: relocated boot missing '$$pat'"; exit 1; }; \
	done
	@QEMU_RNG=on PRERELOC_VETO=1 FORCE_IMAGE_BASE=0x1000 bash scripts/qemu-uefi-boot.sh $(KERNEL_BIN) $(TEST_TIMEOUT)
	@for pat in "reloc: boot.S copy, caches off" "reloc: copy to link address" \
		"prerelocated flag: 1" "prerelocated: boot.S fallback (test veto)" \
		"Boot source: UEFI-direct" \
		"rng: EFI_RNG_PROTOCOL seed, 32 bytes" "efi_rng=32B"; do \
		grep -a -q "$$pat" build/qemu-uefi/console.log \
		|| { echo "test-qemu-uefi: vetoed relocated boot missing '$$pat'"; exit 1; }; \
	done
	@bash scripts/test-qemu-uefi-models.sh $(KERNEL_BIN) $(TEST_TIMEOUT)
	@$(MAKE) --no-print-directory test-qemu-uefi-ssh
	@echo "test-qemu-uefi: PASS (in-place, relocated and fallback-relocated UEFI boots, EFI_RNG_PROTOCOL absent and present, model delivery, SSH host key and user file delivery)"

# sshd's host key and user file from the boot partition (#1400, docs/ssh.md
# "The host key and users on a Jetson"): builds a NET_SSHD=ON
# NET_SSHD_AUTOSTART=ON QEMU_VIRT kernel (the build directory of
# test-sshd-jitter-only, the same options) and boots its PE image under
# QEMU's UEFI firmware with \slmos\ssh good (stub relocation, boot.S fallback
# relocation and in place), absent (once with valid files on a second
# volume), damaged, truncated, oversized, with a bad user file and with the
# install marker (scripts/test-qemu-uefi-ssh.sh, 9 boots); an OpenSSH client
# on the host checks the fingerprint and logs in. The script first checks its
# own login checks, and works in a new "run it's.XXXXXX" directory (a space
# and an apostrophe in the name on purpose, #1400 review C7) under
# $(BUILD_DIR)/qemu-uefi-ssh, kept when a case fails. Part of
# `make test-qemu-uefi`; needs sshpass besides what that target needs. Not in
# CI, like test-qemu-uefi (no AAVMF there).
.PHONY: test-qemu-uefi-ssh
test-qemu-uefi-ssh:
	@test "$(PLATFORM)" = QEMU_VIRT || { echo "test-qemu-uefi-ssh: QEMU_VIRT only"; exit 2; }
	@$(MAKE) --no-print-directory kernel KERNEL_BUILD_DIR=$(SSHD_JITTER_BUILD_DIR) \
	    NET_SSHD=ON NET_SSHD_AUTOSTART=ON
	@bash scripts/test-qemu-uefi-ssh.sh $(SSHD_JITTER_BUILD_DIR)/slmos.bin \
	    $(TEST_TIMEOUT) $(BUILD_DIR)/qemu-uefi-ssh

# Jitter-only refusal end to end (#1648, docs/security.md "Jitter-only
# boots"): builds a NET_SSHD=ON NET_SSHD_AUTOSTART=ON QEMU_VIRT kernel in its
# own build directory and boots it twice (scripts/test-sshd-jitter-only.sh):
# with -machine virt,dtb-randomness=off (no seed source: sshd autostart,
# `sshd start` and host-key generation must be refused, with the [RNG] line),
# and with QEMU's DTB seeds (sshd must start). The seeded boot needs the
# kernel to find QEMU's DTB on a direct boot. QEMU ARM64 only; CI runs it in
# the qemu-test-NET_SSHD=ON job.
SSHD_JITTER_BUILD_DIR := $(BUILD_DIR)/kernel-sshd-jitter-only
.PHONY: test-sshd-jitter-only
test-sshd-jitter-only:
	@test "$(PLATFORM)" = QEMU_VIRT || { echo "test-sshd-jitter-only: QEMU_VIRT only"; exit 2; }
	@$(MAKE) --no-print-directory kernel KERNEL_BUILD_DIR=$(SSHD_JITTER_BUILD_DIR) \
	    NET_SSHD=ON NET_SSHD_AUTOSTART=ON
	@bash scripts/test-sshd-jitter-only.sh $(SSHD_JITTER_BUILD_DIR)/slmos.elf \
	    $(TEST_TIMEOUT) $(BUILD_DIR)/sshd-jitter-only

# Host C unit tests: each source is compiled to its own object under
# <dir>/obj/<binary>/ with -MMD -MP, so a rerun recompiles only what changed
# (the source or any header it includes, read from the .d files), and links
# only when an object did. The compiler command, its flags and its
# `--version` line are kept in <dir>/obj/<binary>/cflags, rewritten only when
# they change, and every object depends on it: a flag change or a compiler
# upgrade rebuilds the test too.
#   $(call host_c_test,<binary>,<dir>,<compiler + flags>,<sources>)
# defines <dir>/<binary>; the phony test-* target depends on it and runs it.
.PHONY: FORCE
FORCE:
define host_c_test
HOST_C_OBJS_$(1) := $$(patsubst %.c,$(2)/obj/$(1)/%.o,$(4))
$(2)/obj/$(1)/cflags: FORCE
	@mkdir -p $$(@D)
	@{ echo '$(3)'; $(firstword $(3)) --version 2>&1 | head -n 1; } > $$@.new; \
	    cmp -s $$@.new $$@ && rm -f $$@.new || mv -f $$@.new $$@
$$(HOST_C_OBJS_$(1)): $(2)/obj/$(1)/%.o: %.c $(2)/obj/$(1)/cflags
	@mkdir -p $$(@D)
	$(3) -MMD -MP -c -o $$@ $$<
$(2)/$(1): $$(HOST_C_OBJS_$(1))
	$(3) -o $$@ $$(HOST_C_OBJS_$(1))
-include $$(HOST_C_OBJS_$(1):.o=.d)
endef

# The cheap host unit tests below build into $(BUILD_DIR)/host-tools, not a
# fixed build/host-tools, so two `make test` runs with different BUILD_DIRs
# don't overwrite each other's binaries (#1470; test-ga10b-bringup and
# runtime-test do the same).
HOST_TEST_DIR := $(abspath $(BUILD_DIR)/host-tools)

# UEFI stub boot entropy hand-off (#1308) on the host: the kernel's
# kernel/tests/test_boot_entropy.c, efi_rng.c and boot_entropy.c built
# with the host compiler against a fake EFI boot-services table
# (EFI_RNG_PROTOCOL present, absent, failing, overrunning). Part of
# `make test`; the same cases also run in the QEMU test kernel.
BOOT_ENTROPY_HOST_OUT := build/host-tools/boot-entropy
$(eval $(call host_c_test,test_boot_entropy,$(abspath $(BOOT_ENTROPY_HOST_OUT)),\
    gcc -std=c2x -Wall -Wextra -Werror -O1 -DBOOT_ENTROPY_HOST_TEST \
    -Ikernel/tests -Ikernel/include -Ikernel/arch/arm64,\
    host-tools/boot-entropy/host_main.c kernel/tests/test_boot_entropy.c \
    kernel/arch/arm64/efi_rng.c kernel/src/boot_entropy.c))
.PHONY: test-boot-entropy-host
test-boot-entropy-host: $(abspath $(BOOT_ENTROPY_HOST_OUT))/test_boot_entropy
	@out="$$($(BOOT_ENTROPY_HOST_OUT)/test_boot_entropy 2>&1)" \
	    || { echo "$$out"; echo "test-boot-entropy-host: FAIL"; exit 1; }; \
	    echo "test-boot-entropy-host: PASS ($$(echo "$$out" | grep -c '^\[PASS\]') tests)"

test: test-boot-entropy-host

# slm-modelctl.py --tryboot login: password from SLMOS_MODELCTL_PASSWORD or
# a getpass prompt (never from the source), key login needs none, clear
# error when it is missing. Host only: a fake `labctl` plays the board.
.PHONY: test-slm-modelctl-host
test-slm-modelctl-host:
	@out="$$(timeout 120 python3 scripts/tools/test_slm_modelctl_tryboot.py </dev/null 2>&1)" \
	    || { echo "$$out"; echo "test-slm-modelctl-host: FAIL"; exit 1; }; \
	    echo "test-slm-modelctl-host: PASS ($$(echo "$$out" | grep -c '^\[PASS\]') tests)"

test: test-slm-modelctl-host

# VBIOS parser unit tests — runs on the host, no GPU required.
# Synthetic VBIOS image built in the test, no proprietary binaries.
$(eval $(call host_c_test,test_nvidia_vbios,$(HOST_TEST_DIR),\
    $(CC) -std=c11 -Wall -Wextra -O2 -g,\
    host-tools/gsp-harness/test_nvidia_vbios.c kernel/gpu/nvidia/nvidia_vbios.c))
.PHONY: test-vbios
test-vbios: $(HOST_TEST_DIR)/test_nvidia_vbios
	@echo "Running VBIOS parser tests..."
	@$(HOST_TEST_DIR)/test_nvidia_vbios

# GSP firmware extraction script failure-mode tests.
# Runs on the host; no hardware required. If /lib/firmware/nvidia/ga107
# is installed locally, also exercises the happy path.
.PHONY: test-gsp-extract
test-gsp-extract:
	@echo "Running extract-gsp-firmware.sh functional tests..."
	@bash scripts/tools/test-extract-gsp-firmware.sh

# NVIDIA firmware wrapper parser tests — hand-built synthetic blobs
# exercise both bin_magic variants and every rejection path.
$(eval $(call host_c_test,test_nvfw,$(HOST_TEST_DIR),\
    $(CC) -std=c11 -Wall -Wextra -O2 -g,\
    host-tools/gsp-harness/test_nvfw.c kernel/gpu/nvidia/nvfw.c))
.PHONY: test-nvfw
test-nvfw: $(HOST_TEST_DIR)/test_nvfw
	@echo "Running nvfw parser tests..."
	@$(HOST_TEST_DIR)/test_nvfw

# GSP-RM bringup logic unit tests — pure functions only (sig-index
# algorithm, DMEMMAPPER patcher). Hardware integration is exercised
# via `gsp-harness --fwsec-frts` against a real GPU.
$(eval $(call host_c_test,test_bringup,$(HOST_TEST_DIR),\
    $(CC) -std=c11 -Wall -Wextra -O2 -g -Ihost-tools/gsp-harness -Ikernel/gpu/nvidia \
    -DSLM_HOST_HARNESS=1,\
    host-tools/gsp-harness/test_bringup.c kernel/gpu/nvidia/bringup.c \
    kernel/gpu/nvidia/falcon.c kernel/gpu/nvidia/nvfw.c \
    kernel/gpu/nvidia/nvidia_vbios.c kernel/gpu/nvidia/gsp.c))
.PHONY: test-bringup
test-bringup: $(HOST_TEST_DIR)/test_bringup
	@echo "Running bringup logic tests..."
	@$(HOST_TEST_DIR)/test_bringup

# Falcon v4 driver unit tests — uses a mock BAR0 vtable, no GPU
# required. Exercises probe, reset/scrub, halt polling, DMA protocol,
# alignment checks, 40-bit IOVA splitting.
$(eval $(call host_c_test,test_falcon,$(HOST_TEST_DIR),\
    $(CC) -std=c11 -Wall -Wextra -O2 -g -Ihost-tools/gsp-harness -Ikernel/gpu/nvidia \
    -DSLM_HOST_HARNESS=1,\
    host-tools/gsp-harness/test_falcon.c kernel/gpu/nvidia/falcon.c kernel/gpu/nvidia/gsp.c))
.PHONY: test-falcon
test-falcon: $(HOST_TEST_DIR)/test_falcon
	@echo "Running Falcon driver tests..."
	@$(HOST_TEST_DIR)/test_falcon

# GA10B (Jetson integrated Ampere) nvgpu-native bringup tests — mock
# vtable + synthetic firmware blobs emitted via inline asm so the
# `_start`/`_end` symbol arithmetic ga10b_bringup.c relies on works.
# Covers: firmware accessor, prepare guards, state-machine ordering,
# ACR sequence plumbing (assert/deassert reset, PIO byte-exact
# transport, BCR_CTRL=0x11, STARTCPU, halt polling, BR_RETCODE).
#
# Note -DENABLE_GA10B_FIRMWARE=1: switches the firmware accessor's
# compile-time guard to the "embedded" branch so it references the
# inline-asm symbols the test TU provides.
#
# The SLM kernel table is generated as the kernel build does it, so the test
# of the launch descriptors covers every kernel in the manifest.
GA10B_HOST_TEST_DIR := $(abspath $(BUILD_DIR)/host-tools)
GA10B_HOST_GEN := $(GA10B_HOST_TEST_DIR)/generated/slm_kernels_gen.h
$(GA10B_HOST_GEN): scripts/cuda/gen-slm-kernel-table.py scripts/cuda/slm/MANIFEST.json
	@mkdir -p $(@D)
	@python3 scripts/cuda/gen-slm-kernel-table.py scripts/cuda/slm/MANIFEST.json $@
$(GA10B_HOST_TEST_DIR)/obj/test_ga10b_bringup/host-tools/gsp-harness/test_ga10b_bringup.o: $(GA10B_HOST_GEN)
$(eval $(call host_c_test,test_ga10b_bringup,$(GA10B_HOST_TEST_DIR),\
    $(CC) -std=c11 -Wall -Wextra -O2 -g -Ihost-tools/gsp-harness -Ikernel/gpu/nvidia \
    -I$(dir $(GA10B_HOST_GEN)) \
    -D_GNU_SOURCE -DSLM_HOST_HARNESS=1 -DENABLE_GA10B_FIRMWARE=1,\
    host-tools/gsp-harness/test_ga10b_bringup.c kernel/gpu/nvidia/ga10b_bringup.c \
    kernel/gpu/nvidia/ga10b_qmd.c kernel/gpu/nvidia/ga10b_prog.c \
    kernel/gpu/nvidia/falcon.c kernel/gpu/nvidia/gsp.c))
.PHONY: test-ga10b-bringup
test-ga10b-bringup: $(GA10B_HOST_TEST_DIR)/test_ga10b_bringup
	@echo "Running GA10B bringup tests..."
	@$(GA10B_HOST_TEST_DIR)/test_ga10b_bringup

# GA10B clock gating (#1543): the register table against nvgpu's groups, and
# ga10b_cg.c on a simulated register file. With the nvgpu power-on trace in
# the local reference library the table is compared with it write by write.
# The second test checks the call sites in Jetson-only code.
GA10B_NVGPU_TRACE ?= $(HOME)/slmos-ref/derivatives/nvgpu-traces/ga10b-r36.4.7-cold-poweron-2026-11-03.trace
$(eval $(call host_c_test,test_ga10b_cg,$(HOST_TEST_DIR),\
    $(CC) -std=c2x -Wall -Wextra -Werror -O2 -g -Ikernel/gpu/nvidia,\
    host-tools/gsp-harness/test_ga10b_cg.c kernel/gpu/nvidia/ga10b_cg.c \
    kernel/gpu/nvidia/ga10b_cg_table.c kernel/gpu/nvidia/ga10b_gr_init_table.c))
.PHONY: test-ga10b-cg
test-ga10b-cg: export GA10B_NVGPU_TRACE := $(GA10B_NVGPU_TRACE)
test-ga10b-cg: $(HOST_TEST_DIR)/test_ga10b_cg
	@echo "Running GA10B clock-gating tests..."
	@$(HOST_TEST_DIR)/test_ga10b_cg
	@python3 scripts/tests/test-ga10b-cg-wiring.py

# `make test` runs the cheap host unit tests (#1470): the GA10B host tests
# (pushbuffer drains #1345/#1371, QMD layout, ACR plumbing; clock gating
# #1543), the VBIOS,
# firmware-wrapper, GSP-RM bring-up, Falcon, Jetson GSP platform shim and
# RPC ring tests, the GSP firmware extraction script's failure modes, the
# brace checker's own tests, the CI apt helper's (#1549), the CI build-cell
# gate's (#1570), the Pi 5 firmware mailbox driver's (#1280) and make test's
# QEMU verdict (test-verdict, #1616 review). A failing
# one fails `make test` and CI's qemu-test job; CI also runs them as their
# own host-test job (`make -k host-unit-tests`). The C binaries go under $(BUILD_DIR), so two
# `make test` runs with different BUILD_DIRs don't overwrite each other's
# (as runtime-test, #1365 L5); the script tests work in mktemp dirs.
# They are host tests, independent of PLATFORM, and run on every
# platform's `make test`. test-oplib-shaders runs in `make test` too, its
# real shader build only when nvcc is present (test-oplib-shaders-if-nvcc);
# test-jetson-uefi-layout needs a Jetson build make test doesn't produce.
HOST_UNIT_TESTS := test-event-wait test-ga10b-bringup test-vbios test-nvfw test-bringup \
    test-falcon test-gsp-platform test-rpc test-gsp-extract test-check-braces \
    test-ci-apt test-ci-cells test-bcm-mailbox test-verdict test-qemu-slot test-ga10b-cg \
    test-clock-governor test-bpmp-mrq test-camrtc check-evidence-scrub test-slm-trace-to-evt \
    check-slm-default-threads test-jetson-uefi-deploy test-slmos-ssh-state check-efi-ssh-wired
.PHONY: host-unit-tests
host-unit-tests: $(HOST_UNIT_TESTS)
test: $(HOST_UNIT_TESTS)

# No CI job contacts packages.microsoft.com (#1549): the apt helper's tests,
# and a check that every workflow apt step goes through it.
.PHONY: test-ci-apt
test-ci-apt:
	@bash scripts/tests/test-ci-apt.sh

# A failed CI build cell fails CI unless the workflow allows it (#1570): the
# allowed-to-fail list, build_cell.sh's exit code and the summary's verdict.
.PHONY: test-ci-cells
test-ci-cells:
	@python3 scripts/tests/test-ci-cells.py

# `slm trace` recordings to EVT1 replay traces, versions 1 and 2 (#1534).
.PHONY: test-slm-trace-to-evt
test-slm-trace-to-evt:
	@python3 scripts/tests/test-slm-trace-to-evt.py

# make test's QEMU verdict (scripts/test-verdict.sh, #1616 review): the pass
# exit code without the suite's all-passed line fails, as when QEMU cannot
# start (exit 1, x86-64's pass code) or the guest powers off (exit 0).
.PHONY: test-verdict
test-verdict:
	@bash scripts/tests/test-test-verdict.sh

# The host-wide limit on make test's QEMU runs (scripts/qemu-slot.sh,
# TEST_CONCURRENCY), with a fake QEMU and a lock directory of its own.
.PHONY: test-qemu-slot
test-qemu-slot:
	@bash scripts/tests/test-qemu-slot.sh

# The Pi 5 firmware mailbox driver against a fake firmware that answers late,
# never or with another request's word (#1280). The test compiles the driver
# into itself. -no-pie: the driver takes buffer addresses below 1 GB only.
# -O0: the fake cache writes to the driver's buffers behind the compiler's
# back, as the real one does.
$(eval $(call host_c_test,test_bcm_mailbox_call,$(HOST_TEST_DIR),\
    $(CC) -std=c2x -Wall -Wextra -Werror -O0 -g -fno-pie -no-pie \
    -DPLATFORM_RASPI5 -Ikernel/include,\
    host-tools/bcm-mailbox/test_bcm_mailbox_call.c))
.PHONY: test-bcm-mailbox
test-bcm-mailbox: $(HOST_TEST_DIR)/test_bcm_mailbox_call
	@echo "Running Pi 5 firmware mailbox tests..."
	@$(HOST_TEST_DIR)/test_bcm_mailbox_call

# The Jetson BPMP request driver against a fake BPMP that answers late or never
# (#1691). The test compiles the driver into itself.
$(eval $(call host_c_test,test_mrq_late_reply,$(HOST_TEST_DIR),\
    $(CC) -std=c2x -Wall -Wextra -Werror -O2 -DPLATFORM_JETSON_ORIN_NANO \
    -Ikernel/include,\
    host-tools/bpmp-mrq/test_mrq_late_reply.c))
.PHONY: test-bpmp-mrq
test-bpmp-mrq: $(HOST_TEST_DIR)/test_mrq_late_reply
	@echo "Running BPMP request tests..."
	@$(HOST_TEST_DIR)/test_mrq_late_reply

# The Jetson camera firmware (RCE) drivers against a fake RCE that answers late
# or never (#1874). The test compiles the drivers into itself and maps memory at
# the Tegra234 addresses.
$(eval $(call host_c_test,test_camrtc_late_reply,$(HOST_TEST_DIR),\
    $(CC) -std=c2x -Wall -Wextra -Werror -O1 -g -fno-strict-aliasing \
    -DPLATFORM_JETSON_ORIN_NANO -Ikernel/include,\
    host-tools/camrtc/test_camrtc_late_reply.c))
.PHONY: test-camrtc
test-camrtc: $(HOST_TEST_DIR)/test_camrtc_late_reply
	@echo "Running camera firmware driver tests..."
	@$(HOST_TEST_DIR)/test_camrtc_late_reply

# The Jetson's clock table for the governor (#39) against a fake BPMP: which
# clock each domain sets, and what counts as a failure.
$(eval $(call host_c_test,test_cpu_boost_tegra,$(HOST_TEST_DIR),\
    $(CC) -std=c2x -Wall -Wextra -Werror -O1 -g \
    -DPLATFORM_JETSON_ORIN_NANO -Ikernel/include,\
    host-tools/clock-governor/test_cpu_boost_tegra.c))
.PHONY: test-clock-governor
test-clock-governor: $(HOST_TEST_DIR)/test_cpu_boost_tegra
	@echo "Running clock governor (Jetson backend) tests..."
	@$(HOST_TEST_DIR)/test_cpu_boost_tegra

# The WFE pause of the GPU completion wait (#1543): event_wait() against a
# model of the event register, and that the Jetson's wait calls it.
$(eval $(call host_c_test,test_event_wait,$(HOST_TEST_DIR),\
    $(CC) -std=c2x -Wall -Wextra -Werror -O2 -Ikernel/include,\
    host-tools/event-wait/test_event_wait.c))
.PHONY: test-event-wait
test-event-wait: $(HOST_TEST_DIR)/test_event_wait
	@echo "Running event-wait tests..."
	@$(HOST_TEST_DIR)/test_event_wait
	@python3 scripts/tests/test-gpu-wait-wiring.py

# Each kernel's configure rule must wait for the Rust build (#1144).
.PHONY: test-build-order
test-build-order:
	@bash scripts/tests/test-build-order.sh

# oplib-shaders: every *_shader.sass the kernel can embed, built with nvcc
# (host cross-build or on a Jetson) into scripts/cuda/operator_library/, which
# is gitignored. Also regenerates scripts/cuda/slm/MANIFEST.json, the SLM op
# table. A Jetson GPU build needs these; without a toolkit the target stops
# with instructions. test-oplib-shaders needs no toolkit (#475).
.PHONY: oplib-shaders
oplib-shaders:
	@scripts/cuda/build-oplib-shaders.sh

.PHONY: test-oplib-shaders
test-oplib-shaders:
	@bash scripts/tests/test-oplib-shaders.sh

# `make test` runs test-oplib-shaders (#1479) on every host. The checks that
# need no toolkit always run: the missing-toolkit and version-pin stops, the
# extractor on a synthetic cubin, the CPU reference against the ggml goldens,
# and every block shape in the checked-in MANIFEST.json against the kernel
# source and slm_prog.c's launch plan. The real build of every shader (about
# 40 s) runs only when nvcc is on PATH or at /usr/local/cuda/bin/nvcc;
# without it the step prints "real build SKIP" and the reason. CI runners
# have no toolkit, so CI runs the toolkit-free checks only.
.PHONY: test-oplib-shaders-if-nvcc
test-oplib-shaders-if-nvcc:
	@out="$$(bash scripts/tests/test-oplib-shaders.sh 2>&1)" \
	    || { echo "$$out"; echo "test-oplib-shaders: FAIL"; exit 1; }; \
	if echo "$$out" | grep -q '^SKIP: real build'; then \
	    echo "test-oplib-shaders: PASS ($$(echo "$$out" | grep -c '^PASS') checks); real build SKIP: no nvcc on PATH or at /usr/local/cuda/bin (it needs the CUDA toolkit)"; \
	else \
	    echo "test-oplib-shaders: PASS ($$(echo "$$out" | grep -c '^PASS') checks; $$(echo "$$out" | grep '^PASS: real build' | sed 's/^PASS: //'))"; \
	fi
test: test-oplib-shaders-if-nvcc

.PHONY: test-ensure-oplib-shaders
test-ensure-oplib-shaders:
	@out="$$(bash scripts/tests/test-ensure-oplib-shaders.sh 2>&1)" || { echo "$$out"; exit 1; }


# GA10B ACR LS blob builders (#1088) against the real Jetson firmware:
# parses NETA..NETD, builds the FECS/GPCCS ctxsw ucode surface from
# NETC (the image nvgpu uses on silicon) and the non-WPR ucode blob
# for the jetson-nano-2 WPR1 carveout, cross-checks the bytes and
# prints the layout. GA10B_FW_DIR defaults to ~/jetson-ga10b-firmware.
# The kernel modules include "string.h"; without -Ikernel/include that
# resolves to the host libc header, which is what a host build wants.
GA10B_FW_DIR ?= $(HOME)/jetson-ga10b-firmware
.PHONY: test-ga10b-acr
test-ga10b-acr:
	@mkdir -p build/host-tools
	@echo "Building + running GA10B ACR blob host test..."
	$(CC) -std=c2x -Wall -Wextra -Wpedantic -Werror -O2 -g \
	    -Ikernel/gpu/nvidia \
	    -o build/host-tools/test_ga10b_acr_blob \
	    host-tools/ga10b-acr/test_ga10b_acr_blob.c \
	    kernel/gpu/nvidia/ga10b_netlist.c \
	    kernel/gpu/nvidia/ga10b_ctxsw_ucode.c \
	    kernel/gpu/nvidia/ga10b_acr_blob.c
	@./build/host-tools/test_ga10b_acr_blob $(GA10B_FW_DIR)

# Jetson GA10B platform shim (nvidia_gsp_platform.c) — portable surfaces.
#
# The shim is under kernel/arch/arm64/ and normally compiled for Jetson
# only. For host testing we define PLATFORM_JETSON_ORIN_NANO explicitly
# and stub the kernel-side dependencies (pmm, cache, uart). AArch64
# inline asm in the shim is guarded by __aarch64__ so the shim itself
# compiles clean on x86 host; cache.h is bypassed under SLM_HOST_HARNESS.
#
# Covers: firmware_get enum dispatch, VBIOS accessors, dma_alloc/free
# alignment math, bar1 early-out when base unset, vtable installation,
# cache/mb dispatch through vtable. Does NOT cover: MMIO read/write
# paths (require real BAR0) or ARM-specific cache maintenance ops
# (no host equivalent).
$(eval $(call host_c_test,test_nvidia_gsp_platform,$(HOST_TEST_DIR),\
    $(CC) -std=c11 -Wall -Wextra -O2 -g -Ihost-tools/gsp-harness -Ikernel/gpu/nvidia \
    -Ikernel/include -DSLM_HOST_HARNESS=1 -DPLATFORM_JETSON_ORIN_NANO=1,\
    host-tools/gsp-harness/test_nvidia_gsp_platform.c kernel/arch/arm64/nvidia_gsp_platform.c))
.PHONY: test-gsp-platform
test-gsp-platform: $(HOST_TEST_DIR)/test_nvidia_gsp_platform
	@echo "Running Jetson GSP platform shim tests..."
	@$(HOST_TEST_DIR)/test_nvidia_gsp_platform

# GSP-RM RPC ring helper tests — pure ring-pointer arithmetic plus
# a mock-vtable channel init. Hardware integration runs once GSP-RM
# is alive (post-E3.4.e).
$(eval $(call host_c_test,test_rpc,$(HOST_TEST_DIR),\
    $(CC) -std=c11 -Wall -Wextra -O2 -g -Ihost-tools/gsp-harness -Ikernel/gpu/nvidia \
    -DSLM_HOST_HARNESS=1,\
    host-tools/gsp-harness/test_rpc.c kernel/gpu/nvidia/rpc.c kernel/gpu/nvidia/gsp.c))
.PHONY: test-rpc
test-rpc: $(HOST_TEST_DIR)/test_rpc
	@echo "Running RPC ring tests..."
	@$(HOST_TEST_DIR)/test_rpc

# ============================================================================
# Runtime (Rust) targets
# ============================================================================

# Rust target selection based on platform
ifeq ($(PLATFORM),X86_64)
    RUST_TARGET_FLAG := --target x86_64-unknown-none
    # Issue #141 workaround: fat LTO (the `lto = true` in Cargo.toml's
    # release profile) trips the rustc-LLVM "do not know how to soften
    # this operator's operand!" legalizer crash on `x86_64-unknown-none`
    # somewhere inside the slm forward path's f16 code. Thin LTO does
    # not exercise the cross-function legalisation site that triggers
    # the crash and still recovers most of fat LTO's size win.
    #
    # Scope: x86_64-unknown-none ONLY. ARM64 targets keep fat LTO; the
    # ARM64 legalizer doesn't have the soften lowering gap that x86-64
    # does. `mathf::sqrtf` / `mathf::tanhf` in runtime/src/inference/
    # mathf.rs are the call-site workarounds for two specific libm
    # functions that crash even under thin LTO; the thin-LTO switch
    # here covers every other soften site the slm feature exposes.
    #
    # Revisit once: (a) the upstream LLVM legalizer fix lands, OR
    # (b) libm 0.2 splits its f16 paths, OR (c) Rust's
    # `x86_64-unknown-none` target gains a working f16 ABI.
    #
    # Release only: cargo's dev profile has no LTO and passes embed-bitcode=no,
    # which rustc rejects together with -C lto (#1248). RUSTFLAGS also replaces
    # the rustflags in runtime/.cargo/config.toml, so those apply to Debug only.
    RUST_RUSTFLAGS := $(if $(filter Release,$(BUILD_TYPE)),-C lto=thin)
else
    RUST_TARGET_FLAG :=
    RUST_RUSTFLAGS :=
endif

.PHONY: runtime
runtime:
	@echo "Building runtime... (cargo features: $(if $(CARGO_FEATURES),$(CARGO_FEATURES),none)$(if $(filter ON,$(RUNTIME_LOCKDEP)), lockdep)$(if $(filter ON,$(RUNTIME_TEST_HOOKS)), boot_test_hooks)$(if $(filter ON,$(RUNTIME_HEAP_STATS)), heap_stats)$(if $(filter ON,$(RUNTIME_WEIGHT_PAGER)), weight_pager))"
	cd runtime && SLM_DEFAULT_EVICTION_POLICY=$(EVICTION_DEFAULT_POLICY) $(if $(RUST_RUSTFLAGS),RUSTFLAGS="$$RUSTFLAGS $(RUST_RUSTFLAGS)") cargo build $(RUST_TARGET_FLAG) $(if $(filter Release,$(BUILD_TYPE)),--release,) $(CARGO_FEATURES_FLAG) $(if $(filter ON,$(RUNTIME_LOCKDEP)),--features lockdep) $(if $(filter ON,$(RUNTIME_TEST_HOOKS)),--features boot_test_hooks) $(if $(filter ON,$(RUNTIME_HEAP_STATS)),--features heap_stats) $(if $(filter ON,$(RUNTIME_WEIGHT_PAGER)),--features weight_pager)

# The runtime the test kernel links: lockdep on unless LOCKDEP=OFF, and
# the boot-test hooks (cargo feature boot_test_hooks, #1365 S5) and the
# heap lock-section timing (heap_stats) always.
.PHONY: runtime-kernel-test
runtime-kernel-test:
	@$(MAKE) --no-print-directory runtime RUNTIME_LOCKDEP=$(LOCKDEP_KERNEL_TEST) RUNTIME_TEST_HOOKS=ON RUNTIME_HEAP_STATS=ON RUNTIME_WEIGHT_PAGER=$(KERNEL_TEST_WEIGHT_PAGER)

.PHONY: runtime-clean
runtime-clean:
	@echo "Cleaning runtime build..."
	cd runtime && cargo clean
	rm -rf $(RUNTIME_TEST_TARGET_DIR)

.PHONY: runtime-rebuild
runtime-rebuild: runtime-clean runtime

# Run the host-side `cargo test` for the runtime crate. Forces
# --test-threads=1 because several test modules touch global static
# tables (slm::registry SLOTS, mm::eviction registry, etc.) and the
# default parallel runner races on shared state. The kernel build
# stays cfg(not(test)) so the panic_handler / no_main / global
# allocator setup is unchanged.
#
# Runs twice: default features, then with the eviction policies and
# models and the weight pager compiled in, whose #[cfg(test)] modules the default build
# skips. Kernel C symbols the test binary reaches need a host stub in
# `test_ffi_stubs` (runtime/src/lib.rs). Part of /ci since #1034.
#
# Own cargo target dir, $(BUILD_DIR)/runtime-host-test, not
# runtime/target, which every build dir of a checkout shares for the
# kernel's `cargo build`. The host tests then never build in that dir,
# and each BUILD_DIR's host tests have a target dir of their own
# (#1365 L5). Measured at L5: a host `cargo test` started beside the
# kernel's `cargo build` waited only on cargo's package-cache lock (in
# CARGO_HOME, which no target dir avoids), not on a target-dir lock: the
# kernel build is release, the host tests debug/test. The kernel builds
# of two build dirs still serialize on runtime/target (#941).
# `make runtime-clean` removes it with runtime/target.
#
# The test profile is built at opt-level 1 (CARGO_PROFILE_TEST_OPT_LEVEL):
# unoptimized, the numeric suites (sampler, soft GPU, goldens) take about
# 120 s per feature set; at opt-level 1 about 15 s, for about 10 s more
# compile on a cold target dir. debug-assertions and overflow-checks stay on
# (the test profile inherits them from dev; opt-level does not change them).
RUNTIME_TEST_TARGET_DIR := $(abspath $(BUILD_DIR)/runtime-host-test)
RUNTIME_TEST_CARGO := CARGO_PROFILE_TEST_OPT_LEVEL=1 cargo test --target x86_64-unknown-linux-gnu --target-dir $(RUNTIME_TEST_TARGET_DIR)

.PHONY: runtime-test
runtime-test:
	@echo "Running runtime cargo test (--features slm, --test-threads=1)..."
	cd runtime && $(RUNTIME_TEST_CARGO) --features slm -- --test-threads=1
	@echo "Running runtime cargo test (--features slm,ai_eviction_models,weight_pager, --test-threads=1)..."
	cd runtime && $(RUNTIME_TEST_CARGO) --features slm,ai_eviction_models,weight_pager -- --test-threads=1

# The tokenizer corpus (#1486, runtime/src/slm/tokenizer_corpus.rs) including
# the Llama 3 ids, which need the real GGUF: Meta's license keeps Llama 3.2's
# vocabulary out of the tree, so `make runtime-test` skips that one test.
# The chunks of all three splits and the Qwen2 / SmolLM2 ids run in
# `make runtime-test` too. Also the encoder against main's before #1744
# (tokenizer_diff.rs), Llama 3 included.
SLMOS_LLAMA3_GGUF ?= $(abspath build/slm-models/llama-3.2-1b-instruct-q4_k_m.gguf)
.PHONY: test-tokenizer-corpus
test-tokenizer-corpus:
	@test -f "$(SLMOS_LLAMA3_GGUF)" || { echo "test-tokenizer-corpus: $(SLMOS_LLAMA3_GGUF) not found (set SLMOS_LLAMA3_GGUF)"; exit 1; }
	cd runtime && SLMOS_LLAMA3_GGUF="$(SLMOS_LLAMA3_GGUF)" $(RUNTIME_TEST_CARGO) --features slm --lib -- tokenizer_corpus tokenizer_diff --skip tokenizer_diff::report --include-ignored --nocapture

# `make test` runs `make runtime-test` (#1365 L5), so a failing runtime
# #[test] fails `make test`. Only the ARM64 `make test` runs it by
# default: the host tests build for x86_64-unknown-linux-gnu with fixed
# features, whatever PLATFORM and the kernel options are, so
# `make test PLATFORM=X86_64` would run the identical binaries a second
# time. RUNTIME_TEST=OFF skips them (CI's second qemu-test job, which
# differs only in a kernel option); RUNTIME_TEST=ON forces them on X86_64.
RUNTIME_TEST ?= $(if $(filter X86_64,$(PLATFORM)),OFF,ON)
ifeq ($(filter ON OFF,$(RUNTIME_TEST)),)
    $(error RUNTIME_TEST must be ON or OFF (got '$(RUNTIME_TEST)'))
endif
ifeq ($(RUNTIME_TEST),ON)
test: runtime-test
endif

# Dry-run checks of the wiring above: which `make test` runs include
# runtime-test, and that every host `cargo test` uses the separate
# target dir (scripts/tests/test-runtime-test-wiring.sh).
.PHONY: check-runtime-test-wiring
check-runtime-test-wiring:
	@out="$$(bash scripts/tests/test-runtime-test-wiring.sh 2>&1)" \
	    || { echo "$$out"; echo "check-runtime-test-wiring: FAIL"; exit 1; }; \
	    echo "check-runtime-test-wiring: PASS ($$(echo "$$out" | grep -c '^\[PASS\]') checks)"

test: check-runtime-test-wiring

# Forced-window scheduler race tests (STEAL_RACES=ON above), in their own
# build directory. ARM64 by default; PLATFORM=X86_64 runs them on x86-64,
# where every CPU takes ticks.
.PHONY: test-steal-races
test-steal-races:
	$(MAKE) test STEAL_RACES=ON BUILD_DIR=$(BUILD_DIR)/steal-races

.PHONY: rustdoc
rustdoc:
	@echo "Generating Rust documentation..."
	cd runtime && cargo doc $(RUST_TARGET_FLAG) --no-deps
	@echo "Documentation generated at runtime/target/$(if $(filter X86_64,$(PLATFORM)),x86_64-unknown-none,aarch64-unknown-none)/doc/slm_runtime/index.html"

# ============================================================================
# Combined targets
# ============================================================================

.PHONY: clean
clean: kernel-clean kernel-test-clean runtime-clean tidy-clean
	@echo "Clean complete."

.PHONY: rebuild
rebuild: clean all

# ============================================================================
# QEMU targets
# ============================================================================

# x86-64 kernel ISO (multiboot2 requires GRUB, can't use -kernel)
KERNEL_ISO := $(KERNEL_BUILD_DIR)/slmos.iso

# Common QEMU arguments
QEMU_COMMON := -machine $(QEMU_MACHINE) -cpu $(QEMU_CPU) -smp cores=$(QEMU_CORES) -m $(QEMU_MEMORY) -nographic $(QEMU_ACCEL)

# Networking: add VirtIO-Net device for platforms with driver support.
#
# QEMU virt machine defaults virtio-mmio to legacy (version=1) for
# backwards compat, but our virtio_net driver uses the modern (version=2)
# queue setup (QUEUE_DESC_LOW/HIGH, QUEUE_AVAIL_LOW/HIGH, QUEUE_USED_LOW/HIGH,
# QUEUE_READY). The force-legacy=false global flips the device into modern
# mode, which is what virtio_net.c expects. Without this flag, the device
# accepts all our writes but never processes virtqueue kicks because
# QUEUE_PFN was never written.
ifeq ($(PLATFORM),X86_64)
    QEMU_NET := -device virtio-net-pci,netdev=net0 \
                -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2323-:2323
    QEMU_TEST_NET := -device virtio-net-pci,netdev=net0 \
                     -netdev user,id=net0
else ifeq ($(PLATFORM),QEMU_VIRT)
    QEMU_NET := -global virtio-mmio.force-legacy=false \
                -device virtio-net-device,netdev=net0 \
                -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2323-:2323
    QEMU_TEST_NET := -global virtio-mmio.force-legacy=false \
                     -device virtio-net-device,netdev=net0 \
                     -netdev user,id=net0
else
    QEMU_NET :=
    QEMU_TEST_NET :=
endif

# PCIe test device for ARM64 virt — lets pcie_init() discover a
# virtio endpoint on the GPEX root complex without depending on the
# networking stack. virtio-rng is cheap and always available.
#
# Also attaches an `sdhci-pci` controller backed by a raw image so
# the dynamic-kernel-replace Stage 3 SDHCI driver (#369) has
# something to probe in QEMU. Image is created on demand below.
#
# Image size is governed by SDHCI_TEST_IMG_SIZE (preferred) and
# SDHCI_TEST_IMG_FALLBACK_SIZE (used when the preferred allocation
# fails — issue #392 Scope B). The preferred size is chosen large
# enough to land in QEMU's SDHC emulation regime; the fallback is
# below QEMU's SDHC threshold so the SDSC code path runs instead.
# On sparse-aware filesystems (ext4, btrfs, xfs, zfs, APFS, NTFS)
# both sizes cost ~500 KB after a typical run. On FAT-family hosts
# the preferred 4 GB allocation fails up front (no sparse support);
# the fallback then allocates a real 256 MB file — that's the
# expected trade-off, since 256 MB is what made allocation fit in
# the first place.
SDHCI_TEST_IMG := $(KERNEL_TEST_BUILD_DIR)/sdhci-test.img
# Preferred size — large enough for QEMU's sd-card model to set CCS=1
# in ACMD41 (SDHC, block-addressed). Sparse, so on-disk footprint is
# ~500 KB after a typical run. Override on the command line if a
# specific size is needed; the recipe falls back to
# SDHCI_TEST_IMG_FALLBACK_SIZE when this can't be created.
SDHCI_TEST_IMG_SIZE := 4G
# Scope B fallback (issue #392) — small enough for FAT-family build
# dirs and tightly-capped tmpfs, but still ≥ FatFs's FAT32 minimum
# (~48 MB observed empirically). 256 MB triggers SDSC mode in QEMU's
# sd-card model; the SDHCI driver's CCS-aware addressing handles
# either side.
SDHCI_TEST_IMG_FALLBACK_SIZE := 256M

ifeq ($(PLATFORM),QEMU_VIRT)
    # The virt machine has no default `sd` interface (that's a
    # raspi-machine quirk), so we wire it up explicitly:
    #   1. -drive id=...,if=none — define the backing file
    #   2. -device sdhci-pci    — the SDHCI controller itself
    #   3. -device sd-card,drive=... — attach the card to the
    #                                  controller's auto-discovered
    #                                  SD bus (sole bus, no
    #                                  `bus=` arg needed).
    QEMU_PCIE_TEST := -device virtio-rng-pci,bus=pcie.0 \
                      -drive id=slmos-sd,if=none,format=raw,file=$(SDHCI_TEST_IMG) \
                      -device sdhci-pci \
                      -device sd-card,drive=slmos-sd
else
    QEMU_PCIE_TEST :=
endif

# Stage the SDHCI test image so QEMU's `sd-card` device has a
# backing file. The recipe wipes and recreates the image every time
# it fires — kernel tests mutate the image (FAT mkfs/probe, blob
# writes leave 0x55AA boot-sector signatures, etc.), and any leftover
# state from a prior run leaks back into the next run's
# `boot_media_acquire()` and breaks tests that expect a fresh disk
# (e.g. `blob_autoload_set` taking the FAT branch when it shouldn't).
# The phony FORCE dep makes the recipe fire on every `make test`.
# The image is sparse (truncate, not dd) so the on-disk footprint
# stays tiny (~500 KB after a typical QEMU run) until QEMU actually
# writes blocks; recreate cost is negligible.
#
# Two-tier creation (issue #392 Scope B): try SDHCI_TEST_IMG_SIZE
# first (preferred — exercises the SDHC code path); on failure
# (FAT-family build dirs, capped tmpfs, ulimit), fall back to
# SDHCI_TEST_IMG_FALLBACK_SIZE which exercises SDSC instead. The
# driver supports either via the CCS bit returned by ACMD41, so
# all 6 SDHCI tests still run on the fallback path.
.PHONY: sdhci-test-img-force
sdhci-test-img-force:

# Order-only on kernel-test: under `make -j` its config check can wipe the directory
# holding this image. sdhci-test-img-force makes this rule run anyway, so it sees the
# file as make finds it after the wipe (#1144).
$(SDHCI_TEST_IMG): sdhci-test-img-force | $(KERNEL_TEST_BUILD_DIR) kernel-test
	@rm -f $@ $@.tmp
	@if truncate -s $(SDHCI_TEST_IMG_SIZE) $@.tmp 2>/dev/null; then \
		echo "Creating sparse $@ ($(SDHCI_TEST_IMG_SIZE), SDHC-sized)"; \
	elif truncate -s $(SDHCI_TEST_IMG_FALLBACK_SIZE) $@.tmp 2>/dev/null; then \
		echo ""; \
		echo "WARN: cannot create $(SDHCI_TEST_IMG_SIZE) sparse image at $@;"; \
		echo "      fell back to $(SDHCI_TEST_IMG_FALLBACK_SIZE) (SDSC-sized)."; \
		echo "      All 6 SDHCI tests still run; the FatFs round-trip"; \
		echo "      exercises the SDSC code path instead of SDHC."; \
		echo "      See https://github.com/SLM-OS/SLM-Operating-System/issues/392"; \
		echo "      for the full filesystem matrix."; \
		echo ""; \
	else \
		rm -f $@.tmp; \
		fstype=$$(stat -f -c %T $$(dirname $@) 2>/dev/null || echo unknown); \
		echo ""; \
		echo "ERROR: cannot create even a $(SDHCI_TEST_IMG_FALLBACK_SIZE) sparse image at $@"; \
		echo "       build-dir filesystem: $$fstype"; \
		case "$$fstype" in \
			vfat|msdos|exfat) \
				echo "       FAT-family filesystems don't support sparse files;" ;\
				echo "       truncate would have to allocate the full size for real." ;; \
			tmpfs) \
				echo "       tmpfs likely hit its size cap on the truncate write."; \
				echo "       Increase the tmpfs cap or move the build dir." ;; \
			*) \
				echo "       Disk doesn't have $(SDHCI_TEST_IMG_FALLBACK_SIZE) free, or a" ;\
				echo "       file-size ulimit is restricting truncate." ;; \
		esac; \
		echo "       See https://github.com/SLM-OS/SLM-Operating-System/issues/392"; \
		echo "       for the full failure-mode matrix and workarounds."; \
		echo ""; \
		exit 1; \
	fi
	@mv $@.tmp $@

$(KERNEL_TEST_BUILD_DIR):
	@mkdir -p $@

# x86-64 uses GRUB ISO (-cdrom); ARM64 uses direct kernel load (-kernel)
ifeq ($(PLATFORM),X86_64)
    QEMU_BOOT_ARG = -cdrom $(KERNEL_ISO)
else
    QEMU_BOOT_ARG = -kernel $(KERNEL_ELF)
endif

# Build GRUB ISO for x86-64 (ARM64 builds only the kernel). It waits for the kernel it
# packages: under `make -j` it would otherwise copy the previous ELF, or find none (#1144).
.PHONY: grub-iso
grub-iso: kernel
ifeq ($(PLATFORM),X86_64)
	@mkdir -p $(KERNEL_BUILD_DIR)/iso/boot/grub
	@cp $(KERNEL_ELF) $(KERNEL_BUILD_DIR)/iso/boot/kernel.elf
	@echo 'set timeout=0' > $(KERNEL_BUILD_DIR)/iso/boot/grub/grub.cfg
	@echo 'set default=0' >> $(KERNEL_BUILD_DIR)/iso/boot/grub/grub.cfg
	@echo 'menuentry "SLM-OS" { multiboot2 /boot/kernel.elf; boot; }' >> $(KERNEL_BUILD_DIR)/iso/boot/grub/grub.cfg
	@grub-mkrescue -o $(KERNEL_ISO) $(KERNEL_BUILD_DIR)/iso 2>/dev/null
endif

.PHONY: run
run: kernel grub-iso
	@echo "Running in QEMU..."
	$(QEMU_GUARD) $(QEMU) $(QEMU_COMMON) $(QEMU_NET) $(QEMU_BOOT_ARG)

.PHONY: shell
shell: kernel grub-iso
	@echo "Running in QEMU (interactive shell)..."
	@echo "Press Ctrl+A then X to exit QEMU"
	@echo ""
	$(QEMU_GUARD) $(QEMU) $(QEMU_COMMON) $(QEMU_NET) $(QEMU_BOOT_ARG)

.PHONY: debug
debug: kernel grub-iso
	@echo "Starting QEMU with GDB server on port 1234..."
	@echo "In another terminal, run: make gdb"
	$(QEMU) $(QEMU_COMMON) $(QEMU_NET) $(QEMU_BOOT_ARG) -S -gdb tcp::1234

# GDB connection settings
GDB := aarch64-none-elf-gdb
GDB_PORT := 1234

.PHONY: gdb
gdb:
	@echo "Connecting GDB to QEMU on port $(GDB_PORT)..."
	$(GDB) $(KERNEL_ELF) \
		-ex "target remote localhost:$(GDB_PORT)" \
		-ex "set confirm off"

# ============================================================================
# Test targets
# ============================================================================

# Test output file and timeout (kills QEMU if tests hang to prevent OOM)
TEST_OUTPUT := $(BUILD_DIR)/test-output.log
# TEST_TIMEOUT is a hang guard, not a time budget: a limit near the normal
# run time kills runs that are still making progress, as 120 s did (#1446)
# and as 240 s did on a developer host that other sessions loaded (#1628 had
# raised x86-64 to it).
# 600 s on both platforms and with NET_SSHD=ON (real scrypt under TCG,
# ~3-4 min, #1068), the value CI passes.
TEST_TIMEOUT := 600
# Hard memory limit for QEMU process (host RSS, not guest RAM).
# systemd-run enforces this via cgroups — kernel OOM-kills QEMU if exceeded.
# Guest RAM is QEMU_TEST_MEMORY; this caps total process memory including overhead.
QEMU_MEM_LIMIT := 3G
# Guest RAM for test QEMU — must match platform.h defaults (1G for QEMU_VIRT)
# since DTB parsing may fail and kernel falls back to hardcoded RAM size.
QEMU_TEST_MEMORY := $(QEMU_MEMORY)
# CPU limit for QEMU process — prevents a runaway busy-spin test from
# pegging all host cores for the full timeout duration.
QEMU_CPU_LIMIT := 200%
# Wrapper to enforce memory and CPU limits when systemd --user is available.
# On hosts without a user systemd session (containers, macOS, WSL, many SSH
# environments), fall back to launching QEMU directly.
QEMU_GUARD := $(shell if command -v systemd-run >/dev/null 2>&1 && systemd-run --user --scope -q true >/dev/null 2>&1; then printf '%s' "systemd-run --user --scope -q -p MemoryMax=$(QEMU_MEM_LIMIT) -p CPUQuota=$(QEMU_CPU_LIMIT)"; fi)
# At most this many `make test` QEMU runs at once on this host, over all
# worktrees; the others wait, with a message, before their timeout starts.
# 0 = no limit. $(QEMU_SLOT) goes first in a recipe line that starts QEMU, and
# that line's shell then holds the slot (scripts/qemu-slot.sh).
TEST_CONCURRENCY ?= 2
QEMU_SLOT = TEST_CONCURRENCY='$(TEST_CONCURRENCY)'; . ./scripts/qemu-slot.sh

# Build kernel with ENABLE_BOOT_TESTS (runs tests at boot and exits)
.PHONY: kernel-test
kernel-test:
	@mkdir -p $(BUILD_DIR)
	@flock --verbose $(KERNEL_TEST_BUILD_LOCK) \
	    $(MAKE) --no-print-directory _kernel-test-build

.PHONY: _kernel-test-build
_kernel-test-build: runtime-kernel-test kernel-test-config-check
	@test -f $(KERNEL_TEST_BUILD_DIR)/Makefile || $(MAKE) --no-print-directory $(KERNEL_TEST_BUILD_DIR)/Makefile
	@echo "Building test kernel..."
	$(CMAKE) --build $(KERNEL_TEST_BUILD_DIR)

.PHONY: kernel-test-config-check
kernel-test-config-check: check-kernel-test-build-dir
	$(call kernel_config_check,Kernel test,$(KERNEL_TEST_BUILD_DIR),$(KERNEL_TEST_BUILD_SIGNATURE))

$(KERNEL_TEST_BUILD_DIR)/Makefile:
	@echo "Configuring test kernel build..."
	$(CMAKE) -G "Unix Makefiles" -B $(KERNEL_TEST_BUILD_DIR) \
		$(KERNEL_TEST_CMAKE_ARGS) \
		$(MAKE_PROGRAM_ARG)

.PHONY: kernel-test-clean
kernel-test-clean:
	@echo "Cleaning test kernel build..."
	rm -rf $(KERNEL_TEST_BUILD_DIR)

# x86-64 test ISO path
KERNEL_TEST_ISO := $(KERNEL_TEST_BUILD_DIR)/slmos-test.iso

# Validate the canonical Pi 5 boot configs at deploy/pi5/ — catches
# drift if someone edits one of those files and silently drops a
# required key, swaps `kernel=` between the two by mistake, or adds
# the `[tryboot]` filter section that misparses on Pi 5 firmware.
# Cheap (~ms), deterministic, no toolchain dependency — runs before
# the QEMU test suite. Intentionally runs on every PLATFORM (not
# just RASPI5): the canonical files are platform-neutral, checked-in
# artifacts whose drift any platform's `make test` should surface.
.PHONY: check-deploy-configs
check-deploy-configs:
	@./scripts/check-deploy-pi5-configs.sh

# Resolved preemption flags per platform/override (#1050).
# print-preempt-config prints them; check-preempt-config checks every
# case. Both live down here, below `all`, so neither becomes the
# default goal.
.PHONY: print-preempt-config
print-preempt-config:
	@echo "PLATFORM=$(PLATFORM) JETSON_HW_TICK=$(JETSON_HW_TICK) SECONDARY_PREEMPT=$(SECONDARY_PREEMPT)"
	@echo "CMAKE_ARGS=$(strip $(KERNEL_PREEMPT_CMAKE_ARGS) $(EXTRA_KERNEL_CMAKE_ARGS))"

.PHONY: check-preempt-config
check-preempt-config:
	@./scripts/check-preempt-config.sh

# One line per kernel build variant: its build signature (#1072).
# scripts/check-build-signatures.sh checks that toggling any configure
# option changes every variant's signature, i.e. forces a reconfigure.
.PHONY: print-build-signatures
print-build-signatures:
	@printf 'kernel=%s\n'         '$(KERNEL_BUILD_SIGNATURE)'
	@printf 'kernel-kexec=%s\n'   '$(KERNEL_KEXEC_BUILD_SIGNATURE)'
	@printf 'kernel-bzimage=%s\n' '$(KERNEL_BZIMAGE_BUILD_SIGNATURE)'
	@printf 'kernel-test=%s\n'    '$(KERNEL_TEST_BUILD_SIGNATURE)'

.PHONY: check-build-signatures
check-build-signatures:
	@./scripts/check-build-signatures.sh

# Brace check on changed C lines (scripts/check-c-braces.py, .clang-tidy).
# Configures each platform as the main kernel, the test kernel and a check-only
# "wide" kernel with default-off features on, so code under platform, test and
# feature #ifdefs is parsed; nothing is compiled. A wide kernel need not build
# or boot. Each database is configured from scratch, so no option stays cached
# from an earlier run.
# BRACES_BASE sets the diff base; BRACES_ARGS=--all reports the whole tree.
# The ARM toolchain's usual location is a fallback for shells without it on PATH.
BRACES_BASE ?= origin/main
BRACES_ARGS ?=
TIDY_DB_DIR := $(BUILD_DIR)/tidy
TIDY_PLATFORMS := QEMU_VIRT RASPI5 JETSON_ORIN_NANO X86_64
TIDY_VARIANT ?= kernel
TIDY_DB_NAME = $(PLATFORM)$(if $(filter-out kernel,$(TIDY_VARIANT)),-$(TIDY_VARIANT))
# x86-64 doesn't build the SSH daemon. A wide option must not hide an #else that
# no other configuration parses, so two stay off and are forbidden below:
# NET_SSHD_DEMO_ALLOW_ALL would replace the real SSH password check in sshd.c with
# its debug stub, and PI5_FIQ_TIMER would hide the Pi 5 cooperative idle path in
# sched.c. A new default-off option goes here unless it hides such a branch.
TIDY_WIDE_MAKE_ARGS = $(if $(filter X86_64,$(PLATFORM)),,NET_SSHD=ON NET_SSHD_AUTOSTART=ON) \
	HAILO_WIRE_DEBUG=ON AI_SCHED=ON AI_WEIGHTS=real WEIGHT_PAGER=ON
TIDY_WIDE_CMAKE_ARGS = -DCOOP_PREEMPT=ON -DPI5_COOP_PREEMPT=ON -DSECONDARY_PREEMPT=OFF \
	-DJETSON_HW_TICK=OFF \
	-DNET_TELEMETRYD_AUTOSTART=ON -DSLM_GPU_GOLDEN=ON \
	-DSLM_REAL_GOLDEN=ON -DNET_IPERF3D_AUTOSTART=ON -DRACE_INJECT=ON
TIDY_WIDE_CFLAGS = -DHAILO_HYP_A_RPC
# Defines each wide database must contain, because CMake can silently drop an
# option: on Pi 5, COOP_PREEMPT also needs PI5_COOP_PREEMPT. The check fails if
# one is missing.
TIDY_WIDE_DEFINES = HAILO_WIRE_DEBUG SLMOS_AI_WEIGHTS_REAL CONFIG_AI_SCHEDULER \
	NET_TELEMETRYD_AUTOSTART NET_IPERF3D_AUTOSTART SLM_GPU_GOLDEN \
	SLM_REAL_GOLDEN HAILO_HYP_A_RPC CONFIG_RACE_INJECT CONFIG_WEIGHT_PAGER
TIDY_WIDE_SSH_DEFINES = NET_SSHD NET_SSHD_AUTOSTART
TIDY_WIDE_DEFINES_QEMU_VIRT = $(TIDY_WIDE_DEFINES) $(TIDY_WIDE_SSH_DEFINES)
TIDY_WIDE_DEFINES_RASPI5 = $(TIDY_WIDE_DEFINES) $(TIDY_WIDE_SSH_DEFINES) COOP_PREEMPT
TIDY_WIDE_DEFINES_JETSON_ORIN_NANO = $(TIDY_WIDE_DEFINES) $(TIDY_WIDE_SSH_DEFINES) COOP_PREEMPT
TIDY_WIDE_DEFINES_X86_64 = $(TIDY_WIDE_DEFINES)
# The test databases also turn on RACE_INJECT (debug-only race points, #1365),
# whose blocks in sched.c and the scheduler tests hide no #else; without it the
# forcing tests in kernel/tests/test_scheduler.c are outside every parse.
TIDY_TEST_CMAKE_ARGS = -DRACE_INJECT=ON
TIDY_TEST_DEFINES = CONFIG_RACE_INJECT
# SECONDARY_PREEMPT and JETSON_HW_TICK would hide the !SECONDARY_PREEMPT branches
# the wide kernel exists to parse, such as the Pi 5 path in idle_task_func.
TIDY_WIDE_FORBIDDEN = NET_SSHD_DEMO_ALLOW_ALL PI5_FIQ_TIMER SECONDARY_PREEMPT JETSON_HW_TICK

.PHONY: tidy-db
tidy-db:
	@rm -rf $(TIDY_DB_DIR)/$(TIDY_DB_NAME)
	@$(MAKE) --no-print-directory tidy-db-configure \
		$(if $(filter wide,$(TIDY_VARIANT)),$(TIDY_WIDE_MAKE_ARGS))

.PHONY: tidy-db-configure
tidy-db-configure:
	@CFLAGS="$(if $(filter wide,$(TIDY_VARIANT)),$(TIDY_WIDE_CFLAGS))" \
	$(CMAKE) -G "Unix Makefiles" -B $(TIDY_DB_DIR)/$(TIDY_DB_NAME) \
		$(if $(filter test,$(TIDY_VARIANT)),$(KERNEL_TEST_CMAKE_ARGS),$(KERNEL_CMAKE_ARGS)) \
		$(if $(filter wide,$(TIDY_VARIANT)),$(TIDY_WIDE_CMAKE_ARGS)) \
		$(if $(filter test,$(TIDY_VARIANT)),$(TIDY_TEST_CMAKE_ARGS)) \
		-DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
		$(MAKE_PROGRAM_ARG) > /dev/null
	@$(CMAKE) --build $(TIDY_DB_DIR)/$(TIDY_DB_NAME) --target slm_kernels_header > /dev/null

.PHONY: tidy-clean
tidy-clean:
	@rm -rf $(TIDY_DB_DIR)

.PHONY: check-braces
check-braces:
	@PATH="$$PATH:$(TFA_TOOLCHAIN)" python3 scripts/check-c-braces.py --make-db \
		--base $(BRACES_BASE) \
		$(foreach p,$(TIDY_PLATFORMS),--db $(TIDY_DB_DIR)/$(p) --db $(TIDY_DB_DIR)/$(p)-test --db $(TIDY_DB_DIR)/$(p)-wide) \
		$(foreach p,$(TIDY_PLATFORMS),$(foreach d,$(TIDY_WIDE_DEFINES_$(p)),--require-define $(p)-wide=$(d))) \
		$(foreach p,$(TIDY_PLATFORMS),$(foreach d,$(TIDY_TEST_DEFINES),--require-define $(p)-test=$(d))) \
		$(foreach p,$(TIDY_PLATFORMS),$(foreach d,$(TIDY_WIDE_FORBIDDEN),--forbid-define $(p)-wide=$(d))) \
		$(BRACES_ARGS)

# Checker self-tests (scripts/tests/test-check-*.sh) run only when one of
# their inputs changed since their last pass. Each one's inputs are its own
# script, the checker, every real source file it copies or edits as a
# fixture, and the tools it calls (path and first `--version` line, kept in
# <name>.tools, rewritten only when they change). A pass writes
# $(SELFTEST_STAMP_DIR)/<name>.pass, with any "SKIP:" line the self-test
# printed (test-check-braces without clang-tidy), and every later run prints
# those lines again; a failure writes nothing, so the next run repeats it. The stamps live under $(BUILD_DIR)/test-stamps, which
# `make kernel-test-clean` keeps. The checker's own run over the real tree is
# not gated: it runs on every `make test`. Where a self-test also runs the
# checker on the real tree (check-c8-guard, check-rust-locks), that part
# repeats the ungated run. SELFTESTS=all runs every self-test regardless.
#   $(call checker_selftest,<name>,<self-test script>,<inputs>,<tools>)
SELFTEST_STAMP_DIR := $(abspath $(BUILD_DIR)/test-stamps)
SELFTEST_RUN_ID := $(shell date +%s%N)
SELFTESTS ?= changed
ifeq ($(filter changed all,$(SELFTESTS)),)
    $(error SELFTESTS must be changed or all (got '$(SELFTESTS)'))
endif
define checker_selftest
$(SELFTEST_STAMP_DIR)/$(1).tools: FORCE
	@mkdir -p $$(@D)
	@for t in bash python3 $(4); do \
	    p=$$$$(command -v $$$$t) && printf '%s %s %s\n' "$$$$t" "$$$$p" "$$$$($$$$t --version 2>&1 | head -n 1)" \
	        || printf '%s missing\n' "$$$$t"; \
	done > $$@.new; cmp -s $$@.new $$@ && rm -f $$@.new || mv -f $$@.new $$@
$(SELFTEST_STAMP_DIR)/$(1).pass: $(2) $(3) $(SELFTEST_STAMP_DIR)/$(1).tools $(if $(filter all,$(SELFTESTS)),FORCE)
	@out="$$$$(bash $(2) 2>&1)" || { echo "$$$$out"; echo "$(1): self-test FAILED"; exit 1; }; \
	    { echo $(SELFTEST_RUN_ID); printf '%s\n' "$$$$out" | grep '^SKIP' || true; } > $$@
endef
# The line each gated target prints: whether its self-test ran this time.
selftest_note = @if grep -qx '$(SELFTEST_RUN_ID)' $(SELFTEST_STAMP_DIR)/$(1).pass; then \
    echo "$(1): self-test passed"; else \
    echo "$(1): self-test skipped, inputs unchanged since its last pass"; fi; \
    grep '^SKIP' $(SELFTEST_STAMP_DIR)/$(1).pass | sed 's/^/$(1): self-test /' || true

$(eval $(call checker_selftest,check-braces,scripts/tests/test-check-c-braces.sh,\
    scripts/check-c-braces.py .clang-tidy,clang-tidy gcc git))
$(eval $(call checker_selftest,check-gpu-shell-lock,scripts/tests/test-check-gpu-shell-lock.sh,\
    scripts/check-gpu-shell-lock.py))
$(eval $(call checker_selftest,check-gpu-lock-print,scripts/tests/test-check-gpu-lock-print.sh,\
    scripts/check-gpu-lock-print.py))
$(eval $(call checker_selftest,check-emc-rate-path,scripts/tests/test-check-emc-rate-path.sh,\
    scripts/check-emc-rate-path.py))
$(eval $(call checker_selftest,check-rust-locks,scripts/tests/test-check-rust-locks.sh,\
    scripts/check-rust-locks.py scripts/rust-lock-allowlist.txt))
$(eval $(call checker_selftest,check-cpu-cache-maint,scripts/tests/test-check-cpu-cache-maint.sh,\
    scripts/check-cpu-cache-maint.py))
$(eval $(call checker_selftest,check-trylock-strong,scripts/tests/test-check-trylock-strong.sh,\
    scripts/check-trylock-strong.sh $(wildcard kernel/include/*.h kernel/include/*/*.h),\
    aarch64-none-elf-gcc aarch64-none-elf-objdump))
$(eval $(call checker_selftest,check-cam-i2c-cold-order,scripts/tests/test-check-cam-i2c-cold-order.sh,\
    scripts/check-cam-i2c-cold-order.py))
$(eval $(call checker_selftest,check-jetson-entry-order,scripts/tests/test-check-jetson-entry-order.sh,\
    scripts/check-jetson-entry-order.py))
$(eval $(call checker_selftest,check-efi-ssh-wired,scripts/tests/test-check-efi-ssh-wired.sh,\
    scripts/check-efi-ssh-wired.py kernel/arch/arm64/efi_stub.c CMakeLists.txt))
$(eval $(call checker_selftest,check-imx219-session,scripts/tests/test-check-imx219-session.sh,\
    scripts/check-imx219-session.py kernel/drivers/camera/imx219.c kernel/include/imx219.h))
$(eval $(call checker_selftest,check-c8-guard,scripts/tests/test-check-c8-guard.sh,\
    scripts/check-c8-guard.py kernel/src/shell_sys.c kernel/drivers/eth_rtl8169.c kernel/src/main.c))
$(eval $(call checker_selftest,check-pcie-c8-cold-order,scripts/tests/test-check-pcie-c8-cold-order.sh,\
    scripts/check-pcie-c8-cold-order.py))
$(eval $(call checker_selftest,check-nic25-wiring,scripts/tests/test-check-nic25-wiring.sh,\
    scripts/check-nic25-wiring.py))
$(eval $(call checker_selftest,check-neon-kernels,scripts/tests/test-check-neon-kernels.sh,\
    scripts/check-neon-kernels.py))
$(eval $(call checker_selftest,check-ubench-code,scripts/tests/test-check-ubench-code.sh,\
    scripts/check-ubench-code.py))
$(eval $(call checker_selftest,check-evidence-scrub,scripts/tests/test-check-evidence-scrub.sh,\
    scripts/check-evidence-scrub.py,git tar xz gzip))
$(eval $(call checker_selftest,check-slm-default-threads,scripts/tests/test-check-slm-default-threads.sh,\
    scripts/check-slm-default-threads.sh kernel/include/config.h,gcc))
$(eval $(call checker_selftest,check-boot-fat,scripts/tests/test-check-boot-fat.sh,\
    scripts/check-boot-fat.py))

# #802: the FAT volume of the SD card has one user at a time. Only boot_fat.c
# attaches the card to FatFs and mounts the volume, under its lock.
.PHONY: check-boot-fat
check-boot-fat: $(SELFTEST_STAMP_DIR)/check-boot-fat.pass
	@python3 scripts/check-boot-fat.py kernel
	$(call selftest_note,check-boot-fat)
test: check-boot-fat

# #1170: the default of `slm launch --threads` on each platform is the measured
# one. The kernel tests only compare a session with the macro.
.PHONY: check-slm-default-threads
check-slm-default-threads: $(SELFTEST_STAMP_DIR)/check-slm-default-threads.pass
	@bash scripts/check-slm-default-threads.sh
	$(call selftest_note,check-slm-default-threads)

# No MAC address and no /home/<user> path in docs/evidence/, archive members
# included. In HOST_UNIT_TESTS, so CI's required host-test job runs it too.
.PHONY: check-evidence-scrub
check-evidence-scrub: $(SELFTEST_STAMP_DIR)/check-evidence-scrub.pass
	@python3 scripts/check-evidence-scrub.py
	$(call selftest_note,check-evidence-scrub)

.PHONY: test-check-braces
test-check-braces: $(SELFTEST_STAMP_DIR)/check-braces.pass
	$(call selftest_note,check-braces)

.PHONY: check-gpu-shell-lock
check-gpu-shell-lock: $(SELFTEST_STAMP_DIR)/check-gpu-shell-lock.pass
	@python3 scripts/check-gpu-shell-lock.py
	$(call selftest_note,check-gpu-shell-lock)

# No UART output reachable under g_gpu_dispatch_lock (#1365 L4): the static
# half of the LOCKDEP check in kernel/include/lockdep_gpu_uart.h. Existing
# hits are listed, with reasons, in scripts/gpu-lock-print-allowlist.txt.
.PHONY: check-gpu-lock-print
check-gpu-lock-print: $(SELFTEST_STAMP_DIR)/check-gpu-lock-print.pass
	@python3 scripts/check-gpu-lock-print.py
	$(call selftest_note,check-gpu-lock-print)

# #1161: the Jetson memory clock is requested as a bandwidth-manager floor,
# never with MRQ_CLK (BPMP discards that rate at its next recompute).
.PHONY: check-emc-rate-path
check-emc-rate-path: $(SELFTEST_STAMP_DIR)/check-emc-rate-path.pass
	@python3 scripts/check-emc-rate-path.py kernel
	$(call selftest_note,check-emc-rate-path)

# #1187: every ESP write by scripts/jetson-uefi-deploy.sh flushes the
# drive cache and drops the caches before its on-disk checks, and stops
# before BootNext/reboot when they fail. Its own dependency line so the
# main `test:` line stays as is.
.PHONY: test-jetson-uefi-deploy
test-jetson-uefi-deploy:
	@out="$$(bash scripts/tests/test-jetson-uefi-deploy.sh 2>&1)" || { echo "$$out"; exit 1; }
test: test-jetson-uefi-deploy

# #1400: scripts/slmos-ssh-state.py writes the SSH host key and user file
# that a Jetson's EFI stub hands to sshd. Its output and its refusals are
# held to the same known answers as kernel/tests/test_boot_ssh.c.
.PHONY: test-slmos-ssh-state
test-slmos-ssh-state:
	@out="$$(bash scripts/tests/test-slmos-ssh-state.sh 2>&1)" || { echo "$$out"; exit 1; }
test: test-slmos-ssh-state

# #1400: the EFI stub's own efi_ssh_load() call. The QEMU suite calls that
# function against a fake firmware, so it passes with the stub's call
# removed; the end-to-end test (`make test-qemu-uefi`) is not run by CI.
# This source check is (host-unit-tests and `make test`), and CI's
# qemu-test-NET_SSHD=ON job also runs the script with --elf on its test
# kernel (docs/testing.md).
.PHONY: check-efi-ssh-wired
check-efi-ssh-wired: $(SELFTEST_STAMP_DIR)/check-efi-ssh-wired.pass
	@python3 scripts/check-efi-ssh-wired.py
	$(call selftest_note,check-efi-ssh-wired)

# #1312: the host half of the UEFI-direct networking smoke test parses a
# captured `ifconfig` and fails each check (DHCP, ping, ARP, TCP shell,
# SSH, iperf3) on its own.
.PHONY: test-jetson-uefi-net-smoke
test-jetson-uefi-net-smoke:
	@out="$$(bash scripts/tests/test-jetson-uefi-net-smoke.sh 2>&1)" || { echo "$$out"; exit 1; }
test: test-jetson-uefi-net-smoke

# #1339: slm-xload.py keeps the bytes after each reply it waits for, so
# `done`, `loaded` and the prompt arriving in one recv() do not hang it.
.PHONY: test-slm-xload
test-slm-xload:
	@out="$$(python3 scripts/tests/test-slm-xload.py 2>&1)" || { echo "$$out"; exit 1; }
test: test-slm-xload

# Host test for scripts/jetson-uefi-loop.sh (#1311): unattended UEFI boot
# loops on a board whose power-on default is SD Linux, via a counted
# BootNext boot hook (stubbed efibootmgr/systemctl, no board).
.PHONY: test-jetson-uefi-loop
test-jetson-uefi-loop:
	@out="$$(bash scripts/tests/test-jetson-uefi-loop.sh 2>&1)" || { echo "$$out"; exit 1; }
test: test-jetson-uefi-loop

# Host test for scripts/fetch-slm.sh (#1398): every model has a SHA256 pin, a
# mismatched download exits 5 and leaves nothing, an unset pin is refused
# before the download (stub curl, no network).
.PHONY: test-fetch-slm
test-fetch-slm:
	@out="$$(bash scripts/tests/test-fetch-slm.sh 2>&1)" || { echo "$$out"; exit 1; }
test: test-fetch-slm

# #1104: every Rust runtime lock is a sync::RtLock (IRQ-saving, try-lock or
# yielding, with lockdep); any other spin lock in runtime/src needs an entry
# with its reason in scripts/rust-lock-allowlist.txt. Its own dependency line
# so the main `test:` line stays as is.
.PHONY: check-rust-locks
check-rust-locks: $(SELFTEST_STAMP_DIR)/check-rust-locks.pass
	@python3 scripts/check-rust-locks.py
	$(call selftest_note,check-rust-locks)
test: check-rust-locks

.PHONY: check-cpu-cache-maint
check-cpu-cache-maint: $(SELFTEST_STAMP_DIR)/check-cpu-cache-maint.pass
	@python3 scripts/check-cpu-cache-maint.py
	$(call selftest_note,check-cpu-cache-maint)

# #1367: the production build of spin_trylock() is strong on ARM64 (the
# STXR failure branch retries the LDAXR; no test hook). The boot test runs
# the boot-test build of the same instruction sequence.
.PHONY: check-trylock-strong
check-trylock-strong: $(SELFTEST_STAMP_DIR)/check-trylock-strong.pass
	@bash scripts/check-trylock-strong.sh
	$(call selftest_note,check-trylock-strong)

# #1235: the Jetson cam_i2c cold bring-up runs after bpmp_init, UEFI only;
# its sequence goes through the ops table the QEMU mock tests use, and
# imx219_power_on brings the bus up through tegra_i2c_cam_bring_up().
.PHONY: check-cam-i2c-cold-order
check-cam-i2c-cold-order: $(SELFTEST_STAMP_DIR)/check-cam-i2c-cold-order.pass
	@python3 scripts/check-cam-i2c-cold-order.py kernel/src/main.c --cold kernel/drivers/i2c/i2c_tegra_cold.c --imx219 kernel/drivers/camera/imx219.c
	$(call selftest_note,check-cam-i2c-cold-order)

# #1252: Jetson boots UEFI-direct only; kernel_main refuses any other
# entry right after uart_init(), before dtb_parse and every init stage.
.PHONY: check-jetson-entry-order
check-jetson-entry-order: $(SELFTEST_STAMP_DIR)/check-jetson-entry-order.pass
	@python3 scripts/check-jetson-entry-order.py kernel/src/main.c
	$(call selftest_note,check-jetson-entry-order)

# #1235: every IMX219 sensor-state change reaches the capture session
# through the register funnel, under the session lock, so a capture
# after a stream-off restarts streaming.
.PHONY: check-imx219-session
check-imx219-session: $(SELFTEST_STAMP_DIR)/check-imx219-session.pass
	@python3 scripts/check-imx219-session.py
	$(call selftest_note,check-imx219-session)

# #25: every PCIe C8 / RJ45 access goes through the power guard
# (pcie_c8_guard.h); no source outside the guarded drivers names a C8
# window. Its own dependency line so the main `test:` line stays as is.
.PHONY: check-c8-guard
check-c8-guard: $(SELFTEST_STAMP_DIR)/check-c8-guard.pass
	@python3 scripts/check-c8-guard.py
	$(call selftest_note,check-c8-guard)

test: check-c8-guard

# #25: PCIe C8 (RJ45 RTL8168) cold bring-up order on UEFI-direct boots:
# vpcie3v3 and REFCLK before PERST# release, power before C8 MMIO, the
# boot hook after bpmp_init and UEFI-only. --strict: a missing cold file
# or hook is a failure, not "pending".
.PHONY: check-pcie-c8-cold-order
check-pcie-c8-cold-order: $(SELFTEST_STAMP_DIR)/check-pcie-c8-cold-order.pass
	@python3 scripts/check-pcie-c8-cold-order.py --strict
	$(call selftest_note,check-pcie-c8-cold-order)

# #25: call sites the QEMU tests cannot reach: the UEFI stub re-checks
# the caches-on prerelocation on the final (post-EBS) memory map, and
# lwIP's tcp_in.c drops PAWS-failing segments with an ACK.
.PHONY: check-nic25-wiring
check-nic25-wiring: $(SELFTEST_STAMP_DIR)/check-nic25-wiring.pass
	@python3 scripts/check-nic25-wiring.py
	$(call selftest_note,check-nic25-wiring)

# #1544: the SLM decoder's NEON loops in the built ARM64 test kernel have real
# vector loads and no byte loads, stack accesses or calls. Another image:
# python3 scripts/check-neon-kernels.py <slmos.elf>.
.PHONY: check-neon-kernels
check-neon-kernels: $(SELFTEST_STAMP_DIR)/check-neon-kernels.pass kernel-test
	@python3 scripts/check-neon-kernels.py $(KERNEL_TEST_ELF)
	$(call selftest_note,check-neon-kernels)
ifneq ($(PLATFORM),X86_64)
test: check-neon-kernels
endif

# #1673: the self-test only. The checker itself runs in every USER_BENCH=ON
# build, on the linked image (CMakeLists.txt).
.PHONY: check-ubench-code
check-ubench-code: $(SELFTEST_STAMP_DIR)/check-ubench-code.pass
	$(call selftest_note,check-ubench-code)
test: check-ubench-code

.PHONY: test
test: check-deploy-configs check-preempt-config check-build-signatures check-gpu-shell-lock check-gpu-lock-print check-emc-rate-path check-cpu-cache-maint check-trylock-strong check-cam-i2c-cold-order check-jetson-entry-order check-imx219-session check-pcie-c8-cold-order check-nic25-wiring test-ensure-oplib-shaders kernel-test $(SDHCI_TEST_IMG)
	@echo "Running kernel tests..."
	@rm -f $(TEST_OUTPUT)
	@# The verdict (scripts/test-verdict.sh, both platforms) needs QEMU's pass
	@# exit code (x86-64 1, ARM64 0) and the suite's "[PASS] All test suites
	@# passed!" line: QEMU exits 1 when it cannot start and 0 when the guest
	@# powers off (#1616 review; make test-verdict tests it).
ifeq ($(PLATFORM),X86_64)
	@# x86-64: create GRUB ISO and use isa-debug-exit for test termination
	@mkdir -p $(KERNEL_TEST_BUILD_DIR)/iso/boot/grub
	@cp $(KERNEL_TEST_ELF) $(KERNEL_TEST_BUILD_DIR)/iso/boot/kernel.elf
	@echo 'set timeout=0' > $(KERNEL_TEST_BUILD_DIR)/iso/boot/grub/grub.cfg
	@echo 'set default=0' >> $(KERNEL_TEST_BUILD_DIR)/iso/boot/grub/grub.cfg
	@echo 'menuentry "SLM-OS Tests" { multiboot2 /boot/kernel.elf; boot; }' >> $(KERNEL_TEST_BUILD_DIR)/iso/boot/grub/grub.cfg
	@grub-mkrescue -o $(KERNEL_TEST_ISO) $(KERNEL_TEST_BUILD_DIR)/iso 2>/dev/null
	@$(QEMU_SLOT); \
	$(QEMU_GUARD) timeout $(TEST_TIMEOUT) $(QEMU) \
		-machine $(QEMU_MACHINE) \
		-cpu $(QEMU_CPU) \
		-smp cores=$(QEMU_CORES) \
		-m $(QEMU_TEST_MEMORY) \
		-nographic \
		$(QEMU_ACCEL) \
		$(QEMU_TEST_NET) \
		-device isa-debug-exit,iobase=0x501,iosize=2 \
		-cdrom $(KERNEL_TEST_ISO) \
		< /dev/null \
		> $(TEST_OUTPUT) 2>&1; \
	bash scripts/test-verdict.sh $$? 1 $(TEST_OUTPUT) $(TEST_TIMEOUT)
else
	@$(QEMU_SLOT); \
	$(QEMU_GUARD) timeout $(TEST_TIMEOUT) $(QEMU) \
		-machine $(QEMU_MACHINE) \
		-cpu $(QEMU_CPU) \
		-smp cores=$(QEMU_CORES) \
		-m $(QEMU_TEST_MEMORY) \
		-nographic \
		$(QEMU_TEST_NET) \
		$(QEMU_PCIE_TEST) \
		-semihosting \
		-kernel $(KERNEL_TEST_ELF) \
		< /dev/null \
		> $(TEST_OUTPUT) 2>&1; \
	bash scripts/test-verdict.sh $$? 0 $(TEST_OUTPUT) $(TEST_TIMEOUT)
ifeq ($(PLATFORM)$(filter ON,$(STEAL_RACES)),QEMU_VIRT)
	@# A recipe line, not a prerequisite: it builds a production kernel, which
	@# shares runtime/target with the test kernel, so it runs after that build.
	@$(MAKE) --no-print-directory test-files-persist
endif
endif

# Cross-CPU wake tests that `make test` cannot run (#1396, docs/testing.md
# "Cross-CPU Wake Tests"), QEMU ARM64 or PLATFORM=X86_64, test kernels in
# their own build directories:
#   forced  real time. Both: SWITCH_WINDOW_TEST=ON, a wake forced into the
#           switch window of a CPU going idle, by another CPU and by that
#           CPU itself (#1558); RACE_INJECT=ON, a waker killed before it
#           queues the task it woke (#1772). ARM64 also: the
#           wake forced into the idle loop's pre-WFI window, the spawned-task
#           id and the test release of a task already picked.
#   icount  ARM64 only, XWAKE_STRICT=ON, -icount virtual time: the idle and
#           ping-pong wake tests with no slow wake allowed. Not on x86-64:
#           there wakes take 1 to 4 ms of virtual time with no tick on the
#           target, so a strict latency bound does not mean a lost wake.
#   apstart x86-64 only, AP_NO_BOOT_TICK=ON (#1550): the APs enter the
#           scheduler with no tick pending; each must do it under its own id.
# A test that fails, never runs or is ignored fails the target.
SCHED_WAKE_FORCED_OPTS  := SWITCH_WINDOW_TEST=ON RACE_INJECT=ON
ifeq ($(PLATFORM),X86_64)
SCHED_WAKE_FORCED_TESTS := test_wake_in_switch_window,test_tick_wake_in_own_switch_window,test_irq_wake_in_own_switch_window,test_kill_waker_of_sleeper,test_kill_waker_of_mutex_waiter,test_caller_killed_while_it_wakes_a_worker
else
SCHED_WAKE_FORCED_TESTS := test_wake_in_switch_window,test_tick_wake_in_own_switch_window,test_irq_wake_in_own_switch_window,test_wake_in_idle_pre_wfi_window,test_spawn_returns_id_of_finished_task,test_release_of_picked_task,test_kill_waker_of_sleeper,test_kill_waker_of_mutex_waiter,test_caller_killed_while_it_wakes_a_worker
endif
SCHED_WAKE_APSTART_TESTS := test_ap_scheduler_start_own_cpu,test_ap_pending_boot_tick_does_not_switch
SCHED_WAKE_ICOUNT_TESTS := test_wake_of_idle_cpu_is_well_under_a_tick,test_wake_ping_pong_between_secondaries
SCHED_WAKE_REPEAT ?= 5
SCHED_WAKE_TIMEOUT ?= 300

.PHONY: test-sched-wake
test-sched-wake:
ifneq ($(filter RASPI5 JETSON_ORIN_NANO,$(PLATFORM)),)
	@echo "test-sched-wake runs in QEMU only (PLATFORM=QEMU_VIRT or X86_64)"; exit 1
else
	@$(MAKE) --no-print-directory _sched-wake-run SW_NAME=forced \
	    KERNEL_TEST_BUILD_DIR=$(BUILD_DIR)/kernel-test-wake-forced $(SCHED_WAKE_FORCED_OPTS) \
	    TEST_FILTER=$(SCHED_WAKE_FORCED_TESTS) TEST_REPEAT=$(SCHED_WAKE_REPEAT)
ifneq ($(PLATFORM),X86_64)
	@$(MAKE) --no-print-directory _sched-wake-run SW_NAME=icount \
	    SW_QEMU_ARGS="-icount shift=0,sleep=off" \
	    KERNEL_TEST_BUILD_DIR=$(BUILD_DIR)/kernel-test-wake-icount XWAKE_STRICT=ON \
	    TEST_FILTER=$(SCHED_WAKE_ICOUNT_TESTS) TEST_REPEAT=1
else
	@$(MAKE) --no-print-directory _sched-wake-run SW_NAME=apstart \
	    KERNEL_TEST_BUILD_DIR=$(BUILD_DIR)/kernel-test-apstart AP_NO_BOOT_TICK=ON \
	    TEST_FILTER=$(SCHED_WAKE_APSTART_TESTS) TEST_REPEAT=1
endif
endif

# Fault dumps with real faults (docs/testing.md "Fault Dumps"), QEMU ARM64 or
# PLATFORM=X86_64, in a FAULT_DUMP_SELFTEST=ON test kernel of its own:
#   nested  a fault and a panic() inside a dump (#1866)
#   two     ARM64 only: two dumps at once, and a dump whose CPU stops
# Each stops CPUs 1 to 3 for good, so each is a boot.
FAULT_DUMP_TESTS_TWO := test_fault_dump_two_cpus_concurrent,test_fault_dump_holder_stops_console_continues

.PHONY: test-fault-dump
test-fault-dump:
ifneq ($(filter RASPI5 JETSON_ORIN_NANO,$(PLATFORM)),)
	@echo "test-fault-dump runs in QEMU only (PLATFORM=QEMU_VIRT or X86_64)"; exit 1
else
	@$(MAKE) --no-print-directory _sched-wake-run SW_TARGET=test-fault-dump SW_NAME=fault-nested \
	    KERNEL_TEST_BUILD_DIR=$(BUILD_DIR)/kernel-test-fault-dump FAULT_DUMP_SELFTEST=ON \
	    TEST_FILTER=test_fault_dump_nested_halts_with_one_line TEST_REPEAT=1
	@python3 scripts/check-nested-dump-log.py \
	    $(BUILD_DIR)/sched-wake-fault-nested$(if $(filter X86_64,$(PLATFORM)),-x86_64).log
ifneq ($(PLATFORM),X86_64)
	@$(MAKE) --no-print-directory _sched-wake-run SW_TARGET=test-fault-dump SW_NAME=fault-two \
	    KERNEL_TEST_BUILD_DIR=$(BUILD_DIR)/kernel-test-fault-dump FAULT_DUMP_SELFTEST=ON \
	    TEST_FILTER=$(FAULT_DUMP_TESTS_TWO) TEST_REPEAT=1
endif
endif

.PHONY: _sched-wake-run
_sched-wake-run: SW_LOG = $(BUILD_DIR)/sched-wake-$(SW_NAME)$(SW_SUFFIX).log
ifeq ($(PLATFORM),X86_64)
# isa-debug-exit: exit status 1 is "all tests passed".
_sched-wake-run: SW_SUFFIX := -x86_64
_sched-wake-run: SW_BOOT = -device isa-debug-exit,iobase=0x501,iosize=2 -cdrom $(KERNEL_TEST_ISO)
_sched-wake-run: SW_RC_OK := 1
else
_sched-wake-run: SW_BOOT = -semihosting -kernel $(KERNEL_TEST_ELF)
_sched-wake-run: SW_RC_OK := 0
endif
# -nic none: the tests use no network, and QEMU's default NIC needs an option
# ROM (package ipxe-qemu) that a CI runner may not have.
_sched-wake-run: kernel-test
ifeq ($(PLATFORM),X86_64)
	@mkdir -p $(KERNEL_TEST_BUILD_DIR)/iso/boot/grub
	@cp $(KERNEL_TEST_ELF) $(KERNEL_TEST_BUILD_DIR)/iso/boot/kernel.elf
	@printf 'set timeout=0\nset default=0\nmenuentry "SLM-OS Tests" { multiboot2 /boot/kernel.elf; boot; }\n' \
	    > $(KERNEL_TEST_BUILD_DIR)/iso/boot/grub/grub.cfg
	@grub-mkrescue -o $(KERNEL_TEST_ISO) $(KERNEL_TEST_BUILD_DIR)/iso 2>/dev/null
endif
	@$(QEMU_SLOT); \
	$(QEMU_GUARD) timeout $(SCHED_WAKE_TIMEOUT) $(QEMU) \
		-machine $(QEMU_MACHINE) -cpu $(QEMU_CPU) -smp cores=$(QEMU_CORES) \
		-m $(QEMU_TEST_MEMORY) -nographic \
		$(QEMU_ACCEL_SW) -nic none $(SW_QEMU_ARGS) \
		$(SW_BOOT) < /dev/null > $(SW_LOG) 2>&1; rc=$$?; \
	grep -a "picked-release\|xwake-grade\|xwake-prewfi cpu\|xwake-window cpu\|xwake-own\|xwake-pp-slow\|xwake-spawn\|x86-memmap\|x86-highbar\|\[AP-START\]\|fault_dump selftest\]\|\[PDW\] violation\|\[FILTER\] \[" $(SW_LOG); \
	if [ $$rc -ne $(SW_RC_OK) ] || ! grep -aq "\[FILTER\] \[PASS\]" $(SW_LOG) || \
	   grep -aq "\[FILTER\].*\(\[FAIL\]\|ignored=[1-9]\)" $(SW_LOG); then \
		echo "[FAIL] $(or $(SW_TARGET),test-sched-wake) $(SW_NAME) (qemu rc=$$rc, $(SW_LOG))"; exit 1; \
	fi; \
	echo "[PASS] $(or $(SW_TARGET),test-sched-wake) $(SW_NAME) ($(SW_LOG))"

# #1553, #1574: the page allocator must hold only usable RAM, and refuse a free
# of anything else. Boots the memory-map tests alone in two guests with a hole
# between the kernel and the end of RAM:
#   split  1 GB, of which 512 MB sits above the 4 GB device window
#          (max-ram-below-4g); needs no more host memory than `make test`
#   8g     8 GB, the usual PC layout (2 GB below the window, 6 GB above).
#          The guest touches little of it, so the usual MemoryMax holds.
#   highbar the split guest with two devices whose 64-bit BARs the firmware
#          puts above the identity map (#1564): virtio-net, which must get a
#          DHCP lease, and a 2 GB shared-memory BAR, written and read back.
# Fails when a test fails or is ignored, or when a guest does not get as far as
# running it.
# An unfiltered `make test PLATFORM=X86_64` runs it first: its own guest is the
# plain 1 GB one, which has no such hole, so there the test cannot fail.
X86_MEMMAP_TESTS := test_pmm_free_memory_is_usable_ram,test_free_in_memory_hole_rejected
X86_HIGHBAR_TESTS := test_vmm_map_region_high,test_vmm_map_region_refuses,test_net_init_live,test_net_dhcp_binds,test_net_pci_high_bar_mapped,test_pci_map_large_high_bar
# romfile= : no option ROM, which a CI runner may not have installed.
X86_HIGHBAR_QEMU := -device virtio-net-pci,netdev=net0,romfile= -netdev user,id=net0 \
    -object memory-backend-ram,id=shm0,size=2G,share=on -device ivshmem-plain,memdev=shm0
X86_MEMMAP_TIMEOUT ?= 120

.PHONY: test-x86-memmap
test-x86-memmap:
ifneq ($(PLATFORM),X86_64)
	@echo "test-x86-memmap requires PLATFORM=X86_64 (got $(PLATFORM))"; exit 1
else
	@rc=0; \
	$(MAKE) --no-print-directory _sched-wake-run SW_TARGET=test-x86-memmap SW_NAME=memmap-split \
	    KERNEL_TEST_BUILD_DIR=$(BUILD_DIR)/kernel-test-memmap \
	    QEMU_MACHINE=q35,max-ram-below-4g=512M SCHED_WAKE_TIMEOUT=$(X86_MEMMAP_TIMEOUT) \
	    TEST_FILTER=$(X86_MEMMAP_TESTS) TEST_REPEAT=1 || rc=1; \
	$(MAKE) --no-print-directory _sched-wake-run SW_TARGET=test-x86-memmap SW_NAME=memmap-8g \
	    KERNEL_TEST_BUILD_DIR=$(BUILD_DIR)/kernel-test-memmap \
	    QEMU_TEST_MEMORY=8G SCHED_WAKE_TIMEOUT=$(X86_MEMMAP_TIMEOUT) \
	    TEST_FILTER=$(X86_MEMMAP_TESTS) TEST_REPEAT=1 || rc=1; \
	$(MAKE) --no-print-directory _sched-wake-run SW_TARGET=test-x86-memmap SW_NAME=highbar \
	    KERNEL_TEST_BUILD_DIR=$(BUILD_DIR)/kernel-test-highbar \
	    QEMU_MACHINE=q35,max-ram-below-4g=512M SCHED_WAKE_TIMEOUT=$(X86_MEMMAP_TIMEOUT) \
	    SW_QEMU_ARGS="$(X86_HIGHBAR_QEMU)" \
	    TEST_FILTER=$(X86_HIGHBAR_TESTS) TEST_REPEAT=1 || rc=1; \
	exit $$rc

ifeq ($(TEST_FILTER),)
test: test-x86-memmap
endif
endif

# #1551: a file in /mnt/files survives a restart when the board has an SD
# card, and sync, shutdown and reboot save open ones (#1561). Boots a
# production kernel six times with one FAT32 card image
# (scripts/test-files-persist.sh); the boot-test kernel has no shell and its
# suites rewrite the card. Own build directory, so build/kernel keeps the
# platform it was built for. QEMU ARM64 only: the x86-64 build has no SD
# card driver. The last step of `make test` there; needs mtools.
FILES_PERSIST_BUILD_DIR := $(BUILD_DIR)/kernel-files-persist
FILES_PERSIST_TIMEOUT ?= 120

.PHONY: test-files-persist
test-files-persist:
ifneq ($(PLATFORM),QEMU_VIRT)
	@echo "test-files-persist runs on PLATFORM=QEMU_VIRT only"; exit 1
else
	@$(MAKE) --no-print-directory kernel KERNEL_BUILD_DIR=$(FILES_PERSIST_BUILD_DIR)
	@$(QEMU_SLOT); \
	QEMU_GUARD="$(QEMU_GUARD)" bash scripts/test-files-persist.sh \
	    $(FILES_PERSIST_BUILD_DIR)/slmos.elf $(FILES_PERSIST_TIMEOUT)
endif

# #1262/#1505/#1512 forcing tests (scheduler-correctness gauntlet S4,
# docs/scheduler.md "#1262: the #1505 misread, then a reused slot"): the
# test kernel built with RACE_INJECT=ON WORK_STEALING=ON SWO_DIAG=ON and
# only the five task_current() / sleep-queue tests, TASK_CURRENT_RI_REPEAT runs each (default 20), run
# under the usual QEMU guards. In the default suite (RACE_INJECT=OFF) the
# tcm test is a smoke test only: nothing holds the window open. ARM64 only
# (test_scheduler.c is not built on x86-64). It reconfigures
# build/kernel-test; the next make test reconfigures it back. The verdict is
# make test's (scripts/test-verdict.sh, #1629); an ignored test fails too.
.PHONY: test-task-current-ri
TASK_CURRENT_RI_REPEAT ?= 20
TASK_CURRENT_RI_TIMEOUT := 900
TASK_CURRENT_RI_LOG = $(BUILD_DIR)/test-task-current-ri.log
TASK_CURRENT_RI_TESTS = test_task_current_after_tick_and_migration,test_wake_during_switch_out_tc_forced,test_wake_during_switch_out_tc_witness,test_sleep_queue_slot_reuse_after_misread,test_wake_in_flight_skips_exited_task
test-task-current-ri:
ifeq ($(PLATFORM),X86_64)
	@echo "test-task-current-ri: ARM64 only (test_scheduler.c is not built on x86-64)"; exit 1
else
	$(MAKE) kernel-test RACE_INJECT=ON WORK_STEALING=ON SWO_DIAG=ON \
		TEST_FILTER=$(TASK_CURRENT_RI_TESTS) TEST_REPEAT=$(TASK_CURRENT_RI_REPEAT)
	@$(QEMU_GUARD) timeout $(TASK_CURRENT_RI_TIMEOUT) $(QEMU) \
		-machine $(QEMU_MACHINE) \
		-cpu $(QEMU_CPU) \
		-smp cores=$(QEMU_CORES) \
		-m $(QEMU_TEST_MEMORY) \
		-nographic \
		-semihosting \
		-kernel $(KERNEL_TEST_ELF) \
		< /dev/null \
		> $(TASK_CURRENT_RI_LOG) 2>&1; rc=$$?; \
	grep -aF "[FILTER] [" $(TASK_CURRENT_RI_LOG); \
	bash scripts/test-verdict.sh $$rc 0 $(TASK_CURRENT_RI_LOG) $(TASK_CURRENT_RI_TIMEOUT)
	@# An ignored test leaves the suite's all-passed line in place.
	@if grep -aq "\[FILTER\].*ignored=[1-9]" $(TASK_CURRENT_RI_LOG); then \
		echo "FAILED - ignored tests, see $(TASK_CURRENT_RI_LOG)"; exit 1; \
	fi
endif

# Smoke-test the #392 Scope B fallback path. Forces the preferred
# truncate to fail by requesting an absurd size, removes any cached
# image so the recipe re-runs from scratch, and asserts:
#   1. all tests still pass on the fallback image, and
#   2. the SDHCI driver actually picked the SDSC code path
#      (`card type = SDSC` appears in the test output).
# Without this target a regression that broke the elif branch would
# only surface on tmpfs/FAT32 build hosts.
.PHONY: test-sdhci-fallback
test-sdhci-fallback:
	@echo "Forcing #392 Scope B fallback: SDHCI_TEST_IMG_SIZE=99999P"
	@rm -f $(SDHCI_TEST_IMG)
	@$(MAKE) test SDHCI_TEST_IMG_SIZE=99999P
	@if grep -F "card type = SDSC" $(TEST_OUTPUT) > /dev/null 2>&1; then \
		echo "[OK] Fallback path exercised SDSC code path."; \
	else \
		echo "[FAIL] Fallback ran but SDSC log line missing — check test-output.log"; \
		exit 1; \
	fi

# ============================================================================
# Utility targets
# ============================================================================

.PHONY: info
info:
	@echo "SLM-OS Build Information"
	@echo "========================"
	@echo "Platform:       $(PLATFORM)"
	@echo "Build type:     $(BUILD_TYPE)"
	@echo "Kernel ELF:     $(KERNEL_ELF)"
	@echo "Kernel binary:  $(KERNEL_BIN)"
	@echo "QEMU machine:   $(QEMU_MACHINE)"
	@echo "QEMU CPU:       $(QEMU_CPU)"
	@echo "QEMU accel:     $(if $(QEMU_ACCEL),$(X86_ACCEL),tcg)"
	@echo "QEMU memory:    $(QEMU_MEMORY)"
	@echo "QEMU cores:     $(QEMU_CORES)"

# Exits 1, naming what is missing, when a required tool is not on PATH
# (#1484); optional tools are [WARN] lines. The list is in the script.
.PHONY: check-tools
check-tools:
	@bash scripts/check-tools.sh $(PLATFORM) $(QEMU)

# Self-test of check-tools.sh against stub PATHs (in make test).
$(eval $(call checker_selftest,check-tools,scripts/tests/test-check-tools.sh,\
    scripts/check-tools.sh))
.PHONY: test-check-tools
test-check-tools: $(SELFTEST_STAMP_DIR)/check-tools.pass
	$(call selftest_note,check-tools)
test: test-check-tools

# #1483: a script that calls an admin-only slm.* binding is shown as
# `lua-admin`, never `lua`, in its usage line, kernel help text and the docs.
# SLM-OS's deploy skill is still its own, not labctl's generic one
# (labctl's installer replaced it once, Embedded-Lab-Control#106).
$(eval $(call checker_selftest,check-deploy-skill,scripts/tests/test-check-deploy-skill.sh,\
    scripts/check-deploy-skill.py .claude/skills/deploy-and-test/SKILL.md))
.PHONY: check-deploy-skill
check-deploy-skill: $(SELFTEST_STAMP_DIR)/check-deploy-skill.pass
	@python3 scripts/check-deploy-skill.py
	$(call selftest_note,check-deploy-skill)
test: check-deploy-skill

$(eval $(call checker_selftest,check-lua-admin-usage,scripts/tests/test-check-lua-admin-usage.sh,\
    scripts/check-lua-admin-usage.py))
.PHONY: check-lua-admin-usage
check-lua-admin-usage: $(SELFTEST_STAMP_DIR)/check-lua-admin-usage.pass
	@python3 scripts/check-lua-admin-usage.py
	$(call selftest_note,check-lua-admin-usage)
test: check-lua-admin-usage

# #1559: wolfCrypt (the SSH daemon's crypto) is built with its timing and
# side-channel hardening: no WC_NO_HARDEN, AES with WOLFSSL_AES_TOUCH_LINES
# on 64-byte lines, the harden options defined, the DRBG seeded from
# rng_get_bytes. Compiles kernel/lib/wolfcrypt/slmos_harden.h the way
# libwolfcrypt does (a NET_SSHD=ON build compiles it too), so every
# `make test` checks it without building a NET_SSHD image. A NET_SSHD=ON
# link also runs the script's --elf table-alignment check (CMakeLists.txt).
$(eval $(call checker_selftest,check-wolfcrypt-harden,scripts/tests/test-check-wolfcrypt-harden.sh,\
    scripts/check-wolfcrypt-harden.sh kernel/lib/wolfcrypt/slmos_harden.h \
    kernel/lib/wolfcrypt/src/slmos_harden_check.c kernel/lib/wolfcrypt/user_settings.h \
    kernel/lib/wolfcrypt/include/wolfssl/wolfcrypt/settings.h,\
    aarch64-none-elf-gcc aarch64-none-elf-nm))
.PHONY: check-wolfcrypt-harden
check-wolfcrypt-harden: $(SELFTEST_STAMP_DIR)/check-wolfcrypt-harden.pass
	@bash scripts/check-wolfcrypt-harden.sh
	$(call selftest_note,check-wolfcrypt-harden)
test: check-wolfcrypt-harden

# #1559: scripts/ssh-handshake-time.sh (SSH login timing on the boards)
# against stub ssh and sshpass: phases, median, host-key checks, no prompt.
.PHONY: test-ssh-handshake-time
test-ssh-handshake-time:
	@out="$$(bash scripts/tests/test-ssh-handshake-time.sh 2>&1)" || { echo "$$out"; exit 1; }
test: test-ssh-handshake-time

.PHONY: help
help:
	@echo "SLM-OS Build System"
	@echo "==================="
	@echo ""
	@echo "Usage: make [target] [PLATFORM=QEMU_VIRT|JETSON_ORIN_NANO|RASPI5] [BUILD_TYPE=Debug|Release]"
	@echo ""
	@echo "Build targets:"
	@echo "  all            Build kernel and runtime (default)"
	@echo "  kernel         Build C kernel only"
	@echo "  kernel-test    Build test kernel (with ENABLE_BOOT_TESTS)"
	@echo "  runtime        Build Rust runtime only"
	@echo ""
	@echo "Clean targets:"
	@echo "  clean          Clean all build artifacts"
	@echo "  kernel-clean   Clean kernel build only"
	@echo "  kernel-test-clean Clean test kernel build only"
	@echo "  runtime-clean  Clean runtime build only"
	@echo ""
	@echo "Rebuild targets:"
	@echo "  rebuild        Clean and rebuild everything"
	@echo "  kernel-rebuild Clean and rebuild kernel"
	@echo "  runtime-rebuild Clean and rebuild runtime"
	@echo ""
	@echo "Run targets:"
	@echo "  run            Run kernel in QEMU (same as shell)"
	@echo "  shell          Run kernel in QEMU (interactive shell)"
	@echo "  debug          Run kernel in QEMU with GDB server (terminal 1)"
	@echo "  gdb            Connect GDB to running QEMU (terminal 2)"
	@echo ""
	@echo "Test targets:"
	@echo "  test           Run all tests in QEMU (exits on completion)"
	@echo ""
	@echo "Jetson GPU targets (cross-build):"
	@echo "  oplib-shaders         Build every *_shader.sass and the SLM op table (requires CUDA Toolkit)"
	@echo "  test-oplib-shaders    Test oplib-shaders; real toolkit run when nvcc is present"
	@echo "  jetson-real-golden    Jetson image with the real-model golden for \`slm golden\` (#1165)"
	@echo "  slm-real-golden-host  The real-model golden on the host (needs the 1.1 GB GGUF)"
	@echo "  test-gqa-emu          HMMA GQA kernel lane by lane on the host, plus mutants (GQA_EMU_ARGS=--quick)"
	@echo "  test-mm-bs16-emu      16-row prefill matmuls the same way (MM_BS16_EMU_ARGS=--full)"
	@echo "  test-mm-pf-emu        Matmuls of a 256-row prompt step the same way"
	@echo ""
	@echo "Utility targets:"
	@echo "  info           Show build configuration"
	@echo "  test-build-order  Check each kernel configures after the Rust build under -j"
	@echo "  check-braces   Check braces on changed C lines with clang-tidy"
	@echo "  test-check-braces  Test the brace check itself (host only)"
	@echo "  check-tools    Verify required tools are installed"
	@echo "  help           Show this help message"
	@echo ""
	@echo "Examples:"
	@echo "  make                    Build everything (Release, the default)"
	@echo "  make BUILD_TYPE=Debug   Build everything (Debug)"
	@echo "  make shell              Build and run interactive shell"
	@echo "  make test               Run all tests"
	@echo "  make test PLATFORM=X86_64 X86_ACCEL=kvm  Run the x86-64 tests with KVM (default: tcg)"
	@echo "  make debug              Start QEMU with GDB server"
	@echo "  make gdb                Connect to QEMU (run in 2nd terminal)"
