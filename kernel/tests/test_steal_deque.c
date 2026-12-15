/*
 * test_steal_deque.c - Unit tests for the work-stealing deque (#59 Phase A)
 *
 * The deque is the Phase-A data structure for per-CPU work stealing. It
 * is not yet wired into the scheduler, so these tests exercise it in
 * isolation using small sentinel pointers cast to struct task *.
 *
 * Invariants exercised:
 *   - Empty after init; push/pop LIFO on owner side; push/steal FIFO for thieves.
 *   - Capacity is honored (push returns -1 when full).
 *   - Size advances/retreats correctly across interleaved push/pop/steal.
 *   - Modular arithmetic (monotonic indices, index mask) works after wrap.
 */

#include "unity.h"
#include "../include/steal_deque.h"
#include "../include/task.h"
#include "../include/config.h"

#include <stdint.h>

static steal_deque_t d;

/*
 * The deque now reads `task->generation` at push time (#139 ABA
 * fix), so the old trick of casting integers to struct task * would
 * dereference invalid memory. Instead we maintain a small
 * association map: each distinct sentinel value the test passes gets
 * a fresh struct task slot. Slot storage is stamped with
 * generation=0 on reset; dedicated ABA tests at the bottom mutate it
 * directly to exercise the generation-mismatch path.
 */
#define FAKE_TASK_COUNT (STEAL_DEQUE_CAPACITY + 16)
static struct task fake_tasks[FAKE_TASK_COUNT];
static uintptr_t fake_sentinels[FAKE_TASK_COUNT];
static int fake_task_used;

static struct task *as_task(uintptr_t v)
{
    /* Return the existing slot if we've seen this sentinel before —
     * tests rely on `as_task(0x10) == as_task(0x10)` for pointer
     * identity. Otherwise allocate a fresh slot. */
    for (int i = 0; i < fake_task_used; i++) {
        if (fake_sentinels[i] == v) {
            return &fake_tasks[i];
        }
    }
    /* FAKE_TASK_COUNT is STEAL_DEQUE_CAPACITY plus 16, enough for the
     * distinct sentinels any single test uses between reset_deque()
     * calls. If a new test wants more, bump the
     * constant — the existing TEST_ASSERT machinery can't be called
     * from a non-void return path without the return-type warning. */
    if (fake_task_used >= FAKE_TASK_COUNT) {
        /* Alias into slot 0 as a last-resort fallback. Any test that
         * hits this will see pointer-identity collisions and fail
         * naturally via the existing TEST_ASSERT_EQUAL_PTR checks. */
        return &fake_tasks[0];
    }
    fake_sentinels[fake_task_used] = v;
    fake_tasks[fake_task_used].generation = 0;
    return &fake_tasks[fake_task_used++];
}

static void reset_deque(void)
{
    /* Releasing the sentinel→slot map here means each test starts
     * with a clean association — `as_task(0x10)` in one test does
     * not share a struct task with `as_task(0x10)` in another. */
    fake_task_used = 0;
    steal_deque_init(&d);
}

/* ---------- Init ---------- */

static void test_init_empty(void)
{
    reset_deque();
    TEST_ASSERT_TRUE(steal_deque_is_empty(&d));
    TEST_ASSERT_EQUAL_UINT32(0, steal_deque_size(&d));
}

static void test_pop_empty_returns_null(void)
{
    reset_deque();
    TEST_ASSERT_NULL(steal_deque_pop(&d, (void *)0));
}

static void test_steal_empty_returns_null(void)
{
    reset_deque();
    TEST_ASSERT_NULL(steal_deque_steal(&d, (void *)0));
}

/* ---------- Owner-side push/pop (LIFO) ---------- */

static void test_push_then_pop_single(void)
{
    reset_deque();
    TEST_ASSERT_EQUAL_INT(0, steal_deque_push(&d, as_task(0xAA)));
    TEST_ASSERT_EQUAL_UINT32(1, steal_deque_size(&d));

    struct task *t = steal_deque_pop(&d, (void *)0);
    TEST_ASSERT_EQUAL_PTR(as_task(0xAA), t);
    TEST_ASSERT_TRUE(steal_deque_is_empty(&d));
}

static void test_push_pop_order_is_lifo(void)
{
    reset_deque();
    steal_deque_push(&d, as_task(0x10));
    steal_deque_push(&d, as_task(0x20));
    steal_deque_push(&d, as_task(0x30));

    TEST_ASSERT_EQUAL_PTR(as_task(0x30), steal_deque_pop(&d, (void *)0));
    TEST_ASSERT_EQUAL_PTR(as_task(0x20), steal_deque_pop(&d, (void *)0));
    TEST_ASSERT_EQUAL_PTR(as_task(0x10), steal_deque_pop(&d, (void *)0));
    TEST_ASSERT_NULL(steal_deque_pop(&d, (void *)0));
}

/* ---------- Thief-side steal (FIFO) ---------- */

static void test_push_then_steal_single(void)
{
    reset_deque();
    steal_deque_push(&d, as_task(0xBB));
    struct task *t = steal_deque_steal(&d, (void *)0);
    TEST_ASSERT_EQUAL_PTR(as_task(0xBB), t);
    TEST_ASSERT_TRUE(steal_deque_is_empty(&d));
}

static void test_steal_order_is_fifo(void)
{
    reset_deque();
    steal_deque_push(&d, as_task(0x10));
    steal_deque_push(&d, as_task(0x20));
    steal_deque_push(&d, as_task(0x30));

    TEST_ASSERT_EQUAL_PTR(as_task(0x10), steal_deque_steal(&d, (void *)0));
    TEST_ASSERT_EQUAL_PTR(as_task(0x20), steal_deque_steal(&d, (void *)0));
    TEST_ASSERT_EQUAL_PTR(as_task(0x30), steal_deque_steal(&d, (void *)0));
    TEST_ASSERT_NULL(steal_deque_steal(&d, (void *)0));
}

/* ---------- Interleaved owner + thief ---------- */

static void test_pop_and_steal_share_queue(void)
{
    reset_deque();
    steal_deque_push(&d, as_task(0x10));
    steal_deque_push(&d, as_task(0x20));
    steal_deque_push(&d, as_task(0x30));
    steal_deque_push(&d, as_task(0x40));

    /* Thief takes oldest */
    TEST_ASSERT_EQUAL_PTR(as_task(0x10), steal_deque_steal(&d, (void *)0));
    /* Owner takes newest */
    TEST_ASSERT_EQUAL_PTR(as_task(0x40), steal_deque_pop(&d, (void *)0));
    /* Thief takes next oldest */
    TEST_ASSERT_EQUAL_PTR(as_task(0x20), steal_deque_steal(&d, (void *)0));
    /* Owner takes remaining */
    TEST_ASSERT_EQUAL_PTR(as_task(0x30), steal_deque_pop(&d, (void *)0));

    TEST_ASSERT_TRUE(steal_deque_is_empty(&d));
}

static void test_empty_after_drain_by_mixed_ops(void)
{
    reset_deque();
    for (int i = 1; i <= 8; i++) {
        steal_deque_push(&d, as_task((uintptr_t)i));
    }

    TEST_ASSERT_EQUAL_UINT32(8, steal_deque_size(&d));

    /* Alternate pop and steal until empty */
    int pops = 0, steals = 0;
    while (!steal_deque_is_empty(&d)) {
        if ((pops + steals) & 1) {
            TEST_ASSERT_NOT_NULL(steal_deque_steal(&d, (void *)0));
            steals++;
        } else {
            TEST_ASSERT_NOT_NULL(steal_deque_pop(&d, (void *)0));
            pops++;
        }
    }
    TEST_ASSERT_EQUAL_INT(4, pops);
    TEST_ASSERT_EQUAL_INT(4, steals);
}

/* ---------- Capacity ---------- */

static void test_push_full_returns_error(void)
{
    reset_deque();
    for (uint32_t i = 0; i < STEAL_DEQUE_CAPACITY; i++) {
        TEST_ASSERT_EQUAL_INT(0, steal_deque_push(&d, as_task(0x100 + i)));
    }

    TEST_ASSERT_EQUAL_UINT32(STEAL_DEQUE_CAPACITY, steal_deque_size(&d));
    TEST_ASSERT_EQUAL_INT(-1, steal_deque_push(&d, as_task(0xDEAD)));
}

static void test_full_then_pop_reopens_space(void)
{
    reset_deque();
    for (uint32_t i = 0; i < STEAL_DEQUE_CAPACITY; i++) {
        steal_deque_push(&d, as_task(0x200 + i));
    }

    /* Full */
    TEST_ASSERT_EQUAL_INT(-1, steal_deque_push(&d, as_task(0xBEEF)));
    /* Pop one */
    steal_deque_pop(&d, (void *)0);
    /* Now has space */
    TEST_ASSERT_EQUAL_INT(0, steal_deque_push(&d, as_task(0xBEEF)));
}

/*
 * Push / steal through more than CAPACITY items total so the monotonic
 * top/bottom indices wrap past the mask boundary. A correctly-masked
 * implementation should still behave identically.
 */
static void test_indices_wrap_correctly(void)
{
    reset_deque();

    /* Drive total ops past STEAL_DEQUE_CAPACITY * 2. Each round drains
     * the deque, so the rounds can reuse the same CAPACITY/2 sentinels
     * (a pointer is never pushed while it is still queued). */
    for (int round = 0; round < 4; round++) {
        /* Fill partway */
        for (int i = 0; i < (int)(STEAL_DEQUE_CAPACITY / 2); i++) {
            TEST_ASSERT_EQUAL_INT(0, steal_deque_push(&d, as_task(1 + (uintptr_t)i)));
        }

        /* Drain via steal (FIFO) */
        while (!steal_deque_is_empty(&d)) {
            TEST_ASSERT_NOT_NULL(steal_deque_steal(&d, (void *)0));
        }
    }

    TEST_ASSERT_TRUE(steal_deque_is_empty(&d));
    /*
     * A fresh push/pop after wrap should still work. bottom and top are
     * now ~64; masked index is still within [0, CAPACITY).
     */
    steal_deque_push(&d, as_task(0xC0DE));
    TEST_ASSERT_EQUAL_PTR(as_task(0xC0DE), steal_deque_pop(&d, (void *)0));
}

/* ---------- Generation capture (#139 ABA fix) ---------- */

/*
 * Push captures task->generation at the moment of push; pop / steal
 * return that captured value via the out_gen argument. Validators
 * compare it to the current task->generation and reject on mismatch.
 */
static void test_push_captures_generation_at_push_time(void)
{
    reset_deque();
    struct task *t = as_task(0xA1);
    t->generation = 7;
    steal_deque_push(&d, t);

    /* A later bump (simulating task_destroy + task_create recycle of
     * the same slot) must not be visible to the already-pushed
     * entry. */
    t->generation = 8;

    uint32_t captured = 0;
    TEST_ASSERT_EQUAL_PTR(t, steal_deque_pop(&d, &captured));
    TEST_ASSERT_EQUAL_UINT32(7, captured);
}

static void test_steal_returns_captured_generation(void)
{
    reset_deque();
    struct task *t = as_task(0xA2);
    t->generation = 42;
    steal_deque_push(&d, t);

    uint32_t captured = 0;
    TEST_ASSERT_EQUAL_PTR(t, steal_deque_steal(&d, &captured));
    TEST_ASSERT_EQUAL_UINT32(42, captured);
}

/*
 * The exact ABA scenario from #139, reproduced with the test's
 * bookkeeping: push T with generation=N, later bump to N+1 (as
 * task_destroy would), then steal. The caller gets the old captured
 * generation and can tell it doesn't match the current one — which
 * is what sched_try_steal checks under rq_lock before accepting.
 */
static void test_steal_aba_generation_mismatch_detectable(void)
{
    reset_deque();
    struct task *t = as_task(0xABA);
    t->generation = 1;
    steal_deque_push(&d, t);

    /* Simulate task_destroy bumping the slot's generation after the
     * push but before the steal. */
    t->generation = 2;

    uint32_t captured = 0xDEADBEEF;
    struct task *stolen = steal_deque_steal(&d, &captured);
    TEST_ASSERT_EQUAL_PTR(t, stolen);
    TEST_ASSERT_EQUAL_UINT32(1, captured);
    /* The caller can now see generation has advanced; this is the
     * signal sched_try_steal uses to reject the steal. */
    TEST_ASSERT_NOT_EQUAL(stolen->generation, captured);
}

static void test_remove_clears_generation_slot(void)
{
    reset_deque();
    struct task *t = as_task(0xA3);
    t->generation = 99;
    steal_deque_push(&d, t);

    /* steal_deque_remove NULLs both the task slot and the generation
     * slot — a subsequent pop / steal that walks past the cleared
     * entry sees a NULL task and skips, which is the existing
     * semantics; explicitly verified here so the gen_buf zeroing
     * can't regress silently. */
    TEST_ASSERT_EQUAL_INT(1, steal_deque_remove(&d, t));
    TEST_ASSERT_NULL(steal_deque_pop(&d, (void *)0));
}

/* ---------- One entry per task, compaction (#1210) ---------- */

/*
 * The owner never pops its deque, so before #1210 a task woken
 * STEAL_DEQUE_CAPACITY times on a CPU that no thief probed left that many
 * entries, and the next push of any task failed (task unstealable). Now a
 * second push of a queued pointer refreshes its entry: one entry, and the
 * deque still takes CAPACITY - 1 other tasks. Fails at the benchmark
 * (fbbd0ebf): push number 33 of the same task returned -1.
 */
static void test_repeat_push_of_one_task_keeps_one_entry(void)
{
    reset_deque();
    struct task *t = as_task(0x51);
    for (uint32_t i = 0; i < 2 * STEAL_DEQUE_CAPACITY; i++) {
        TEST_ASSERT_TRUE_MESSAGE((0) == (steal_deque_push(&d, t)), "repeat push of one task failed");
    }
    TEST_ASSERT_EQUAL_UINT32(1, steal_deque_size(&d));
    for (uint32_t i = 1; i < STEAL_DEQUE_CAPACITY; i++) {
        TEST_ASSERT_EQUAL_INT(0, steal_deque_push(&d, as_task(0x600 + i)));
    }
    TEST_ASSERT_EQUAL_UINT32(STEAL_DEQUE_CAPACITY, steal_deque_size(&d));
    TEST_ASSERT_EQUAL_PTR(t, steal_deque_steal(&d, (void *)0));
}

/* A re-push refreshes the captured generation to the task's current one
 * (the entry now stands for the slot's current life, #139). */
static void test_repush_refreshes_generation(void)
{
    reset_deque();
    struct task *t = as_task(0x52);
    t->generation = 3;
    TEST_ASSERT_EQUAL_INT(0, steal_deque_push(&d, t));
    t->generation = 4;
    TEST_ASSERT_EQUAL_INT(0, steal_deque_push(&d, t));
    TEST_ASSERT_EQUAL_UINT32(1, steal_deque_size(&d));
    uint32_t captured = 0;
    TEST_ASSERT_EQUAL_PTR(t, steal_deque_steal(&d, &captured));
    TEST_ASSERT_EQUAL_UINT32(4, captured);
}

/*
 * steal_deque_remove (scheduler_terminate_task) leaves a NULL slot that
 * only a thief's steal used to reclaim. Push/remove cycles with no thief
 * filled the index range at the benchmark (push CAPACITY + 1 failed); a
 * full push now compacts the NULLs out. Every push succeeds and the live
 * entry is the one a thief gets.
 */
static void test_push_compacts_removed_slots(void)
{
    reset_deque();
    for (uint32_t i = 0; i < 3 * STEAL_DEQUE_CAPACITY; i++) {
        struct task *t = as_task(0x700 + (i % 4));
        TEST_ASSERT_TRUE_MESSAGE((0) == (steal_deque_push(&d, t)), "push after remove cycles failed");
        TEST_ASSERT_EQUAL_INT(1, steal_deque_remove(&d, t));
    }
    struct task *live = as_task(0x7FF);
    TEST_ASSERT_EQUAL_INT(0, steal_deque_push(&d, live));
    TEST_ASSERT_EQUAL_PTR(live, steal_deque_steal(&d, (void *)0));
    TEST_ASSERT_NULL(steal_deque_steal(&d, (void *)0));
}

/* Compaction keeps the FIFO order of the surviving entries and their
 * captured generations. */
static void test_compaction_keeps_order_and_generation(void)
{
    reset_deque();
    for (uint32_t i = 0; i < STEAL_DEQUE_CAPACITY; i++) {
        struct task *t = as_task(0x800 + i);
        t->generation = 1000 + i;
        TEST_ASSERT_EQUAL_INT(0, steal_deque_push(&d, t));
    }
    /* Remove every even entry, then push one more: forces a compaction. */
    for (uint32_t i = 0; i < STEAL_DEQUE_CAPACITY; i += 2) {
        TEST_ASSERT_EQUAL_INT(1, steal_deque_remove(&d, as_task(0x800 + i)));
    }
    struct task *extra = as_task(0x8FF);
    extra->generation = 7;
    TEST_ASSERT_EQUAL_INT(0, steal_deque_push(&d, extra));
    TEST_ASSERT_EQUAL_UINT32(STEAL_DEQUE_CAPACITY / 2 + 1, steal_deque_size(&d));
    for (uint32_t i = 1; i < STEAL_DEQUE_CAPACITY; i += 2) {
        uint32_t g = 0;
        TEST_ASSERT_EQUAL_PTR(as_task(0x800 + i), steal_deque_steal(&d, &g));
        TEST_ASSERT_EQUAL_UINT32(1000 + i, g);
    }
    uint32_t g = 0;
    TEST_ASSERT_EQUAL_PTR(extra, steal_deque_steal(&d, &g));
    TEST_ASSERT_EQUAL_UINT32(7, g);
    TEST_ASSERT_TRUE(steal_deque_is_empty(&d));
}

/* MAX_TASKS distinct tasks all fit (capacity >= MAX_TASKS, asserted in
 * steal_deque.h). At the benchmark push number 33 failed (capacity 32,
 * MAX_TASKS 64). */
static void test_max_tasks_distinct_pushes_fit(void)
{
    reset_deque();
    for (uint32_t i = 0; i < MAX_TASKS; i++) {
        TEST_ASSERT_TRUE_MESSAGE((0) == (steal_deque_push(&d, as_task(0x900 + i))), "push of a distinct task below MAX_TASKS failed");
    }
    TEST_ASSERT_EQUAL_UINT32(MAX_TASKS, steal_deque_size(&d));
}

/* ---------- Suite ---------- */

/* ----------------------------------------------------------------------------
 * Cost of steal_deque_push on an unpinned wake (#1210 duplicate scan; scheduler
 * gauntlet #1365 S2 round 3). Not a pass/fail test: it prints ns per push.
 *
 * The deque holds `fill` other tasks' entries. "absent": push a task with no
 * entry (scans all `fill` entries, then appends) and pop it back off, so the
 * figure is push + pop. "present": the task's entry is the newest of
 * fill + 1 entries (on the head this scans every entry and refreshes the
 * generation; on the benchmark it appends a duplicate, so that row pops after
 * each push to keep the size fixed). fill 64 cannot be reached on the
 * benchmark (capacity 32), so the base row stops at 31. Timed with
 * timer_get_count() over DQ_COST_ITERS pushes, IRQs masked. The kernel wake
 * path adds steal_deque_lock and its IRQ save around this; that part is the
 * same on both sides and is not timed here.
 *
 * "compact" (head only, capacity >= 64): the index range is full (64 slots)
 * with `holes` of them NULL, as steal_deque_remove leaves them; the push
 * scans all 64 slots, finds no entry, runs steal_deque_compact and appends.
 * Two layouts. "no-move": the holes are the oldest slots, so every live
 * entry already sits where compaction would put it and no entry moves (the
 * cheapest compaction). "move": the holes are the newest slots (a task
 * removed soon after its wake), so every live entry moves `holes` slots up:
 * 64 - holes entry moves, 63 at holes=1 (the most expensive compaction).
 * Each iteration rebuilds the state with plain stores (not timed: the same
 * rebuild is timed alone and subtracted).
 *
 * Layout (scheduler gauntlet #1365 S2 round 6): QEMU TCG does not chain a
 * jump that crosses a guest 4 KiB page, so a loop that straddles a page
 * runs one translation-block lookup per iteration. When the rebuild was
 * inlined into both timed loops, a TEST_FILTER x86-64 kernel placed the
 * with-push copy across a page and the rebuild-only copy inside one, and
 * the subtraction left several us that no push costs. The rebuild is
 * therefore one noinline function, aligned so it cannot cross a page, used
 * by both loops, and the timing functions are page-aligned. Every timed
 * loop also runs an untimed warm-up pass first, so the first iteration
 * does not carry translation and cache-fill costs.
 * ---------------------------------------------------------------------------- */
#include "../include/timer.h"
#include "../include/spinlock.h"
#include "../include/kprintf.h"

#define DQ_COST_ITERS 20000u
#define DQ_COST_WARMUP 1000u
/* Page-aligned so the short timed loops below never straddle a 4 KiB page
 * on QEMU TCG (see above). */
#define DQ_COST_PAGE_ALIGNED __attribute__((noinline, aligned(4096)))
static struct task dq_cost_tasks[STEAL_DEQUE_CAPACITY + 1];

static uint64_t dq_cost_ns(uint64_t ticks)
{
    uint64_t f = timer_get_frequency();
    return f ? (ticks * 1000000000ull) / f : 0;
}

static void dq_cost_fill(steal_deque_t *q, uint32_t fill)
{
    steal_deque_init(q);
    for (uint32_t i = 0; i < fill; i++) {
        dq_cost_tasks[i].generation = i + 1;
        (void)steal_deque_push(q, &dq_cost_tasks[i]);
    }
}

#if STEAL_DEQUE_CAPACITY >= 64
#define DQ_COMPACT_ITERS 4000u
#define DQ_COMPACT_WARMUP 200u
/* Full index range with `holes` NULL slots: at the oldest positions
 * (newest == 0, no entry moves) or at the newest positions (newest == 1,
 * CAPACITY - holes entries move). */
__attribute__((noinline, noclone, aligned(256)))
static void dq_cost_full_with_holes(steal_deque_t *q, uint32_t holes, int newest)
{
    uint32_t lo = newest ? STEAL_DEQUE_CAPACITY - holes : 0;
    uint32_t hi = newest ? STEAL_DEQUE_CAPACITY : holes;
    q->top = 0;
    q->bottom = STEAL_DEQUE_CAPACITY;
    for (uint32_t i = 0; i < STEAL_DEQUE_CAPACITY; i++) {
        int hole = (i >= lo && i < hi);
        q->buf[i] = hole ? (struct task *)0 : &dq_cost_tasks[i];
        q->gen_buf[i] = hole ? 0 : i + 1;
    }
}

DQ_COST_PAGE_ALIGNED
static void dq_cost_compact(steal_deque_t *q, struct task *t)
{
    static const uint32_t holes_set[] = { 1, 8, 32 };
    for (uint32_t n = 0; n < 2 * (sizeof(holes_set) / sizeof(holes_set[0])); n++) {
        int newest = (int)(n / (sizeof(holes_set) / sizeof(holes_set[0])));
        uint32_t holes = holes_set[n % (sizeof(holes_set) / sizeof(holes_set[0]))];
        uint32_t moves = newest ? STEAL_DEQUE_CAPACITY - holes : 0;
        irq_flags_t fl = irq_save();
        for (uint32_t i = 0; i < DQ_COMPACT_WARMUP; i++) {      /* untimed */
            dq_cost_full_with_holes(q, holes, newest);
            (void)steal_deque_push(q, t);
        }
        uint64_t t0 = timer_get_count();
        for (uint32_t i = 0; i < DQ_COMPACT_ITERS; i++) {
            dq_cost_full_with_holes(q, holes, newest);
            (void)steal_deque_push(q, t);
        }
        uint64_t with_push = timer_get_count() - t0;
        for (uint32_t i = 0; i < DQ_COMPACT_WARMUP; i++) {      /* untimed */
            dq_cost_full_with_holes(q, holes, newest);
            __asm__ volatile("" ::: "memory");
        }
        t0 = timer_get_count();
        for (uint32_t i = 0; i < DQ_COMPACT_ITERS; i++) {
            dq_cost_full_with_holes(q, holes, newest);
            __asm__ volatile("" ::: "memory");
        }
        uint64_t rebuild = timer_get_count() - t0;
        /* The rebuild loop left the deque full again; one more push shows
         * the compaction result the timed loop produced each iteration. */
        dq_cost_full_with_holes(q, holes, newest);
        (void)steal_deque_push(q, t);
        uint32_t size_after = steal_deque_size(q);
        /* Oldest surviving entry, now at `top`: task 0 moved up by `holes`
         * in the move layout, task `holes` left in place in the no-move one. */
        struct task *oldest = q->buf[q->top & (STEAL_DEQUE_CAPACITY - 1)];
        uint32_t top_after = q->top;
        irq_restore(fl);
        uint64_t net = with_push > rebuild ? with_push - rebuild : 0;
        uart_printf("  dq-cost: compact layout=%s range=%u holes=%u moves=%u push=%u (rebuild %u subtracted) size_after=%u\n",
                    newest ? "move" : "no-move", (unsigned)STEAL_DEQUE_CAPACITY, holes, (unsigned)moves,
                    (unsigned)(dq_cost_ns(net) / DQ_COMPACT_ITERS),
                    (unsigned)(dq_cost_ns(rebuild) / DQ_COMPACT_ITERS), size_after);
        TEST_ASSERT_EQUAL_UINT32(STEAL_DEQUE_CAPACITY - holes + 1, size_after);
        TEST_ASSERT_EQUAL_UINT32(holes, top_after);
        TEST_ASSERT_EQUAL_PTR(newest ? &dq_cost_tasks[0] : &dq_cost_tasks[holes], oldest);
    }
}
#endif

DQ_COST_PAGE_ALIGNED
static void test_steal_deque_push_cost(void)
{
    static steal_deque_t dqc;
    static const uint32_t fills[] = { 0, 15, 31, 63 };
    struct task *t = &dq_cost_tasks[STEAL_DEQUE_CAPACITY];
    t->generation = 7;
    uart_printf("  dq-cost: capacity=%u iters=%u (ns per op; absent = push+pop)\n",
                (unsigned)STEAL_DEQUE_CAPACITY, DQ_COST_ITERS);
    for (uint32_t k = 0; k < sizeof(fills) / sizeof(fills[0]); k++) {
        uint32_t fill = fills[k];
        if (fill + 1 > STEAL_DEQUE_CAPACITY) {
            continue;
        }
        irq_flags_t fl = irq_save();
        /* absent: push t (no entry yet), pop it again */
        dq_cost_fill(&dqc, fill);
        for (uint32_t i = 0; i < DQ_COST_WARMUP; i++) {         /* untimed */
            (void)steal_deque_push(&dqc, t);
            (void)steal_deque_pop(&dqc, NULL);
        }
        uint64_t t0 = timer_get_count();
        for (uint32_t i = 0; i < DQ_COST_ITERS; i++) {
            (void)steal_deque_push(&dqc, t);
            (void)steal_deque_pop(&dqc, NULL);
        }
        uint64_t absent = timer_get_count() - t0;
        /* present: t's entry is the newest; push again */
        dq_cost_fill(&dqc, fill);
        (void)steal_deque_push(&dqc, t);
        uint32_t size0 = steal_deque_size(&dqc);
        for (uint32_t i = 0; i < DQ_COST_WARMUP; i++) {         /* untimed */
            (void)steal_deque_push(&dqc, t);
            if (steal_deque_size(&dqc) != size0) {
                (void)steal_deque_pop(&dqc, NULL);
            }
        }
        t0 = timer_get_count();
        for (uint32_t i = 0; i < DQ_COST_ITERS; i++) {
            (void)steal_deque_push(&dqc, t);
            if (steal_deque_size(&dqc) != size0) {
                (void)steal_deque_pop(&dqc, NULL);   /* benchmark: drop the duplicate */
            }
        }
        uint64_t present = timer_get_count() - t0;
        uint32_t size1 = steal_deque_size(&dqc);
        irq_restore(fl);
        uart_printf("  dq-cost: entries=%u absent=%u present=%u size_after=%u\n",
                    fill + 1,
                    (unsigned)(dq_cost_ns(absent) / DQ_COST_ITERS),
                    (unsigned)(dq_cost_ns(present) / DQ_COST_ITERS), size1);
        TEST_ASSERT_EQUAL_UINT32(size0, size1);
    }
#if STEAL_DEQUE_CAPACITY >= 64
    dq_cost_compact(&dqc, t);
#endif
}


int test_suite_steal_deque(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_init_empty);
    RUN_TEST(test_pop_empty_returns_null);
    RUN_TEST(test_steal_empty_returns_null);
    RUN_TEST(test_push_then_pop_single);
    RUN_TEST(test_push_pop_order_is_lifo);
    RUN_TEST(test_push_then_steal_single);
    RUN_TEST(test_steal_order_is_fifo);
    RUN_TEST(test_pop_and_steal_share_queue);
    RUN_TEST(test_empty_after_drain_by_mixed_ops);
    RUN_TEST(test_push_full_returns_error);
    RUN_TEST(test_full_then_pop_reopens_space);
    RUN_TEST(test_indices_wrap_correctly);
    RUN_TEST(test_push_captures_generation_at_push_time);
    RUN_TEST(test_steal_returns_captured_generation);
    RUN_TEST(test_steal_aba_generation_mismatch_detectable);
    RUN_TEST(test_remove_clears_generation_slot);
    RUN_TEST(test_repeat_push_of_one_task_keeps_one_entry);  /* #1210 */
    RUN_TEST(test_repush_refreshes_generation);              /* #1210 */
    RUN_TEST(test_push_compacts_removed_slots);              /* #1210 */
    RUN_TEST(test_compaction_keeps_order_and_generation);    /* #1210 */
    RUN_TEST(test_max_tasks_distinct_pushes_fit);            /* #1210 */
    RUN_TEST(test_steal_deque_push_cost);

    return UNITY_END();
}
