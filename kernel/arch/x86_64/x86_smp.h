/*
 * x86_smp.h — x86-64 SMP bring-up state shared with the test suite.
 */
#ifndef SLMOS_ARCH_X86_64_SMP_H
#define SLMOS_ARCH_X86_64_SMP_H

#include "platform.h"

#if defined(PLATFORM_X86_64)

#include <stdbool.h>
#include <stdint.h>

/* smp_init() took cpu_count from the ACPI MADT; false: no usable MADT, and
 * it assumed 1. */
extern bool x86_cpu_count_from_madt;

/* Number of APs that entered ap_entry_64 with RSP % 16 != 8 (the SysV
 * function-entry alignment). Defined in platform_x86.c and checked by
 * test_x86_boot.c as a regression test for #237. */
extern volatile uint32_t x86_ap_entry_misaligned;

#if defined(ENABLE_BOOT_TESTS)
/* Test kernels only (#1550): 1 if the LAPIC timer vector was pending when
 * the AP was about to call scheduler_start(). */
extern volatile uint32_t x86_ap_boot_tick_pending[];
#endif

/* Reschedule IPIs handled, per CPU (platform_x86.c); one cache line per
 * CPU (cacheline.h, #1263). Diagnostic counter read by the tests. */
#include "config.h"         /* MAX_CPUS */
#include "cacheline.h"
extern percpu_u64_t smp_resched_ipi_count[MAX_CPUS];

/* Those of them the handler dropped inside the switch window (#1396). */
extern percpu_u64_t smp_resched_ipi_drop_count[MAX_CPUS];

#endif /* PLATFORM_X86_64 */

#endif /* SLMOS_ARCH_X86_64_SMP_H */
