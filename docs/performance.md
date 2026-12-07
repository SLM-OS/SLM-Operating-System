# SLM-OS Performance Benchmarks

Benchmark results across all hardware platforms. All measurements taken with `bench` shell commands using the ARM generic timer (CNTPCT_EL0).

**Date:** April 2026. The 6-core Jetson rows were re-measured on
2026-12-04, jetson-nano-2, UEFI-direct, image I-jetson-prod cae637f7 (sha 6ccbc328), CPU NDIV 135 (1728 MHz, all 6 CPUs), emc 3199 MHz, gpc0clk 1020 MHz
(commands over the TCP shell; raw files in `~/slmos-ref/derivatives/sunset-3/P6/g/`). The 1-core
Jetson rows and the Pi 5 and QEMU rows are April 2026 figures; the
1-core rows were measured on the former Jetson kexec boot (April 2026), not re-measured on UEFI-direct.

---

## Context Switch, Timer Tick and IPC (`bench`, #1394)

The `bench context`, `bench irq`, `bench ipc` and `bench shared` verbs were
rewritten in #1394 (2026-12-06) because they measured something other than
their names (no switch, no interrupt, one task messaging itself, one byte
in 64 counted as all). This page's earlier figures (77 ns and 1,600 ns
context switch, 1.3 µs tick jitter, 90 ns and 322 ns IPC, all April 2026 or
2026-12-04) came from those verbs and are withdrawn. The method of each
verb and the full results are in `docs/benchmarks.md` "Kernel Benchmarks";
the context-switch ledger is `docs/perf/context-switch.md`.

Fixed verbs, 2026-12-06/07, default builds of afe1c604 (jetson-nano-1
UEFI-direct at 1728 MHz; pi-5-2):

| Measurement | Jetson Orin Nano | Raspberry Pi 5 |
|-------------|------------------|----------------|
| Task-to-task switch, two tasks on CPU 1 (`bench context`, mean of 6 runs over 3 boots) | **162.5 ns** | **236.3 ns** |
| Timer tick lateness, deadline to handler, CPU 0 (`bench irq`, mean of 200 ticks, two boots) | **206-280 ns** | **276-278 ns** |
| IPC round trip, two tasks on CPU 1 (`bench ipc same`, mean of 100) | **634 ns** | **872 ns** |
| IPC round trip, CPU 1 to CPU 2 (`bench ipc cross`, minimum / mean of 100) | 1,120 ns / 4.6 ms | 1,593 ns / 7.3 ms |

The cross-CPU mean is dominated by waking an idle receiver CPU, which
waits for its next 10 ms tick (see `docs/benchmarks.md`). QEMU and the
former 1-core Jetson figures were not re-measured.

---

## Memory

| Platform | Total RAM | Usable | Free at Boot |
|----------|-----------|--------|-------------|
| **Jetson Orin Nano** | 8 GB | ~6.7 GB (3 regions, OP-TEE carveout skipped) | 5,982 MB (2026-12-04 boot line `Free pages: 1531392 (6125568 KB)`; 6,874 MB on the April 2026 kexec boot) |
| **Raspberry Pi 5** | 4 GB | 4 GB | ~3.9 GB |
| **QEMU virt** | 1 GB (configurable) | 1 GB | ~950 MB |

Jetson's 6.7 GB usable memory spans three non-contiguous regions around the OP-TEE secure carveout at 0xBE000000-0xC1FFFFFF.

---

## GPU Cache Sync (Jetson Only)

Measures GPU buffer allocation, cache maintenance (DC CVAC/IVAC), and deallocation on a 4KB buffer (1024 uint32 values). Uses unified memory (CPU and GPU share DRAM). `bench gpu` × 3 on 2026-12-04 (medians; runs 448 / 160 / 544 / 384, 64 / 32 / 512 / 576, 64 / 64 / 512 / 480 ns); April 2026 kexec-boot figures in parentheses.

| Operation | Time | Notes |
|-----------|------|-------|
| gpu_alloc (4KB) | 64 ns (1,952) | PMM page allocation |
| sync_for_gpu (DC CVAC) | 64 ns (1,184) | Clean 64 cache lines to PoC |
| sync_for_cpu (DC IVAC) | 512 ns (896) | Invalidate 64 cache lines |
| gpu_free | 480 ns (2,272) | PMM page deallocation |
| Data integrity | PASS (3/3) | 0xDEADBEEF survives clean+invalidate round-trip |

---

## Core Isolation (Jetson)

`bench isolate`: CPU 2 isolated from GIC SPI routing, 8 tasks dispatched across remaining 5 CPUs. 0 tasks reached isolated CPU. **PASS** on 2026-12-04 (`CPU 2 (isolated): PASS — no tasks dispatched`; also PASS in April 2026 on the kexec boot).

---

## Cross-CPU Task Dispatch (Jetson)

`bench smp`: dispatches tasks to CPUs 1-5, verifies each completes on the correct CPU. 3 consecutive runs, all 5/5 CPUs COMPLETED on 2026-12-04 (UEFI-direct, hardware-timer preemption), as in April 2026 on the kexec boot (cooperative scheduling via WFE/SEV). On 2026-12-04 every task reported `ran on CPU 1`; the benchmark build also placed tasks on other CPUs than the one named, so the per-CPU placement report is not checked by this verb.

---

## Hardware Summary

| Feature | Jetson Orin Nano | Raspberry Pi 5 | QEMU virt |
|---------|-----------------|----------------|-----------|
| CPU | 6x Cortex-A78AE | 4x Cortex-A76 | 4x (emulated) |
| Cores Online | 6 | 4 | 4 |
| Exception Level | EL2 (VHE) | EL1 | EL1 |
| GIC | GICv3 | GICv2 | GICv2 |
| GPU | GA10B (Ampere) | None | None |
| Timer Freq | 31.25 MHz | 54 MHz | 62.5 MHz |

---

## Test Suite Results

### Jetson Orin Nano (Single-Core, April 2026, kexec boot; history)

All subsystems verified via interactive shell commands:

| Subsystem | Status | Notes |
|-----------|--------|-------|
| PMM (buddy allocator) | Pass | 6,874 MB free across 3 regions |
| VMM + MMU | Pass | 1001 blocks mapped (2 GB) |
| GICv3 | Pass | 992 interrupt lines, timer IRQ driving scheduler |
| Timer (100 Hz) | Pass | Preemptive scheduling working |
| Scheduler | Pass | Tasks running, context switching |
| UART (UARTC + TCU RX) | Pass | Bidirectional serial via USB-C |
| DTB parsing | Pass | 6 CPUs, correct peripheral addresses |
| LittleFS | Pass | Read/write/mkdir/cp/rm/grep/wc/stat |
| VFS | Pass | /sys, /proc, /components, /mnt/files |
| IPC | Pass | Message queues functional |
| Model memory | Pass | 384 MB (128 weight + 64 workspace blocks) |
| Lua 5.4 | Pass | Scripting engine functional |
| Component system | Pass | Registry, lifecycle management |
| ELF loader | Pass | Validation tests (1 minor assertion mismatch) |
| GPU probe | Pass | GA10B identified (BOOT_0=0xB7B000A1) |

### QEMU virt

All 327+ automated unit tests pass (`make test`).

### Raspberry Pi 5

431 tests: 415 pass, 16 ignored (platform-specific), 0 failures.

---

*Created: April 2026*
