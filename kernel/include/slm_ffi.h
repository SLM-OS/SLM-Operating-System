/*
 * slm_ffi.h - FFI declarations for Rust runtime
 *
 * These functions provide a stable C ABI for the Rust runtime to call.
 * All functions use simple types that are FFI-safe.
 */

#ifndef SLM_FFI_H
#define SLM_FFI_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "config.h"   /* MODEL_MEM_WEIGHT_MB / MODEL_MEM_WORKSPACE_MB defaults */

/*
 * ==========================================================================
 * Error Codes (shared between C and Rust)
 * ==========================================================================
 */

#define SLM_OK              0
#define SLM_ERR_NOMEM      -1
#define SLM_ERR_INVALID    -2
#define SLM_ERR_BUSY       -3
#define SLM_ERR_TIMEOUT    -4

/*
 * ==========================================================================
 * Memory Management
 * ==========================================================================
 */

/*
 * Allocate contiguous physical pages.
 *
 * @count: Number of 4KB pages to allocate
 * Returns: Physical address of first page, or 0 on failure
 */
void *slm_alloc_pages(size_t count);

/*
 * Free contiguous physical pages.
 *
 * @addr: Physical address of first page
 * @count: Number of pages to free
 */
void slm_free_pages(void *addr, size_t count);
#if defined(ENABLE_BOOT_TESTS)
/* Count the slm_free_pages() calls for exactly `count` pages from now on: a
 * model's pages, told apart from what other tasks free meanwhile. */
void slm_watch_frees_for_test(size_t count);
uint32_t slm_watched_frees_for_test(void);
#endif

/*
 * Map a region into the kernel virtual address space.
 *
 * @virt: Virtual address (must be 2MB aligned)
 * @phys: Physical address (must be 2MB aligned)
 * @size: Size in bytes (rounded up to 2MB)
 * @flags: VMM_FLAG_* values
 * Returns: SLM_OK on success, negative error code on failure
 */
int slm_map_region(uint64_t virt, uint64_t phys, uint64_t size, uint32_t flags);

/*
 * Unmap a region from the kernel virtual address space.
 *
 * @virt: Virtual address (must be 2MB aligned)
 * @size: Size in bytes (rounded up to 2MB)
 * Returns: SLM_OK on success, negative error code on failure
 */
int slm_unmap_region(uint64_t virt, uint64_t size);

/*
 * ==========================================================================
 * Debug Output
 * ==========================================================================
 */

/*
 * Print a string to the UART console.
 *
 * @s: Null-terminated string
 */
void slm_print(const char *s);

/*
 * ==========================================================================
 * Timing
 * ==========================================================================
 */

/*
 * Get current time in nanoseconds since boot.
 * Returns: Nanoseconds elapsed since boot
 */
uint64_t slm_get_time_ns(void);

/*
 * Pure helper: convert a tick count and timer frequency to nanoseconds
 * without overflowing for realistic uptimes. Split-multiply form of
 * `ticks * 1e9 / freq`; see the implementation comment for bounds.
 * Primarily exported so unit tests can drive synthetic tick values
 * past the x86-64 ~5 s overflow boundary (#171).
 */
uint64_t slm_time_ticks_to_ns(uint64_t ticks, uint64_t freq);

/*
 * Storage pread for the Rust weight-cache (eviction E2E harness, #979).
 *
 * Reads up to `len` bytes from `path` at byte `offset` into `dst`.
 * Wraps vfs_read_path so the runtime's reload-on-miss path can pull a
 * weight block from storage on a residency miss.
 *
 * @path:   Absolute, null-terminated VFS path
 * @offset: Byte offset within the file
 * @dst:    Destination buffer (>= len bytes)
 * @len:    Maximum bytes to read (must be > 0)
 * Returns: Bytes read (>= 0), or -1 on bad args / lookup / read failure.
 */
int slm_vfs_pread(const char *path, uint64_t offset, void *dst, size_t len);

/*
 * Sleep the current task for the given number of milliseconds.
 *
 * @ms: Sleep duration in milliseconds (0 returns immediately)
 */
void slm_sleep_ms(uint32_t ms);

/*
 * ==========================================================================
 * GPU Cache Coherency
 * ==========================================================================
 */

/*
 * Flush CPU caches for a memory region so GPU sees latest data.
 * Called before GPU reads CPU-written data (DC CVAC).
 *
 * @addr: Virtual address of region
 * @size: Size in bytes
 */
void slm_gpu_sync_for_device(void *addr, size_t size);

/*
 * Invalidate CPU caches for a memory region so CPU sees GPU-written data.
 * Called after GPU writes, before CPU reads (DC IVAC).
 *
 * @addr: Virtual address of region
 * @size: Size in bytes
 */
void slm_gpu_sync_for_cpu(void *addr, size_t size);

/*
 * ==========================================================================
 * Task Management
 * ==========================================================================
 */

/* Task entry function type (for Rust) */
typedef void (*slm_task_entry_t)(void *arg);

/*
 * Create a new kernel task.
 *
 * @name: Null-terminated task name
 * @entry: Entry point function
 * @arg: Argument passed to entry function
 * Returns: Task ID (non-zero) on success, 0 on failure
 */
uint32_t slm_task_create(const char *name, slm_task_entry_t entry, void *arg);

/*
 * Set task priority.
 *
 * @task_id: Task ID (from slm_task_create)
 * @priority: Priority level (0-7, higher = more important)
 * Returns: SLM_OK on success, SLM_ERR_INVALID if task not found
 */
int slm_task_set_priority(uint32_t task_id, uint8_t priority);

/*
 * Set task deadline.
 *
 * @task_id: Task ID (from slm_task_create)
 * @deadline_ns: Absolute deadline in nanoseconds (0 = no deadline)
 * Returns: SLM_OK on success, SLM_ERR_INVALID if task not found
 */
int slm_task_set_deadline(uint32_t task_id, uint64_t deadline_ns);

/*
 * Get the current task's ID.
 *
 * Returns: Task ID of the currently running task, or 0 if no task is running.
 */
uint32_t slm_task_current(void);

/*
 * The current task's ID, or UINT32_MAX if this CPU has no current task
 * (its scheduler has not started). A running task never has ID 0 (idle
 * tasks have ordinary IDs; see slm_task_current_is_idle). Rust lockdep
 * (runtime/src/sync.rs) uses it to skip only early boot (#1104).
 */
uint32_t slm_task_current_or_none(void);

/* is_idle_task(task_current()); false with no current task. */
bool slm_task_current_is_idle(void);

/*
 * True when the current task is a non-idle task that runs with IRQs
 * masked by design: task_entry_trampoline left it masked because
 * task_entry_unmasks_irq() was false on the CPU it started on (Pi 5 /
 * Jetson secondaries without SECONDARY_PREEMPT, e.g. JETSON_HW_TICK=OFF).
 * The flag stays with the task wherever it later runs. Rust RtLock counts
 * such a task as IRQs on for lock_yielding and lockdep (#1104).
 */
bool slm_task_runs_masked(void);

/* SLM_DEFAULT_THREADS (config.h): the threads of a session that was opened
 * without rust_slm_session_configure(). */
uint32_t slm_default_threads(void);

/*
 * ==========================================================================
 * IPC - Message Queues
 * ==========================================================================
 */

/*
 * Send a message to a queue.
 *
 * @queue_id: Queue identifier
 * @msg: Pointer to message data
 * @msg_size: Size of message in bytes
 * @timeout_ms: 0 = non-blocking, -1 = wait forever, >0 = timeout in ms
 * Returns: SLM_OK on success, negative error code on failure
 */
int slm_msg_send(uint32_t queue_id, const void *msg, size_t msg_size, int timeout_ms);

/*
 * Receive a message from a queue.
 *
 * @queue_id: Queue identifier
 * @msg: Buffer to receive message
 * @msg_size: Size of buffer in bytes
 * @timeout_ms: 0 = non-blocking, -1 = wait forever, >0 = timeout in ms
 * Returns: SLM_OK on success, negative error code on failure
 */
int slm_msg_recv(uint32_t queue_id, void *msg, size_t msg_size, int timeout_ms);

/*
 * ==========================================================================
 * Rust Runtime Initialization (called from C)
 * ==========================================================================
 */

/*
 * Initialize Rust runtime heap.
 * Called by C kernel during boot.
 *
 * @heap_start: Pointer to heap memory
 * @heap_size: Size of heap in bytes
 */
extern void rust_heap_init(void *heap_start, size_t heap_size);

/*
 * Return the heap size (bytes) passed to the most recent
 * rust_heap_init. 0 means rust_heap_init has not been called yet.
 * Used by kernel/tests/test_model_mem_smoke.c to assert that the
 * per-platform RUST_HEAP_MB knob was honored end-to-end.
 */
extern size_t rust_heap_size_bytes(void);

/*
 * Currently-allocated bytes inside the Rust heap (sum of in-use
 * blocks). Used by `cmd_mem` to print heap pressure during
 * inference. Briefly takes the allocator's spinlock; safe from any
 * kernel context that doesn't already hold it.
 */
extern size_t rust_heap_used_bytes(void);

/*
 * Currently-free bytes inside the Rust heap. See
 * rust_heap_used_bytes for locking semantics.
 */
extern size_t rust_heap_free_bytes(void);

/*
 * Longest Rust heap lock section since boot (or the last reset), in ns.
 * Every heap operation holds the lock with IRQs masked (#1435), so this
 * is the heap's IRQs-off cost. kind 0 = alloc, 1 = dealloc, 2 = number
 * of heap operations counted (not ns). reset != 0 clears all three after
 * the read. Printed by `mem`; 0 before rust_heap_init. Recorded only
 * when rust_heap_section_stats_enabled() returns 1 (the runtime's
 * heap_stats feature: boot-test kernels, `make kernel HEAP_STATS=ON`);
 * otherwise always 0, and the allocator reads no clock.
 */
extern uint64_t rust_heap_section_max_ns(uint32_t kind, uint32_t reset);
extern uint32_t rust_heap_section_stats_enabled(void);

/*
 * Initialize Rust runtime.
 * Called by C kernel during boot.
 * Returns: 42 on success (magic number for verification)
 */
extern int rust_init(void);

/*
 * Print hello message from Rust.
 * For testing FFI integration.
 */
extern void rust_hello(void);

/*
 * Trigger a Rust panic for testing.
 * Verifies the Rust panic handler correctly calls C panic.
 * WARNING: This function does not return!
 */
extern void rust_test_panic(void);

/*
 * Validate FFI type sizes and alignments.
 * Called internally by rust_init().
 * Returns: 0 on success, non-zero error code on failure.
 */
extern int rust_ffi_validate(void);

/*
 * Run Rust FFI integration tests.
 * Tests all FFI functions from the Rust side.
 * Returns: Number of test failures (0 = all passed).
 */
extern int rust_run_tests(void);

/*
 * Initialize model memory pools.
 *
 * `weight_mb` and `workspace_mb` are megabyte sizes for the two pools.
 * Both must be multiples of 2 (each pool block is 2 MB); the Rust
 * allocator rejects misaligned values with -1. Per-platform defaults
 * live in <config.h> as MODEL_MEM_WEIGHT_MB / MODEL_MEM_WORKSPACE_MB
 * — call sites should pass those constants rather than hard-coding.
 *
 * Returns: 0 on success, -1 on failure (alignment error or PMM out
 * of memory).
 */
extern int rust_model_mem_init(uint32_t weight_mb, uint32_t workspace_mb);

/*
 * Run model memory tests.
 * Tests allocation, sharing, statistics, and GPU stubs.
 * Returns: Number of test failures (0 = all passed).
 */
extern int rust_model_mem_test(void);

/*
 * Model memory pool statistics (for shell command).
 */
typedef struct {
    size_t total_blocks;
    size_t free_blocks;
    size_t allocated_blocks;
    size_t shared_blocks;
    size_t peak_usage;
    /* Total eviction count (Phase AI-Eviction M6). When AI_EVICTION
     * is off this stays 0 for every snapshot — the allocator has no
     * policy path to increment it. */
    uint64_t evictions_total;
} RustPoolStats;

/*
 * Get weight pool statistics.
 * Returns statistics structure by value.
 */
extern RustPoolStats rust_weight_pool_stats(void);

/*
 * Get workspace pool statistics.
 * Returns statistics structure by value.
 */
extern RustPoolStats rust_workspace_pool_stats(void);

/*
 * ==========================================================================
 * Eviction-Policy Shell FFI (Phase AI-Eviction M7)
 * ==========================================================================
 */

/* Whether the ai_eviction Cargo feature was compiled in.
 * Returns 1 when enabled, 0 when disabled. */
extern int rust_eviction_enabled(void);

/* GPU score batches that returned but were discarded (wrong length,
 * runtime blob loaded meanwhile, NaN / out-of-range values) and scored
 * on the CPU instead (#965); reset by `eviction stats gpu-reset`. */
extern uint64_t rust_eviction_gpu_scores_rejected(void);
extern void rust_eviction_gpu_scores_rejected_reset(void);

/* True (1) if any active eviction policy declares
 * `EvictionPolicy::has_gpu_backend() == true` across either pool;
 * 0 otherwise. Wrapped by `eviction_active_policy_has_gpu_backend()`
 * in slm_ffi.c which `gpu_consumer_set` consults. */
extern int rust_eviction_active_policy_has_gpu_backend(void);

/* Copy the active policy's name into a caller-owned buffer.
 * Returns number of bytes written (excluding the null terminator). */
extern size_t rust_eviction_policy_name(uint8_t *out_buf, size_t buf_len);

/* Space-separated null-terminated list of registered policy names.
 * Points to static storage; do not free. */
extern const uint8_t *rust_eviction_policy_list(void);

/* Install a named policy. Returns 0 on success, -1 on unknown name,
 * -2 when the ai_eviction feature is disabled. */
extern int32_t rust_eviction_policy_set(const uint8_t *name);

/* Snapshot of evictable-block count (pool-agnostic). -1 when feature off. */
extern int32_t rust_eviction_snapshot_count(void);

/* Combined stats blob for the `eviction` shell command.
 * Expert weights are in basis points (0..10000, 1 bp = 0.01%) so this
 * header stays free of floats — the kernel compiles with
 * -mgeneral-regs-only. */
typedef struct {
    int32_t feature_enabled;
    int32_t models_available;
    uint64_t weight_evictions;
    uint64_t workspace_evictions;
    size_t weight_allocated;
    size_t weight_total;
    size_t workspace_allocated;
    size_t workspace_total;
    int32_t snapshot_candidates;
    uint32_t cacheus_expert_count;
    uint32_t expert_weights_bp[5];
    /* #115: generic per-policy counters. Reset on every policy swap. */
    uint64_t policy_decisions;
    uint64_t policy_fallbacks;
    uint64_t policy_avg_latency_ns;
} RustEvictionStats;

/* Populate `out` with the current eviction stats. Returns 0 on success. */
extern int32_t rust_eviction_get_stats(RustEvictionStats *out);

/* Runtime eviction-blob staging/activation backend (#dynamic-policy-loading).
 * kind_id: 1 = xgboost, 2 = mlp, 3 = cacheus_config.
 * state: 0 = empty, 1 = staged, 2 = active, 3 = rolled_back. */
typedef struct {
    uint16_t version;
    uint16_t kind_id;
    uint16_t feature_schema_version;
    uint16_t _reserved0;
    uint32_t payload_len;
    uint32_t checksum;
} RustEvictionBlobMeta;

typedef struct {
    uint16_t kind_id;
    uint16_t state;
    uint32_t has_staged;
    uint32_t has_active;
    uint32_t has_rollback;
    RustEvictionBlobMeta staged;
    RustEvictionBlobMeta active;
    RustEvictionBlobMeta rollback;
} RustEvictionBlobStatus;

/* Stage a validated blob from `data[0..len)`. Returns 0 on success,
 * -1 on invalid args / unknown kind, -2 when ai_eviction is disabled,
 * -3 on parse/validation failure, -4 when the blob header kind does
 * not match `kind_id`. */
extern int32_t rust_eviction_blob_validate(uint16_t kind_id, const uint8_t *data, size_t len);
extern int32_t rust_eviction_blob_stage(uint16_t kind_id, const uint8_t *data, size_t len);

/* Query, activate, roll back, or clear the runtime blob for `kind_id`.
 * Status returns 0 on success, -1 on invalid args/kind, -2 when feature
 * off. Activate returns -3 when no staged blob exists. Rollback returns
 * -3 when no rollback blob exists. Clear returns 0 on success. */
extern int32_t rust_eviction_blob_status(uint16_t kind_id, RustEvictionBlobStatus *out);
extern int32_t rust_eviction_blob_activate(uint16_t kind_id);
extern int32_t rust_eviction_blob_rollback(uint16_t kind_id);
extern int32_t rust_eviction_blob_clear(uint16_t kind_id);

/* ==========================================================================
 * Scheduler XGBoost cascade FFI (#855)
 *
 * The XGBoost scheduler policy stores its ~9 MB cascade Rust-side
 * because the static MLP/PPO dense pool in runtime_model.c is too
 * narrow. The C-side runtime_model.c forwards `kind_id ==
 * SCHED_MODEL_KIND_XGBOOST` to these entry points; everything else
 * stays in the existing dense / config / threshold paths.
 *
 * Status struct must stay byte-for-byte aligned with
 * `runtime/src/sched/xgb.rs::SchedModelStatusC`, which mirrors
 * `struct sched_model_status` in `kernel/sched/ai/runtime_model.h`.
 * ========================================================================== */
extern int32_t rust_sched_xgb_validate_blob(const uint8_t *data, size_t len);
extern int32_t rust_sched_xgb_stage_blob(const uint8_t *data, size_t len);
extern int32_t rust_sched_xgb_activate(void);
extern int32_t rust_sched_xgb_rollback(void);
extern int32_t rust_sched_xgb_clear(void);
/* `out` points to `struct sched_model_status` — same layout as the
 * value returned by the Rust `SchedModelStatusC`. */
extern int32_t rust_sched_xgb_status(void *out);
extern int32_t rust_sched_xgb_is_active(void);
/* Run the cascade against the supplied 108-d state. Writes the raw
 * (core, priority, preempt) labels to the output pointers. Returns 0
 * on success, -1 if no cascade is active or any pointer is NULL. */
extern int32_t rust_sched_xgb_predict(const float *state,
                                      int32_t *out_core,
                                      int32_t *out_priority,
                                      int32_t *out_preempt);

/* Feature-name introspection (#112). */
extern uint32_t rust_eviction_feature_count(void);
extern size_t rust_eviction_feature_name(uint32_t index, uint8_t *buf, size_t buf_len);

/*
 * Run the active XGBoost eviction blob's predict_sigmoid against the
 * supplied 27-feature vector. See `runtime/src/lib.rs` for the full
 * SAFETY contract and the negative return-code meanings.
 *
 * Consumed by `bench xgb-equiv-evict` in shell_sys.c (#932).
 */
extern int32_t rust_eviction_xgb_predict(const float *features,
                                          size_t len,
                                          float *out_score);

/*
 * Tolerance-compare variant: returns 0 (match), 1 (mismatch), or
 * negative (error) without ever exposing an f32 to the caller. Used by
 * the `bench xgb-equiv-evict` shell verb so shell_sys.c stays
 * compatible with `-mgeneral-regs-only` (no visible FP literals or
 * arithmetic). `expected_bits`/`tolerance_bits` are passed as IEEE-754
 * u32 patterns; `*out_got_bits` is filled with the predicted score's
 * u32 pattern for diagnostic printing on mismatch.
 */
extern int32_t rust_eviction_xgb_predict_compare(const float *features,
                                                  size_t len,
                                                  uint32_t expected_bits,
                                                  uint32_t tolerance_bits,
                                                  uint32_t *out_got_bits);

/*
 * Baked-path counterpart of `rust_eviction_xgb_predict_compare`
 * (#952 Phase 3 — post-graduation on-device equivalence check).
 *
 * Same wire shape and tolerance semantics; calls
 * `mm::eviction::generated::xgb_predict` (the baked if-else chain
 * imported via `scripts/import_eviction_weights.sh`) instead of the
 * active runtime blob. Used by `bench xgb-equiv-evict --baked` to
 * verify the compiled baked code preserves predictions on real
 * hardware after a graduation (see
 * `docs/eviction-xgboost-graduation.md` Step 5).
 *
 * Additional negative return code vs the blob variant:
 *   -5 — `ai_eviction_models` is OFF; only the stub (constant 0.5)
 *        is linked in, so an equivalence check would be meaningless.
 *        Rebuild with `EVICTION_MODELS=ON`.
 */
extern int32_t rust_eviction_xgb_predict_baked_compare(
    const float *features,
    size_t len,
    uint32_t expected_bits,
    uint32_t tolerance_bits,
    uint32_t *out_got_bits);

/* Workload replay comparison (#117). */
typedef struct {
    uint8_t  policy_name[32];
    uint32_t faults;
    uint32_t hits;
    uint32_t total_accesses;
} RustEvictionCompareResult;
extern int32_t rust_eviction_workload_compare(
    RustEvictionCompareResult *out, uint32_t max_policies);

/* Per-pool eviction policy (#120). pool_id: 0 = weight, 1 = workspace. */
extern int32_t rust_eviction_policy_set_pool(uint8_t pool_id, const uint8_t *name);
extern size_t rust_eviction_policy_name_pool(uint8_t pool_id, uint8_t *out_buf, size_t buf_len);

/* Bump / set / read the active-inferences counter consumed by the
 * SlmHeuristicPolicy "inactive-models first" eviction tier. #113.
 * Bump clamps at zero; indices ≥ 64 are silently ignored. */
extern void rust_eviction_bump_active_inferences(uint8_t model_id, int32_t delta);
extern void rust_eviction_set_active_inferences(uint8_t model_id, uint32_t count);
extern uint32_t rust_eviction_get_active_inferences(uint8_t model_id);

/* CACHEUS weight trajectory entry (#111). Weights are in integer
 * basis points (0..10000, 1 bp = 0.01%) to keep the kernel's
 * -mgeneral-regs-only code float-free. */
typedef struct {
    uint64_t timestamp_ns;
    uint32_t n_experts;
    uint32_t _pad;
    uint32_t weights_bp[5];
} RustTrajectoryEntry;

/* Copy the CACHEUS weight trajectory into `out`, oldest-first.
 * Returns the number of entries written (>=0), 0 if no CACHEUS policy
 * is installed or the trajectory is empty, -1 on invalid arguments. */
extern int32_t rust_eviction_get_trajectory(
    RustTrajectoryEntry *out, uint32_t max_entries);

/*
 * SLM access recorder (`slm trace`, eviction-review-1). Records weight
 * tensor reads and KV appends/views of the forward pass while armed.
 * Record layout MUST match Rust `slm::access_trace::AccessRecord`.
 */
typedef struct {
    uint8_t kind;      /* 0 weight, 1 K append, 2 V append, 3 K view, 4 V view */
    uint8_t model;     /* registry slot with WEIGHT_PAGER=ON, else 0 */
    int16_t layer;     /* block, or -1 outside the blocks */
    uint32_t len;      /* bytes */
    uint64_t offset;   /* weight-buffer offset, or K/V array byte offset */
} RustSlmAccessRecord;

_Static_assert(sizeof(RustSlmAccessRecord) == 16,
               "RustSlmAccessRecord must match the Rust layout");

/* op 0 arm (arg = capacity in records), 1 stop, 2 clear. 0 or -1. */
extern int32_t rust_slm_trace_ctl(uint32_t op, uint32_t arg);
extern void rust_slm_trace_counts(uint64_t *recorded, uint64_t *dropped, uint32_t *armed);
extern uint32_t rust_slm_trace_copy(uint64_t start, RustSlmAccessRecord *out, uint32_t max);

#ifdef CONFIG_WEIGHT_PAGER
/*
 * SLM weight pager (`slm pager`, #1534). MUST match Rust
 * `slm::pager::PagerStats`.
 */
typedef struct {
    uint32_t on;
    uint32_t from_sd;
    uint64_t pool_blocks;
    uint64_t resident;
    uint64_t accesses;      /* hits + faults */
    uint64_t hits;
    uint64_t faults;
    uint64_t evictions;
    uint64_t fill_bytes;
    uint64_t fill_ns;       /* reading only: no decision, no verify */
    uint64_t fill_p50_ns;
    uint64_t fill_p99_ns;
    uint64_t decide_ns;     /* the eviction policy's decisions */
    uint64_t straddle_rows; /* matrix rows across a block border */
    uint64_t verified;
    uint64_t verify_fail;
    uint64_t errors;
} RustSlmPagerStats;

_Static_assert(sizeof(RustSlmPagerStats) == 128,
               "RustSlmPagerStats must match the Rust layout");

#define SLM_PAGER_ON    0u
#define SLM_PAGER_OFF   1u
#define SLM_PAGER_RESET 2u

/* Length and load number of the model in `slot`; -1 if it is empty. */
extern int32_t rust_slm_pager_model(uint32_t slot, uint64_t *len, uint64_t *seq);
/* `sd_seqs`: NULL to fill from RAM, else the load number each of the four
 * slots' SD files was looked up for. 0, or -1 with the reason in `why`. */
extern int32_t rust_slm_pager_ctl(uint32_t op, uint32_t weight_mb, const uint64_t *sd_seqs,
                                  uint32_t verify_all, char *why, size_t why_len);
/* Works during a prompt. */
extern void rust_slm_pager_stats(RustSlmPagerStats *out);
#endif

/* Per-policy average select_victim latency in nanoseconds over
 * `iterations` calls. Returns UINT64_MAX on error (unknown policy,
 * feature off, bogus clock, zero iterations). Used by the M9 bench
 * harness and the `eviction bench` shell command (future). */
extern uint64_t rust_eviction_bench_latency_ns(
    const uint8_t *name, uint32_t iterations);

/*
 * Per-decision eviction latency (`bench eviction-decide`,
 * eviction-review-1). Layout MUST match the Rust `EvictionDecideStats`
 * in runtime/src/lib.rs.
 */
typedef struct {
    uint32_t n;              /* timed decisions */
    uint32_t cands;          /* candidates per decision */
    uint64_t p50_ns;
    uint64_t p99_ns;
    uint64_t mean_ns;
    uint64_t min_ns;
    uint64_t max_ns;
    uint64_t timer_floor_ns; /* median of back-to-back clock reads */
} RustEvictionDecideStats;

_Static_assert(sizeof(RustEvictionDecideStats) == 56,
               "RustEvictionDecideStats must match the Rust layout");

/* Time `iterations` select_victim calls of policy `name` on lists of
 * `n_cands` (1..512) candidates after 1000 warm-up calls. Returns 0, -1
 * bad argument, -2 unknown policy, -3 clock went backwards, -100
 * ai_eviction off. */
extern int32_t rust_eviction_decide_bench(const uint8_t *name, uint32_t n_cands,
                                          uint32_t iterations,
                                          RustEvictionDecideStats *out);

/*
 * End-to-end storage-backed eviction harness (#979). Layout MUST match
 * the Rust `EvictionE2EResult` in runtime/src/lib.rs.
 */
typedef struct {
    uint64_t accesses;
    uint64_t hits;
    uint64_t faults;
    uint64_t bytes_reloaded;
    uint64_t p50_ns;
    uint64_t p99_ns;
    uint64_t mean_ns;
} RustEvictionE2EResult;

/*
 * Storage-backed eviction harness, trace-replay mode (#979).
 *
 * Replays the embedded simulator per-scenario access traces through the
 * real pools + active eviction policy on the simulator's logical-tick
 * time base, so per-policy fault rates are comparable to the simulator.
 *
 * scenario_count: number of embedded scenarios (-1 if feature off).
 * scenario_name:  copy scenario `idx` name into `out` (cap bytes);
 *                 returns name length or -1.
 * trace:          replay scenario `scenario_idx`; sizes pools to
 *                 `weight_mb`/`workspace_mb` (128/64 matches the sim's
 *                 64+32-block cache); `block_kb` bytes read per fault
 *                 when `do_read != 0`. Fills `out`, returns 0;
 *                 RUST_EVICTION_E2E_IN_USE if refused because an ONNX
 *                 model is loaded or a pool block is in use (#1868);
 *                 RUST_EVICTION_E2E_PAGER_ON if refused because the SLM
 *                 weight pager owns the pools; another negative on bad
 *                 args / reset failure / bad index / feature-off.
 * check:          whether trace would be refused now: 0 or one of the two
 *                 codes above. Ask before changing the eviction policy for
 *                 a replay.
 */
#define RUST_EVICTION_E2E_IN_USE   (-4)
#define RUST_EVICTION_E2E_PAGER_ON (-5)

extern int32_t rust_eviction_e2e_check(void);
extern int32_t rust_eviction_e2e_scenario_count(void);
extern int32_t rust_eviction_e2e_scenario_name(
    uint32_t idx, uint8_t *out, size_t cap);
extern int32_t rust_eviction_e2e_trace(
    uint32_t scenario_idx, uint32_t weight_mb, uint32_t workspace_mb,
    uint32_t block_kb, uint32_t do_read, const uint8_t *path,
    RustEvictionE2EResult *out);

/*
 * ==========================================================================
 * Model Loader FFI (Phase 5)
 * ==========================================================================
 */

#define RUST_MODEL_NAME_LEN 128     /* MODEL_NAME_LEN in registry.rs; any path fits */

/*
 * Model info structure returned by Rust model loader.
 */
typedef struct {
    uint8_t  name[RUST_MODEL_NAME_LEN];
    uint8_t  format;        /* 0=GGUF, 1=ONNX, 2=Raw */
    uint8_t  _pad[3];
    uint64_t param_count;
    uint64_t weight_size;
    uint64_t workspace_size;
    uint64_t load_id;      /* this load or swap and no other; never 0 */
    uint32_t node_count;
    uint32_t input_count;
    uint32_t output_count;
    uint8_t  pinned;       /* 1 if pinned, 0 if evictable (#37) */
    uint8_t  _pad2[3];
    uint32_t use_count;    /* Number of inference calls (#37) */
    uint32_t last_used_ms; /* ms since boot of last access (#37) */
} RustModelInfo;
_Static_assert(sizeof(RustModelInfo) == 192, "as ModelInfoC in registry.rs");

/*
 * Initialize the model loader registry.
 * Returns: 0 on success.
 */
extern int rust_model_loader_init(void);

/*
 * Load the built-in MNIST ONNX model (26 KB, embedded in the Rust binary).
 * Returns model registry index (>= 0) on success, negative on failure.
 */
extern int rust_model_load_builtin_mnist(void);

/* rust_model_load_builtin_mnist(), rust_model_load() and rust_model_find(),
 * and on success `load_id` gets the model's RustModelInfo.load_id. Asked for
 * later, it could be that of another load: the index can be reused at once. */
extern int rust_model_load_builtin_mnist_id(uint64_t *load_id);
extern int rust_model_load_id(const char *name, const uint8_t *data, size_t data_len,
                              uint64_t *load_id);
extern int rust_model_find_id(const char *name, uint64_t *load_id);

/*
 * Topic-name buffer length used by the Rust message router. The router
 * copies up to this many bytes (including NUL) into a `topic_out` buffer
 * passed to msg_router_receive(), so callers must provide at least this
 * much storage.
 */
#define MSG_ROUTER_TOPIC_LEN 16

/*
 * Publish a message to a topic via the message router.
 * Returns: Number of subscribers that received the message.
 */
extern int msg_router_publish(const uint8_t *topic_name, const uint8_t *data);

/*
 * Publish a message with explicit priority (0 = normal, higher = more urgent).
 * Higher-priority messages are delivered first by msg_router_receive.
 * Returns: Number of subscribers that received the message.
 */
extern int msg_router_publish_priority(const uint8_t *topic_name,
                                       const uint8_t *data, uint8_t priority);

/*
 * msg_router_publish_priority for a publisher that is itself a subscriber
 * (component index `publisher_idx`, such as a Lua state): its own mailbox
 * gets the message without the ack wait, which could only time out because
 * nothing drains that mailbox until this returns. Other subscribers are
 * waited for as usual. Returns: Number of subscribers that received it.
 */
extern int msg_router_publish_from(int publisher_idx, const uint8_t *topic_name,
                                   const uint8_t *data, uint8_t priority);

/*
 * Publish a large message. Currently delegates to msg_router_publish
 * (copies data). Future: will pass by reference for true zero-copy.
 * Returns: Number of subscribers that received the message.
 */
extern int msg_router_publish_large(const char *topic_name, const char *data,
                                    uint32_t data_len);

/*
 * Load an ONNX model from a buffer.
 * Returns: Registry index (>= 0) on success, -2 if the model keeps weights in
 * a separate file (ONNX external data, not supported), -1 on any other error.
 * More than 2 MB of weights, and integer weights in arithmetic operators, are
 * refused (#1790); rust_model_load_failure() gives the reason.
 */
extern int rust_model_load(const char *name, const uint8_t *data, size_t data_len);

/* Holds every text of rust_model_load_failure(). */
#define MODEL_LOAD_FAILURE_LEN 96

/*
 * Write into `text` why the ONNX model in `data` can't be loaded, for example
 * "weights take 3.1 MB, the limit is 2 MB per model". To be called after
 * rust_model_load() or rust_model_swap() failed on the same `data`. The text is
 * NUL-terminated and cut to `text_len` bytes with the NUL.
 */
extern void rust_model_load_failure(const uint8_t *data, size_t data_len,
                                    char *text, size_t text_len);

/*
 * Unload a model by registry index.
 * Returns: 0 on success, -1 on error.
 */
extern int rust_model_unload(uint32_t index);

/*
 * Get model info by registry index.
 * Returns: 0 on success, -1 on error. Fills info struct.
 */
extern int rust_model_get_info(uint32_t index, RustModelInfo *info);

/*
 * Get number of loaded models.
 */
extern uint32_t rust_model_count(void);

/*
 * Find a model by the name it was loaded under (null-terminated, at most
 * RUST_MODEL_NAME_LEN - 1 characters; rust_model_load() and rust_model_swap()
 * refuse a longer one).
 * Returns: Registry index (>= 0) if found, -1 if not found.
 */
extern int rust_model_find(const char *name);

/*
 * Pin a model to prevent LRU eviction.
 * Returns: 0 on success, -1 on error.
 */
extern int rust_model_pin(uint32_t index);

/*
 * Unpin a model (allow LRU eviction).
 * Returns: 0 on success, -1 on error.
 */
extern int rust_model_unpin(uint32_t index);

/*
 * Share a model's weight memory (increment refcount).
 * Returns: 0 on success, -1 on error.
 */
extern int rust_model_share_weights(uint32_t index);

/*
 * Atomically swap the weights and graph at a registry slot with a
 * new ONNX payload. In-flight inferences hold a lease on the OLD
 * weights and workspace for the duration of the call, so the swap
 * never frees memory in use.
 *
 * Returns:
 *   0  on success
 *  -1  invalid argument (NULL pointer, zero length, name too long)
 *  -2  slot is empty / index out of range (InvalidIndex)
 *  -3  backend at this slot does not support swap (Hailo, GPU);
 *      Hailo CCW re-upload swap is tracked in #532
 *  -4  ONNX parse failure / allocation failure / shape error
 *  -5  the new model keeps weights in a separate file (not supported)
 */
extern int rust_model_swap(uint32_t index, const char *name,
                           const uint8_t *data, size_t data_len);

/*
 * Set the per-model GPU-dispatch toggle.
 *
 * `enabled` is treated as a boolean (0 = off, non-zero = on). The
 * shell `model use-gpu <name|idx> on|off` command writes through this.
 * Default at load is ON, so flipping the master `gpu use inference`
 * flag enables every loaded model; this per-model override takes a
 * specific model back to CPU without disturbing the master.
 *
 * Returns: 0 on success, -1 if `index` is not a loaded model.
 */
extern int rust_model_set_gpu_dispatch(uint32_t index, uint8_t enabled);

/*
 * Total flat fp32 element count expected for the model's input
 * tensor(s).
 *
 * Used by the shell `model infer-file` command to reject shape-
 * mismatched files before handing them to the engine — replaces
 * the engine's opaque `EngineError::InvalidInput` with an operator-
 * readable "expected N floats, got M" line.
 *
 * Returns: element count (>= 1) on success, -1 on invalid index
 * or a degenerate (zero-product) input shape.
 */
extern int rust_model_expected_input_floats(uint32_t index);

/*
 * Run inference on a loaded model with caller-supplied fp32 input,
 * printing logits and argmax to UART. Returns the argmax class
 * index (>= 0) on success, or:
 *   -1 : `model_index` not loaded
 *   -2 : `input` is NULL or `input_floats` is 0
 *   -3 : engine error (shape mismatch, ops failure, etc.)
 *
 * `input` must point to `input_floats` × 4 bytes of 4-byte-aligned
 * fp32. The shell `model infer-file` command hands in a
 * `pmm_alloc_pages` buffer; the page alignment satisfies the fp32
 * load alignment the inference kernels assume.
 */
extern int rust_infer_buf_and_print(uint32_t model_index,
                                    const float *input,
                                    size_t input_floats);

/*
 * Run inference on a loaded model with an internal zero-input buffer
 * and print logits + argmax to UART.
 *
 * Used by the shell `model infer` command (the no-input validation
 * variant) so kernel C code never has to touch fp32 directly. Returns
 * 0 on success, -1 if the model is not loaded, -3 if the engine
 * returns 0 outputs or any error.
 */
extern int rust_infer_and_print(uint32_t model_index);

/*
 * Run model loader tests.
 * Returns: Number of failures (0 = all passed).
 */
extern int rust_model_loader_test(void);

/*
 * Run model hot-swap self-tests (Rust-side, exercises rust_model_swap
 * against the embedded MNIST ONNX). Covers argument validation, the
 * empty-slot / invalid-index branches, the success path, the
 * pin-preserved-across-swap path, and the lease-keeps-old-weights-
 * alive safety property.
 *
 * Returns: Number of failures (0 = all passed).
 */
extern int rust_model_swap_test(void);

/*
 * ==========================================================================
 * Inference Engine FFI (Phase 5, M2)
 * ==========================================================================
 */

/*
 * Run inference on a loaded model.
 *
 * @model_index: Registry index (from rust_model_load)
 * @input_data: Pointer to FP32 input array
 * @input_len: Number of floats in input
 * @output_buf: Buffer for FP32 output
 * @output_len: Capacity of output buffer (in floats)
 * Returns: Number of output floats on success, negative on error.
 */
/*
 * Run inference with zero input and return the argmax class.
 * Returns: class index (>= 0) on success, -1 on error.
 * Used by kernel-mode components that cannot handle FP types.
 */
extern int rust_infer_classify(uint32_t model_index);

extern int rust_infer(uint32_t model_index, const float *input_data,
                      size_t input_len, float *output_buf, size_t output_len);

/*
 * Run inference engine tests.
 * Returns: Number of failures (0 = all passed).
 */
extern int rust_inference_test(void);

/*
 * Run dynamic-batching scheduler tests (#857).
 * Returns: Number of failures (0 = all passed).
 *
 * Depends on the embedded MNIST ONNX model — loads it internally.
 */
extern int rust_batch_inference_test(void);

/*
 * Dynamic-batching admin + stress FFI (#860). All entrypoints are
 * safe to call from any task context; the shell and Lua bindings
 * forward to them directly.
 */

/* Status snapshot — must stay in lockstep with `RustBatchStatus` in
 * runtime/src/lib.rs. */
typedef struct {
    uint32_t enabled;
    uint32_t batch_size;
    uint32_t timeout_us;
    uint32_t queue_depth;
    uint64_t total_submitted;
    uint64_t completed;
    uint64_t failed;
    uint64_t batches_dispatched;
    uint64_t batches_full;
    uint64_t batches_timeout;
    uint64_t bypassed_deadline;
    uint64_t singleton_dispatches;
} RustBatchStatus;

/* Stress workload result — must stay in lockstep with
 * `RustStressResult` in runtime/src/lib.rs. */
typedef struct {
    uint32_t n_workers;
    uint32_t iters_per_worker;
    uint64_t success_count;
    uint64_t error_count;
    uint64_t wall_ns;
    uint64_t total_lat_ns;
    uint64_t min_lat_ns;
    uint64_t max_lat_ns;
    uint64_t batches_dispatched;
    uint64_t batches_full;
    uint64_t batches_timeout;
    uint64_t bypassed_deadline;
    uint64_t singleton_dispatches;
} RustStressResult;

/* `on != 0` enables batched dispatch; `on == 0` disables. Default OFF. */
extern void rust_infer_batch_set_mode(int32_t on);

/* Returns 1 if batched dispatch is currently enabled, 0 otherwise. */
extern int32_t rust_infer_batch_get_mode(void);

/* Configure batch-size threshold + flush timeout. Out-of-range values
 * clamp to the nearest bound. Returns 0 on success. */
extern int32_t rust_infer_batch_set_config(uint32_t batch_size, uint32_t timeout_us);

/* Fill `out` with the current batching status snapshot. Returns 0 on
 * success, -1 if `out` is null. */
extern int32_t rust_infer_batch_status(RustBatchStatus *out);

/* Run the concurrent stress workload. Spawns `n_workers` tasks each
 * running `iters_per_worker` MNIST inferences against the batched
 * dispatcher, joins, and writes the aggregated result into `out`.
 *
 * Returns 0 on success, negative on error:
 *   -1 — `out` is null, or n_workers/iters out of range
 *   -2 — MNIST not loaded (call rust_model_load_builtin_mnist first)
 *   -3 — another stress run is in flight
 *   -4 — task spawn failure
 *   -5 — join deadline exceeded
 */
extern int32_t rust_infer_stress_run(uint32_t n_workers,
                                     uint32_t iters_per_worker,
                                     RustStressResult *out);

/*
 * Inference statistics structure.
 */
typedef struct {
    uint64_t total_inferences;
    uint64_t total_time_ns;
    uint64_t min_time_ns;
    uint64_t max_time_ns;
    uint64_t last_time_ns;
    uint64_t errors;
} RustInferStats;

/*
 * Get inference performance statistics.
 * Returns: 0 on success, -1 on error.
 */
extern int rust_infer_stats(RustInferStats *stats);

/*
 * Run inference benchmark (N iterations, prints results to UART).
 * Returns: 0 on success, -1 on error.
 */
extern int rust_infer_bench(uint32_t model_index, uint32_t iterations);

/*
 * Per-operator profile entry (#56 + #871). Layout must match
 * `runtime/src/inference/engine.rs::OpProfileEntry` exactly — see the
 * `_pad` comment there for the explicit-padding rationale.
 *
 * `op_type` is the `OpType` discriminant from
 * `runtime/src/loader/graph.rs` (0 = MatMul, 1 = Add, …, 16 = MaxPool,
 * 255 = Unknown). The `model profile show` handler in shell_sys.c
 * does the label lookup inline.
 *
 * PMU fields (#871) are sums across the measurement window:
 *   cache_misses          — L1D refills
 *   l2_misses             — L2D refills
 *   instructions_retired  — INST_RETIRED
 *   branch_mispredictions — BR_MIS_PRED
 *   cache_references      — MEM_ACCESS (denominator for miss-rate)
 *   backend_stalls        — STALL_BACKEND
 *   cycles                — PMCCNTR_EL0 delta (denominator for IPC)
 *
 * The PMU fields are zero on PLATFORM_X86_64 (RDPMC sibling tracked
 * as #870), zero on QEMU TCG ARM (event counters not modelled — the
 * cycle counter ticks but every event reads 0), and zero on any CPU
 * where `pmu_enable_self` has not yet run. There is no build-flag
 * gate: the PMU read overhead is amortized inside the existing
 * `model profile on/off` runtime toggle (the harness only reads PMU
 * counters when profiling is enabled).
 */
typedef struct {
    uint8_t  op_type;
    uint8_t  _pad[7];
    uint64_t count;
    uint64_t total_ns;
    uint64_t min_ns;
    uint64_t max_ns;
    uint64_t cache_misses;
    uint64_t l2_misses;
    uint64_t instructions_retired;
    uint64_t branch_mispredictions;
    uint64_t cache_references;
    uint64_t backend_stalls;
    uint64_t cycles;
} RustOpProfileEntry;

/*
 * Number of profile buckets (one per OpType, plus Unknown).
 * Mirrors PROFILE_NUM_OPS in the Rust side; if the enum gains a
 * variant, bump both at once.
 */
#define RUST_INFER_PROFILE_NUM_OPS 18

/*
 * Read the PMU cycle counter (PMCCNTR_EL0 on ARM64) for the calling CPU.
 *
 * Returns 0 on platforms where the PMU is not available (PLATFORM_X86_64
 * — tracked separately as #870) or where pmu_enable_self has not yet
 * completed on the calling CPU. On ARM64 the value is the 64-bit cycle
 * counter; the profile harness in #871 uses the delta between two
 * adjacent calls as the per-op cycle cost.
 */
uint64_t slm_pmu_read_cycles(void);

/*
 * Read one of the six preset PMU event counters (#874). `idx` order:
 *   0 = L1D_CACHE_REFILL   (cache_misses bucket)
 *   1 = L2D_CACHE_REFILL   (l2_misses bucket)
 *   2 = INST_RETIRED       (instructions_retired bucket)
 *   3 = BR_MIS_PRED        (branch_mispredictions bucket)
 *   4 = MEM_ACCESS         (cache_references bucket)
 *   5 = STALL_BACKEND      (backend_stalls bucket)
 *
 * Returns 0 if idx is out of range, the PMU is not available, or PMU
 * init has not run on the calling CPU.
 */
uint32_t slm_pmu_read_event(uint32_t idx);

/*
 * Reset the cycle counter and all six event counters to zero on the
 * calling CPU. Called by the profile harness at the start of each
 * `execute_node` invocation to bound counter-overflow exposure to
 * single-op windows.
 */
void slm_pmu_reset(void);

/*
 * Has the PMU been enabled on the calling CPU yet? Profile harness
 * uses this to skip PMU reads cleanly on a CPU where secondary boot
 * hasn't reached pmu_enable_self. Returns 0 on PLATFORM_X86_64.
 */
int slm_pmu_is_ready(void);

/*
 * Enable or disable per-operator profiling.
 *   enabled == 0  -> profiling off (default, near-zero overhead).
 *   enabled != 0  -> profiling on; each op pays two CNTPCT reads
 *                    plus three atomic updates per invocation.
 * Returns 0.
 */
extern int rust_infer_profile_enable(uint32_t enabled);

/*
 * Reset every bucket to zero. Call before a measurement window so
 * warm-up samples don't pollute the average.
 */
extern int rust_infer_profile_reset(void);

/*
 * Snapshot the per-operator profile into `out` (must be sized for at
 * least `max_entries` RustOpProfileEntry slots). Returns the number
 * of rows written, or -1 if `out` is NULL.
 */
extern int rust_infer_profile_snapshot(RustOpProfileEntry *out,
                                       uint32_t max_entries);

/*
 * Square FP32 matmul benchmark (128×128×128, N iterations). Prints
 * latency and achieved GFLOPS. Exercises the NEON-tiled FP32 kernel
 * on aarch64; scalar fallback on other archs.
 * Returns: 0 on success, -1 on error.
 */
extern int rust_matmul_bench_fp32(uint32_t iterations);

/*
 * Run an MNIST-shape Conv2D benchmark (1x4x28x28 × 8x4x3x3, pad=1,
 * stride=1, N iterations). Prints latency and achieved MFLOPS.
 * Returns: 0 on success, -1 on error.
 */
extern int rust_conv_bench_fp32(uint32_t iterations);

/*
 * Square matmul benchmark with B matrix stored as FP16 (128×128×128, N
 * iterations). Exercises the on-the-fly FP16→FP32 row conversion in
 * ops::matmul. Compare against rust_matmul_bench_fp32 to see
 * dequantization overhead. Returns 0 / -1.
 */
extern int rust_matmul_bench_fp16(uint32_t iterations);

/*
 * Square matmul benchmark with A and B stored as INT8 with scale +
 * zero_point (128×128×128, N iterations). Output is FP32 (dequantized).
 * Exercises the scalar INT32-accumulating path today; future NEON INT8
 * kernels will plug in here. Returns 0 / -1.
 */
extern int rust_matmul_bench_int8(uint32_t iterations);

/*
 * Q4_K vec_dot benchmark — one row dot product over `elements` weights
 * × Q8_K acts, repeated `iterations` times. The Qwen2.5 per-token
 * decode loop dispatches O(layers × matmuls × rows) of these, so this
 * is the right thing to time before/after a NEON Q4_K kernel change.
 * `elements` is rounded down to a multiple of 256 (Q4_K block size);
 * < 256 returns -1. Reports min/avg/max ns + GFLOPS. Returns 0 / -1.
 *
 * @force_scalar: 0 = use the production `vec_dot_q4_k_q8_k` (NEON on
 *                aarch64); non-zero = force `vec_dot_q4_k_q8_k_scalar`
 *                so one deploy can produce a scalar baseline + a NEON
 *                measurement back-to-back from the same boot.
 */
extern int rust_bench_q4k_q8k_dot(uint32_t elements,
                                  uint32_t iterations,
                                  uint32_t force_scalar);

/*
 * ==========================================================================
 * GPU Compute FFI (Phase 5, M3)
 * ==========================================================================
 */

/*
 * GPU info structure for Rust FFI.
 */
typedef struct {
    uint8_t  name[32];         /* Driver name (e.g., "nvidia" or "stub") */
    uint8_t  device[64];       /* Device description */
    uint32_t capabilities;     /* GPU_CAP_* flags */
    uint32_t cuda_cores;
    uint32_t tensor_cores;
    uint64_t memory_size;
    uint8_t  unified_memory;   /* 1 if CPU/GPU share memory */
    uint8_t  compute_ready;    /* 1 if submit/wait are implemented */
    uint8_t  _pad[6];
} RustGpuInfo;

/*
 * Check if GPU subsystem is available.
 * Returns: 1 if available, 0 if not.
 */
int slm_gpu_available(void);

/*
 * Operator-intent toggle for GPU inference dispatch.
 *
 * Returns 1 when `gpu use inference on` has been set (the default
 * after boot is 0 = off; M2's `gpu_consumer` flag starts disabled
 * so existing CPU behavior is preserved until an operator opts in).
 * The Rust engine consults this in `mnist_gpu_fastpath_eligible`
 * before attempting GPU dispatch.
 *
 * Mirrors operator intent on every platform — flipping the flag
 * succeeds whenever `slm_gpu_available()` is non-zero (stub or
 * real). On platforms without an MNIST GA10x fastpath (everywhere
 * except Jetson today) the engine still falls back to CPU even
 * when this returns 1; the flag records intent, the dispatch
 * decision lives in the Rust runtime.
 */
int slm_gpu_inference_enabled(void);

/*
 * Per-consumer GPU eviction toggle (PR-6 of gpu-policy-models.md).
 *
 * Returns 1 iff the operator has flipped `gpu use eviction on` AND
 * the eviction subsystem is compiled in. Read by the Rust runtime's
 * `runtime/src/mm/eviction/mlp.rs::eviction_gpu_eligible` to decide
 * whether to attempt GPU dispatch in the `select_victim` hot path.
 *
 * The sched-MLP side checks the analogous `gpu_consumer_enabled
 * (GPU_CONSUMER_SCHED)` inline in C (`ai_inference.c::ai_mlp_forward_logits`);
 * eviction needs this Rust-callable wrapper because the eviction
 * MLP's hot path lives entirely in Rust.
 */
int slm_gpu_consumer_eviction_enabled(void);

/*
 * Per-model GPU dispatch toggle.
 *
 * Layered on top of the master `gpu use inference` flag: the Rust
 * engine must see master=ON AND per-model=ON to fire the GPU
 * fastpath. Default after `model_load` is per-model=ON, so flipping
 * the master flag alone is enough to opt in for every loaded model;
 * `model use-gpu <name|idx> off` is the per-model override.
 *
 * Returns 1 if the per-model flag is on, 0 if off, 0 if `model_index`
 * is out of range.
 */
int slm_model_gpu_dispatch_enabled(uint32_t model_index);

/*
 * True if any active eviction policy declares
 * `EvictionPolicy::has_gpu_backend() == true` (Rust runtime hook).
 *
 * Mirrors `active_sched_policy_has_gpu_backend()` on the sched side.
 * The C-side `gpu_consumer_set` uses this to decide whether
 * `gpu use eviction on` accepts cleanly or with a "scaffold only"
 * warning. Today every shipped policy returns false; flipping
 * requires landing the matching `slm_gpu_run_eviction_batch`
 * dispatch — see `docs/design/gpu-policy-models.md` PR-6.
 */
bool eviction_active_policy_has_gpu_backend(void);

/*
 * Get GPU info for Rust.
 * Returns: 0 on success, -1 on error. Fills info struct.
 */
int slm_gpu_get_info(RustGpuInfo *info);

/*
 * Run the pre-loaded MNIST GPU pipeline. Requires the MNIST handoff
 * the GPU cold bring-up installs after a UEFI-direct boot
 * (ga10b_cold.c step 12).
 *
 * `logits_bytes_out` must point at a 40-byte buffer that receives
 * the final op's output (10 fp32 values, little-endian). The
 * buffer is delivered as raw bytes because the kernel target
 * compiles with -mgeneral-regs-only and cannot manipulate
 * floating-point types directly; callers (Lua, Rust, dedicated
 * kernel modules with FP enabled) interpret as fp32. The argmax
 * helper below provides FP-free predicted-class extraction.
 *
 * Returns 0 on success; negative rc on failure (no MNIST handoff,
 * channel bring-up failed, dispatch timed out, etc.). On non-Jetson
 * platforms returns -1 unconditionally.
 */
int slm_gpu_run_mnist(void *logits_bytes_out);

/* ---- Generic kind-parameterized GPU dispatch ----
 *
 * Each function takes a `kind` selector matching one of
 * `enum ga10b_pipeline_kind` (GA10B_PIPELINE_KIND_MNIST,
 * GA10B_PIPELINE_KIND_SCHED_MLP, GA10B_PIPELINE_KIND_EVICTION_QNET,
 * ...). The caller chooses which pre-uploaded pipeline to dispatch;
 * SLM-OS routes to the matching handoff via the kind discriminator
 * the cold pipeline builders set.
 *
 * The kind-named entry points above (slm_gpu_run_mnist,
 * slm_gpu_run_sched_inference) are 1-line shims for backward
 * compatibility — new model integrations should call these generic
 * functions with the appropriate kind constant.
 *
 * Output / input caps are caller-supplied: callers know the model
 * shape, the kernel just bounds-checks against the handoff's
 * input_buf_size (set_input) or output_size (run). On non-Jetson
 * platforms all four return -1 unconditionally.
 *
 * slm_gpu_run_with_input returns SLM_GPU_ERR_INPUT_TOO_LARGE when
 * `input_cap` exceeds the handoff's input_buf_size. That is a
 * request-sizing mismatch with nothing sent to the GPU, so like the
 * other SLM_GPU_ERR_* codes it does not count toward the #552 circuit
 * breaker. (slm_gpu_set_input keeps returning -2 for the same case.) */
#define SLM_GPU_ERR_INPUT_TOO_LARGE  (-20)
/* The cold channel is down: a GPU program is past its deadline, a
 * recovery is running, or recovery failed (#1171). Nothing reached the
 * GPU and the breaker doesn't count it; the caller takes its CPU path. */
#define SLM_GPU_ERR_CHANNEL_DOWN     (-21)
/* No usable pipeline for this kind: its sources are not in the build, the
 * cold bring-up did not store it, or the kind is invalid (#1870). Nothing
 * reached the GPU and the breaker doesn't count it. It stays that way
 * until `nvgpu cold` builds the pipeline, so callers use the CPU and don't
 * ask again on every decision. */
#define SLM_GPU_ERR_NO_PIPELINE      (-22)
int slm_gpu_run(uint32_t kind, void *output, size_t output_cap);
int slm_gpu_set_input(uint32_t kind, const void *bytes, size_t cap);
int slm_gpu_set_input_fill(uint32_t kind, uint32_t value_bits,
                           uint32_t n_floats);
int slm_gpu_run_with_input(uint32_t kind,
                           const void *input, size_t input_cap,
                           void *output, size_t output_cap);

/*
 * FP-free argmax over an array of fp32 bit patterns. Used by
 * Lua / shell callers that need the predicted class but can't do
 * fp32 comparisons directly under -mgeneral-regs-only.
 *
 * `logits_bytes` must point at `n_logits` * 4 bytes of
 * little-endian fp32 values. Returns the index of the largest
 * value, or -1 if `n_logits == 0` or `logits_bytes == NULL`. On
 * NaN inputs the comparison is undefined (no MNIST output should
 * produce NaN).
 */
int slm_fp32_argmax(const void *logits_bytes, uint32_t n_logits);

/*
 * Write user-supplied input bytes into the GPU's MNIST input buffer
 * at runtime. Pairs with slm_gpu_run_mnist() — call this first to
 * swap in a different image, then call run_mnist() to classify it.
 *
 * Requires the MNIST handoff from the GPU cold bring-up. The buffer is
 * cache-cleaned after the write so the GPU sees the fresh tensor on
 * the next dispatch.
 *
 * `bytes` is opaque to the kernel: for MNIST it should be
 * 1×1×28×28 = 784 fp32 values (3,136 bytes), but the kernel just
 * bounds-checks and memcpys. `cap` must be ≤ the handoff's
 * `input_buf_size`.
 *
 * Returns 0 on success, or on Jetson:
 *   -1 = no input buffer (input_buf_phys == 0)
 *   -2 = cap exceeds input_buf_size
 *   -3 = NULL bytes pointer
 *   SLM_GPU_ERR_NO_PIPELINE = no MNIST pipeline
 *   SLM_GPU_ERR_CHANNEL_DOWN = the channel is down
 * -1 is also returned while the dispatch breaker is open.
 * On non-Jetson platforms returns -1 unconditionally.
 */
int slm_gpu_set_mnist_input(const void *bytes, size_t cap);

/*
 * Fill the GPU's MNIST input buffer with `n_floats` copies of the
 * fp32 bit pattern `value_bits` (e.g. 0x3F800000 for 1.0f). Built in
 * to dodge serial-link corruption on long `lua-admin -e` commands —
 * a uniform-fill is enough to prove that swapping the input changes
 * the argmax, and the entire call fits in a 30-character Lua string.
 *
 * `n_floats` must be ≤ input_buf_size / 4 (3,136 / 4 = 784 for the
 * MNIST pipeline). Cache-clean is issued after the fill.
 *
 * Returns 0 on success, negative rc on failure (no input buffer,
 * n_floats too large, etc.). On non-Jetson platforms returns -1.
 */
int slm_gpu_set_mnist_input_fill(uint32_t value_bits, uint32_t n_floats);

/*
 * Sched-MLP dispatch — PR-3 of docs/design/gpu-policy-models.md.
 *
 * Runs the AI scheduler MLP forward pass on GA10B by dispatching
 * the 8-op pipeline the GPU cold bring-up builds
 * (ga10b_cold_pipelines.c; handoff tagged
 * `pipeline_kind == GA10B_PIPELINE_KIND_SCHED_MLP`, stored next to
 * the MNIST handoff on the same channel). One-shot semantic: caller passes the fp32
 * feature vector in `state_bytes` (length `state_bytes_len`,
 * typically 432 = AI_STATE_DIM × 4), the engine writes the input
 * into the handoff's input buffer, fires the pipeline, and
 * fills `logits_bytes_out` with 168 bytes (42 fp32 logits =
 * AI_SCHED_N_ACTIONS on Jetson). Caller does argmax + decode.
 *
 * Returns 0 on success, negative rc on failure:
 *   -1  bad pointer, rate-limited, try-lock contended, breaker open, or
 *       the dispatch failed
 *   SLM_GPU_ERR_NO_PIPELINE  no pipeline with an input buffer; starts
 *       the 50 ms window like a served dispatch, so the following calls
 *       return -1 (rate-limited) without taking the dispatch lock
 *   SLM_GPU_ERR_INPUT_TOO_LARGE  state_bytes_len exceeds the handoff's
 *       input buffer
 * On non-Jetson platforms returns -1.
 */
int slm_gpu_run_sched_inference(const void *state_bytes,
                                 size_t state_bytes_len,
                                 void *logits_bytes_out);

/*
 * Sched-MLP GPU dispatch counters and timing, surfaced by
 * `sched stats` and cleared by `sched stats gpu-reset`.
 * `attempts` = calls into `slm_gpu_run_sched_inference` (one per
 * `ai_mlp` forward pass while `gpu use sched` is on and no runtime
 * model is active); `ok` = passes served by the GPU; `rate_limited` =
 * fallbacks rejected by the 50 ms window. The remaining
 * `attempts - ok - rate_limited` fell back on a downstream error. Attempts are counted on every platform
 * (the non-Jetson stub counts and fails). Any out pointer may be
 * NULL.
 *
 * Each timing sample is the wall time of one successful dispatch:
 * try-lock, input copy, launch, completion poll and logits read,
 * which is also the span run with IRQs masked. The first success
 * after boot includes channel bring-up, so it is reported alone in
 * `first_ns` and left out of the rest. All zero on non-Jetson
 * builds. The reset clears everything except `first_ns`.
 */
void slm_gpu_sched_dispatch_stats(uint64_t *out_attempts, uint64_t *out_ok,
                                  uint64_t *out_rate_limited);
void slm_gpu_sched_dispatch_stats_reset(void);

struct slm_gpu_sched_timing {
    uint64_t first_ns;
    uint64_t count;
    uint64_t total_ns;
    uint64_t min_ns;
    uint64_t max_ns;
};
void slm_gpu_sched_dispatch_timing(struct slm_gpu_sched_timing *out);

/*
 * Eviction-MLP dispatch — PR-6 of docs/design/gpu-policy-models.md.
 *
 * Runs the page-eviction MLP forward pass on GA10B by dispatching
 * the 9-op pipeline the GPU cold bring-up builds
 * (ga10b_cold_pipelines.c; handoff tagged
 * `pipeline_kind == GA10B_PIPELINE_KIND_EVICTION_QNET`, stored next to
 * the MNIST and sched-MLP handoffs on the same channel). One call scores a whole `select_victim`
 * candidate set (#1020): caller passes `n_rows` rows of
 * SLM_EVICTION_FEATURE_DIM (27) fp32 features in `features`
 * (row-major, `n_rows × 27` floats), the engine writes them into the
 * handoff's input buffer, fires the pipeline once, and fills
 * `scores_out` with `n_rows` fp32 scores in [0, 1] (the sigmoid
 * output of the final layer), in row order. Caller ranks candidates
 * by these scores. The producer stages a fixed batch (`--batch`,
 * default 64 rows) and the GPU always computes all of them; rows
 * beyond `n_rows` are ignored.
 *
 * Returns 0 on success (all `n_rows` scores written), negative rc on
 * failure (`scores_out` contents unspecified):
 *   -1  bad pointer, n_rows == 0 or > SLM_EVICTION_BATCH_MAX_ROWS,
 *       rate-limited, try-lock contended by another GPU dispatch,
 *       breaker open, or the dispatch failed
 *   SLM_GPU_ERR_NO_PIPELINE  no pipeline with an input buffer (`gpu use
 *       eviction on` accepted but the cold bring-up built none); starts
 *       the 50 ms window, as on the sched path
 *   SLM_GPU_ERR_INPUT_TOO_LARGE  n_rows exceeds the rows the producer
 *       staged (e.g. a --batch 1 producer); no GPU work was done
 * On non-Jetson platforms returns -1.
 *
 * Admission control matches the sched path: a 50 ms system-wide
 * rate limit on successful eviction dispatches plus a try-lock so a
 * burst of `select_victim` calls from concurrent allocators on
 * different CPUs fan out cleanly into CPU fallbacks rather than
 * pile up IRQ-off behind the dispatch lock. Failures (including
 * rate-limit rejection) are silent for the caller — it scores every
 * candidate on the CPU (`mlp_predict` in
 * `runtime/src/mm/eviction/mlp.rs`), never a GPU/CPU mix, and the
 * outcome is counted by `slm_gpu_eviction_dispatch_stats` below.
 * The first successful dispatch after boot logs
 * "[INFO] eviction GPU fastpath dispatching". */
#define SLM_EVICTION_FEATURE_DIM     27u
/* Sanity cap on one request; the pipeline's batch (64 rows, see
 * ga10b_cold_pipelines.h) is the real limit. */
#define SLM_EVICTION_BATCH_MAX_ROWS  4096u
int slm_gpu_run_eviction_batch(const float *features, size_t n_rows,
                               float *scores_out);

/*
 * Eviction-MLP GPU dispatch counters (#965), surfaced by
 * `eviction stats`. One attempt per `select_victim` decision (#1020).
 * `attempts` = calls into `slm_gpu_run_eviction_batch`; `ok` =
 * decisions scored entirely on the GPU; `rate_limited` = fallbacks
 * rejected by the 50 ms window; `oversize` = fallbacks whose
 * candidate count exceeded the producer's staged batch. The
 * remaining `attempts - ok - rate_limited - oversize` fell back on a
 * downstream error. Attempts are counted on every platform (the
 * non-Jetson stub counts and fails), so routing is observable under
 * QEMU. Any out pointer may be NULL.
 */
void slm_gpu_eviction_dispatch_stats(uint64_t *out_attempts,
                                     uint64_t *out_ok,
                                     uint64_t *out_rate_limited,
                                     uint64_t *out_oversize);
void slm_gpu_eviction_dispatch_stats_reset(void);

/*
 * Timing of GPU-served eviction dispatches (#965 latency, #1020 batch
 * sizing). Each sample is the wall time of one successful
 * `slm_gpu_run_eviction_batch` dispatch: try-lock, input copy,
 * launch, completion poll and output read, which is also the span
 * run with IRQs masked. The first success after boot also pays for
 * channel bring-up, so it is reported alone in `first_ns` and left
 * out of the rest. `rows_total / count` is the mean rows per timed
 * dispatch. All zero on non-Jetson builds. The stats reset above
 * clears everything except `first_ns`.
 */
struct slm_gpu_eviction_timing {
    uint64_t first_ns;
    uint64_t count;
    uint64_t total_ns;
    uint64_t min_ns;
    uint64_t max_ns;
    uint64_t rows_total;
};
void slm_gpu_eviction_dispatch_timing(struct slm_gpu_eviction_timing *out);

/*
 * GPU dispatch circuit breaker (#552 mitigation).
 *
 * The pipeline dispatches (`slm_gpu_run`, `slm_gpu_run_with_input`,
 * sched, eviction) count consecutive failures over all kinds. After 3
 * in a row the breaker opens and they return -1 immediately, before
 * taking the IRQ-off dispatch lock — preventing the 2-s-per-iteration
 * starvation that wedges the shell when the GPU enters a degraded
 * state (PBDMA accepts the submit, shader silently no-ops).
 *
 * An open breaker closes (gpu_breaker.h has the state machine, #1870):
 *   - after a back-off (10 s, doubling to 10 min) one probe dispatch
 *     goes to the GPU: success closes the breaker, failure opens it
 *     again with the longer back-off;
 *   - `gpu use inference on` and a successful channel recovery call
 *     `slm_gpu_dispatch_breaker_reset`.
 *
 * Not counted, in either direction: slm_gpu_set_input[_fill], and
 * dispatches that never reached the GPU (SLM_GPU_ERR_*).
 *
 * `_reset` waits for the dispatch lock: don't call it with that lock
 * held. `_is_tripped` is true while the breaker is open or probing.
 * Off Jetson nothing dispatches, so the breaker stays closed.
 */
void slm_gpu_dispatch_breaker_reset(void);
bool slm_gpu_dispatch_breaker_is_tripped(void);

/* Test-only seams (`slm_gpu_dispatch_breaker_test_record` /
 * `_test_count`) are intentionally NOT declared here. They live in
 * `kernel/include/slm_ffi_test.h` so production translation units
 * that include slm_ffi.h can't reach them by accident. The unit
 * tests in `kernel/tests/test_gpu_dispatch_breaker.c` include the
 * test header directly. (PR #555 round-3 review.) */

/*
 * Print GPU status to UART (called from Rust shell command).
 */
extern void rust_gpu_print_status(void);

/*
 * Run GPU compute integration tests.
 * Returns: Number of failures (0 = all passed).
 */
extern int rust_gpu_compute_test(void);

/*
 * Run component integration tests.
 * Returns: Number of failures (0 = all passed).
 */
extern int rust_component_test(void);

/*
 * ==========================================================================
 * Test Support Functions (called from Rust tests)
 * ==========================================================================
 */

/*
 * Get a test message queue ID for FFI testing.
 * Creates a queue if needed, returns the queue ID.
 * Returns: Queue ID (non-zero), or 0 if queue creation failed.
 */
uint32_t slm_ffi_get_test_queue(void);

/*
 * ==========================================================================
 * IRQ Control (for Rust-side IRQ-safe locks)
 * ==========================================================================
 */

/*
 * Disable local IRQs and return previous DAIF/EFLAGS state.
 * Paired with slm_irq_restore.
 */
uint64_t slm_irq_save(void);

/*
 * Restore local IRQ state from a prior slm_irq_save().
 */
void slm_irq_restore(uint64_t flags);

/*
 * ==========================================================================
 * SLM (Small Language Model) Loader — Phase SLM, M1
 * ==========================================================================
 *
 * Parallel API to rust_model_load (ONNX) for GGUF-format SLMs.
 * The SLM registry stores parsed metadata (architecture,
 * dimensions, vocab size) without copying weights into the
 * model_mem pool — that arrives in M5 once the decoder needs them.
 */

#define SLM_ARCH_NAME_LEN 16  /* matches Rust SLM_ARCH_LEN */
#define SLM_MODEL_NAME_LEN 32 /* matches Rust SLM_NAME_LEN */

/*
 * C-layout snapshot of an SLM registry entry. Returned by value via
 * rust_slm_get_info; matches the field order of Rust's
 * `SlmModelInfoC`.
 */
typedef struct {
    uint8_t  architecture[SLM_ARCH_NAME_LEN]; /* null-padded ASCII */
    uint8_t  name[SLM_MODEL_NAME_LEN];        /* null-padded ASCII */
    uint32_t block_count;          /* n_layer            */
    uint32_t embedding_length;     /* hidden width       */
    uint32_t head_count;           /* attention heads    */
    uint32_t head_count_kv;        /* GQA KV heads       */
    uint32_t head_dim;             /* per-head dimension */
    uint32_t feed_forward_length;  /* SwiGLU intermediate*/
    uint32_t context_length;       /* trained ctx        */
    uint32_t vocab_size;           /* tokenizer vocab    */
    uint32_t tensor_count;         /* GGUF tensor count  */
    uint32_t source_bytes;         /* on-disk size       */
    float    rope_freq_base;       /* RoPE theta         */
    float    rms_norm_eps;         /* RMSNorm epsilon (#1468) */
    uint32_t rms_norm_eps_from_file; /* 1: from the GGUF key; 0: default 1e-6 */
} SlmModelInfoC;

/* FFI size pin: paired with `const _: () = assert!(size_of::<...>() == 100)`
 * in runtime/src/slm/registry.rs. Layout is 16 + 32 + 10×u32 + 2×f32 + u32
 * = 100 B, all naturally 4-byte aligned. Adding/reordering a field requires bumping
 * both. */
_Static_assert(sizeof(SlmModelInfoC) == 100,
               "SlmModelInfoC must be 100 bytes — Rust mirror in registry.rs has a paired const-assert");

/*
 * Load a GGUF model into the SLM registry.
 * @name: null-terminated model name (clamped to 31 bytes).
 * @data: pointer to GGUF bytes.
 * @data_len: number of bytes at @data.
 * Returns slot index (>= 0) on success, -1 on error.
 */
extern int rust_slm_load(const uint8_t *name, const uint8_t *data, size_t data_len);

/*
 * Like rust_slm_load, but takes ownership of a caller-supplied
 * pmm_alloc_pages(pages) allocation. On success the registry owns
 * the buffer and the caller MUST NOT free it. On failure (-1) the
 * caller still owns `data` and MUST free it. A deferred kill ends the
 * calling task inside this call (#1641), so a caller that a kill does not
 * refuse would lose `data` if the load failed; `slm xload` holds the shell
 * mutation lock, which refuses it.
 *
 * Used by `slm xload` on Jetson-class memory where allocating two
 * order-19 buddies (input + weight buffer) is not possible.
 */
extern int rust_slm_load_take_pages(const uint8_t *name,
                                    uint8_t *data,
                                    size_t pages,
                                    size_t data_len);

/*
 * Unload a SLM by slot index. Returns 0 on success, SLM_ERR_BUSY while a
 * prompt or a GPU program uses it, -1 on error. An idle session without a GPU
 * program does not keep it; its next prompt gets SLM_ERR_STALE_MODEL.
 */
extern int rust_slm_unload(uint32_t index);

/*
 * Snapshot the registry entry at @index into @info.
 * Returns 0 on success, -1 if the slot is empty / out of range.
 */
extern int rust_slm_get_info(uint32_t index, SlmModelInfoC *info);

/*
 * Number of currently-loaded SLMs.
 */
extern uint32_t rust_slm_count(void);

/*
 * Set the GPU dispatch tier for an SLM op kind to Tier::Simt
 * (#714 §B.2). Called once per successfully-probed op_kind from
 * the kernel-side oplib_probe_run() after SASS pool staging; flips
 * the matching TIER_TABLE entry in runtime/src/inference/gpu_slm.rs
 * from the boot default Tier::Cpu so the SLM forward path routes
 * the op through the GPU dispatcher.
 *
 * `op_kind` is one of the SLM_GPU_OP_* enum values defined in
 * <gpu_handoff.h>. Values out of range (>= OpKind::COUNT == 8)
 * return -1 without touching the table; valid values return 0.
 *
 * Lock-free (atomic store inside Rust). Safe to call from any
 * context that can also call uart_printf().
 */
extern int slm_runtime_set_tier_simt(uint32_t op_kind);

/*
 * Readback for the per-op tier table. Returns the current
 * SLM_GPU_TIER_* value for `op_kind`, or -1 on out-of-range. Used by
 * the `slm gpu` shell verb to report which ops are routed through
 * the GPU operator library vs the M4 CPU fallback.
 *
 * Lock-free (atomic load inside Rust). Safe to call from any context
 * that can also call uart_printf().
 */
extern int slm_runtime_get_tier(uint32_t op_kind);

/*
 * SLM-runtime → operator-library RMSNORM dispatch (#714 §B.3).
 *
 * Called from runtime/src/inference/gpu_slm.rs's
 * OperatorLibraryBackend when forward.rs dispatches an RMSNORM
 * op and `select_tier(RmsNorm) == Tier::Simt` (i.e. the boot
 * probe registered the op as GPU-capable).
 *
 *   x_cpu_in     [n_rows × n] FP16, host-readable
 *   gamma_cpu_in [n]          FP16, host-readable
 *   out_cpu_out  [n_rows × n] FP16, host-writable
 *   n_rows       row count (must be > 0)
 *   n            row width (must be > 0; reasonable for 256-strided
 *                reduction inside the SASS kernel)
 *   eps_bits     IEEE 754 FP32 bit pattern for the normalization
 *                epsilon — see RMSNORM cbuf doc in operator_dispatch.h
 *
 * The shim copies CPU input + gamma into the operator library's GPU
 * scratch slots, fires `slm_oplib_dispatch(SLM_GPU_OP_RMSNORM,
 * SIMT, FP16)` through the cold GA10B channel, then copies
 * the GPU output back to `out_cpu_out`.
 *
 * Returns 0 on success, SLM_GPU_ERR_CHANNEL_DOWN when the cold
 * channel is turning dispatchers away (a program past its deadline, a
 * recovery in progress or a failed one, #1171), -1 on:
 *   - the operator library not attached to the cold channel (no
 *     `nvgpu cold`, or its staging failed)
 *   - row dims that don't fit in a 64 KB scratch slot
 *   - GPU dispatch failure (timeout, gr_exception, etc.)
 * Every slm_runtime_dispatch_*_simt below and slm_runtime_stage_weight
 * return SLM_GPU_ERR_CHANNEL_DOWN the same way.
 *
 * The Rust caller treats any non-zero return as
 * `BackendError::NotAvailable` and falls back to the existing CPU NEON
 * path.
 *
 * Jetson-only. On other platforms returns -1 without side effects.
 */
extern int slm_runtime_dispatch_rmsnorm_simt(const void *x_cpu_in,
                                              const void *gamma_cpu_in,
                                              void *out_cpu_out,
                                              uint32_t n_rows,
                                              uint32_t n,
                                              uint32_t eps_bits);

/* Copy `bytes` of operator-library scratch slot `slot` (0: x, 1: gamma,
 * 2: output of the last RMSNorm) out of DRAM, for `nvgpu cold race`
 * (#1186). 0, SLM_GPU_ERR_CHANNEL_DOWN, or -1. Jetson only. */
extern int slm_runtime_oplib_scratch_read(uint32_t slot, void *dst, uint32_t bytes);

/*
 * W2: stage `len` bytes of CPU-resident weight data into the GPU
 * weights pool `nvgpu oplib wpool <MB>` sizes on the cold channel.
 * Returns 0 on success and writes the assigned GPU VA into
 * `*out_gpu_va`; returns -1 (with `*out_gpu_va` left untouched) if:
 *   - any pointer is NULL or `len` is zero,
 *   - no weights pool exists (pool size == 0: QEMU, Pi 5, or no
 *     `nvgpu oplib wpool` on this boot),
 *   - the pool has no gap large enough,
 *   - the copy into the pool's CPU-reachable chunks
 *     (`oplib_wpool_write`) or the GPU L2 evict after it fails. The
 *     space is then given back.
 *
 * Returns SLM_GPU_ERR_CHANNEL_DOWN while the cold channel is down
 * (#1171). The Rust caller (`LoadedSlm::stage_tensor_to_gpu`) treats
 * any non-zero return as "no GPU staging available", logs once per `slm load`, and leaves
 * the tensor name out of `gpu_tensor_map` so forward.rs's hybrid
 * wrappers fall through to the CPU path.
 *
 * Allocation alignment is 256 bytes (matches GA10B QMD granularity
 * and is large enough to keep adjacent tensors in distinct
 * cachelines). Caller does not specify alignment.
 *
 * Single-shot: the FFI takes `g_gpu_dispatch_lock` for the entire
 * (alloc + stage) sequence so a concurrent `slm_runtime_dispatch_*`
 * dispatch can't observe a partially-staged tensor.
 *
 * Jetson-only. On other platforms returns -1 without side effects.
 */
extern int slm_runtime_stage_weight(const void *cpu_bytes,
                                     uint64_t len,
                                     uint64_t *out_gpu_va);

/*
 * Give back what slm_runtime_stage_weight staged: its GPU VA and the same
 * `len` (#1556). Takes `g_gpu_dispatch_lock`; works while the channel is
 * down. Returns 0, or -1 with nothing changed when no staged tensor
 * matches (released already, never staged, or no pool on this platform).
 */
extern int slm_runtime_release_weight(uint64_t gpu_va, uint64_t len);

/*
 * W4: dispatch the EMBEDDING op against a GPU-resident embedding
 * table previously staged via `slm_runtime_stage_weight`. The table
 * is at `table_gpu_va` (size `table_size_bytes` for diagnostic-only
 * shape checks); `token_id` indexes one row. The kernel's GA10B
 * dispatcher writes the FP16 row into a scratch slot, then this
 * shim memcpys it back into `out_cpu_out` (caller's buffer of size
 * `embedding_length * 2` bytes).
 *
 * `table_row_bytes` is the byte width of one row in the Q4_K-packed
 * table (multiple of 144 = EMBEDDING_Q4K_BLOCK_BYTES). For Qwen2.5
 * with embedding_length=1536, table_row_bytes is (1536/256)*144=864.
 *
 * Returns 0 on success. -1 on:
 *   - any null/zero pointer or shape,
 *   - missing v8 handoff or pool empty,
 *   - GPU dispatch failure (timeout, gr_exception),
 *   - output size > 64 KB scratch slot ceiling (caller can split
 *     into smaller chunks if a future model has hidden > 32K).
 *
 * Jetson-only. On other platforms returns -1 without side effects.
 */
extern int slm_runtime_dispatch_embedding_simt(uint64_t table_gpu_va,
                                                uint64_t table_size_bytes,
                                                uint32_t token_id,
                                                void *out_cpu_out,
                                                uint32_t embedding_length,
                                                uint32_t table_row_bytes);

/*
 * W5: dispatch Q4K_DOT against a GPU-resident weight matrix
 * previously staged via `slm_runtime_stage_weight`. Computes
 * `out[N] = W[N×K] · x[K]` where W is Q4_K-packed and x is FP16.
 *
 * Per-call activation staging: x is copied into a scratch slot,
 * the kernel dispatches against (scratch_x_va, weights_gpu_va,
 * scratch_out_va), output FP32 is memcpy'd back into out_cpu_out.
 *
 * Shapes: K must be a multiple of 256 (Q4_K block size). Caller
 * pre-checks `cols % 256 == 0`. K * 2 bytes (FP16 x) + N * 4 bytes
 * (FP32 out) must each fit in one scratch slot (64 KB) — covers
 * Qwen2.5 hidden=1536 and FFN=8960 with room to spare.
 *
 * Returns 0 on success. -1 on null/zero shape, missing handoff,
 * scratch-slot overflow, or GPU dispatch failure.
 *
 * Jetson-only.
 */
extern int slm_runtime_dispatch_q4k_dot_simt(const void *x_cpu_in,
                                              uint64_t weights_gpu_va,
                                              uint64_t weights_size_bytes,
                                              void *out_cpu_out,
                                              uint32_t k,
                                              uint32_t n);

/*
 * W6: dispatch GQA_ATTN using per-call staging of Q/K/V from CPU
 * scratch slots. Q goes to SCRATCH0, K to SCRATCH1, V to SCRATCH2,
 * out shares SCRATCH0 at a sub-page offset (Q is read before out
 * is written, so the slot reuse is safe). FP16 throughout.
 *
 * Shapes:
 *   Q:   [n_head_q × head_dim]            FP16
 *   K/V: [seq_len × n_head_kv × head_dim] FP16
 *   out: [n_head_q × head_dim]            FP16
 *
 * Constraints (caller pre-checks; FFI returns -1 if violated):
 *   - n_head_q must be a multiple of n_head_kv (GQA grouping).
 *   - head_dim ≤ 256 (kernel cap).
 *   - K/V together with seq_len*n_head_kv*head_dim*2 must fit in
 *     a 64 KB scratch slot. Practical cap: seq_len ≤ 128 for
 *     Qwen2.5-1.5B (n_head_kv=2, head_dim=128). Beyond that the
 *     caller falls through to the CPU `gqa_decode_step`.
 *
 * Returns 0 on success, -1 on shape/scratch overflow/dispatch
 * failure. Persistent KV staging (so seq_len isn't capped at the
 * 64 KB scratch ceiling) is a future enhancement gated on the
 * W2 staging backend.
 *
 * Jetson-only.
 */
extern int slm_runtime_dispatch_gqa_attn_simt(const void *q_cpu_in,
                                               const void *k_cpu_in,
                                               const void *v_cpu_in,
                                               void *out_cpu_out,
                                               uint32_t n_head_q,
                                               uint32_t n_head_kv,
                                               uint32_t head_dim,
                                               uint32_t seq_len);

/*
 * W7: dispatch SWIGLU element-wise on `n` FP16 elements:
 *   out[i] = silu(gate[i]) * up[i]
 * Per-call CPU staging: gate → SCRATCH0, up → SCRATCH1, out from
 * SCRATCH2 back into the caller's buffer. n*2 bytes per buffer
 * must fit a 64 KB scratch slot (max n = 32 768 — covers
 * Qwen2.5-1.5B's 8960 intermediate_size).
 *
 * Returns 0 on success, -1 on null/zero shape, scratch-slot
 * overflow, or GPU dispatch failure. Jetson-only.
 */
extern int slm_runtime_dispatch_swiglu_simt(const void *gate_cpu_in,
                                             const void *up_cpu_in,
                                             void *out_cpu_out,
                                             uint32_t n);

/*
 * Per-op GPU dispatch counters. `op_kind` is one of the
 * `SLM_GPU_OP_*` discriminants (RMSNORM=0, ROPE=1, EMBEDDING=2,
 * Q4K_DOT=3, Q4K_GEMM=4, GQA_ATTN=5, SWIGLU=6, LM_HEAD=7).
 *
 * `attempts` counts every entry to the matching
 * `slm_runtime_dispatch_<op>_simt` past arg validation; `ok` counts
 * only successful dispatches (returned 0). The difference is the
 * silent-fallback rate — the rate at which forward.rs's hybrid
 * wrappers dropped back to the CPU NEON kernel because the FFI
 * returned -1. Surfaced via the `slm gpu` shell verb.
 *
 * Pass NULL for either out parameter to skip. Op kinds without a
 * dispatcher (ROPE, Q4K_GEMM, LM_HEAD) always read 0. Counters are
 * unsigned 64-bit so a continuous-inference workload can run for
 * decades without wrap.
 */
extern void slm_runtime_dispatch_stats(uint32_t op_kind,
                                        uint64_t *out_attempts,
                                        uint64_t *out_ok);

/*
 * Zero all `slm_runtime_dispatch_stats` counters. Intended for the
 * shell to call before a fresh benchmark / test pass.
 */
extern void slm_runtime_dispatch_stats_reset(void);

/*
 * Maximum GGUF buffer size accepted by rust_slm_load, in bytes.
 *
 * Single source of truth for the shell's pre-load size gate. Pinned
 * at the Rust registry's MAX_PLAUSIBLE_GGUF_BYTES (2 GiB today; PMM
 * buddy max-order = 19). When #550 lands and the cap rises, the
 * shell picks up the new value automatically.
 */
extern uint64_t rust_slm_max_gguf_bytes(void);

/*
 * Test-only: build a Qwen2.5-shaped GGUF fixture into @out_buf and
 * record the bytes written via @out_size. Returns 0 on success or
 * -1 if the buffer is too small / pointers are null. Used by
 * kernel/tests/test_slm_load.c so the FFI surface can be exercised
 * end-to-end without staging a real GGUF.
 */
extern int rust_slm_test_build_cli_fixture(uint8_t *out_buf,
                                           size_t out_capacity,
                                           size_t *out_size);

/* Test-only: build the smallest model a GPU program can be built from
 * (#1327: one block, hidden and intermediate 256, two heads of 128 on one
 * KV head, vocab 256, Q4_K with a Q6_K ffn_down, zero weights) and load it
 * as `name`. Writes the GGUF size to *out_size. Returns the slot index, or
 * -1. */
extern int rust_slm_test_load_program_fixture(const uint8_t *name,
                                              size_t *out_size);

/* Test-only: the Llama-shaped program fixture (#1431: arch llama, four
 * heads of 64 on one KV head, no Q/K/V biases, tied Q6_K head, rope_freqs,
 * seeded weights), loaded as rust_slm_test_load_program_fixture loads its
 * own. */
extern int rust_slm_test_load_llama_program_fixture(const uint8_t *name,
                                                    size_t *out_size);

/* Test-only: script the logits so greedy sampling produces `ids` in order
 * (looping != 0 repeats them until something stops the prompt, without
 * advancing the KV cache). n == 0 disarms. */
extern int rust_slm_test_script(const uint32_t *ids, size_t n, int looping);

/* Test-only: GPU-tier op count seen by the last scripted forward step. */
extern uint32_t rust_slm_test_script_gpu_ops_seen(void);

extern int rust_slm_test_build_qwen_fixture(
    uint32_t vocab_size,
    uint8_t *out_buf,
    size_t out_capacity,
    size_t *out_size);

/*
 * Test-only: reset the SLM registry to empty. Tests call this
 * between cases so each one starts with a known-empty slot table.
 */
extern void rust_slm_test_reset(void);

/*
 * ==========================================================================
 * SLM Session / Decoder FFI - Phase SLM, M5.2
 * ==========================================================================
 *
 * Per-conversation state and the prefill+decode loop. Builds on the
 * model registry (rust_slm_load above) plus M5.1's KV cache and
 * sampler.
 *
 * Sampler-kind tags - keep in sync with rust_slm_session_open():
 *   0 = Greedy (argmax; ignores temperature/top_k/top_p)
 *   1 = Temperature
 *   2 = TopK
 *   3 = TopP
 *   4 = TopKTopP (the demo default per the spec)
 */
#define SLM_SAMPLER_GREEDY        0u
#define SLM_SAMPLER_TEMPERATURE   1u
#define SLM_SAMPLER_TOP_K         2u
#define SLM_SAMPLER_TOP_P         3u
#define SLM_SAMPLER_TOP_K_TOP_P   4u

/*
 * Per-session telemetry snapshot. Populated by rust_slm_stats().
 */
typedef struct {
    uint32_t prompts_completed;
    uint32_t tokens_in;        /* cumulative prefill tokens         */
    uint32_t tokens_out;       /* cumulative decoded tokens         */
    uint32_t last_stop_reason; /* SLM_STOP_*: why the last prompt ended */
    uint64_t last_ttft_ns;     /* time-to-first-token, last prompt  */
    uint64_t last_decode_ns;   /* total decode time, last prompt    */
} SlmStatsC;

/* FFI size pin: paired with `const _: () = assert!(size_of::<SlmStatsC>() == 32)`
 * in runtime/src/lib.rs. Layout is 4×u32 + 2×u64 = 32 B. */
_Static_assert(sizeof(SlmStatsC) == 32,
               "SlmStatsC must be 32 bytes — Rust mirror in lib.rs has a paired const-assert");

/* Values of SlmStatsC.last_stop_reason. Mirror of Rust's StopReason. */
#define SLM_STOP_NONE          0u  /* no prompt yet                       */
#define SLM_STOP_EOS           1u  /* sampled an end-of-generation token  */
#define SLM_STOP_MAX_TOKENS    2u  /* hit --max                           */
#define SLM_STOP_USER          3u  /* slm stop, Ctrl-C, or the poll cb    */
#define SLM_STOP_CALLBACK      4u  /* the token callback returned 0       */
#define SLM_STOP_CONTEXT_FULL  5u  /* prompt didn't fit, or generation filled it */
#define SLM_STOP_NO_LOGITS     6u  /* forward pass produced nothing       */
#define SLM_STOP_EMPTY_PROMPT  7u  /* empty text; nothing ran             */

/* slm launch --gpu. Mirror of Rust's GpuMode. */
#define SLM_GPU_AUTO  0u  /* follow the tier table, CPU fallback per op   */
#define SLM_GPU_CPU   1u  /* never dispatch to the GPU for this session   */
#define SLM_GPU_ON    2u  /* GPU program or nothing: launch refuses without one */

/* rust_slm_prompt_ex flag: tokenize the text as given, mapping special
 * token names such as <|im_start|> to their ids, instead of rendering
 * the chat template around it. */
#define SLM_PROMPT_RAW  1u

/*
 * Session configuration and live state. Populated by
 * rust_slm_session_info().
 */
typedef struct {
    uint32_t gpu_mode;     /* SLM_GPU_*                                     */
    uint32_t threads;      /* --threads as given; a step uses at most the CPUs there are */
    uint32_t gpu_ops;      /* ops the tier table sends to the GPU now; 0 under --gpu cpu */
    uint32_t gpu_tensors;  /* weight tensors staged in GPU memory           */
    uint32_t max_ctx;
    uint32_t kv_len;
    uint32_t busy;         /* non-zero while a prompt runs on this session  */
    uint32_t stopped;      /* non-zero if the last prompt was stopped       */
} SlmSessionInfoC;

_Static_assert(sizeof(SlmSessionInfoC) == 32,
               "SlmSessionInfoC must be 32 bytes — Rust mirror in lib.rs has a paired const-assert");

/*
 * Token-emission callback. Invoked once per decoded token (prefill
 * is silent, and the end-of-generation token ends the prompt without a
 * call). `user` is the opaque pointer the caller passed to
 * rust_slm_prompt. `bytes`/`bytes_len` is complete UTF-8 (do NOT retain
 * the pointer past return): a token ending inside a multi-byte sequence
 * passes what's complete so far, possibly nothing, and the next call
 * carries the rest. If output ends part-way through a sequence, one last
 * call with token_id == SLM_TOKEN_ID_FLUSH passes U+FFFD; that call
 * isn't a model token. Return non-zero to continue, zero to stop
 * generation early.
 */
#define SLM_TOKEN_ID_FLUSH  0xFFFFFFFFu

typedef int32_t (*RustSlmTokenCb)(
    void *user,
    uint32_t token_id,
    const uint8_t *bytes,
    size_t bytes_len);

/*
 * Open a session over a loaded SLM.
 *
 * @model_handle: slot index returned by rust_slm_load().
 * @max_ctx: caller-chosen context ceiling (capped at the model's
 *           trained context_length).
 * @sampler_kind: one of the SLM_SAMPLER_* constants.
 * @temperature, @top_k, @top_p: sampler parameters (ignored by
 *           Greedy).
 * @seed: PRNG seed for reproducibility (xorshift64; 0 is replaced
 *           with 1 because the algorithm has a fixed point at 0).
 * Returns the session id (>= 0) on success, -1 on error
 * (model not loaded, KV-cache allocation failed, session table
 * full, unknown sampler kind).
 */
extern int32_t rust_slm_session_open(
    uint32_t model_handle,
    uint32_t max_ctx,
    uint32_t sampler_kind,
    float temperature,
    uint32_t top_k,
    float top_p,
    uint64_t seed);

/*
 * Close a session, releasing its slot.
 * Returns 0 on success, -1 on bad session id, SLM_ERR_BUSY while a
 * prompt runs on it.
 */
extern int32_t rust_slm_session_close(uint32_t session_id);

/*
 * Reset a session's KV cache and counters for a fresh
 * conversation. Returns 0 on success, -1 on bad session id,
 * SLM_ERR_BUSY while a prompt runs on it.
 */
extern int32_t rust_slm_session_reset(uint32_t session_id);

/*
 * Apply `slm launch --gpu` / `--threads` to an open session.
 *
 * @gpu_mode: one of the SLM_GPU_* constants. SLM_GPU_CPU holds every op
 *           on the CPU tier for the duration of each prompt.
 * @threads: 1..64. The CPUs a forward step on the CPU path may use
 *           (cpu_par.h, #1170). More than there are is the same as all.
 *           The output does not depend on it.
 * Returns 0 on success, -1 on a bad argument or session id,
 * SLM_ERR_BUSY while a prompt runs on it.
 */
/* ---------------------------------------------------------------------------
 * Hybrid-op backend counters (#1349), runtime/src/slm/backend_stats.rs.
 *
 * Each per-op hybrid wrapper in forward.rs (the ForwardPath::PerOp path)
 * records, per call, which backend ran: the GPU operator library, or the
 * CPU and why. Relaxed atomics, no lock, no console output; `slm gpu ops`
 * prints them. The counters are global across sessions.
 * ------------------------------------------------------------------------- */
#define SLM_HYBRID_OP_RMSNORM    0u
#define SLM_HYBRID_OP_EMBEDDING  1u
#define SLM_HYBRID_OP_GQA_ATTN   2u
#define SLM_HYBRID_OP_Q4K_DOT    3u
#define SLM_HYBRID_OP_SWIGLU     4u
#define SLM_HYBRID_OP_COUNT      5u

#define SLM_HYBRID_GPU           0u  /* GPU operator library ran */
#define SLM_HYBRID_CPU_PATH      1u  /* CPU: session not on the per-op path */
#define SLM_HYBRID_CPU_TIER      2u  /* CPU: tier table says CPU */
#define SLM_HYBRID_CPU_SHAPE     3u  /* CPU: shape/quant outside the kernel */
#define SLM_HYBRID_CPU_UNSTAGED  4u  /* CPU: weight not staged on the GPU */
#define SLM_HYBRID_ERR_BADSHAPE  5u  /* CPU after GPU: dispatcher refused shape */
#define SLM_HYBRID_ERR_NOCHANNEL 6u  /* CPU after GPU: SLM_GPU_ERR_CHANNEL_DOWN */
#define SLM_HYBRID_ERR_DISPATCH  7u  /* CPU after GPU: dispatch FFI failed */
#define SLM_HYBRID_OUTCOME_COUNT 8u

/* Calls of `op` that ended in `outcome` since the last reset (0 for an
 * unknown op or outcome). */
extern uint64_t rust_slm_backend_count(uint32_t op, uint32_t outcome);
/* Outcome of the last call of `op`, -1 before the first call. */
extern int32_t rust_slm_backend_last(uint32_t op);
/* Last failing dispatch FFI return code for `op` (ERR_DISPATCH), 0 if none. */
extern int32_t rust_slm_backend_last_rc(uint32_t op);
extern void rust_slm_backend_reset(void);

/* ---------------------------------------------------------------------------
 * Program-fixture reference check (#1336), runtime/src/slm/fixture_check.rs.
 *
 * On the fixture rust_slm_test_load_program_fixture loads: a fixed prompt
 * and SLM_FIXTURE_STEPS greedy steps on the CPU path (host-pinned tokens,
 * and every top-2 gap at least the floor or the fixture is degenerate), on
 * the naive FP32 reference (runtime/src/slm/naive_ref.rs, independent of
 * the GPU program's plan), on the GPU program (when the boot has a program
 * backend; held to the naive reference) and on the per-op path. Test-only.
 * ------------------------------------------------------------------------- */
#define SLM_FIXTURE_STEPS 8u

#define SLM_FIXTURE_PROG_RAN        0
#define SLM_FIXTURE_PROG_NO_BACKEND 1
#define SLM_FIXTURE_PROG_FAILED     2

#define SLM_FIXTURE_FAIL_CPU_REFERENCE  (1u << 0)
#define SLM_FIXTURE_FAIL_DEGENERATE     (1u << 1)  /* a CPU top-2 gap under the floor */
#define SLM_FIXTURE_FAIL_PROG_LOGITS    (1u << 2)  /* GPU program vs naive, first step */
#define SLM_FIXTURE_FAIL_PROG_TOKENS    (1u << 3)  /* GPU program picks vs naive */
#define SLM_FIXTURE_FAIL_PEROP_LOGITS   (1u << 4)
#define SLM_FIXTURE_FAIL_PEROP_TOKENS   (1u << 5)
#define SLM_FIXTURE_FAIL_PROG_CPU_TOKENS (1u << 6) /* GPU program picks vs CPU */
#define SLM_FIXTURE_FAIL_NAIVE_VS_CPU   (1u << 7)  /* naive vs CPU: Q8_K bound or picks */
#define SLM_FIXTURE_FAIL_NAIVE_RUN      (1u << 8)

typedef struct {
    uint32_t failures;              /* SLM_FIXTURE_FAIL_* of the arms that ran */
    int32_t program_rc;             /* SLM_FIXTURE_PROG_* */
    int32_t tolerance_milli;        /* GPU program vs naive, max-abs first-step logits */
    int32_t min_gap_milli;          /* CPU top-2 gap floor */
    int32_t cpu_min_gap_milli;
    int32_t program_max_abs_micro;  /* vs naive; -1: arm did not run */
    uint32_t program_max_abs_at;
    int32_t naive_cpu_max_abs_micro;
    int32_t naive_cpu_bound_milli;
    int32_t perop_max_abs_micro;    /* vs CPU */
    uint32_t perop_max_abs_at;
    uint32_t perop_rmsnorm_gpu;     /* per-op arm only: RMSNorm calls on the GPU */
    uint32_t perop_rmsnorm_calls;   /* per-op arm only: all RMSNorm calls */
    uint32_t perop_gqa_gpu;
    uint32_t perop_gqa_calls;
    uint32_t cpu[SLM_FIXTURE_STEPS];
    uint32_t naive[SLM_FIXTURE_STEPS];
    uint32_t program[SLM_FIXTURE_STEPS];
    uint32_t perop[SLM_FIXTURE_STEPS];
    int32_t cpu_gap_milli[SLM_FIXTURE_STEPS];
} SlmFixtureCheckReport;
_Static_assert(sizeof(SlmFixtureCheckReport) == 220u,
               "SlmFixtureCheckReport must match runtime FixtureCheckReport");

/* Which program fixture the model is (it picks the pinned CPU tokens):
 * rust_slm_test_load_program_fixture's qwen2 one, or
 * rust_slm_test_load_llama_program_fixture's Llama-shaped one (#1431). */
#define SLM_FIXTURE_QWEN2 0u
#define SLM_FIXTURE_LLAMA 1u

/* 0 when it ran (verdict in *out), -1 bad argument (or fixture), -2 the CPU
 * or per-op arm could not run. */
extern int32_t rust_slm_fixture_check(uint32_t model, uint32_t fixture, SlmFixtureCheckReport *out);

/* Returned by rust_slm_session_configure for --gpu on without a program. */
#define SLM_ERR_GPU_PROGRAM  (-16)

/* Returned for a session whose task was killed without its cleanup (#1641,
 * kill_defer.h): the session is lost. rust_slm_session_close frees its slot;
 * then open a new one. */
#define SLM_ERR_NEEDS_RELOAD (-17)

/* Returned by a prompt or rust_slm_session_configure for a session whose model
 * was unloaded, also when another model was loaded into the same slot since
 * (#1159). Close the session and open one on a loaded model. */
#define SLM_ERR_STALE_MODEL  (-18)

/* 1 if this session answers SLM_ERR_NEEDS_RELOAD, 0 if not, -1 on a bad id.
 * Same short lock as rust_slm_session_busy. */
extern int32_t rust_slm_session_needs_reload(uint32_t session_id);

/* Give back what killed tasks still hold: the prompt gate, the model registry
 * lock, session slots (SLM_ERR_NEEDS_RELOAD from then on, one console line
 * each). Touches only what belongs to a task that never runs again, so any
 * task may call it at any time. task_kill_deferring() does after each kill;
 * a prompt, and most calls that take a session or a model, before they
 * start. Returns 1 if it found anything. */
extern uint32_t rust_slm_recover_killed(void);

/* Where a session's forward steps run. */
#define SLM_PATH_PROGRAM 0u
#define SLM_PATH_PER_OP  1u
#define SLM_PATH_CPU     2u

typedef struct {
    uint32_t path;          /* SLM_PATH_* */
    uint32_t launches;      /* per decode step */
    uint32_t barriers;
    uint32_t max_batch;     /* prefill rows per step, 0 off the program */
    uint32_t weights_big;   /* weights mapped with 64 KB PTEs */
    uint32_t pad;
    uint64_t arena_bytes;
    uint64_t gpu_tokens;    /* tokens run on the program, kept after a fallback */
    uint64_t cpu_tokens;    /* tokens run by forward_one */
    uint64_t gpu_us_per_token;
    char note[96];          /* why the session isn't on the program; may be "" */
} SlmSessionGpuC;

extern int32_t rust_slm_session_gpu_info(uint32_t session_id, SlmSessionGpuC *out);

/* Op classes of SlmTelemetryC.classes. Mirror of Rust's OpClass. */
enum {
    SLM_OPCLASS_EMBED = 0,
    SLM_OPCLASS_RMSNORM,
    SLM_OPCLASS_MM_ATTN,    /* Q, K, V, output projections */
    SLM_OPCLASS_ROPE,
    SLM_OPCLASS_GQA,
    SLM_OPCLASS_MM_MLP,     /* gate, up, down; on the CPU path also SwiGLU */
    SLM_OPCLASS_SWIGLU,
    SLM_OPCLASS_ADD,
    SLM_OPCLASS_LM_HEAD,
    SLM_OPCLASS_COUNT,
};

/* SlmOpClassC.tier: Rust's gpu_slm::Tier. */
#define SLM_TIER_HMMA 1u
#define SLM_TIER_SIMT 2u
#define SLM_TIER_CPU  3u

/* A figure with no real source right now. */
#define SLM_TELEMETRY_NA 0xFFFFFFFFu

typedef struct {
    uint64_t last_ns;   /* in the last profiled token */
    uint64_t total_ns;  /* over this prompt's profiled tokens */
    uint32_t ops;       /* per token */
    uint32_t tier;      /* SLM_TIER_* */
} SlmOpClassC;

/* Live figures for `slm stats`. Mirror of runtime/src/slm/telemetry.rs. */
typedef struct {
    uint32_t running;       /* a prompt is running; figures are live */
    uint32_t consistent;    /* 0: every read try overlapped a write */
    uint32_t profile;       /* --profile armed */
    uint32_t path;          /* SLM_PATH_* */
    uint32_t stop_reason;   /* SLM_STOP_*, NONE while running */
    uint32_t kv_used;
    uint32_t max_ctx;
    uint32_t prompts;
    uint64_t tokens_in;
    uint64_t tokens_out;
    uint64_t oov_pieces;    /* text pieces with no vocab entry, over the session */
    /* This prompt, or the last one. */
    uint64_t ttft_ns;
    uint64_t prefill_tokens;
    uint64_t prefill_ns;
    uint64_t decode_tokens;
    uint64_t decode_ns;
    uint64_t itl_count;     /* forward steps since the first token */
    uint64_t itl_min_ns;
    uint64_t itl_avg_ns;
    uint64_t itl_max_ns;
    uint64_t itl_last_ns;
    uint64_t itl_rolling_ns; /* mean of the last 32 */
    uint64_t peak_resident_bytes; /* weights + KV + GPU arena */
    /* GPU, this prompt, from the semaphore timestamps. */
    uint64_t gpu_prefill_steps; /* before the first token; inside ttft_ns */
    uint64_t gpu_prefill_ns;
    uint64_t gpu_decode_steps;  /* after it; inside decode_ns */
    uint64_t gpu_decode_ns;
    uint64_t gpu_last_ns;
    uint64_t gpu_wait_us;
    uint64_t gpu_evict_us;
    /* Per decode token, from the plan. */
    uint32_t launches;
    uint32_t barriers;
    uint32_t marks;
    uint32_t ops_tier1;
    uint32_t ops_tier2;
    uint32_t ops_cpu;
    uint64_t weight_bytes;  /* quantized weights the matmuls read */
    uint64_t kv_read_bytes; /* K and V GQA reads at the current position */
    uint64_t mma;
    uint64_t arena_bytes;
    uint64_t profiled_tokens;
    uint64_t matmul_avg_ns;
    uint32_t tc_issue_bp;     /* mma issue time / matmul wall, 0.01 %, or NA */
    uint32_t tc_mac_share_bp; /* tensor-core share of MACs, 0.01 %, or NA */
    SlmOpClassC classes[SLM_OPCLASS_COUNT];
} SlmTelemetryC;

_Static_assert(sizeof(SlmTelemetryC) == 504,
               "SlmTelemetryC has a Rust mirror with a paired const-assert");

extern int32_t rust_slm_telemetry(uint32_t session_id, uint64_t gpc_hz, SlmTelemetryC *out);
extern int32_t rust_slm_telemetry_profile(uint32_t session_id, uint32_t on);
extern uint64_t rust_slm_telemetry_token_cost_ns(void);

typedef struct {
    uint32_t steps;
    int32_t first_bad_step;     /* first logit over tolerance, -1 if none */
    int32_t first_bad_index;
    /* Thousandths: kernel C has no floating point. */
    int32_t first_bad_got_milli;
    int32_t first_bad_want_milli;
    int32_t max_err_milli;
    uint32_t argmax_matches;    /* steps whose top token is llama.cpp's */
    int32_t exact_first_bad_step;  /* first over 0.1 from the exact CPU reference, or -1 */
    int32_t exact_max_err_milli;
    uint64_t gpu_us_per_token;
} SlmGpuGoldenReport;

typedef struct {
    uint32_t launches;
    uint32_t bad_elements;  /* over 1% from the CPU's result */
    uint64_t gpu_ns;
    uint64_t wait_us;
    uint64_t evict_us;
} SlmGpuSmokeReport;

/* Make the next launch's decode program fail: 0 none, 1 hang, 2 MMU fault. */
extern void rust_slm_gpu_set_inject(uint32_t kind);

/* Per-step times and per-kernel GPU time to the console. 0, -1 if the
 * session isn't on a GPU program, or SLM_ERR_BUSY while a prompt runs on it. */
extern int32_t rust_slm_session_gpu_profile(uint32_t session_id);

/* Layer `layer` op by op, GPU program against the CPU path, at the last
 * outcheck prompt position (#1431). First diverging point (0 embedding,
 * 1 + k point k of the layer), -1 if none, -2 if it could not run. */
extern int32_t rust_slm_gpu_actdiff(uint32_t model, uint32_t layer);

/* Every kernel on `model`'s shapes against its CPU reference. Failed checks, or -1. */
extern int32_t rust_slm_gpu_opcheck(uint32_t model, uint32_t simt);

/* A chain of n RMSNorm launches in one program. 0, or -1 (console says why). */
extern int32_t rust_slm_gpu_smoke(uint32_t n, uint32_t width, SlmGpuSmokeReport *out);

/* Compare a program on `model` with a *_greedy.rec fixture. 0, or -1 when
 * the program couldn't run (the console says why). */
extern int32_t rust_slm_gpu_golden(uint32_t model, const uint8_t *rec, size_t rec_len,
                                   uint32_t batched, SlmGpuGoldenReport *out);

/* Barrier kind and flags for the next launch (see kernel/include/slm_prog.h). */
extern void rust_slm_gpu_set_options(uint32_t barrier, uint32_t flags);

/* Apply --gpu and --threads. 0, SLM_ERR_GPU_PROGRAM or SLM_ERR_STALE_MODEL
 * (above), SLM_ERR_BUSY while a prompt runs on the session, or -1: a bad
 * argument, no such session, or no memory for the KV cache of a session that
 * leaves the GPU program. A rust_slm_stop meanwhile changes nothing: it does
 * not end a GPU program build, nor the next prompt (#1864). */
extern int32_t rust_slm_session_configure(uint32_t session_id,
                                          uint32_t gpu_mode,
                                          uint32_t threads);

/* Fill *out with a session's configuration and live state. Works while a
 * prompt runs. Returns 0 on success, -1 on NULL pointer / bad session id. */
extern int32_t rust_slm_session_info(uint32_t session_id, SlmSessionInfoC *out);

/* 1 if a prompt is running on this session, 0 if not, -1 on bad session id.
 * Takes no lock that a running prompt holds for long. */
extern int32_t rust_slm_session_busy(uint32_t session_id);

/* Number of ops the tier table currently routes to the GPU (out of 8). */
extern uint32_t rust_slm_gpu_tier_ops(void);

/*
 * Stop poll for rust_slm_prompt_ex, called before every forward step
 * (prefill included). Return non-zero to stop as rust_slm_stop would.
 */
typedef int32_t (*RustSlmPollCb)(void *user);

/*
 * Run a prompt against an open session. The decoder calls `cb`
 * once per emitted token; returning 0 from the callback stops
 * generation early.
 *
 * @prompt / @prompt_len: UTF-8 prompt bytes. `prompt` may be NULL
 *           when @prompt_len == 0.
 * @flags: (_ex only) SLM_PROMPT_RAW tokenizes the text as given.
 *           Without it the text is a user turn in the chat template;
 *           the plain rust_slm_prompt always does that.
 * @max_new_tokens: cap on decoded tokens. 0 = unlimited (until
 *           EOS, the cooperative stop flag, or the cache fills).
 * @cb: token callback (see RustSlmTokenCb above).
 * @poll: (_ex only) stop poll, or NULL.
 * @user: opaque cookie passed to the callbacks.
 *
 * The session lock is not held during the decode, so rust_slm_stop,
 * rust_slm_stats and rust_slm_session_info work from another task
 * meanwhile. SlmStatsC.last_stop_reason says why the prompt ended.
 *
 * Returns 0 when the prompt ran, including when it stopped early or
 * didn't fit in the context (SLM_STOP_CONTEXT_FULL). -1 on error (NULL
 * pointer when length is non-zero, invalid UTF-8, no such session, or the
 * Rust heap can't hold the prompt's buffers).
 * SLM_ERR_BUSY when a prompt is already running on any session.
 * SLM_ERR_NEEDS_RELOAD when the session was lost with a killed task.
 * SLM_ERR_STALE_MODEL when the session's model was unloaded.
 */
extern int32_t rust_slm_prompt(
    uint32_t session_id,
    const uint8_t *prompt,
    size_t prompt_len,
    uint32_t max_new_tokens,
    RustSlmTokenCb cb,
    void *user);

extern int32_t rust_slm_prompt_ex(
    uint32_t session_id,
    const uint8_t *prompt,
    size_t prompt_len,
    uint32_t flags,
    uint32_t max_new_tokens,
    RustSlmTokenCb cb,
    RustSlmPollCb poll,
    void *user);

/*
 * Cooperative-cancel signal for an in-flight rust_slm_prompt call.
 * Sets the session's stop flag; the decoder honours it before its next
 * forward step. Safe from any task while the prompt runs. Stopping an
 * idle session does nothing. Returns 0 on success, -1 on bad session id.
 */
extern int32_t rust_slm_stop(uint32_t session_id);

/*
 * 1 if the calling task runs a prompt, so that every other prompt is refused
 * until it ends; 0 if not, also after its own prompt was refused (#1814).
 */
extern int32_t rust_slm_prompt_is_mine(void);

/*
 * The same four calls, only on the session opened as `seq`
 * (rust_slm_session_open_seq; 0 means any). The check and the use happen
 * under the session table lock, so the slm-runner can't act on a session
 * a shell closed and reopened in its slot meanwhile (#1171, the race
 * #475 W8's check-then-use left). A mismatch returns -1, as an empty slot.
 */
extern int32_t rust_slm_session_close_seq(uint32_t session_id, uint64_t seq);
extern int32_t rust_slm_session_reset_seq(uint32_t session_id, uint64_t seq);
extern int32_t rust_slm_stop_seq(uint32_t session_id, uint64_t seq);
extern int32_t rust_slm_prompt_ex_seq(
    uint32_t session_id,
    uint64_t seq,
    const uint8_t *prompt,
    size_t prompt_len,
    uint32_t flags,
    uint32_t max_new_tokens,
    RustSlmTokenCb cb,
    RustSlmPollCb poll,
    void *user);

/*
 * Snapshot a session's telemetry counters into *out. Works while a
 * prompt runs: the counters are then as of its start.
 * Returns 0 on success, -1 on NULL pointer / bad session id.
 */
extern int32_t rust_slm_stats(uint32_t session_id, SlmStatsC *out);

/* ---- GPU program submission (#475, Jetson; slm_ffi.c) ----
 *
 * The backend half of kernel/gpu/slm_prog.c: everything that touches
 * the dispatch lock. See g_chan in slm_ffi.c. */
int slm_gpu_prog_submit(uint64_t gp_entry, const volatile void *end_slot, uint32_t end_payload,
                        uint32_t timeout_ms);
void slm_gpu_prog_finished(void);
int slm_gpu_prog_l2_evict(void);
void slm_gpu_prog_dump_fault(void);

/* ---- Cold channel recovery (#1171, Jetson UEFI-direct; slm_ffi.c) ----
 *
 * slm_gpu_channel_recover shuts every dispatcher out (they take their
 * CPU path, SLM_GPU_ERR_CHANNEL_DOWN), ends a program flight, runs
 * ga10b_cold_recover with IRQs on and no spinlock held, then puts the
 * channel back UP (new epoch, breaker reset, every kind's warmup armed
 * again) or leaves it DEAD. Task context only: it waits for seconds at
 * worst. Must not be called with slm_prog's lock held by someone else's
 * program (slm_prog's own timeout path holds it, which is the point).
 * `t_timeout_ns` is when the failure was seen (slm_get_time_ns), for
 * the per-consumer latency the race test reports; `why` is a
 * SLM_GPU_RECOVER_* code. Prints one line. Returns 0 if the channel
 * works again (its probe passed), -1 if it is DEAD or a recovery was
 * already running, -2 when this boot has no cold channel. */
#define SLM_GPU_RECOVER_STEP_TIMEOUT 1u
#define SLM_GPU_RECOVER_EVICT        2u
#define SLM_GPU_RECOVER_MANUAL       3u
#define SLM_GPU_RECOVER_MANUAL_L2    4u   /* level 2 only (testing) */
#define SLM_GPU_RECOVER_MANUAL_L1    5u   /* level 1 only (testing) */
int slm_gpu_channel_recover(uint32_t why, uint64_t t_timeout_ns);

struct slm_gpu_recovery_rec {
    uint32_t epoch;             /* channel epoch after this recovery */
    uint32_t why;               /* SLM_GPU_RECOVER_* */
    int32_t rc;                 /* 0 ok, else ga10b_cold_recover's code */
    int32_t level;              /* 1 channel reset, 2 GR engine reset */
    int32_t l1_rc, l2_rc;
    uint32_t latched, probe_failed;
    uint64_t t_timeout_ns, t_begin_ns, t_end_ns;
    uint32_t chram, chram_after, eng_status0, pbdma_status, pbdma_intr0;
    uint32_t gr_status, gr_intr, gr_exception, fecs_mb0, fecs_mb6;
    uint32_t fault_status, fault_info, fault_addr_lo;
    uint32_t opts;
    uint32_t eng_status_fail, pbdma_status_fail, gr_status_fail;
    uint32_t fecs_mb0_fail, fecs_mb6_fail, fecs_ctx_fail;
};
#define SLM_GPU_RECOVERY_LOG 64u
/* Recoveries so far (all, including failed ones) and record `i` of
 * them (0 = first); 0 when `i` has rolled out of the log. */
uint32_t slm_gpu_recovery_count(void);
int slm_gpu_recovery_get(uint32_t i, struct slm_gpu_recovery_rec *out);
/* Channel mode (enum gpu_chan_mode) and epoch, read without the lock. */
uint32_t slm_gpu_channel_mode(void);
uint32_t slm_gpu_channel_epoch(void);

#endif /* SLM_FFI_H */
