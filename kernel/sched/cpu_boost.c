/*
 * cpu_boost.c — raise the CPU clock while SLM prompts run (#1544).
 *
 * The clock must come back on every way a prompt can end. A prompt that
 * returns, fails or is stopped drops its holder itself (the Rust guard in
 * rust_slm_prompt_ex_seq). A killed prompt runs no cleanup: the runtime is
 * built with panic=abort and task_kill() only stops the task. Its slot can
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
 * `reboot`, `shutdown` and `kernel activate` call cpu_boost_leave(), which
 * has the clock put back first.
 *
 * Accepted limit: a kernel panic or a fault that halts CPU 0 while a prompt
 * runs can leave the clock raised until the board is reset. A mailbox call
 * there is unsafe: the code that failed, on this CPU or on one that was
 * stopped, may hold mbox_lock, and the call would then spin for ever instead
 * of printing the dump. It also polls for up to a second.
 */

#include "cpu_boost.h"

#include "bcm_mailbox_proto.h"
#include "config.h"
#include "debug.h"
#include "sched.h"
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

#if defined(ENABLE_BOOT_TESTS)
static _Atomic uint32_t period_ms = CPU_BOOST_PERIOD_MS;
#else
static const uint32_t period_ms = CPU_BOOST_PERIOD_MS;
#endif

struct boost_holder {
    uint32_t token;             /* 0: free */
    struct task *task;
    uint32_t generation;        /* the slot may hold another task later */
    uint64_t lost_since;        /* first look that found it lost; 0: not */
};

/* boost_lock covers all of it except `ops`, set once before the governor
 * starts. Never held across a clock call or a wake. */
static DEFINE_SPINLOCK(boost_lock);
static struct {
    const struct cpu_boost_ops *ops;
    struct task *governor;
    uint32_t governor_generation;
    struct boost_holder holders[BOOST_MAX_HOLDERS];
    uint32_t last_token;
    bool raised;
    bool attempted;             /* a raise was tried for the current holders */
    bool calling;               /* the governor is in, or about to make, a clock call */
    bool leaving;               /* cpu_boost_leave(): act as if no prompt ran */
    uint32_t saved_hz;
    uint32_t retry_ms;          /* wait before the next restore; 0: none failed */
    uint64_t retry_from;        /* when the last restore failed */
    uint32_t raises;
    uint32_t restores;
    uint32_t reaped;
    uint32_t raise_failures;
    uint32_t restore_failures;
    uint32_t warnings;
    uint32_t throttle_warnings;
} boost;

/* Governor only: one line from here when a failure starts, not one per
 * prompt or per retry. Cleared by the next success. The mailbox driver
 * prints its own line for every call that fails. */
static bool raise_failing;
static bool restore_failing;
static bool max_is_low;

/* Governor only: throttling was reported, or could not be read, since the
 * last raise. */
static bool throttle_done;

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
        const uint64_t now = timer_get_count();
        if (h->lost_since == 0) {
            h->lost_since = now;
            return false;
        }
        return now - h->lost_since >= timer_get_frequency() * BOOST_LOST_MS / 1000u;
    }
    h->lost_since = 0;
    return false;
}

/* Drop holders whose task is gone; returns how many are left. Call with
 * boost_lock held. */
static uint32_t reap_holders_locked(void)
{
    uint32_t live = 0;
    for (uint32_t i = 0; i < BOOST_MAX_HOLDERS; i++) {
        struct boost_holder *h = &boost.holders[i];
        if (h->token == 0) {
            continue;
        }
        if (holder_is_dead(h)) {
            h->token = 0;
            boost.reaped++;
        } else {
            live++;
        }
    }
    return live;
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

static uint32_t begin_as(struct task *t)
{
    if (boost.ops == NULL || t == NULL) {
        return 0;
    }
    uint32_t token = 0;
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
        h->task = t;
        h->generation = t->generation;
        h->lost_since = 0;
        h->token = token;
        break;
    }
    spin_unlock_irqrestore(&boost_lock, flags);
    if (token != 0) {
        wake_governor();
    }
    return token;
}

uint32_t cpu_boost_begin(void)
{
    return begin_as(task_current());
}

void cpu_boost_end(uint32_t token)
{
    if (token == 0) {
        return;
    }
    bool found = false;
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    for (uint32_t i = 0; i < BOOST_MAX_HOLDERS; i++) {
        if (boost.holders[i].token == token) {
            boost.holders[i].token = 0;
            found = true;
        }
    }
    spin_unlock_irqrestore(&boost_lock, flags);
    if (found) {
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

static void set_raised(bool raised, uint32_t saved_hz)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    boost.raised = raised;
    boost.saved_hz = saved_hz;
    spin_unlock_irqrestore(&boost_lock, flags);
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

static void raise_failed(const char *what, int rc)
{
    count_locked(&boost.raise_failures);
    if (failure_is_new(&raise_failing)) {
        WARN("cpu_boost: %s (rc=%d); prompts run at the clock the CPU has",
             what, rc);
    }
}

static void raise_clock(void)
{
    const struct cpu_boost_ops *ops = boost.ops;
    uint32_t target = CPU_BOOST_TARGET_HZ;
    uint32_t max = 0;
    throttle_done = false;
    if (ops->get_max(&max) == 0 && max != 0) {
        if (max >= target) {
            max_is_low = false;
        } else {
            target = max;
            if (failure_is_new(&max_is_low)) {
                WARN("cpu_boost: the firmware allows the CPU only %u Hz, not %u Hz; "
                     "prompts run at that", max, CPU_BOOST_TARGET_HZ);
            }
        }
    }

    /* `raised` still set here means the last restore has not gone through:
     * the rate to put back is the one already saved. */
    if (!boost.raised) {
        uint32_t now = 0;
        const int rc = ops->get_rate(&now);
        if (rc != 0 || now == 0) {
            raise_failed("cannot read the CPU clock, not raising it", rc);
            return;
        }
        if (now >= target) {
            return;             /* already there: nothing to put back */
        }
        set_raised(true, now);
    }

    /* A failed call may still have changed the clock (the reply came too
     * late), so `raised` stays and the saved rate is set again at the end. */
    const int rc = ops->set_rate(target);
    if (rc != 0) {
        raise_failed("raising the CPU clock failed", rc);
        return;
    }
    uint32_t now = 0;
    const int read_rc = ops->get_rate(&now);
    if (read_rc != 0 || now <= boost.saved_hz) {
        raise_failed("the CPU clock did not rise", read_rc);
        return;
    }
    count_locked(&boost.raises);
    if (now == target) {
        raise_failing = false;
    } else if (failure_is_new(&raise_failing)) {
        WARN("cpu_boost: asked for %u Hz, the CPU clock is at %u Hz", target, now);
    }
}

/* Say it once per raise when the firmware holds the CPU back now. The target
 * stays: the firmware does the protecting. A word that cannot be read is not
 * asked for again until the next raise, because each failed call can take a
 * second and a mailbox buffer. */
static void look_for_throttling(void)
{
    const struct cpu_boost_ops *ops = boost.ops;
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

/* Twice as long after every failed try, from one look up to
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

static void restore_clock(void)
{
    const struct cpu_boost_ops *ops = boost.ops;
    const uint32_t saved = boost.saved_hz;
    uint32_t now = 0;
    const int rc = ops->set_rate(saved);
    const int read_rc = ops->get_rate(&now);
    if (read_rc == 0 && now == saved) {
        irq_flags_t flags = spin_lock_irqsave(&boost_lock);
        boost.raised = false;
        boost.saved_hz = 0;
        boost.retry_ms = 0;
        boost.restores++;
        spin_unlock_irqrestore(&boost_lock, flags);
        if (restore_failing) {
            restore_failing = false;
            INFO("cpu_boost: the CPU clock is back at %u Hz", now);
        }
        return;
    }
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    boost.restore_failures++;
    boost.retry_ms = next_retry_ms(boost.retry_ms);
    boost.retry_from = timer_get_count();
    spin_unlock_irqrestore(&boost_lock, flags);
    if (failure_is_new(&restore_failing)) {
        WARN("cpu_boost: the CPU clock is NOT back at %u Hz (set rc=%d, read "
             "rc=%d, %u Hz); trying again, at least every %u s", saved, rc,
             read_rc, now, BOOST_RETRY_MAX_MS / 1000u);
    }
}

/* Call with boost_lock held. */
static bool retry_is_due_locked(void)
{
    return boost.retry_ms == 0 ||
           timer_get_count() - boost.retry_from >=
               timer_get_frequency() * boost.retry_ms / 1000u;
}

static void governor_step(void)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    const uint32_t holders = reap_holders_locked();
    const bool live = holders != 0 && !boost.leaving;
    if (live) {
        boost.retry_ms = 0;     /* its end is worth a try at once */
    }
    const bool raise = live && !boost.attempted;
    const bool restore = !live && boost.raised && retry_is_due_locked();
    /* At every look while raised, and before the first try of the restore:
     * a prompt can be shorter than a look. */
    const bool look = boost.raised && !raise &&
                      (live || (restore && boost.retry_ms == 0));
    boost.attempted = live;
    boost.calling = raise || restore || look;
    spin_unlock_irqrestore(&boost_lock, flags);

    if (look) {
        look_for_throttling();
    }
    if (raise) {
        raise_clock();
    } else if (restore) {
        restore_clock();
    }

    flags = spin_lock_irqsave(&boost_lock);
    boost.calling = false;
    spin_unlock_irqrestore(&boost_lock, flags);
}

static void governor_entry(void *arg)
{
    (void)arg;
    for (;;) {
        governor_step();
        task_sleep_ms(period_ms);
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
    t->cpu_affinity = 0;        /* the one CPU it cannot be lost with, see above */
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    boost.governor = t;
    boost.governor_generation = t->generation;
    /* The one before may have been killed between deciding on a raise and
     * making it. Trying again is harmless. */
    boost.attempted = false;
    spin_unlock_irqrestore(&boost_lock, flags);
    scheduler_add_task(t);
    return 0;
}

int cpu_boost_start(const struct cpu_boost_ops *ops)
{
    boost.ops = ops;
    if (spawn_governor() != 0) {
        boost.ops = NULL;
        WARN("cpu_boost: cannot create the governor task; prompts run at the "
             "clock the CPU has");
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

void cpu_boost_keepalive(void)
{
    /* Not while leaving: cpu_boost_leave() does a dead governor's work. */
    if (boost.ops != NULL && !boost.leaving && governor_if_alive() == NULL) {
        WARN("cpu_boost: the governor task is gone, starting it again");
        (void)spawn_governor();
    }
}

bool cpu_boost_leave(bool may_sleep, uint32_t limit_ms)
{
    if (boost.ops == NULL) {
        return true;
    }
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    boost.leaving = true;
    boost.retry_ms = 0;
    spin_unlock_irqrestore(&boost_lock, flags);
    wake_governor();

    const uint64_t limit = timer_get_frequency() * limit_ms / 1000u;
    const uint64_t start = timer_get_count();
    bool pending;
    for (;;) {
        const bool expired = timer_get_count() - start >= limit;
        const bool alive = governor_if_alive() != NULL;
        flags = spin_lock_irqsave(&boost_lock);
        /* `calling` too: a raise decided on before `leaving` was set may not
         * have noted `raised` yet. It says nothing about a dead governor. */
        pending = boost.raised || (alive && boost.calling);
        spin_unlock_irqrestore(&boost_lock, flags);
        if (pending && !alive) {
            restore_clock();
            flags = spin_lock_irqsave(&boost_lock);
            pending = boost.raised;
            spin_unlock_irqrestore(&boost_lock, flags);
            break;
        }
        if (!pending || expired) {
            break;
        }
        if (may_sleep) {
            task_sleep_ms(1);
        } else {
            timer_busy_wait_us(1000);
        }
    }
    if (pending) {
        WARN("cpu_boost: going on without the CPU clock put back");
    }
    return !pending;
}

void cpu_boost_stay(void)
{
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    const bool was_leaving = boost.leaving;
    boost.leaving = false;
    spin_unlock_irqrestore(&boost_lock, flags);
    if (was_leaving) {
        wake_governor();
    }
}

void cpu_boost_get_status(struct cpu_boost_status *out)
{
    const bool alive = governor_if_alive() != NULL;
    irq_flags_t flags = spin_lock_irqsave(&boost_lock);
    *out = (struct cpu_boost_status){
        .available = boost.ops != NULL,
        .governor_alive = alive,
        .raised = boost.raised,
        .saved_hz = boost.saved_hz,
        .raises = boost.raises,
        .restores = boost.restores,
        .reaped = boost.reaped,
        .raise_failures = boost.raise_failures,
        .restore_failures = boost.restore_failures,
        .warnings = boost.warnings,
        .throttle_warnings = boost.throttle_warnings,
        .retry_ms = boost.retry_ms,
    };
    for (uint32_t i = 0; i < BOOST_MAX_HOLDERS; i++) {
        out->holders += boost.holders[i].token != 0 ? 1u : 0u;
    }
    spin_unlock_irqrestore(&boost_lock, flags);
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

const struct cpu_boost_ops cpu_boost_mailbox_ops = {
    .get_rate = mailbox_get_rate,
    .get_max = mailbox_get_max,
    .set_rate = mailbox_set_rate,
    .get_throttled = bcm_mailbox_get_throttled,
    .get_temperature = bcm_mailbox_get_temperature,
};
#endif /* PLATFORM_RASPI5 */

/* ---- Tests ---- */

#if defined(ENABLE_BOOT_TESTS)
uint32_t cpu_boost_begin_as_for_test(struct task *t)
{
    return begin_as(t);
}

struct task *cpu_boost_governor_for_test(void)
{
    return governor_if_alive();
}

void cpu_boost_set_period_for_test(uint32_t ms)
{
    period_ms = ms;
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
    spin_unlock_irqrestore(&boost_lock, flags);
    raise_failing = false;
    restore_failing = false;
    max_is_low = false;
    throttle_done = false;
    return true;
}
#endif /* ENABLE_BOOT_TESTS */
