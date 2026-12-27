/*
 * uaccess.h - the only two ways kernel code reads or writes user memory
 * (ADR 0019 section 3.2, #1673).
 *
 * copy_from_user() and copy_to_user() check that the whole range lies in the
 * user window [USER_VA_BASE, USER_VA_LIMIT), then copy with unprivileged
 * loads and stores (LDTR/STTR, kernel/arch/arm64/user_copy.S). Those are
 * checked with EL0's permissions, at EL1 (QEMU) and at EL2 with E2H and TGE
 * set (Pi 5, Jetson), so the page tables of the calling task decide: an
 * address that is not mapped, not mapped for EL0, or read-only for a store
 * faults. The fault resumes at a fixup address (user_copy_fixup(), called by
 * the EL1 synchronous exception handler) and the routine returns an error.
 * Nothing is validated before the copy and read again afterwards: a handler
 * copies its arguments once and checks the copy.
 *
 * Every other kernel access to user memory faults, because the kernel runs
 * with PSTATE.PAN set (kernel/include/cpu_security.h).
 *
 * The routines may be called with interrupts on. They read the page tables
 * of the task that is current when each instruction runs, so they belong in
 * a system call handler of that task. Called from a kernel task they return
 * an error: its table has no user mappings.
 *
 * ARM64 only. x86-64 has no user mode in SLM-OS (ADR 0019 "x86-64 is not
 * covered") and builds neither the system call handlers nor this.
 */

#ifndef UACCESS_H
#define UACCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* True if [va, va + len) lies inside the user window. len 0 is inside if va
 * is. Touches no memory. */
bool user_range_ok(uint64_t va, uint64_t len);

/* Both: 0 if all len bytes were copied, -1 if the range is not inside the
 * user window or an access faulted. After -1 the destination may hold the
 * bytes copied before the fault. len 0 copies nothing and returns 0. */
int copy_from_user(void *dst, const void *usrc, size_t len);
int copy_to_user(void *udst, const void *src, size_t len);

/*
 * Copies a NUL-terminated string of at most max bytes, NUL included, reading
 * no byte after the NUL. Returns the length without the NUL; -1 if a byte
 * was outside the user window or faulted; -2 if the first max bytes hold no
 * NUL. dst has room for max bytes.
 */
long strncpy_from_user(char *dst, const char *usrc, size_t max);

struct trap_frame;

/*
 * For the EL1 synchronous exception handler. True if the exception is a
 * translation, access-flag or permission fault taken by one of the copy
 * routines' unprivileged accesses: frame->elr then names the fixup address
 * and the handler returns. Anything else is false and stays fatal.
 */
bool user_copy_fixup(struct trap_frame *frame, uint64_t esr, uint64_t far);

#if defined(ENABLE_BOOT_TESTS)
/* What the copy routines refused, counted where it is refused. */
struct uaccess_stats {
    uint64_t range_refused;     /* ranges not inside the user window */
    uint64_t faults_fixed;      /* faults resumed at a fixup address */
    uint64_t last_esr;          /* of the last such fault */
    uint64_t last_far;
};
/* The saved PSTATE of the last fixed fault taken on each CPU: what the code
 * that called the copy routine was running with (bit 12 is SSBS). */
extern uint64_t uaccess_test_fault_spsr[];
struct uaccess_stats uaccess_stats_get(void);

/*
 * A read of one user byte the way a careless handler would do it: a plain
 * load, not LDTR. With PAN set it faults, and the fixup makes it return -1;
 * without PAN it returns the byte. Only the PAN test calls it.
 */
int user_direct_read_for_test(const void *usrc);
#endif

#endif /* UACCESS_H */
