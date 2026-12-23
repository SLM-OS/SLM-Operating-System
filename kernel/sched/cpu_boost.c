/*
 * cpu_boost.c — raise the clocks while inference runs (#1544, #39).
 *
 * Written for the Pi 5, whose one clock is the CPU's and whose holders are
 * SLM prompts; the text below speaks of those. The Jetson part is at the end
 * of this comment.
 *
 * The clock must come back on every way a prompt can end. A prompt that
 * returns, fails or is stopped drops its holder itself (the Rust guard in
 * rust_slm_prompt_ex_seq). So does a prompt killed with the shell's `kill`
 * or Lua's slm.task_kill, which stop it first (#1636, kill_defer.h). A task
 * stopped by a raw task_kill() runs no cleanup: the runtime is built with
 * panic=abort and task_kill() only stops the task. Its slot can
 * be reclaimed inside schedule(), where a mailbox call, which polls for up
 * to a second, is impossible.
 *
 * So no prompt touches the clock. Prompts only edit the holder table under
 * a short spinlock, which cannot be left half done, and one task, the
 * governor, makes every clock call. That leaves nothing to undo when a
 * prompt is killed at any point: either its holder is registered, and the
 * governor finds it dead, or it is not, and the clock was not raised for it.
 *
 * The governor itself can be killed too (`kill <id>`). Everything it needs
 * to go on is in `boost`, written before the clock call it describes:
 * `raised` and `saved_hz` are set before the raise and cleared after the
 * restore was read back. cpu_boost_keepalive() starts a new one, which
 * continues from there. At worst one clock call is made twice. A governor
 * killed inside a mailbox call leaves that call's buffer taken for the rest
 * of the boot; the driver has eight (bcm_mailbox.c).
 *
 * It is pinned to CPU 0. A fault on a Pi 5 secondary powers that CPU off
 * and loses the task on it and, once the CPU is started again, every task
 * queued there (sched_drain_cpu_runqueue), without marking any of them. A
 * governor lost that way would look alive for ever. CPU 0 is never powered
 * off; a fault there stops the system.
 *
 * saved_hz is only ever read from the clock while `raised` is false, so a
 * raised rate is never taken for the one to restore. It is whatever the
 * clock was at: if the firmware was already throttling then and reports that
 * lower rate, the lower rate is what comes back. Not seen on a board.
 *
 * `reboot`, `shutdown` and `kernel activate` don't restore the clock: the
 * reset does. Measured for `reboot force` in mid-prompt (pi-5-2, 2026-12-19:
 * 2400 MHz before, 1500 MHz on the next boot). For the other two it is from
 * the TF-A source only: both end in the same full reset (rpi3_watchdog_reset
 * in plat/rpi/common/rpi3_pm.c), after which the firmware sets the clocks up
 * again.
 *
 * Accepted limit: a kernel panic or a fault that halts CPU 0 while a prompt
 * runs can leave the clock raised until the board is reset. A mailbox call
 * there is unsafe: the code that failed, on this CPU or on one that was
 * stopped, may hold mbox_lock, and the call would then spin for ever instead
 * of printing the dump. It also polls for up to a second.
 *
 * The Jetson (#39) differs in this:
 *
 * - It has three clocks, the CPU, the GPU and the memory (EMC), each a domain
 *   with its own state below. They are raised in the order of the table and
 *   lowered in reverse. One that fails does not hold up the others.
 * - They rest at a low rate (low_hz), not at the one they had. Boot runs with
 *   all high, so the governor starts as if a holder had just ended: `raised`
 *   is set, and the first restore is what lowers them. No governor, no
 *   lowering.
 * - Loading and launching a model are holders too, for the CPU and the EMC
 *   only: they don't compute on the GPU.
 * - The CPU and the EMC also rise while a CPU is busy, for work that is no
 *   inference: Lua, benchmarks, file copies, network transfers ("Busy CPUs"
 *   below).
 * - A raise that failed is tried again while anything still wants it, with the
 *   restore's waits, and at once for the first holder that begins meanwhile. A
 *   BPMP that answers nothing costs a request 100 ms with interrupts masked,
 *   twice; after that each fails at once (bpmp/mrq.c).
 * - The low rate of the EMC is a floor (low_is_floor). BPMP keeps the EMC
 *   higher for some seconds after memory traffic and lowers it by itself:
 *   2133 MHz 1.3 s after a GPU prompt, 665 at 2.2 s, 204 by 3.8 s
 *   (jetson-nano-1, 2026-12-22). So reading more than 204 MHz is no failure.
 * - They stay up for hold_ms after the last holder or busy CPU. While they are
 *   up, a holder that begins or ends does not wake the governor: an ONNX
 *   benchmark does both many times a second.
 * - The governor runs on the last CPU, not on CPU 0: an EMC change is one BPMP
 *   call of 7-11 ms with interrupts masked, and CPU 0 runs the network. A
 *   fault there halts that CPU for good, with the governor and the fan task on
 *   it: the clocks then stay where they were.
 *
 * The shell changes the mode through a request the governor carries out
 * (cpu_boost_set_mode), so its clock calls can't cross the governor's. A
 * request stays in `boost` until it is answered, so a governor that replaces
 * a killed one finds it.
 */

#include "cpu_boost.h"

#include "bcm_mailbox_proto.h"
#include "config.h"
#include "debug.h"
#include "sched.h"
#include "sched_diag.h"
#include "smp.h"
#include "spinlock.h"
#include "task.h"
#include "timer.h"
#include <stddef.h>
#include <string.h>

/* One per SLM session (SLM_MAX_SESSIONS in the runtime is 4), and room for
 * killed ones the governor has not found yet. */
#define BOOST_MAX_HOLDERS   8u

/* A task that is RUNNING but current on no CPU, in looks at least this far
 * apart, ended with its CPU: a kernel fault on a Pi 5 secondary powers the
 * CPU off under the task (exceptions.c) and nothing marks the task. Once the
 * CPU is started again another task is current there. One look could fall
 * inside a context switch. */
#define BOOST_LOST_MS       (period_ms / 2u)

/* The longest wait between two tries of a failed restore: 30 s. */
#define BOOST_RETRY_MAX_MS  (60u * period_ms)

/* How long the shell waits for the governor. A killed one is replaced within
 * 2 s, and a BPMP call that gets no answer takes 100 ms. */
#define BOOST_ASK_MS        5000u

#if defined(ENABLE_BOOT_TESTS)
static _Atomic uint32_t period_ms = CPU_BOOST_PERIOD_MS;
#else
static const uint32_t period_ms = CPU_BOOST_PERIOD_MS;
#endif

struct boost_holder {
    uint32_t token;             /* 0: free */
    enum cpu_boost_use use;
    struct task *task;
    uint32_t generation;        /* the slot may hold another task later */
    uint64_t lost_since;        /* first look that found it lost; 0: not */
};

struct boost_domain {
    const struct cpu_boost_domain *cfg;
    bool raised;                /* a restore to saved_hz is owed */
    bool high;                  /* read back at its high rate since */
    bool attempted;             /* a raise was tried since it was last let go */
    uint32_t saved_hz;
    uint32_t reached_hz;        /* read back after the last raise; 0: unknown */
    uint32_t raise_retry_ms;    /* wait before the next raise; 0: none failed,
                                 * or it is not tried again (Pi 5) */
    uint64_t raise_retry_from;  /* when the last raise failed */
    bool holder_tried;          /* a raise was tried since a holder began */
    uint32_t retry_ms;       /* wait before the next restore; 0: none failed */
    uint64_t retry_from;        /* when the last restore failed */
    /* Governor only: one line from here when a failure starts, not one per
     * prompt or per retry. Cleared by the next success. The mailbox driver
     * prints its own line for every call that fails. */
    bool raise_failing;
    bool restore_failing;
    bool max_is_low;
};

/* What the shell asked for; see cpu_boost_set_mode. */
struct boost_request {
    enum cpu_boost_mode mode;
    uint32_t domain;            /* MANUAL: which one ... */
    uint32_t hz;                /* ... and its rate */
};

/* boost_lock covers all of it except `cfg`, `count` and `watches_busy`, set
 * once before the governor starts. Never held across a clock call or a wake. */
static DEFINE_SPINLOCK(boost_lock);
static struct {
    const struct cpu_boost_config *cfg;
    struct boost_domain domains[CPU_BOOST_MAX_DOMAINS];
    uint32_t count;             /* 0: no backend */
    bool watches_busy;          /* a domain follows busy CPUs */
    struct task *governor;
    uint32_t governor_generation;
    struct boost_holder holders[BOOST_MAX_HOLDERS];
    uint32_t last_token;
    uint64_t idle_from;         /* when the last holder ended */
    uint32_t busy_cpus;         /* bit per CPU busy at the last look */
    uint64_t busy_at;           /* the last look that found one */
    bool busy_period;           /* the busy rule keeps the clocks up */
    uint32_t busy_hold_ms;      /* wait from busy_at to the end of the period */
    uint64_t busy_lowered_at;   /* when that last lowered the clocks; 0: other
                                 * reasons kept them up then */
    enum cpu_boost_mode mode;   /* written by the governor only */
    uint32_t changes;
    struct boost_request request;
    uint32_t asked;             /* requests made, and answered: the same when */
    uint32_t answered;          /* none is open */
    int answer_rc;
    uint32_t answer_hz;
    uint32_t begun;
    uint32_t raises;
    uint32_t restores;
    uint32_t reaped;
    uint32_t raise_failures;
    uint32_t restore_failures;
    uint32_t warnings;
    uint32_t throttle_warnings;
} boost;

/* Governor only: throttling was reported, or could not be read, since the
 * last raise. */
static bool throttle_done;

/* The time for everything below. A test can set it and run governor_step()
 * itself; it then moves by one count per read. */
#if defined(ENABLE_BOOT_TESTS)
static _Atomic uint64_t test_now;       /* 0: the timer */
static uint32_t test_cpu = MAX_CPUS;    /* the only CPU looked at, if below */
static uint32_t test_busy_starts;       /* busy periods since the last reset */
static uint32_t test_busy_start_cpus;   /* the CPUs that began the last one */

static uint64_t time_now(void)
{
    return test_now != 0 ? test_now++ : timer_get_count();
}
#else
static uint64_t time_now(void)
{
    return timer_get_count();
}
#endif

static uint64_t ms_to_count(uint32_t ms)
{
    return timer_get_frequency() * ms / 1000u;
}

/* Another CPU's counter may be a little ahead on x86-64: that is 0 ms. */
static bool is_past(uint64_t from, uint32_t ms)
{
    const uint64_t now = time_now();
    return (now > from ? now - from : 0u) >= ms_to_count(ms);
}

/* ---- Holders ---- */

/* Whether the task slot no longer runs the task it did at `generation`.
 * A TERMINATED task may still be on its CPU until its next schedule(). */
static bool task_is_gone(const struct task *t, uint32_t generation)
{
    if (__atomic_load_n(&t->generation, __ATOMIC_ACQUIRE) != generation) {
        return true;
    }
    const task_state_t st = __atomic_load_n(&t->state, __ATOMIC_ACQUIRE);
    return (st == TASK_TERMINATED || st == TASK_DESTROYED) &&
           __atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) == 0;
}

static bool task_is_current_somewhere(const struct task *t)
{
    for (uint32_t c = 0; c < cpu_count && c < MAX_CPUS; c++) {
        if (task_current_on_cpu(c) == t) {
            return true;
        }
    }
    return false;
}

static bool holder_is_dead(struct boost_holder *h)
{
    if (task_is_gone(h->task, h->generation)) {
        return true;
    }
    if (__atomic_load_n(&h->task->state, __ATOMIC_ACQUIRE) == TASK_RUNNING &&
        !task_is_current_somewhere(h->task)) {
        const uint64_t now = time_now();
        if (h->lost_since == 0) {
            h->lost_since = now;
            return false;
        }
        return now - h->lost_since >= timer_get_frequency() * BOOST_LOST_MS / 1000u;
    }
    h->lost_since = 0;
    return false;
}

/* Drop holders whose task is gone; returns what the others run, as
 * CPU_BOOST_USE() bits. Call with boost_lock held. */
static uint32_t reap_holders_locked(void)
{
    uint32_t uses = 0;
    for (uint32_t i = 0; i < BOOST_MAX_HOLDERS; i++) {
        struct boost_holder *h = &boost.holders[i];
        if (h->token == 0) {
            continue;
        }
        if (holder_is_dead(h)) {
            h->token = 0;
            boost.reaped++;
            boost.idle_from = time_now();
        } else {
            uses |= CPU_BOOST_USE(h->use);
        }
    }
    return uses;
}

/* ---- Busy CPUs ---- */

/*
 * The load of a CPU is the part of a window of at least period_ms that it did
 * not spend in its idle loop's wait instruction. The loop adds that time up
 * (IDLE_WAIT in sched.c); the governor loads two words per CPU at each look and
 * wakes nobody.
 *
 * Counting the ticks that find the CPU idle would be cheaper, but wrong here.
 * Every sleep ends at a tick, so the work of a task that sleeps between its
 * turns starts right after one. If it is over before the next, no tick sees it:
 * work that fills a CPU at the low clocks could read 0 % at the high ones.
 *
 * There are two thresholds, because the clocks change what is measured. Work
 * that fills a CPU at the low clocks leaves it partly idle at the high ones, and
 * must not lower them for that: they would fall, the CPU would fill up, and they
 * would rise again, for as long as the work lasts. Work done N times faster
 * makes 1/N of the load, so with
 *
 *     BUSY_STAY_PERCENT * N < BUSY_RAISE_PERCENT
 *
 * a load that raised the clocks cannot lower them, for work up to N times
 * faster at the high clocks. The CPU clock makes N 2.4. The EMC's makes it
 * more for work that waits for memory: an iperf3 receive stops at 403 Mbit/s at
 * the low clocks, and 420 Mbit/s are a load of 34 % at the high ones, so about 3
 * (docs/jetson-bringup.md). BUSY_SPEEDUP leaves some room above that.
 *
 * The lower threshold holds for every CPU and until the hold is over, so that a
 * task which moves to another CPU stays busy there, and a load that dips under
 * it for one window keeps the clocks.
 *
 * No pair of thresholds covers every load: the EMC's rates are 15.7 apart, so
 * work that waits for memory can speed up by more than 4. Its clocks go up and
 * down. Each time a CPU is busy again within BUSY_AGAIN_MS of a lowering, the
 * hold doubles, up to BUSY_HOLD_MAX_MS, so that they end up changing about twice
 * a minute. The first busy period after a longer pause has hold_ms again. The
 * hold after an inference does not grow.
 *
 * - An idle CPU, or one whose tasks mostly sleep (this governor, the fan task,
 *   net_pump without traffic, a shell that waits for input), has a load of a
 *   few percent.
 * - A task that computes, or that yields with nothing else to run, makes 100 %.
 * - An interrupt handler is no idle time, so a CPU that only runs handlers is
 *   busy too.
 * - A wait that has not ended is not in the count yet. It ends with the next
 *   tick, so the load is wrong by a tick at most, 2 % of a window. A load that
 *   reads 90 % is at least 88 %, at least 22 % when done 4 times faster, and
 *   then reads at least 20 %.
 * - A CPU that takes no ticks is not busy, whatever runs there. That leaves out
 *   CPUs that are off, halted by a fault, or not started. With
 *   JETSON_HW_TICK=OFF schedule() makes the ticks, at most one per call, so a
 *   task that never yields is missed. CPU 0 never waits in its idle loop on
 *   that build (idle_task_func), so it is not watched. The others wait in WFE
 *   there with no tick to end it: a CPU that took two ticks early in a window
 *   and then waited past its end reads busy for that window, and raises the CPU
 *   and EMC clocks for one hold. The next look finds the wait, or no ticks.
 *
 * Both words are aligned and written by their CPU with one store each: a load
 * cannot tear, and an old value is only an earlier look.
 */
#define BUSY_MIN_TICKS      2u
#define BUSY_RAISE_PERCENT  90u
#define BUSY_STAY_PERCENT   20u
#define BUSY_SPEEDUP        4u
#define BUSY_ERROR_PERCENT  (100u * 1000u / TIMER_HZ / CPU_BOOST_PERIOD_MS)    /* a tick */
_Static_assert((BUSY_STAY_PERCENT + BUSY_ERROR_PERCENT) * BUSY_SPEEDUP <=
               BUSY_RAISE_PERCENT - BUSY_ERROR_PERCENT,
               "a load that raises the clocks could lower them");
#define BUSY_AGAIN_MS       (20u * period_ms)   /* 10 s */
#define BUSY_HOLD_MAX_MS    (60u * period_ms)   /* 30 s */
_Static_assert(CPU_BOOST_CPU_HIGH_HZ < BUSY_SPEEDUP * CPU_BOOST_CPU_LOW_HZ,
               "the CPU clock alone speeds work up by more than BUSY_SPEEDUP");

/* Governor only. */
static struct cpu_watch {
    uint64_t idle_time;         /* both as they were at `since` */
    uint32_t tick;
    uint64_t since;             /* 0: not looked at yet */
    bool busy;                  /* what the last complete window said */
    int32_t load;               /* its load in percent; -1: too few ticks */
} watch[MAX_CPUS];

/* Whether the load of `cpu` was at least `percent`. A look can come early (a
 * holder woke the governor) or late, so the window is closed by the time
 * measured. Until then the CPU is what it was. */
static bool cpu_is_busy(uint32_t cpu, uint64_t now, uint32_t percent)
{
    struct cpu_watch *w = &watch[cpu];
    const uint64_t window = now - w->since;
    if (w->since != 0 && window < ms_to_count(period_ms)) {
        return w->busy;
    }
    const uint64_t idle_time = __atomic_load_n(&sched_diag[cpu].idle_time, __ATOMIC_RELAXED);
    const uint32_t tick = sched_diag[cpu].tick;
    /* A wait that began before the window can make it more than the window. */
    const uint64_t idle = idle_time - w->idle_time;
    const uint64_t load = idle < window ? window - idle : 0u;
    const bool measured = w->since != 0 && tick - w->tick >= BUSY_MIN_TICKS;
    w->busy = measured && load * 100u >= window * percent;
    /* Read by cpu_boost_get_status() on any CPU. */
    __atomic_store_n(&w->load, measured ? (int32_t)(load * 100u / window) : -1,
                     __ATOMIC_RELAXED);
    w->idle_time = idle_time;
    w->tick = tick;
    w->since = now;
    return w->busy;
}

/* A bit for each CPU busy at the look at `now`. Only the governor writes
 * `busy_period`. */
static uint32_t find_busy_cpus(uint64_t now)
{
    if (!boost.watches_busy) {
        return 0;
    }
    const uint32_t percent = boost.busy_period ? BUSY_STAY_PERCENT : BUSY_RAISE_PERCENT;
#if defined(ENABLE_BOOT_TESTS)
    if (test_cpu < MAX_CPUS) {
        return cpu_is_busy(test_cpu, now, percent) ? 1u << test_cpu : 0u;
    }
#endif
    uint32_t busy = 0;
    for (uint32_t c = BUSY_FIRST_CPU; c < cpu_count && c < MAX_CPUS; c++) {
        busy |= cpu_is_busy(c, now, percent) ? 1u << c : 0u;
    }
    return busy;
}

/* What the look at `now` found, and whether the busy rule lets the clocks go. It
 * keeps them up for a busy period: from the first look that finds a busy CPU
 * until the hold after the last one is over. `others`: something else keeps
 * them up now.
 *
 * The hold grows only when the rule's own changes follow each other: this period
 * raised the clocks, and the end of the one before lowered them. Call with
 * boost_lock held. */
static bool busy_rule_is_over_locked(uint32_t busy, uint64_t now, bool others)
{
    boost.busy_cpus = busy;
    if (busy != 0) {
        if (!boost.busy_period) {
            bool high = false;
            for (uint32_t i = 0; i < boost.count; i++) {
                high |= boost.domains[i].cfg->for_cpu_work && boost.domains[i].raised;
            }
            const bool again = !high && boost.busy_lowered_at != 0 &&
                               now - boost.busy_lowered_at < ms_to_count(BUSY_AGAIN_MS);
            const uint32_t twice = 2u * boost.busy_hold_ms;
            boost.busy_hold_ms = !again ? boost.cfg->hold_ms :
                                 twice < BUSY_HOLD_MAX_MS ? twice : BUSY_HOLD_MAX_MS;
            boost.busy_period = true;
#if defined(ENABLE_BOOT_TESTS)
            test_busy_starts++;
            test_busy_start_cpus = busy;
#endif
        }
        boost.busy_at = now;
        return false;
    }
    if (boost.busy_period) {
        if (now - boost.busy_at < ms_to_count(boost.busy_hold_ms)) {
            return false;
        }
        boost.busy_period = false;
        boost.busy_lowered_at = others ? 0u : now;
    }
    return true;
}

/* Outside boost_lock. The governor can be killed and its slot reused
 * between the check and the wake; the new task then finds one wake pending
 * and its next sleep ends early, as any sleep may. */
static void wake_governor(void)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    struct task *g = boost.governor;
    const bool alive = g != NULL && !task_is_gone(g, boost.governor_generation);
    spin_unlock_irqrestore(&boost_lock, flags);
    if (alive) {
        task_sleep_wake(g);
    }
}

/* Whether a holder that begins or ends is news to the governor. Not while
 * only its own clock decides (hold_ms) or a mode set from the shell does.
 * Call with boost_lock held. */
static bool governor_is_needed_locked(void)
{
    if (boost.mode != CPU_BOOST_AUTO) {
        return false;
    }
    if (boost.cfg->hold_ms == 0) {
        return true;
    }
    for (uint32_t i = 0; i < boost.count; i++) {
        if (!boost.domains[i].high) {
            return true;
        }
    }
    return false;
}

static uint32_t begin_as(struct task *t, enum cpu_boost_use use)
{
    if (boost.count == 0 || t == NULL || (boost.cfg->uses & CPU_BOOST_USE(use)) == 0) {
        return 0;
    }
    uint32_t token = 0;
    bool wake = false;
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    for (uint32_t i = 0; i < BOOST_MAX_HOLDERS; i++) {
        struct boost_holder *h = &boost.holders[i];
        if (h->token != 0) {
            continue;
        }
        if (++boost.last_token == 0) {
            boost.last_token = 1;
        }
        token = boost.last_token;
        h->use = use;
        h->task = t;
        h->generation = t->generation;
        h->lost_since = 0;
        h->token = token;
        boost.begun++;
        wake = governor_is_needed_locked();
        break;
    }
    spin_unlock_irqrestore(&boost_lock, flags);
    if (wake) {
        wake_governor();
    }
    return token;
}

uint32_t cpu_boost_begin_for(enum cpu_boost_use use)
{
    return begin_as(task_current(), use);
}

uint32_t cpu_boost_begin(void)
{
    return cpu_boost_begin_for(CPU_BOOST_PROMPT_CPU);
}

void cpu_boost_end(uint32_t token)
{
    if (token == 0) {
        return;
    }
    bool wake = false;
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    for (uint32_t i = 0; i < BOOST_MAX_HOLDERS; i++) {
        if (boost.holders[i].token == token) {
            boost.holders[i].token = 0;
            boost.idle_from = time_now();
            wake = governor_is_needed_locked();
        }
    }
    spin_unlock_irqrestore(&boost_lock, flags);
    if (wake) {
        wake_governor();
    }
}

/* ---- The governor ---- */

static void count_locked(uint32_t *counter)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    (*counter)++;
    spin_unlock_irqrestore(&boost_lock, flags);
}

static void set_raised(struct boost_domain *d, uint32_t saved_hz)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    d->raised = true;
    d->saved_hz = saved_hz;
    spin_unlock_irqrestore(&boost_lock, flags);
}

static void set_reached(struct boost_domain *d, uint32_t hz)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    d->reached_hz = hz;
    spin_unlock_irqrestore(&boost_lock, flags);
}

static void set_high(struct boost_domain *d)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    d->high = true;
    spin_unlock_irqrestore(&boost_lock, flags);
}

/* Every clock change goes through here, so `changes` misses none. */
static int set_rate(struct boost_domain *d, uint32_t hz)
{
    count_locked(&boost.changes);
    return d->cfg->ops->set_rate(hz);
}

/* A domain with a fixed low rate is asked for a round number and BPMP answers
 * with a rate from its own table: 1 % is the same one. */
static bool rate_is(const struct boost_domain *d, uint32_t now, uint32_t want)
{
    const uint32_t off = now > want ? now - want : want - now;
    return off <= (d->cfg->low_hz != 0 ? want / 100u : 0u);
}

/* Whether to print about a failure: only when it starts. */
static bool failure_is_new(bool *failing)
{
    if (*failing) {
        return false;
    }
    *failing = true;
    count_locked(&boost.warnings);
    return true;
}

static void raise_failed(struct boost_domain *d, const char *what, int rc)
{
    count_locked(&boost.raise_failures);
    if (failure_is_new(&d->raise_failing)) {
        WARN("cpu_boost: the %s clock %s (rc=%d); inference runs at the clock "
             "it has", d->cfg->name, what, rc);
    }
}

static void raise_clock(struct boost_domain *d)
{
    const struct cpu_boost_ops *ops = d->cfg->ops;
    const char *name = d->cfg->name;
    uint32_t target = d->cfg->high_hz;
    uint32_t max = 0;
    throttle_done = false;
    set_reached(d, 0);
    if (ops->get_max != NULL && ops->get_max(&max) == 0 && max != 0) {
        if (max >= target) {
            d->max_is_low = false;
        } else {
            target = max;
            if (failure_is_new(&d->max_is_low)) {
                WARN("cpu_boost: the firmware allows the %s only %u Hz, not %u Hz; "
                     "prompts run at that", name, max, d->cfg->high_hz);
            }
        }
    }

    /* `raised` still set here means the last restore has not gone through:
     * the rate to put back is the one already saved. */
    if (!d->raised && d->cfg->low_hz != 0) {
        set_raised(d, d->cfg->low_hz);
    } else if (!d->raised) {
        uint32_t now = 0;
        const int rc = ops->get_rate(&now);
        if (rc != 0 || now == 0) {
            raise_failed(d, "cannot be read, not raising it", rc);
            return;
        }
        if (now >= target) {
            set_reached(d, now);
            set_high(d);
            return;             /* already there: nothing to put back */
        }
        set_raised(d, now);
    }

    /* A failed call may still have changed the clock (the reply came too
     * late), so `raised` stays and the saved rate is set again at the end. */
    const int rc = set_rate(d, target);
    if (rc != 0) {
        raise_failed(d, "could not be raised", rc);
        return;
    }
    uint32_t now = 0;
    const int read_rc = ops->get_rate(&now);
    set_reached(d, read_rc == 0 ? now : 0u);
    if (read_rc != 0 || now <= d->saved_hz) {
        raise_failed(d, "did not rise", read_rc);
        return;
    }
    count_locked(&boost.raises);
    if (rate_is(d, now, target)) {
        set_high(d);
        d->raise_failing = false;
    } else if (failure_is_new(&d->raise_failing)) {
        WARN("cpu_boost: asked for %u Hz, the %s clock is at %u Hz", target, name, now);
    }
}

/* Say it once per raise when the firmware holds the CPU back now. The target
 * stays: the firmware does the protecting. A word that cannot be read is not
 * asked for again until the next raise, because each failed call can take a
 * second and a mailbox buffer. */
static void look_for_throttling(const struct boost_domain *d)
{
    const struct cpu_boost_ops *ops = d->cfg->ops;
    if (ops->get_throttled == NULL || throttle_done) {
        return;
    }
    uint32_t word = 0;
    if (ops->get_throttled(&word) != 0) {
        throttle_done = true;
        return;
    }
    if ((word & CPU_BOOST_THROTTLED_NOW) == 0) {
        return;
    }
    throttle_done = true;
    count_locked(&boost.throttle_warnings);
    char names[56], temp[16] = "unknown";
    bcm_throttled_names(word, names, sizeof(names));
    uint32_t mc = 0;
    if (ops->get_temperature != NULL && ops->get_temperature(&mc) == 0) {
        (void)uart_snprintf(temp, sizeof(temp), "%u.%u C", mc / 1000u, mc % 1000u / 100u);
    }
    WARN("cpu_boost: the firmware holds the CPU back during an SLM prompt: %s "
         "(throttle word 0x%x), SoC temperature %s", names, word, temp);
}

/* The wait before a failed restore, or on the Jetson a failed raise, is tried
 * again. Twice as long after every failed try, from one look up to
 * BOOST_RETRY_MAX_MS. A mailbox that does not answer costs a second of
 * polling, a buffer and an [ERROR] line per call, and is unlikely to
 * recover within seconds. */
static uint32_t next_retry_ms(uint32_t last)
{
    if (last == 0) {
        return period_ms;
    }
    return last >= BOOST_RETRY_MAX_MS / 2u ? BOOST_RETRY_MAX_MS : 2u * last;
}

/* Whether a restore that returned `rc` and then read `now` is done. A floor
 * has to be accepted: a clock that is high by itself says nothing. */
static bool is_restored(const struct boost_domain *d, int rc, uint32_t now)
{
    if (d->cfg->low_is_floor) {
        return rc == 0 && (now >= d->saved_hz || rate_is(d, now, d->saved_hz));
    }
    return rate_is(d, now, d->saved_hz);
}

static void restore_clock(struct boost_domain *d)
{
    const uint32_t saved = d->saved_hz;
    uint32_t now = 0;
    const int rc = set_rate(d, saved);
    const int read_rc = d->cfg->ops->get_rate(&now);
    if (read_rc == 0 && is_restored(d, rc, now)) {
        irq_flags_t flags = spin_lock_irqsave(&boost_lock);
        d->raised = false;
        d->saved_hz = 0;
        d->retry_ms = 0;
        boost.restores++;
        spin_unlock_irqrestore(&boost_lock, flags);
        if (d->restore_failing) {
            d->restore_failing = false;
            INFO("cpu_boost: the %s clock is back at %u Hz", d->cfg->name, now);
        }
        return;
    }
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    boost.restore_failures++;
    d->retry_ms = next_retry_ms(d->retry_ms);
    d->retry_from = time_now();
    spin_unlock_irqrestore(&boost_lock, flags);
    if (failure_is_new(&d->restore_failing)) {
        WARN("cpu_boost: the %s clock is NOT back at %u Hz (set rc=%d, read "
             "rc=%d, %u Hz); trying again, at least every %u s", d->cfg->name,
             saved, rc, read_rc, now, BOOST_RETRY_MAX_MS / 1000u);
    }
}

/* Whether something keeps this domain high now, apart from the hold. `uses`:
 * what the registered holders run. Call with boost_lock held. */
static bool is_wanted_high_locked(const struct boost_domain *d, uint32_t uses)
{
    const uint32_t cpu_work = CPU_BOOST_USE(CPU_BOOST_LOAD);
    return boost.mode == CPU_BOOST_FIXED || (uses & ~cpu_work) != 0 ||
           (d->cfg->for_cpu_work && ((uses & cpu_work) != 0 || boost.busy_cpus != 0));
}

/* Raise a clock because something wants it high. The Pi 5's is tried once per
 * prompt: its mailbox can take a second to fail. */
static void raise_wanted(struct boost_domain *d)
{
    raise_clock(d);
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    d->raise_retry_ms = d->high || d->cfg->low_hz == 0 ? 0u : next_retry_ms(d->raise_retry_ms);
    d->raise_retry_from = time_now();
    spin_unlock_irqrestore(&boost_lock, flags);
}

static void governor_step(void)
{
    bool raise[CPU_BOOST_MAX_DOMAINS] = { false };
    bool restore[CPU_BOOST_MAX_DOMAINS] = { false };
    bool look[CPU_BOOST_MAX_DOMAINS] = { false };
    const uint64_t now = time_now();
    const uint32_t busy = find_busy_cpus(now);
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    const uint32_t uses = reap_holders_locked();
    const bool hold_over = is_past(boost.idle_from, boost.cfg->hold_ms);
    const bool busy_over = busy_rule_is_over_locked(
        busy, now, boost.mode != CPU_BOOST_AUTO || uses != 0 || !hold_over);
    if (boost.mode == CPU_BOOST_MANUAL) {
        spin_unlock_irqrestore(&boost_lock, flags);
        return;
    }
    for (uint32_t i = 0; i < boost.count; i++) {
        struct boost_domain *d = &boost.domains[i];
        const bool live = is_wanted_high_locked(d, uses);
        const bool idle = !live && hold_over && (busy_over || !d->cfg->for_cpu_work);
        /* A raise that failed for a busy CPU is tried at once for a holder that
         * begins later, once per series of holders as below. */
        const bool failed = d->raise_retry_ms != 0;
        raise[i] = live && (!d->attempted || (failed && uses != 0 && !d->holder_tried) ||
                            (failed && is_past(d->raise_retry_from, d->raise_retry_ms)));
        if (uses == 0 && hold_over) {
            d->holder_tried = false;
        }
        if (raise[i]) {
            d->holder_tried |= uses != 0;
            d->attempted = true;
        }
        if (live) {
            d->retry_ms = 0;    /* its end is worth a try at once */
        }
        restore[i] = idle && d->raised &&
                     (d->retry_ms == 0 || is_past(d->retry_from, d->retry_ms));
        /* At every look while raised, and before the first try of the
         * restore: a prompt can be shorter than a look. */
        look[i] = d->raised && !raise[i] && (live || (restore[i] && d->retry_ms == 0));
        /* From here on a new holder wakes the governor again, and the clock is
         * raised for whatever wants it next. Not before: inferences that follow
         * each other closely would each try a raise that fails. */
        if (idle) {
            d->high = false;
            d->attempted = false;
            d->raise_retry_ms = 0;
        }
    }
    spin_unlock_irqrestore(&boost_lock, flags);

    for (uint32_t i = 0; i < boost.count; i++) {
        if (look[i]) {
            look_for_throttling(&boost.domains[i]);
        }
        if (raise[i] && !boost.domains[i].high) {
            raise_wanted(&boost.domains[i]);
        }
    }
    for (uint32_t i = boost.count; i-- > 0;) {
        if (restore[i]) {
            restore_clock(&boost.domains[i]);
        }
    }
}

/* ---- Modes ---- */

/* The rates are no longer known: those with a low rate of their own have to
 * be set again, high or low. */
static void forget_rates(void)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    for (uint32_t i = 0; i < boost.count; i++) {
        struct boost_domain *d = &boost.domains[i];
        d->high = false;
        d->attempted = false;
        d->raise_retry_ms = 0;
        d->reached_hz = 0;
        if (d->cfg->low_hz != 0) {
            d->raised = true;
            d->saved_hz = d->cfg->low_hz;
        }
    }
    spin_unlock_irqrestore(&boost_lock, flags);
}

static int set_fixed(void)
{
    forget_rates();             /* so that every rate is read back now */
    int rc = 0;
    for (uint32_t i = 0; i < boost.count; i++) {
        raise_clock(&boost.domains[i]);
        if (!boost.domains[i].high) {
            rc = CPU_BOOST_ERR_CLOCK;
        }
    }
    return rc;
}

static int set_manual(const struct boost_request *req, uint32_t *got_hz)
{
    struct boost_domain *d = &boost.domains[req->domain];
    forget_rates();
    const int rc = set_rate(d, req->hz);
    if (rc != 0) {
        return CPU_BOOST_ERR_CLOCK;
    }
    return d->cfg->ops->get_rate(got_hz) == 0 ? 0 : CPU_BOOST_ERR_CLOCK;
}

/* Carry out the shell's request, if there is one. It is closed only at the
 * end, so a governor killed in between leaves it to the next one. */
static void answer_request(void)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    const bool open = boost.asked != boost.answered;
    const struct boost_request req = boost.request;
    enum cpu_boost_mode mode = boost.mode;
    spin_unlock_irqrestore(&boost_lock, flags);
    if (!open) {
        return;
    }

    int rc = 0;
    uint32_t got_hz = 0;
    switch (req.mode) {
    case CPU_BOOST_AUTO:
        /* set_manual() already left every rate to be set again. */
        mode = CPU_BOOST_AUTO;
        break;
    case CPU_BOOST_FIXED:
        rc = set_fixed();
        mode = rc == 0 ? CPU_BOOST_FIXED : CPU_BOOST_AUTO;
        break;
    case CPU_BOOST_MANUAL:
        rc = set_manual(&req, &got_hz);
        if (rc == 0) {
            mode = CPU_BOOST_MANUAL;
        }
        break;
    }

    flags = spin_lock_irqsave(&boost_lock);
    if (rc == 0) {
        boost.changes = 0;
    }
    boost.mode = mode;
    boost.idle_from = time_now();
    boost.answer_rc = rc;
    boost.answer_hz = got_hz;
    boost.answered++;
    spin_unlock_irqrestore(&boost_lock, flags);
}

static int ask_governor(const struct boost_request *req, uint32_t *got_hz)
{
    if (boost.count == 0) {
        return CPU_BOOST_ERR_NONE;
    }
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    if (boost.asked != boost.answered) {
        spin_unlock_irqrestore(&boost_lock, flags);
        return CPU_BOOST_ERR_BUSY;
    }
    boost.request = *req;
    const uint32_t mine = ++boost.asked;
    spin_unlock_irqrestore(&boost_lock, flags);
    wake_governor();

    const uint64_t t0 = time_now();
    while (!is_past(t0, BOOST_ASK_MS)) {
        flags = spin_lock_irqsave(&boost_lock);
        const uint32_t answered = boost.answered;
        const int rc = boost.answer_rc;
        const uint32_t hz = boost.answer_hz;
        spin_unlock_irqrestore(&boost_lock, flags);
        if (answered == mine) {
            if (got_hz != NULL) {
                *got_hz = hz;
            }
            return rc;
        }
        if ((int32_t)(answered - mine) > 0) {
            return CPU_BOOST_ERR_BUSY;  /* and another shell's came after it */
        }
        task_sleep_ms(1);
    }
    return CPU_BOOST_ERR_TIMEOUT;
}

int cpu_boost_set_mode(enum cpu_boost_mode mode)
{
    if (mode != CPU_BOOST_AUTO && mode != CPU_BOOST_FIXED) {
        return CPU_BOOST_ERR_NONE;
    }
    const struct boost_request req = { .mode = mode };
    return ask_governor(&req, NULL);
}

int cpu_boost_set_manual(const char *domain, uint32_t hz, uint32_t *got_hz)
{
    for (uint32_t i = 0; i < boost.count; i++) {
        if (strcmp(boost.domains[i].cfg->name, domain) == 0) {
            const struct boost_request req = {
                .mode = CPU_BOOST_MANUAL, .domain = i, .hz = hz,
            };
            return ask_governor(&req, got_hz);
        }
    }
    return CPU_BOOST_ERR_NONE;
}

void cpu_boost_count_change(void)
{
    count_locked(&boost.changes);
}

/* ---- The governor task ---- */

/* Until the next look, or until the hold after the last holder is over. */
static uint32_t sleep_ms_until_look(void)
{
    uint32_t ms = period_ms;
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    const uint32_t hold = boost.cfg->hold_ms;
    if (hold != 0 && !is_past(boost.idle_from, hold)) {
        const uint64_t now = time_now();
        const uint64_t since = now > boost.idle_from ? now - boost.idle_from : 0u;
        const uint32_t left = hold - (uint32_t)(since * 1000u / timer_get_frequency());
        if (left < ms) {
            ms = left != 0 ? left : 1u;
        }
    }
    spin_unlock_irqrestore(&boost_lock, flags);
    return ms;
}

static void governor_entry(void *arg)
{
    (void)arg;
    for (;;) {
        answer_request();
        governor_step();
        task_sleep_ms(sleep_ms_until_look());
    }
}

static int spawn_governor(void)
{
    /* Above the prompts: it runs for microseconds and then sleeps, and a
     * prompt on the same CPU must not hold it off. */
    struct task *t = task_create_with_priority("cpu_boost", governor_entry,
                                               NULL, TASK_PRIORITY_HIGH);
    if (t == NULL) {
        return -1;
    }
    t->cpu_affinity = boost.cfg->cpu;
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    boost.governor = t;
    boost.governor_generation = t->generation;
    /* The one before may have been killed between deciding on a raise and
     * making it. Trying again is harmless. */
    for (uint32_t i = 0; i < boost.count; i++) {
        boost.domains[i].attempted = false;
    }
    spin_unlock_irqrestore(&boost_lock, flags);
    if (scheduler_add_task(t) != 0) {
        /* Its CPU is not running (#1692). `governor` names a dead task now,
         * so the next keepalive tries again. */
        scheduler_terminate_task(t);
        task_destroy(t);
        return -1;
    }
    return 0;
}

static void install(const struct cpu_boost_config *cfg)
{
    ASSERT(cfg->count != 0 && cfg->count <= CPU_BOOST_MAX_DOMAINS);
    boost.cfg = cfg;
    for (uint32_t i = 0; i < cfg->count; i++) {
        boost.domains[i].cfg = &cfg->domains[i];
        boost.watches_busy |= cfg->domains[i].for_cpu_work;
    }
    boost.count = cfg->count;
    forget_rates();             /* boot left them high: lowered hold_ms from now */
    boost.idle_from = time_now();
}

int cpu_boost_start(const struct cpu_boost_config *cfg)
{
    install(cfg);
    if (spawn_governor() != 0) {
        boost.count = 0;
        WARN("cpu_boost: cannot create the governor task; the clocks stay as "
             "they are");
        return -1;
    }
    return 0;
}

static struct task *governor_if_alive(void)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    struct task *g = boost.governor;
    if (g != NULL && task_is_gone(g, boost.governor_generation)) {
        g = NULL;
    }
    spin_unlock_irqrestore(&boost_lock, flags);
    return g;
}

/* Only a governor that existed is replaced. None yet means that
 * cpu_boost_start() is about to make it: on the Jetson the fan task, which
 * calls this, starts first. If the new one cannot be created, `governor` still
 * names the dead one and the next call tries again. */
void cpu_boost_keepalive(void)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    const bool gone = boost.governor != NULL &&
                      task_is_gone(boost.governor, boost.governor_generation);
    spin_unlock_irqrestore(&boost_lock, flags);
    if (gone) {
        WARN("cpu_boost: the governor task is gone, starting it again");
        (void)spawn_governor();
    }
}

void cpu_boost_get_status(struct cpu_boost_status *out)
{
    const bool alive = governor_if_alive() != NULL;
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    *out = (struct cpu_boost_status){
        .available = boost.count != 0,
        .governor_alive = alive,
        .all_high = boost.count != 0,
        .wanted_high = true,
        .busy_cpus = boost.busy_cpus,
        .watches_busy = boost.watches_busy,
        .busy_hold_ms = boost.busy_hold_ms,
        .mode = boost.mode,
        .changes = boost.changes,
        .begun = boost.begun,
        .saved_hz = boost.domains[0].saved_hz,
        .raises = boost.raises,
        .restores = boost.restores,
        .reaped = boost.reaped,
        .raise_failures = boost.raise_failures,
        .restore_failures = boost.restore_failures,
        .warnings = boost.warnings,
        .throttle_warnings = boost.throttle_warnings,
    };
    uint32_t uses = 0;
    for (uint32_t i = 0; i < BOOST_MAX_HOLDERS; i++) {
        if (boost.holders[i].token != 0) {
            out->holders++;
            out->loads += boost.holders[i].use == CPU_BOOST_LOAD ? 1u : 0u;
            uses |= CPU_BOOST_USE(boost.holders[i].use);
        }
    }
    for (uint32_t i = 0; i < boost.count; i++) {
        const struct boost_domain *d = &boost.domains[i];
        out->raised |= d->raised;
        out->all_high &= d->high;
        out->wanted_high &= d->high || !is_wanted_high_locked(d, uses);
        if (d->retry_ms > out->retry_ms) {
            out->retry_ms = d->retry_ms;
        }
    }
    spin_unlock_irqrestore(&boost_lock, flags);
    memset(out->load, 0xFF, sizeof(out->load));     /* -1 */
    for (uint32_t c = BUSY_FIRST_CPU; c < cpu_count && c < MAX_CPUS; c++) {
        out->load[c] = __atomic_load_n(&watch[c].load, __ATOMIC_RELAXED);
    }
}

bool cpu_boost_prompt_rate(const char *domain, uint64_t *hz)
{
    bool known = true;
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    for (uint32_t i = 0; i < boost.count; i++) {
        const struct boost_domain *d = &boost.domains[i];
        if (boost.mode != CPU_BOOST_AUTO || strcmp(d->cfg->name, domain) != 0) {
            continue;
        }
        known = d->reached_hz != 0;
        if (known) {
            *hz = d->reached_hz;
        }
    }
    spin_unlock_irqrestore(&boost_lock, flags);
    return known;
}

/* ---- Pi 5 backend ---- */

#if defined(PLATFORM_RASPI5)
#include "bcm_mailbox.h"

static int mailbox_get_rate(uint32_t *hz)
{
    return bcm_mailbox_get_clock_rate(BCM_CLOCK_ARM, hz);
}

static int mailbox_get_max(uint32_t *hz)
{
    return bcm_mailbox_get_max_clock_rate(BCM_CLOCK_ARM, hz);
}

static int mailbox_set_rate(uint32_t hz)
{
    return bcm_mailbox_set_clock_rate(BCM_CLOCK_ARM, hz, NULL);
}

static const struct cpu_boost_ops mailbox_ops = {
    .get_rate = mailbox_get_rate,
    .get_max = mailbox_get_max,
    .set_rate = mailbox_set_rate,
    .get_throttled = bcm_mailbox_get_throttled,
    .get_temperature = bcm_mailbox_get_temperature,
};

static const struct cpu_boost_domain pi5_cpu = {
    .name = "CPU", .high_hz = CPU_BOOST_TARGET_HZ, .ops = &mailbox_ops,
};

/* Only for prompts that compute on the CPU (#1544). hold_ms is 0: the clock
 * goes back as soon as the last one ends. */
const struct cpu_boost_config cpu_boost_pi5_config = {
    .domains = &pi5_cpu,
    .count = 1,
    .uses = CPU_BOOST_USE(CPU_BOOST_PROMPT_CPU),
    .cpu = 0,                   /* the one CPU it cannot be lost with, see above */
};
#endif /* PLATFORM_RASPI5 */

/* ---- Tests ---- */

#if defined(ENABLE_BOOT_TESTS)
uint32_t cpu_boost_begin_as_for_test(struct task *t)
{
    return begin_as(t, CPU_BOOST_PROMPT_CPU);
}

struct task *cpu_boost_governor_for_test(void)
{
    return governor_if_alive();
}

void cpu_boost_set_period_for_test(uint32_t ms)
{
    period_ms = ms;
}

void cpu_boost_forget_governor_for_test(void)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    boost.governor = NULL;
    spin_unlock_irqrestore(&boost_lock, flags);
}

bool cpu_boost_reset_for_test(void)
{
    struct task *g = governor_if_alive();
    if (g != NULL) {
        const int rc = task_kill(g, boost.governor_generation);
        if (rc != TASK_KILL_OK && rc != TASK_KILL_GONE && rc != TASK_KILL_ALREADY) {
            return false;
        }
    }
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    const uint32_t last_token = boost.last_token;
    memset(&boost, 0, sizeof(boost));
    boost.last_token = last_token;      /* an old token must stay unknown */
    test_busy_starts = 0;
    test_busy_start_cpus = 0;
    spin_unlock_irqrestore(&boost_lock, flags);
    throttle_done = false;
    memset(watch, 0, sizeof(watch));
    test_now = 0;
    test_cpu = MAX_CPUS;
    return true;
}

void cpu_boost_simulate_for_test(const struct cpu_boost_config *cfg, uint32_t cpu,
                                 uint64_t now)
{
    test_now = now;
    test_cpu = cpu;
    install(cfg);
}

void cpu_boost_step_for_test(uint64_t now)
{
    test_now = now;
    governor_step();
}

uint32_t cpu_boost_busy_starts_for_test(uint32_t *last_cpus)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    const uint32_t starts = test_busy_starts;
    *last_cpus = test_busy_start_cpus;
    spin_unlock_irqrestore(&boost_lock, flags);
    return starts;
}

bool cpu_boost_watch_for_test(uint32_t cpu, uint64_t now, bool was_busy)
{
    return cpu_is_busy(cpu, now, was_busy ? BUSY_STAY_PERCENT : BUSY_RAISE_PERCENT);
}
#endif /* ENABLE_BOOT_TESTS */
