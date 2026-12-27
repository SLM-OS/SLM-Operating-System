# SMP — Fact Sheet

Cross-platform symmetric-multiprocessing bring-up and runtime behavior.

## Matrix

| Sub-capability | QEMU | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| Cores online at boot | 4/4 | 4/4 | 6/6 | up to 8/8 (i3-12100F) |
| CPU model | Cortex-A76 | Cortex-A76 | Cortex-A78AE (dual cluster) | x86-64 |
| Boot mechanism | PSCI HVC | PSCI SMC | PSCI SMC (NS EL2) | INIT-SIPI-SIPI + ACPI MADT |
| MPIDR encoding | Aff0 (0-3) | Aff1 (0x000,0x100,0x200,0x300) | dual-cluster Aff2.Aff1 (0x000,0x100,0x200,0x300,0x10200,0x10300) | APIC IDs |
| Per-CPU run queues | BSS | BSS | BSS | BSS |
| Per-CPU current-task ptr | BSS | BSS | BSS | BSS |
| Cross-CPU dispatch | ✅ full | ✅ full | ✅ full | ✅ full |
| IPI / wake mechanism | `SGI_RESCHED` to the target (#1396) | `SGI_RESCHED`; SEV with `SECONDARY_PREEMPT=OFF` or `PI5_FIQ_TIMER` | `SGI_RESCHED`; SEV with `JETSON_HW_TICK=OFF` or `SECONDARY_PREEMPT=OFF` | LAPIC vector 49 |
| Hardware cache coherency | ✅ automatic | ✅ automatic (A76, no enable bit) | ✅ automatic (A78AE, no enable bit) | ✅ MESI |
| Manual DC CVAC/CIVAC needed | — | device DMA only | device DMA only | — |
| Spinlock model | LDAXR/STXR | Runtime `spinlock_hw_enabled`; barrier-only pre-MMU, LDAXR/STXR/STLR after | Runtime `spinlock_hw_enabled`; same as Pi 5 | Atomic exchange (`xchg`) |
| Work stealing | OFF (opt in with `WORK_STEALING=ON`) | ON | ON | ON |
| Multi-core integration tests | `kernel/tests/test_integration.c` | Same | Same | Same |
| Secondary that stops | Stays halted | `cpu_supervisor` settles its tasks and restarts it through PSCI, unless it is the third fault within an hour or it died with a scheduler lock; `cpu resurrect <N>` | Stays halted | Stays halted |
| CPU clock at boot | — | — | All cores set to CPU 0's multiplier (`tegra234_cpufreq_sync_to_boot_cpu`, #1053) | — |
| SMP-safe UART lock | IRQ-saving spinlock | IRQ-saving spinlock | IRQ-saving spinlock | IRQ-saving spinlock |
| CPU 0 idle behavior | WFI (timer wakes) | WFI (timer wakes) | WFI (HW tick default, timer wakes) / spin-yield under `JETSON_HW_TICK=OFF` | HLT |
| Secondary-CPU idle behavior | WFI | WFI (default) / WFE under `SECONDARY_PREEMPT=OFF` | WFI under HW tick default / WFE under `JETSON_HW_TICK=OFF` | HLT |

## Known limits

- A wake aimed at CPU 0 of a Pi 5 `SECONDARY_PREEMPT=OFF` build, or at any CPU of a
  `PI5_FIQ_TIMER` build, waits for that CPU's next tick (up to 10 ms).
- `bench smp`'s per-CPU placement is not reliable (#1200).
- Open scheduler issues: `docs/scheduler.md`, "Known limits".

`bench idle-wakes` prints each CPU's idle passes, ticks and wake interrupts over an interval.

## See also

- `docs/adr/0007-cross-cpu-coherency.md` (#1193: why shared state is cacheable)
- `kernel/CLAUDE.md` §"Cross-CPU Coherency"
- `kernel/CLAUDE.md` §"Cross-CPU notification — `smp_notify_cpu()`"
- `docs/smp.md` (narrative)

*Last updated: 15 December 2026*
