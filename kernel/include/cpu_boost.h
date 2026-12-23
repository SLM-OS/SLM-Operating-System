/*
 * cpu_boost.h — raise the clocks while inference runs (#1544, #39).
 *
 * An inference calls cpu_boost_begin_for() before it starts and
 * cpu_boost_end() when it ends. A kernel task, the governor, makes every
 * clock call: it raises the clocks while at least one holder is registered
 * and lowers them when the last one is gone. A holder whose task was killed
 * never calls cpu_boost_end(); the governor finds it within
 * CPU_BOOST_PERIOD_MS.
 *
 * A platform describes its clocks in a struct cpu_boost_config: one domain
 * per clock, each with its own rates and its own access functions. The Pi 5
 * has one, the CPU, whose resting rate is whatever the firmware had. The
 * Jetson has the CPU, the GPU and the memory (EMC), which rest at a low rate;
 * its CPU and EMC are also raised while a model is loaded or launched and while
 * a CPU is busy with anything else. The kernel tests use fakes. Elsewhere there
 * is no governor, and cpu_boost_begin_for() returns 0 and does nothing.
 *
 * See kernel/sched/cpu_boost.c for the design.
 */

#ifndef CPU_BOOST_H
#define CPU_BOOST_H

#include "config.h"
#include "smp.h"
#include <stdbool.h>
#include <stdint.h>

struct task;

/* The Pi 5's high rate: the BCM2712's stock maximum. The firmware's own
 * maximum for the clock lowers it, nothing raises it. */
#define CPU_BOOST_TARGET_HZ     2400000000u

/* The Jetson's rates (#39 has the power measured at each). The CPU's are
 * TEGRA234_NDIV_IDLE and TEGRA234_NDIV_MAX in tegra_cpufreq.h. */
#define CPU_BOOST_CPU_LOW_HZ    729600000u
#define CPU_BOOST_CPU_HIGH_HZ   1728000000u
#define CPU_BOOST_GPU_LOW_HZ    306000000u
#define CPU_BOOST_GPU_HIGH_HZ   1020000000u
#define CPU_BOOST_EMC_LOW_HZ    204000000u
#define CPU_BOOST_EMC_HIGH_HZ   3199000000u

/* How long the Jetson's clocks stay up after the last holder ended or a CPU
 * was last seen busy, so that back-to-back prompts don't switch in between. */
#define CPU_BOOST_JETSON_HOLD_MS 1000u

/* How often the governor looks for holders whose task is gone, for throttling
 * and for busy CPUs, and the shortest time a CPU is watched before it counts
 * as busy. Also the first wait after a failed restore (on the Jetson, a failed
 * raise too), which doubles with every further failure up to 60 times this. */
#define CPU_BOOST_PERIOD_MS     500u

/* The bits of the throttle word that hold now; the others are the same ones
 * since boot (BCM_THROTTLED_* in bcm_mailbox_proto.h). */
#define CPU_BOOST_THROTTLED_NOW 0xFu

#define CPU_BOOST_MAX_DOMAINS   3u

/* The first CPU whose load is watched. With JETSON_HW_TICK=OFF, CPU 0's idle
 * loop never waits (idle_task_func in sched.c) and would read 100 % for ever. */
#if defined(PLATFORM_JETSON_ORIN_NANO) && !defined(SMP_NOTIFY_SGI)
#define BUSY_FIRST_CPU      1u
#else
#define BUSY_FIRST_CPU      0u
#endif

/* What a holder runs. A platform picks the ones it raises its clocks for.
 * Keep in step with `BoostUse` in runtime/src/kernel_ffi.rs. */
enum cpu_boost_use {
    CPU_BOOST_PROMPT_CPU = 0,   /* an SLM prompt that computes on the CPU */
    CPU_BOOST_PROMPT_GPU = 1,   /* an SLM prompt on the GPU program */
    CPU_BOOST_ONNX       = 2,   /* one ONNX inference */
    CPU_BOOST_CHECK      = 3,   /* an `slm` GPU check command */
    CPU_BOOST_LOAD       = 4,   /* loading or launching a model: raises only the
                                 * domains with for_cpu_work */
};
#define CPU_BOOST_USE(use)      (1u << (use))
#define CPU_BOOST_USE_ALL       0x1Fu

/* Clock access. Each returns 0 on success. The governor task is the only
 * caller, with interrupts on and no lock held: a call may take a second. All
 * but get_rate and set_rate may be NULL. */
struct cpu_boost_ops {
    int (*get_rate)(uint32_t *hz);      /* the configured rate */
    int (*get_max)(uint32_t *hz);       /* the firmware's maximum */
    int (*set_rate)(uint32_t hz);
    int (*get_throttled)(uint32_t *word);
    int (*get_temperature)(uint32_t *milli_c);
};

struct cpu_boost_domain {
    const char *name;           /* "CPU", "GPU", "EMC" */
    uint32_t high_hz;           /* while a holder is registered */
    uint32_t low_hz;            /* the rest of the time; 0: whatever the
                                 * clock was at before the raise */
    const struct cpu_boost_ops *ops;
    bool low_is_floor;          /* low_hz is a minimum, and the hardware may
                                 * run faster by itself: a lowering is done
                                 * once it is accepted, at any rate from there
                                 * up. A raise must still reach high_hz. */
    bool for_cpu_work;          /* also raised while a CPU is busy or a model
                                 * is loaded or launched */
};

struct cpu_boost_config {
    const struct cpu_boost_domain *domains; /* raised in this order, lowered
                                             * in reverse */
    uint32_t count;
    uint32_t uses;              /* CPU_BOOST_USE() bits that raise */
    uint32_t hold_ms;           /* wait between the last end and the restore */
    uint32_t cpu;               /* the governor's CPU */
};

enum cpu_boost_mode {
    CPU_BOOST_AUTO = 0,         /* holders raise, no holder lowers */
    CPU_BOOST_FIXED,            /* every domain at its high rate */
    CPU_BOOST_MANUAL,           /* set from the shell; the governor changes
                                 * nothing */
};

struct cpu_boost_status {
    bool     available;         /* a backend is installed */
    bool     governor_alive;
    bool     raised;            /* a domain is raised, or a raise or restore
                                 * is not settled */
    bool     all_high;          /* every domain read back at its high rate */
    bool     wanted_high;       /* the ones that should be high now did */
    uint32_t busy_cpus;         /* bit per CPU busy at the last look; always 0
                                 * where no domain is for_cpu_work */
    bool     watches_busy;      /* one is */
    uint32_t busy_hold_ms;      /* the hold after the last busy CPU; 0: there
                                 * was none */
    int32_t  load[MAX_CPUS];    /* percent, at the last look; -1: not measured */
    enum cpu_boost_mode mode;
    uint32_t changes;           /* clock changes since the mode was set */
    uint32_t holders;
    uint32_t loads;             /* those of them that are CPU_BOOST_LOAD */
    uint32_t begun;            /* holders registered so far */
    uint32_t saved_hz;          /* first domain: what the restore sets; 0 when
                                 * not raised */
    uint32_t raises;            /* raises the clock followed */
    uint32_t restores;          /* restores read back as done */
    uint32_t reaped;            /* holders whose task was gone */
    uint32_t raise_failures;
    uint32_t restore_failures;  /* attempts, each retried */
    uint32_t warnings;          /* log lines about the two above or a low maximum */
    uint32_t throttle_warnings; /* at most one per raise */
    uint32_t retry_ms;          /* longest wait after a failed restore, 0: none */
};

/*
 * Register the calling task as a holder and wake the governor if it has
 * something to do. Returns a token for cpu_boost_end(), or 0 (nothing to
 * end) without a backend, for a use the platform does not raise for, or when
 * the holder table is full. Never waits for the clock. Takes one
 * interrupt-saving spinlock.
 */
uint32_t cpu_boost_begin_for(enum cpu_boost_use use);

/* cpu_boost_begin_for(CPU_BOOST_PROMPT_CPU). */
uint32_t cpu_boost_begin(void);

/* Drop the holder `token` names. A token that is 0 or was already reaped is
 * ignored. */
void cpu_boost_end(uint32_t token);

/* Install `cfg`, which must stay valid, and start the governor. Task context
 * or boot, once. Domains with a low_hz are lowered hold_ms from now. Returns
 * 0, or -1 when the task cannot be created: the clocks then stay as they
 * are. */
int cpu_boost_start(const struct cpu_boost_config *cfg);

/* Start the governor again if it was killed. Called by cpu_supervisor on the
 * Pi 5, once a second when CPU 0 has time for a LOW task, and by the fan
 * task on the Jetson, every 2 s; without that task nothing replaces it. Does
 * nothing before cpu_boost_start() made the first one. The state survives, so
 * a raised clock is still put back. */
void cpu_boost_keepalive(void);

/* ---- Modes (`clocks` shell command) ---- */

#define CPU_BOOST_ERR_NONE      (-1)    /* no governor on this platform */
#define CPU_BOOST_ERR_BUSY      (-2)    /* another request is in progress */
#define CPU_BOOST_ERR_TIMEOUT   (-3)    /* the governor did not answer */
#define CPU_BOOST_ERR_CLOCK     (-4)    /* a clock did not follow */

/* Ask the governor for a mode and wait for its answer. Task context.
 *
 * FIXED returns 0 only after every domain read back at its high rate; if one
 * did not, the mode is AUTO and the result CPU_BOOST_ERR_CLOCK. AUTO returns
 * as soon as the governor follows the holders again. */
int cpu_boost_set_mode(enum cpu_boost_mode mode);

/* Set one domain, by name, and go to MANUAL. *got_hz is the rate read back.
 * If the clock refuses the rate, the mode stays what it was. */
int cpu_boost_set_manual(const char *domain, uint32_t hz, uint32_t *got_hz);

/* A clock moved without the governor (emc_hold.c found the memory clock
 * below its floor): counted in `changes`. */
void cpu_boost_count_change(void);

void cpu_boost_get_status(struct cpu_boost_status *out);

/* The rate the last inference ran `domain` at, for figures worked out after it
 * ended, when the clock may be low again. Pass the current rate in *hz. In
 * AUTO it becomes the one read back after the last raise. False if there is
 * none, because the raise failed or none was made in this mode: *hz is then
 * still the current rate. In the other modes, and for a domain the governor
 * does not have, the current rate is the answer. */
bool cpu_boost_prompt_rate(const char *domain, uint64_t *hz);

#if defined(PLATFORM_RASPI5)
extern const struct cpu_boost_config cpu_boost_pi5_config;
#endif

/* The Jetson's clocks, or NULL if BPMP does not answer. Without the GPU if
 * it was not powered up (kernel/sched/cpu_boost_tegra.c). */
const struct cpu_boost_config *cpu_boost_tegra_config(void);

#if defined(ENABLE_BOOT_TESTS)
/* Register `t` instead of the calling task. */
uint32_t cpu_boost_begin_as_for_test(struct task *t);
/* The governor task, NULL if it is not alive. */
struct task *cpu_boost_governor_for_test(void);
/* Back to the moment in cpu_boost_start() before the governor exists. Kill it
 * first. */
void cpu_boost_forget_governor_for_test(void);
/* Use `ms` instead of CPU_BOOST_PERIOD_MS, to keep the tests short. */
void cpu_boost_set_period_for_test(uint32_t ms);
/* Kill the governor, remove the backend and clear every counter. Makes no
 * clock call. Returns false if the governor did not go away. */
bool cpu_boost_reset_for_test(void);
/* How many busy periods began since the last reset, and a bit in `last_cpus` for
 * each CPU that was busy when the last one did. */
uint32_t cpu_boost_busy_starts_for_test(uint32_t *last_cpus);
/* One look at `cpu` at the time `now`, as the governor makes it when a CPU was
 * busy (`was_busy`) or none was: whether it is busy. Only without a governor. */
bool cpu_boost_watch_for_test(uint32_t cpu, uint64_t now, bool was_busy);
/* Run the governor in simulated time, from this task: install `cfg` at the time
 * `now` without starting the task, and then make its look at a later `now`, which
 * does everything the task does. It looks only at `cpu`, a slot of sched_diag[].
 * The time stays at `now` in between. Ends with cpu_boost_reset_for_test(). */
void cpu_boost_simulate_for_test(const struct cpu_boost_config *cfg, uint32_t cpu,
                                 uint64_t now);
void cpu_boost_step_for_test(uint64_t now);
#endif

#endif /* CPU_BOOST_H */
