/*
 * test_event_wait.c - event_wait() (kernel/include/event_wait.h, #1543)
 * against a model of the Arm event register.
 *
 * QEMU's WFE does not sleep and the instruction order is what matters, so
 * the real function runs here on two modelled CPUs, each with an event
 * register and a CNTKCTL_EL1. Every modelled instruction can be preceded by
 * an interrupt that moves the task to the other CPU; its exception return
 * sets that CPU's event register (Arm ARM R_XRZRK).
 *
 * Not covered: that the real event stream runs. `nvgpu wait` on a Jetson
 * shows how long the waits took.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

static int failures;

#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++; \
        } \
    } while (0)

static struct {
    struct {
        bool event;
        uint64_t ctl;
    } cpu[2];
    unsigned on;            /* the CPU the task runs on */
    bool masked;
    int step, irq_at;       /* interrupt before this step; -1: none */
    bool move;              /* ... which also moves the task */
    unsigned waits;         /* WFEs that slept */
    unsigned stuck;         /* ... with no event stream to wake them */
    unsigned writes;
} m;

static void ew_step(void)
{
    if (m.step++ != m.irq_at) return;
    if (m.masked) {
        m.irq_at++;         /* stays pending until unmasked */
        return;
    }
    if (m.move) m.on ^= 1u;
    m.cpu[m.on].event = true;
}

static void ew_sevl(void)
{
    ew_step();
    m.cpu[m.on].event = true;
}

static void ew_wfe(void);

static uint64_t ew_freq(void)
{
    ew_step();
    return 31250000u;
}

static uint64_t ew_ctl_read(void)
{
    ew_step();
    return m.cpu[m.on].ctl;
}

static void ew_ctl_write(uint64_t v)
{
    ew_step();
    m.cpu[m.on].ctl = v;
    m.writes++;
}

static uint64_t ew_irq_save(void)
{
    ew_step();
    m.masked = true;
    return 0;
}

static void ew_irq_restore(uint64_t flags)
{
    (void)flags;
    m.masked = false;
    ew_step();
}

#define EVENT_WAIT_MODEL
#include "event_wait.h"

static void ew_wfe(void)
{
    ew_step();
    if (m.cpu[m.on].event) {
        m.cpu[m.on].event = false;
        return;
    }
    m.waits++;
    if (!(m.cpu[m.on].ctl & CNTKCTL_EVNTEN)) m.stuck++;
}

/* Different EL0 access bits per CPU, so a value written to the wrong CPU
 * shows. */
#define CTL0 0x3ull
#define CTL1 0x303ull

static void reset(bool event, int irq_at, bool move)
{
    m.cpu[0].event = m.cpu[1].event = event;
    m.cpu[0].ctl = CTL0;
    m.cpu[1].ctl = CTL1;
    m.on = 0;
    m.masked = false;
    m.step = 0;
    m.irq_at = irq_at;
    m.move = move;
    m.waits = m.stuck = m.writes = 0;
}

static void test_evnti(void)
{
    CHECK(event_wait_evnti(31250000u, 20u) == 8u);      /* Jetson: 16.4 us */
    CHECK(event_wait_evnti(54000000u, 20u) == 9u);      /* Pi 5: 19.0 us */
    CHECK(event_wait_evnti(62500000u, 20u) == 9u);      /* QEMU: 16.4 us */
    CHECK(event_wait_evnti(1000000000u, 20u) == 13u);
    CHECK(event_wait_evnti(1000000000u, 1000000u) == 15u);
    CHECK(event_wait_evnti(0u, 20u) == 0u);
}

static void test_ctl(void)
{
    CHECK(event_wait_ctl(CTL0, 8u) == (CTL0 | 0x84u));
    CHECK(event_wait_ctl(~0ull, 8u) == ((~0ull & ~0x200F8ull) | 0x80u));
}

/* `nvgpu wait` adds up pauses for as long as the board is up. */
static void test_us(void)
{
    CHECK(event_wait_us(512u, 31250000u) == 16u);
    CHECK(event_wait_us(31250000u * 3ull / 2u, 31250000u) == 1500000u);
    /* 30 days: counts * 1000000 does not fit in 64 bits. */
    CHECK(event_wait_us(31250000u * 2592000ull, 31250000u) == 2592000000000ull);
    CHECK(event_wait_us(512u, 0u) == 0u);
}

/* yield() leaves the event register set. The wait must still sleep, once. */
static void test_stale_event_is_consumed(void)
{
    for (int stale = 0; stale < 2; stale++) {
        reset(stale != 0, -1, false);
        event_wait(20u);
        CHECK(m.waits == 1u);
        CHECK(m.stuck == 0u);
        CHECK(m.cpu[0].ctl == (CTL0 | 0x84u));
        CHECK(m.cpu[1].ctl == CTL1);

        /* The stream is on now: no second register write. */
        m.cpu[0].event = stale != 0;
        event_wait(20u);
        CHECK(m.waits == 2u);
        CHECK(m.writes == 1u);
    }
}

/* An interrupt before any instruction, staying or moving to a CPU whose
 * stream is off: the task never sleeps without a stream, and no CPU gets
 * the other's bits. */
static void test_interrupt_anywhere(void)
{
    for (int move = 0; move < 2; move++) {
        int at = 0;
        for (;; at++) {
            reset(true, at, move != 0);
            event_wait(20u);
            if (m.step <= at) break;    /* past the last instruction */
            if (m.stuck != 0u) printf("  move=%d, interrupt before step %d\n", move, at);
            CHECK(m.stuck == 0u);
            CHECK((m.cpu[0].ctl & ~CNTKCTL_EVENT_FIELDS) == CTL0);
            CHECK((m.cpu[1].ctl & ~CNTKCTL_EVENT_FIELDS) == CTL1);
        }
        CHECK(at >= 8);
    }
}

int main(void)
{
    test_evnti();
    test_ctl();
    test_us();
    test_stale_event_is_consumed();
    test_interrupt_anywhere();
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("All event-wait tests passed\n");
    return 0;
}
