/*
 * gpu_breaker.h - Circuit breaker for the GPU pipeline dispatches (#552,
 * #1870). Pure state, no locking and no output of its own: slm_ffi.c
 * keeps one instance.
 *
 * A dispatch to a hung GPU polls for up to 2 s with IRQs masked before it
 * fails. After GPU_DISPATCH_BREAKER_THRESHOLD failures in a row the
 * breaker opens and dispatchers take their CPU path at once.
 *
 *   CLOSED     dispatches go to the GPU; failures in a row are counted.
 *   OPEN       no dispatch until retry_at_ns.
 *   HALF_OPEN  the back-off is over and one probe dispatch is running.
 *
 *   CLOSED    --FAILURE, threshold reached--> OPEN (first back-off)
 *   OPEN      --ADMIT, back-off over-->       HALF_OPEN
 *   HALF_OPEN --SUCCESS-->                    CLOSED
 *   HALF_OPEN --FAILURE-->                    OPEN (back-off doubled, capped)
 *   HALF_OPEN --NEUTRAL-->                    OPEN (still due: next one probes)
 *   any       --SUCCESS or RESET-->           CLOSED
 *
 * gpu_breaker_step is the only function that changes the state. It is
 * called with g_gpu_dispatch_lock held, and a dispatch holds that lock
 * from its ADMIT to its result, so there is one probe at a time and no
 * result can arrive while OPEN. gpu_breaker_admits may also be called
 * without the lock, as a hint that saves taking it; the dispatcher asks
 * again under the lock.
 */
#ifndef GPU_BREAKER_H
#define GPU_BREAKER_H

#include <stdbool.h>
#include <stdint.h>

/* High enough that one transient timeout doesn't open the breaker, low
 * enough that a real wedge costs about 6 s of masked IRQs. */
#ifndef GPU_DISPATCH_BREAKER_THRESHOLD
#define GPU_DISPATCH_BREAKER_THRESHOLD 3
#endif

/* A failed probe costs another 2 s poll with IRQs masked, possibly inside
 * the scheduler, so the back-off doubles from 10 s to 10 min. */
#define GPU_BREAKER_BACKOFF_MIN_NS (10ull * 1000000000ull)
#define GPU_BREAKER_BACKOFF_MAX_NS (600ull * 1000000000ull)

enum gpu_breaker_mode {
    GPU_BREAKER_CLOSED = 0,
    GPU_BREAKER_OPEN = 1,
    GPU_BREAKER_HALF_OPEN = 2,
};

enum gpu_breaker_event {
    GPU_BREAKER_EV_ADMIT,       /* a dispatch that gpu_breaker_admits let in starts */
    GPU_BREAKER_EV_SUCCESS,     /* the GPU ran it */
    GPU_BREAKER_EV_FAILURE,     /* the GPU did not */
    GPU_BREAKER_EV_NEUTRAL,     /* it ended before reaching the GPU */
    GPU_BREAKER_EV_RESET,       /* operator, or the channel was recovered */
};

/* What a step did, for the caller to print once the lock is released. */
enum gpu_breaker_change {
    GPU_BREAKER_SAME = 0,
    GPU_BREAKER_TRIPPED,        /* CLOSED -> OPEN */
    GPU_BREAKER_REOPENED,       /* HALF_OPEN -> OPEN, the probe failed */
    GPU_BREAKER_RECLOSED,       /* OPEN or HALF_OPEN -> CLOSED */
};

struct gpu_breaker {
    uint32_t mode;              /* enum gpu_breaker_mode */
    uint32_t failures;          /* in a row, failed probes included */
    uint64_t backoff_ns;        /* current back-off, 0 while CLOSED */
    uint64_t retry_at_ns;       /* OPEN: when a probe is due */
};

/* May a dispatch start now? Changes nothing. */
bool gpu_breaker_admits(const struct gpu_breaker *b, uint64_t now_ns);

/* The transition function. */
enum gpu_breaker_change gpu_breaker_step(struct gpu_breaker *b, enum gpu_breaker_event ev,
                                         uint64_t now_ns);

/* The event for a dispatch's return code: SUCCESS for rc >= 0, NEUTRAL for
 * the SLM_GPU_ERR_* codes that say nothing reached the GPU, else FAILURE. */
enum gpu_breaker_event gpu_breaker_event_for_rc(int rc);

#endif /* GPU_BREAKER_H */
