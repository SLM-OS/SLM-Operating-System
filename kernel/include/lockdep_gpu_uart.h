/*
 * lockdep_gpu_uart.h - LOCKDEP check: no UART output under g_gpu_dispatch_lock
 *
 * The GPU dispatch lock (kernel/src/slm_ffi.c) is held with IRQs masked
 * for ~5 ms per dispatch; a UART line takes the UART lock and about 7 ms
 * at 115200 baud. The root CLAUDE.md bans unconditional UART lines on the
 * per-dispatch path. scripts/check-gpu-lock-print.py enforces it
 * statically; this is the run-time half (#1365 L4).
 *
 * With CONFIG_LOCKDEP (test kernels by default, `make kernel LOCKDEP=ON`):
 *   - slm_ffi.c records the CPU that holds the lock (owner) when it takes
 *     it and clears the owner when it lets go;
 *   - every print through kprintf.c (uart_puts, uart_puts_unlocked,
 *     uart_printf, uart_printf_unlocked, uart_vprintf; the Rust runtime's
 *     log goes through uart_puts) and every write of a UART shell session
 *     (shell_printf/shell_puts/shell_putc via shell_io_uart.c) calls
 *     lockdep_gpu_uart_note_print(). If the printing CPU is the owner, the
 *     print is counted, and the first one of the hold has its caller
 *     address and up to 47 bytes of its text (format string or string)
 *     recorded. The print itself still goes out unchanged;
 *   - when the lock is released through dispatch_lock_release(), the
 *     record is taken under the lock and, after the unlock and IRQ
 *     restore, one line is printed:
 *       LOCKDEP: uart-under-gpu-dispatch-lock cpu=C prints=N total=T
 *                site=0xADDR "text"
 *     (one line, shown wrapped here). The try-lock dispatch path, whose
 *     caller may have IRQs masked, leaves its record in place, and the
 *     next blocking release prints it with the counts added up. The
 *     test harness forces such a release at the end of a boot-test run
 *     and prints "LOCKDEP-SUMMARY: uart-under-gpu-dispatch-lock total=T
 *     reports=R" (slm_gpu_dispatch_lock_lockdep_summary);
 *   - one shell write counts as one print, so a shell_printf that the
 *     shell layer writes in several pieces counts more than once;
 *   - prints made during a fault dump (fault_dump.h) are not counted.
 *   Not seen at run time: direct uart_putc calls and shell sessions on
 *   other transports (telnet/ssh); the static check covers uart_putc.
 *   Also not seen: a print in the two windows where the lock is held but
 *   no owner is recorded, between spin_lock_irqsave() and
 *   lockdep_gpu_uart_acquired() in dispatch_lock_take(), and between
 *   lockdep_gpu_uart_releasing() and spin_unlock_irqrestore() in
 *   dispatch_lock_release() (the same on the try-lock path). The owner
 *   has to be cleared before the unlock, or a CPU that takes the lock
 *   next could have its owner overwritten. The static check covers both
 *   windows: it scans dispatch_lock_take() after its acquire and
 *   dispatch_lock_release() before its release, callees included.
 *
 * Without CONFIG_LOCKDEP (production images) every function below is an
 * empty inline, the owner is never written and kprintf.c and
 * shell_io_uart.c make no extra call: behaviour and output are unchanged.
 */

#ifndef LOCKDEP_GPU_UART_H
#define LOCKDEP_GPU_UART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LOCKDEP_GPU_UART_TEXT 48

struct lockdep_gpu_uart_report {
    uint32_t cpu;                       /* CPU that held the lock */
    uint32_t prints;                    /* prints since the last report */
    uint32_t total;                     /* prints since boot */
    uintptr_t site;                     /* caller of the first print */
    char text[LOCKDEP_GPU_UART_TEXT];   /* start of the first print */
};

#ifdef CONFIG_LOCKDEP

/* Lock holder: just after taking g_gpu_dispatch_lock (IRQs masked). */
void lockdep_gpu_uart_acquired(void);

/* Lock holder, still holding the lock: clear the owner and move the
 * pending record into *out. True if there was one to report. */
bool lockdep_gpu_uart_releasing(struct lockdep_gpu_uart_report *out);

/* Lock holder, still holding the lock: clear the owner and keep the
 * record for the next lockdep_gpu_uart_releasing (try-lock path). */
void lockdep_gpu_uart_releasing_keep(void);

/* After the unlock and IRQ restore: print the report line. */
void lockdep_gpu_uart_report(const struct lockdep_gpu_uart_report *r);

/* Print paths: site is the print's caller, text its string or format,
 * len how many bytes of text are known to be readable (0: NUL-terminated). */
void lockdep_gpu_uart_note_print(uintptr_t site, const char *text, size_t len);

/* Tests: prints counted since boot, report lines printed since boot, and
 * a copy of the last report printed (false if none yet). */
uint32_t lockdep_gpu_uart_total(void);
uint32_t lockdep_gpu_uart_reports(void);
bool lockdep_gpu_uart_last(struct lockdep_gpu_uart_report *out);

#define LOCKDEP_GPU_UART_NOTE(text, len) \
    lockdep_gpu_uart_note_print((uintptr_t)__builtin_return_address(0), \
                                (text), (len))

#else /* !CONFIG_LOCKDEP */

static inline void lockdep_gpu_uart_acquired(void) {}
static inline bool lockdep_gpu_uart_releasing(struct lockdep_gpu_uart_report *out)
{
    (void)out;
    return false;
}
static inline void lockdep_gpu_uart_releasing_keep(void) {}
static inline void lockdep_gpu_uart_report(const struct lockdep_gpu_uart_report *r)
{
    (void)r;
}
static inline uint32_t lockdep_gpu_uart_total(void) { return 0; }
static inline uint32_t lockdep_gpu_uart_reports(void) { return 0; }
static inline bool lockdep_gpu_uart_last(struct lockdep_gpu_uart_report *out)
{
    (void)out;
    return false;
}

#define LOCKDEP_GPU_UART_NOTE(text, len) ((void)0)

#endif /* CONFIG_LOCKDEP */

#endif /* LOCKDEP_GPU_UART_H */
