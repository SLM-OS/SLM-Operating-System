/*
 * cpu_boost.h — raise the CPU clock while SLM prompts run (#1544).
 *
 * A prompt calls cpu_boost_begin() before it starts and cpu_boost_end()
 * when it ends. A kernel task, the governor, makes every clock call: it
 * raises the clock while at least one holder is registered and puts back
 * the rate it read before the raise when the last one is gone. A holder
 * whose task was killed never calls cpu_boost_end(); the governor finds it
 * within CPU_BOOST_PERIOD_MS.
 *
 * The clock is reached through a backend (struct cpu_boost_ops): the
 * firmware mailbox on the Pi 5, a fake in the kernel tests, none on the
 * other platforms, where cpu_boost_begin() returns 0 and nothing else runs.
 *
 * See kernel/sched/cpu_boost.c for the design.
 */

#ifndef CPU_BOOST_H
#define CPU_BOOST_H

#include <stdbool.h>
#include <stdint.h>

struct task;

/* The rate asked for: the BCM2712's stock maximum. The firmware's own
 * maximum for the clock lowers it, nothing raises it. */
#define CPU_BOOST_TARGET_HZ     2400000000u

/* How often the governor looks for holders whose task is gone and for
 * throttling. Also the first wait after a failed restore, which doubles with
 * every further failure up to 60 times this. */
#define CPU_BOOST_PERIOD_MS     500u

/* How long `reboot`, `shutdown` and `kernel activate` wait for the governor. */
#define CPU_BOOST_LEAVE_MS      1000u

/* The bits of the throttle word that hold now; the others are the same ones
 * since boot (BCM_THROTTLED_* in bcm_mailbox_proto.h). */
#define CPU_BOOST_THROTTLED_NOW 0xFu

/* Clock access. Each returns 0 on success. The governor task is the only
 * caller (for a dead one, cpu_boost_leave()), with interrupts on and no lock
 * held: a call may take a second. The last two may be NULL. */
struct cpu_boost_ops {
    int (*get_rate)(uint32_t *hz);      /* the configured rate */
    int (*get_max)(uint32_t *hz);       /* the firmware's maximum */
    int (*set_rate)(uint32_t hz);
    int (*get_throttled)(uint32_t *word);
    int (*get_temperature)(uint32_t *milli_c);
};

struct cpu_boost_status {
    bool     available;         /* a backend is installed */
    bool     governor_alive;
    bool     raised;            /* raised, or a raise or restore not settled */
    uint32_t holders;
    uint32_t saved_hz;          /* what the restore sets; 0 when not raised */
    uint32_t raises;            /* raises the clock followed */
    uint32_t restores;          /* restores read back as done */
    uint32_t reaped;            /* holders whose task was gone */
    uint32_t raise_failures;
    uint32_t restore_failures;  /* attempts, each retried */
    uint32_t warnings;          /* log lines about the two above or a low maximum */
    uint32_t throttle_warnings; /* at most one per raise */
    uint32_t retry_ms;          /* wait after the last failed restore, 0: none */
};

/*
 * Register the calling task as a holder and wake the governor. Returns a
 * token for cpu_boost_end(), or 0 (nothing to end) without a backend or
 * when the holder table is full. Never waits for the clock. Takes one
 * interrupt-saving spinlock.
 */
uint32_t cpu_boost_begin(void);

/* Drop the holder `token` names and wake the governor. A token that is 0 or
 * was already reaped is ignored. */
void cpu_boost_end(uint32_t token);

/* Install `ops` and start the governor. Task context or boot, once.
 * Returns 0, or -1 when the task cannot be created. */
int cpu_boost_start(const struct cpu_boost_ops *ops);

/* Start the governor again if it was killed. Called by cpu_supervisor, once
 * a second when CPU 0 has time for a LOW task; the state survives, so a
 * raised clock is still put back. */
void cpu_boost_keepalive(void);

/*
 * The system is about to reset or power off: put the clock back although
 * prompts run, and leave it there. Waits up to `limit_ms` for the governor,
 * sleeping if `may_sleep`, else without giving up the CPU. If the governor
 * is dead the caller makes the clock calls. Returns true when the clock is
 * back or was never raised; otherwise it has logged that it is not, and the
 * caller goes on. Task context.
 */
bool cpu_boost_leave(bool may_sleep, uint32_t limit_ms);

/* The system stays up after all: prompts still running get their clock. */
void cpu_boost_stay(void);

void cpu_boost_get_status(struct cpu_boost_status *out);

#if defined(PLATFORM_RASPI5)
extern const struct cpu_boost_ops cpu_boost_mailbox_ops;
#endif

#if defined(ENABLE_BOOT_TESTS)
/* Register `t` instead of the calling task. */
uint32_t cpu_boost_begin_as_for_test(struct task *t);
/* The governor task, NULL if it is not alive. */
struct task *cpu_boost_governor_for_test(void);
/* Use `ms` instead of CPU_BOOST_PERIOD_MS, to keep the tests short. */
void cpu_boost_set_period_for_test(uint32_t ms);
/* Kill the governor, remove the backend and clear every counter. Makes no
 * clock call. Returns false if the governor did not go away. */
bool cpu_boost_reset_for_test(void);
#endif

#endif /* CPU_BOOST_H */
