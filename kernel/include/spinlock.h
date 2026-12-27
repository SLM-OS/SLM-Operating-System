/*
 * spinlock.h - Spinlocks and synchronization primitives for SLM-OS
 *
 * Provides spinlocks and ticket locks for multi-core synchronization.
 * Uses ARM64 exclusive load/store instructions for atomic operations.
 */

#ifndef SPINLOCK_H
#define SPINLOCK_H

#include <stdint.h>
#include "cacheline.h"  /* CACHE_LINE_SIZE: one line per SPINLOCK_ARRAY element */
#include "platform.h"   /* For PLATFORM_JETSON_ORIN_NANO (SPINLOCK_SKIP_LOCKING) */

/*
 * On Pi 5 and Jetson, the exclusive monitor works but ONLY after the MMU
 * is enabled.
 * Pre-MMU, memory is non-cacheable and ldaxr/stxr hang on Cortex-A76.
 * A runtime flag (spinlock_hw_enabled) gates real locking: set to true
 * by vmm_init() after MMU enable. Before that, spinlocks use barriers only.
 */
#if defined(SPINLOCK_SKIP_LOCKING)
#define SPINLOCK_SKIP_LOCKING 1
#endif

/*
 * Runtime flag: when false, spin_lock/spin_unlock use barriers only.
 * Set to true after MMU is enabled and exclusive monitor is functional.
 * Declared in spinlock.h, defined in vmm.c (set after MMU enable).
 */
#if !defined(SPINLOCK_SKIP_LOCKING)
extern volatile int spinlock_hw_enabled;
#endif

#if defined(PLATFORM_X86_64)
/*
 * Memory barrier macros for x86-64.
 *
 * x86-64 has a strong memory model: stores are not reordered with other
 * stores, loads are not reordered with other loads. Only store-load
 * reordering occurs. MFENCE provides a full barrier.
 */
#define dmb(opt)    __asm__ volatile("" ::: "memory")   /* compiler barrier suffices for most */
#define dsb(opt)    __asm__ volatile("mfence" ::: "memory")
#define isb()       __asm__ volatile("" ::: "memory")

#define smp_mb()    __asm__ volatile("mfence" ::: "memory")
#define smp_rmb()   __asm__ volatile("lfence" ::: "memory")
#define smp_wmb()   __asm__ volatile("sfence" ::: "memory")
#define barrier()   __asm__ volatile("" ::: "memory")

#else /* ARM64 */
/*
 * Memory barrier macros for ARM64.
 *
 * DMB (Data Memory Barrier) - ensures memory accesses complete
 * DSB (Data Synchronization Barrier) - ensures memory + cache ops complete
 * ISB (Instruction Synchronization Barrier) - flushes pipeline
 */
#define dmb(opt)    __asm__ volatile("dmb " #opt ::: "memory")
#define dsb(opt)    __asm__ volatile("dsb " #opt ::: "memory")
#define isb()       __asm__ volatile("isb" ::: "memory")

#define smp_mb()    dmb(ish)
#define smp_rmb()   dmb(ishld)
#define smp_wmb()   dmb(ishst)
#define barrier()   __asm__ volatile("" ::: "memory")
#endif /* PLATFORM_X86_64 */

/*
 * ============================================================================
 * Simple Spinlock
 * ============================================================================
 *
 * Basic test-and-set spinlock using ARM64 exclusive load/store.
 * Simple but unfair under contention (no FIFO ordering).
 */

#if defined(CONFIG_LOCKDEP)
/*
 * Lockdep-lite (LOCKDEP=ON, debug and boot-test kernels only;
 * docs/lockdep.md, kernel/include/lockdep.h).
 *
 * A lockdep_key names a lock class. Each key is a static object made at
 * one source site by LOCKDEP_KEY()/LOCKDEP_SITE() (a C23 `static`
 * compound literal), so its address is unique per site and identical
 * names in different files never merge:
 *   - DEFINE_SPINLOCK(x) / SPINLOCK_INIT_NAMED("x") / spin_init_named():
 *     class "x";
 *   - SPINLOCK_INIT and spin_init(): class keyed by the init site
 *     ("file.c:123"), shared by every lock initialised there;
 *   - lockdep_set_class(): class named at run time, one per call site
 *     (arrays such as rq_lock[]);
 *   - a lock never initialised through any of these (zero-filled
 *     memory) takes the site of its first acquisition as its class
 *     ("anon@file.c:123").
 * The same struct names call sites in reports.
 */
struct lockdep_key {
    const char *name;
    volatile uint16_t cls;      /* class index + 1; 0 until first use */
    uint16_t flags;             /* LOCKDEP_F_* given at the key's site */
};

#define LOCKDEP_F_SEEDED  0x2u  /* seeded-violation test class */

#define LOCKDEP_STR_(x) #x
#define LOCKDEP_STR(x)  LOCKDEP_STR_(x)
/* __extension__: the Lua target builds with an older -std, where a static
 * compound literal is a pedantic warning. clang 18 (used only by
 * `make check-braces`, which parses and never builds) has no static
 * compound literals, so it sees a placeholder of the same type. */
#if defined(__clang__)
#define LOCKDEP_KEY(n, f) ((struct lockdep_key *)0)
#else
#define LOCKDEP_KEY(n, f) \
    (__extension__ &(static struct lockdep_key){ .name = (n), .flags = (f) })
#endif
#define LOCKDEP_SITE() LOCKDEP_KEY(__FILE_NAME__ ":" LOCKDEP_STR(__LINE__), 0)
#endif

typedef struct {
    volatile uint32_t lock;
#if defined(CONFIG_LOCKDEP)
    uint32_t ld_owner;              /* holder token (CPU + sequence), 0 = not tracked */
    struct lockdep_key *ld_key;     /* class key; NULL until first use */
    struct lockdep_key *ld_site;    /* site of the current holder's acquisition */
#endif
} spinlock_t;

/*
 * Arrays of spinlocks: one cache line per lock (#1263).
 *
 * `spinlock_t` is a single uint32_t, so consecutive instances share a
 * cache line, which is also one exclusives reservation granule. Measured
 * (#1263): in an R3 wake test kernel on Jetson CPUs 4 and 5 waited up to
 * 6.7 ms for their own free run-queue lock; with a line per lock none did.
 * Inferred, not measured: another CPU's store to lock j in the line clears
 * the LDAXR reservation on lock i, so its STXR fails (docs/scheduler.md).
 * Aligning the array as a whole does not help: every element needs its
 * own line.
 *
 * Always declare an array of spinlocks with SPINLOCK_ARRAY and reach an
 * element through SPINLOCK_AT, which yields the `spinlock_t *` every
 * spin_* function takes:
 *
 *     static SPINLOCK_ARRAY(rq_lock, MAX_CPUS);
 *     spin_lock(SPINLOCK_AT(rq_lock, cpu));
 *
 * The element is a struct, so `&rq_lock[cpu]` passed to spin_lock() is a
 * compile error rather than a silently packed lock.
 *
 * The same concern applies when a struct embeds a spinlock_t next to
 * data other CPUs write: align the struct to CACHE_LINE_SIZE and keep
 * the lock's line free of unrelated hot words.
 */
typedef struct {
    spinlock_t lock;
} CACHE_LINE_ALIGNED spinlock_padded_t;

_Static_assert(sizeof(spinlock_padded_t) == CACHE_LINE_SIZE &&
               _Alignof(spinlock_padded_t) == CACHE_LINE_SIZE,
               "each SPINLOCK_ARRAY element must be exactly one cache line");

#define SPINLOCK_ARRAY(name, count)     spinlock_padded_t name[count]
#define SPINLOCK_AT(name, index)        (&(name)[(index)].lock)

#if defined(CONFIG_LOCKDEP)
#define SPINLOCK_INIT { .lock = 0, .ld_key = LOCKDEP_SITE() }
#define SPINLOCK_INIT_NAMED(n) { .lock = 0, .ld_key = LOCKDEP_KEY((n), 0) }
#else
#define SPINLOCK_INIT { .lock = 0 }
#define SPINLOCK_INIT_NAMED(n) SPINLOCK_INIT
#endif

/* A spinlock whose lockdep class is its variable name. */
#define DEFINE_SPINLOCK(v) spinlock_t v = SPINLOCK_INIT_NAMED(#v)

/*
 * Spinlock primitives. With LOCKDEP=ON the functions below are the raw
 * arch_spin_* operations and spin_* are the lockdep wrappers at the end
 * of this file; with it off they are spin_* themselves, so production
 * code compiles exactly as before.
 */
#if defined(CONFIG_LOCKDEP)
#define SPIN_RAW(name) arch_##name
#else
#define SPIN_RAW(name) name
#endif

/*
 * Initialize a spinlock.
 */
static inline void SPIN_RAW(spin_init)(spinlock_t *lock)
{
    lock->lock = 0;
}

/*
 * Acquire a spinlock.
 * Spins until the lock is acquired.
 *
 * On Pi 5 and Jetson, the exclusive monitor requires cacheable memory
 * (MMU enabled).
 * Before MMU init, spinlock_hw_enabled is 0 and spin_lock uses barrier-only
 * fallback. After vmm_init() enables the MMU, spinlock_hw_enabled is set to 1
 * and real ldaxr/stxr operations are used.
 */
static inline void SPIN_RAW(spin_lock)(spinlock_t *lock)
{
#if defined(PLATFORM_X86_64)
    /* x86-64: test-and-set spinlock using LOCK XCHG */
    uint32_t val = 1;
    while (__atomic_exchange_n(&lock->lock, val, __ATOMIC_ACQUIRE) != 0) {
        /* Spin on read (avoids bus lock contention) until lock looks free */
        while (__atomic_load_n(&lock->lock, __ATOMIC_RELAXED) != 0) {
            __asm__ volatile("pause" ::: "memory");
        }
    }
#elif defined(SPINLOCK_SKIP_LOCKING)
    /* Jetson: skip locking, just barrier for memory ordering */
    (void)lock;
    dmb(ish);
#else
    /* Before MMU enable, exclusive monitor doesn't work (non-cacheable memory).
     * Use barrier-only fallback until vmm_init sets spinlock_hw_enabled. */
    if (!spinlock_hw_enabled) {
        (void)lock;
        dmb(ish);
        return;
    }

    uint32_t tmp;

    /* Use WFE for low-power spinning. The lock word is Normal WB Inner
     * Shareable memory, so the waiter sees the STLR in spin_unlock
     * through hardware coherency and the global monitor; no cache
     * maintenance is needed (#1193). */
    __asm__ volatile(
        "   sevl\n"                     /* Set event locally (avoid initial WFE block) */
        "1: wfe\n"                      /* Wait for event (low power spin) */
        "   ldaxr   %w0, [%1]\n"        /* Load-acquire exclusive */
        "   cbnz    %w0, 1b\n"          /* If locked, retry */
        "   stxr    %w0, %w2, [%1]\n"   /* Try to store 1 (locked) */
        "   cbnz    %w0, 1b\n"          /* If store failed, retry */
        : "=&r"(tmp)
        : "r"(&lock->lock), "r"(1)
        : "memory"
    );
#endif
}

/*
 * Boot-test kernels only (#1367): spin_trylock() on the lock at
 * spin_trylock_test_lock executes CLREX between its LDAXR and STXR on
 * the next spin_trylock_test_clrex attempts, which makes those STXRs
 * fail exactly as an exception return between the pair does. Defined in
 * kernel/tests/test_percpu_layout.c; production images have no hook.
 */
#if defined(ENABLE_BOOT_TESTS) && !defined(PLATFORM_X86_64) && !defined(SPINLOCK_SKIP_LOCKING)
extern spinlock_t *volatile spin_trylock_test_lock;
extern volatile uint32_t spin_trylock_test_clrex;
#endif

/*
 * Try to acquire a spinlock without blocking.
 * Returns: 1 if lock acquired, 0 if the lock was seen held.
 *
 * Contract: strong (#1367). A 0 return means the lock word was observed
 * non-zero; spin_trylock never fails on a free lock. The owner chose
 * strong over "may fail spuriously" because every caller reads 0 as
 * "someone holds it": slm_gpu_try_run_with_input counts it as dispatch
 * contention and falls back to the CPU path, pmm_verify_tick skips its
 * walk, smp.c's boot self-test and the trylock tests assert that a free
 * lock is taken, and the kprintf/SWO_DIAG loops only retry. No caller
 * wants a spurious failure, and a weak contract would put a retry loop
 * in each of them.
 *
 * ARM64: a store-exclusive can fail without another CPU taking the lock
 * (the local monitor is cleared by an exception return, e.g. a timer
 * IRQ landing between LDAXR and STXR, or by CLREX; on QEMU TCG by other
 * events too). The loop below therefore retries the LDAXR/STXR pair
 * while the loaded value is 0 and only the STXR failed; it returns 0
 * only when LDAXR loads a non-zero word. The retry ends as soon as
 * another CPU takes the lock (the reload sees it held).
 * x86-64: XCHG has no spurious failure, so it is already strong.
 * Regression test: test_spin_trylock_strong_under_stxr_failure.
 */
static inline int SPIN_RAW(spin_trylock)(spinlock_t *lock)
{
#if defined(PLATFORM_X86_64)
    return __atomic_exchange_n(&lock->lock, 1, __ATOMIC_ACQUIRE) == 0;
#elif defined(SPINLOCK_SKIP_LOCKING)
    (void)lock;
    dmb(ish);
    return 1;
#else
    if (!spinlock_hw_enabled) {
        (void)lock;
        dmb(ish);
        return 1;
    }

    uint32_t tmp, result;

    /*
     * One instruction sequence for production and boot-test kernels: the
     * test kernel inserts only the hook (HOOK, three instructions before
     * the STXR); the load, the held test, the store and the retry branch
     * are the same text. scripts/check-trylock-strong.sh checks the
     * production build of this sequence (the STXR's failure branch goes
     * back to the LDAXR), and test_spin_trylock_strong_under_stxr_failure
     * runs the test build with forced STXR failures.
     */
#define SPIN_TRYLOCK_ASM(HOOK)                                               \
        "1: ldaxr   %w[tmp], [%[addr]]\n"                                    \
        "   cbnz    %w[tmp], 3f\n"          /* held: fail */                 \
        HOOK                                                                 \
        "2: stxr    %w[tmp], %w[one], [%[addr]]\n"                           \
        "   cbnz    %w[tmp], 1b\n"          /* free, only the STXR failed: retry */ \
        "   mov     %w[res], #1\n"                                           \
        "   b       4f\n"                                                    \
        "3: mov     %w[res], #0\n"                                           \
        "4:\n"
#if defined(ENABLE_BOOT_TESTS)
    uint32_t inject = (lock == spin_trylock_test_lock) ? spin_trylock_test_clrex : 0;

    __asm__ volatile(
        SPIN_TRYLOCK_ASM("   cbz     %w[inj], 2f\n"   /* test hook: force an STXR failure */
                         "   sub     %w[inj], %w[inj], #1\n"
                         "   clrex\n")
        : [tmp] "=&r"(tmp), [res] "=&r"(result), [inj] "+r"(inject)
        : [addr] "r"(&lock->lock), [one] "r"(1)
        : "memory"
    );
    if (lock == spin_trylock_test_lock) {
        spin_trylock_test_clrex = inject;
    }
#else
    __asm__ volatile(
        SPIN_TRYLOCK_ASM("")
        : [tmp] "=&r"(tmp), [res] "=&r"(result)
        : [addr] "r"(&lock->lock), [one] "r"(1)
        : "memory"
    );
#endif
#undef SPIN_TRYLOCK_ASM

    return result;
#endif
}

/*
 * Release a spinlock.
 */
static inline void SPIN_RAW(spin_unlock)(spinlock_t *lock)
{
#if defined(PLATFORM_X86_64)
    __atomic_store_n(&lock->lock, 0, __ATOMIC_RELEASE);
#elif defined(SPINLOCK_SKIP_LOCKING)
    (void)lock;
    dmb(ish);
#else
    if (!spinlock_hw_enabled) {
        (void)lock;
        dmb(ish);
        return;
    }

    __asm__ volatile(
        "   stlr    wzr, [%0]\n"
        "   sev\n"
        :
        : "r"(&lock->lock)
        : "memory"
    );
#endif
}

/*
 * Check if a spinlock is currently held.
 * Note: This is racy and should only be used for debugging.
 */
static inline int spin_is_locked(spinlock_t *lock)
{
    return lock->lock != 0;
}

/*
 * ============================================================================
 * Ticket Lock
 * ============================================================================
 *
 * Fair spinlock using a ticket system. Waiters are served in FIFO order.
 * Better than simple spinlock under contention.
 */

typedef struct {
    volatile uint16_t next;     /* Next ticket to be issued */
    volatile uint16_t owner;    /* Ticket currently being served */
} ticket_lock_t;

#define TICKET_LOCK_INIT { .next = 0, .owner = 0 }

/*
 * Initialize a ticket lock.
 */
static inline void ticket_init(ticket_lock_t *lock)
{
    lock->next = 0;
    lock->owner = 0;
}

/*
 * Acquire a ticket lock.
 * Waiters are served in FIFO order.
 */
static inline void ticket_lock(ticket_lock_t *lock)
{
#if defined(PLATFORM_X86_64)
    /* x86-64: atomic fetch-and-add using LOCK XADD */
    uint16_t ticket;
    __asm__ volatile(
        "lock xaddw %0, %1"
        : "=r"(ticket), "+m"(lock->next)
        : "0"((uint16_t)1)
        : "memory"
    );
    while (lock->owner != ticket) {
        __asm__ volatile("pause" ::: "memory");
    }
#else
    uint32_t status;
    uint16_t ticket;
    uint16_t next_ticket;

    /* Atomically fetch and increment the next ticket */
    __asm__ volatile(
        "1: ldaxrh  %w0, [%3]\n"        /* Load-acquire exclusive (next) */
        "   add     %w1, %w0, #1\n"     /* Increment */
        "   stxrh   %w2, %w1, [%3]\n"   /* Store exclusive (status separate) */
        "   cbnz    %w2, 1b\n"          /* Retry if failed */
        : "=&r"(ticket), "=&r"(next_ticket), "=&r"(status)
        : "r"(&lock->next)
        : "memory"
    );

    /* Wait until our ticket is called.
     *
     * Use load-acquire (LDARH) when re-reading owner after WFE returns:
     * this provides the acquire barrier in-line with the load, so we can
     * drop the separate dmb(ish) that used to follow the spin loop.
     * A plain volatile read followed by dmb was susceptible to a stale
     * cached value being compared before the barrier took effect.
     */
    {
        uint16_t seen;
        while (1) {
            __asm__ volatile("ldarh %w0, [%1]"
                : "=r"(seen)
                : "r"(&lock->owner)
                : "memory");
            if (seen == ticket) {
                break;
            }
            __asm__ volatile("wfe" ::: "memory");
        }
    }
#endif
}

/*
 * Release a ticket lock.
 */
static inline void ticket_unlock(ticket_lock_t *lock)
{
    uint16_t next_owner = lock->owner + 1;

#if defined(PLATFORM_X86_64)
    barrier();
    lock->owner = next_owner;
#else
    /* Release barrier then update owner */
    dmb(ish);
    lock->owner = next_owner;

    /* Wake waiters */
    __asm__ volatile("sev" ::: "memory");
#endif
}

/*
 * ============================================================================
 * IRQ-safe Spinlocks
 * ============================================================================
 *
 * Spinlocks that disable interrupts to prevent deadlock when a lock
 * is held by thread context and an interrupt handler tries to acquire it.
 */

typedef uint64_t irq_flags_t;

/*
 * Disable IRQs and save previous state.
 *
 * Masks every interrupt class the timer tick can arrive as: IRQ, plus FIQ
 * on a PI5_FIQ_TIMER build (#1440). The tick takes sleep_queue_lock,
 * run-queue and steal-deque locks and can preempt through the
 * trampoline, so a spin_lock_irqsave section it could interrupt would
 * spin on its own lock or be preempted holding it. The saved word is the
 * whole DAIF, so irq_restore puts both bits back.
 *
 * On the shipped Pi 5 firmware the tick is an IRQ even on a
 * PI5_FIQ_TIMER build: the patched BL31 puts the PPIs in Group 1 NS, the
 * tick is PPI 26 (CNTHP, EL2/VHE) and el1_fiq_handler dispatches only
 * PPI 30 (sched_diag[].fiq_tick counts timer FIQs per CPU; the kernel
 * test test_s5_irqsave_section_blocks_tick prints them). Masking F here,
 * in arch_irq_disable and in resched_trampoline keeps the option
 * consistent with its own unmask sites (idle, task entry, scheduler
 * start), which clear I and F together.
 */
static inline irq_flags_t irq_save(void)
{
    irq_flags_t flags;
#if defined(PLATFORM_X86_64)
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(flags) :: "memory");
#elif defined(PI5_FIQ_TIMER)
    __asm__ volatile(
        "mrs    %0, daif\n"
        "msr    daifset, #3\n"      /* Set IRQ and FIQ mask bits */
        : "=r"(flags)
        :
        : "memory"
    );
#else
    __asm__ volatile(
        "mrs    %0, daif\n"
        "msr    daifset, #2\n"      /* Set IRQ mask bit */
        : "=r"(flags)
        :
        : "memory"
    );
#endif
    return flags;
}

/*
 * Mask every interrupt class that can reach scheduler_tick and so a nested
 * schedule() (ADR 0008 part 1): IRQ, plus FIQ where the Pi 5 tick is an FIQ
 * (PI5_FIQ_TIMER). The saved word is the whole DAIF (RFLAGS on x86), so
 * irq_restore and rq_unlock_irqrestore restore it exactly. schedule() and
 * task_current() (#1505) both use it, so the two cannot diverge. The
 * PI5_FIQ_TIMER branch is compile-checked only: no PI5_FIQ_TIMER image has
 * been booted since it was added (scheduler gauntlet #1365, S2).
 */
static inline irq_flags_t irq_save_tick(void)
{
#if defined(PI5_FIQ_TIMER) && !defined(PLATFORM_X86_64)
    irq_flags_t f;
    __asm__ volatile("mrs %0, daif\n\tmsr daifset, #3" : "=r"(f) :: "memory");
    return f;
#else
    return irq_save();
#endif
}

/*
 * Restore IRQ state.
 */
static inline void irq_restore(irq_flags_t flags)
{
#if defined(PLATFORM_X86_64)
    __asm__ volatile("push %0; popfq" :: "r"(flags) : "memory", "cc");
#else
    __asm__ volatile(
        "msr    daif, %0\n"
        :
        : "r"(flags)
        : "memory"
    );
#endif
}

#if !defined(CONFIG_LOCKDEP)
/*
 * Acquire spinlock with IRQs disabled.
 *
 * SPINLOCK_SKIP_LOCKING (no platform defines it since #166) reduces this
 * to IRQ masking only. Jetson used to set it unconditionally, which let
 * CPUs race on PMM free lists once SMP was up; Jetson and Pi 5 now run
 * real LDAXR/STXR once vmm_init sets spinlock_hw_enabled.
 */
static inline irq_flags_t spin_lock_irqsave(spinlock_t *lock)
{
    irq_flags_t flags = irq_save();
#if !defined(SPINLOCK_SKIP_LOCKING)
    spin_lock(lock);
#else
    (void)lock;  /* Suppress unused parameter warning */
#endif
    return flags;
}

/*
 * Release spinlock and restore IRQ state.
 */
static inline void spin_unlock_irqrestore(spinlock_t *lock, irq_flags_t flags)
{
#if !defined(SPINLOCK_SKIP_LOCKING)
    spin_unlock(lock);
#else
    (void)lock;  /* Suppress unused parameter warning */
#endif
    irq_restore(flags);
}
#endif /* !CONFIG_LOCKDEP */

/*
 * Lockdep wrappers (LOCKDEP=ON). Every call site passes its own static
 * site key ("file.c:123"), which names the site in reports and is the
 * class of a lock that was never initialised. The checks run before the
 * raw lock is taken, so a self-deadlock is reported before it spins; the
 * held entry is pushed after the lock is taken and popped before it is
 * released. spin_lock_nested() / spin_lock_irqsave_nested() take a
 * subclass for a deliberate nesting of two locks of one class (for
 * example two run-queue locks taken in CPU order): the recursion check
 * only fires for the same class and the same subclass.
 */
#if defined(CONFIG_LOCKDEP)
void lockdep_acquire(spinlock_t *lock, struct lockdep_key *site, uint32_t subclass);
void lockdep_acquired(spinlock_t *lock, struct lockdep_key *site, uint32_t subclass);
void lockdep_try_acquired(spinlock_t *lock, struct lockdep_key *site);
void lockdep_release(spinlock_t *lock, struct lockdep_key *site);

static inline void lockdep_spin_init(spinlock_t *lock, struct lockdep_key *key)
{
    arch_spin_init(lock);
    lock->ld_owner = 0;
    lock->ld_key = key;
    lock->ld_site = (struct lockdep_key *)0;
}

static inline void lockdep_spin_lock(spinlock_t *lock, struct lockdep_key *site,
                                     uint32_t subclass)
{
    lockdep_acquire(lock, site, subclass);
    arch_spin_lock(lock);
    lockdep_acquired(lock, site, subclass);
}

static inline int lockdep_spin_trylock(spinlock_t *lock, struct lockdep_key *site)
{
    int ok = arch_spin_trylock(lock);
    if (ok) {
        lockdep_try_acquired(lock, site);
    }
    return ok;
}

static inline void lockdep_spin_unlock(spinlock_t *lock, struct lockdep_key *site)
{
    lockdep_release(lock, site);
    arch_spin_unlock(lock);
}

static inline irq_flags_t lockdep_spin_lock_irqsave(spinlock_t *lock,
                                                    struct lockdep_key *site,
                                                    uint32_t subclass)
{
    irq_flags_t flags = irq_save();
    lockdep_spin_lock(lock, site, subclass);
    return flags;
}

static inline void lockdep_spin_unlock_irqrestore(spinlock_t *lock, irq_flags_t flags,
                                                  struct lockdep_key *site)
{
    lockdep_spin_unlock(lock, site);
    irq_restore(flags);
}

#define spin_init(l)                   lockdep_spin_init((l), LOCKDEP_SITE())
#define spin_init_named(l, n)          lockdep_spin_init((l), LOCKDEP_KEY((n), 0))
#define spin_lock(l)                   lockdep_spin_lock((l), LOCKDEP_SITE(), 0)
#define spin_lock_nested(l, s)         lockdep_spin_lock((l), LOCKDEP_SITE(), (s))
#define spin_trylock(l)                lockdep_spin_trylock((l), LOCKDEP_SITE())
#define spin_unlock(l)                 lockdep_spin_unlock((l), LOCKDEP_SITE())
#define spin_lock_irqsave(l)           lockdep_spin_lock_irqsave((l), LOCKDEP_SITE(), 0)
#define spin_lock_irqsave_nested(l, s) lockdep_spin_lock_irqsave((l), LOCKDEP_SITE(), (s))
#define spin_unlock_irqrestore(l, f)   lockdep_spin_unlock_irqrestore((l), (f), LOCKDEP_SITE())
/* Before a loop that spins on spin_trylock() until it succeeds: the loop
 * is a blocking acquisition, so it gets the order and IRQ checks of
 * spin_lock() here (the successful trylock then pushes the held entry). */
#define lockdep_spin_wait(l)           lockdep_acquire((l), LOCKDEP_SITE(), 0)
#define lockdep_spin_wait_nested(l, s) lockdep_acquire((l), LOCKDEP_SITE(), (s))
#else
#define lockdep_spin_wait(l)           ((void)0)
#define lockdep_spin_wait_nested(l, s) ((void)0)
#define spin_init_named(l, n)          spin_init(l)
#define spin_lock_nested(l, s)         spin_lock(l)
#define spin_lock_irqsave_nested(l, s) spin_lock_irqsave(l)
#endif /* CONFIG_LOCKDEP */

#endif /* SPINLOCK_H */
