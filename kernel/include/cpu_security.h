/*
 * cpu_security.h - per-CPU state that the user-mode boundary rests on
 * (ADR 0019 sections 1 and 3.2, #1673). ARM64 only: x86-64 has no user mode.
 *
 * Every CPU sets this up for itself in cpu_security_init_this_cpu(), the boot
 * CPU from kernel_main and each secondary from secondary_init:
 *
 *   PAN        SCTLR.SPAN = 0 and PSTATE.PAN = 1. The kernel runs with PAN
 *              set everywhere: in tasks from boot, and in every handler,
 *              because with SPAN = 0 each exception entry sets it. A kernel
 *              load or store of an address EL0 can reach then takes a
 *              permission fault. Only copy_from_user() and copy_to_user()
 *              (uaccess.h) get at user memory; their unprivileged accesses
 *              are not subject to PAN.
 *   CSV3       ID_AA64PFR0_EL1.CSV3 is read and recorded. 0 means the core
 *              may forward data it loaded speculatively past a permission
 *              fault (Meltdown); the kernel stays mapped in every user table,
 *              so no user process is started then.
 *   SSBS       SCTLR.DSSBS = 0: every exception entry clears PSTATE.SSBS, so
 *              speculative store bypass is off in every handler. The bit is
 *              cleared for the running code too, by an exception return to
 *              the next instruction (the boards' cores have no MSR SSBS).
 *              switch_to does not carry the bit, so it follows the CPU: it
 *              stays 0 because no saved state of the kernel's has it set.
 *   history    The rounds of the branch-history loop that vectors.S runs on
 *              every entry from EL0 (Spectre-BHB), from the core's MIDR.
 */

#ifndef CPU_SECURITY_H
#define CPU_SECURITY_H

#if !defined(PLATFORM_X86_64)

#include <stdbool.h>
#include <stdint.h>

/* Rounds of the branch-history loop, as Linux's spectre_bhb_loop_affected()
 * (arch/arm64/kernel/proton-pack.c) has them. */
#define BHB_ROUNDS_CORTEX_A76   24u
#define BHB_ROUNDS_CORTEX_A78AE 32u
#define BHB_ROUNDS_MAX          32u     /* a core not listed below */

/* What a CPU found when it set itself up. */
struct cpu_security {
    uint8_t  done;          /* cpu_security_init_this_cpu() ran on this CPU */
    uint8_t  csv3;          /* ID_AA64PFR0_EL1.CSV3 */
    uint8_t  csv2;          /* ID_AA64PFR0_EL1.CSV2 */
    uint8_t  pan;           /* ID_AA64MMFR1_EL1.PAN: 0 = the core has no PAN */
    uint8_t  ssbs;          /* ID_AA64PFR1_EL1.SSBS: 0 none, 1 bit, 2 bit and MSR */
    uint8_t  bhb_rounds;    /* this core's rounds */
    uint64_t midr;          /* MIDR_EL1 */
};

/* Sets PAN, SPAN, DSSBS and SSBS on the calling CPU and records what it
 * read. Prints nothing: secondaries call it while CPU 0 prints the boot log. */
void cpu_security_init_this_cpu(uint32_t cpu);

/* The record of one CPU; `done` is 0 for a CPU that has not come up. */
struct cpu_security cpu_security_get(uint32_t cpu);

/* One boot-log line per CPU and a summary, printed by CPU 0 after SMP
 * bring-up. On a Pi 5 or a Jetson a core that reports CSV3 = 0 or has no PAN
 * gets an [ERROR] line and user processes are refused; QEMU only warns. */
void cpu_security_report(void);

/*
 * True if user processes may be started: every CPU that is up has run its
 * set-up, has PAN and reports CSV3 != 0. On QEMU always true (the report
 * warns): its `max` CPU model need not match a real core.
 * task_create_user() and task_create_user_elf() ask.
 */
bool cpu_security_user_allowed(void);

/* Rounds the vectors' loop runs: the largest of the cores that are up, and
 * BHB_ROUNDS_MAX before the first has reported. Never 0, which the loop would
 * count down from 2^64. Read by vectors.S. */
extern uint32_t spectre_bhb_rounds;

#if defined(ENABLE_BOOT_TESTS)
/* Overrides what cpu_security_user_allowed() answers: 0 none, 1 a core
 * reports CSV3 = 0 on a board. For the test of the refusal. */
extern volatile uint32_t cpu_security_test_csv3_zero;

/* Sets PSTATE.SSBS for the calling code, as a firmware that entered SLM-OS
 * with store bypass allowed would have left it. For the test that
 * cpu_security_init_this_cpu() clears it. */
void cpu_security_test_allow_store_bypass(void);
#endif

#endif /* !PLATFORM_X86_64 */

#endif /* CPU_SECURITY_H */
