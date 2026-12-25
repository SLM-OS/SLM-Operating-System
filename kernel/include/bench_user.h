/*
 * bench_user.h - Cost of a system call from EL0 and of a message round trip
 * between two EL0 tasks (`ubench`), for ADR 0019's stage 1 (#1673).
 *
 * Built with USER_BENCH=ON only (CONFIG_USER_BENCH), ARM64 only. Production
 * images leave it off and contain none of it: no bench system call number is
 * answered, no handler and no shell command exists. Boot-test kernels have it
 * on by default.
 *
 * Stage 1's calls will cost more than today's bare SVC path, because each one
 * clears the branch history, looks a handle up and copies user memory through
 * checked, unprivileged accesses. The bench system calls do those steps, so
 * the figures stand for the calls stage 1 will have:
 *
 *   system call  Batches of calls between two kernel time stamps, taken by a
 *                begin and an end call (EL0 cannot read the counter). The
 *                interval is N calls plus one stamping call, so the error is
 *                that call / N; an empty batch (N = 0) measures it.
 *   round trip   Client: one `call` (send, then wait for the reply). Server:
 *                `receive` and `reply`, as ADR 0019 section 3.3 plans them:
 *                three system calls. For comparison also with the server's
 *                two in one, `reply_wait`. One sample is one client period:
 *                `call` entry to the next `call` entry, so it holds all the
 *                system calls whole, both context switches (same CPU), and
 *                both ends' payload fill and check at EL0.
 *
 * What the hardened calls leave out is listed in docs/benchmarks.md.
 *
 * This header is shared with the EL0 programs (kernel/src/user_bench.c).
 */

#ifndef BENCH_USER_H
#define BENCH_USER_H

#include <stdbool.h>
#include <stdint.h>

/* ---- System call numbers, answered only with USER_BENCH=ON ----
 *
 * Well above SYS_MAX, which does not move. From SYS_UB_HARDENED on, the
 * entry clears the branch history and masks the call number. */
#define SYS_UB_BASE             0x100
#define SYS_UB_NULL             (SYS_UB_BASE + 0)   /* enter and return */
#define SYS_UB_MARK             (SYS_UB_BASE + 1)   /* (which): time stamp */
#define SYS_UB_DONE             (SYS_UB_BASE + 2)   /* (status, count): end the task */
#define SYS_UB_CALL_PLAIN       (SYS_UB_BASE + 3)   /* as CALL, no hardening */
#define SYS_UB_REPLY_WAIT_PLAIN (SYS_UB_BASE + 4)   /* as REPLY_WAIT, no hardening */
#define SYS_UB_PROBE            (SYS_UB_BASE + 5)   /* (args_out, last_ret): boot tests only */
#define SYS_UB_HARDENED         (SYS_UB_BASE + 6)
#define SYS_UB_NULL_BHB         (SYS_UB_BASE + 6)   /* enter, clear history, return */
#define SYS_UB_PLANNED          (SYS_UB_BASE + 7)   /* (handle, buf, len): checked copy in */
#define SYS_UB_CALL             (SYS_UB_BASE + 8)   /* (handle, req, len, reply, cap) */
#define SYS_UB_REPLY_WAIT       (SYS_UB_BASE + 9)   /* (handle, reply, len, req, cap) */
#define SYS_UB_RECEIVE          (SYS_UB_BASE + 10)  /* (handle, req, cap) */
#define SYS_UB_REPLY            (SYS_UB_BASE + 11)  /* (handle, reply, len) */
#define SYS_UB_LIMIT            (SYS_UB_BASE + 12)

/* `which` of SYS_UB_MARK. */
#define UB_MARK_BEGIN       0
#define UB_MARK_END_EMPTY   1
#define UB_MARK_END         2

/* Negative results of the bench system calls. */
#define UB_E_CALLER     -1      /* the caller is not a task of the active run */
#define UB_E_HANDLE     -2      /* handle out of range or empty */
#define UB_E_TYPE       -3      /* handle of another type */
#define UB_E_RIGHT      -4      /* handle without the needed right */
#define UB_E_SIZE       -5      /* length 0, over the limit or no multiple of 8 */
#define UB_E_PTR        -6      /* range not inside the user window */
#define UB_E_STOP       -7      /* the run is over */
#define UB_E_IPC        -8      /* the message queue failed */
#define UB_E_PAYLOAD    -9      /* EL0 only: a payload was not the expected one */
#define UB_E_STALE      -10     /* handle of an earlier use of its table entry */

/* A handle is a table index (low 32 bits) and the generation of the entry it
 * was given for (high 32 bits). */
#define UB_HANDLES          64      /* table size */
#define UB_HANDLE_GEN       3u      /* of every entry; no run reuses one */
#define UB_HANDLE(i, gen)   (((uint64_t)(gen) << 32) | (uint64_t)(i))
#define UB_HANDLE_INDEX(h)  ((uint32_t)(h))

/* Handles of a bench task. */
#define UB_H_STREAM     UB_HANDLE(1, UB_HANDLE_GEN)     /* stream, may write */
#define UB_H_CLIENT     UB_HANDLE(2, UB_HANDLE_GEN)     /* channel, may call */
#define UB_H_SERVER     UB_HANDLE(3, UB_HANDLE_GEN)     /* channel, may receive */
#define UB_H_READONLY   UB_HANDLE(4, UB_HANDLE_GEN)     /* stream, may not write */

#define UB_MSG_MAX      256u    /* bytes; ADR 0019's channel limit */
#define UB_MSG_WORDS    (UB_MSG_MAX / 8u)

#define UB_EMPTY_BATCHES    16u     /* before the timed batches */
#define UB_WARMUP_TRIPS     32u     /* round trips made before the first timed one */

/* Payload word w of request i; the reply is its complement. */
#define UB_PATTERN(i, w)    ((((uint64_t)(i) + 1u) << 8) | (uint64_t)(w))
#define UB_SYSCALL_I        7u      /* the i of every SYS_UB_PLANNED payload */

/* ---- Kernel interface ---- */

struct trap_frame;

/* Handles sysno if it is a bench number: writes frame->x0 and returns true. */
bool bench_user_syscall(uint64_t sysno, struct trap_frame *frame);

/* Register the `ubench` shell command. */
void bench_user_register_shell(void);
int cmd_ubench(int argc, char *argv[]);

/* EL0 programs (kernel/src/user_bench.c). */
void user_bench_syscall_main(void *arg);
void user_bench_client_main(void *arg);
void user_bench_server_main(void *arg);

#include "bench_kernel.h"       /* BENCH_* codes, struct bench_lat_stats */

enum bench_user_variant {
    BENCH_USER_NULL,            /* today's path */
    BENCH_USER_NULL_BHB,        /* + branch history and call-number mask */
    BENCH_USER_PLANNED_16,      /* + handle lookup and 16 bytes copied in */
    BENCH_USER_PLANNED_256,     /* the same with 256 bytes */
    BENCH_USER_YIELD,           /* today's SYS_YIELD, nothing else ready */
    BENCH_USER_VARIANTS
};

/* How the server of a round trip answers. */
enum bench_user_ipc_mode {
    BENCH_USER_IPC_SEPARATE,    /* `receive` and `reply`: ADR 0019's calls */
    BENCH_USER_IPC_COMBINED,    /* `reply_wait`: both in one call */
    BENCH_USER_IPC_PLAIN,       /* `reply_wait`, and no call is hardened */
    BENCH_USER_IPC_MODES
};

/* Whether a load may speculatively pass an older store to the same address
 * (PSTATE.SSBS). */
enum bench_user_ssb {
    BENCH_USER_SSB_UNKNOWN,     /* no PSTATE.SSBS: the firmware decides */
    BENCH_USER_SSB_OFF,         /* SSBS = 0: not allowed */
    BENCH_USER_SSB_ALLOWED,     /* SSBS = 1 */
};

/* ADR 0019's stop rule for stage 1: the redesign limits. */
#define BENCH_USER_SYSCALL_LIMIT_NS     600u    /* PLANNED_16 and PLANNED_256 */
#define BENCH_USER_ROUND_TRIP_LIMIT_NS  4000u   /* SEPARATE, one CPU, every size */

/* Whether the mean of n figures that add up to total_ns is at most limit_ns. */
static inline bool bench_user_mean_within(uint64_t total_ns, uint64_t n,
                                          uint32_t limit_ns)
{
    return total_ns <= n * limit_ns;
}

/* A task ran on another CPU than its result names. Beside BENCH_ERR_*. */
#define BENCH_USER_ERR_CPU      -100

#define BENCH_USER_MAX_CALLS    10000u  /* per batch */
#define BENCH_USER_MAX_BATCHES  BENCH_MAX_SAMPLES

struct bench_user_sys_result {
    uint32_t cpu;
    uint32_t calls;             /* per batch */
    uint32_t batches;           /* timed batches completed */
    uint32_t bhb_rounds;        /* branch-history loop rounds on this core */
    uint64_t calls_made;        /* counted at EL0 */
    uint64_t calls_seen;        /* counted by the handler; 0 for SYS_YIELD */
    uint64_t bad_returns;       /* calls whose result was not the expected one */
    uint64_t stamp_ns;          /* median empty batch: the error of one batch */
    uint32_t wrong_cpu;         /* system calls seen on another CPU than `cpu` */
    enum bench_user_ssb ssb_kernel, ssb_el0;
    uint64_t total_ns;          /* all timed calls */
    uint64_t mean_ns_x10;       /* per call, in tenths of a ns, rounded down */
    struct bench_lat_stats batch;   /* ns per batch of `calls` */
};

struct bench_user_ipc_result {
    uint32_t cpu_client;
    uint32_t cpu_server;
    uint32_t bytes;
    enum bench_user_ipc_mode mode;
    uint32_t bhb_rounds;        /* 0 when not hardened */
    uint32_t round_trips;       /* timed */
    uint32_t requests;          /* `call`s entered, warm-up included */
    uint32_t server_received;   /* requests the server took */
    uint32_t switches[2];       /* times the client and the server were switched in */
    uint32_t wrong_cpu[2];      /* their system calls seen on another CPU */
    enum bench_user_ssb ssb_kernel[2], ssb_el0[2];
    int64_t  status[2];         /* 0, or the UB_E_* each ended with */
    uint64_t total_ns;          /* all timed round trips */
    uint64_t mean_ns_x10;       /* total_ns / round_trips, in tenths of a ns, rounded down */
    struct bench_lat_stats lat; /* ns per round trip */
};

/*
 * Both return a BENCH_* code or BENCH_USER_ERR_CPU, and leave no task, page,
 * address-space id or queue behind. BENCH_ERR_BUSY: a run of either kind is
 * active, *out is not written. BENCH_ERR_SHORT: a count, a result or a
 * payload was wrong, so the times are not a measurement. BENCH_ERR_NOTHING:
 * the two tasks did not take turns on their shared CPU. BENCH_ERR_OFFLINE: a
 * CPU of the run is not running; nothing was started, *out is not written.
 *
 * That holds too if the calling task is killed during a run by the shell's
 * `kill` or Lua's slm.task_kill: a run is a kill-deferred section
 * (kill_defer.h), which ends early and cleans up first. It does not hold
 *   - after a plain task_kill() of the caller, or a deferred kill that ran
 *     out of time (KILL_DEFER_WAIT_MS): the run stays active and its queues
 *     stay allocated until the next boot;
 *   - if the kernel cannot end one of the EL0 tasks: a [WARN] line says so,
 *     with the same effect.
 */
int bench_user_syscall_run(uint32_t cpu, enum bench_user_variant variant,
                           uint32_t calls, uint32_t batches,
                           uint32_t timeout_ms,
                           struct bench_user_sys_result *out);

/* bytes: a multiple of 8, 8 to UB_MSG_MAX. trips: 1 to BENCH_MAX_SAMPLES. */
int bench_user_ipc_run(uint32_t cpu_client, uint32_t cpu_server,
                       uint32_t bytes, enum bench_user_ipc_mode mode,
                       uint32_t trips, uint32_t timeout_ms,
                       struct bench_user_ipc_result *out);

#if defined(ENABLE_BOOT_TESTS)
/* Channel, may receive: given to the probing task, for the server's calls. */
#define UB_H_PROBE      UB_HANDLE(5, UB_HANDLE_GEN)

/* One system call made at EL0 by a bench task, and what it returned. */
struct bench_user_probe {
    uint64_t nr;
    uint64_t arg[5];
    int64_t  ret;
};
void user_bench_probe_main(void *arg);
int bench_user_probe_run(struct bench_user_probe *probes, uint32_t n,
                         uint32_t timeout_ms);

/* Faults the tests inject into a run. BAD_REQUEST also changes a word that one
 * SYS_UB_PLANNED copied, and so its result. */
#define BENCH_USER_T_DROP_REPLY     1u  /* the server's replies are lost */
#define BENCH_USER_T_NO_STOP        2u  /* a timed-out run does not wake its tasks */
#define BENCH_USER_T_BAD_REQUEST    4u  /* the last word of one request changes */
#define BENCH_USER_T_BAD_REPLY      8u  /* the last word of one reply changes */
#define BENCH_USER_T_WRONG_CPU      16u /* the tasks are pinned one CPU further on */
extern volatile uint32_t bench_user_test_faults;
extern volatile uint32_t bench_user_test_killed;    /* tasks ended by task_kill */
bool bench_user_active(void);
uint32_t bench_user_history_rounds(void);           /* of the next hardened call */
uint32_t bench_user_runs_started(void);             /* since boot */

/* What the last run really did, kept until the next one begins. None of it is
 * read back from the arguments of the run or from its result. */

/* Called for every system call, where it is dispatched. */
void bench_user_saw(uint64_t sysno);
/* Calls of this number that the client or only task (who 0) or the server
 * (who 1) made. SYS_UB_LIMIT stands for every number from there on. */
uint32_t bench_user_calls_made(uint32_t who, uint32_t sysno);
uint32_t bench_user_cpus_seen(uint32_t who);        /* bit n: a call was made on CPU n */
uint32_t bench_user_switches_seen(uint32_t who);    /* times switched in, at its last call */

/* One time stamp of a run: SYS_UB_MARK, or the entry of a client's `call`. */
struct bench_user_stamp {
    uint64_t before;    /* the counter, read just before the stamp... */
    uint64_t taken;     /* ...the stamp itself... */
    uint64_t after;     /* ...and read after it */
    uint32_t what;      /* UB_MARK_*, or the number of the `call` */
    uint32_t calls;     /* both tasks' calls so far, except SYS_UB_MARK */
};
const struct bench_user_stamp *bench_user_stamps(uint32_t *n);

/* Called at the end of each run, whatever came of it, if not NULL. */
extern void (*bench_user_test_run_done)(void);
/* If not 0: the calls per batch and the round trips `ubench` takes when none
 * are given, instead of 1000. */
extern uint32_t bench_user_test_default;
/* Prints the [stop rule] line. */
void bench_user_test_verdict(uint64_t total_ns, uint64_t n, uint32_t limit_ns);
/* Called with what each such line is about to be decided on, if not NULL. */
extern void (*bench_user_test_on_verdict)(uint64_t total_ns, uint64_t n);

/* The hardening steps done since the last run began, each counted where it is
 * done. */
struct bench_user_work {
    uint64_t rounds;                /* of the branch-history loop */
    uint64_t lookups;               /* handles found good */
    uint64_t ldtr_in, sttr_out;     /* bytes copied with LDTR, with STTR */
    uint64_t plain_in, plain_out;   /* bytes the plain calls copied */
    uint64_t planned_right;         /* words SYS_UB_PLANNED found right after its copy */
};
struct bench_user_work bench_user_work_done(void);
#endif

#endif /* BENCH_USER_H */
