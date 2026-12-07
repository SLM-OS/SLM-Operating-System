/*
 * lockdep.c - lockdep-lite for C spinlock_t (LOCKDEP=ON only)
 *
 * Built only when CMake's LOCKDEP option is on (debug / boot-test
 * kernels). See kernel/include/lockdep.h for the checks and
 * docs/lockdep.md for the design. Summary:
 *
 *  - Classes. Each lock resolves to a lockdep_key (spinlock.h); the key
 *    caches its class index. Up to LD_MAX_CLASSES classes.
 *  - Held-lock stack. One per CPU. An entry is pushed after the raw lock
 *    is taken and popped before the raw unlock. Each acquisition gets a
 *    token (CPU + 1 | sequence << 8) stored in the lock (ld_owner) and in
 *    the entry; an entry whose lock no longer carries its token is stale
 *    (released elsewhere, or orphaned at task exit) and is dropped.
 *    Spinlocks do not disable preemption here, so a task can be switched
 *    out holding one: schedule() moves the CPU's entries (and its IRQ
 *    depth) into a per-task save slot at switch-out and back at
 *    switch-in, so the stack always describes the context running on the
 *    CPU.
 *  - Order. A first-seen pair matrix of class edges (held -> taken). A new
 *    edge A -> B triggers a search for a path B -> ... -> A; one found is
 *    an order inversion (ABBA when the path is one edge).
 *  - IRQ usage. A class acquired in IRQ context and a class acquired with
 *    IRQs enabled (outside IRQ context) is IRQ-unsafe. A successful
 *    trylock marks usage like any acquisition (the lock is held, so an
 *    IRQ on the same CPU can still deadlock on it) but adds no order edge
 *    to itself, since it cannot deadlock by waiting.
 *  - Unlock. A lock released by a context whose held stack does not
 *    have it, on a CPU other than the one it was taken on, is a
 *    cross-CPU unlock. A task that migrated while holding a lock carries
 *    the entry with it, so its own unlock on the new CPU is not one.
 *  - Reports print with this CPU's lockdep recursion flag set, so the
 *    UART lock taken by uart_printf is not tracked, and never under the
 *    graph lock.
 */

#include "lockdep.h"
#include "spinlock.h"
#include "arch.h"
#include "cacheline.h"
#include "config.h"
#include "kprintf.h"
#include "smp.h"
#include "task.h"
#include "uart.h"
#include <stdarg.h>
#include <stddef.h>

#define LD_MAX_CLASSES   1024u
#define LD_WORDS         (LD_MAX_CLASSES / 64u)
#define LD_DEPTH         24u
#define LD_MAX_EDGES     4096u
#define LD_MAX_REPORTED  1024u

#define LD_USED_IN_IRQ   0x1u
#define LD_USED_IRQS_ON  0x2u

#define LD_F_ANON        0x8000u     /* class keyed by its first acquire site */

struct ld_class {
    struct lockdep_key *key;
    uint16_t flags;
    uint32_t usage;
    struct lockdep_key *irq_site;
    struct lockdep_key *on_site;
    uint32_t irq_cpu;
    uint32_t on_cpu;
    uint32_t on_task;
};

struct ld_held {
    spinlock_t *lock;
    struct lockdep_key *site;
    uint32_t token;
    uint16_t cls;
    uint16_t sub;
};

struct ld_cpu {
    struct ld_held held[LD_DEPTH];
    uint32_t depth;
    uint32_t irq_depth;
    uint32_t seq;
    uint32_t in_ld;
    char buf[640];
} CACHE_LINE_ALIGNED;

struct ld_task {
    struct ld_held held[LD_DEPTH];
    uint32_t depth;
    uint32_t irq_depth;
};

struct ld_edge_rec {
    uint16_t from, to;
    uint32_t cpu;
    uint32_t task;
    struct lockdep_key *from_site;
    struct lockdep_key *to_site;
};

struct ld_reported {
    uint8_t check;
    uint16_t a, b;
    const void *site;
};

static volatile uint32_t ld_on;
static volatile uint32_t ld_graph;              /* raw lock, IRQs masked */
static struct ld_cpu ld_cpus[MAX_CPUS];
static struct ld_task ld_tasks[MAX_TASKS];
static struct ld_class ld_classes[LD_MAX_CLASSES];
static uint32_t ld_nclasses;
static uint64_t ld_edges[LD_MAX_CLASSES][LD_WORDS];
static struct ld_edge_rec ld_edge_recs[LD_MAX_EDGES];
static uint32_t ld_nedges;
static struct ld_reported ld_reported[LD_MAX_REPORTED];
static uint32_t ld_nreported;
static uint16_t ld_bfs_parent[LD_MAX_CLASSES];
static uint16_t ld_bfs_queue[LD_MAX_CLASSES];
static uint64_t ld_bfs_seen[LD_WORDS];

static volatile uint32_t ld_count_total;
static volatile uint32_t ld_count[LOCKDEP_NCHECKS];
static volatile uint32_t ld_count_unlisted;
static volatile uint16_t ld_last[LOCKDEP_NCHECKS][2];
static volatile uint32_t ld_internal_reported;

static const char *const ld_check_names[LOCKDEP_NCHECKS] = {
    "order-inversion", "irq-unsafe", "sleep-under-lock", "cross-cpu-unlock",
    "held-at-exit", "recursion", "internal",
};

/* ------------------------------------------------------------------ */

static inline void ld_graph_lock(void)
{
    while (__atomic_exchange_n(&ld_graph, 1u, __ATOMIC_ACQUIRE) != 0) {
        while (__atomic_load_n(&ld_graph, __ATOMIC_RELAXED) != 0) {
#if defined(PLATFORM_X86_64)
            __asm__ volatile("pause" ::: "memory");
#else
            __asm__ volatile("yield" ::: "memory");
#endif
        }
    }
}

static inline void ld_graph_unlock(void)
{
    __atomic_store_n(&ld_graph, 0u, __ATOMIC_RELEASE);
}

static inline uint32_t ld_cpu_id(void)
{
    uint32_t c = cpu_id();
    return c < MAX_CPUS ? c : 0;
}

static inline struct ld_cpu *ld_this(void)
{
    return &ld_cpus[ld_cpu_id()];
}

static const char *ld_anon(uint32_t cls)
{
    return (ld_classes[cls].flags & LD_F_ANON) ? "anon@" : "";
}

static const char *ld_name(uint32_t cls)
{
    return ld_classes[cls].key->name;
}

static const char *ld_site(const struct lockdep_key *site)
{
    return site ? site->name : "?";
}

static uint32_t ld_task_id(void)
{
    struct task *t = task_current();
    return t ? t->id : 0;
}

static const char *ld_task_name(void)
{
    struct task *t = task_current();
    return t ? t->name : "(none)";
}

static struct ld_task *ld_slot(const struct task *t)
{
    if (t == NULL) {
        return NULL;
    }
    const struct task *base = task_slot(0);
    if (base == NULL || t < base) {
        return NULL;
    }
    uintptr_t idx = (uintptr_t)(t - base);
    return idx < MAX_TASKS ? &ld_tasks[idx] : NULL;
}

/* Under the graph lock: true the first time (check, a, b, site) is seen. */
static bool ld_first_report(enum lockdep_check check, uint32_t a, uint32_t b,
                            const void *site)
{
    for (uint32_t i = 0; i < ld_nreported; i++) {
        const struct ld_reported *r = &ld_reported[i];
        if (r->check == check && r->a == a && r->b == b && r->site == site) {
            return false;
        }
    }
    if (ld_nreported < LD_MAX_REPORTED) {
        ld_reported[ld_nreported++] = (struct ld_reported){
            .check = (uint8_t)check, .a = (uint16_t)a, .b = (uint16_t)b, .site = site,
        };
    }
    return true;
}

static bool ld_first_report_locked(enum lockdep_check check, uint32_t a, uint32_t b,
                                   const void *site)
{
    ld_graph_lock();
    bool first = ld_first_report(check, a, b, site);
    ld_graph_unlock();
    return first;
}

/* Count and print one report. a/b are class indices (b may be a). The
 * caller has IRQs masked and does not hold the graph lock. */
static void ld_report(struct ld_cpu *c, enum lockdep_check check, uint32_t a,
                      uint32_t b, const char *fmt, ...)
{
    bool seeded = (ld_classes[a].flags & LOCKDEP_F_SEEDED) ||
                  (ld_classes[b].flags & LOCKDEP_F_SEEDED);
    __atomic_fetch_add(&ld_count_total, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&ld_count[check], 1u, __ATOMIC_RELAXED);
    if (!seeded) {
        __atomic_fetch_add(&ld_count_unlisted, 1u, __ATOMIC_RELAXED);
    }
    ld_last[check][0] = (uint16_t)(a + 1);
    ld_last[check][1] = (uint16_t)(b + 1);

    va_list ap;
    va_start(ap, fmt);
    (void)uart_vsnprintf(c->buf, sizeof(c->buf), fmt, ap);
    va_end(ap);

    c->in_ld++;
    uart_printf("LOCKDEP: %s: %s\n", ld_check_names[check], c->buf);
    c->in_ld--;
}

static void ld_report_internal(struct ld_cpu *c, const char *what)
{
    if (__atomic_exchange_n(&ld_internal_reported, 1u, __ATOMIC_RELAXED) != 0) {
        return;
    }
    __atomic_fetch_add(&ld_count_total, 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&ld_count[LOCKDEP_INTERNAL], 1u, __ATOMIC_RELAXED);
    __atomic_fetch_add(&ld_count_unlisted, 1u, __ATOMIC_RELAXED);
    c->in_ld++;
    uart_printf("LOCKDEP: internal: %s on cpu %u; tracking reduced\n",
                what, ld_cpu_id());
    c->in_ld--;
}

/* Class index + 1 for this lock, registering the class on first use;
 * 0 if the class table is full. IRQs masked. */
static uint32_t ld_class_of(struct ld_cpu *c, spinlock_t *l, struct lockdep_key *site)
{
    struct lockdep_key *k = l->ld_key;
    bool anon = false;
    if (k == NULL) {
        /* Never initialised: the first acquire site becomes the class.
         * CAS so two CPUs racing on a fresh lock agree on one key. */
        struct lockdep_key *expected = NULL;
        if (__atomic_compare_exchange_n(&l->ld_key, &expected, site, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            k = site;
            anon = true;
        } else {
            k = expected;
        }
    }
    uint32_t cls = __atomic_load_n(&k->cls, __ATOMIC_ACQUIRE);
    if (cls != 0) {
        return cls;
    }
    ld_graph_lock();
    cls = k->cls;
    if (cls == 0 && ld_nclasses < LD_MAX_CLASSES) {
        uint32_t i = ld_nclasses++;
        ld_classes[i] = (struct ld_class){
            .key = k,
            .flags = (uint16_t)(k->flags | (anon ? LD_F_ANON : 0u)),
        };
        cls = i + 1;
        __atomic_store_n(&k->cls, (uint16_t)cls, __ATOMIC_RELEASE);
    }
    ld_graph_unlock();
    if (cls == 0) {
        ld_report_internal(c, "class table full");
    }
    return cls;
}

static inline bool ld_valid(const struct ld_held *h)
{
    return __atomic_load_n(&h->lock->ld_owner, __ATOMIC_RELAXED) == h->token;
}

/* Drop stale entries (released on another CPU, or orphaned). */
static void ld_compact(struct ld_cpu *c)
{
    uint32_t w = 0;
    for (uint32_t r = 0; r < c->depth; r++) {
        if (ld_valid(&c->held[r])) {
            c->held[w++] = c->held[r];
        }
    }
    c->depth = w;
}

static inline bool ld_edge_test(uint32_t a, uint32_t b)
{
    return (__atomic_load_n(&ld_edges[a][b / 64u], __ATOMIC_RELAXED) >> (b % 64u)) & 1u;
}

static const struct ld_edge_rec *ld_find_edge(uint32_t a, uint32_t b)
{
    for (uint32_t i = 0; i < ld_nedges; i++) {
        if (ld_edge_recs[i].from == a && ld_edge_recs[i].to == b) {
            return &ld_edge_recs[i];
        }
    }
    return NULL;
}

/* Under the graph lock: is there a path from -> ... -> to? Fills
 * ld_bfs_parent so the path can be walked back from `to`. */
static bool ld_path(uint32_t from, uint32_t to)
{
    for (uint32_t i = 0; i < LD_WORDS; i++) {
        ld_bfs_seen[i] = 0;
    }
    uint32_t head = 0, tail = 0;
    ld_bfs_queue[tail++] = (uint16_t)from;
    ld_bfs_seen[from / 64u] |= 1ull << (from % 64u);
    while (head < tail) {
        uint32_t n = ld_bfs_queue[head++];
        for (uint32_t w = 0; w < LD_WORDS; w++) {
            uint64_t bits = ld_edges[n][w] & ~ld_bfs_seen[w];
            while (bits != 0) {
                uint32_t m = w * 64u + (uint32_t)__builtin_ctzll(bits);
                bits &= bits - 1;
                ld_bfs_seen[w] |= 1ull << (m % 64u);
                ld_bfs_parent[m] = (uint16_t)n;
                if (m == to) {
                    return true;
                }
                ld_bfs_queue[tail++] = (uint16_t)m;
            }
        }
    }
    return false;
}

/* Record held class a -> new class b; report an inversion if it closes a
 * cycle. h is the held entry, site the new acquisition's site. */
static void ld_add_edge(struct ld_cpu *c, const struct ld_held *h, uint32_t b,
                        struct lockdep_key *site)
{
    uint32_t a = h->cls;
    if (ld_edge_test(a, b)) {
        return;
    }
    char chain[192];
    chain[0] = '\0';
    struct ld_edge_rec first = { 0 };
    bool report = false;

    ld_graph_lock();
    if (ld_edge_test(a, b)) {
        ld_graph_unlock();
        return;
    }
    __atomic_fetch_or(&ld_edges[a][b / 64u], 1ull << (b % 64u), __ATOMIC_RELAXED);
    if (ld_nedges < LD_MAX_EDGES) {
        ld_edge_recs[ld_nedges++] = (struct ld_edge_rec){
            .from = (uint16_t)a, .to = (uint16_t)b, .cpu = ld_cpu_id(),
            .task = ld_task_id(), .from_site = h->site, .to_site = site,
        };
    }
    if (ld_path(b, a)) {
        uint32_t lo = a < b ? a : b, hi = a < b ? b : a;
        if (ld_first_report(LOCKDEP_ORDER, lo, hi, NULL)) {
            report = true;
            /* Walk the path back from a to b, then print it forwards. */
            uint16_t nodes[16];
            uint32_t n = 0;
            uint32_t x = a;
            while (x != b && n < 15) {
                nodes[n++] = (uint16_t)x;
                x = ld_bfs_parent[x];
            }
            nodes[n++] = (uint16_t)b;
            size_t off = 0;
            for (uint32_t i = n; i-- > 0 && off < sizeof(chain);) {
                off += (size_t)uart_snprintf(chain + off, sizeof(chain) - off,
                                             "%s'%s%s'", i + 1 == n ? "" : " -> ",
                                             ld_anon(nodes[i]), ld_name(nodes[i]));
            }
            const struct ld_edge_rec *e = ld_find_edge(b, n > 1 ? nodes[n - 2] : a);
            if (e != NULL) {
                first = *e;
            }
        }
    }
    ld_graph_unlock();

    if (report) {
        ld_report(c, LOCKDEP_ORDER, a, b,
                  "cpu %u task '%s' (id %u) took '%s%s' at %s while holding '%s%s' "
                  "(taken at %s); the reverse order %s was seen before, first edge at "
                  "%s -> %s (cpu %u, task id %u)",
                  ld_cpu_id(), ld_task_name(), ld_task_id(),
                  ld_anon(b), ld_name(b), ld_site(site),
                  ld_anon(a), ld_name(a), ld_site(h->site),
                  chain, ld_site(first.from_site), ld_site(first.to_site),
                  first.cpu, first.task);
    }
}

static void ld_mark_usage(struct ld_cpu *c, uint32_t cls, bool in_irq, bool irqs_on,
                          struct lockdep_key *site)
{
    uint32_t bit = in_irq ? LD_USED_IN_IRQ : (irqs_on ? LD_USED_IRQS_ON : 0u);
    struct ld_class *k = &ld_classes[cls];
    if (bit == 0 || (__atomic_load_n(&k->usage, __ATOMIC_RELAXED) & bit) != 0) {
        return;
    }
    bool report = false;
    ld_graph_lock();
    if ((k->usage & bit) == 0) {
        k->usage |= bit;
        if (bit == LD_USED_IN_IRQ) {
            k->irq_site = site;
            k->irq_cpu = ld_cpu_id();
        } else {
            k->on_site = site;
            k->on_cpu = ld_cpu_id();
            k->on_task = ld_task_id();
        }
        if (k->usage == (LD_USED_IN_IRQ | LD_USED_IRQS_ON)) {
            report = ld_first_report(LOCKDEP_IRQ_UNSAFE, cls, cls, NULL);
        }
    }
    ld_graph_unlock();
    if (report) {
        ld_report(c, LOCKDEP_IRQ_UNSAFE, cls, cls,
                  "class '%s%s' taken in IRQ context at %s (cpu %u) and with IRQs "
                  "enabled at %s (cpu %u, task id %u); reported on cpu %u task '%s'",
                  ld_anon(cls), ld_name(cls), ld_site(k->irq_site), k->irq_cpu,
                  ld_site(k->on_site), k->on_cpu, k->on_task,
                  ld_cpu_id(), ld_task_name());
    }
}

/* ------------------------------------------------------------------ */

void lockdep_init(void)
{
    __atomic_store_n(&ld_on, 1u, __ATOMIC_RELEASE);
    uart_printf("[LOCKDEP] lockdep-lite on: %u classes, %u-deep held stacks, "
                "%u CPUs\n", LD_MAX_CLASSES, LD_DEPTH, (unsigned)MAX_CPUS);
}

bool lockdep_active(void)
{
    return ld_on != 0;
}

void lockdep_set_key(spinlock_t *lock, struct lockdep_key *key)
{
    lock->ld_key = key;
}

/* Before the raw lock: class, IRQ usage, recursion and order checks. */
void lockdep_acquire(spinlock_t *l, struct lockdep_key *site, uint32_t sub)
{
    if (!ld_on) {
        return;
    }
    bool irqs_on = arch_irqs_enabled() != 0;
    irq_flags_t f = irq_save();
    struct ld_cpu *c = ld_this();
    if (c->in_ld) {
        irq_restore(f);
        return;
    }
    uint32_t cls = ld_class_of(c, l, site);
    if (cls == 0) {
        irq_restore(f);
        return;
    }
    cls--;
    ld_compact(c);
    ld_mark_usage(c, cls, c->irq_depth > 0, irqs_on, site);
    for (uint32_t i = 0; i < c->depth; i++) {
        const struct ld_held *h = &c->held[i];
        if (h->cls == cls) {
            if (h->sub == sub &&
                ld_first_report_locked(LOCKDEP_RECURSION, cls, cls, NULL)) {
                ld_report(c, LOCKDEP_RECURSION, cls, cls,
                          "cpu %u task '%s' (id %u) took '%s%s' at %s (subclass %u) "
                          "while already holding it, taken at %s%s",
                          ld_cpu_id(), ld_task_name(), ld_task_id(),
                          ld_anon(cls), ld_name(cls), ld_site(site), sub,
                          ld_site(h->site),
                          h->lock == l ? " (same lock: self-deadlock)" : "");
            }
            continue;
        }
        ld_add_edge(c, h, cls, site);
    }
    irq_restore(f);
}

/* After the raw lock (or a successful trylock): push the held entry. */
void lockdep_acquired(spinlock_t *l, struct lockdep_key *site, uint32_t sub)
{
    if (!ld_on) {
        l->ld_owner = 0;
        return;
    }
    irq_flags_t f = irq_save();
    struct ld_cpu *c = ld_this();
    l->ld_owner = 0;
    if (c->in_ld) {
        irq_restore(f);
        return;
    }
    uint32_t cls = ld_class_of(c, l, site);
    if (cls == 0) {
        irq_restore(f);
        return;
    }
    if (c->depth >= LD_DEPTH) {
        ld_compact(c);
    }
    if (c->depth >= LD_DEPTH) {
        ld_report_internal(c, "held-lock stack overflow");
        irq_restore(f);
        return;
    }
    c->seq = (c->seq + 1u) & 0xFFFFFFu;
    uint32_t token = (c->seq << 8) | ((uint32_t)(c - ld_cpus) + 1u);
    l->ld_site = site;
    c->held[c->depth++] = (struct ld_held){
        .lock = l, .site = site, .token = token,
        .cls = (uint16_t)(cls - 1), .sub = (uint16_t)sub,
    };
    __atomic_store_n(&l->ld_owner, token, __ATOMIC_RELAXED);
    irq_restore(f);
}

/* After a successful trylock: mark IRQ usage (no order edge: a trylock
 * cannot deadlock by waiting), then push the held entry. */
void lockdep_try_acquired(spinlock_t *l, struct lockdep_key *site)
{
    if (ld_on) {
        bool irqs_on = arch_irqs_enabled() != 0;
        irq_flags_t f = irq_save();
        struct ld_cpu *c = ld_this();
        if (!c->in_ld) {
            uint32_t cls = ld_class_of(c, l, site);
            if (cls != 0) {
                ld_mark_usage(c, cls - 1u, c->irq_depth > 0, irqs_on, site);
            }
        }
        irq_restore(f);
    }
    lockdep_acquired(l, site, 0);
}

/* Before the raw unlock. */
void lockdep_release(spinlock_t *l, struct lockdep_key *site)
{
    if (!ld_on) {
        return;
    }
    uint32_t tok = __atomic_load_n(&l->ld_owner, __ATOMIC_RELAXED);
    if (tok == 0) {
        return;             /* untracked or orphaned */
    }
    irq_flags_t f = irq_save();
    struct ld_cpu *c = ld_this();
    uint32_t cpu = (uint32_t)(c - ld_cpus);
    struct lockdep_key *held_site = l->ld_site;
    __atomic_store_n(&l->ld_owner, 0u, __ATOMIC_RELAXED);
    bool held_here = false;
    for (uint32_t i = c->depth; i-- > 0;) {
        if (c->held[i].lock == l && c->held[i].token == tok) {
            for (uint32_t j = i; j + 1 < c->depth; j++) {
                c->held[j] = c->held[j + 1];
            }
            c->depth--;
            held_here = true;
            break;
        }
    }
    /* The token names the CPU of the acquisition. A context that has the
     * entry on its stack is the holder even on another CPU: the entry
     * moved with it at switch-out/switch-in (preempted, then resumed
     * elsewhere). Only an unlock by a context that does not hold the
     * lock, on another CPU, is reported. */
    uint32_t owner = (tok & 0xFFu) - 1u;
    if (!held_here && owner != cpu && !c->in_ld && l->ld_key != NULL && l->ld_key->cls != 0) {
        uint32_t cls = l->ld_key->cls - 1u;
        if (ld_first_report_locked(LOCKDEP_CROSS_CPU, cls, cls, site)) {
            ld_report(c, LOCKDEP_CROSS_CPU, cls, cls,
                      "class '%s%s' locked on cpu %u at %s, unlocked on cpu %u at %s "
                      "by task '%s' (id %u)",
                      ld_anon(cls), ld_name(cls), owner, ld_site(held_site),
                      cpu, ld_site(site), ld_task_name(), ld_task_id());
        }
    }
    irq_restore(f);
}

void lockdep_irq_enter(void)
{
    struct ld_cpu *c = ld_this();
    c->irq_depth++;
#if defined(ENABLE_BOOT_TESTS)
    {
        extern void (*volatile ld_test_irq_fn)(void);
        extern volatile uint32_t ld_test_irq_cpu;
        if (ld_test_irq_fn != NULL && ld_test_irq_cpu == ld_cpu_id()) {
            void (*fn)(void) = __atomic_exchange_n(&ld_test_irq_fn, NULL,
                                                   __ATOMIC_ACQ_REL);
            if (fn != NULL) {
                fn();
            }
        }
    }
#endif
}

void lockdep_irq_exit(void)
{
    struct ld_cpu *c = ld_this();
    if (c->irq_depth > 0) {
        c->irq_depth--;
    }
}

void lockdep_might_sleep(const char *what, void *caller)
{
    if (!ld_on) {
        return;
    }
    irq_flags_t f = irq_save();
    struct ld_cpu *c = ld_this();
    if (c->in_ld || c->irq_depth > 0) {
        irq_restore(f);
        return;
    }
    ld_compact(c);
    for (uint32_t i = 0; i < c->depth; i++) {
        const struct ld_held *h = &c->held[i];
        if (ld_first_report_locked(LOCKDEP_SLEEP, h->cls, h->cls, caller)) {
            ld_report(c, LOCKDEP_SLEEP, h->cls, h->cls,
                      "%s() called from pc 0x%lx on cpu %u by task '%s' (id %u) "
                      "while holding '%s%s' (taken at %s)",
                      what, (unsigned long)(uintptr_t)caller, ld_cpu_id(),
                      ld_task_name(), ld_task_id(),
                      ld_anon(h->cls), ld_name(h->cls), ld_site(h->site));
        }
    }
    irq_restore(f);
}

void lockdep_switch_out(struct task *prev)
{
    if (!ld_on) {
        return;
    }
    irq_flags_t f = irq_save();
    struct ld_cpu *c = ld_this();
    struct ld_task *s = ld_slot(prev);
    ld_compact(c);
    if (s != NULL) {
        s->depth = 0;
        for (uint32_t i = 0; i < c->depth; i++) {
            s->held[s->depth++] = c->held[i];
        }
    }
    c->depth = 0;
    if (s != NULL) {
        s->irq_depth = c->irq_depth;
    }
    c->irq_depth = 0;
    irq_restore(f);
}

void lockdep_switch_in(struct task *next)
{
    if (!ld_on) {
        return;
    }
    irq_flags_t f = irq_save();
    struct ld_cpu *c = ld_this();
    struct ld_task *s = ld_slot(next);
    if (s != NULL) {
        bool dropped = false;
        for (uint32_t i = 0; i < s->depth; i++) {
            if (!ld_valid(&s->held[i])) {
                continue;
            }
            if (c->depth < LD_DEPTH) {
                c->held[c->depth++] = s->held[i];
            } else {
                dropped = true;
            }
        }
        if (dropped) {
            /* A dropped entry's later unlock would look like a
             * cross-CPU unlock; say that tracking is incomplete. */
            ld_report_internal(c, "held-lock stack full at switch-in, entries dropped");
        }
        c->irq_depth = s->irq_depth;
        s->depth = 0;
        s->irq_depth = 0;
    }
    irq_restore(f);
}

static void ld_report_held(struct ld_cpu *c, const struct ld_held *h,
                           const struct task *t, const char *how)
{
    uint32_t cls = h->cls;
    uint32_t owner = (h->token & 0xFFu) - 1u;
    __atomic_store_n(&h->lock->ld_owner, 0u, __ATOMIC_RELAXED);   /* orphan */
    if (ld_first_report_locked(LOCKDEP_HELD_AT_EXIT, cls, cls, h->site)) {
        ld_report(c, LOCKDEP_HELD_AT_EXIT, cls, cls,
                  "task '%s' (id %u) %s on cpu %u holding '%s%s' (taken at %s on cpu %u)",
                  t ? t->name : "(none)", t ? t->id : 0, how, ld_cpu_id(),
                  ld_anon(cls), ld_name(cls), ld_site(h->site), owner);
    }
}

void lockdep_task_exit(struct task *t)
{
    if (!ld_on) {
        return;
    }
    irq_flags_t f = irq_save();
    struct ld_cpu *c = ld_this();
    ld_compact(c);
    for (uint32_t i = 0; i < c->depth; i++) {
        struct ld_held h = c->held[i];
        ld_report_held(c, &h, t, "exited");
    }
    c->depth = 0;
    irq_restore(f);
}

void lockdep_task_free(struct task *t)
{
    struct ld_task *s = ld_slot(t);
    if (s == NULL) {
        return;
    }
    irq_flags_t f = irq_save();
    if (ld_on) {
        struct ld_cpu *c = ld_this();
        for (uint32_t i = 0; i < s->depth; i++) {
            if (ld_valid(&s->held[i])) {
                ld_report_held(c, &s->held[i], t, "destroyed");
            }
        }
    }
    s->depth = 0;
    s->irq_depth = 0;
    irq_restore(f);
}

uint32_t lockdep_report_count(void)
{
    return ld_count_total;
}

uint32_t lockdep_report_count_of(enum lockdep_check check)
{
    return check < LOCKDEP_NCHECKS ? ld_count[check] : 0;
}

uint32_t lockdep_unlisted_count(void)
{
    return ld_count_unlisted;
}

const char *lockdep_last_class(enum lockdep_check check, int which)
{
    if (check >= LOCKDEP_NCHECKS || which < 0 || which > 1) {
        return NULL;
    }
    uint32_t v = ld_last[check][which];
    return v ? ld_classes[v - 1].key->name : NULL;
}

/* ------------------------------------------------------------------ */
/* Test support                                                        */
/* ------------------------------------------------------------------ */

void (*volatile ld_test_irq_fn)(void);
volatile uint32_t ld_test_irq_cpu;

void lockdep_test_irq_once(void (*fn)(void))
{
    irq_flags_t f = irq_save();
    ld_test_irq_cpu = ld_cpu_id();
    __atomic_store_n(&ld_test_irq_fn, fn, __ATOMIC_RELEASE);
    irq_restore(f);
}

bool lockdep_test_holds(const spinlock_t *lock)
{
    irq_flags_t f = irq_save();
    struct ld_cpu *c = ld_this();
    bool found = false;
    for (uint32_t i = 0; i < c->depth; i++) {
        if (c->held[i].lock == lock && ld_valid(&c->held[i])) {
            found = true;
            break;
        }
    }
    irq_restore(f);
    return found;
}

bool lockdep_test_irq_pending(void)
{
    return __atomic_load_n(&ld_test_irq_fn, __ATOMIC_ACQUIRE) != NULL;
}

void lockdep_test_forget(struct lockdep_key *const *keys, uint32_t n)
{
    irq_flags_t f = irq_save();
    ld_graph_lock();
    for (uint32_t k = 0; k < n; k++) {
        uint32_t cls = keys[k]->cls;
        if (cls == 0) {
            continue;
        }
        cls--;
        for (uint32_t w = 0; w < LD_WORDS; w++) {
            ld_edges[cls][w] = 0;
        }
        for (uint32_t r = 0; r < LD_MAX_CLASSES; r++) {
            ld_edges[r][cls / 64u] &= ~(1ull << (cls % 64u));
        }
        ld_classes[cls].usage = 0;
        uint32_t w = 0;
        for (uint32_t i = 0; i < ld_nreported; i++) {
            if (ld_reported[i].a != cls && ld_reported[i].b != cls) {
                ld_reported[w++] = ld_reported[i];
            }
        }
        ld_nreported = w;
        w = 0;
        for (uint32_t i = 0; i < ld_nedges; i++) {
            if (ld_edge_recs[i].from != cls && ld_edge_recs[i].to != cls) {
                ld_edge_recs[w++] = ld_edge_recs[i];
            }
        }
        ld_nedges = w;
    }
    ld_graph_unlock();
    irq_restore(f);
}
