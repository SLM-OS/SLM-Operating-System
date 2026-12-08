/*
 * lockdep.h - lockdep-lite for C spinlock_t (LOCKDEP=ON, debug builds)
 *
 * Off in production images (`make kernel`), on by default in boot-test
 * kernels (`make test`, both arches). With LOCKDEP=OFF every hook below
 * is an empty macro and spinlock.h compiles as before. Design, checks and
 * report format: docs/lockdep.md.
 *
 * Checks (each prints one line starting "LOCKDEP: <check>:", names the
 * lock classes, the CPU, the task and the call sites, is reported once
 * per distinct class pair / site, and never halts the kernel):
 *   order-inversion   a new class edge closes a cycle (ABBA or longer)
 *   irq-unsafe        a class taken in IRQ context and with IRQs enabled
 *   sleep-under-lock  yield/sleep/blocking wait with a spinlock held
 *   cross-cpu-unlock  unlock on a CPU other than the one that locked, by a
 *                     context that does not hold the lock (a task that
 *                     migrated holding it is the holder)
 *   held-at-exit      a task exits (or is destroyed) holding a spinlock
 *   recursion         a class taken while this context already holds it
 */

#ifndef LOCKDEP_H
#define LOCKDEP_H

#include <stdint.h>
#include <stdbool.h>
#include "spinlock.h"

struct task;

enum lockdep_check {
    LOCKDEP_ORDER = 0,
    LOCKDEP_IRQ_UNSAFE,
    LOCKDEP_SLEEP,
    LOCKDEP_CROSS_CPU,
    LOCKDEP_HELD_AT_EXIT,
    LOCKDEP_RECURSION,
    LOCKDEP_INTERNAL,      /* stack or table overflow */
    LOCKDEP_NCHECKS
};

#if defined(CONFIG_LOCKDEP)

/* Turn tracking on (main.c, before smp_init). Locks taken earlier are
 * untracked until released. */
void lockdep_init(void);

/* IRQ entry/exit (vectors.S, x86 idt.c): count IRQ context per CPU. */
void lockdep_irq_enter(void);
void lockdep_irq_exit(void);

/* Voluntary yield, sleep or blocking wait: report held spinlocks. */
void lockdep_might_sleep(const char *what, void *caller);
#define LOCKDEP_MIGHT_SLEEP(what) \
    lockdep_might_sleep((what), __builtin_return_address(0))

/* schedule(): the held-lock stack follows the task across switch_to. */
void lockdep_switch_out(struct task *prev);
void lockdep_switch_in(struct task *next);

/* task_exit() and task_destroy(): report locks the task still holds. */
void lockdep_task_exit(struct task *t);
void lockdep_task_free(struct task *t);

/* Name a lock's class at run time (arrays, embedded locks). One key per
 * call site, so every lock passed through one call shares the class. */
void lockdep_set_key(spinlock_t *lock, struct lockdep_key *key);
#define lockdep_set_class(lock, name, flags) \
    lockdep_set_key((lock), LOCKDEP_KEY((name), (flags)))

/* Report counters for tests. */
uint32_t lockdep_report_count(void);
uint32_t lockdep_report_count_of(enum lockdep_check check);
/* Reports that name no seeded (LOCKDEP_F_SEEDED) class. */
uint32_t lockdep_unlisted_count(void);
/* Class names of the last report of `check` (NULL if none). */
const char *lockdep_last_class(enum lockdep_check check, int which);
bool lockdep_active(void);

/* Test only: forget everything recorded about these classes (edges,
 * usage, reports already made), so a seeded test can run again. */
void lockdep_test_forget(struct lockdep_key *const *keys, uint32_t n);
/* Test only: run fn once from the next IRQ on this CPU, in IRQ context. */
void lockdep_test_irq_once(void (*fn)(void));
bool lockdep_test_irq_pending(void);
/* Test only: this CPU's held stack (the running context's) has `lock`. */
bool lockdep_test_holds(const spinlock_t *lock);

#else /* !CONFIG_LOCKDEP */

#define lockdep_init()                       ((void)0)
#define lockdep_irq_enter()                  ((void)0)
#define lockdep_irq_exit()                   ((void)0)
#define LOCKDEP_MIGHT_SLEEP(what)            ((void)0)
#define lockdep_switch_out(prev)             ((void)0)
#define lockdep_switch_in(next)              ((void)0)
#define lockdep_task_exit(t)                 ((void)0)
#define lockdep_task_free(t)                 ((void)0)
#define lockdep_set_class(lock, name, flags) ((void)0)

#endif /* CONFIG_LOCKDEP */

#endif /* LOCKDEP_H */
