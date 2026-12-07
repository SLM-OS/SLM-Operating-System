/*
 * coherency_litmus.h - Freestanding cache-coherency litmus patterns (#1193)
 *
 * Implements P1-P6, S1 and S2 from docs/archive/coherency-gauntlet/litmus-spec.md
 * (revision 2: S2 = SB+none, P4 time budget with pairs / straddles
 * counters; revision 3: row-tagged values and the observed-progress rule)
 * with the same code shapes, barriers and forbidden-outcome definitions as
 * the Linux harness (scripts/coherency/, C1), so the two produce rows that
 * compare line for line.
 *
 * Row tags (revision 3): every value P1, P2, S1 and P4 store is
 * (tag << 40) | index, with a fresh nonzero tag per row, and the row's
 * variables start at a value with the reserved tag COH_TAG_RESERVED. A
 * reader that sees a foreign tag has not seen the row start; one that
 * never sees its own tag times out, so a stale line left by an earlier row
 * (or old DRAM behind a Non-cacheable alias) can never read as a finished,
 * clean row.
 *
 * Rules every pattern here follows:
 *   - Shared variables live in ordinary cacheable memory (Normal WB, Inner
 *     Shareable), one variable per 128-byte line (struct coh_line). The
 *     callers place them in .bss or PMM pages, never in ncmem.
 *   - No DC or IC cache maintenance anywhere. Only plain LDR/STR (volatile
 *     accesses), LDAR, STLR, DMB ISH / ISHST / ISHLD and LDXR/STXR
 *     (LDAXR/STLXR for the barrier counter). S2 replaces each DMB ISH of
 *     P3 with a compiler-only barrier.
 *   - Every wait loop has a no-progress timeout measured with CNTPCT_EL0
 *     against a tick budget the caller derives from CNTFRQ_EL0 (1 s in the
 *     spec). A loop that sees no change in its watched value for the whole
 *     budget counts one timeout and raises the shared abort flag so the
 *     other roles stop instead of waiting out their own budgets.
 *
 * The forbidden-outcome predicates are separate inline functions so the
 * test suite can feed them synthetic observations and prove a forbidden
 * outcome is counted (kernel/tests/test_coherency.c).
 *
 * The negative control (c) in kernel/src/coherency.c (data cache off on
 * the reader) is not a pattern and does use DC CVAC / DC CIVAC by design.
 *
 * ARM64 only: the whole header is empty on x86-64.
 */

#ifndef COHERENCY_LITMUS_H
#define COHERENCY_LITMUS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "config.h"     /* MAX_CPUS */

#if !defined(PLATFORM_X86_64)

/* One shared variable per line. 128 bytes covers the 64-byte lines of
 * Cortex-A76 / A78AE and any 128-byte prefetch pairing. */
#define COH_LINE_BYTES          128u

/* Wait loops read CNTPCT_EL0 and the abort flag once per this many spins. */
#define COH_CHECK_SPINS         64u

/* Writers poll the abort flag once per this many iterations. */
#define COH_WRITER_ABORT_MASK   0xFFFu

/* P4 readers publish their straddle count once per this many pairs and
 * check the writer's done flag once per COH_CORR_DONE_MASK + 1 pairs
 * (the same cadence as the C1 harness). */
#define COH_CORR_PUBLISH_MASK   0x3FFu
#define COH_CORR_DONE_MASK      0x3Fu

struct coh_line {
    alignas(COH_LINE_BYTES) volatile uint64_t v;
};

/* ------------------------------------------------------------------------
 * Row tags (spec revision 3)
 * ------------------------------------------------------------------------ */

#define COH_TAG_SHIFT           40u
#define COH_IDX_MASK            ((1ull << COH_TAG_SHIFT) - 1u)
#define COH_TAG_MAX             ((1ull << (64u - COH_TAG_SHIFT)) - 1u)
/* Tag of the start value; never handed to a row. */
#define COH_TAG_RESERVED        COH_TAG_MAX
/* Start value of every tagged variable: reserved tag, largest index, so a
 * reader that ignored tags would take it for a finished row. */
#define COH_TAGGED_INIT         ((COH_TAG_RESERVED << COH_TAG_SHIFT) | COH_IDX_MASK)

static inline uint64_t coh_tagged(uint64_t tag, uint64_t idx)
{
    return (tag << COH_TAG_SHIFT) | (idx & COH_IDX_MASK);
}

static inline uint64_t coh_tag_of(uint64_t v)
{
    return v >> COH_TAG_SHIFT;
}

static inline uint64_t coh_idx_of(uint64_t v)
{
    return v & COH_IDX_MASK;
}

/* Row tag for run nonce @nonce: 1 .. COH_TAG_RESERVED - 1, never 0 and
 * never the reserved tag. */
static inline uint64_t coh_row_tag(uint64_t nonce)
{
    return ((nonce - 1u) % (COH_TAG_RESERVED - 1u)) + 1u;
}
static_assert(sizeof(struct coh_line) == COH_LINE_BYTES,
              "coh_line must fill exactly one 128-byte line");

/*
 * Every variable any pattern touches. The SLM-OS driver keeps one copy in
 * .bss for the litmus run and one at the base of a PMM 2 MB block for the
 * negative controls (which alias that block with other attributes).
 */
struct coh_vars {
    struct coh_line data;       /* P1/P2/S1 payload */
    struct coh_line flag;       /* P1/P2/S1 flag */
    struct coh_line x;          /* P3 T0 store, P4 counter */
    struct coh_line y;          /* P3 T1 store */
    struct coh_line ctr;        /* P5 ping-pong counter */
    struct coh_line sum;        /* P6 atomic sum */
    struct coh_line res0[2];    /* P3 T0 per-round reads (double buffered) */
    struct coh_line res1[2];    /* P3 T1 per-round reads (double buffered) */
    struct coh_line bar_count;  /* sense-reversing barrier: arrivals */
    struct coh_line bar_sense;  /* sense-reversing barrier: sense */
    struct coh_line abort;      /* non-zero once any role timed out */
    struct coh_line p4_done;    /* P4: writer finished (STLR) */
    struct coh_line strad[MAX_CPUS];    /* P4: straddles per reader (role - 1) */
    struct coh_line mp_seen;    /* P1/P2/S1 hold (#1230): the reader's row tag once it
                                 * has observed the row in progress */
};

/* ------------------------------------------------------------------------
 * Access primitives
 * ------------------------------------------------------------------------ */

static inline uint64_t coh_ld(const volatile uint64_t *p)
{
    return *p;                                      /* plain LDR */
}

static inline void coh_st(volatile uint64_t *p, uint64_t v)
{
    *p = v;                                         /* plain STR */
}

static inline uint64_t coh_ldar(const volatile uint64_t *p)
{
    uint64_t v;
    __asm__ volatile("ldar %0, [%1]" : "=r"(v) : "r"(p) : "memory");
    return v;
}

static inline void coh_stlr(volatile uint64_t *p, uint64_t v)
{
    __asm__ volatile("stlr %1, [%0]" : : "r"(p), "r"(v) : "memory");
}

static inline void coh_dmb_ish(void)
{
    __asm__ volatile("dmb ish" ::: "memory");
}

static inline void coh_dmb_ishst(void)
{
    __asm__ volatile("dmb ishst" ::: "memory");
}

static inline void coh_dmb_ishld(void)
{
    __asm__ volatile("dmb ishld" ::: "memory");
}

/* Compiler-only barrier: keeps program order in the emitted code, orders
 * nothing in hardware (S2). */
static inline void coh_cbar(void)
{
    __asm__ volatile("" ::: "memory");
}

/* Fetch-and-add with acquire + release (LDAXR/STLXR), for the barrier. */
static inline uint64_t coh_fetch_add_acqrel(volatile uint64_t *p, uint64_t inc)
{
    uint64_t old;
    uint64_t tmp;
    uint32_t fail;
    __asm__ volatile(
        "1: ldaxr  %0, [%3]\n"
        "   add    %1, %0, %4\n"
        "   stlxr  %w2, %1, [%3]\n"
        "   cbnz   %w2, 1b\n"
        : "=&r"(old), "=&r"(tmp), "=&r"(fail)
        : "r"(p), "r"(inc)
        : "memory");
    return old;
}

/* Relaxed atomic increment (LDXR/STXR), for P6. */
static inline void coh_atomic_inc(volatile uint64_t *p)
{
    uint64_t tmp;
    uint32_t fail;
    __asm__ volatile(
        "1: ldxr   %0, [%2]\n"
        "   add    %0, %0, #1\n"
        "   stxr   %w1, %0, [%2]\n"
        "   cbnz   %w1, 1b\n"
        : "=&r"(tmp), "=&r"(fail)
        : "r"(p)
        : "memory");
}

static inline uint64_t coh_cntpct(void)
{
    uint64_t v;
    __asm__ volatile("isb\n mrs %0, cntpct_el0" : "=r"(v) : : "memory");
    return v;
}

static inline uint64_t coh_cntfrq(void)
{
    uint64_t v;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}

/* ------------------------------------------------------------------------
 * Forbidden-outcome predicates (spec table, last column)
 * ------------------------------------------------------------------------ */

/* P1, P2 (and S1, where the outcome is allowed): flag seen ahead of data. */
static inline bool coh_mp_is_forbidden(uint64_t f, uint64_t d)
{
    return d < f;
}

/* P3 (and S2, where the outcome is allowed): in round r both threads read
 * the other's variable from before r. */
static inline bool coh_sb_is_forbidden(uint64_t r, uint64_t r0, uint64_t r1)
{
    return r0 < r && r1 < r;
}

/* P4: the second of two back-to-back reads returned an older value. */
static inline bool coh_corr_is_forbidden(uint64_t first, uint64_t second)
{
    return second < first;
}

/* P5 / P6 end state: a lost or duplicated step. */
static inline bool coh_final_is_forbidden(uint64_t final, uint64_t expected)
{
    return final != expected;
}

/* ------------------------------------------------------------------------
 * Per-role environment, result and no-progress tracking
 * ------------------------------------------------------------------------ */

struct coh_env {
    volatile uint64_t *abort;       /* shared abort flag (struct coh_vars.abort) */
    uint64_t timeout_ticks;         /* no-progress budget in CNTPCT ticks */
};

struct coh_result {
    uint64_t forbidden;             /* forbidden outcomes observed by this role */
    uint64_t timeouts;              /* wait loops that made no progress */
    uint64_t observed;              /* MP reader: iterations with own flag, index < n */
    uint64_t pairs;                 /* P4 reader: read pairs taken */
    uint64_t straddles;             /* P4 reader: pairs whose two reads differed */
    uint64_t writes;                /* P4 writer: writes made */
    uint64_t held;                  /* MP writer: 1 if it waited in the hold (#1230) */
    uint64_t held_ticks;            /* MP writer: CNTPCT ticks it spent there */
};

enum coh_wait_status {
    COH_WAIT_OK = 0,
    COH_WAIT_TIMEOUT = 1,           /* this role saw no progress; counted */
    COH_WAIT_ABORTED = 2,           /* another role timed out; not counted */
};

struct coh_wait {
    uint64_t last;                  /* last value of the watched variable */
    uint64_t since;                 /* CNTPCT when it last changed */
    uint32_t spins;
    bool changed;
};

static inline void coh_wait_init(struct coh_wait *w, uint64_t watched)
{
    w->last = watched;
    w->since = coh_cntpct();
    w->spins = 0;
    w->changed = false;
}

static inline void coh_raise_abort(const struct coh_env *env)
{
    coh_stlr(env->abort, 1);
}

/*
 * Called once per spin of a wait loop with the current watched value.
 * Every COH_CHECK_SPINS spins it reads the counter and the abort flag.
 * On a timeout it counts the timeout in @res and raises the abort flag.
 */
static inline enum coh_wait_status coh_wait_tick(struct coh_wait *w, uint64_t watched,
                                                 const struct coh_env *env,
                                                 struct coh_result *res)
{
    if (watched != w->last) {
        w->last = watched;
        w->changed = true;
    }
    if (++w->spins < COH_CHECK_SPINS) {
        return COH_WAIT_OK;
    }
    w->spins = 0;
    if (coh_ld(env->abort) != 0) {
        return COH_WAIT_ABORTED;
    }
    uint64_t now = coh_cntpct();
    if (w->changed) {
        w->changed = false;
        w->since = now;
        return COH_WAIT_OK;
    }
    if (now - w->since > env->timeout_ticks) {
        res->timeouts++;
        coh_raise_abort(env);
        return COH_WAIT_TIMEOUT;
    }
    return COH_WAIT_OK;
}

/* ------------------------------------------------------------------------
 * Sense-reversing spin barrier (P3 rounds, start of every run)
 * ------------------------------------------------------------------------ */

/*
 * @local_sense is the caller's private sense word, 0 before the first
 * wait. Arrivals on the counter count as progress, so a slow participant
 * only times the others out once nobody has arrived for the whole budget.
 */
static inline enum coh_wait_status coh_barrier_wait(volatile uint64_t *count,
                                                    volatile uint64_t *sense,
                                                    uint64_t nparts,
                                                    uint64_t *local_sense,
                                                    const struct coh_env *env,
                                                    struct coh_result *res)
{
    *local_sense ^= 1u;
    uint64_t old = coh_fetch_add_acqrel(count, 1);
    if (old == nparts - 1) {
        coh_st(count, 0);
        coh_stlr(sense, *local_sense);
        return COH_WAIT_OK;
    }
    struct coh_wait w;
    coh_wait_init(&w, coh_ld(count));
    while (coh_ldar(sense) != *local_sense) {
        enum coh_wait_status st = coh_wait_tick(&w, coh_ld(count), env, res);
        if (st != COH_WAIT_OK) {
            return st;
        }
    }
    return COH_WAIT_OK;
}

/* ------------------------------------------------------------------------
 * P1 / P2 / S1: message passing
 * ------------------------------------------------------------------------ */

enum coh_mp_kind {
    COH_MP_REL_ACQ = 0,     /* P1: STLR flag / LDAR flag */
    COH_MP_DMB = 1,         /* P2: DMB ISHST / DMB ISHLD */
    COH_MP_NONE = 2,        /* S1: no barriers (relaxed outcome allowed) */
};

/*
 * MP hold (#1230). The writer stores index n - 1, then, before the final
 * store of index n, waits until the reader has published the row tag in
 * @seen, which the reader does at its first observation of the row in
 * progress (own tag, index below n). A reader that was racing the writer
 * has published long before, so the writer does not wait at all. A reader
 * whose vCPU executed nothing during the stores gets to observe index
 * n - 1 instead of only the final value. Measured on QEMU TCG (#1230):
 * in most runs some reader vCPU executes no load for longer than a whole
 * row (1 to 4 ms at scale 10). Why is not settled; a hypothesis is that
 * the vCPU thread waits for QEMU's global lock, which every CNTPCT read
 * takes (reading CNTPCT less often in the wait loops roughly halved the
 * failure rate; a larger CPU quota or weight for QEMU did not lower it).
 *
 * A row whose writer had to wait is "held": the reader's observations may
 * all be of the writer parked at index n - 1, so the row no longer shows
 * an observation racing a store. The writer records it in @res (held,
 * held_ticks), every row prints it, and only the QEMU build accepts a
 * held row; hardware builds judge it weak (COH_MP_ACCEPT_HELD).
 *
 * The wait is bounded by half the no-progress budget and gives up without
 * counting anything (half, so that a reader still spinning on an
 * unchanged flag sees index n before its own no-progress timeout): the
 * writer then stores index n as before, and a reader that never
 * observed the row in progress still reports
 * observed=0, so its row is weak and fails exactly as without the hold.
 * The forbidden-outcome checks do not change: every store the writer
 * makes and every observation the reader judges is the same as before;
 * the hold only adds time between the last two stores.
 *
 * Returns false if another role raised the abort flag. Sets res->held to
 * 1 when the first look at @seen did not find @tag (the writer waited,
 * however briefly) and res->held_ticks to the time spent (@res may be
 * NULL).
 */
static inline bool coh_mp_hold(const volatile uint64_t *seen, uint64_t tag,
                               const struct coh_env *env, struct coh_result *res)
{
    if (coh_ld(seen) == tag) {
        return true;                /* the reader published while the writer stored */
    }
    uint64_t start = coh_cntpct();
    uint32_t spins = 0;
    bool ok = true;
    while (coh_ld(seen) != tag) {
        if (++spins < COH_CHECK_SPINS) {
            continue;
        }
        spins = 0;
        if (coh_ld(env->abort) != 0) {
            ok = false;
            break;
        }
        if (coh_cntpct() - start > env->timeout_ticks / 2u) {
            break;                  /* give up; the row judges observed as before */
        }
    }
    if (res != NULL) {
        res->held = 1;
        res->held_ticks = coh_cntpct() - start;
    }
    return ok;
}

/* One writer step: data = flag = coh_tagged(@tag, @i) in the shape of @kind. */
static inline void coh_mp_write_once(enum coh_mp_kind kind, volatile uint64_t *data,
                                     volatile uint64_t *flag, uint64_t tag, uint64_t i)
{
    uint64_t v = coh_tagged(tag, i);
    switch (kind) {
    case COH_MP_REL_ACQ:
        coh_st(data, v);
        coh_stlr(flag, v);
        break;
    case COH_MP_DMB:
        coh_st(data, v);
        coh_dmb_ishst();
        coh_st(flag, v);
        break;
    default:
        coh_st(data, v);
        coh_st(flag, v);
        break;
    }
}

/*
 * Writer for i = 1..n stores data = flag = coh_tagged(@tag, i). With
 * @seen non-NULL and n >= 2 the loop stops at index n - 1 and the store
 * of index n follows the hold (coh_mp_hold), which records in @res (may be
 * NULL) whether the writer waited; NULL @seen keeps all n stores back to
 * back. The loops are the revision 3 loops; only their bound moved.
 */
static inline void coh_mp_writer(enum coh_mp_kind kind, volatile uint64_t *data,
                                 volatile uint64_t *flag, uint64_t tag, uint64_t n,
                                 const volatile uint64_t *seen, const struct coh_env *env,
                                 struct coh_result *res)
{
    uint64_t last = (seen != NULL && n >= 2) ? n - 1 : n;
    switch (kind) {
    case COH_MP_REL_ACQ:
        for (uint64_t i = 1; i <= last; i++) {
            uint64_t v = coh_tagged(tag, i);
            coh_st(data, v);
            coh_stlr(flag, v);
            if ((i & COH_WRITER_ABORT_MASK) == 0 && coh_ld(env->abort) != 0) {
                return;
            }
        }
        break;
    case COH_MP_DMB:
        for (uint64_t i = 1; i <= last; i++) {
            uint64_t v = coh_tagged(tag, i);
            coh_st(data, v);
            coh_dmb_ishst();
            coh_st(flag, v);
            if ((i & COH_WRITER_ABORT_MASK) == 0 && coh_ld(env->abort) != 0) {
                return;
            }
        }
        break;
    case COH_MP_NONE:
        for (uint64_t i = 1; i <= last; i++) {
            uint64_t v = coh_tagged(tag, i);
            coh_st(data, v);
            coh_st(flag, v);
            if ((i & COH_WRITER_ABORT_MASK) == 0 && coh_ld(env->abort) != 0) {
                return;
            }
        }
        break;
    }
    if (last == n || !coh_mp_hold(seen, tag, env, res)) {
        return;
    }
    coh_mp_write_once(kind, data, flag, tag, n);
}

/* One reader observation in the shape of @kind: f = flag, then d = data. */
static inline void coh_mp_read_once(enum coh_mp_kind kind, const volatile uint64_t *data,
                                    const volatile uint64_t *flag,
                                    uint64_t *f_out, uint64_t *d_out)
{
    uint64_t f;
    uint64_t d;
    switch (kind) {
    case COH_MP_REL_ACQ:
        f = coh_ldar(flag);
        d = coh_ld(data);
        break;
    case COH_MP_DMB:
        f = coh_ld(flag);
        coh_dmb_ishld();
        d = coh_ld(data);
        break;
    default:
        f = coh_ld(flag);
        d = coh_ld(data);
        break;
    }
    *f_out = f;
    *d_out = d;
}

/* MP reader state across observations (revision 3). */
struct coh_mp_state {
    bool seen;                      /* the flag has held this row's tag */
    bool done;                      /* own flag reached index n: stop */
    uint64_t observed;              /* observations with own flag, index < n */
};

/*
 * Judges one (f, d) observation of row @tag with @n writes; returns 1 if
 * it is forbidden. A flag with a foreign tag before the row's tag was seen
 * means "not started" (not counted); after it, a foreign flag is a
 * coherence violation. With an own flag: index above n is forbidden, and
 * d < f is forbidden where a data value with a foreign tag counts as index
 * 0 (it predates the row), as does a data index above n.
 */
static inline uint32_t coh_mp_check(uint64_t tag, uint64_t n, uint64_t f, uint64_t d,
                                    struct coh_mp_state *st)
{
    if (coh_tag_of(f) != tag) {
        return st->seen ? 1u : 0u;
    }
    st->seen = true;
    uint64_t fi = coh_idx_of(f);
    uint64_t di = (coh_tag_of(d) == tag) ? coh_idx_of(d) : 0;
    uint32_t bad = (fi > n || di > n || coh_mp_is_forbidden(fi, di)) ? 1u : 0u;
    if (fi < n) {
        st->observed++;
    } else {
        st->done = true;
    }
    return bad;
}

/* Reads until the flag holds this row's index n; counts forbidden
 * observations and, in res->observed, observations of the row in
 * progress. A flag that never shows the row's tag is a timeout. With
 * @seen non-NULL, the first observation of the row in progress stores
 * @tag there, releasing the writer's hold (coh_mp_hold). */
static inline void coh_mp_reader(enum coh_mp_kind kind, const volatile uint64_t *data,
                                 const volatile uint64_t *flag, uint64_t tag, uint64_t n,
                                 volatile uint64_t *seen, const struct coh_env *env,
                                 struct coh_result *res)
{
    uint64_t f;
    uint64_t d;
    struct coh_mp_state st = { .seen = false, .done = false, .observed = 0 };
    coh_mp_read_once(kind, data, flag, &f, &d);
    struct coh_wait w;
    coh_wait_init(&w, f);
    for (;;) {
        res->forbidden += coh_mp_check(tag, n, f, d, &st);
        if (seen != NULL && st.observed == 1) {
            coh_st(seen, tag);
            seen = NULL;            /* once per row */
        }
        if (st.done) {
            break;
        }
        if (coh_wait_tick(&w, f, env, res) != COH_WAIT_OK) {
            break;
        }
        coh_mp_read_once(kind, data, flag, &f, &d);
    }
    res->observed = st.observed;
}

/* ------------------------------------------------------------------------
 * P3 / S2: store buffering, rounds separated by the barrier
 * ------------------------------------------------------------------------ */

/*
 * @dmb true is P3 (DMB ISH between the store and the load); false is S2,
 * where a compiler barrier takes its place and the relaxed outcome is
 * allowed.
 * @me is 0 for T0 (stores x, reads y) and 1 for T1 (stores y, reads x).
 * Each round's read goes to res<me>[r & 1]. T0 judges round r - 1 right
 * after the barrier that opens round r (and round n after a final
 * barrier); T1 cannot overwrite that slot until round r + 1, which needs
 * T0 at the next barrier first.
 */
static inline void coh_sb_thread(uint32_t me, bool dmb, struct coh_vars *v, uint64_t n,
                                 uint64_t *local_sense, const struct coh_env *env,
                                 struct coh_result *res)
{
    volatile uint64_t *mine = (me == 0) ? &v->x.v : &v->y.v;
    const volatile uint64_t *other = (me == 0) ? &v->y.v : &v->x.v;
    struct coh_line *my_res = (me == 0) ? v->res0 : v->res1;

    for (uint64_t r = 1; r <= n; r++) {
        if (coh_barrier_wait(&v->bar_count.v, &v->bar_sense.v, 2, local_sense,
                             env, res) != COH_WAIT_OK) {
            return;
        }
        if (me == 0 && r > 1) {
            uint64_t pr = r - 1;
            if (coh_sb_is_forbidden(pr, coh_ld(&v->res0[pr & 1].v),
                                    coh_ld(&v->res1[pr & 1].v))) {
                res->forbidden++;
            }
        }
        coh_st(mine, r);
        if (dmb) {
            coh_dmb_ish();
        } else {
            coh_cbar();
        }
        uint64_t got = coh_ld(other);
        coh_st(&my_res[r & 1].v, got);
    }
    if (coh_barrier_wait(&v->bar_count.v, &v->bar_sense.v, 2, local_sense,
                         env, res) != COH_WAIT_OK) {
        return;
    }
    if (me == 0 && n > 0) {
        if (coh_sb_is_forbidden(n, coh_ld(&v->res0[n & 1].v),
                                coh_ld(&v->res1[n & 1].v))) {
            res->forbidden++;
        }
    }
}

/* ------------------------------------------------------------------------
 * P4: read-read coherence (CoRR) with plain accesses, time budgeted
 * ------------------------------------------------------------------------ */

/*
 * Writer: plain stores of coh_tagged(@tag, idx) with idx = @first + 1,
 * @first + 2, ... (or @first - 1, @first - 2, ... with @down, which only
 * the self-test's fake writer uses). It makes at least @n writes, then
 * keeps going until every one of the @nreaders readers has published at
 * least @target straddles in @strad[0..nreaders) (a published count is
 * coh_tagged(@tag, count); any other tag counts as zero) or @budget_ticks
 * have passed since it started, and finally sets @done to
 * coh_tagged(@tag, 1) with STLR. The stop test runs once per
 * COH_WRITER_ABORT_MASK + 1 writes, so the count is rounded up to that.
 * Returns the number of writes made.
 */
static inline uint64_t coh_corr_writer_ex(volatile uint64_t *x, volatile uint64_t *done,
                                          const struct coh_line *strad, uint32_t nreaders,
                                          uint64_t tag, uint64_t n, uint64_t target,
                                          uint64_t budget_ticks, uint64_t first, bool down,
                                          const struct coh_env *env)
{
    uint64_t t_start = coh_cntpct();
    uint64_t i = 0;
    uint64_t idx = first;
    for (;;) {
        if ((i & COH_WRITER_ABORT_MASK) == 0) {
            if (coh_ld(env->abort) != 0) {
                break;
            }
            if (i >= n) {
                bool all = true;
                for (uint32_t k = 0; k < nreaders; k++) {
                    uint64_t sv = coh_ld(&strad[k].v);
                    if (coh_tag_of(sv) != tag || coh_idx_of(sv) < target) {
                        all = false;
                        break;
                    }
                }
                if (all || coh_cntpct() - t_start >= budget_ticks) {
                    break;
                }
            }
        }
        i++;
        idx = down ? idx - 1u : idx + 1u;
        coh_st(x, coh_tagged(tag, idx));
    }
    coh_stlr(done, coh_tagged(tag, 1));
    return i;
}

static inline uint64_t coh_corr_writer(volatile uint64_t *x, volatile uint64_t *done,
                                       const struct coh_line *strad, uint32_t nreaders,
                                       uint64_t tag, uint64_t n, uint64_t target,
                                       uint64_t budget_ticks, const struct coh_env *env)
{
    return coh_corr_writer_ex(x, done, strad, nreaders, tag, n, target, budget_ticks, 0,
                              false, env);
}

/* P4 reader state across read pairs (revision 3). */
struct coh_corr_state {
    bool seen;                      /* x has held this row's tag */
    uint64_t straddles;
};

/*
 * Judges one read pair (a, b) of row @tag; returns 1 if it is forbidden.
 * Both reads own: a straddle when they differ, forbidden when b < a.
 * A foreign first read and an own second read is the row's first write
 * landing in between (a straddle). A foreign value after an own one,
 * within the pair or after the row's tag was seen, is forbidden. Two
 * foreign reads before the row's tag was seen mean "not started".
 */
static inline uint32_t coh_corr_check(uint64_t tag, uint64_t a, uint64_t b,
                                      struct coh_corr_state *st)
{
    bool ao = coh_tag_of(a) == tag;
    bool bo = coh_tag_of(b) == tag;
    uint32_t bad = 0;
    if ((st->seen && !ao) || (ao && !bo)) {
        bad = 1;
    } else if (ao && bo) {
        if (a != b) {
            st->straddles++;
            if (coh_corr_is_forbidden(coh_idx_of(a), coh_idx_of(b))) {
                bad = 1;
            }
        }
    } else if (bo) {
        st->straddles++;
    }
    if (ao || bo) {
        st->seen = true;
    }
    return bad;
}

/*
 * Reader: two plain loads of @x in a row, judged by coh_corr_check. The
 * straddle count goes to @my_strad (as coh_tagged(@tag, count)) every
 * COH_CORR_PUBLISH_MASK + 1 pairs, so the writer can stop early, and once
 * more at the end. The reader stops when @done holds coh_tagged(@tag, 1)
 * (a done flag left by another row does not stop it), on abort, or after
 * 1 s with no change in @x.
 */
static inline void coh_corr_reader(const volatile uint64_t *x, const volatile uint64_t *done,
                                   volatile uint64_t *my_strad, uint64_t tag,
                                   const struct coh_env *env, struct coh_result *res)
{
    uint64_t pairs = 0;
    uint64_t done_val = coh_tagged(tag, 1);
    struct coh_corr_state st = { .seen = false, .straddles = 0 };
    struct coh_wait w;
    coh_wait_init(&w, coh_ld(x));
    for (;;) {
        uint64_t a = coh_ld(x);
        uint64_t b = coh_ld(x);
        pairs++;
        res->forbidden += coh_corr_check(tag, a, b, &st);
        if ((pairs & COH_CORR_PUBLISH_MASK) == 0) {
            coh_st(my_strad, coh_tagged(tag, st.straddles));
        }
        if ((pairs & COH_CORR_DONE_MASK) == 0 && coh_ldar(done) == done_val) {
            break;
        }
        if (coh_wait_tick(&w, b, env, res) != COH_WAIT_OK) {
            break;
        }
    }
    coh_st(my_strad, coh_tagged(tag, st.straddles));
    res->pairs = pairs;
    res->straddles = st.straddles;
}

/* ------------------------------------------------------------------------
 * P5: ping-pong on one counter, plain loads, STLR stores
 * ------------------------------------------------------------------------ */

/*
 * @parity 0 is CPU A (acts on even values), 1 is CPU B (odd values).
 * Over n round trips A writes 1, 3, ..., 2n-1 and B writes 2, 4, ..., 2n,
 * so the final value is 2n. A value of this role's parity other than the
 * expected one is a lost (ahead) or duplicated (behind) step and counts as
 * forbidden; the role resyncs on an ahead value and ignores a behind one.
 */
static inline void coh_pingpong(uint32_t parity, volatile uint64_t *ctr, uint64_t n,
                                const struct coh_env *env, struct coh_result *res)
{
    if (n == 0) {
        return;
    }
    uint64_t last_mine = 2 * n - 2 + parity;    /* last value this role acts on */
    uint64_t expect = parity;
    uint64_t last_stale = UINT64_MAX;
    uint64_t v = coh_ld(ctr);
    struct coh_wait w;
    coh_wait_init(&w, v);
    while (expect <= last_mine) {
        if ((v & 1u) == parity) {
            if (v == expect) {
                coh_stlr(ctr, v + 1);
                expect = v + 2;
                v = coh_ld(ctr);
                continue;
            }
            if (v > expect) {
                res->forbidden++;               /* a step was lost */
                if (v > last_mine) {
                    return;
                }
                coh_stlr(ctr, v + 1);
                expect = v + 2;
                v = coh_ld(ctr);
                continue;
            }
            /* v < expect: an older value after this role's own newer
             * store is a coherence violation; count it once per stale
             * value and keep waiting. */
            if (v != last_stale) {
                res->forbidden++;
                last_stale = v;
            }
        }
        if (coh_wait_tick(&w, v, env, res) != COH_WAIT_OK) {
            return;
        }
        v = coh_ld(ctr);
    }
}

/* ------------------------------------------------------------------------
 * P6: atomic sum with exclusives
 * ------------------------------------------------------------------------ */

static inline void coh_atomic_sum(volatile uint64_t *sum, uint64_t n,
                                  const struct coh_env *env)
{
    for (uint64_t i = 1; i <= n; i++) {
        coh_atomic_inc(sum);
        if ((i & COH_WRITER_ABORT_MASK) == 0 && coh_ld(env->abort) != 0) {
            return;
        }
    }
}

#endif /* !PLATFORM_X86_64 */

#endif /* COHERENCY_LITMUS_H */
