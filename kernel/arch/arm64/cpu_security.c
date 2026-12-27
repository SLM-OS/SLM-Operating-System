/*
 * cpu_security.c - PAN, CSV3, speculative store bypass and the branch-history
 * rounds, per CPU (ADR 0019 sections 1 and 3.2, #1673). The contract is in
 * kernel/include/cpu_security.h.
 */

#include "cpu_security.h"
#include "debug.h"
#include "smp.h"
#include "spinlock.h"
#include "uart.h"
#include "vmm.h"
#include <stdint.h>

#define SCTLR_DSSBS         (1UL << 44)     /* PSTATE.SSBS on exception entry */

#define MIDR_IMPLEMENTER(m) ((uint32_t)((m) >> 24) & 0xFFu)
#define MIDR_VARIANT(m)     ((uint32_t)((m) >> 20) & 0xFu)
#define MIDR_PART(m)        ((uint32_t)((m) >> 4) & 0xFFFu)
#define MIDR_REVISION(m)    ((uint32_t)(m) & 0xFu)
#define MIDR_IMPL_ARM       0x41u
#define MIDR_PART_A76       0xD0Bu
#define MIDR_PART_A78AE     0xD42u

static struct cpu_security cpu_sec[MAX_CPUS];

uint32_t spectre_bhb_rounds = BHB_ROUNDS_MAX;

#if defined(ENABLE_BOOT_TESTS)
volatile uint32_t cpu_security_test_csv3_zero;
volatile uint32_t cpu_security_test_not_yet_online;
volatile uint32_t cpu_security_test_strict;
#endif

static uint8_t bhb_rounds_for(uint64_t midr)
{
    if (MIDR_IMPLEMENTER(midr) == MIDR_IMPL_ARM && MIDR_PART(midr) == MIDR_PART_A76) {
        return BHB_ROUNDS_CORTEX_A76;
    }
    if (MIDR_IMPLEMENTER(midr) == MIDR_IMPL_ARM && MIDR_PART(midr) == MIDR_PART_A78AE) {
        return BHB_ROUNDS_CORTEX_A78AE;
    }
    return BHB_ROUNDS_MAX;
}

#define PSTATE_SSBS_BIT     (1UL << 12)     /* in an SPSR */
#define PSTATE_PAN_BIT      (1UL << 22)

/*
 * Gives the running code the PSTATE.SSBS value asked for. MSR SSBS exists
 * only on a core whose ID field is 2; the Pi 5's and the Jetson's cores
 * report 1 (the bit, without the instruction), and there the bit changes
 * only on an exception entry or return. So this is an exception return to
 * the next instruction, at the level and on the stack pointer in use, with
 * the interrupt masks as they are. It works on every core that has the bit,
 * which is why the kernel has no MSR SSBS at all.
 *
 * Without it the bit of code that took no exception (the boot path, and
 * every task switched in from there: switch_to does not carry PSTATE.SSBS)
 * would be whatever the firmware entered SLM-OS with.
 *
 * ELR_EL1 and SPSR_EL1 name the kernel's own registers on every platform:
 * the boards run at EL2 with E2H, as for SCTLR_EL1 below.
 */
static void pstate_set_ssbs(bool allow_bypass, bool pan)
{
    uint64_t daif, el, spsel;

    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    __asm__ volatile("msr daifset, #0xf" ::: "memory");     /* ELR and SPSR are in use */
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
    __asm__ volatile("mrs %0, spsel" : "=r"(spsel));

    const uint64_t spsr = (daif & 0x3C0u) | (el & 0xCu) | (spsel & 1u) |
                          (pan ? PSTATE_PAN_BIT : 0u) |
                          (allow_bypass ? PSTATE_SSBS_BIT : 0u);
    __asm__ volatile(
        "adr    x9, 1f\n\t"
        "msr    elr_el1, x9\n\t"
        "msr    spsr_el1, %0\n\t"
        "eret\n"
        "1:"
        :: "r"(spsr) : "x9", "cc", "memory");
}

#if defined(ENABLE_BOOT_TESTS)
void cpu_security_test_allow_store_bypass(void)
{
    uint64_t mmfr1;

    __asm__ volatile("mrs %0, id_aa64mmfr1_el1" : "=r"(mmfr1));
    pstate_set_ssbs(true, ((mmfr1 >> 20) & 0xFu) != 0);
}
#endif

void cpu_security_init_this_cpu(uint32_t cpu)
{
    uint64_t pfr0, pfr1, mmfr1, midr, sctlr;

    __asm__ volatile("mrs %0, id_aa64pfr0_el1" : "=r"(pfr0));
    __asm__ volatile("mrs %0, id_aa64pfr1_el1" : "=r"(pfr1));
    __asm__ volatile("mrs %0, id_aa64mmfr1_el1" : "=r"(mmfr1));
    __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));

    const uint8_t pan = (uint8_t)((mmfr1 >> 20) & 0xFu);
    const uint8_t ssbs = (uint8_t)((pfr1 >> 4) & 0xFu);

    /* SCTLR_EL1 names SCTLR_EL2 on the boards (E2H), the kernel's own level
     * on every platform. SPAN = 0: an exception taken to the kernel sets
     * PAN. DSSBS = 0: it clears SSBS. Both bits are RES0 or RES1 on a core
     * without the feature, where writing them back changes nothing. */
    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
    if (pan) {
        sctlr &= ~SCTLR_SPAN;
    }
    if (ssbs) {
        sctlr &= ~SCTLR_DSSBS;
    }
    __asm__ volatile("msr sctlr_el1, %0\n\tisb" :: "r"(sctlr) : "memory");

    if (pan) {
        /* The code that is running took no exception, so it sets its own
         * PAN. From here on a kernel access to user memory faults. */
        __asm__ volatile("msr pan, #1" ::: "memory");
    }
    if (ssbs) {
        /* Handlers get SSBS = 0 from DSSBS above; this clears it for the
         * code that is running, which every task switched in on this CPU
         * then inherits (nothing in SLM-OS sets the bit). The exception
         * return synchronises by itself, so Cortex-A76 erratum 3324349
         * (MSR SSBS does not) is not met. */
        pstate_set_ssbs(false, pan != 0);
    }

    if (cpu < MAX_CPUS) {
        struct cpu_security *s = &cpu_sec[cpu];
        s->csv3 = (uint8_t)((pfr0 >> 60) & 0xFu);
        s->csv2 = (uint8_t)((pfr0 >> 56) & 0xFu);
        s->pan = pan;
        s->ssbs = ssbs;
        s->midr = midr;
        s->bhb_rounds = bhb_rounds_for(midr);
        /* The vectors read one number for all CPUs: the largest. The boot
         * CPU, alone at this point, replaces the start value with its own;
         * every later CPU can only raise it. */
        uint32_t seen = __atomic_load_n(&spectre_bhb_rounds, __ATOMIC_RELAXED);
        if (cpu == 0) {
            __atomic_store_n(&spectre_bhb_rounds, s->bhb_rounds, __ATOMIC_RELAXED);
        } else {
            while (s->bhb_rounds > seen &&
                   !__atomic_compare_exchange_n(&spectre_bhb_rounds, &seen,
                                                s->bhb_rounds, false,
                                                __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            }
        }
        __atomic_store_n(&s->done, 1, __ATOMIC_RELEASE);
    }
}

struct cpu_security cpu_security_get(uint32_t cpu)
{
    struct cpu_security s = { 0 };

    if (cpu < MAX_CPUS && __atomic_load_n(&cpu_sec[cpu].done, __ATOMIC_ACQUIRE)) {
        s = cpu_sec[cpu];
    }
    return s;
}

/*
 * Admission. cpu_sec_lock orders the two decisions against each other: "may
 * a user process start" looks at the CPUs that are online, and "may this CPU
 * go online" looks at whether a user process was ever allowed. Without the
 * lock a CPU that reports late (#1692: after boot_secondary's 500 ms) could
 * go online, unfit, between the look and the start, and run a user task.
 */
static spinlock_t cpu_sec_lock = SPINLOCK_INIT;
static bool users_admitted;     /* under cpu_sec_lock; never cleared outside tests */

/* Whether an unfit CPU counts. On a board always. QEMU's CPU models describe
 * no hardware, so there the report warns and nothing is refused, unless a
 * test asks for the boards' rule. */
static bool policy_strict(void)
{
#if defined(PLATFORM_QEMU_VIRT)
#if defined(ENABLE_BOOT_TESTS)
    return cpu_security_test_strict != 0;
#else
    return false;
#endif
#else
    return true;
#endif
}

/* A CPU that must not run user code: not set up, no PAN, or CSV3 = 0. */
static bool cpu_unfit(uint32_t cpu)
{
    if (!__atomic_load_n(&cpu_sec[cpu].done, __ATOMIC_ACQUIRE)) {
        return true;
    }
    uint8_t csv3 = cpu_sec[cpu].csv3;
#if defined(ENABLE_BOOT_TESTS)
    if (cpu_security_test_csv3_zero & (1u << cpu)) {
        csv3 = 0;       /* the value a core without the guarantee reports */
    }
#endif
    return csv3 == 0 || cpu_sec[cpu].pan == 0;
}

static bool cpu_counts_as_online(uint32_t cpu)
{
#if defined(ENABLE_BOOT_TESTS)
    if (cpu_security_test_not_yet_online & (1u << cpu)) {
        return false;   /* as a CPU that has not reported yet */
    }
#endif
    return cpu_is_online(cpu);
}

/* Under cpu_sec_lock. */
static bool users_fit_locked(void)
{
    if (!policy_strict()) {
        return true;
    }
    for (uint32_t cpu = 0; cpu < cpu_count && cpu < MAX_CPUS; cpu++) {
        if (cpu_counts_as_online(cpu) && cpu_unfit(cpu)) {
            return false;
        }
    }
    return true;
}

/* Under cpu_sec_lock: once a user process was allowed, an unfit CPU stays
 * out. Before that it may come up; its being online then refuses them. */
static bool cpu_may_go_online_locked(uint32_t cpu)
{
    return !(users_admitted && policy_strict() && cpu < MAX_CPUS && cpu_unfit(cpu));
}

bool cpu_security_user_allowed(void)
{
    irq_flags_t flags = spin_lock_irqsave(&cpu_sec_lock);
    const bool fit = users_fit_locked();
    if (fit) {
        users_admitted = true;
    }
    spin_unlock_irqrestore(&cpu_sec_lock, flags);
    return fit;
}

bool cpu_security_go_online(uint32_t cpu)
{
    irq_flags_t flags = spin_lock_irqsave(&cpu_sec_lock);
    const bool ok = cpu_may_go_online_locked(cpu);
    if (ok) {
        smp_set_cpu_online(cpu, true);
    }
    spin_unlock_irqrestore(&cpu_sec_lock, flags);
    return ok;
}

#if defined(ENABLE_BOOT_TESTS)
bool cpu_security_test_would_go_online(uint32_t cpu)
{
    irq_flags_t flags = spin_lock_irqsave(&cpu_sec_lock);
    const bool ok = cpu_may_go_online_locked(cpu);
    spin_unlock_irqrestore(&cpu_sec_lock, flags);
    return ok;
}

bool cpu_security_test_set_admitted(bool admitted)
{
    irq_flags_t flags = spin_lock_irqsave(&cpu_sec_lock);
    const bool was = users_admitted;
    users_admitted = admitted;
    spin_unlock_irqrestore(&cpu_sec_lock, flags);
    return was;
}
#endif

void cpu_security_report(void)
{
    uint32_t read = 0, up = 0, unfit = 0;

    for (uint32_t cpu = 0; cpu < cpu_count && cpu < MAX_CPUS; cpu++) {
        if (!cpu_is_online(cpu)) {
            continue;
        }
        up++;
        const struct cpu_security s = cpu_security_get(cpu);
        if (!s.done) {
            unfit++;
            WARN("cpu-security: CPU %u is up but did not report", cpu);
            continue;
        }
        read++;
        INFO("cpu-security: CPU %u MIDR 0x%08lx (part 0x%03x r%up%u) CSV3=%u CSV2=%u "
             "PAN=%u SSBS=%u history %u rounds",
             cpu, (unsigned long)s.midr, MIDR_PART(s.midr), MIDR_VARIANT(s.midr),
             MIDR_REVISION(s.midr), s.csv3, s.csv2, s.pan, s.ssbs, s.bhb_rounds);
        if (s.csv3 == 0 || s.pan == 0) {
            unfit++;
#if defined(PLATFORM_QEMU_VIRT)
            WARN("cpu-security: CPU %u reports %s; a board would start no user process",
                 cpu, s.csv3 == 0 ? "CSV3=0" : "no PAN");
#else
            ERROR("cpu-security: CPU %u reports %s: no user process will be started",
                  cpu, s.csv3 == 0 ? "CSV3=0" : "no PAN");
#endif
        }
    }
    INFO("cpu-security: CSV3 read on %u of %u CPUs; PAN on (SPAN=0); speculative store "
         "bypass off in handlers (DSSBS=0); history loop %u rounds on entry from EL0; "
         "user processes %s",
         read, up, __atomic_load_n(&spectre_bhb_rounds, __ATOMIC_RELAXED),
         cpu_security_user_allowed() ? "allowed" : "REFUSED");
    (void)unfit;
}
