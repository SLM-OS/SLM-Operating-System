/*
 * fault_dump.h - Serialized exception and panic dumps.
 *
 * A dump (panic(), the EL1 page-fault dump, the x86-64 exception dump,
 * the SLOT_TRACE bad-SP dump) runs between fault_dump_begin() and
 * fault_dump_end(). Inside that window:
 *
 *   - At most one CPU holds the dump lock. A second CPU that faults waits
 *     until the holder ends its dump, or until the holder has printed
 *     nothing for FAULT_DUMP_STALL_MS (default 50 ms, measured with the
 *     generic timer / TSC counter, not a loop count), or until
 *     FAULT_DUMP_CAP_MS in all; then it dumps anyway. A holder that
 *     faulted or hung mid-dump therefore delays another CPU's dump by
 *     about 50 ms at most and never blocks it.
 *   - Every line the dumping CPU prints starts with "[cpuN] ", so even a
 *     dump printed without the lock stays attributable line by line.
 *   - The dumping CPU's uart_puts()/uart_printf() skip the UART lock (a
 *     faulted holder of that lock cannot block the dump), and the dump
 *     holds the UART lock itself when it can get it within
 *     FAULT_DUMP_UART_WAIT_MS, so other CPUs' ordinary prints do not
 *     split dump lines. Those prints wait only while the holder keeps
 *     printing: after FAULT_DUMP_STALL_MS of silence they go out without
 *     the UART lock, so a holder that stops mid-dump cannot silence the
 *     console.
 *   - A fault or a panic() inside a dump does not start another dump:
 *     its handler gets FAULT_DUMP_NESTED and calls
 *     fault_dump_nested_halt(), which prints one line and stops the CPU
 *     (#1866). What the first dump printed stays the last word.
 *
 * Callers run with IRQs masked. Before vmm_init sets spinlock_hw_enabled
 * (pre-MMU, only the boot CPU runs) the lock is skipped: exclusive
 * accesses to non-cacheable memory abort on Cortex-A78AE. With no timer
 * frequency yet, the wait is skipped too. Both cases still prefix lines.
 * See docs/testing.md "Fault dumps".
 */

#ifndef FAULT_DUMP_H
#define FAULT_DUMP_H

#include <stdbool.h>
#include <stdint.h>

#define FAULT_DUMP_STALL_MS      50u
#define FAULT_DUMP_CAP_MS        5000u
#define FAULT_DUMP_UART_WAIT_MS  20u

/* How this CPU entered the dump (fault_dump_begin's result). */
typedef enum {
    FAULT_DUMP_ACQUIRED = 0,    /* took the dump lock */
    FAULT_DUMP_NESTED   = 1,    /* already held it (fault inside a dump) */
    FAULT_DUMP_STALLED  = 2,    /* holder silent FAULT_DUMP_STALL_MS: dumped anyway */
    FAULT_DUMP_CAPPED   = 3,    /* waited FAULT_DUMP_CAP_MS in all: dumped anyway */
    FAULT_DUMP_NOLOCK   = 4,    /* pre-MMU or no timer: no lock taken */
} fault_dump_entry_t;

/* The lock. One instance serves every dump; tests use their own. */
struct fault_dump_lock {
    volatile uint32_t owner;        /* 0 = free, else CPU id + 1 */
    volatile uint64_t progress;     /* holder's counter value at its last line */
};

/* Start a dump on this CPU (IRQs already masked). On FAULT_DUMP_NESTED this
 * CPU was dumping already: the caller must not dump, but call
 * fault_dump_nested_halt(). Every other result means "dump now": STALLED,
 * CAPPED and NOLOCK only say that no lock keeps other CPUs' dumps out, a
 * line saying so has been printed, and fault_dump_end() releases only what
 * was taken. A handler that has begun its dump and ends in a panic calls
 * panic_in_dump() (debug.h), not panic(). */
[[nodiscard]] fault_dump_entry_t fault_dump_begin(void);

/* The answer to FAULT_DUMP_NESTED: print one line, end this CPU's dump
 * without fault_dump_end()'s line (locks released, CPU reported stopped,
 * and offline unless it is CPU 0) and halt. It follows no pointer that the
 * first dump followed: it uses its arguments and per-CPU static state. A
 * fault in here too ends without a line, and one after that halts at once,
 * so the depth is bounded.
 *   what      a string literal: what happened inside the dump
 *   pc        ELR / RIP of the nested fault
 *   syndrome  ESR on ARM64, the vector on x86-64
 *   addr      FAR on ARM64, CR2 on x86-64 */
[[noreturn]] void fault_dump_nested_halt(const char *what, uint64_t pc,
                                         uint64_t syndrome, uint64_t addr);

/* How often `cpu` entered fault_dump_nested_halt() since boot. */
uint32_t fault_dump_nested(uint32_t cpu);

/* End this CPU's dump: release the lock and UART lock if held, stop
 * prefixing. Call after the last line, right before halting, and never
 * return to the interrupted task afterwards: this also reports the CPU as
 * stopped (cpu_par_cpu_lost, #1170). */
void fault_dump_end(void);

/* Number of dumps that ended (fault_dump_end(), or a nested halt) since boot. */
uint32_t fault_dump_completed(void);

/* Lock primitive, exposed for tests. `me` is the caller's CPU id.
 * stall_ticks / cap_ticks are counter ticks; now() reads the counter. */
fault_dump_entry_t fault_dump_lock_acquire(struct fault_dump_lock *l,
                                           uint32_t me,
                                           uint64_t stall_ticks,
                                           uint64_t cap_ticks,
                                           uint64_t (*now)(void));
void fault_dump_lock_release(struct fault_dump_lock *l, uint32_t me);

/* Bitmask of CPUs currently inside a dump; nonzero only while one is. */
extern volatile uint32_t fault_dump_cpus;

/* Output hook for kprintf.c: prints c, adding the "[cpuN] " prefix at
 * line starts when this CPU is dumping. */
void fault_dump_putc(char c);

/* True when this CPU is inside a dump (kprintf.c skips the UART lock). */
bool fault_dump_this_cpu(void);

/* True when lock l has an owner that has printed nothing for stall_ticks
 * at counter value now. Pure; used by fault_dump_holder_silent(). */
bool fault_dump_lock_silent(const struct fault_dump_lock *l, uint64_t now,
                            uint64_t stall_ticks);

/* True when a dump holds the dump lock and its holder has printed nothing
 * for FAULT_DUMP_STALL_MS. kprintf.c then stops waiting for the UART lock
 * the holder may still hold. */
bool fault_dump_holder_silent(void);

#if defined(FAULT_DUMP_SELFTEST)
/* Selftest only: CPU (id + 1, 0 = off) that stops for good in the middle
 * of its dump, after FAULT_DUMP_SELFTEST_STOP_LINES lines, without ending
 * it (kernel/tests/test_fault_dump.c). */
extern volatile uint32_t fault_dump_selftest_stop_cpu;
#define FAULT_DUMP_SELFTEST_STOP_LINES 12u

/* Selftest only: CPU (id + 1, 0 = off) that faults or panics inside its own
 * dump, at the end of a line, from line FAULT_DUMP_SELFTEST_NEST_LINES on.
 * It does so nest_limit times at most, so that a kernel that starts a new
 * dump each time still comes to an end; nest_hits counts them. */
extern volatile uint32_t fault_dump_selftest_nest_cpu;
extern volatile uint32_t fault_dump_selftest_nest_hits;
void fault_dump_selftest_reset_nest(uint32_t limit, bool panics);
/* The function that does it; the test prints its address. */
void fault_dump_selftest_go_wrong(bool panics);
/* Selftest only: called where cpu_par_cpu_lost() reads the task slot. On
 * the CPU above it faults, as a slot that cannot be read would. */
void fault_dump_selftest_slot_read(uint32_t cpu);
#define FAULT_DUMP_SELFTEST_NEST_LINES 6u
#endif

#endif /* FAULT_DUMP_H */
