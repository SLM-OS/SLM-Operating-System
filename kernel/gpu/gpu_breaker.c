/*
 * gpu_breaker.c - Circuit breaker for the GPU pipeline dispatches (#552,
 * #1870). See gpu_breaker.h. Pure: built on every platform for the tests.
 */
#include "gpu_breaker.h"

#include "slm_ffi.h"        /* SLM_GPU_ERR_* */

/* mode and retry_at_ns are read without the lock by gpu_breaker_admits,
 * so both sides access them atomically. Relaxed: that reader takes a hint
 * and asks again under the lock. */
static void open_until(struct gpu_breaker *b, uint64_t backoff_ns, uint64_t now_ns)
{
    b->backoff_ns = backoff_ns;
    __atomic_store_n(&b->retry_at_ns, now_ns + backoff_ns, __ATOMIC_RELAXED);
    __atomic_store_n(&b->mode, (uint32_t)GPU_BREAKER_OPEN, __ATOMIC_RELAXED);
}

bool gpu_breaker_admits(const struct gpu_breaker *b, uint64_t now_ns)
{
    switch (__atomic_load_n(&b->mode, __ATOMIC_RELAXED)) {
    case GPU_BREAKER_CLOSED:
        return true;
    case GPU_BREAKER_OPEN:
        return now_ns >= __atomic_load_n(&b->retry_at_ns, __ATOMIC_RELAXED);
    default:
        return false;           /* HALF_OPEN: the probe is running */
    }
}

enum gpu_breaker_change gpu_breaker_step(struct gpu_breaker *b, enum gpu_breaker_event ev,
                                         uint64_t now_ns)
{
    uint32_t mode = b->mode;

    switch (ev) {
    case GPU_BREAKER_EV_ADMIT:
        if (mode == GPU_BREAKER_OPEN && now_ns >= b->retry_at_ns) {
            __atomic_store_n(&b->mode, (uint32_t)GPU_BREAKER_HALF_OPEN, __ATOMIC_RELAXED);
        }
        return GPU_BREAKER_SAME;

    case GPU_BREAKER_EV_NEUTRAL:
        /* Says nothing about the GPU. retry_at_ns has passed already, so
         * the next dispatch is the probe. */
        if (mode == GPU_BREAKER_HALF_OPEN) {
            __atomic_store_n(&b->mode, (uint32_t)GPU_BREAKER_OPEN, __ATOMIC_RELAXED);
        }
        return GPU_BREAKER_SAME;

    case GPU_BREAKER_EV_SUCCESS:
    case GPU_BREAKER_EV_RESET:
        b->failures = 0;
        b->backoff_ns = 0;
        __atomic_store_n(&b->mode, (uint32_t)GPU_BREAKER_CLOSED, __ATOMIC_RELAXED);
        return mode == GPU_BREAKER_CLOSED ? GPU_BREAKER_SAME : GPU_BREAKER_RECLOSED;

    case GPU_BREAKER_EV_FAILURE:
        if (b->failures < UINT32_MAX) {
            b->failures++;
        }
        if (mode == GPU_BREAKER_CLOSED && b->failures >= GPU_DISPATCH_BREAKER_THRESHOLD) {
            open_until(b, GPU_BREAKER_BACKOFF_MIN_NS, now_ns);
            return GPU_BREAKER_TRIPPED;
        }
        if (mode == GPU_BREAKER_HALF_OPEN) {
            uint64_t next = b->backoff_ns * 2u;
            open_until(b, next < GPU_BREAKER_BACKOFF_MAX_NS ? next : GPU_BREAKER_BACKOFF_MAX_NS,
                       now_ns);
            return GPU_BREAKER_REOPENED;
        }
        return GPU_BREAKER_SAME;
    }
    return GPU_BREAKER_SAME;
}

enum gpu_breaker_event gpu_breaker_event_for_rc(int rc)
{
    if (rc >= 0) return GPU_BREAKER_EV_SUCCESS;
    switch (rc) {
    case SLM_GPU_ERR_INPUT_TOO_LARGE:
    case SLM_GPU_ERR_CHANNEL_DOWN:
    case SLM_GPU_ERR_NO_PIPELINE:
        return GPU_BREAKER_EV_NEUTRAL;
    default:
        return GPU_BREAKER_EV_FAILURE;
    }
}
