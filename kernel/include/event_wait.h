/*
 * event_wait.h - sleep in WFE for a few microseconds (ARM64, #1543).
 *
 * event_wait(max_us) stops the CPU's clock until the generic timer's next
 * event-stream event, at most max_us away: a poll loop's pause that costs
 * less power than timer_busy_wait_us. It may return early (an SEV from
 * another CPU, an interrupt), so the caller polls in a loop and keeps its
 * own deadline. Not for a build where a CPU idles in a yield() loop: every
 * spinlock release sets every CPU's event register, so the wait ends at
 * once there (jb_relax in slm_prog.c).
 *
 * Three things have to be right:
 *
 *   1. The event register is usually set on entry: a spinlock release, so
 *      any yield(), sets it. WFE then returns at once and the loop spins.
 *      SEVL + WFE clears it, whatever it was.
 *   2. The event stream may be off on this CPU, and then a WFE lasts until
 *      the next interrupt, if there is one. It is switched on here, on the
 *      CPU that waits, and stays on.
 *   3. The task may move to another CPU at any instruction with interrupts
 *      on, for example between 2 and the WFE. It can only do so through an
 *      interrupt, and an exception return sets the event register (Arm ARM
 *      R_XRZRK), so a WFE after it returns at once. That holds only if
 *      nothing consumes the event in between, so step 1 comes BEFORE step 2.
 *
 * host-tools/event-wait/test_event_wait.c runs event_wait() against a model
 * of the event register, with a move to another CPU at every step.
 */

#ifndef EVENT_WAIT_H
#define EVENT_WAIT_H

#include <stdint.h>

/* CNTKCTL_EL1. At EL2 with E2H=1 (Pi 5, Jetson) the name reaches
 * CNTHCTL_EL2, which has these fields at the same bits. */
#define CNTKCTL_EVNTEN       (1ull << 2)    /* event stream on */
#define CNTKCTL_EVNTDIR      (1ull << 3)    /* 0: event on the bit's 0 -> 1 */
#define CNTKCTL_EVNTI_SHIFT  4u             /* which counter bit, 0..15 */
#define CNTKCTL_EVNTI_MASK   (0xFull << CNTKCTL_EVNTI_SHIFT)
#define CNTKCTL_EVNTIS       (1ull << 17)   /* FEAT_ECV: EVNTI counts from bit 8 */
#define CNTKCTL_EVENT_FIELDS \
    (CNTKCTL_EVNTEN | CNTKCTL_EVNTDIR | CNTKCTL_EVNTI_MASK | CNTKCTL_EVNTIS)

/* The highest counter bit whose 0 -> 1 edges, 2^(bit+1) counts apart, come
 * at least every max_us. 8 on Jetson (31.25 MHz) for 20 us: 16.4 us. */
static inline unsigned event_wait_evnti(uint64_t freq_hz, uint32_t max_us)
{
    uint64_t counts = freq_hz * max_us / 1000000u;
    unsigned bit = 0;
    while (bit < 15u && (4ull << bit) <= counts) bit++;
    return bit;
}

/* `ctl` with the event stream on at counter bit `evnti`; the EL0 access
 * controls and every other bit stay as they are. */
static inline uint64_t event_wait_ctl(uint64_t ctl, unsigned evnti)
{
    return (ctl & ~CNTKCTL_EVENT_FIELDS) | CNTKCTL_EVNTEN |
           ((uint64_t)evnti << CNTKCTL_EVNTI_SHIFT);
}

/* Timer counts as microseconds. counts * 1000000 would overflow after 6.8
 * days at 31.25 MHz, so the whole seconds are converted on their own. */
static inline uint64_t event_wait_us(uint64_t counts, uint64_t freq_hz)
{
    if (freq_hz == 0u) return 0u;
    return counts / freq_hz * 1000000u + counts % freq_hz * 1000000u / freq_hz;
}

/* The host test defines this and supplies its own ew_* functions. */
#if !defined(EVENT_WAIT_MODEL)

#include "spinlock.h"       /* irq_save, irq_restore */

static inline void ew_sevl(void)
{
    __asm__ volatile("sevl" ::: "memory");
}

static inline void ew_wfe(void)
{
    __asm__ volatile("wfe" ::: "memory");
}

static inline uint64_t ew_freq(void)
{
    uint64_t v;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}

static inline uint64_t ew_ctl_read(void)
{
    uint64_t v;
    __asm__ volatile("mrs %0, cntkctl_el1" : "=r"(v));
    return v;
}

/* The ISB makes the stream run before the WFE that relies on it. */
static inline void ew_ctl_write(uint64_t v)
{
    __asm__ volatile("msr cntkctl_el1, %0\n\tisb" :: "r"(v) : "memory");
}

static inline uint64_t ew_irq_save(void)
{
    return irq_save();
}

static inline void ew_irq_restore(uint64_t flags)
{
    irq_restore(flags);
}

#endif /* !EVENT_WAIT_MODEL */

static inline void event_wait(uint32_t max_us)
{
    /* 1. Clear the event register. First: see 3 above. */
    ew_sevl();
    ew_wfe();

    /* 2. Event stream on, on this CPU. Masked, so that one CPU's value is
     * not written to another's register. */
    unsigned evnti = event_wait_evnti(ew_freq(), max_us);
    uint64_t ctl = ew_ctl_read();
    if (ctl != event_wait_ctl(ctl, evnti)) {
        uint64_t flags = ew_irq_save();
        ew_ctl_write(event_wait_ctl(ew_ctl_read(), evnti));
        ew_irq_restore(flags);
    }

    /* 3. Sleep until the next event. */
    ew_wfe();
}

#endif /* EVENT_WAIT_H */
