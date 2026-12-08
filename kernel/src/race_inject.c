/*
 * race_inject.c - debug-only delay injection (see race_inject.h).
 * Built only with RACE_INJECT=ON.
 *
 * State is per point and written with relaxed atomics: an arm races a hit
 * only in the sense that a hit just after an arm may or may not see it, which
 * a reproduction tolerates (it counts delays, race_inject_delays()).
 */
#include "race_inject.h"
#include "smp.h"
#include "timer.h"

struct ri_point {
    uint32_t delay_us;
    uint32_t remaining;
    uint32_t cpu;
    uint32_t hits;
    uint32_t delays;
};

static struct ri_point ri_points[RACE_INJECT_MAX_POINTS];

void race_inject_arm(uint32_t id, uint32_t delay_us, uint32_t count,
                     uint32_t cpu)
{
    if (id >= RACE_INJECT_MAX_POINTS) {
        return;
    }
    struct ri_point *p = &ri_points[id];
    __atomic_store_n(&p->remaining, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&p->hits, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&p->delays, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&p->delay_us, delay_us, __ATOMIC_RELAXED);
    __atomic_store_n(&p->cpu, cpu, __ATOMIC_RELAXED);
    __atomic_store_n(&p->remaining, count, __ATOMIC_RELEASE);
}

void race_inject_disarm(uint32_t id)
{
    if (id < RACE_INJECT_MAX_POINTS) {
        __atomic_store_n(&ri_points[id].remaining, 0, __ATOMIC_RELEASE);
    }
}

uint32_t race_inject_hits(uint32_t id)
{
    return id < RACE_INJECT_MAX_POINTS
        ? __atomic_load_n(&ri_points[id].hits, __ATOMIC_RELAXED) : 0;
}

uint32_t race_inject_delays(uint32_t id)
{
    return id < RACE_INJECT_MAX_POINTS
        ? __atomic_load_n(&ri_points[id].delays, __ATOMIC_RELAXED) : 0;
}

void race_inject_hit(uint32_t id)
{
    if (id >= RACE_INJECT_MAX_POINTS) {
        return;
    }
    struct ri_point *p = &ri_points[id];
    __atomic_fetch_add(&p->hits, 1, __ATOMIC_RELAXED);
    uint32_t left = __atomic_load_n(&p->remaining, __ATOMIC_ACQUIRE);
    if (left == 0) {
        return;
    }
    uint32_t want = __atomic_load_n(&p->cpu, __ATOMIC_RELAXED);
    if (want != RACE_INJECT_ANY_CPU && want != cpu_id()) {
        return;
    }
    /* Claim one delay; give up if another CPU took the last one. */
    while (left != 0 &&
           !__atomic_compare_exchange_n(&p->remaining, &left, left - 1, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    }
    if (left == 0) {
        return;
    }
    __atomic_fetch_add(&p->delays, 1, __ATOMIC_RELAXED);
    uint64_t freq = timer_get_frequency();
    uint64_t span = (freq * (uint64_t)__atomic_load_n(&p->delay_us,
                                                      __ATOMIC_RELAXED)) /
                    1000000u;
    uint64_t start = timer_get_count();
    while (timer_get_count() - start < span) {
    }
}
