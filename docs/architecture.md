# SLM-OS Architecture

Overview of the system as it stands on `main` on 7 December 2026 (checked
against commit `f9fb29b2`). This page names the parts and how they connect,
and links to the subsystem documents for the detail. Decisions and their
reasons are in the ADRs (`docs/adr/README.md`); measured results are in
`docs/results.md`. Every source and document path below exists on `main` at
`f9fb29b2`; issue, PR and commit numbers point at the change that
established the behaviour described.

---

## Overview

SLM-OS is a bare-metal operating system written in C (kernel, drivers,
shell) and `no_std` Rust (inference and policy runtime). It boots on four
platforms, runs a preemptive SMP scheduler with work stealing, and treats
the scheduling and eviction policies as swappable modules, several of them
learned models. It runs small language models from GGUF files on the CPU
and, on the Jetson Orin Nano, as one GPU command stream on an Ampere GPU
that SLM-OS brings up itself.

**Measured results** (`docs/results.md`, campaign of 2026-12-06/07 at
`602a5e55`, jetson-nano-1 and pi-5-2; the GPU speeds are from jetson-nano-2,
2026-12-24, at `429a2dac3`). On the Jetson, the GPU program decodes
Qwen2.5-1.5B Q4_K_M at 62.58 tok/s and Llama-3.2-1B at 80.15 after a short
prompt, 39 % and 19 % faster than llama.cpp CUDA under JetPack 6.2.1 on the same
board at identical clocks, and it keeps 34-35 % and 19-20 % over llama.cpp and
Ollama after 2048 tokens. Its first token comes 7 to 32 % earlier than llama.cpp's at
all 22 prompt lengths measured on Qwen and at 19 of 22 on Llama (two boots per side); at 66 and 80 tokens
Llama's comes 6 and 5 % later, because a prompt just past a multiple of 64 tokens is
computed as if it filled the next 64. Its energy per token,
from the same boots at the wall plug, is 16.1 % (Qwen) and 9.1 % (Llama) below
llama.cpp's, or 15.5 % and 8.2 % against an earlier set of Linux boots of that day, most of
them before an unexplained rise in power that was seen under Linux only. The CPU forward pass
can use several CPUs since #1170; the Pi 5 default is three. On the Pi 5 with SmolLM2-135M and one to
four threads its first token takes 1.65 to 3.27 times as long as llama.cpp's and a token costs 12 to 15 % more
energy. Decode is 2.6 to 2.9 %, 2.2 % and 0.8 to 1.4 % slower with one to three threads, too little to be
shown as a difference, and 4.1 to 4.2 % faster with four
([five boots per side under an active cooler](results.md#smollm2-135m-on-the-pi-5-against-llamacpp)). SLM-OS reaches its
shell 39.1 s after power-on on the Jetson (JetPack: 52.6 s to `login:`, from
an SD card) and 13.65 s on the Pi 5. With the clock governor (#39) lowering its clocks, it idles at 6.6 W at the wall
plug, 1.2 W below Linux in the board's default 25W mode, and on Qwen uses 12-13 %
less energy per token than llama.cpp and Ollama in that mode too (jetson-nano-1,
2026-12-23 UTC, at `af7d7d1a`). On the Pi 5
it idles 0.3 W higher than Pi OS (2026-12-15).

```
┌──────────────────────────────────────────────────────────────────────┐
│  Shell (UART, telnet, SSH)            Lua scripts      EL0 ELF tasks │
├──────────────────────────────────────────────────────────────────────┤
│  Rust runtime (runtime/, staticlib slm-runtime)                      │
│  SLM: GGUF, tokenizer, forward pass, sessions   ONNX loader + engine │
│  Eviction policies   Model memory   Message router   Components      │
├────────────────────────── C/Rust FFI ────────────────────────────────┤
│  C kernel (kernel/)                                                  │
│  PMM/VMM  Scheduler + policies  SMP  IPC  VFS/littlefs/FAT  lwIP     │
│  GPU HAL + GA10B driver   Hailo-8L driver  USB/xHCI   BPMP   Camera  │
├──────────────────────────────────────────────────────────────────────┤
│  QEMU_VIRT        RASPI5           JETSON_ORIN_NANO        X86_64    │
│  Cortex-A76       Cortex-A76       Cortex-A78AE            x86-64    │
│  EL1              EL2 + VHE        EL2 + VHE               long mode │
└──────────────────────────────────────────────────────────────────────┘
```

---

## Platforms

The platform is chosen at build time (`PLATFORM` in `Makefile` and
`CMakeLists.txt`: `QEMU_VIRT`, `RASPI5`, `JETSON_ORIN_NANO`, `X86_64`).
Each has its own linker script in `kernel/`; `cmake/` has two toolchain
files, `toolchain-aarch64-none-elf.cmake` (shared by the three ARM64
platforms) and `toolchain-x86_64-none-elf.cmake`. Per-platform defaults
that change behaviour:

| Platform | CPU (`CMakeLists.txt`) | Exception level | Preemption default | AI_SCHED default (`Makefile`) | Linker script |
|---|---|---|---|---|---|
| `QEMU_VIRT` | `cortex-a76`, 4 cores (`QEMU_CORES` in `Makefile`) | EL1 (QEMU is not started with `virtualization=on`) | timer tick | OFF | `kernel.ld` |
| `RASPI5` | `cortex-a76` | EL2 + VHE (`kernel/arch/arm64/boot.S`, Pi 5 block) | `SECONDARY_PREEMPT=ON`, `COOP_PREEMPT=OFF` (#777) | ON | `kernel-raspi5.ld` |
| `JETSON_ORIN_NANO` | `cortex-a78ae`, 6 cores in 2 clusters | EL2 + VHE (`boot.S`, Jetson block) | `JETSON_HW_TICK=ON` implies `SECONDARY_PREEMPT=ON` (#755, #1050) | ON | `kernel-jetson.ld` |
| `X86_64` | generic x86-64, `-mno-sse` in kernel C | long mode | LAPIC timer | OFF | `kernel-x86_64.ld` (and kexec variants) |

Work stealing (`ENABLE_WORK_STEALING`) is ON for `X86_64`, `RASPI5` and
`JETSON_ORIN_NANO` and OFF for `QEMU_VIRT` (`CMakeLists.txt`, #59).

The reason Pi 5 and Jetson stay at EL2 is in ADR 0009: on Jetson the CBB
firewall admits UARTC, the GIC and the timer only from EL2, and on Pi 5
interrupt delivery to NS-EL1 does not work (comment in the Pi 5 block of
`boot.S`). The platform abstraction layer is described in
`docs/platform-abstraction.md`; per-capability status by platform is in
`docs/fact-sheets/`.

---

## Boot paths

All ARM64 platforms enter `kernel/arch/arm64/boot.S`. Code before the
`primary_cpu` label runs first: UEFI detection, an early UART mark, and
the Pi 5 and Jetson EL2/VHE setup blocks. The first instruction at
`primary_cpu` masks all exceptions (`msr daifset, #0xF`, so nothing the
previous boot stage left pending is taken before VBAR is set) before
stack, BSS and FPU setup; then `boot.S`
calls `kernel_main` in `kernel/src/main.c`. x86-64 enters
through `kernel/arch/x86_64/trampoline32.S` (Multiboot2) or
`bzimage_entry.S` (Linux bzImage protocol) and reaches `entry64.S`.

| Platform | Path | Entry | Notes |
|---|---|---|---|
| QEMU_VIRT | `-kernel slmos.elf` | `boot.S`; x0 is 0 for an ELF, so `kernel_main` copies QEMU's DTB from address 0 (`dtb_qemu_find_boot_blob`, #1788; QEMU 8.2's placement). The CPU count stays `CPU_MAX` (4), whatever `-smp` says | `make run`, `make test` |
| QEMU_VIRT | QEMU AArch64 UEFI | `kernel/arch/arm64/efi_stub.c` | host check `make test-qemu-uefi` |
| RASPI5 | Pi firmware loads `kernel_2712.img`, with a custom TF-A BL31 as `armstub8-2712.bin` (`deploy/pi5/config.txt`) | `boot.S` | `docs/deploy/pi5-sdcard.md` |
| JETSON_ORIN_NANO | UEFI direct from the NVMe ESP (#26, PR #1085); the only Jetson entry (ADR 0018) | `efi_stub_entry` in `efi_stub.c`, then `boot.S` | `scripts/jetson-uefi-deploy.sh`, `docs/deploy/jetson-uefi-direct.md` |
| X86_64 | GRUB Multiboot2 ISO | `trampoline32.S`, `entry64.S` | linked at `0x100000` (`kernel-x86_64.ld`) |
| X86_64 | kexec, Multiboot2 (`make kernel-kexec`), lab-only GPU research harness | as above | linked at `0x20000000` (`kernel-x86_64-kexec.ld`) |
| X86_64 | kexec, bzImage wrapper (`make kernel-bzimage`), lab-only GPU research harness | `bzimage_entry.S` | linked at `0x20000000` (`kernel-x86_64-bzimage.ld`); `make kexec-verify` checks all three builds |

**Jetson: UEFI direct only (ADR 0018).** A UEFI-direct boot starts from
firmware state, so SLM-OS brings up every block it uses on every boot:
it powers XUSB through BPMP (`kernel/drivers/usb/xhci/xusb_t234_cold.c`,
#1084), brings PCIe C8 and the RTL8168 up (`tegra_pcie_c8_boot_hook()`,
#25), clocks the camera I2C controller (`tegra_i2c_cam_boot_hook()`,
#1235), runs the GPU cold bring-up (`ga10b_cold_run()` in
`kernel/gpu/nvidia/ga10b_cold.c`, called from `main.c`, #1088, #1092), asks
BPMP for an EMC bandwidth floor (`kernel/drivers/emc_hold.c`, #1161; after
boot the clock governor sets it, #39), and receives GGUF models read through the firmware's file protocols
(`kernel/arch/arm64/efi_model.c`, `kernel/src/boot_models.c`, ADR 0002).
`slmos_boot_source` (`kernel/include/boot_source.h`) records the entry:
`BOOT_SOURCE_UEFI` when the EFI stub ran, `BOOT_SOURCE_DIRECT` for QEMU
`-kernel`, the Pi 5 firmware and x86-64 Multiboot2. On Jetson,
`kernel_main` calls `jetson_refuse_unsupported_entry()` right after
`uart_init()`, before `dtb_parse`; it checks `boot_entry_supported()`,
and anything but UEFI prints the banner, then `unsupported entry: Jetson
boots UEFI-direct only (boot source: ...); halting`, and halts with DAIF masked (`make check-jetson-entry-order`
keeps the check there). The kexec-from-Linux path that ADR 0010 kept
beside UEFI-direct was removed by ADR 0018 (#1252).

**x86-64 kexec.** The kexec variants exist so that SLM-OS inherits GPU
state from a Linux boot: after a Linux-to-SLM-OS kexec, SEC2 is
unlocked, which the GSP bring-up needs (`docs/x86-64-gpu-inference-status.md`,
section 0). They stay as a lab-only GPU research harness until #185 is
answered; GRUB Multiboot2 is the supported x86-64 path (ADR 0018).

Initialisation order in `kernel_main` (`kernel/src/main.c`): UART, VMM and
PMM, the NC DMA block (`ncmem_init`, Pi 5 and Jetson), GIC and timer, SMP
(`smp_init`), VFS, block devices and littlefs, the Rust heap and
`rust_init()`, platform devices (on Jetson: BPMP, fan, GPU), the
scheduler, IPC, the main task, the shell task (`shell_start()`, called
unconditionally), then `scheduler_start(0)`. The main task runs the test
harness when `ENABLE_BOOT_TESTS` is defined and otherwise calls
`task_exit()` (`main_task_func`). Detail:
`docs/boot-sequence.md`, `docs/jetson-boot.md`.

---

## Memory

- **Physical:** buddy allocator, `kernel/mm/pmm.c` (firmware
  `/memreserve/` ranges honoured; see `kernel/CLAUDE.md`, "Buddy
  Allocator").
- **Virtual:** `kernel/mm/vmm.c`, `kernel/arch/arm64/mmu.S`; per-task EL0
  address spaces for ELF user tasks (`kernel/src/elf_user.c`). Detail:
  `docs/mmu.md`, `docs/memory-map.md`.
- **Kernel buffers:** `kernel/mm/kbuf.c`.
- **Model memory:** Rust allocator for weights and workspaces,
  `runtime/src/mm/model_mem.rs`, with a weight cache
  (`runtime/src/mm/weight_cache.rs`) and pluggable eviction (below).
  Detail: `docs/model-memory.md`.

### Cross-CPU memory is cacheable

CPU-shared state (run queues, task table, `current_task`, steal deques,
`sched_diag[]`, boot and init flags, preemption state) lives in ordinary
Normal Write-Back Inner Shareable memory on every platform, protected by
ordinary spinlocks, with ordering by barriers and acquire/release. There
is no CPU-to-CPU cache maintenance on shared state. One boot-time set/way
loop remains: with `SETWAY_INVAL=ON` (the default, `CMakeLists.txt`,
#1193) Pi 5 and Jetson secondaries invalidate L1/L2 by set/way after
their MMU comes on.

This has been the design since PR #1225 (commit `98e17440`, 2026-11-11,
"Remove the CPU-sharing NC axis on Pi 5 and Jetson"). From April 2026
until then, Pi 5 and Jetson kept that state in a Non-Cacheable block
(`PLATFORM_HAS_NC_MEMORY`) with hand-written cache maintenance, on the
belief that firmware left `CPUECTLR_EL1.SMPEN` clear and the private L2s
incoherent. The coherency gauntlet (#1193) measured coherence across all
CPUs on both boards, including between the Jetson clusters, and found
that neither core has an SMPEN bit; ADR 0007
(`docs/adr/0007-cross-cpu-coherency.md`) records the evidence and the
decision. ADR 0007's context-switch figures for the NC placement (2,318 ns
against 105 ns on Pi 5) timed a `schedule()` call that returned without
switching (#1394, fixed in #1417; ADR 0007's dated amendment): the removal's
gain holds for that scheduler path, not for switch cost. A real switch costs
162 ns on Jetson and 236 ns on Pi 5 (`docs/perf/context-switch.md`).

What remains non-cacheable: a 2 MB block per board (`kernel/mm/ncmem.c`,
`kernel/include/ncmem.h`, `PLATFORM_HAS_NC_REGION`; Pi 5 `0xFFE00000`,
Jetson `0xBDE00000`) used only for device DMA buffers (xHCI, MACB,
CDC-ECM, USB bounce buffers, camera RCE) and the Pi 5 IRQ diagnostic
slots. `kernel/include/cache.h` helpers are for
DMA, page tables and the caches-off `secondary_mmu_*` reads only.
Two checks hold the line: `kernel/tests/test_nc_axis.c` (placement) and
`scripts/check-cpu-cache-maint.py` (run by `make test`; rejects cache
maintenance in scheduler, task, SMP, IPC, kprintf and spinlock code).
Rules: `kernel/CLAUDE.md`, "Cross-CPU Coherency" and "Non-Cacheable DMA
Memory". The old design is described under `docs/archive/coherency-gauntlet/`.

---

## Scheduling and SMP

- **Core:** `kernel/sched/sched.c`, `task.c`, `smp.c`, `preempt.c`,
  `task_sleep.c`. Per-CPU run queues (`struct cpu_runqueue`) with
  separate `rq_lock[]` arrays; work stealing through per-CPU deques
  (`steal_deque.c`, `steal_deque_lock[]`). Secondary CPUs start through
  PSCI `CPU_ON` (`kernel/arch/arm64/smp_boot.S`); CPU ids resolve through
  `cpu_logical_map[]` (`kernel/include/smp.h`) and `cpu_logical_id()`
  (`kernel/include/preempt.h`),
  which handles the Jetson two-cluster MPIDR layout.
- **Preemption:** timer-driven on every CPU on Pi 5 and Jetson
  (`SECONDARY_PREEMPT`; `COOP_PREEMPT` is the CNTPCT-polled fallback).
  Tasks are switched in with IRQs masked and `task_entry_trampoline`
  unmasks them before the entry function runs (#1047); before #1047
  running tasks were never preempted. Detail:
  `docs/fact-sheets/preemption.md`.
- **Secondary-CPU recovery (Pi 5):** `kernel/sched/cpu_supervisor.c` (#216,
  #1883; `docs/smp.md`).
- **Priority inheritance:** `kernel/ipc/pi_mutex.c`.

### Task lifecycle (#1237, ADR 0008)

PR #1237 (commit `5b28d065`, 2026-11-12) set the rules for reclaiming a
task slot; they are documented in `docs/scheduler.md`, "Task Slot
Reclaim", and in `kernel/CLAUDE.md`. Rule 5 is ADR 0008's (#1234):

1. **`task->on_cpu`.** Set by the CPU that switches a task in; cleared
   with a store-release by the same CPU after `switch_to` returns on the
   next task's stack (`sched_finish_switch`). `task_destroy` waits for it
   to reach 0 (2 s bound, then warns and leaks the slot), because
   `TASK_TERMINATED` is published before the switch-out (#1213).
2. **Zombie generation.** The run queue records `zombie_gen` when it parks
   an exiting task, and the reaper calls `task_destroy_gen()`, which leaves
   a slot alone once its owner has destroyed and possibly reused it.
3. **Claim publishes state.** `task_create` sets `TASK_READY` in the same
   `task_lock` section that claims the slot.
4. **Post-switch flags follow the task.** After `switch_to`, `schedule()`
   re-reads `cpu_id()` before clearing `preempt_disabled` and the related
   flags, since a stolen task resumes on another CPU (#1229). The x86
   resched IPI handler returns while `preempt_disabled[cpu]` is set
   (#1236).

5. **Switch-in only after the release (#1234, #1242, ADR 0008).** A task
   requeued as READY, or woken, is visible to other CPUs before its previous
   CPU has saved its context. `schedule()` therefore never switches in a
   task (other than `current` or its own idle task) whose `on_cpu` it reads
   as 1 under its own `rq_lock` (load-acquire, paired with the store-release
   in `sched_finish_switch`). It leaves that task queued and runs the next
   ready task or idle instead; idle polls the waiting task's `on_cpu`
   without a lock and, on every branch that unmasks before its wait
   instruction, masks, re-checks and only then waits. No CPU waits on
   another CPU's `on_cpu` while holding a lock: the run-4 design that spun
   under `rq_lock` deadlocked against a tick in the IRQ-open switch window
   and was reverted. `schedule()` also masks the tick's interrupt class
   before reading `cpu_id()`, so every per-CPU field it uses comes from the
   CPU it runs on (#1242). Paths that make a task runnable elsewhere
   (`sched_migrate_task`, `sched_try_steal`, wake-ups) need no `on_cpu`
   check of their own. Decision, lock graph and ordering argument:
   `docs/adr/0008-switch-in-window.md`.

The `SLOT_TRACE` build option
(`kernel/include/slot_trace.h`, `kernel/sched/slot_trace.c`) traces slot
lifecycle events. Detail: `docs/scheduler.md`, `docs/smp.md`.

---

## Locks in two languages

Running tasks have been preemptible since #1047 (2026-10-31), after most of
the kernel was written assuming they were not. The lock-discipline epic
(#1365, open) turns the lock rules into checks; its parts on `main` are
below. ADR 0011 records the two-language model.

**C.** `spinlock_t` from `kernel/include/spinlock.h`. On ARM64 (all three
platforms) locks take a barrier-only path until `vmm_init` sets
`spinlock_hw_enabled` (exclusives fault on pre-MMU memory on Cortex-A78AE)
and run LDAXR/STXR afterwards; `spin_trylock` is strong, failing only when it
saw the lock held (#1367, `scripts/check-trylock-strong.sh`). x86-64 uses
`__atomic_exchange_n` with a `pause` spin loop. Cross-CPU sections use
`spin_lock_irqsave`. The lwIP core lock (`kernel/net/sys_arch.c`) is IRQ-save
based and relies on every lwIP caller being pinned to CPU 0.

**Rust.** Every lock in `runtime/src` is one type, `sync::RtLock`
(`runtime/src/sync.rs`, #1104), with a class name and three ways to take it:
`lock_irqsave` (IRQs masked, short sections without allocation),
`try_lock` (one attempt, for an IRQs-off reader of a long-held lock) and
`lock_yielding` (task context only: spins, yields, then sleeps, so a holder
preempted on the same CPU gets to run). This is the rule that came out of
#1093, a deadlock in `net_pump` on a Rust spinlock held by a preempted task.
`make check-rust-locks` (in `make test`) rejects any other spin lock in the
crate outside an allowlist. Rules per class: `runtime/CLAUDE.md`, "Locks
reached from IRQs-off context".

**Lockdep.** Lockdep-lite (`docs/lockdep.md`, `kernel/src/lockdep.c`) checks
C spinlocks at run time for lock-order inversions, IRQ-unsafe classes,
sleeping under a lock, cross-CPU unlocks, locks held at task exit and
recursion, printing one `LOCKDEP:` line per finding. The Rust `lockdep`
feature reports an `RtLock` class held with IRQs on by a preemptible task
and waited on with IRQs masked. Both are on in test kernels and off in
production images (`LOCKDEP=ON|OFF`); with them off, production objects are
byte-identical to a build without lockdep.

**GPU dispatch lock.** `g_gpu_dispatch_lock` is held with IRQs masked, so no
UART print may run under it: `scripts/check-gpu-lock-print.py` checks this
statically in `make test`, and `LOCKDEP=ON` kernels count prints made by the
lock's holder at run time (#1365 L4).

The lock-section audit of every acquisition in `kernel/` and `runtime/src`
at `776c2a82` is `docs/archive/structural/locks-1-audit.md`.

---

## Policy layer

Scheduling and eviction policies are pluggable, and new policies are
added as options rather than replacements.

**Scheduler policies.** `struct sched_policy_ops`
(`kernel/include/sched_policy.h`) with `sched_register_policy()` and
`sched_set_policy()`. Registered policies on `main`:

| Name | Source | Build |
|---|---|---|
| `heuristic` (default) | `kernel/sched/sched_heuristic.c` | always |
| `ai_mlp` | `kernel/sched/ai/sched_ai.c`, weights `ai_weights_mlp.c` | `AI_SCHED=ON` |
| `ai_ppo` | `sched_ai.c`, weights `ai_weights_ppo.c` | `AI_SCHED=ON` |
| `ai_xgb` | `kernel/sched/ai/sched_xgb.c` | `AI_SCHED=ON` |
| `ai_hailo` | `sched_ai.c` (Hailo backend, [shelved](hailo.md)) | `AI_SCHED=ON`, not on x86-64 |

`AI_SCHED` maps to the CMake option `ENABLE_AI_SCHEDULER` and is ON by
default for Pi 5 and Jetson (`Makefile`). `AI_WEIGHTS=synthetic|real`
selects which trained weight set is compiled in (#884); both are kept as
options (#848). Weights are compiled into the image as C arrays (ADR
0016). The CPU MLP backend is `kernel/sched/ai/inference_cpu.c`. Detail:
`docs/scheduler.md`, `docs/fact-sheets/ai-scheduler.md`.

**Eviction policies.** Rust trait `EvictionPolicy`
(`runtime/src/mm/eviction/policy.rs`), constructed by name in
`runtime/src/mm/eviction/registry.rs`: `lru` (default, overridable with
`EVICTION_DEFAULT_POLICY`), `lfu`, `arc`, `slm`, `xgboost`, `mlp`,
`cacheus`, `cacheus_all5`, `first_candidate`. The Cargo feature
`ai_eviction` is on unless `DISABLE_EVICTION=ON`; `EVICTION_MODELS=ON`
selects `ai_eviction_models`, which adds the generated XGBoost and MLP
weights (`runtime/src/mm/eviction/generated/`). Detail: `docs/eviction.md`,
`docs/fact-sheets/ai-eviction.md`.

**GPU-backed policies.** On Jetson the `ai_mlp` scheduler and the `mlp`
eviction policy can run on the GA10B GPU, switched per consumer with
`gpu use sched|eviction|inference on|off` (`kernel/src/gpu_consumer.c`,
`docs/design/gpu-policy-models.md`).

---

## Rust runtime and the FFI boundary

`runtime/` is one `no_std` crate, `slm-runtime`, built as a `staticlib`
(`runtime/Cargo.toml`) for `aarch64-unknown-none` or `x86_64-unknown-none`
and linked into `slmos.elf` (`CMakeLists.txt`, `RUST_TARGET`). The
toolchain is pinned by `rust-toolchain.toml`. Modules under
`runtime/src/`:

| Module | Purpose |
|---|---|
| `slm/` | GGUF parser (`gguf.rs`), tokenizer, chat template, forward pass, KV cache, sampler, decoder, sessions, GPU program builder (`gpu_program.rs`), goldens. Cargo feature `slm`, on by default |
| `loader/` | ONNX protobuf parser, operator graph, model registry (`docs/onnx-support.md`) |
| `inference/` | ONNX execution engine, NEON/SSE ops, transformer ops, quantisation, GPU offload |
| `mm/` | model memory, weight cache, eviction policies |
| `sched/` | deadline hints, heterogeneous-core topology, XGBoost scheduler model |
| `ml/` | XGBoost tree evaluator |
| `component/` | component registry and key-value manifest parser |
| `msg_router.rs` | topic-based publish/subscribe router |
| `kernel_ffi.rs`, `log.rs` | Rust-side declarations of C functions, logging through the UART |

The boundary is plain C ABI in both directions. The C side declares Rust
entry points in `kernel/include/slm_ffi.h` and implements the kernel
services Rust calls in `kernel/src/slm_ffi.c`; the Rust side declares the
C functions in `runtime/src/kernel_ffi.rs` and exports `#[no_mangle]
extern "C"` functions. `kernel_main` gives Rust a heap
(`rust_heap_init`) and then calls `rust_init()`. Conventions for errors,
ownership and opaque handles are in `docs/ffi.md`; crate conventions in
`runtime/CLAUDE.md`.

---

## Inference

- **Small language models (GGUF).** Models are GGUF files
  (`runtime/src/slm/gguf.rs`; ADR 0015), delivered on the filesystem or,
  on a UEFI-direct boot, through firmware file protocols (ADR 0002).
  Driven from the shell (`slm` verbs, `kernel/src/slm_shell.c`,
  `kernel/src/slm_runner.c`). Correctness is held against llama.cpp by
  goldens; the #475 performance bar is ADR 0001. On Jetson after a
  UEFI-direct boot, `slm launch --gpu auto|on` runs the forward pass as
  one GPU command stream (`kernel/gpu/slm_prog.c`,
  `runtime/src/slm/gpu_program.rs`, ADR 0003, ADR 0004, ADR 0005), with
  in-place channel recovery after a step timeout (ADR 0006). A session opens
  on the per-op path (`ForwardPath::PerOp`, with RMSNorm and GQA on the GPU
  through the operator library) until `slm launch` moves it to the program or
  the CPU (ADR 0003, note of 2026-12-04). Qwen2.5-1.5B and Llama-3.2-1B
  have working programs (Llama since #1431), and a model whose
  hidden size is not a multiple of 256 (SmolLM2-135M) gets no program and
  runs on the CPU. The CPU forward pass splits its matmuls and attention over
  `--threads` CPUs (#1170, `kernel/src/cpu_par.c`). Measured
  figures: `docs/results.md`. Detail: `docs/design/slm-gpu-program.md`,
  `docs/design/slm-integration.md`.
- **ONNX.** `runtime/src/loader/` and `runtime/src/inference/`.
- **Inference devices.** A registry with a vtable per backend,
  `kernel/inference/inference_device.c`; its backends are the CPU
  (`kernel/sched/ai/inference_cpu.c`) and the Hailo NPU
  (`kernel/inference/inference_device_hailo.c`). The GA10B GPU is not one of
  them: GPU work (the SLM GPU program, the MNIST pipeline, the GPU-backed
  policies) goes through the GPU consumers (`gpu use ...`,
  `kernel/src/gpu_consumer.c`) and the GPU driver below.
- **Model engines.** `kernel/src/model_engine.c` reads `.meta` sidecars
  and dispatches launches by model kind.

### GPU

`kernel/gpu/gpu.c` is a driver registry; `main.c` registers
`gpu_nvidia_driver` on Jetson and `gpu_stub_driver` elsewhere. The Jetson
GA10B driver is under `kernel/gpu/nvidia/` (`ga10b_*`: bring-up,
channels, GMMU, PMU, FECS/GPCCS context switch firmware, QMD, cold
bring-up, MNIST and policy pipelines). An operator library (`.incbin` via
`kernel/src/oplib_embed.S`; `kernel/gpu/operator_library.c`, `oplib_*.c`)
supplies the GPU kernels. The x86-64 RTX 3050 path drives GSP-RM
(`kernel/gpu/nvidia/gsp.c`, `kernel/arch/x86_64/nvidia_gpu.c`); its
status is in `docs/x86-64-gpu-inference-status.md`. Pi 5 and QEMU have no
compute GPU. Detail: `docs/gpu.md`,
`docs/nvidia-gsp.md`, `docs/fact-sheets/gpu-inference.md`.

### Hailo NPU (Pi 5 AI HAT+), shelved

`kernel/ai_accel/hailo/` stays in the tree and keeps building, but inference
through it never completes and the work is shelved: [`hailo.md`](hailo.md).

---

## Shell, scripting and user space

- **Shell.** `kernel/src/shell.c` and the `shell_*.c` files; sessions over
  UART, telnet (`telnet.c`, `tcp_shell_server.c`) and SSH share one
  command set (`shell_session.c`). `kernel/src/shell_sys.c` holds the
  system, GPU, bench and diagnostic verbs. The shell is the surface for
  bring-up, diagnostics, demos and hardware tests driven over serial; ADR
  0012. Detail: `docs/shell.md`.
- **Lua.** Lua runs inside the kernel (`kernel/lib/lua/`, bindings in
  `kernel/src/lua_slm.c`, `lua_shell.c`); demo scripts in `scripts/*.lua`
  are embedded when `EMBED_DEMO_SCRIPTS=ON`. ADR 0013; `docs/lua.md`.
- **User space.** Static ARM64 ELF tasks at EL0 (`kernel/src/elf_user.c`,
  `kernel/src/syscall.c`, `kernel/arch/arm64/user_entry.S`; sample program
  `user/hello/`, started with `run hello`). `kernel/src/elf.c` checks ELF
  headers; no ELF program runs in kernel mode (#1693).
- **Components.** C helpers in `kernel/src/component.c` and
  `component_runtime.c`, registry in `runtime/src/component/`. Detail:
  `docs/tutorials/component.md`, `docs/component-isolation.md`.
- **IPC.** Message queues and shared buffers in `kernel/ipc/ipc.c`;
  publish/subscribe in `runtime/src/msg_router.rs`. Detail: `docs/ipc.md`.

---

## Storage and networking

- **Filesystems.** In-memory VFS (`kernel/src/vfs.c`), littlefs
  (`kernel/lib/littlefs/`, `kernel/fs/`), FAT through FatFs
  (`kernel/lib/fatfs/`), block devices (`kernel/drivers/blkdev.c`,
  `sdhci.c`, `ramdisk.c`). Detail: `docs/filesystem.md`.
- **Networking.** Vendored lwIP (`kernel/lib/lwip/`, port in
  `kernel/net/lwip_slm.c`, `sys_arch.c`), SSH through vendored wolfSSH
  and wolfCrypt (`kernel/lib/wolfssh/`, `kernel/lib/wolfcrypt/`,
  `kernel/net/ssh/`, build option `NET_SSHD`), HTTP client
  (`kernel/src/net_http.c`). NICs: virtio-net (QEMU MMIO, x86-64 PCI), Cadence
  MACB through RP1 (Pi 5, `kernel/drivers/macb.c`; bulk receive collapses,
  #1425), and on Jetson both USB CDC-ECM over the Tegra xHCI
  (`kernel/usb/class/cdc_ecm.c`, `kernel/drivers/usb/xhci/`) and the onboard
  RJ45, an RTL8168H on PCIe C8 driven as `eth0`
  (`kernel/drivers/eth_rtl8169.c`, `eth_rtl8169_hw.c`; #25). The x86-64 PC's
  own NIC has no driver (#243). The unauthenticated telnet shell starts at
  boot on Pi 5 and Jetson (`NET_TELNETD_AUTOSTART`); the SSH daemon is built
  only with `NET_SSHD=ON`, off by default. ADR 0014. Detail:
  `docs/networking.md`, `docs/ssh.md`, `docs/security.md`.

---

## Jetson platform drivers

BPMP IPC (`kernel/drivers/bpmp/`), Tegra PCIe C8
(`kernel/drivers/pcie/pcie_tegra194.c`), CPU frequency sync to CPU 0's
NDIV (`kernel/drivers/tegra_cpufreq.c`, #1053, #26), fan control
(`kernel/drivers/tegra_fan.c`, #1105), EMC floor (`emc_hold.c`, #1161),
CPU, GPU and EMC clock scaling (`kernel/sched/cpu_boost.c` with
`cpu_boost_tegra.c`, #39; [clock governor](jetson-bringup.md#clock-governor-39)),
camera RCE and IMX219 (`kernel/drivers/camrtc/`, `kernel/drivers/camera/`),
GPIO and I2C. Board notes and solved hardware issues are in the project
`CLAUDE.md`, "Jetson Hardware"; `docs/jetson-boot.md`,
`docs/jetson-cbb-report.md`.

---

## Directory layout

```
kernel/
  arch/arm64/      boot.S, smp_boot.S, vectors, MMU, UEFI stub, EFI model delivery
  arch/x86_64/     Multiboot2 + bzImage entry, IDT, APIC, ACPI, PCI, SSE kernels
  ai_accel/hailo/  Hailo NPU driver (shelved), HEF parser, VDMA, trace
  drivers/         UARTs, GIC, timer, SDHCI, MACB, virtio, PCIe, BPMP,
                   camera, camrtc, GPIO, I2C, usb/xhci, Tegra cpufreq/fan/EMC
  fs/              littlefs glue
  gpu/             GPU HAL, operator library, SLM GPU program
  gpu/nvidia/      GA10B driver (Jetson), GSP-RM (x86-64)
  include/         kernel headers, incl. slm_ffi.h, sched_policy.h
  inference/       inference-device registry, Hailo backend
  ipc/             message queues, shared buffers, PI mutex
  lib/             vendored: lua, lwip, wolfssh, wolfcrypt, littlefs, fatfs,
                   fdt, nanopb
  mm/              PMM, VMM, kbuf, NC DMA allocator
  net/             lwIP port, SSH host key and password store
  sched/           scheduler, tasks, SMP, preemption, work stealing
  sched/ai/        AI scheduler policies, compiled weights, CPU MLP backend
  src/             kernel_main, shell, Lua bindings, VFS, syscalls, ELF,
                   telnet/HTTP, SLM shell, telemetry
  tests/           in-kernel test suites (make test)
  usb/             USB core, CDC-ECM class driver
runtime/src/       Rust runtime (see table above)
user/hello/        sample EL0 program
scripts/           deploy (Jetson UEFI, x86-64 kexec harness), checks run by make test, Lua demos, CUDA kernel sources
host-tools/        host-side tools: gguf-inspect, GA10B ACR, GSP harness, Hailo RE
tools/             TF-A patches (Jetson)
cmake/             toolchain files, generators for build info and weights
bench/475/         llama.cpp reference runs (ADR 0001)
models/test/       test model fixtures
deploy/pi5/        Pi 5 boot configuration
docs/              documentation; docs/adr/ for decisions
```

---

## Testing

`make test` builds a test kernel (`ENABLE_BOOT_TESTS`) and runs the
suites in `kernel/tests/` under QEMU, together with host-side checks under
`scripts/` (for example `check-cpu-cache-maint.py`,
`check-gpu-shell-lock.py`, `check-gpu-lock-print.py`, `check-emc-rate-path.py`, `check-rust-locks.py`,
`check-neon-kernels.py`, `check-lua-admin-usage.py`). The Rust crate has
host unit tests, run twice by `make runtime-test` (`--features slm`, then
`--features slm,ai_eviction_models`; `Makefile`), which the ARM64
`make test` runs too, in its own cargo target dir (#1365 L5). Test kernels
build with lockdep on (above). At `602a5e55` the ARM64 suite held 119 suites
and 2,870 tests, x86-64 76 suites and 1,771 tests (`docs/results.md`). CI is
a GitHub Actions workflow on pull requests to `main`, nightly and by hand
(#1251): its build cells build every platform × option and only report, and
its `qemu-test` job runs `make test` (QEMU ARM64, default, `NET_SSHD=ON`,
`STEAL_RACES=ON` and, since #1702, `AI_SCHED=ON WORK_STEALING=ON`; QEMU x86-64 since #1616), where a test failure fails the run (#1375); `test-sched-wake` gates the
forced cross-CPU wake tests the same way (#1396). The fuller local sweep is `/ci`
(`.claude/commands/ci.md`). Hardware verification stays in lab sessions,
through labctl. The test kernel takes a test filter and a
repeat count (#1243; see `docs/testing.md`). Detail: `docs/testing.md`,
`docs/fact-sheets/testing.md`.

---

## Planned direction

Recorded with the user's answers to the backfilled ADRs (2026-11-14):

- **User/kernel separation.** The first kernel was deliberately small
  and limited, and splitting user and kernel space is an intended
  direction (user, 2026-11-14). Per-task user address spaces with ASIDs
  already exist for EL0 tasks (`kernel/mm/vmm.c:640-726`,
  `kernel/sched/task.c:615-660`), as does the EL0 syscall path
  (`kernel/src/syscall.c`; trap side in `kernel/arch/arm64/vectors.S`,
  `exceptions.c`, `user_entry.S`). What is planned is the split itself:
  the kernel moved out of the user tables to a high-VA TTBR1_EL2 mapping,
  and the shell verbs moved to
  user-space ELF programs (ADR 0012). PAN is on and system calls reach user
  memory only through checked copies since stage 1 part (a) of ADR 0019
  (#1673, [security.md](security.md#user-memory-and-speculation)). Today the only EL0 ELF consumers
  are the verbs `run` (`cmd_run` in `kernel/src/shell_exec.c`) and `userelf`
  (`cmd_userelf` in `kernel/src/shell_sys.c`), both with one small program.
  [ADR 0019](adr/0019-user-mode-isolation.md) (accepted; of stage 1, part (a) is in) gives the
  staged design; it does not need the TTBR1 move first.
- **Retire kexec.** Done on Jetson: UEFI-direct is its only boot path
  (ADR 0018, #1252). On x86-64 GRUB Multiboot2 is the supported path, and
  the two kexec loader variants stay as a lab-only GPU research harness
  until #185 is answered.
- **Replace third-party stacks.** Move SSH and crypto from GPL wolfSSH and
  wolfCrypt to an MIT/BSD-compatible stack (ADR 0014, #1258);
  project-written replacements are acceptable later.
- **Runtime weight loading.** Load model weights at run time instead of
  compiling them into the image (ADR 0016, #1253).

---

## History

- This file was first written in December 2025 (`176f974d`, 2025-12-23).
  Before this rewrite it described the system phase by phase (Phase 3 to
  Phase 6, status line dated April 2026) and was edited piecemeal through
  2026-11-11 (`98e17440`). That version is in git history.
- The December 2025 design document (a microkernel with two-level page
  tables, a YAML component manifest and TensorRT integration) is
  superseded by the system described here. It is not in this repository;
  it lives outside the repo, in the project owner's planning materials.
- Before November 2026 decisions were recorded in `CLAUDE.md` prose,
  commit messages and `docs/archive/`. ADRs 0001 to 0007 were written from
  2026-11-07 on; ADRs 0009 to 0017 backfill earlier decisions from that
  record. Index: `docs/adr/README.md`.
