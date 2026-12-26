/*
 * slm_ffi.c - FFI implementation for Rust runtime
 *
 * Simple wrappers around kernel functions for FFI safety.
 */

#include "slm_ffi.h"
#include "smp.h"          /* RI_S0_SPAWN_AFTER_ADD */
#include "race_inject.h"
#if !defined(PLATFORM_X86_64)
#include "kbuf.h"
#endif
/* Pull gpu_handoff.h into a translation unit so its _Static_assert
 * (SLM_GPU_OP_COUNT) is exercised on every kernel build. */
#include "gpu_handoff.h"
#include "pmm.h"
#include "vmm.h"
#include "uart.h"
#include "timer.h"
#include "task.h"
#include "sched.h"
#include "ipc.h"
#include "spinlock.h"
#include "lockdep_gpu_uart.h"
#include "vfs.h"
#include "../gpu/gpu.h"
#include "gpu_consumer.h"
#include "gpu_breaker.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include "oplib_weights_pool.h"     /* W2 weight staging */
#ifdef PLATFORM_JETSON_ORIN_NANO
#include "../gpu/nvidia/ga10b_bringup.h"
#include "../gpu/nvidia/ga10b_cold.h"
#include "gpu_chan_state.h"
#include "boot_source.h"
#include "../gpu/nvidia/ga10b_cold_pipelines.h"
#include "../gpu/nvidia/ga10b_channel_handoff.h"  /* GA10B_PIPELINE_KIND_* */
#include "operator_dispatch.h"      /* struct operator_dispatch_args */
#include "oplib_dispatch.h"         /* slm_oplib_dispatch */
#include "oplib_pool.h"             /* OPLIB_POOL_* slot offsets + accessors */
/* cache_clean_range / cache_invalidate_range come from gpu.h above
 * (already included on the non-Jetson side). The kernel/include/cache.h
 * variant has a stricter signature (const volatile void *) and would
 * conflict with gpu.h's declaration if pulled in here. */
#include <string.h>                 /* memcpy */
#endif

/*
 * Memory Management
 */

void *slm_alloc_pages(size_t count)
{
    return pmm_alloc_pages(count);
}

#if defined(ENABLE_BOOT_TESTS)
static size_t watched_size;
static uint32_t watched_frees;

void slm_watch_frees_for_test(size_t count)
{
    __atomic_store_n(&watched_size, count, __ATOMIC_RELAXED);
    __atomic_store_n(&watched_frees, 0u, __ATOMIC_RELEASE);
}

uint32_t slm_watched_frees_for_test(void)
{
    return __atomic_load_n(&watched_frees, __ATOMIC_ACQUIRE);
}
#endif

void slm_free_pages(void *addr, size_t count)
{
#if defined(ENABLE_BOOT_TESTS)
    if (count == __atomic_load_n(&watched_size, __ATOMIC_RELAXED)) {
        __atomic_fetch_add(&watched_frees, 1u, __ATOMIC_ACQ_REL);
    }
#endif
    /* The Rust `kernel_ffi::free_pages` shim calls this with the
     * exact pointer that was handed to it. Two producers feed those
     * pointers today:
     *   - `slm_alloc_pages` (above) → plain `pmm_alloc_pages`. The
     *     pointer lives in the identity map.
     *   - `slm xload` → `kbuf_alloc` (#789). The pointer may be a
     *     fast-path PMM block (identity-mapped) OR a chunked VMM
     *     mapping in the kbuf VA window. Either way kbuf knows how
     *     to release it.
     *
     * `kbuf_owns_va` looks up the pointer in kbuf's bookkeeping
     * table and is the authoritative signal — relying on a VA range
     * test alone would miss the fast-path PMM allocations kbuf
     * also tracks. */
#if !defined(PLATFORM_X86_64)
    if (addr != NULL && kbuf_owns_va(addr)) {
        kbuf_free(addr);
        return;
    }
#endif
    pmm_free_pages(addr, count);
}

int slm_map_region(uint64_t virt, uint64_t phys, uint64_t size, uint32_t flags)
{
    int ret = vmm_map_region(virt, phys, size, flags);
    return ret == 0 ? SLM_OK : SLM_ERR_INVALID;
}

int slm_unmap_region(uint64_t virt, uint64_t size)
{
    /* Unmap each 2MB block in the region */
    uint64_t block_size = 2 * 1024 * 1024;  /* 2MB */
    uint64_t end = virt + size;
    
    for (uint64_t addr = virt; addr < end; addr += block_size) {
        int ret = vmm_unmap_block(addr);
        if (ret != 0) {
            return SLM_ERR_INVALID;
        }
    }
    
    return SLM_OK;
}

/*
 * Debug Output
 */

void slm_print(const char *s)
{
    uart_puts(s);
}

/*
 * Timing
 */

/*
 * Convert a tick count to nanoseconds given a timer frequency in Hz.
 *
 * The naive `ticks * 1e9 / freq` overflows on x86-64: TSC at
 * ~3.4 GHz reaches UINT64_MAX / 1e9 ≈ 1.84e10 ticks after only
 * ~5.4 seconds of uptime, wrapping the multiply. Fix #171 by
 * splitting the computation along the integer division:
 *
 *   secs       = ticks / freq           (seconds of uptime)
 *   frac_ticks = ticks % freq           (0 .. freq-1)
 *   ns         = secs * 1e9 + (frac_ticks * 1e9) / freq
 *
 * Both multiplies are bounded:
 *   - `secs * 1e9`: u64 seconds × 1e9 overflows only past
 *     ~585 years of uptime.
 *   - `frac_ticks * 1e9`: `frac_ticks < freq`. For a 3.4 GHz TSC
 *     that is < 3.4e9, so the product is < 3.4e18 — well under
 *     UINT64_MAX (≈1.84e19). ARM64 platforms (1-62.5 MHz) have
 *     even more headroom.
 *
 * Fast path retained for freqs that divide 1e9 evenly (QEMU virt
 * 62.5 MHz → 16 ns/tick): same correctness, avoids two divisions.
 *
 * Exposed (not static) so `test_scheduler.c` can exercise the
 * overflow boundary with synthetic inputs — `slm_get_time_ns`
 * itself reads the real timer and cannot be driven to post-5 s
 * values in unit-test time.
 */
uint64_t slm_time_ticks_to_ns(uint64_t ticks, uint64_t freq)
{
    if (freq == 0) {
        return 0;
    }

    uint64_t ns_per_tick = 1000000000ULL / freq;
    uint64_t remainder = 1000000000ULL % freq;

    if (remainder == 0) {
        return ticks * ns_per_tick;
    }

    uint64_t secs = ticks / freq;
    uint64_t frac_ticks = ticks % freq;
    return secs * 1000000000ULL + (frac_ticks * 1000000000ULL) / freq;
}

uint64_t slm_get_time_ns(void)
{
    return slm_time_ticks_to_ns(timer_get_count(), timer_get_frequency());
}

/*
 * Storage pread for the Rust weight-cache (eviction E2E harness, #979).
 *
 * Reads up to `len` bytes from `path` starting at byte `offset` into
 * `dst`. Thin wrapper over vfs_read_path so the runtime's reload-on-miss
 * path can pull a weight block from SD/SSD on a residency miss. Returns
 * the number of bytes read (>= 0) or -1 on bad arguments / lookup /
 * read failure. Each call resolves the path fresh — acceptable for the
 * harness, where the measured latency legitimately includes FS overhead;
 * a production demand-pager would cache the open handle.
 */
int slm_vfs_pread(const char *path, uint64_t offset, void *dst, size_t len)
{
    if (!path || !dst || len == 0u) {
        return -1;
    }
    return vfs_read_path(path, (char *)dst, len, (size_t)offset);
}

/*
 * PMU FFI wrappers (#871). On PLATFORM_X86_64 the PMU primitives don't
 * compile (RDPMC tracking is #870); the FFI calls return zero so the
 * Rust profile harness doesn't need a separate cfg branch — it just
 * sees "no PMU available" the same way it sees an uninitialised CPU.
 */
#if !defined(PLATFORM_X86_64)
#include "pmu.h"

uint64_t slm_pmu_read_cycles(void) { return pmu_read_cycles(); }
uint32_t slm_pmu_read_event(uint32_t idx) { return pmu_read_event(idx); }
void     slm_pmu_reset(void) { pmu_reset(); }
int      slm_pmu_is_ready(void) { return pmu_is_ready() ? 1 : 0; }

#else /* PLATFORM_X86_64 */

uint64_t slm_pmu_read_cycles(void) { return 0; }
uint32_t slm_pmu_read_event(uint32_t idx) { (void)idx; return 0; }
void     slm_pmu_reset(void) { }
int      slm_pmu_is_ready(void) { return 0; }

#endif

/*
 * Sleep the current task for the given number of milliseconds.
 */
void slm_sleep_ms(uint32_t ms)
{
    sleep_ms(ms);
}

/*
 * GPU Cache Coherency
 */

void slm_gpu_sync_for_device(void *addr, size_t size)
{
    if (!gpu_available()) return;
    gpu_buffer_t buf = {
        .cpu_addr = addr,
        .gpu_addr = (uint64_t)(uintptr_t)addr,
        .size = size,
        .flags = 0,
    };
    gpu_sync_for_gpu(&buf);
}

void slm_gpu_sync_for_cpu(void *addr, size_t size)
{
    if (!gpu_available()) return;
    gpu_buffer_t buf = {
        .cpu_addr = addr,
        .gpu_addr = (uint64_t)(uintptr_t)addr,
        .size = size,
        .flags = 0,
    };
    gpu_sync_for_cpu(&buf);
}

/*
 * Task Management
 */

uint32_t slm_task_create(const char *name, slm_task_entry_t entry, void *arg)
{
    struct task *task = task_create(name, (task_entry_t)entry, arg);
    if (!task) {
        return 0;  /* ID 0 is reserved, indicates failure */
    }

    /* Read the id before the add: the add may wake an idle CPU at once
     * (#1396), which can run the task, let it exit and reap its slot
     * (id 0, or a new task's) before this CPU continues. */
    uint32_t id = task->id;
    scheduler_add_task(task);
    RACE_INJECT_POINT(RI_S0_SPAWN_AFTER_ADD);

    return id;
}

int slm_task_set_priority(uint32_t task_id, uint8_t priority)
{
    struct task *task = task_get(task_id);
    if (!task) {
        return SLM_ERR_INVALID;
    }

    task_set_priority(task, priority);
    return SLM_OK;
}

int slm_task_set_deadline(uint32_t task_id, uint64_t deadline_ns)
{
    struct task *task = task_get(task_id);
    if (!task) {
        return SLM_ERR_INVALID;
    }

    task_set_deadline(task, deadline_ns);
    return SLM_OK;
}

uint32_t slm_task_current(void)
{
    struct task *task = task_current();
    return task ? task->id : 0;
}

uint32_t slm_task_current_or_none(void)
{
    struct task *task = task_current();
    return task ? task->id : UINT32_MAX;
}

bool slm_task_current_is_idle(void)
{
    return is_idle_task(task_current());
}

bool slm_task_runs_masked(void)
{
    /* A property of the task, not of this CPU: the mask travels with
     * the task (schedule() restores its saved DAIF), and work stealing
     * or CPU_AFFINITY_ANY can move it to a CPU that would have
     * unmasked it. Set by task_entry_trampoline; never on x86-64. */
    return task_runs_masked(task_current());
}

uint32_t slm_default_threads(void)
{
    return SLM_DEFAULT_THREADS;
}

/*
 * IPC - Message Queues
 */

int slm_msg_send(uint32_t queue_id, const void *msg, size_t msg_size, int timeout_ms)
{
    struct msg_queue *queue = msg_queue_lookup(queue_id);
    if (!queue) {
        return SLM_ERR_INVALID;
    }

    /* Verify message size matches queue's message size */
    if (msg_size != queue->msg_size) {
        return SLM_ERR_INVALID;
    }

    int ret = msg_send(queue, msg, timeout_ms);

    /* Translate IPC error codes to SLM error codes */
    switch (ret) {
        case IPC_OK:        return SLM_OK;
        case IPC_ERR_FULL:  return SLM_ERR_BUSY;
        case IPC_ERR_TIMEOUT: return SLM_ERR_TIMEOUT;
        default:            return SLM_ERR_INVALID;
    }
}

int slm_msg_recv(uint32_t queue_id, void *msg, size_t msg_size, int timeout_ms)
{
    struct msg_queue *queue = msg_queue_lookup(queue_id);
    if (!queue) {
        return SLM_ERR_INVALID;
    }

    /* Verify buffer size matches queue's message size */
    if (msg_size != queue->msg_size) {
        return SLM_ERR_INVALID;
    }

    int ret = msg_recv(queue, msg, timeout_ms);

    /* Translate IPC error codes to SLM error codes */
    switch (ret) {
        case IPC_OK:        return SLM_OK;
        case IPC_ERR_EMPTY: return SLM_ERR_BUSY;
        case IPC_ERR_TIMEOUT: return SLM_ERR_TIMEOUT;
        default:            return SLM_ERR_INVALID;
    }
}

/*
 * Test Support
 */

/*
 * GPU Compute (Phase 5, M3)
 */

int slm_gpu_available(void)
{
    return gpu_available() ? 1 : 0;
}

int slm_gpu_inference_enabled(void)
{
    /* Mirror the master `gpu use inference` flag from gpu_consumer.c.
     * Read by the Rust engine's `mnist_gpu_fastpath_eligible` ahead
     * of any device probe to short-circuit the CPU/GPU choice
     * cleanly. */
    return gpu_consumer_enabled(GPU_CONSUMER_INFERENCE) ? 1 : 0;
}

int slm_gpu_consumer_eviction_enabled(void)
{
    /* PR-6 of gpu-policy-models.md: cheap Rust-side gate on the
     * `gpu use eviction` toggle. Read by runtime/src/mm/eviction/
     * mlp.rs::eviction_gpu_eligible before attempting any GPU
     * dispatch. The C-side sched path checks gpu_consumer_enabled
     * (GPU_CONSUMER_SCHED) directly inline; eviction needs a
     * Rust-callable wrapper because its hot path lives in Rust. */
    return gpu_consumer_enabled(GPU_CONSUMER_EVICTION) ? 1 : 0;
}

extern int rust_model_gpu_dispatch_enabled(uint32_t index);

int slm_model_gpu_dispatch_enabled(uint32_t model_index)
{
    /* Thin wrapper around the Rust registry getter. The master
     * inference toggle is checked separately via
     * slm_gpu_inference_enabled — both must be true for the engine
     * to dispatch on GPU. */
    return rust_model_gpu_dispatch_enabled(model_index);
}

bool eviction_active_policy_has_gpu_backend(void)
{
    /* Cross the Rust/C boundary once and surface the boolean. The
     * Rust side scans both eviction pools (weight + workspace) and
     * returns 1 if either pool's installed policy declares
     * `EvictionPolicy::has_gpu_backend() == true`. Used by
     * `gpu_consumer.c` to decide whether `gpu use eviction on`
     * accepts cleanly or with a "scaffold only" warning. */
    return rust_eviction_active_policy_has_gpu_backend() != 0;
}

int slm_gpu_get_info(RustGpuInfo *info)
{
    if (!info) return -1;

    /* Zero the struct first */
    for (size_t i = 0; i < sizeof(RustGpuInfo); i++) {
        ((uint8_t *)info)[i] = 0;
    }

    if (!gpu_available()) {
        /* No GPU — fill with defaults */
        const char *name = "none";
        for (int i = 0; name[i] && i < 31; i++) {
            info->name[i] = (uint8_t)name[i];
        }
        return 0;
    }

    gpu_info_t gi;
    int ret = gpu_get_info(&gi);
    if (ret != 0) return -1;

    /* Copy strings */
    if (gi.name) {
        for (int i = 0; gi.name[i] && i < 31; i++) {
            info->name[i] = (uint8_t)gi.name[i];
        }
    }
    if (gi.device) {
        for (int i = 0; gi.device[i] && i < 63; i++) {
            info->device[i] = (uint8_t)gi.device[i];
        }
    }

    info->capabilities = gi.capabilities;
    info->cuda_cores = gi.cuda_cores;
    info->tensor_cores = gi.tensor_cores;
    info->memory_size = gi.memory_size;
    info->unified_memory = gi.unified_memory ? 1 : 0;

    /* Compute readiness: true on platforms that expose a working
     * model-level GPU dispatch entrypoint via this FFI. Today only
     * Jetson (GA10B cold-channel path) qualifies — see
     * slm_gpu_run_mnist below. The Rust runtime treats this as a
     * hint; actual dispatch failures fall back to the CPU path. */
#ifdef PLATFORM_JETSON_ORIN_NANO
    info->compute_ready = 1;
#else
    info->compute_ready = 0;
#endif

    return 0;
}

/*
 * GPU Inference (M7) — model-level entrypoints: the MNIST, sched-MLP
 * and eviction v7 pipelines the GA10B cold bring-up builds on its own
 * channel (ga10b_mnist_pipeline.c, ga10b_cold_pipelines.c). On
 * non-Jetson platforms these are stubs returning -1.
 */

/* Sched-MLP dispatch rate-limit window (#651). Defined on every
 * platform so the pure-logic predicate below — and the test seam in
 * test_gpu_dispatch_breaker.c — compile cross-platform. The atomic
 * timestamp it gates (`g_sched_dispatch_last_ns`) and the call-site
 * that consults it both live inside the Jetson `#ifdef` block. */
#define GPU_SCHED_DISPATCH_RATE_LIMIT_NS  50000000ULL  /* 50 ms */

/* Eviction-MLP dispatch rate-limit window (PR-6 / #965). Defined
 * separately from the sched window so the two policies are
 * independently throttled — a burst of `select_victim` calls
 * shouldn't suppress sched-MLP dispatches and vice versa. Starting
 * value matches sched (50 ms) so combined worst-case IRQ-off load
 * is bounded at the sum (~18% of one CPU); can be tuned per-policy
 * if profiling shows the eviction MLP completes meaningfully faster
 * than the sched MLP. */
#define GPU_EVICTION_DISPATCH_RATE_LIMIT_NS  50000000ULL  /* 50 ms */

/* Pure-logic admission-control predicate. Returns true iff the
 * dispatch should be rejected because the previous dispatch
 * completed less than RATE_LIMIT_NS ago. Unsigned subtraction makes
 * the first call (last == 0) always pass, and is well-defined under
 * timer wraparound (any underflow lands far above the window
 * threshold, so a wrap simply re-opens the gate — safe-by-default,
 * since rejected dispatches fall back to CPU NEON anyway). Tested
 * directly via `slm_gpu_sched_dispatch_test_within_window`. */
static inline bool sched_dispatch_within_rate_limit(uint64_t now,
                                                     uint64_t last)
{
    return (now - last) < GPU_SCHED_DISPATCH_RATE_LIMIT_NS;
}

static inline bool eviction_dispatch_within_rate_limit(uint64_t now,
                                                        uint64_t last)
{
    return (now - last) < GPU_EVICTION_DISPATCH_RATE_LIMIT_NS;
}

bool slm_gpu_sched_dispatch_test_within_window(uint64_t now, uint64_t last)
{
    return sched_dispatch_within_rate_limit(now, last);
}

bool slm_gpu_eviction_dispatch_test_within_window(uint64_t now, uint64_t last)
{
    return eviction_dispatch_within_rate_limit(now, last);
}

/* Eviction-MLP GPU dispatch counters (#965 acceptance criterion 4).
 *
 * Mirrors the per-op `g_op_dispatch_attempts` / `g_op_dispatch_ok`
 * pair that `slm gpu` reports, so `eviction stats` can tell GPU-served
 * decisions apart from CPU fallbacks. `attempts` counts every entry
 * into `slm_gpu_run_eviction_batch` (one per `select_victim` decision
 * while both `gpu use inference` and `gpu use eviction` are on, #1020);
 * `ok` counts dispatches that returned GPU scores for the whole batch;
 * `rate_limited` is the subset of fallbacks rejected by the 50 ms
 * window before touching the GPU; `oversize` is the subset whose
 * candidate count exceeded the producer's staged batch rows. The
 * remaining `attempts - ok - rate_limited - oversize` is the
 * downstream-error fallback count (no handoff, try-lock contention,
 * breaker, GA10B fault).
 *
 * Platform-neutral so the non-Jetson stub records attempts too —
 * that is what lets the QEMU toggle-matrix tests in test_eviction.c
 * observe "GPU attempted" without a GPU. Relaxed ordering: same
 * single-reader-after-the-fact pattern as the per-op counters. */
static _Atomic uint64_t g_eviction_gpu_attempts;
static _Atomic uint64_t g_eviction_gpu_ok;
static _Atomic uint64_t g_eviction_gpu_rate_limited;
static _Atomic uint64_t g_eviction_gpu_oversize;

/* GPU-served dispatch time (#965 latency column, #1020 batch sizing):
 * wall time of slm_gpu_try_run_with_input for successful dispatches,
 * i.e. try-lock + set_input + launch + poll + output read, which is
 * also the span run with IRQs masked. The first success after boot
 * includes the pipeline install and the throwaway launches, so it
 * is kept apart in `first_ns` and excluded from count/total/min/max.
 * Written only by the dispatch winner of the try-lock, read by
 * `eviction stats`; relaxed is enough for an after-the-fact readout. */
static _Atomic uint64_t g_eviction_gpu_time_first_ns;
static _Atomic uint64_t g_eviction_gpu_time_count;
static _Atomic uint64_t g_eviction_gpu_time_total_ns;
static _Atomic uint64_t g_eviction_gpu_time_min_ns;
static _Atomic uint64_t g_eviction_gpu_time_max_ns;
static _Atomic uint64_t g_eviction_gpu_time_rows_total;

void slm_gpu_eviction_dispatch_timing(struct slm_gpu_eviction_timing *out)
{
    if (!out) return;
    out->first_ns   = atomic_load_explicit(&g_eviction_gpu_time_first_ns,
                                           memory_order_relaxed);
    out->count      = atomic_load_explicit(&g_eviction_gpu_time_count,
                                           memory_order_relaxed);
    out->total_ns   = atomic_load_explicit(&g_eviction_gpu_time_total_ns,
                                           memory_order_relaxed);
    out->min_ns     = atomic_load_explicit(&g_eviction_gpu_time_min_ns,
                                           memory_order_relaxed);
    out->max_ns     = atomic_load_explicit(&g_eviction_gpu_time_max_ns,
                                           memory_order_relaxed);
    out->rows_total = atomic_load_explicit(&g_eviction_gpu_time_rows_total,
                                           memory_order_relaxed);
}

void slm_gpu_eviction_dispatch_stats(uint64_t *out_attempts,
                                     uint64_t *out_ok,
                                     uint64_t *out_rate_limited,
                                     uint64_t *out_oversize)
{
    if (out_attempts) {
        *out_attempts = atomic_load_explicit(&g_eviction_gpu_attempts,
                                             memory_order_relaxed);
    }
    if (out_ok) {
        *out_ok = atomic_load_explicit(&g_eviction_gpu_ok,
                                       memory_order_relaxed);
    }
    if (out_rate_limited) {
        *out_rate_limited = atomic_load_explicit(&g_eviction_gpu_rate_limited,
                                                 memory_order_relaxed);
    }
    if (out_oversize) {
        *out_oversize = atomic_load_explicit(&g_eviction_gpu_oversize,
                                             memory_order_relaxed);
    }
}

void slm_gpu_eviction_dispatch_stats_reset(void)
{
    atomic_store_explicit(&g_eviction_gpu_attempts, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_eviction_gpu_ok, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_eviction_gpu_rate_limited, 0u,
                          memory_order_relaxed);
    atomic_store_explicit(&g_eviction_gpu_oversize, 0u, memory_order_relaxed);
    /* first_ns is a once-per-boot bring-up figure; keep it. */
    atomic_store_explicit(&g_eviction_gpu_time_count, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_eviction_gpu_time_total_ns, 0u,
                          memory_order_relaxed);
    atomic_store_explicit(&g_eviction_gpu_time_min_ns, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_eviction_gpu_time_max_ns, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_eviction_gpu_time_rows_total, 0u,
                          memory_order_relaxed);
}

/* Sched-MLP GPU dispatch counters and timing (`sched stats`).
 *
 * Same shape as the eviction set above, minus `oversize` and rows:
 * the sched input is always one AI_STATE_DIM state vector.
 * `attempts` counts every entry into `slm_gpu_run_sched_inference`
 * (one per `ai_mlp` forward pass while `gpu use sched` is on and no
 * runtime model is active); `ok`
 * counts GPU-served passes; `rate_limited` is the subset of
 * fallbacks rejected by the 50 ms window. The rest fell back on a
 * downstream error (no handoff, try-lock contention, breaker, GA10B
 * fault). Timing covers successful dispatches only, measured around
 * slm_gpu_try_run_with_input as on the eviction path; the first
 * success pays for bring-up and is kept apart in `first_ns`. The
 * non-Jetson stub counts attempts too, so the counters are
 * observable under QEMU. Relaxed ordering throughout: one writer per
 * dispatch, read after the fact by the shell. */
static _Atomic uint64_t g_sched_gpu_attempts;
static _Atomic uint64_t g_sched_gpu_ok;
static _Atomic uint64_t g_sched_gpu_rate_limited;
static _Atomic uint64_t g_sched_gpu_time_first_ns;
static _Atomic uint64_t g_sched_gpu_time_count;
static _Atomic uint64_t g_sched_gpu_time_total_ns;
static _Atomic uint64_t g_sched_gpu_time_min_ns;
static _Atomic uint64_t g_sched_gpu_time_max_ns;

void slm_gpu_sched_dispatch_stats(uint64_t *out_attempts, uint64_t *out_ok,
                                  uint64_t *out_rate_limited)
{
    if (out_attempts) {
        *out_attempts = atomic_load_explicit(&g_sched_gpu_attempts,
                                             memory_order_relaxed);
    }
    if (out_ok) {
        *out_ok = atomic_load_explicit(&g_sched_gpu_ok, memory_order_relaxed);
    }
    if (out_rate_limited) {
        *out_rate_limited = atomic_load_explicit(&g_sched_gpu_rate_limited,
                                                 memory_order_relaxed);
    }
}

void slm_gpu_sched_dispatch_timing(struct slm_gpu_sched_timing *out)
{
    if (!out) return;
    out->first_ns = atomic_load_explicit(&g_sched_gpu_time_first_ns,
                                         memory_order_relaxed);
    out->count    = atomic_load_explicit(&g_sched_gpu_time_count,
                                         memory_order_relaxed);
    out->total_ns = atomic_load_explicit(&g_sched_gpu_time_total_ns,
                                         memory_order_relaxed);
    out->min_ns   = atomic_load_explicit(&g_sched_gpu_time_min_ns,
                                         memory_order_relaxed);
    out->max_ns   = atomic_load_explicit(&g_sched_gpu_time_max_ns,
                                         memory_order_relaxed);
}

void slm_gpu_sched_dispatch_stats_reset(void)
{
    atomic_store_explicit(&g_sched_gpu_attempts, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_sched_gpu_ok, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_sched_gpu_rate_limited, 0u,
                          memory_order_relaxed);
    /* first_ns is a once-per-boot bring-up figure; keep it. */
    atomic_store_explicit(&g_sched_gpu_time_count, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_sched_gpu_time_total_ns, 0u,
                          memory_order_relaxed);
    atomic_store_explicit(&g_sched_gpu_time_min_ns, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_sched_gpu_time_max_ns, 0u, memory_order_relaxed);
}

/* g_gpu_dispatch_lock: see the comment at the top of the Jetson block
 * below for what it serialises. Defined on every platform so that
 * slm_gpu_dispatch_lock_test_run can take it in QEMU test kernels; only
 * Jetson dispatches under it. */
static DEFINE_SPINLOCK(g_gpu_dispatch_lock);

/* Take and release g_gpu_dispatch_lock. Every blocking acquire and
 * release in this file goes through these two, so LOCKDEP
 * (lockdep_gpu_uart.h) knows which CPU holds the lock: a print on that
 * CPU before the release is counted, and dispatch_lock_release prints one
 * "LOCKDEP: uart-under-gpu-dispatch-lock" line once the lock is free and
 * IRQs are back. Without CONFIG_LOCKDEP they are exactly
 * spin_lock_irqsave / spin_unlock_irqrestore. (The try-lock path in
 * slm_gpu_try_run_with_input marks the lock by hand.) */
static irq_flags_t dispatch_lock_take(void)
{
    irq_flags_t f = spin_lock_irqsave(&g_gpu_dispatch_lock);
    lockdep_gpu_uart_acquired();
    return f;
}

static void dispatch_lock_release(irq_flags_t irq)
{
    struct lockdep_gpu_uart_report rep;
    bool report = lockdep_gpu_uart_releasing(&rep);
    spin_unlock_irqrestore(&g_gpu_dispatch_lock, irq);
    if (report) {
        lockdep_gpu_uart_report(&rep);
    }
}

/* ---- Dispatch circuit breaker (#552, #1870): see gpu_breaker.h ----
 *
 * `ga10b_submit_and_poll` busy-waits up to 2 s with the dispatch lock
 * held and IRQs masked. On a GPU that takes submits but no longer runs
 * them, 10 inferences would mask IRQs for 20 s, which starves net_pump on
 * CPU 0 and makes the shell look wedged. The breaker bounds that.
 *
 * One breaker for every pipeline kind, because they share the lock and
 * the GPU channel: if MNIST fails because the channel has degraded, the
 * sched MLP will too. If a future bring-up puts them on separate
 * channels, split the breaker as well, or a healthy path is taken off the
 * GPU with a broken one.
 *
 * Only a dispatch that launches work feeds it. slm_gpu_set_input[_fill]
 * copy bytes into a DRAM buffer: their success is no proof that the GPU
 * works (it used to zero the failure count before every MNIST run), and
 * their errors are the caller's or the pipeline's, not the GPU's.
 *
 * The state changes only under g_gpu_dispatch_lock; nothing here prints
 * under it. Defined on every platform for the tests; only Jetson
 * dispatches. */
static struct gpu_breaker g_breaker;

/* A step's outcome, copied under the lock and printed after it. */
struct breaker_report {
    enum gpu_breaker_change change;
    uint32_t failures;
    uint32_t backoff_s;
};

/* Lock-free hint: false means a dispatch would be refused. */
static bool breaker_admits(void)
{
    return gpu_breaker_admits(&g_breaker, slm_get_time_ns());
}

/* Caller holds the lock. False: refused, take the CPU path. True: the
 * dispatch may start and breaker_leave_locked must follow. The hint is
 * asked again here because the breaker may have opened while the caller
 * waited for the lock. */
static bool breaker_enter_locked(void)
{
    uint64_t now = slm_get_time_ns();
    if (!gpu_breaker_admits(&g_breaker, now)) return false;
    (void)gpu_breaker_step(&g_breaker, GPU_BREAKER_EV_ADMIT, now);
    return true;
}

/* Caller holds the lock. */
static struct breaker_report breaker_step_locked(enum gpu_breaker_event ev)
{
    struct breaker_report r = { .failures = g_breaker.failures };
    r.change = gpu_breaker_step(&g_breaker, ev, slm_get_time_ns());
    if (r.change == GPU_BREAKER_TRIPPED || r.change == GPU_BREAKER_REOPENED) {
        r.failures = g_breaker.failures;
        r.backoff_s = (uint32_t)(g_breaker.backoff_ns / 1000000000ull);
    }
    return r;
}

static struct breaker_report breaker_leave_locked(int rc)
{
    return breaker_step_locked(gpu_breaker_event_for_rc(rc));
}

/* Call after the lock is released. One line per change of state, so at
 * most one per back-off while the GPU stays broken. */
static void breaker_print(const struct breaker_report *r)
{
    switch (r->change) {
    case GPU_BREAKER_TRIPPED:
        uart_printf("[WARN] gpu-dispatch: %u consecutive failures - circuit breaker "
                    "open, pipelines run on the CPU; one probe dispatch in %u s, or "
                    "`gpu use inference on` to retry now\n",
                    (unsigned)r->failures, (unsigned)r->backoff_s);
        break;
    case GPU_BREAKER_REOPENED:
        uart_printf("[WARN] gpu-dispatch: probe failed - circuit breaker stays open, "
                    "next probe in %u s\n", (unsigned)r->backoff_s);
        break;
    case GPU_BREAKER_RECLOSED:
        uart_printf("[INFO] gpu-dispatch: circuit breaker closed, pipelines use the "
                    "GPU again (after %u consecutive failures)\n", (unsigned)r->failures);
        break;
    case GPU_BREAKER_SAME:
        break;
    }
}

/* Waits for the dispatch lock, so don't call it with that lock held. */
void slm_gpu_dispatch_breaker_reset(void)
{
    irq_flags_t irq = dispatch_lock_take();
    struct breaker_report r = breaker_step_locked(GPU_BREAKER_EV_RESET);
    dispatch_lock_release(irq);
    breaker_print(&r);
}

bool slm_gpu_dispatch_breaker_is_tripped(void)
{
    return __atomic_load_n(&g_breaker.mode, __ATOMIC_RELAXED) != GPU_BREAKER_CLOSED;
}

/* Test seams (slm_ffi_test.h). */
void slm_gpu_dispatch_breaker_test_record(int rc)
{
    irq_flags_t irq = dispatch_lock_take();
    struct breaker_report r = breaker_leave_locked(rc);
    dispatch_lock_release(irq);
    breaker_print(&r);
}

bool slm_gpu_dispatch_breaker_test_dispatch(int rc)
{
    if (!breaker_admits()) return false;
    struct breaker_report r = { 0 };
    irq_flags_t irq = dispatch_lock_take();
    bool in = breaker_enter_locked();
    if (in) r = breaker_leave_locked(rc);
    dispatch_lock_release(irq);
    breaker_print(&r);
    return in;
}

void slm_gpu_dispatch_breaker_test_open_locked(void)
{
    for (int i = 0; i < GPU_DISPATCH_BREAKER_THRESHOLD; i++) {
        (void)breaker_leave_locked(-1);
    }
}

void slm_gpu_dispatch_breaker_test_end_backoff(void)
{
    irq_flags_t irq = dispatch_lock_take();
    __atomic_store_n(&g_breaker.retry_at_ns, 0u, __ATOMIC_RELAXED);
    dispatch_lock_release(irq);
}

int slm_gpu_dispatch_breaker_test_count(void)
{
    irq_flags_t irq = dispatch_lock_take();
    uint32_t n = g_breaker.failures;
    dispatch_lock_release(irq);
    return (int)n;
}

/* Does a try-lock dispatch (sched, eviction) that returned rc start its
 * consumer's 50 ms window? A served one does. So does a missing pipeline:
 * asking again on the next decision would only contend for the dispatch
 * lock, and asking 20 times a second still finds a pipeline that a later
 * `nvgpu cold` built. Contention and failures leave the window open; the
 * breaker bounds repeated failures. */
static bool dispatch_starts_window(int rc)
{
    return rc == 0 || rc == SLM_GPU_ERR_NO_PIPELINE;
}

bool slm_gpu_dispatch_test_starts_window(int rc)
{
    return dispatch_starts_window(rc);
}

/* MNIST has no rate limit, so a missing pipeline gets a window of its own:
 * for 50 ms after one was found missing, MNIST calls return
 * SLM_GPU_ERR_NO_PIPELINE without taking the dispatch lock, instead of
 * asking on every inference. */
#define GPU_MNIST_MISSING_WINDOW_NS 50000000ull
static _Atomic uint64_t g_mnist_missing_ns;     /* 0: never missing */

static bool mnist_missing_lately(void)
{
    uint64_t t = atomic_load_explicit(&g_mnist_missing_ns, memory_order_relaxed);
    return t != 0u && slm_get_time_ns() - t < GPU_MNIST_MISSING_WINDOW_NS;
}

static int mnist_note_rc(int rc)
{
    if (rc == SLM_GPU_ERR_NO_PIPELINE) {
        atomic_store_explicit(&g_mnist_missing_ns, slm_get_time_ns(), memory_order_relaxed);
    }
    return rc;
}

/* Clears the record first, so the answer depends on rc alone. */
bool slm_gpu_mnist_test_skips_after(int rc)
{
    atomic_store_explicit(&g_mnist_missing_ns, 0u, memory_order_relaxed);
    (void)mnist_note_rc(rc);
    bool skips = mnist_missing_lately();
    atomic_store_explicit(&g_mnist_missing_ns, 0u, memory_order_relaxed);
    return skips;
}

/* Test seam (slm_ffi_test.h): run fn(arg) with g_gpu_dispatch_lock held
 * and IRQs masked, as a dispatch does, so the LOCKDEP check can be tested
 * on every platform (kernel/tests/test_lockdep_gpu_uart.c). keep releases
 * the way the try-lock dispatch path does, leaving any LOCKDEP record for
 * the next blocking release. fn is called through a pointer, which
 * scripts/check-gpu-lock-print.py does not follow, so a test callback
 * may print on purpose. */
int slm_gpu_dispatch_lock_test_run(int (*fn)(void *), void *arg, bool keep)
{
    if (!fn) return -1;
    int rc;
    if (keep) {
        irq_flags_t irq = irq_save();
        spin_lock(&g_gpu_dispatch_lock);
        lockdep_gpu_uart_acquired();
        rc = fn(arg);
        lockdep_gpu_uart_releasing_keep();
        spin_unlock(&g_gpu_dispatch_lock);
        irq_restore(irq);
    } else {
        irq_flags_t irq = dispatch_lock_take();
        rc = fn(arg);
        dispatch_lock_release(irq);
    }
    return rc;
}

/* Test harness, at the end of a boot-test run (slm_ffi_test.h): with
 * LOCKDEP, report what the run counted, so a capture shows the total
 * even when it is zero. A try-lock hold's record waits for a blocking
 * release, so take and release the lock once first: anything kept is
 * reported now. Without CONFIG_LOCKDEP it does nothing. */
void slm_gpu_dispatch_lock_lockdep_summary(void)
{
#ifdef CONFIG_LOCKDEP
    irq_flags_t irq = dispatch_lock_take();
    dispatch_lock_release(irq);
    uart_printf("LOCKDEP-SUMMARY: uart-under-gpu-dispatch-lock total=%u reports=%u\n",
                (unsigned)lockdep_gpu_uart_total(), (unsigned)lockdep_gpu_uart_reports());
#endif
}

#ifdef PLATFORM_JETSON_ORIN_NANO
/* Per-kind dispatch lock — serialises every `slm_gpu_*` entry
 * point (run / set_input / set_input_fill / run_with_input and
 * their kind-named shims) so only one dispatch is in flight at a
 * time, regardless of which CPU the caller runs on.
 *
 * Concurrency rationale: PR-3 of gpu-policy-models.md widened the
 * caller surface for the sched path to `ai_mlp_assign_cpu`, which
 * the scheduler invokes from any CPU during `scheduler_add_task`
 * (no scheduler-wide lock). All `slm_gpu_*` entry points mutate
 * the file-scope `g_handoff` (in ga10b_bringup.c) and the per-
 * kind `g_bringups[]` slot. Without a lock, two CPUs concurrently
 * in this code can:
 *   1. Both pass the `ensure_bringup` state check, both install
 *      a pipeline, stomping each other's writes.
 *   2. Even after first-time bringup, both write GP_PUT, ring the
 *      doorbell, and race the semaphore poll inside
 *      `ga10b_bringup_launch_kernel`.
 * `g_gpu_dispatch_lock` serialises the entire dispatch — first-
 * time setup AND steady-state launch — so only one CPU is in the
 * critical section at a time. The lock spans all kinds because
 * `g_handoff` is shared between them; the cost is that a kind=A
 * run on one CPU briefly blocks a kind=B run on another, which is
 * fine (the GPU has one channel either way and PBDMA is sequential
 * on it).
 *
 * IRQ-off duration. `spin_lock_irqsave` disables local-CPU IRQs for
 * the lock's hold time. Empirical durations on jetson-nano-2:
 *   ~5 ms steady-state per dispatch (8-op QMD chain + per-op poll),
 *   ~300 ms one-time on first call (measured on the old kexec
 *           inherit path: inherit + channel scan + uart_printf).
 * Other CPUs spin on the lock but their local IRQs stay enabled.
 * The toggle that flips this on (`gpu use sched on`) emits a
 * perf-note line so operators see the latency cliff up front; on
 * any GPU dispatch error the path falls back to CPU NEON which
 * doesn't take the lock.
 *
 * Note: the `nvgpu` shell command (kernel/src/shell_sys.c) keeps
 * its own `struct ga10b_bringup` that's separate from these globals.
 * Its verbs that submit work or use the shared cbuf and scratch slots
 * take this lock, staging and reading back inside it (#1111). Bring-up
 * and diagnostic verbs that change channel, page-table or engine state
 * don't: `test`,
 * `engine-clear` and `nvgpu cold`. They print, poll or allocate,
 * so they can't simply run under it. They're not meant to run alongside
 * FFI dispatch, and #1143 tracks them.
 *
 * The lock itself and dispatch_lock_take/_release are defined above this
 * #ifdef, on every platform, so the LOCKDEP test seam can take it in
 * QEMU. */

/* The cold channel's state and the GPU program in flight (#475, #1171;
 * kernel/gpu/slm_prog.c, gpu_chan_state.h). The program is submitted
 * under the lock and waited for without it, with IRQs on, so a 20 ms
 * token doesn't mask IRQs for 20 ms. Everything else on the channel
 * appends to the same GPFIFO, and its IRQs-off poll would then spin for
 * the rest of the program, so a dispatcher that finds a program in
 * flight lets go of the lock until it ends:
 *
 *   dispatch_lock_acquire   spins with the caller's IRQ state restored.
 *                           Bounded by the program's deadline.
 *   try-lock paths          (sched-MLP) treat it as lock contention and
 *                           take their CPU fallback.
 *
 * Any CPU can retire the program by reading its end semaphore, so a
 * waiter that masked IRQs on the program owner's CPU cannot deadlock:
 * it doesn't need the owner to run (#1093 class). Written under the
 * lock. There is no owner field: slm_prog.c's run_step holds its own lock
 * from slm_gpu_prog_submit to slm_gpu_prog_finished, so at most one
 * program is in flight and finished always clears its own.
 *
 * A program past its deadline, a recovery in progress and a channel
 * recovery could not bring back all make dispatch_lock_acquire return
 * false: the caller takes its CPU fallback at once, without touching
 * the channel and without counting toward the breaker (#1171). */
static struct gpu_chan_state g_chan;
static const volatile uint32_t *g_prog_end_slot;
static uint32_t g_prog_end_payload;

/* Caller holds the lock. */
static enum gpu_chan_gate chan_gate_locked(void)
{
    bool end_seen = false;
    if (g_chan.flight && g_prog_end_slot) {
        cache_invalidate_range((void *)(uintptr_t)g_prog_end_slot, sizeof(uint32_t));
        end_seen = *g_prog_end_slot == g_prog_end_payload;
    }
    return gpu_chan_gate(&g_chan, end_seen, slm_get_time_ns());
}

/* Take g_gpu_dispatch_lock for a dispatch. False: the channel is down
 * (see above); the lock is not held and *irq is untouched. */
static bool dispatch_lock_acquire(irq_flags_t *irq)
{
    for (;;) {
        irq_flags_t f = dispatch_lock_take();
        enum gpu_chan_gate g = chan_gate_locked();
        if (g == GPU_CHAN_GO) {
            *irq = f;
            return true;
        }
        dispatch_lock_release(f);
        if (g == GPU_CHAN_DOWN) return false;
        __asm__ volatile("yield");
    }
}

/* dispatch_lock_acquire without any waiting. 0: held. -1: the lock is
 * taken, or a GPU program is in flight. SLM_GPU_ERR_CHANNEL_DOWN: down. */
static int dispatch_lock_try(irq_flags_t *irq)
{
    irq_flags_t f = irq_save();
    if (!spin_trylock(&g_gpu_dispatch_lock)) {
        irq_restore(f);
        return -1;
    }
    lockdep_gpu_uart_acquired();
    enum gpu_chan_gate g = chan_gate_locked();
    if (g != GPU_CHAN_GO) {
        dispatch_lock_release(f);
        return g == GPU_CHAN_DOWN ? SLM_GPU_ERR_CHANNEL_DOWN : -1;
    }
    *irq = f;
    return 0;
}

/* Take the lock for a pipeline call that breaker_admits let through.
 * 0: held. SLM_GPU_ERR_CHANNEL_DOWN or -1: not held, use the CPU.
 *
 * With the breaker not closed a probe may be running, which can poll a
 * hung GPU for 2 s, so nobody waits for the lock then. The breaker can
 * open while a caller waits, or between its breaker_admits and its first
 * try, so each round asks again; the wait itself runs with the caller's
 * IRQ state (#1870). */
static int pipeline_lock_acquire(irq_flags_t *irq)
{
    for (;;) {
        int rc = dispatch_lock_try(irq);
        if (rc != -1) return rc;    /* held, or down: not a failure (#1171) */
        if (slm_gpu_dispatch_breaker_is_tripped()) return -1;
        __asm__ volatile("yield");
    }
}

/* Per-kind bringup state. One slot per `enum ga10b_pipeline_kind`
 * value, indexed directly by the kind. The slots share `g_handoff`
 * (a kernel singleton in ga10b_bringup.c, filled by
 * `ga10b_bringup_install_handoff`); when a different-kind dispatch
 * has installed its pipeline since this slot's last successful call,
 * `ensure_bringup` installs this kind's cold pipeline again. The
 * state-machine fields in struct ga10b_bringup (state,
 * last_error_phase, etc.) stay private per slot.
 *
 * The throwaway launches are per slot too: see
 * g_throwaways_pending. */
static struct ga10b_bringup g_bringups[GA10B_PIPELINE_KIND_COUNT];

/* Launches whose output nobody reads, still to run before this kind's
 * next user launch. ensure_bringup arms GPU_FIRST_INSTALL_THROWAWAYS on a
 * kind's first install and launch_warmed_locked runs them.
 *
 * Bug A (#596): the very first compute dispatch on a channel was seen to
 * return all-zero logits (~17% pre-fix iter-1 rate); the ones after it
 * were correct. With throwaways first, the user's call sees warm state.
 * Bug A was found on channels inherited from Linux (where #644's L2 evict
 * also went); it was never shown to be specific to them, and the cold
 * channel has never run without this net, so it stays on the cold path
 * (#1252, D1). The cost is two extra dispatches once per kind per boot.
 *
 * They run inside the user's dispatch, so the breaker admitted them, and
 * the first one that fails ends that dispatch as a failure (#1870). A
 * hung GPU therefore costs one 2 s poll per dispatch, not three. Caller
 * holds g_gpu_dispatch_lock. */
#define GPU_FIRST_INSTALL_THROWAWAYS 2u
static uint32_t g_throwaways_pending[GA10B_PIPELINE_KIND_COUNT];

/* Sched-MLP dispatch rate limiter (#651).
 *
 * `gpu use sched on` with `ai_mlp` and no runtime model active invokes
 * `slm_gpu_run_sched_inference` from every `ai_mlp_assign_cpu` call —
 * i.e. every task_create / steal across all six CPUs. Each dispatch
 * holds `g_gpu_dispatch_lock` IRQ-off for ~5 ms; a task burst piles up dozens of waiters and starves
 * timer ticks / RX-stall watchdogs / shell scheduling enough to wedge
 * the box (telnet stops, serial stops, hard power-cycle required —
 * 2026-04-27 jetson-nano-2 reproducer).
 *
 * The limiter is system-wide rather than per-CPU: at most one GPU
 * sched dispatch may *complete* in any RATE_LIMIT_NS window. The
 * timestamp `g_sched_dispatch_last_ns` is updated *after* a successful
 * dispatch, or one that found no pipeline (see dispatch_starts_window),
 * so the next allowed dispatch
 * starts at least RATE_LIMIT_NS after the previous one finishes —
 * about 55 ms start-to-start for a 5 ms dispatch with a 50 ms window.
 * Rejected dispatches return -1, and `ai_mlp_forward_logits` already
 * has a silent CPU NEON fallback for that case.
 *
 * Effective worst-case IRQ-off load on the system: in steady state
 * only one CPU at a time wins the try-lock, so the dispatch path
 * burns ≤ 5 ms per ≥ 55 ms interval ≈ 9 % of one CPU. Other CPUs'
 * `assign_cpu` calls return -1 from the rate-limit check (or from
 * the try-lock) without ever spinning IRQ-off. */
static _Atomic uint64_t g_sched_dispatch_last_ns = 0;

/* Eviction-MLP dispatch rate limiter (PR-6 / #965).
 *
 * Symmetric to g_sched_dispatch_last_ns. `gpu use eviction on`
 * invokes `slm_gpu_run_eviction_batch` once per `select_victim`
 * decision (`MlpPolicy`, #1020), which fires whenever the model-allocator
 * runs out of pool space and triggers eviction. Eviction bursts
 * tend to be smaller than sched bursts (one per pool-exhaustion
 * event rather than one per task_create), so this is more
 * defense-in-depth than load-shedding for the eviction path; the
 * rate limit primarily exists to bound the worst-case IRQ-off
 * contribution if a pathological caller (e.g. a future batch path
 * that calls select_victim in a tight loop) ever surfaces. */
static _Atomic uint64_t g_eviction_dispatch_last_ns = 0;

/* Per-kind wall time of the last first-install warmup, i.e. the first of
 * the throwaway launches (#1037). Recorded under the dispatch lock;
 * printed outside it (UART output inside the IRQs-masked span would itself
 * lengthen that span), so readers hold no lock. */
static _Atomic uint64_t g_bringup_warmup_ns[GA10B_PIPELINE_KIND_COUNT];
/* The same time while nobody has printed it yet, else 0. The caller of a
 * dispatch that ran a (quiet) warmup takes it with an exchange after
 * dropping the lock, so each one is printed once, and a warmup that runs
 * meanwhile can't change what is being printed. */
static _Atomic uint64_t g_bringup_unreported_ns[GA10B_PIPELINE_KIND_COUNT];

/* Print the summary of a bring-up the last locked dispatch ran, if
 * any. Call after releasing g_gpu_dispatch_lock and restoring IRQs,
 * with a valid `kind`. */
static void report_quiet_bringup(uint32_t kind)
{
    uint64_t ns = atomic_exchange_explicit(&g_bringup_unreported_ns[kind], 0u,
                                           memory_order_relaxed);
    if (ns == 0u) return;
    uart_printf("[gpu-kind=%lu] channel bring-up: warmup %lu us "
                "(progress lines suppressed under the dispatch lock, "
                "#1037)\n",
                (unsigned long)kind,
                (unsigned long)(ns / 1000u));
}

/* Kinds whose throwaway launches have been armed on the cold channel
 * (#1092): later switches back to them arm none, or alternating sched /
 * eviction / MNIST would run three pipelines per user call with IRQs
 * masked. Written and read under g_gpu_dispatch_lock. */
static bool g_cold_warmed[GA10B_PIPELINE_KIND_COUNT];

/* A garbage kind from a buggy caller (off-by-one in an enum,
 * uninitialized variable, etc.). Said out loud, because the return code
 * is the same as for a missing pipeline. The entry points check before
 * they take the dispatch lock: this prints. */
static bool pipeline_kind_ok(uint32_t kind)
{
    if (kind < GA10B_PIPELINE_KIND_COUNT) return true;
    uart_printf("[gpu] dispatch: invalid kind=%lu (max=%u) - caller bug\n",
                (unsigned long)kind, (unsigned)GA10B_PIPELINE_KIND_COUNT - 1u);
    return false;
}

/* Make `kind`'s pipeline the installed one: nothing to do if it is,
 * else the local handoff already installed, or the one the cold bring-up
 * stored (#1092). Launches nothing. The caller holds g_gpu_dispatch_lock
 * and has checked `kind`; a stored pipeline is therefore installed
 * directly rather than through slm_gpu_install_handoff.
 *
 * 0: installed. SLM_GPU_ERR_NO_PIPELINE: there is none, or the stored one
 * can't be installed; nothing reached the GPU (#1870). */
static int ensure_bringup(uint32_t kind)
{
    struct ga10b_bringup *b = &g_bringups[kind];

    bool channel_open = (b->state == GA10B_BRINGUP_CHANNEL_OPEN ||
                         b->state == GA10B_BRINGUP_METHOD_ACCEPTED);
    bool active_is_kind = (ga10b_bringup_active_pipeline_kind() == kind);
    if (channel_open && active_is_kind) return 0;

    const struct ga10b_channel_handoff *local = ga10b_bringup_handoff();
    if (active_is_kind && local != NULL && local->pipeline_n_ops > 0u &&
        ga10b_bringup_handoff_is_local()) {
        /* A pipeline handoff for this kind on a channel SLM-OS built
         * itself (`nvgpu cold`, #1088) is installed: use it. */
        g_cold_warmed[kind] = false;   /* arm below, whatever ran before */
    } else if (ga10b_cold_pipeline_install(b, kind) != 0) {
        return SLM_GPU_ERR_NO_PIPELINE;
    }
    b->state = GA10B_BRINGUP_CHANNEL_OPEN;
    b->last_error_phase = -1;
    if (!g_cold_warmed[kind]) {
        g_cold_warmed[kind] = true;
        g_throwaways_pending[kind] = GPU_FIRST_INSTALL_THROWAWAYS;
    }
    return 0;
}

#ifdef ENABLE_BOOT_TESTS
/* Test seams (slm_ffi_test.h). Written under g_gpu_dispatch_lock. */
static uint32_t g_test_launches;        /* launches asked for */
static uint32_t g_test_fail_launches;   /* the next ones fail, unsubmitted */
static bool g_test_ring_stuck;          /* PBDMA left entries unread */

void slm_gpu_launch_test_arm(uint32_t kind, uint32_t throwaways, uint32_t fail_next,
                             bool ring_stuck)
{
    irq_flags_t irq = dispatch_lock_take();
    g_throwaways_pending[kind] = throwaways;
    g_test_launches = 0u;
    g_test_fail_launches = fail_next;
    g_test_ring_stuck = ring_stuck;
    dispatch_lock_release(irq);
}

uint32_t slm_gpu_launch_test_count(void)
{
    irq_flags_t irq = dispatch_lock_take();
    uint32_t n = g_test_launches;
    dispatch_lock_release(irq);
    return n;
}
#endif

static int launch_once_locked(struct ga10b_bringup *b)
{
#ifdef ENABLE_BOOT_TESTS
    g_test_launches++;
    if (g_test_fail_launches > 0u) {
        g_test_fail_launches--;
        return -1;
    }
#endif
    return ga10b_bringup_launch_kernel(b);
}

/* May this dispatch submit? A probe may not while PBDMA has not read all
 * that was queued before: the channel is still stopped, so the probe has
 * its answer without a 2 s poll, and automatic probes can never pile up
 * until they overwrite unread GPFIFO entries (#1870). With the breaker
 * closed at most GPU_DISPATCH_BREAKER_THRESHOLD dispatches can go unread,
 * far less than the ring holds. */
static bool probe_may_submit_locked(void)
{
    if (g_breaker.mode != GPU_BREAKER_HALF_OPEN) return true;
#ifdef ENABLE_BOOT_TESTS
    if (g_test_ring_stuck) return false;
#endif
    return ga10b_bringup_gpfifo_unread() == 0u;
}

/* Launch the installed pipeline for a user, after any throwaway launches
 * still owed. Every GPU launch of the pipeline dispatches goes through
 * here, inside a dispatch the breaker admitted, and the first failure
 * ends it: a throwaway that failed stays owed. The input must be staged
 * already; the launches all read it. Caller holds g_gpu_dispatch_lock and
 * has run ensure_bringup. */
static int launch_warmed_locked(uint32_t kind)
{
    struct ga10b_bringup *b = &g_bringups[kind];
    if (!probe_may_submit_locked()) return -1;
    while (g_throwaways_pending[kind] > 0u) {
        uint64_t t0 = slm_get_time_ns();
        int rc = launch_once_locked(b);
        if (g_throwaways_pending[kind] == GPU_FIRST_INSTALL_THROWAWAYS) {
            uint64_t dt = slm_get_time_ns() - t0;
            atomic_store_explicit(&g_bringup_warmup_ns[kind], dt, memory_order_relaxed);
            atomic_store_explicit(&g_bringup_unreported_ns[kind], dt, memory_order_relaxed);
        }
        if (rc < 0) return rc;
        g_throwaways_pending[kind]--;
    }
    return launch_once_locked(b);
}

/* ---- Generic kind-parameterized GPU dispatch FFI ----
 *
 * The functions below take `kind` as the first argument and route
 * through the per-kind cache in `g_bringups[]`. The kind-named
 * shims (slm_gpu_run_mnist, slm_gpu_run_sched_inference, etc.)
 * stay below as 1-line wrappers for backward compatibility with
 * existing Lua / Rust callers; new model integrations should
 * call the generic functions directly with the kind constant. */

int slm_gpu_install_handoff(struct ga10b_bringup *b,
                            const struct ga10b_channel_handoff *h)
{
    /* Validate (and log a rejection) before taking the lock: UART
     * output under the IRQs-off dispatch lock is what #1037 removed. */
    if (!b || !h || ga10b_validate_handoff(h) < 0) {
        uart_puts("[gpu] install_handoff: invalid handoff\n");
        return -1;
    }
    irq_flags_t irq;
    if (!dispatch_lock_acquire(&irq)) return -1;
    int rc = ga10b_bringup_install_handoff(b, h);
    dispatch_lock_release(irq);
    return rc;
}

/* ---- GPU program (#475): see g_prog_flight ---- */

int slm_gpu_prog_submit(uint64_t gp_entry, const volatile void *end_slot, uint32_t end_payload,
                        uint32_t timeout_ms)
{
    irq_flags_t irq;
    if (!dispatch_lock_acquire(&irq)) return -1;
    int rc = ga10b_bringup_submit_gp_entry(gp_entry);
    if (rc == 0) {
        g_prog_end_slot = (const volatile uint32_t *)end_slot;
        g_prog_end_payload = end_payload;
        gpu_chan_flight_start(&g_chan,
                              slm_get_time_ns() + (uint64_t)timeout_ms * 1000000ull);
    }
    dispatch_lock_release(irq);
    return rc;
}

void slm_gpu_prog_finished(void)
{
    irq_flags_t irq = dispatch_lock_take();
    gpu_chan_flight_end(&g_chan);
    dispatch_lock_release(irq);
}

int slm_gpu_prog_l2_evict(void)
{
    irq_flags_t irq;
    if (!dispatch_lock_acquire(&irq)) return -1;
    int rc = ga10b_l2_evict_sysmem();
    dispatch_lock_release(irq);
    return rc;
}

void slm_gpu_prog_dump_fault(void)
{
    /* Prints for a while, so not under the IRQs-off lock. A timed-out
     * channel has nothing else that it can do. */
    ga10b_bringup_dump_fault_state("slm-prog");
}

/* ---- Channel recovery (#1171): see slm_gpu_channel_recover ---- */

static struct slm_gpu_recovery_rec g_rec_log[SLM_GPU_RECOVERY_LOG];
static uint32_t g_rec_count;
static uint32_t g_rec_running;

uint32_t slm_gpu_channel_mode(void)
{
    return __atomic_load_n(&g_chan.mode, __ATOMIC_RELAXED);
}

uint32_t slm_gpu_channel_epoch(void)
{
    return __atomic_load_n(&g_chan.epoch, __ATOMIC_RELAXED);
}

uint32_t slm_gpu_recovery_count(void)
{
    return __atomic_load_n(&g_rec_count, __ATOMIC_ACQUIRE);
}

int slm_gpu_recovery_get(uint32_t i, struct slm_gpu_recovery_rec *out)
{
    uint32_t n = slm_gpu_recovery_count();
    if (!out || i >= n || n - i > SLM_GPU_RECOVERY_LOG) return -1;
    *out = g_rec_log[i % SLM_GPU_RECOVERY_LOG];
    return 0;
}

int slm_gpu_channel_recover(uint32_t why, uint64_t t_timeout_ns)
{
    if (ga10b_cold_progress() < GA10B_COLD_CHANNEL) return -2;
    /* One recovery at a time; a second caller finds the channel down. */
    if (__atomic_exchange_n(&g_rec_running, 1u, __ATOMIC_ACQUIRE) != 0u) return -1;
    uint64_t t0 = slm_get_time_ns();
    irq_flags_t irq = dispatch_lock_take();
    bool mine = gpu_chan_recover_begin(&g_chan);
    dispatch_lock_release(irq);
    if (!mine) {
        __atomic_store_n(&g_rec_running, 0u, __ATOMIC_RELEASE);
        return -1;
    }
    /* Every dispatcher now sees DOWN, and none is inside the lock: each
     * runs its whole dispatch under it. The hardware is ours. */
    struct ga10b_cold_recovery r;
    int level = why == SLM_GPU_RECOVER_MANUAL_L2 ? 2 : why == SLM_GPU_RECOVER_MANUAL_L1 ? 1 : 0;
    int rc = ga10b_cold_recover(level, &r);

    irq = dispatch_lock_take();
    if (rc == 0) {
        /* RAMFC/USERD restarted the GPFIFO at 0 (ga10b_cold_recover
         * reset the active handoff's cursor), and the GR context is a
         * fresh golden copy: give each kind its warmup again. */
        for (uint32_t k = 0; k < GA10B_PIPELINE_KIND_COUNT; k++) {
            g_cold_warmed[k] = false;
            g_bringups[k].state = GA10B_BRINGUP_INIT;
        }
    }
    gpu_chan_recover_end(&g_chan, rc == 0);
    uint32_t epoch = g_chan.epoch;
    dispatch_lock_release(irq);
    uint64_t t1 = slm_get_time_ns();

    uint32_t i = g_rec_count;
    struct slm_gpu_recovery_rec *e = &g_rec_log[i % SLM_GPU_RECOVERY_LOG];
    memset(e, 0, sizeof(*e));
    e->epoch = epoch;
    e->why = why;
    e->rc = rc;
    e->level = r.level;
    e->l1_rc = r.l1_rc;
    e->l2_rc = r.l2_rc;
    e->latched = r.latched;
    e->probe_failed = r.probe_failed;
    e->t_timeout_ns = t_timeout_ns ? t_timeout_ns : t0;
    e->t_begin_ns = t0;
    e->t_end_ns = t1;
    e->chram = r.chram;
    e->chram_after = r.chram_after;
    e->eng_status0 = r.eng_status0;
    e->pbdma_status = r.pbdma_status;
    e->pbdma_intr0 = r.pbdma_intr0;
    e->gr_status = r.gr_status;
    e->gr_intr = r.gr_intr;
    e->gr_exception = r.gr_exception;
    e->fecs_mb0 = r.fecs_mb0;
    e->fecs_mb6 = r.fecs_mb6;
    e->fault_status = r.fault_status;
    e->fault_info = r.fault_info;
    e->fault_addr_lo = r.fault_addr_lo;
    e->opts = ga10b_cold_recover_get_opts();
    e->eng_status_fail = r.eng_status_fail;
    e->pbdma_status_fail = r.pbdma_status_fail;
    e->gr_status_fail = r.gr_status_fail;
    e->fecs_mb0_fail = r.fecs_mb0_fail;
    e->fecs_mb6_fail = r.fecs_mb6_fail;
    e->fecs_ctx_fail = r.fecs_ctx_fail;
    __atomic_store_n(&g_rec_count, i + 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rec_running, 0u, __ATOMIC_RELEASE);

    if (rc == 0) slm_gpu_dispatch_breaker_reset();
    uart_printf("[gpu] channel %s: level %d (L1 %d, L2 %d), %llu us after the failure "
                "(recovery %llu us), epoch %u; CHRAM 0x%08x->0x%08x GR_STATUS 0x%08x "
                "GR_INTR 0x%08x EXC 0x%08x FECS mb0 0x%08x mb6 0x%08x MMU fault 0x%08x/0x%08x "
                "PBDMA intr 0x%08x; clock gating: %u rewritten, %u differ\n",
                rc == 0 ? "recovered" : "DEAD (GPU consumers stay on the CPU)", r.level,
                r.l1_rc, r.l2_rc,
                (unsigned long long)((t1 - e->t_timeout_ns) / 1000u),
                (unsigned long long)((t1 - t0) / 1000u), (unsigned)epoch, (unsigned)r.chram,
                (unsigned)r.chram_after, (unsigned)r.gr_status, (unsigned)r.gr_intr,
                (unsigned)r.gr_exception, (unsigned)r.fecs_mb0, (unsigned)r.fecs_mb6,
                (unsigned)r.fault_status, (unsigned)r.fault_info, (unsigned)r.pbdma_intr0,
                (unsigned)r.cg_written, (unsigned)r.cg_differ);
    return rc == 0 ? 0 : -1;
}

int slm_gpu_call_locked(int (*fn)(void *), void *arg)
{
    if (!fn) return -1;
    irq_flags_t irq;
    if (!dispatch_lock_acquire(&irq)) return SLM_GPU_ERR_CHANNEL_DOWN;
    int rc = fn(arg);
    dispatch_lock_release(irq);
    return rc;
}

/* slm_gpu_run's dispatch. Caller holds the lock. */
static int slm_gpu_launch_locked(uint32_t kind, void *output, size_t output_cap)
{
    int rc = ensure_bringup(kind);
    if (rc < 0) return rc;
    rc = launch_warmed_locked(kind);
    if (rc < 0) return rc;
    int n = ga10b_bringup_read_pipeline_output(&g_bringups[kind], output, output_cap);
    return n < 0 ? -1 : 0;
}

int slm_gpu_run(uint32_t kind, void *output, size_t output_cap)
{
    if (!output) return -1;
    if (!pipeline_kind_ok(kind)) return SLM_GPU_ERR_NO_PIPELINE;
    if (!breaker_admits()) return -1;

    irq_flags_t irq;
    int lock_rc = pipeline_lock_acquire(&irq);
    if (lock_rc != 0) return lock_rc;
    int rc = -1;
    struct breaker_report brk = { 0 };
    if (breaker_enter_locked()) {
        rc = slm_gpu_launch_locked(kind, output, output_cap);
        brk = breaker_leave_locked(rc);
    }
    dispatch_lock_release(irq);
    report_quiet_bringup(kind);
    breaker_print(&brk);
    return rc;
}

int slm_gpu_set_input(uint32_t kind, const void *bytes, size_t cap)
{
    /* NULL `bytes` falls through to ga10b_bringup_set_input, which
     * returns -3 — preserves the error mapping (-1 no input buffer,
     * -2 cap too large, -3 bad arg) callers depend on.
     *
     * This launches nothing on the GPU, so no result goes to the breaker
     * (see g_breaker) and the hint is enough: it saves the lock and the
     * copy when the slm_gpu_run that follows would be refused. When a
     * probe is due the call goes through and leaves the probe to that
     * slm_gpu_run. */
    if (!pipeline_kind_ok(kind)) return SLM_GPU_ERR_NO_PIPELINE;
    if (!breaker_admits()) return -1;
    irq_flags_t irq;
    int lock_rc = pipeline_lock_acquire(&irq);
    if (lock_rc != 0) return lock_rc;
    int rc = ensure_bringup(kind);
    if (rc == 0) {
        int n = ga10b_bringup_set_input(&g_bringups[kind], bytes, cap);
        rc = n < 0 ? n : 0;
    }
    dispatch_lock_release(irq);
    return rc;
}

int slm_gpu_set_input_fill(uint32_t kind, uint32_t value_bits,
                           uint32_t n_floats)
{
    /* The checks as in slm_gpu_set_input. */
    if (!pipeline_kind_ok(kind)) return SLM_GPU_ERR_NO_PIPELINE;
    if (!breaker_admits()) return -1;
    irq_flags_t irq;
    int lock_rc = pipeline_lock_acquire(&irq);
    if (lock_rc != 0) return lock_rc;
    int rc = ensure_bringup(kind);
    if (rc == 0) {
        int n = ga10b_bringup_set_input_fill(&g_bringups[kind], value_bits,
                                              n_floats);
        rc = n < 0 ? n : 0;
    }
    dispatch_lock_release(irq);
    return rc;
}

/* Inner dispatch sequence shared by the blocking + try-lock entry
 * points. Caller must already hold `g_gpu_dispatch_lock` IRQ-off.
 * Returns 0 on success, negative on failure. */
static int slm_gpu_dispatch_locked(uint32_t kind,
                                    const void *input, size_t input_cap,
                                    void *output, size_t output_cap)
{
    int rc = ensure_bringup(kind);
    if (rc < 0) return rc;

    struct ga10b_bringup *b = &g_bringups[kind];
    int n = ga10b_bringup_set_input(b, input, input_cap);
    /* -2 = input larger than the handoff's input buffer: the caller
     * sized the request for a bigger pipeline than the producer
     * staged (e.g. a #1020 eviction batch against a --batch 1
     * producer). Nothing touched the GPU, so it gets its own code,
     * which the breaker ignores. */
    if (n == -2) return SLM_GPU_ERR_INPUT_TOO_LARGE;
    /* The other error here is a pipeline with no usable input buffer
     * (`input` is not NULL): not the GPU's fault either. */
    if (n < 0) return SLM_GPU_ERR_NO_PIPELINE;

    rc = launch_warmed_locked(kind);
    if (rc < 0) return rc;

    n = ga10b_bringup_read_pipeline_output(b, output, output_cap);
    return n < 0 ? -1 : 0;
}

/* All-in-one set_input + launch + read under a single lock
 * acquisition. Used by callers that produce input bytes
 * synchronously and want output in the same call (e.g.
 * sched-MLP's `assign_cpu` path, where holding the lock across
 * the whole sequence prevents a concurrent dispatcher from
 * overwriting g_handoff between set_input and launch). */
int slm_gpu_run_with_input(uint32_t kind,
                           const void *input, size_t input_cap,
                           void *output, size_t output_cap)
{
    if (!input || !output) return -1;
    if (!pipeline_kind_ok(kind)) return SLM_GPU_ERR_NO_PIPELINE;
    if (!breaker_admits()) return -1;

    irq_flags_t irq;
    int lock_rc = pipeline_lock_acquire(&irq);
    if (lock_rc != 0) return lock_rc;
    int rc = -1;
    struct breaker_report brk = { 0 };
    if (breaker_enter_locked()) {
        rc = slm_gpu_dispatch_locked(kind, input, input_cap,
                                      output, output_cap);
        brk = breaker_leave_locked(rc);
    }
    dispatch_lock_release(irq);
    report_quiet_bringup(kind);
    breaker_print(&brk);
    return rc;
}

/* Try-lock variant of slm_gpu_run_with_input (#651).
 *
 * Identical body to slm_gpu_run_with_input but uses spin_trylock
 * instead of spin_lock_irqsave: if g_gpu_dispatch_lock is held by
 * another CPU, return -1 immediately so the caller can fall through
 * to its own fallback (CPU NEON for the sched-MLP path) rather than
 * burn IRQ-off time spinning on a long-running dispatch.
 *
 * Designed for the sched-MLP hot path where any latency in
 * `assign_cpu` directly translates to scheduler stall. Not suitable
 * for callers that need the GPU result to actually drive the
 * decision (those want the blocking variant). Returns -1 on:
 *   - lock contention (try-lock failed),
 *   - any other error path that the blocking variant returns -1 for.
 * The caller cannot distinguish the two; both should silently fall
 * back to CPU. SLM_GPU_ERR_NO_PIPELINE and SLM_GPU_ERR_INPUT_TOO_LARGE
 * are passed through.
 *
 * This path may run the breaker's probe: with only the scheduler using
 * the GPU, nothing else would ever close it. On a GPU that is still hung
 * that costs one more failed dispatch (a 2 s poll) per back-off, which
 * grows to 10 minutes. */
static int slm_gpu_try_run_with_input(uint32_t kind,
                                       const void *input, size_t input_cap,
                                       void *output, size_t output_cap)
{
    if (!input || !output) return -1;
    if (!breaker_admits()) return -1;

    irq_flags_t irq = irq_save();
    if (!spin_trylock(&g_gpu_dispatch_lock)) {
        irq_restore(irq);
        /* Lock contention is admission-control rejection, not a
         * dispatch failure — don't feed the consecutive-failure
         * breaker counter (it would trip on legitimate burst
         * traffic). */
        return -1;
    }
    /* A program in flight is the same thing: this dispatch would spin
     * with IRQs off until the program ended. A channel that is down
     * takes the fallback too. */
    /* LOCKDEP: the caller may have IRQs masked, so a report of prints
     * made under the lock waits for the next blocking release
     * (lockdep_gpu_uart_releasing_keep). */
    lockdep_gpu_uart_acquired();
    if (chan_gate_locked() != GPU_CHAN_GO) {
        lockdep_gpu_uart_releasing_keep();
        spin_unlock(&g_gpu_dispatch_lock);
        irq_restore(irq);
        return -1;
    }

    int rc = -1;
    struct breaker_report brk = { 0 };
    if (breaker_enter_locked()) {
        rc = slm_gpu_dispatch_locked(kind, input, input_cap,
                                      output, output_cap);
        brk = breaker_leave_locked(rc);
    }
    lockdep_gpu_uart_releasing_keep();
    spin_unlock(&g_gpu_dispatch_lock);
    irq_restore(irq);
    /* No report_quiet_bringup here: the try-lock callers print it
     * themselves, after their own timing, so a UART line isn't
     * billed to the dispatch it describes. A breaker line is printed
     * here: it follows a failure, which isn't timed, or a probe that
     * closed the breaker, whose one sample it lengthens. */
    breaker_print(&brk);
    return rc;
}

/* Add one steady-state dispatch time to a count/total/min/max set
 * (the eviction and sched timing above). Callers run after the
 * dispatch lock is released, so two back-to-back successes could
 * overlap here; the 50 ms windows make that rare. The sums are
 * atomic adds; a lost min/max update only blurs that one extreme. */
static void dispatch_time_sample(_Atomic uint64_t *count,
                                 _Atomic uint64_t *total_ns,
                                 _Atomic uint64_t *min_ns,
                                 _Atomic uint64_t *max_ns, uint64_t dt)
{
    uint64_t n = atomic_fetch_add_explicit(count, 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(total_ns, dt, memory_order_relaxed);
    if (n == 0u || dt < atomic_load_explicit(min_ns, memory_order_relaxed)) {
        atomic_store_explicit(min_ns, dt, memory_order_relaxed);
    }
    if (dt > atomic_load_explicit(max_ns, memory_order_relaxed)) {
        atomic_store_explicit(max_ns, dt, memory_order_relaxed);
    }
}

/* ---- Kind-named shims (backward compatibility) ----
 *
 * Existing Lua bindings (l_gpu_run_mnist, l_gpu_set_mnist_input)
 * and Rust FFI callers (kernel_ffi::gpu_run_mnist) still call the
 * MNIST-named entry points. These thin wrappers preserve those
 * symbols. New model integrations should use the generic
 * slm_gpu_run / slm_gpu_set_input / slm_gpu_run_with_input
 * functions directly with the appropriate kind constant.
 *
 * Output-size constants below are derived from the model:
 *   MNIST:     10 fp32 logits = 40 bytes
 *   SCHED_MLP: 42 fp32 logits = 168 bytes (AI_SCHED_N_ACTIONS=42) */

int slm_gpu_run_mnist(void *logits_bytes_out)
{
    if (mnist_missing_lately()) return SLM_GPU_ERR_NO_PIPELINE;
    return mnist_note_rc(slm_gpu_run(GA10B_PIPELINE_KIND_MNIST, logits_bytes_out, 40u));
}

int slm_gpu_set_mnist_input(const void *bytes, size_t cap)
{
    if (mnist_missing_lately()) return SLM_GPU_ERR_NO_PIPELINE;
    return mnist_note_rc(slm_gpu_set_input(GA10B_PIPELINE_KIND_MNIST, bytes, cap));
}

int slm_gpu_set_mnist_input_fill(uint32_t value_bits, uint32_t n_floats)
{
    if (mnist_missing_lately()) return SLM_GPU_ERR_NO_PIPELINE;
    return mnist_note_rc(slm_gpu_set_input_fill(GA10B_PIPELINE_KIND_MNIST,
                                                value_bits, n_floats));
}

int slm_gpu_run_sched_inference(const void *state_bytes,
                                 size_t state_bytes_len,
                                 void *logits_bytes_out)
{
    /* #651 admission control. Two layers between the per-CPU
     * `assign_cpu` hot path and the IRQ-off dispatch:
     *
     *   1. Rate limiter — peek at the system-wide last-dispatch
     *      timestamp; if we're inside the RATE_LIMIT_NS window from
     *      the previous successful dispatch, return immediately.
     *   2. Try-lock — even within the window, if another CPU is
     *      currently dispatching, return immediately rather than
     *      spin IRQ-off behind it.
     *
     * Either rejection path returns -1; `ai_mlp_forward_logits` already
     * silently falls back to CPU NEON for negative rc. */
    atomic_fetch_add_explicit(&g_sched_gpu_attempts, 1u,
                              memory_order_relaxed);
    uint64_t now = slm_get_time_ns();
    uint64_t last = atomic_load_explicit(&g_sched_dispatch_last_ns,
                                          memory_order_relaxed);
    if (sched_dispatch_within_rate_limit(now, last)) {
        atomic_fetch_add_explicit(&g_sched_gpu_rate_limited, 1u,
                                  memory_order_relaxed);
        return -1;
    }

    uint64_t t0 = slm_get_time_ns();
    int rc = slm_gpu_try_run_with_input(GA10B_PIPELINE_KIND_SCHED_MLP,
                                         state_bytes, state_bytes_len,
                                         logits_bytes_out, 168u);
    uint64_t dt = slm_get_time_ns() - t0;
    report_quiet_bringup(GA10B_PIPELINE_KIND_SCHED_MLP);
    if (rc == 0) {
        static atomic_bool first_timed;
        atomic_fetch_add_explicit(&g_sched_gpu_ok, 1u, memory_order_relaxed);
        if (!atomic_exchange_explicit(&first_timed, true,
                                      memory_order_relaxed)) {
            atomic_store_explicit(&g_sched_gpu_time_first_ns, dt,
                                  memory_order_relaxed);
        } else {
            dispatch_time_sample(&g_sched_gpu_time_count,
                                 &g_sched_gpu_time_total_ns,
                                 &g_sched_gpu_time_min_ns,
                                 &g_sched_gpu_time_max_ns, dt);
        }
    }
    if (dispatch_starts_window(rc)) {
        /* Update timestamp on a successful dispatch, or when there is
         * no pipeline to dispatch (see dispatch_starts_window). Failed
         * dispatches (-1 from try-lock contention or downstream rc)
         * leave the window open so the next caller can attempt a
         * fresh dispatch instead of waiting out the rate limit on
         * stale state. Race-tolerant: two CPUs may both dispatch in
         * the same window because the peek above is non-atomic, but
         * the try-lock serialises them so only one actually runs the
         * GPU; the other gets -1 from try-lock and never reaches
         * here. The store is `relaxed` because it publishes nothing
         * other than itself (the timestamp is a scalar, no other
         * state synchronises through it) and the only reader is the
         * `relaxed` load above. */
        atomic_store_explicit(&g_sched_dispatch_last_ns,
                              slm_get_time_ns(),
                              memory_order_relaxed);
    }
    return rc;
}

int slm_gpu_run_eviction_batch(const float *features, size_t n_rows,
                               float *scores_out)
{
    /* Identical admission-control shape as the sched path
     * (rate limit → try-lock → dispatch → conditional timestamp
     * update), differing only in the per-policy atomic
     * timestamp and the rate-limit constant. See
     * slm_gpu_run_sched_inference above for the full rationale.
     *
     * One call scores a whole `select_victim` candidate set (#1020):
     * `n_rows` rows of SLM_EVICTION_FEATURE_DIM fp32 features in,
     * `n_rows` fp32 scores out. The producer's staged batch size is
     * the handoff's input_buf_size; a larger request fails inside
     * set_input with SLM_GPU_ERR_INPUT_TOO_LARGE before any GPU work,
     * and is counted as `oversize`. */
    if (!features || !scores_out || n_rows == 0u ||
        n_rows > SLM_EVICTION_BATCH_MAX_ROWS) {
        return -1;
    }
    atomic_fetch_add_explicit(&g_eviction_gpu_attempts, 1u,
                              memory_order_relaxed);
    uint64_t now = slm_get_time_ns();
    uint64_t last = atomic_load_explicit(&g_eviction_dispatch_last_ns,
                                          memory_order_relaxed);
    if (eviction_dispatch_within_rate_limit(now, last)) {
        atomic_fetch_add_explicit(&g_eviction_gpu_rate_limited, 1u,
                                  memory_order_relaxed);
        return -1;
    }

    /* Bounded by SLM_EVICTION_BATCH_MAX_ROWS above: at most
     * 4096 × 27 × 4 = 432 KB, no overflow. */
    size_t in_bytes  = n_rows * SLM_EVICTION_FEATURE_DIM * sizeof(float);
    size_t out_bytes = n_rows * sizeof(float);
    uint64_t t0 = slm_get_time_ns();
    int rc = slm_gpu_try_run_with_input(GA10B_PIPELINE_KIND_EVICTION_QNET,
                                         features, in_bytes,
                                         scores_out, out_bytes);
    uint64_t dt = slm_get_time_ns() - t0;
    report_quiet_bringup(GA10B_PIPELINE_KIND_EVICTION_QNET);
    if (rc == SLM_GPU_ERR_INPUT_TOO_LARGE) {
        atomic_fetch_add_explicit(&g_eviction_gpu_oversize, 1u,
                                  memory_order_relaxed);
        return rc;
    }
    if (dispatch_starts_window(rc)) {
        atomic_store_explicit(&g_eviction_dispatch_last_ns,
                              slm_get_time_ns(),
                              memory_order_relaxed);
    }
    if (rc == 0) {
        /* One-shot log on the first GPU-served decision so a serial
         * capture shows the fastpath actually engaged (otherwise a
         * silent CPU fallback is indistinguishable from success).
         * Printed after try_run returns, i.e. outside the dispatch
         * lock. The counters above carry the ongoing cadence; the
         * latch is once-per-boot and not cleared by the stats reset. */
        static atomic_bool logged;
        atomic_fetch_add_explicit(&g_eviction_gpu_ok, 1u,
                                  memory_order_relaxed);
        if (!atomic_exchange_explicit(&logged, true,
                                      memory_order_relaxed)) {
            atomic_store_explicit(&g_eviction_gpu_time_first_ns, dt,
                                  memory_order_relaxed);
            uint64_t warm_ns =
                atomic_load_explicit(&g_bringup_warmup_ns[GA10B_PIPELINE_KIND_EVICTION_QNET],
                                     memory_order_relaxed);
            uart_printf("[INFO] eviction GPU fastpath dispatching "
                        "(kind=EVICTION_QNET, %lu rows, first dispatch "
                        "%lu us incl. bring-up: warmup %lu us)\n",
                        (unsigned long)n_rows,
                        (unsigned long)(dt / 1000u),
                        (unsigned long)(warm_ns / 1000u));
        } else {
            dispatch_time_sample(&g_eviction_gpu_time_count,
                                 &g_eviction_gpu_time_total_ns,
                                 &g_eviction_gpu_time_min_ns,
                                 &g_eviction_gpu_time_max_ns, dt);
            atomic_fetch_add_explicit(&g_eviction_gpu_time_rows_total, n_rows,
                                      memory_order_relaxed);
        }
    }
    return rc;
}
#else
int slm_gpu_run(uint32_t kind, void *output, size_t output_cap)
{
    (void)kind; (void)output; (void)output_cap;
    return -1;
}
int slm_gpu_set_input(uint32_t kind, const void *bytes, size_t cap)
{
    (void)kind; (void)bytes; (void)cap;
    return -1;
}
int slm_gpu_set_input_fill(uint32_t kind, uint32_t value_bits,
                           uint32_t n_floats)
{
    (void)kind; (void)value_bits; (void)n_floats;
    return -1;
}
int slm_gpu_run_with_input(uint32_t kind,
                           const void *input, size_t input_cap,
                           void *output, size_t output_cap)
{
    (void)kind; (void)input; (void)input_cap;
    (void)output; (void)output_cap;
    return -1;
}
int slm_gpu_run_mnist(void *logits_bytes_out)
{
    (void)logits_bytes_out;
    return -1;
}
int slm_gpu_set_mnist_input(const void *bytes, size_t cap)
{
    (void)bytes; (void)cap;
    return -1;
}
int slm_gpu_set_mnist_input_fill(uint32_t value_bits, uint32_t n_floats)
{
    (void)value_bits; (void)n_floats;
    return -1;
}
int slm_gpu_run_sched_inference(const void *state_bytes,
                                 size_t state_bytes_len,
                                 void *logits_bytes_out)
{
    (void)state_bytes; (void)state_bytes_len; (void)logits_bytes_out;
    /* Counted with no GPU, as on the eviction stub, so the counters
     * are observable on QEMU; every attempt is a fallback. */
    atomic_fetch_add_explicit(&g_sched_gpu_attempts, 1u,
                              memory_order_relaxed);
    return -1;
}
int slm_gpu_run_eviction_batch(const float *features, size_t n_rows,
                               float *scores_out)
{
    if (!features || !scores_out || n_rows == 0u ||
        n_rows > SLM_EVICTION_BATCH_MAX_ROWS) {
        return -1;
    }
    /* Count the attempt even with no GPU so the toggle-matrix tests
     * can observe routing on QEMU; every attempt is a fallback. */
    atomic_fetch_add_explicit(&g_eviction_gpu_attempts, 1u,
                              memory_order_relaxed);
    return -1;
}
/* No cold channel off Jetson: nothing to recover (#1171). */
int slm_gpu_channel_recover(uint32_t why, uint64_t t_timeout_ns)
{
    (void)why; (void)t_timeout_ns;
    return -2;
}
uint32_t slm_gpu_recovery_count(void) { return 0; }
int slm_gpu_recovery_get(uint32_t i, struct slm_gpu_recovery_rec *out)
{
    (void)i; (void)out;
    return -1;
}
uint32_t slm_gpu_channel_mode(void) { return 0; }
uint32_t slm_gpu_channel_epoch(void) { return 0; }
#endif

/*
 * FP-free argmax over fp32 bit patterns. The kernel target compiles
 * with -mgeneral-regs-only on AArch64, which forbids floating-point
 * comparisons in C. So we work on the fp32 bit patterns directly:
 *
 *   - sign bit is at bit 31 (1 = negative)
 *   - if both operands have the same sign:
 *       positive : larger magnitude → larger bits → use unsigned >
 *       negative : larger magnitude → larger bits → "more negative",
 *                   so larger value is the smaller-bits one
 *   - if signs differ, the positive one is larger
 *
 * This handles +0/-0 (both compare equal because IEEE 754 +0.0 has
 * bit pattern 0x00000000 and -0.0 has 0x80000000 — the algorithm
 * picks the one with positive sign, matching `> -0.0 == true` for
 * any positive value). NaN handling is undefined — none of the GPU
 * paths we wire here can produce NaN given non-NaN inputs.
 */
int slm_fp32_argmax(const void *logits_bytes, uint32_t n_logits)
{
    if (!logits_bytes || n_logits == 0u) return -1;
    const uint8_t *p = (const uint8_t *)logits_bytes;
    uint32_t best_bits;
    __builtin_memcpy(&best_bits, p, 4);
    int best_idx = 0;
    for (uint32_t i = 1u; i < n_logits; i++) {
        uint32_t cur_bits;
        __builtin_memcpy(&cur_bits, p + i * 4u, 4);

        uint32_t cur_neg  = (cur_bits  >> 31) & 1u;
        uint32_t best_neg = (best_bits >> 31) & 1u;

        int cur_is_larger;
        if (cur_neg != best_neg) {
            /* Different signs: positive wins. */
            cur_is_larger = !cur_neg;
        } else if (cur_neg) {
            /* Both negative: smaller bit pattern is less negative. */
            cur_is_larger = (cur_bits < best_bits);
        } else {
            /* Both non-negative: larger bit pattern is larger value. */
            cur_is_larger = (cur_bits > best_bits);
        }
        if (cur_is_larger) {
            best_bits = cur_bits;
            best_idx = (int)i;
        }
    }
    return best_idx;
}

/*
 * Test Support
 */

/* Static test queue for FFI tests */
static struct msg_queue *ffi_test_queue = (void *)0;

uint32_t slm_ffi_get_test_queue(void)
{
    /* Create test queue on first call */
    if (!ffi_test_queue) {
        ffi_test_queue = msg_queue_create(8, 64);  /* 8 slots, 64 bytes each */
        if (!ffi_test_queue) {
            return 0;
        }
    }
    return ffi_test_queue->id;
}

/*
 * IRQ Control
 */

uint64_t slm_irq_save(void)
{
    return (uint64_t)irq_save();
}

void slm_irq_restore(uint64_t flags)
{
    irq_restore((irq_flags_t)flags);
}

/*
 * SLM-runtime → operator-library dispatch (#714 §B.3)
 *
 * The Rust-side OperatorLibraryBackend in
 * runtime/src/inference/gpu_slm.rs calls these per-op shims to fire
 * a SASS dispatch through the cold GPU channel. Each shim:
 *
 *   1. Validates the operator-library SASS pool and scratch are
 *      staged (oplib_pool, attached to the cold channel by oplib_cold.c).
 *   2. Validates per-op size constraints fit in a 64 KB scratch slot.
 *   3. Copies CPU-side input data into the matching GPU scratch slot
 *      (mapped in the channel's VM, so the GPU can read it); issues
 *      cache_clean_range so the CPU's writes drain to PoC.
 *   4. Calls slm_oplib_dispatch() with the staged scratch GPU VAs.
 *   5. cache_invalidate_range on the output slot, then memcpy GPU
 *      output back to the CPU-side caller buffer.
 *
 * Returns 0 on success, -1 on any failure (no handoff, size cap,
 * dispatch error). On failure the caller treats it as
 * BackendError::NotAvailable and falls back to the CPU NEON path.
 *
 * Per-call overhead (1536-wide RMSNORM): ~5-10 µs cache + memcpy
 * round-trip plus ~30-50 µs GPU dispatch latency. Net loss vs CPU
 * NEON for cheap ops; the framework wins for matmul-shaped ops once
 * those are wired (Q4K_DOT, GQA_ATTN).
 */

#ifdef PLATFORM_JETSON_ORIN_NANO

/* Per-op dispatch counters — #764 acceptance + ongoing diagnostic.
 *
 * Each `slm_runtime_dispatch_<op>_simt` increments `g_dispatch_attempts`
 * on entry and `g_dispatch_ok` only on the success path. The
 * difference is the per-op silent-fallback rate, which the shell's
 * `slm gpu` verb surfaces alongside the tier table. Without these,
 * "is the GPU dispatch path actually running?" was answerable only by
 * sprinkling uart_printf instrumentation through the FFI on every
 * investigation.
 *
 * Counters are unsigned 64-bit so a long-running session can't wrap
 * — at 1k dispatches/s a u32 wraps in ~50 days, u64 in ~500M years.
 * Relaxed ordering: counters are observed by a single shell reader
 * after the inference completes; we don't need synchronization with
 * the dispatch hot path. */
static _Atomic uint64_t g_op_dispatch_attempts[SLM_GPU_OP_COUNT];
static _Atomic uint64_t g_op_dispatch_ok[SLM_GPU_OP_COUNT];

static inline void op_dispatch_record_attempt(uint32_t op_kind)
{
    if (op_kind < SLM_GPU_OP_COUNT) {
        atomic_fetch_add_explicit(&g_op_dispatch_attempts[op_kind], 1u,
                                  memory_order_relaxed);
    }
}

static inline void op_dispatch_record_ok(uint32_t op_kind)
{
    if (op_kind < SLM_GPU_OP_COUNT) {
        atomic_fetch_add_explicit(&g_op_dispatch_ok[op_kind], 1u,
                                  memory_order_relaxed);
    }
}

void slm_runtime_dispatch_stats(uint32_t op_kind,
                                 uint64_t *out_attempts,
                                 uint64_t *out_ok)
{
    if (out_attempts) {
        *out_attempts = (op_kind < SLM_GPU_OP_COUNT)
            ? atomic_load_explicit(&g_op_dispatch_attempts[op_kind],
                                    memory_order_relaxed)
            : 0u;
    }
    if (out_ok) {
        *out_ok = (op_kind < SLM_GPU_OP_COUNT)
            ? atomic_load_explicit(&g_op_dispatch_ok[op_kind],
                                    memory_order_relaxed)
            : 0u;
    }
}

void slm_runtime_dispatch_stats_reset(void)
{
    for (uint32_t i = 0; i < SLM_GPU_OP_COUNT; i++) {
        atomic_store_explicit(&g_op_dispatch_attempts[i], 0u,
                              memory_order_relaxed);
        atomic_store_explicit(&g_op_dispatch_ok[i], 0u,
                              memory_order_relaxed);
    }
}

/* #832: resolve the (phys, gpu_va) base addresses the W-series
 * dispatch FFIs use to compute their per-call scratch slots.
 *
 * The source is the oplib_pool self-allocated scratch:
 * `oplib_pool_stage_to_gpu` allocates a 256 KB contiguous PMM buffer
 * (larger when the SASS spans more than one slot), maps it into the
 * cold channel's VM, and exposes the scratch base via
 * `oplib_pool_scratch_base`. (A helper-published shader region in the
 * kexec handoff was the other source; it went with Jetson kexec boot,
 * #1252.)
 *
 * Returns 0 on success or -1 if there is no scratch (the operator
 * library was never staged, or staging failed). Callers translate -1
 * into a dispatch FFI -1 return, which forward.rs's hybrid wrappers
 * turn into CPU fallback. */
static int slm_ffi_resolve_scratch_base(uint64_t *out_phys,
                                         uint64_t *out_gva)
{
    /* oplib_pool_scratch_base includes the scratch offset of a pool
     * whose SASS spans more than one slot (#1092). */
    return oplib_pool_scratch_base(out_phys, out_gva);
}

/* Read `bytes` from operator-library scratch slot 0-2 as the GPU left it
 * in DRAM, for `nvgpu cold race` to tell a wrong result apart (#1186):
 * inputs overwritten by another writer, an output the CPU copy missed,
 * or a kernel that computed a wrong value from the right inputs. Takes
 * the dispatch lock like a dispatch; the L2 was evicted by the last one. */
int slm_runtime_oplib_scratch_read(uint32_t slot, void *dst, uint32_t bytes)
{
    static const uint64_t off[3] = { OPLIB_POOL_OFF_SCRATCH0, OPLIB_POOL_OFF_SCRATCH1,
                                     OPLIB_POOL_OFF_SCRATCH2 };
    if (slot > 2u || dst == NULL || bytes == 0u || bytes > OPLIB_POOL_SLOT_BYTES) return -1;
    irq_flags_t irq;
    if (!dispatch_lock_acquire(&irq)) return SLM_GPU_ERR_CHANNEL_DOWN;
    uint64_t base_phys = 0;
    uint64_t base_gva = 0;
    if (slm_ffi_resolve_scratch_base(&base_phys, &base_gva) < 0) {
        dispatch_lock_release(irq);
        return -1;
    }
    void *src = (void *)(uintptr_t)(base_phys + off[slot]);
    cache_invalidate_range(src, (size_t)((bytes + 4095u) & ~4095u));
    memcpy(dst, src, bytes);
    dispatch_lock_release(irq);
    return 0;
}

int slm_runtime_dispatch_rmsnorm_simt(const void *x_cpu_in,
                                       const void *gamma_cpu_in,
                                       void *out_cpu_out,
                                       uint32_t n_rows,
                                       uint32_t n,
                                       uint32_t eps_bits)
{
    if (x_cpu_in == NULL || gamma_cpu_in == NULL || out_cpu_out == NULL) {
        return -1;
    }
    if (n_rows == 0 || n == 0) {
        return -1;
    }

    /* Sizes: x is [n_rows × n] FP16, gamma is [n] FP16, out is
     * [n_rows × n] FP16. Cap each at the 64 KB slot ceiling.
     * Validated outside the lock so the caller takes the early-exit
     * path on shape errors without paying the IRQ-off cost. */
    uint64_t x_bytes     = (uint64_t)n_rows * n * 2u;
    uint64_t gamma_bytes = (uint64_t)n * 2u;
    uint64_t out_bytes   = x_bytes;
    if (x_bytes > OPLIB_POOL_SLOT_BYTES ||
        gamma_bytes > OPLIB_POOL_SLOT_BYTES ||
        out_bytes > OPLIB_POOL_SLOT_BYTES) {
        return -1;
    }

    /* All arg/shape validation passed — count this as a real dispatch
     * attempt. Anything that returns -1 from here onward (handoff
     * unavailable, dispatch failure) is silent fallback that the
     * `slm gpu` shell verb surfaces as `attempts > ok`. Recorded
     * BEFORE the lock acquire so a hot path with contention doesn't
     * skew the count toward unfairly-stalled callers. */
    op_dispatch_record_attempt(SLM_GPU_OP_RMSNORM);

    /* Serialize against the older `slm_gpu_*` FFI (which uses the
     * same lock) and against any other concurrent caller of this
     * shim — e.g. slm-runner's task pulling /slm/prompt messages
     * while the shell user dispatches a smoke verb on a different
     * task. Both ultimately mutate the shared GPU channel
     * (pushbuffer / semaphore / QMD pool) through `g_nvgpu_b` +
     * `g_handoff`; without the lock the channel-state mutations
     * race. The lock is cleared on every return path. */
    irq_flags_t irq;
    if (!dispatch_lock_acquire(&irq)) return SLM_GPU_ERR_CHANNEL_DOWN;   /* CPU (#1171) */

    /* #832: the scratch slots of oplib_pool's self-allocated pool
     * (slm_ffi_resolve_scratch_base). */
    uint64_t base_phys = 0;
    uint64_t base_gva  = 0;
    if (slm_ffi_resolve_scratch_base(&base_phys, &base_gva) < 0) {
        dispatch_lock_release(irq);
        return -1;
    }
    struct ga10b_bringup *b = ga10b_bringup_state();
    if (b == NULL) {
        dispatch_lock_release(irq);
        return -1;
    }

    /* Scratch addresses: same slot layout as the smoke verb. */
    uint64_t in_phys  = base_phys + OPLIB_POOL_OFF_SCRATCH0;
    uint64_t in_va    = base_gva  + OPLIB_POOL_OFF_SCRATCH0;
    uint64_t gam_phys = base_phys + OPLIB_POOL_OFF_SCRATCH1;
    uint64_t gam_va   = base_gva  + OPLIB_POOL_OFF_SCRATCH1;
    uint64_t out_phys = base_phys + OPLIB_POOL_OFF_SCRATCH2;
    uint64_t out_va   = base_gva  + OPLIB_POOL_OFF_SCRATCH2;

    /* Stage CPU input + gamma into GPU scratch. Jetson's 1:1
     * phys/virt mapping for DRAM lets the kernel-side phys pointer
     * be dereferenced as a regular C pointer. */
    memcpy((void *)(uintptr_t)in_phys,  x_cpu_in,     (size_t)x_bytes);
    memcpy((void *)(uintptr_t)gam_phys, gamma_cpu_in, (size_t)gamma_bytes);
    cache_clean_range((void *)(uintptr_t)in_phys,
                      (size_t)((x_bytes + 4095u) & ~4095ull));
    cache_clean_range((void *)(uintptr_t)gam_phys,
                      (size_t)((gamma_bytes + 4095u) & ~4095ull));

    /* Build dispatcher args + fire. */
    struct operator_dispatch_args args = {
        .op_kind = SLM_GPU_OP_RMSNORM,
        .u.rmsnorm = {
            .x_gpu_va     = in_va,
            .gamma_gpu_va = gam_va,
            .out_gpu_va   = out_va,
            .n_rows       = n_rows,
            .n            = n,
            .eps_bits     = eps_bits,
        },
    };
    int rc = slm_oplib_dispatch(b, SLM_GPU_OP_RMSNORM,
                                 SLM_GPU_TIER_SIMT,
                                 SLM_GPU_DTYPE_FP16,
                                 &args);
    if (rc < 0) {
        dispatch_lock_release(irq);
        return rc;
    }

    /* Pull GPU output back into the CPU caller's buffer. */
    cache_invalidate_range((void *)(uintptr_t)out_phys,
                           (size_t)((out_bytes + 4095u) & ~4095ull));
    memcpy(out_cpu_out, (void *)(uintptr_t)out_phys, (size_t)out_bytes);

    dispatch_lock_release(irq);
    op_dispatch_record_ok(SLM_GPU_OP_RMSNORM);
    return 0;
}

/* W7: dispatch SWIGLU on (gate, up) → out element-wise. Per-call
 * staging mirrors RMSNORM/Q4K_DOT: gate → SCRATCH0, up → SCRATCH1,
 * out → SCRATCH2 then memcpy back. */
int slm_runtime_dispatch_swiglu_simt(const void *gate_cpu_in,
                                      const void *up_cpu_in,
                                      void *out_cpu_out,
                                      uint32_t n)
{
    if (gate_cpu_in == NULL || up_cpu_in == NULL || out_cpu_out == NULL ||
        n == 0) {
        return -1;
    }
    uint64_t bytes = (uint64_t)n * 2u;
    if (bytes > OPLIB_POOL_SLOT_BYTES) {
        return -1;
    }

    op_dispatch_record_attempt(SLM_GPU_OP_SWIGLU);
    irq_flags_t irq;
    if (!dispatch_lock_acquire(&irq)) return SLM_GPU_ERR_CHANNEL_DOWN;   /* CPU (#1171) */

    uint64_t base_phys = 0;
    uint64_t base_gva  = 0;
    if (slm_ffi_resolve_scratch_base(&base_phys, &base_gva) < 0) {
        dispatch_lock_release(irq);
        return -1;
    }
    struct ga10b_bringup *b = ga10b_bringup_state();
    if (b == NULL) {
        dispatch_lock_release(irq);
        return -1;
    }

    uint64_t gate_phys = base_phys + OPLIB_POOL_OFF_SCRATCH0;
    uint64_t gate_va   = base_gva  + OPLIB_POOL_OFF_SCRATCH0;
    uint64_t up_phys   = base_phys + OPLIB_POOL_OFF_SCRATCH1;
    uint64_t up_va     = base_gva  + OPLIB_POOL_OFF_SCRATCH1;
    uint64_t out_phys  = base_phys + OPLIB_POOL_OFF_SCRATCH2;
    uint64_t out_va    = base_gva  + OPLIB_POOL_OFF_SCRATCH2;

    memcpy((void *)(uintptr_t)gate_phys, gate_cpu_in, (size_t)bytes);
    memcpy((void *)(uintptr_t)up_phys,   up_cpu_in,   (size_t)bytes);
    cache_clean_range((void *)(uintptr_t)gate_phys,
                      (size_t)((bytes + 4095u) & ~4095ull));
    cache_clean_range((void *)(uintptr_t)up_phys,
                      (size_t)((bytes + 4095u) & ~4095ull));

    struct operator_dispatch_args args = {
        .op_kind = SLM_GPU_OP_SWIGLU,
        .u.swiglu = {
            .gate_gpu_va = gate_va,
            .up_gpu_va   = up_va,
            .out_gpu_va  = out_va,
            .n           = n,
        },
    };
    int rc = slm_oplib_dispatch(b, SLM_GPU_OP_SWIGLU,
                                 SLM_GPU_TIER_SIMT,
                                 SLM_GPU_DTYPE_FP16,
                                 &args);
    if (rc < 0) {
        dispatch_lock_release(irq);
        return rc;
    }

    cache_invalidate_range((void *)(uintptr_t)out_phys,
                           (size_t)((bytes + 4095u) & ~4095ull));
    memcpy(out_cpu_out, (void *)(uintptr_t)out_phys, (size_t)bytes);

    dispatch_lock_release(irq);
    op_dispatch_record_ok(SLM_GPU_OP_SWIGLU);
    return 0;
}

/* W6: dispatch GQA_ATTN with per-call staging of Q/K/V into
 * SCRATCH0/1/2; out shares SCRATCH0 at a sub-page offset (matches
 * the existing GQA smoke verb's slot layout). seq_len is capped
 * by the K/V scratch-slot footprint. */
int slm_runtime_dispatch_gqa_attn_simt(const void *q_cpu_in,
                                        const void *k_cpu_in,
                                        const void *v_cpu_in,
                                        void *out_cpu_out,
                                        uint32_t n_head_q,
                                        uint32_t n_head_kv,
                                        uint32_t head_dim,
                                        uint32_t seq_len)
{
    if (q_cpu_in == NULL || k_cpu_in == NULL || v_cpu_in == NULL ||
        out_cpu_out == NULL ||
        n_head_q == 0 || n_head_kv == 0 || head_dim == 0 || seq_len == 0) {
        return -1;
    }
    if ((n_head_q % n_head_kv) != 0) {
        return -1;
    }
    uint64_t q_bytes   = (uint64_t)n_head_q  * head_dim * 2u;
    uint64_t kv_bytes  = (uint64_t)seq_len   * n_head_kv * head_dim * 2u;
    uint64_t out_bytes = q_bytes;
    /* Q + out share SCRATCH0; the sub-page offset for `out` lands
     * at SCRATCH0 + 0x1000, so Q must fit in the first 0x1000
     * bytes of the slot. n_head_q*head_dim*2 ≤ 0x1000 means
     * n_head_q*head_dim ≤ 2048 — Qwen2.5-1.5B's 16 q-heads × 128
     * head_dim = 2048 fits exactly; SmolLM2's 9 × 64 = 576 fits
     * comfortably. */
    if (q_bytes > 0x1000ull || kv_bytes > OPLIB_POOL_SLOT_BYTES ||
        out_bytes > 0x1000ull) {
        return -1;
    }

    op_dispatch_record_attempt(SLM_GPU_OP_GQA_ATTN);
    irq_flags_t irq;
    if (!dispatch_lock_acquire(&irq)) return SLM_GPU_ERR_CHANNEL_DOWN;   /* CPU (#1171) */

    uint64_t base_phys = 0;
    uint64_t base_gva  = 0;
    if (slm_ffi_resolve_scratch_base(&base_phys, &base_gva) < 0) {
        dispatch_lock_release(irq);
        return -1;
    }
    struct ga10b_bringup *b = ga10b_bringup_state();
    if (b == NULL) {
        dispatch_lock_release(irq);
        return -1;
    }

    uint64_t q_phys   = base_phys + OPLIB_POOL_OFF_SCRATCH0;
    uint64_t q_va     = base_gva  + OPLIB_POOL_OFF_SCRATCH0;
    uint64_t k_phys   = base_phys + OPLIB_POOL_OFF_SCRATCH1;
    uint64_t k_va     = base_gva  + OPLIB_POOL_OFF_SCRATCH1;
    uint64_t v_phys   = base_phys + OPLIB_POOL_OFF_SCRATCH2;
    uint64_t v_va     = base_gva  + OPLIB_POOL_OFF_SCRATCH2;
    /* out lives in SCRATCH0's second 4 KB sub-page. */
    uint64_t out_phys = base_phys + OPLIB_POOL_OFF_SCRATCH0 + 0x1000ull;
    uint64_t out_va   = base_gva  + OPLIB_POOL_OFF_SCRATCH0 + 0x1000ull;

    memcpy((void *)(uintptr_t)q_phys, q_cpu_in, (size_t)q_bytes);
    memcpy((void *)(uintptr_t)k_phys, k_cpu_in, (size_t)kv_bytes);
    memcpy((void *)(uintptr_t)v_phys, v_cpu_in, (size_t)kv_bytes);
    cache_clean_range((void *)(uintptr_t)q_phys, 4096u);
    cache_clean_range((void *)(uintptr_t)k_phys,
                      (size_t)((kv_bytes + 4095u) & ~4095ull));
    cache_clean_range((void *)(uintptr_t)v_phys,
                      (size_t)((kv_bytes + 4095u) & ~4095ull));

    struct operator_dispatch_args args = {
        .op_kind = SLM_GPU_OP_GQA_ATTN,
        .u.gqa_attn = {
            .q_gpu_va   = q_va,
            .k_gpu_va   = k_va,
            .v_gpu_va   = v_va,
            .out_gpu_va = out_va,
            .n_head_q   = n_head_q,
            .n_head_kv  = n_head_kv,
            .head_dim   = head_dim,
            .seq_len    = seq_len,
        },
    };
    int rc = slm_oplib_dispatch(b, SLM_GPU_OP_GQA_ATTN,
                                 SLM_GPU_TIER_SIMT,
                                 SLM_GPU_DTYPE_FP16,
                                 &args);
    if (rc < 0) {
        dispatch_lock_release(irq);
        return rc;
    }

    cache_invalidate_range((void *)(uintptr_t)out_phys, 4096u);
    memcpy(out_cpu_out, (void *)(uintptr_t)out_phys, (size_t)out_bytes);

    dispatch_lock_release(irq);
    op_dispatch_record_ok(SLM_GPU_OP_GQA_ATTN);
    return 0;
}

/* W5: dispatch Q4K_DOT against a GPU-resident weight matrix.
 * Per-call activation staging: x → SCRATCH0, dispatch with
 * (scratch_x_va, weights_gpu_va, scratch_out_va), pull FP32 out.
 * Uses two scratch slots (SCRATCH0 for x_in, SCRATCH1 for out). */
int slm_runtime_dispatch_q4k_dot_simt(const void *x_cpu_in,
                                       uint64_t weights_gpu_va,
                                       uint64_t weights_size_bytes,
                                       void *out_cpu_out,
                                       uint32_t k,
                                       uint32_t n)
{
    if (x_cpu_in == NULL || out_cpu_out == NULL || weights_gpu_va == 0 ||
        k == 0 || n == 0 || (k & 255u) != 0) {
        return -1;
    }
    uint64_t x_bytes   = (uint64_t)k * 2u;        /* FP16 */
    uint64_t out_bytes = (uint64_t)n * 4u;        /* FP32 */
    if (x_bytes > OPLIB_POOL_SLOT_BYTES || out_bytes > OPLIB_POOL_SLOT_BYTES) {
        return -1;
    }
    /* Sanity: weights_size_bytes is informational; require it covers
     * at least one Q4_K row (144 bytes) when supplied. */
    if (weights_size_bytes != 0 && weights_size_bytes < 144u) {
        return -1;
    }

    op_dispatch_record_attempt(SLM_GPU_OP_Q4K_DOT);
    irq_flags_t irq;
    if (!dispatch_lock_acquire(&irq)) return SLM_GPU_ERR_CHANNEL_DOWN;   /* CPU (#1171) */

    uint64_t base_phys = 0;
    uint64_t base_gva  = 0;
    if (slm_ffi_resolve_scratch_base(&base_phys, &base_gva) < 0) {
        dispatch_lock_release(irq);
        return -1;
    }
    struct ga10b_bringup *b = ga10b_bringup_state();
    if (b == NULL) {
        dispatch_lock_release(irq);
        return -1;
    }

    uint64_t x_phys   = base_phys + OPLIB_POOL_OFF_SCRATCH0;
    uint64_t x_va     = base_gva  + OPLIB_POOL_OFF_SCRATCH0;
    uint64_t out_phys = base_phys + OPLIB_POOL_OFF_SCRATCH1;
    uint64_t out_va   = base_gva  + OPLIB_POOL_OFF_SCRATCH1;

    memcpy((void *)(uintptr_t)x_phys, x_cpu_in, (size_t)x_bytes);
    cache_clean_range((void *)(uintptr_t)x_phys,
                      (size_t)((x_bytes + 4095u) & ~4095ull));

    struct operator_dispatch_args args = {
        .op_kind = SLM_GPU_OP_Q4K_DOT,
        .u.q4k_dot = {
            .x_gpu_va       = x_va,
            .weights_gpu_va = weights_gpu_va,
            .out_gpu_va     = out_va,
            .k              = k,
            .n              = n,
        },
    };
    int rc = slm_oplib_dispatch(b, SLM_GPU_OP_Q4K_DOT,
                                 SLM_GPU_TIER_SIMT,
                                 SLM_GPU_DTYPE_FP16,
                                 &args);
    if (rc < 0) {
        dispatch_lock_release(irq);
        return rc;
    }

    cache_invalidate_range((void *)(uintptr_t)out_phys,
                           (size_t)((out_bytes + 4095u) & ~4095ull));
    memcpy(out_cpu_out, (void *)(uintptr_t)out_phys, (size_t)out_bytes);

    dispatch_lock_release(irq);
    op_dispatch_record_ok(SLM_GPU_OP_Q4K_DOT);
    return 0;
}

/* W4: dispatch EMBEDDING against a GPU-resident table. The table's
 * gpu_va comes from `gpu_tensor_map`; output is written to a
 * scratch slot, then memcpy'd back to the caller's CPU buffer. */
int slm_runtime_dispatch_embedding_simt(uint64_t table_gpu_va,
                                         uint64_t table_size_bytes,
                                         uint32_t token_id,
                                         void *out_cpu_out,
                                         uint32_t embedding_length,
                                         uint32_t table_row_bytes)
{
    if (out_cpu_out == NULL || table_gpu_va == 0 ||
        embedding_length == 0 || table_row_bytes == 0) {
        return -1;
    }
    /* table_size_bytes is informational; pin a sanity range. */
    if (table_size_bytes != 0 &&
        table_size_bytes < (uint64_t)table_row_bytes) {
        return -1;
    }
    uint64_t out_bytes = (uint64_t)embedding_length * 2u;
    if (out_bytes > OPLIB_POOL_SLOT_BYTES) {
        return -1;
    }

    op_dispatch_record_attempt(SLM_GPU_OP_EMBEDDING);
    irq_flags_t irq;
    if (!dispatch_lock_acquire(&irq)) return SLM_GPU_ERR_CHANNEL_DOWN;   /* CPU (#1171) */

    uint64_t base_phys = 0;
    uint64_t base_gva  = 0;
    if (slm_ffi_resolve_scratch_base(&base_phys, &base_gva) < 0) {
        dispatch_lock_release(irq);
        return -1;
    }
    struct ga10b_bringup *b = ga10b_bringup_state();
    if (b == NULL) {
        dispatch_lock_release(irq);
        return -1;
    }

    /* Output slot in the existing scratch carve-out. SCRATCH0 has
     * worked for every smoke verb; reuse it. */
    uint64_t out_phys = base_phys + OPLIB_POOL_OFF_SCRATCH0;
    uint64_t out_va   = base_gva  + OPLIB_POOL_OFF_SCRATCH0;

    struct operator_dispatch_args args = {
        .op_kind = SLM_GPU_OP_EMBEDDING,
        .u.embedding = {
            .table_gpu_va     = table_gpu_va,
            .out_gpu_va       = out_va,
            .token_id         = token_id,
            .embedding_length = embedding_length,
            .table_row_bytes  = table_row_bytes,
        },
    };
    int rc = slm_oplib_dispatch(b, SLM_GPU_OP_EMBEDDING,
                                 SLM_GPU_TIER_SIMT,
                                 SLM_GPU_DTYPE_FP16,
                                 &args);
    if (rc < 0) {
        dispatch_lock_release(irq);
        return rc;
    }

    cache_invalidate_range((void *)(uintptr_t)out_phys,
                           (size_t)((out_bytes + 4095u) & ~4095ull));
    memcpy(out_cpu_out, (void *)(uintptr_t)out_phys, (size_t)out_bytes);

    dispatch_lock_release(irq);
    op_dispatch_record_ok(SLM_GPU_OP_EMBEDDING);
    return 0;
}

#else  /* !PLATFORM_JETSON_ORIN_NANO */

int slm_runtime_oplib_scratch_read(uint32_t slot, void *dst, uint32_t bytes)
{
    (void)slot;
    (void)dst;
    (void)bytes;
    return -1;
}

int slm_runtime_dispatch_rmsnorm_simt(const void *x_cpu_in,
                                       const void *gamma_cpu_in,
                                       void *out_cpu_out,
                                       uint32_t n_rows,
                                       uint32_t n,
                                       uint32_t eps_bits)
{
    (void)x_cpu_in;
    (void)gamma_cpu_in;
    (void)out_cpu_out;
    (void)n_rows;
    (void)n;
    (void)eps_bits;
    /* Non-Jetson: no GA10B GMMU, no operator library staging. */
    return -1;
}

int slm_runtime_dispatch_embedding_simt(uint64_t table_gpu_va,
                                         uint64_t table_size_bytes,
                                         uint32_t token_id,
                                         void *out_cpu_out,
                                         uint32_t embedding_length,
                                         uint32_t table_row_bytes)
{
    (void)table_gpu_va; (void)table_size_bytes;
    (void)token_id; (void)out_cpu_out;
    (void)embedding_length; (void)table_row_bytes;
    return -1;
}

int slm_runtime_dispatch_q4k_dot_simt(const void *x_cpu_in,
                                       uint64_t weights_gpu_va,
                                       uint64_t weights_size_bytes,
                                       void *out_cpu_out,
                                       uint32_t k,
                                       uint32_t n)
{
    (void)x_cpu_in; (void)weights_gpu_va; (void)weights_size_bytes;
    (void)out_cpu_out; (void)k; (void)n;
    return -1;
}

int slm_runtime_dispatch_gqa_attn_simt(const void *q_cpu_in,
                                        const void *k_cpu_in,
                                        const void *v_cpu_in,
                                        void *out_cpu_out,
                                        uint32_t n_head_q,
                                        uint32_t n_head_kv,
                                        uint32_t head_dim,
                                        uint32_t seq_len)
{
    (void)q_cpu_in; (void)k_cpu_in; (void)v_cpu_in; (void)out_cpu_out;
    (void)n_head_q; (void)n_head_kv; (void)head_dim; (void)seq_len;
    return -1;
}

int slm_runtime_dispatch_swiglu_simt(const void *gate_cpu_in,
                                      const void *up_cpu_in,
                                      void *out_cpu_out,
                                      uint32_t n)
{
    (void)gate_cpu_in; (void)up_cpu_in; (void)out_cpu_out; (void)n;
    return -1;
}

void slm_runtime_dispatch_stats(uint32_t op_kind,
                                 uint64_t *out_attempts,
                                 uint64_t *out_ok)
{
    (void)op_kind;
    if (out_attempts) { *out_attempts = 0; }
    if (out_ok) { *out_ok = 0; }
}

void slm_runtime_dispatch_stats_reset(void) { }

#endif /* PLATFORM_JETSON_ORIN_NANO */

#if defined(PLATFORM_JETSON_ORIN_NANO) || defined(ENABLE_BOOT_TESTS)
/* The dispatch lock for the weights pool. Test kernels also build the
 * staging code where there is no GPU channel (#1556); the lock alone
 * guards it there. */
static bool weights_lock_acquire(irq_flags_t *irq)
{
#ifdef PLATFORM_JETSON_ORIN_NANO
    return dispatch_lock_acquire(irq);
#else
    *irq = dispatch_lock_take();
    return true;
#endif
}

/* W2: stage CPU weight bytes into the cold channel's GPU weights
 * pool. See oplib_weights_pool.h for the staging mechanism. The lock guards
 * the (alloc, stage) pair so a concurrent dispatch can't run mid-stage and
 * observe a half-populated tensor — both `oplib_weights_pool_alloc`
 * (changes the allocation table) and `oplib_weights_pool_stage` (writes
 * the pool's chunks) need protection. */
int slm_runtime_stage_weight(const void *cpu_bytes,
                              uint64_t len,
                              uint64_t *out_gpu_va)
{
    if (cpu_bytes == NULL || len == 0 || out_gpu_va == NULL) {
        return -1;
    }

    irq_flags_t irq;
    if (!weights_lock_acquire(&irq)) return SLM_GPU_ERR_CHANNEL_DOWN;   /* CPU (#1171) */

    uint64_t gva = oplib_weights_pool_alloc((size_t)len, 0);
    if (gva == 0) {
        dispatch_lock_release(irq);
        return -1;
    }
    int rc = oplib_weights_pool_stage(gva, cpu_bytes, (size_t)len);
    if (rc != 0) {
        (void)oplib_weights_pool_free(gva, (size_t)len);   /* just allocated */
        dispatch_lock_release(irq);
        return rc;
    }
    *out_gpu_va = gva;
    dispatch_lock_release(irq);
    return 0;
}

/* Give a staged tensor's space back (`slm unload`, #1556). A dispatch runs
 * from submit to completion or timeout under the lock, so no dispatch that
 * still counts is reading the tensor here (one that timed out: see
 * oplib_weights_pool_free). Takes the plain lock, not the channel gate: this touches no GPU
 * state, and an unload while the channel is down must still free. */
int slm_runtime_release_weight(uint64_t gpu_va, uint64_t len)
{
    irq_flags_t irq = dispatch_lock_take();
    int rc = oplib_weights_pool_free(gpu_va, (size_t)len);
    dispatch_lock_release(irq);
    return rc;
}

#else

int slm_runtime_stage_weight(const void *cpu_bytes,
                              uint64_t len,
                              uint64_t *out_gpu_va)
{
    (void)cpu_bytes;
    (void)len;
    (void)out_gpu_va;
    return -1;
}

int slm_runtime_release_weight(uint64_t gpu_va, uint64_t len)
{
    (void)gpu_va;
    (void)len;
    return -1;
}

#endif /* PLATFORM_JETSON_ORIN_NANO || ENABLE_BOOT_TESTS */
