/*
 * sched_ai.c - AI scheduling policy implementations for SLM-OS
 *
 * Provides sched_policy_ops for MLP and PPO models. Each policy:
 *   1. Saves FP register state (may be called from IRQ context)
 *   2. Extracts the 108-dim state vector from kernel data
 *   3. Runs neural network inference
 *   4. Validates the action (core in range, not isolated)
 *   5. Falls back to heuristic on invalid actions
 *   6. Applies priority adjustment and preempt flag
 *   7. Restores FP register state
 *
 * This file is compiled WITHOUT -mgeneral-regs-only, so FP/NEON
 * instructions are available.
 */

#include "sched_policy.h"
#include "fp_context.h"
#include "admin_telemetry.h"
#include "ai_inference.h"
#include "ai_policy_hailo.h"
#include "ai_state.h"
#include "ai_types.h"
#include "inference_device.h"
#include "latency_hist.h"
#include "rate_ewma.h"
#include "sched.h"
#include "sched_trace_ai.h"
#include "smp.h"
#include "spinlock.h"
#include "task.h"
#include "slm_ffi.h"
#include "debug.h"
#include <string.h>

/* Per-policy statistics */
struct ai_policy_stats {
    uint32_t decisions;
    uint32_t fallbacks;
    uint64_t total_latency_ns;
    uint32_t action_hist[AI_SCHED_N_ACTIONS];  /* Per-action index counts */
    /* Admin & telemetry suite (M1): bucketed decision-latency
     * histogram + smoothed events-per-second rate. Updated from
     * `ai_assign_cpu_common`; surfaced via `sched_ai_get_rate_stats`
     * + `slm.sched_decision_rate()` / `slm.latency_histogram()`. */
    struct latency_hist latency_hist;
    struct rate_ewma decision_rate;
    struct rate_ewma fallback_rate;
};

/* Audit F-08 (2026-04-24): static stack budget for the Hailo policy
 * transport buffers. Policy state quantizes to AI_STATE_DIM int8s but
 * the HEF transport may pad up. 256 bytes each comfortably covers the
 * known scheduler HEFs while keeping the per-call stack frame under 1
 * KB combined with FP_CONTEXT_SAVE. Promoted to file scope per code
 * review on PR #355 so the budget is discoverable from a single
 * location instead of buried in a function. */
#define HAILO_AI_TRANSPORT_MAX  256u

static struct ai_policy_stats ai_mlp_stats;
static struct ai_policy_stats ai_ppo_stats;

/* ============================================================================
 * Shared logic
 * ============================================================================ */

/*
 * Common assign_cpu implementation. Extracts state, runs inference,
 * validates and applies the action.
 *
 * @task:       Task being assigned
 * @infer_fn:   ai_schedule_mlp or ai_schedule_ppo
 * @stats:      Per-policy statistics to update
 *
 * Returns: target CPU ID
 */
static uint32_t ai_assign_cpu_common(
    struct task *task,
    int (*infer_fn)(const float *, struct ai_sched_action *),
    struct ai_policy_stats *stats,
    char policy_id)
{
    FP_CONTEXT_SAVE();

    float state[AI_STATE_DIM];
    struct ai_sched_action action;

    uint64_t t0 = slm_get_time_ns();

    ai_extract_state(state);

    int ret = infer_fn(state, &action);

    uint64_t t1 = slm_get_time_ns();
    uint64_t dt = (t1 > t0) ? (t1 - t0) : 0u;
    stats->total_latency_ns += dt;
    stats->decisions++;
    /* M1: bucketed latency + smoothed decision rate. Same write
     * site as `decisions++`; see latency_hist.h for the
     * single-writer contract. */
    latency_hist_record(&stats->latency_hist, dt);
    rate_ewma_tick(&stats->decision_rate, t1);

    /* Record action in histogram (inverse of ai_decode_action) and
     * stash on the task for slm.ai_sched_decision introspection (#211). */
    if (ret >= 0) {
        int idx = action.core_assignment * AI_ACTIONS_PER_CORE
                + action.priority_adj * AI_SCHED_PREEMPT_OPTS
                + action.preempt;
        if (idx >= 0 && idx < AI_SCHED_N_ACTIONS) {
            stats->action_hist[idx]++;
            task->last_ai_action = idx;
        }
    }

    if (ret < 0) {
        stats->fallbacks++;
        rate_ewma_tick(&stats->fallback_rate, t1);
        admin_telemetry_record_ai_decision(policy_id, 0u, 0u, 0u, dt, true);
        FP_CONTEXT_RESTORE();
        return sched_policy_heuristic.assign_cpu(task);
    }

    /* Validate action against runtime constraints */
    if (!ai_validate_action(&action, cpu_count) ||
        (sched_is_core_isolated(action.core_assignment) &&
         task->cpu_affinity == CPU_AFFINITY_ANY)) {
        stats->fallbacks++;
        rate_ewma_tick(&stats->fallback_rate, t1);
        admin_telemetry_record_ai_decision(policy_id, 0u, 0u, 0u, dt, true);
        FP_CONTEXT_RESTORE();
        return sched_policy_heuristic.assign_cpu(task);
    }

    /* Priority: record the model's lower/keep/raise as the task's level
     * until its next decision (#1069). Writing effective_priority here,
     * as this code used to, was overwritten by update_deadline_boost on
     * enqueue before it ever ordered a run queue.
     *
     * Preempt has no priority effect. In the training simulator it only
     * displaces a lower-priority task already running on the target
     * core; the kernel has no safe hook for that from assign_cpu, so it
     * is not acted on yet (tracked in #1077). */
    sched_ai_apply_priority_action(task, action.priority_adj);

    /* Successful AI decision — emit tel.aix audit sample. */
    admin_telemetry_record_ai_decision(policy_id,
                                       action.core_assignment,
                                       action.priority_adj,
                                       action.preempt,
                                       dt, false);

    FP_CONTEXT_RESTORE();
    return action.core_assignment;
}

/* ============================================================================
 * MLP policy
 * ============================================================================ */

static int ai_mlp_init(void)
{
    ai_mlp_stats.decisions = 0;
    ai_mlp_stats.fallbacks = 0;
    ai_mlp_stats.total_latency_ns = 0;
    for (int i = 0; i < AI_SCHED_N_ACTIONS; i++) {
        ai_mlp_stats.action_hist[i] = 0;
    }
    latency_hist_reset(&ai_mlp_stats.latency_hist);
    rate_ewma_init(&ai_mlp_stats.decision_rate, 0);
    rate_ewma_init(&ai_mlp_stats.fallback_rate, 0);

    /* Validate weight dimensions match expected architecture */
    _Static_assert(AI_MLP_LAYER0_IN == AI_STATE_DIM,
        "MLP layer 0 input must match state dimension");
    _Static_assert(AI_MLP_LAYER3_OUT == AI_SCHED_N_ACTIONS,
        "MLP layer 3 output must match action count");

    /* Run a self-test inference to verify linkage */
    FP_CONTEXT_SAVE();

    float state[AI_STATE_DIM];
    struct ai_sched_action action;
    for (int i = 0; i < AI_STATE_DIM; i++) state[i] = 0.0f;

    int ret = ai_schedule_mlp(state, &action);

    FP_CONTEXT_RESTORE();

    if (ret < 0) {
        WARN("AI MLP: self-test inference failed");
        return -1;
    }

    INFO("AI MLP: policy initialized (self-test passed)");
    return 0;
}

static void ai_mlp_shutdown(void)
{
    if (ai_mlp_stats.decisions > 0) {
        uint64_t avg_ns = ai_mlp_stats.total_latency_ns / ai_mlp_stats.decisions;
        INFO("AI MLP: %u decisions, %u fallbacks, avg latency %lu ns",
             ai_mlp_stats.decisions, ai_mlp_stats.fallbacks,
             (unsigned long)avg_ns);
    }
}

/*
 * MLP inference routed through the inference_device abstraction.
 *
 * Same signature as ai_schedule_mlp so it drops into the existing
 * ai_assign_cpu_common dispatcher unchanged. The underlying device
 * is whichever backend registered as "cpu-mlp" at boot — by default
 * the NEON/SSE wrapper in inference_cpu.c. When the Hailo backend
 * lands (Phase 3/5) it will register as a separate device and the
 * MLP policy switches to it via inference_device_set_default()
 * rather than any edit here.
 *
 * The FP context save/restore still happens in the enclosing
 * ai_assign_cpu_common call — this wrapper does not add its own.
 *
 * The cpu-mlp device pointer is cached after the first lookup to
 * keep assign_cpu off the registry's linear-scan + string-compare
 * path. Safe because the backend is registered once at boot and
 * never removed; concurrent first-touch stores write the same
 * pointer, so the non-atomic access is benign.
 */
static struct inference_device *cached_cpu_mlp_dev;

static int ai_schedule_mlp_via_device(const float *state,
                                      struct ai_sched_action *action)
{
    struct inference_device *dev = cached_cpu_mlp_dev;
    if (!dev) {
        dev = inference_device_find("cpu-mlp");
        if (!dev) {
            /* Backend not registered (AI_SCHED=OFF leaves the
             * registry empty). Fall back to the direct call. */
            return ai_schedule_mlp(state, action);
        }
        cached_cpu_mlp_dev = dev;
    }

    float logits[AI_SCHED_N_ACTIONS];
    inference_tensor_t in = {
        .data    = (void *)state,
        .n_elems = AI_STATE_DIM,
        .dtype   = INF_DTYPE_FP32,
        .rank    = 1,
        .shape   = { AI_STATE_DIM, 0, 0, 0 },
    };
    inference_tensor_t out = {
        .data    = logits,
        .n_elems = AI_SCHED_N_ACTIONS,
        .dtype   = INF_DTYPE_FP32,
        .rank    = 1,
        .shape   = { AI_SCHED_N_ACTIONS, 0, 0, 0 },
    };

    int rc = inference_run(dev, INF_BUILTIN_HANDLE, &in, &out);
    if (rc != INF_OK) return -1;

    /* argmax inline — ai_argmax is static in ai_inference.c. Three
     * lines of code; not worth exposing the helper. */
    int best = 0;
    float best_val = logits[0];
    for (int i = 1; i < AI_SCHED_N_ACTIONS; i++) {
        if (logits[i] > best_val) { best_val = logits[i]; best = i; }
    }
    ai_decode_action(best, action);
    return 0;
}

static uint32_t ai_mlp_assign_cpu(struct task *task)
{
    return ai_assign_cpu_common(task, ai_schedule_mlp_via_device,
                                &ai_mlp_stats, ADMIN_TEL_AI_POLICY_MLP);
}

const struct sched_policy_ops sched_policy_ai_mlp = {
    .name       = "ai_mlp",
    .init       = ai_mlp_init,
    .shutdown   = ai_mlp_shutdown,
    .assign_cpu = ai_mlp_assign_cpu,
    .tick       = NULL,
    /* PR-3 of gpu-policy-models.md: ai_mlp_forward_logits routes
     * through `slm_gpu_run_sched_inference` when `gpu use sched on`
     * is set, no runtime model is active, and the SCHED_MLP v7
     * pipeline is built on the cold channel.
     * Falls back to CPU NEON otherwise, so this stays true even on
     * non-Jetson builds where the GPU path is a stub returning -1
     * — the operator just won't see the warning at toggle time, and
     * the dispatch still works (CPU). */
    .has_gpu_backend = true,
};

/* ============================================================================
 * PPO policy
 * ============================================================================ */

static int ai_ppo_init(void)
{
    ai_ppo_stats.decisions = 0;
    ai_ppo_stats.fallbacks = 0;
    ai_ppo_stats.total_latency_ns = 0;
    for (int i = 0; i < AI_SCHED_N_ACTIONS; i++) {
        ai_ppo_stats.action_hist[i] = 0;
    }
    latency_hist_reset(&ai_ppo_stats.latency_hist);
    rate_ewma_init(&ai_ppo_stats.decision_rate, 0);
    rate_ewma_init(&ai_ppo_stats.fallback_rate, 0);

    FP_CONTEXT_SAVE();

    float state[AI_STATE_DIM];
    struct ai_sched_action action;
    for (int i = 0; i < AI_STATE_DIM; i++) state[i] = 0.0f;

    int ret = ai_schedule_ppo(state, &action);

    FP_CONTEXT_RESTORE();

    if (ret < 0) {
        WARN("AI PPO: self-test inference failed");
        return -1;
    }

    INFO("AI PPO: policy initialized (self-test passed)");
    return 0;
}

static void ai_ppo_shutdown(void)
{
    if (ai_ppo_stats.decisions > 0) {
        uint64_t avg_ns = ai_ppo_stats.total_latency_ns / ai_ppo_stats.decisions;
        INFO("AI PPO: %u decisions, %u fallbacks, avg latency %lu ns",
             ai_ppo_stats.decisions, ai_ppo_stats.fallbacks,
             (unsigned long)avg_ns);
    }
}

/* Test hook (#1069): run the shared AI assign path with a fixed action,
 * so tests cover decode, validation and the priority store end to end
 * without depending on what a trained model happens to output. Always
 * compiled (test_scheduler.c is linked into every kernel); production
 * images drop it via --gc-sections. */
static struct ai_sched_action test_forced_action;

static int test_forced_infer(const float *state, struct ai_sched_action *out)
{
    (void)state;
    *out = test_forced_action;
    return 0;
}

uint32_t sched_ai_test_assign_with_action(struct task *task, uint8_t core,
                                          uint8_t priority_adj, uint8_t preempt)
{
    static struct ai_policy_stats test_stats;
    test_forced_action.core_assignment = core;
    test_forced_action.priority_adj = priority_adj;
    test_forced_action.preempt = preempt;
    return ai_assign_cpu_common(task, test_forced_infer, &test_stats,
                                ADMIN_TEL_AI_POLICY_MLP);
}

static uint32_t ai_ppo_assign_cpu(struct task *task)
{
    return ai_assign_cpu_common(task, ai_schedule_ppo, &ai_ppo_stats,
                                ADMIN_TEL_AI_POLICY_PPO);
}

const struct sched_policy_ops sched_policy_ai_ppo = {
    .name       = "ai_ppo",
    .init       = ai_ppo_init,
    .shutdown   = ai_ppo_shutdown,
    .assign_cpu = ai_ppo_assign_cpu,
    .tick       = NULL,
};

/* ============================================================================
 * Hailo MLP policy (Phase 6.2)
 *
 * Mirrors the CPU MLP policy but routes inference through the
 * "hailo-8" inference_device backend. Three additional mechanics:
 *
 *   1. Model loading is caller-driven. The shell's `hailo load` path
 *      calls ai_policy_hailo_set_model() with the handle returned by
 *      inference_load_model() plus the HEF-derived quantization
 *      parameters (scale + zero-point for both input and output
 *      tensors). Before a model is set, assign_cpu falls back to the
 *      heuristic policy — the device is registered but has nothing
 *      to run.
 *
 *   2. State vector (fp32) → INT8 input tensor. Uses per-element
 *      scale/zero-point quantization, the same math DFC emitted at
 *      compile time. Quantization formula:
 *          int8 = clamp(round(fp32 / scale + zero_point), -128, 127)
 *
 *   3. INT8 logits → action index. argmax on signed INT8 is invariant
 *      under monotonic dequantization (y = scale*(x - zp)), so we
 *      argmax the raw INT8 values and skip the dequant step entirely.
 *
 * Phase 6.2a (this commit) registers the policy with placeholder
 * quantization defaults (scale=1/128, zp=0) applied when the shell
 * hasn't supplied real params yet. Phase 6.2b extracts real scale/zp
 * from the HEF's quant tensor fields; once that lands, the defaults
 * are only used in tests.
 * ============================================================================ */

static struct ai_policy_stats ai_hailo_stats;

struct ai_hailo_model {
    bool     loaded;
    inference_model_handle_t handle;
    float    input_scale;    /* dequant: fp32 = (int8 - zp) * scale */
    int8_t   input_zp;
    float    output_scale;
    int8_t   output_zp;
    uint32_t input_n;        /* AI_STATE_DIM bytes (one byte per element post-quant) */
    uint32_t output_n;       /* AI_SCHED_N_ACTIONS */
};

static struct ai_hailo_model ai_hailo_model;
static struct inference_device *cached_hailo_dev;

/*
 * Public setter called from the shell's `hailo load` path (and from
 * tests) once a HEF has been parsed + loaded into the device. Passing
 * handle=INF_INVALID_HANDLE clears the current model; the policy then
 * falls back to heuristic on subsequent assign_cpu calls.
 */
void ai_policy_hailo_set_model(inference_model_handle_t handle,
                               float input_scale,  int8_t input_zp,
                               float output_scale, int8_t output_zp,
                               uint32_t input_n, uint32_t output_n)
{
    if (handle == INF_INVALID_HANDLE) {
        /* Release before clearing so a concurrent reader that still
         * observes loaded=true sees coherent (stale) fields, not a
         * half-cleared state. Readers ack with acquire before deref. */
        __atomic_store_n(&ai_hailo_model.loaded, false, __ATOMIC_RELEASE);
        return;
    }
    /* Non-atomic field writes THEN an atomic release-store of `loaded`:
     * any reader that acquires loaded==true is guaranteed to observe
     * the handle/scale/zp/n writes that happened-before. */
    ai_hailo_model.handle       = handle;
    ai_hailo_model.input_scale  = (input_scale  > 0.0f) ? input_scale  : (1.0f / 128.0f);
    ai_hailo_model.input_zp     = input_zp;
    ai_hailo_model.output_scale = (output_scale > 0.0f) ? output_scale : (1.0f / 128.0f);
    ai_hailo_model.output_zp    = output_zp;
    ai_hailo_model.input_n      = input_n  ? input_n  : AI_STATE_DIM;
    ai_hailo_model.output_n     = output_n ? output_n : (uint32_t)AI_SCHED_N_ACTIONS;
    __atomic_store_n(&ai_hailo_model.loaded, true, __ATOMIC_RELEASE);
}

#if defined(ENABLE_BOOT_TESTS)
/* Kernel-test hook (kernel/tests/test_s5_l6.c, #1448): put a fake
 * device in place of the "hailo-8" lookup, now and in every later
 * ai_hailo_init (NULL ends the override). QEMU has no Hailo; the fake
 * records the context its run() is called from. Returns the previous
 * device. Boot-test builds only. */
static struct inference_device *ai_hailo_test_dev;

struct inference_device *ai_policy_hailo_set_device_for_test(struct inference_device *dev)
{
    struct inference_device *prev = cached_hailo_dev;
    ai_hailo_test_dev = dev;
    cached_hailo_dev = dev;
    return prev;
}
#endif

inference_model_handle_t ai_policy_hailo_get_model_handle(void)
{
    /* Acquire matches the release in ai_policy_hailo_set_model so if
     * we see loaded==true, we observe the paired handle write. */
    if (!__atomic_load_n(&ai_hailo_model.loaded, __ATOMIC_ACQUIRE)) {
        return INF_INVALID_HANDLE;
    }
    return ai_hailo_model.handle;
}

/* Integer-only entry point — see header for rationale. */
void ai_policy_hailo_set_model_placeholder(inference_model_handle_t handle,
                                           uint32_t input_n,
                                           uint32_t output_n)
{
    ai_policy_hailo_set_model(handle, 1.0f/128.0f, 0, 1.0f/128.0f, 0,
                              input_n, output_n);
}

/* Raw-bit-pattern entry point — see header for rationale. */
int ai_policy_hailo_set_model_from_raw(inference_model_handle_t handle,
                                       uint32_t input_scale_raw,
                                       uint32_t input_zp_raw,
                                       uint32_t output_scale_raw,
                                       uint32_t output_zp_raw,
                                       uint32_t input_n, uint32_t output_n)
{
    float in_scale, in_zp, out_scale, out_zp;
    /* Reinterpret the 32-bit IEEE-754 bit patterns as floats without
     * triggering the undefined-behavior aliasing that pointer-casts
     * would; memcpy is the standard C way to punt on this. */
    memcpy(&in_scale,  &input_scale_raw,  4);
    memcpy(&in_zp,     &input_zp_raw,     4);
    memcpy(&out_scale, &output_scale_raw, 4);
    memcpy(&out_zp,    &output_zp_raw,    4);

    /* Reject degenerate values that would crash the quantize loop
     * (x / 0 → inf) or produce garbage. Caller falls back to the
     * placeholder setter on -1 without mutating state. */
    if (!(in_scale > 0.0f) || !(out_scale > 0.0f)) return -1;
    if (in_scale != in_scale || out_scale != out_scale) return -1;  /* NaN */

    /* Clamp zero-point to the int8 range. Hailo emits integer values
     * as floats; the scheduler MLP's int8 output has zp in [-128,127]. */
    int32_t in_zpi  = (int32_t)in_zp;
    int32_t out_zpi = (int32_t)out_zp;
    if (in_zpi  < -128) in_zpi  = -128;
    if (in_zpi  >  127) in_zpi  =  127;
    if (out_zpi < -128) out_zpi = -128;
    if (out_zpi >  127) out_zpi =  127;

    ai_policy_hailo_set_model(handle, in_scale, (int8_t)in_zpi,
                              out_scale, (int8_t)out_zpi,
                              input_n, output_n);
    return 0;
}

/* ----------------------------------------------------------------------------
 * Decision worker (#1448)
 *
 * assign_cpu runs with IRQs masked (the tick's sleeper wake, the IRQ-off
 * scheduler_add_task paths), and the Hailo backend's run() takes a
 * pi_mutex and sleeps until the device completes. So assign_cpu never
 * runs the device: it posts its state vector to a one-slot request and
 * returns the decision the worker task last completed (or -1, so
 * ai_assign_cpu_common falls back to the heuristic, until there is one).
 * The worker, a kernel task with IRQs on, takes the newest request, runs
 * the device and caches the action.
 *
 * Trade-off: a decision is made from the state of an earlier assign_cpu
 * call (one request behind, plus up to AI_HAILO_WORKER_POLL_MS), and the
 * policy's decision latency no longer includes the device round trip.
 * Age bound: a cached decision is served for at most
 * AI_POLICY_HAILO_ACTION_MAX_AGE_MS (ai_policy_hailo.h) after the device produced it; an older one
 * is not used (the call falls back to the heuristic) until the worker
 * completes a newer run. So a decision is never older than that bound,
 * whether the device stalls, runs slowly, or no request is posted for a
 * while (S5 round 3, D6).
 * Consequence at low placement rates: the decision a call can serve is
 * the one the worker computed from the previous call's request. If
 * unpinned placements are more than about the bound apart (20 ms, plus
 * the worker's poll and device time), every cached decision has aged
 * out by the next call: the device still runs once per call, but its
 * result is never served and every placement takes the heuristic. The
 * device result is used only while placements arrive faster than the
 * bound. This shows as fallbacks close to decisions in the policy's
 * stats (slm.ai_sched_stats() while ai_hailo is active, or the "AI
 * Hailo: N decisions, M fallbacks" line when the policy is switched
 * away); the aged_out counter is boot-test only.
 *
 * Locking: ai_hailo_req_lock (spin_lock_irqsave) guards ai_hailo_req and
 * the cached decision; each section copies at most AI_STATE_DIM floats
 * and never sleeps, so it is safe from IRQ context. The device runs
 * outside it. The worker polls (task_sleep_ms) instead of being woken
 * by assign_cpu, so assign_cpu never calls into the scheduler.
 *
 * Requests come from other tasks only. The worker's own poll wake goes
 * through scheduler_add_task -> assign_cpu like any unpinned task's;
 * ai_hailo_assign_cpu places the worker with the heuristic and posts
 * nothing for it, so the device runs at most once per assign_cpu call
 * for some other task and an idle system runs it never (the worker
 * still wakes every AI_HAILO_WORKER_POLL_MS to look). The worker is
 * recognised by task id (ai_hailo_worker_id), not by pointer: a task
 * slot is reused after the worker exits, but ids are never reused
 * (next_task_id only grows; it would take 2^32 task creations to wrap).
 * The id is published before the worker is queued, cleared if
 * task_create fails, and cleared by the worker itself as it exits, with
 * a compare-exchange from its own id so a newer worker's id is never
 * cleared (S5 round 3, D5).
 *
 * Generations: every ai_hailo_worker_start (each init) moves
 * ai_hailo_req.gen on and clears the request and the cached decision.
 * The worker takes the generation with the state and caches its result
 * only if the generation is unchanged, so a device run that straddled a
 * shutdown/re-init never serves a decision from the earlier activation.
 *
 * Lifetime: ai_hailo_worker_word holds the number of init calls not yet
 * matched by a shutdown (low bits) and AI_HAILO_WORKER_ALIVE while a
 * worker task exists. init adds one and creates the worker only if none
 * is alive, so one worker exists at most, also when init runs again
 * before the old worker has exited, and when sched_set_policy re-selects
 * ai_hailo (init, then the old instance's shutdown). shutdown (IRQs
 * masked inside sched_set_policy, so it cannot wait) subtracts one; the
 * worker exits when it moves the word from exactly ALIVE (no user) to 0,
 * in one compare-exchange, so a concurrent init either sees it alive or
 * starts a new one. init runs with IRQs masked under sched_set_policy:
 * task_create and scheduler_add_task take only irqsave locks, which
 * nest (kernel test test_s5_ai_hailo_set_policy_bounded_runs).
 * ------------------------------------------------------------------------- */

#define AI_HAILO_WORKER_POLL_MS 2u

#define AI_HAILO_WORKER_ALIVE 0x10000u
#define AI_HAILO_WORKER_USERS 0x0FFFFu

static DEFINE_SPINLOCK(ai_hailo_req_lock);
static struct {
    bool     pending;               /* a state not yet taken by the worker */
    float    state[AI_STATE_DIM];
    uint32_t gen;                   /* activation; moved on by each init */
    bool     have_action;           /* a decision of this generation */
    struct ai_sched_action action;
    uint64_t action_ns;             /* slm_get_time_ns() when `action` was cached */
#if defined(ENABLE_BOOT_TESTS)
    uint32_t posts;                 /* requests posted (other tasks) */
    uint32_t self_skips;            /* worker placements not posted */
    uint32_t stale_drops;           /* results of an earlier generation */
    uint32_t aged_out;              /* cached decisions refused as too old */
#endif
} ai_hailo_req;
static uint32_t ai_hailo_worker_word;
/* The worker's task id, 0 when none (ids start at 1 for created tasks). */
static uint32_t ai_hailo_worker_id;

static int ai_hailo_run_device(const float *state, struct ai_sched_action *action);

static void ai_hailo_worker(void *arg)
{
    (void)arg;
    float state[AI_STATE_DIM];
    struct task *self = task_current();
    uint32_t self_id = self ? self->id : 0u;
    for (;;) {
        uint32_t expect = AI_HAILO_WORKER_ALIVE;   /* alive, no user */
        if (__atomic_compare_exchange_n(&ai_hailo_worker_word, &expect, 0u, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            /* No worker is alive from here on; an init that runs now
             * starts a new one and publishes its id first, so clear the
             * id only if it is still ours (D5). */
            uint32_t mine = self_id;
            (void)__atomic_compare_exchange_n(&ai_hailo_worker_id, &mine, 0u, false,
                                              __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
            break;
        }

        bool have = false;
        uint32_t gen = 0;
        irq_flags_t f = spin_lock_irqsave(&ai_hailo_req_lock);
        if (ai_hailo_req.pending) {
            memcpy(state, ai_hailo_req.state, sizeof(state));
            ai_hailo_req.pending = false;
            gen = ai_hailo_req.gen;
            have = true;
        }
        spin_unlock_irqrestore(&ai_hailo_req_lock, f);

        if (have) {
            struct ai_sched_action action;
            FP_CONTEXT_SAVE();
            int rc = ai_hailo_run_device(state, &action);
            FP_CONTEXT_RESTORE();
            f = spin_lock_irqsave(&ai_hailo_req_lock);
            if (gen == ai_hailo_req.gen) {
                ai_hailo_req.have_action = (rc == 0);
                if (rc == 0) {
                    ai_hailo_req.action = action;
                    ai_hailo_req.action_ns = slm_get_time_ns();
                }
            }
#if defined(ENABLE_BOOT_TESTS)
            else {
                ai_hailo_req.stale_drops++;
            }
#endif
            spin_unlock_irqrestore(&ai_hailo_req_lock, f);
        }
        task_sleep_ms(AI_HAILO_WORKER_POLL_MS);
    }
    task_exit();
}

/* Start the worker, or keep the one that is still running (see above). */
static void ai_hailo_worker_start(void)
{
    irq_flags_t f = spin_lock_irqsave(&ai_hailo_req_lock);
    ai_hailo_req.gen++;
    ai_hailo_req.pending = false;
    ai_hailo_req.have_action = false;
    spin_unlock_irqrestore(&ai_hailo_req_lock, f);

    uint32_t old = __atomic_load_n(&ai_hailo_worker_word, __ATOMIC_ACQUIRE);
    uint32_t want;
    do {
        want = (old + 1u) | AI_HAILO_WORKER_ALIVE;
    } while (!__atomic_compare_exchange_n(&ai_hailo_worker_word, &old, want, false,
                                          __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    if (old & AI_HAILO_WORKER_ALIVE) {
        return;   /* the existing worker keeps running */
    }
    struct task *w = task_create("ai_hailo", ai_hailo_worker, NULL);
    if (w) {
        /* Published before the worker can run, so its first wake is
         * already recognised in ai_hailo_assign_cpu. The id stays until
         * this worker clears it as it exits (see above). */
        __atomic_store_n(&ai_hailo_worker_id, w->id, __ATOMIC_RELEASE);
        scheduler_add_task(w);
    } else {
        /* No worker: no placement may be taken for one (D5). */
        __atomic_store_n(&ai_hailo_worker_id, 0u, __ATOMIC_RELEASE);
        __atomic_fetch_and(&ai_hailo_worker_word, ~AI_HAILO_WORKER_ALIVE, __ATOMIC_ACQ_REL);
        WARN("AI Hailo: could not create the decision worker; scheduling "
             "decisions will fall back to the heuristic policy.");
    }
}

#if defined(ENABLE_BOOT_TESTS)
/* Kernel-test hooks (kernel/tests/test_s5_l6.c, #1448). Boot-test
 * builds only. */
bool ai_policy_hailo_worker_alive_for_test(void)
{
    return (__atomic_load_n(&ai_hailo_worker_word, __ATOMIC_ACQUIRE)
            & AI_HAILO_WORKER_ALIVE) != 0;
}

void ai_policy_hailo_counters_for_test(struct ai_policy_hailo_test_counters *out)
{
    irq_flags_t f = spin_lock_irqsave(&ai_hailo_req_lock);
    out->posts = ai_hailo_req.posts;
    out->self_skips = ai_hailo_req.self_skips;
    out->stale_drops = ai_hailo_req.stale_drops;
    out->gen = ai_hailo_req.gen;
    out->have_action = ai_hailo_req.have_action;
    out->aged_out = ai_hailo_req.aged_out;
    out->action_age_ms = ai_hailo_req.have_action
        ? (uint32_t)((slm_get_time_ns() - ai_hailo_req.action_ns) / 1000000u) : 0u;
    spin_unlock_irqrestore(&ai_hailo_req_lock, f);
    out->worker_id = __atomic_load_n(&ai_hailo_worker_id, __ATOMIC_ACQUIRE);
}
#endif

static int ai_hailo_init(void)
{
    ai_hailo_stats.decisions = 0;
    ai_hailo_stats.fallbacks = 0;
    ai_hailo_stats.total_latency_ns = 0;
    for (int i = 0; i < AI_SCHED_N_ACTIONS; i++) {
        ai_hailo_stats.action_hist[i] = 0;
    }
    latency_hist_reset(&ai_hailo_stats.latency_hist);
    rate_ewma_init(&ai_hailo_stats.decision_rate, 0);
    rate_ewma_init(&ai_hailo_stats.fallback_rate, 0);

    cached_hailo_dev = inference_device_find("hailo-8");
#if defined(ENABLE_BOOT_TESTS)
    if (ai_hailo_test_dev) {
        cached_hailo_dev = ai_hailo_test_dev;
    }
#endif

    /* Two degraded paths, both non-fatal so the policy switch still
     * succeeds and the user can load a model or move to a different
     * build target without a policy churn: every assign_cpu call
     * gracefully falls back to the heuristic (round-robin) scheduler
     * until Hailo is ready. */
    if (!cached_hailo_dev) {
        WARN("AI Hailo: 'hailo-8' device not present on this build "
             "(QEMU / x86 have no NPU). Scheduling decisions will "
             "fall back to the heuristic policy. Use `sched policy "
             "ai_mlp` for CPU-based AI inference instead.");
    } else if (!ai_hailo_model.loaded) {
        WARN("AI Hailo: policy activated but no model is loaded. "
             "Scheduling decisions will fall back to the heuristic "
             "until `hailo load <path> sched` supplies a .hef.");
    } else {
        INFO("AI Hailo: policy initialized (model handle=%d already armed)",
             (int)ai_hailo_model.handle);
    }
    ai_hailo_worker_start();
    return 0;
}

static void ai_hailo_shutdown(void)
{
    uint32_t old = __atomic_load_n(&ai_hailo_worker_word, __ATOMIC_ACQUIRE);
    while ((old & AI_HAILO_WORKER_USERS) != 0u &&
           !__atomic_compare_exchange_n(&ai_hailo_worker_word, &old, old - 1u, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    }
    if (ai_hailo_stats.decisions > 0) {
        uint64_t avg_ns = ai_hailo_stats.total_latency_ns / ai_hailo_stats.decisions;
        INFO("AI Hailo: %u decisions, %u fallbacks, avg latency %lu ns",
             ai_hailo_stats.decisions, ai_hailo_stats.fallbacks,
             (unsigned long)avg_ns);
    }
    /* Don't free the model here — the shell owns the handle and may
     * switch back to Hailo later without reloading. */
}

/* Quantize an fp32 state vector to INT8 using per-tensor scale+zp.
 * clamp(round(x/scale + zp), -128, 127).
 *
 * NaN/Inf handling: ai_state.c's feature extraction can produce NaN
 * (e.g. through a degenerate Newton's-iteration sqrt) or ±Inf
 * (division by a zero variance). Casting NaN or out-of-range Inf to
 * `int32_t` is undefined behaviour per C11 §6.3.1.4. Treat any non-
 * finite input as the zero-point: a "neutral" feature value the
 * downstream argmax cannot interpret as policy advice. */
static void quantize_fp32_to_int8(const float *src, int8_t *dst, uint32_t n,
                                   float scale, int8_t zp)
{
    for (uint32_t i = 0; i < n; i++) {
        float v = src[i];
        /* IEEE 754: NaN != NaN. The (v - v) == 0 form rejects
         * ±Inf in the same expression — finite values give 0,
         * NaN gives NaN, ±Inf gives NaN-via-(Inf - Inf). */
        if (v != v || (v - v) != 0.0f) {
            dst[i] = zp;
            continue;
        }
        float q = v / scale + (float)zp;
        /* Round to nearest, ties away from zero. */
        int32_t qi = (int32_t)(q + (q >= 0.0f ? 0.5f : -0.5f));
        if (qi < -128) qi = -128;
        if (qi >  127) qi =  127;
        dst[i] = (int8_t)qi;
    }
}

/* The assign_cpu side (#1448): post the state, return the worker's last
 * decision. Never runs the device. */
static int ai_schedule_mlp_via_hailo(const float *state,
                                     struct ai_sched_action *action)
{
    if (!__atomic_load_n(&ai_hailo_model.loaded, __ATOMIC_ACQUIRE)
     || !cached_hailo_dev) {
        return -1;
    }
    irq_flags_t f = spin_lock_irqsave(&ai_hailo_req_lock);
    memcpy(ai_hailo_req.state, state, sizeof(ai_hailo_req.state));
    ai_hailo_req.pending = true;
#if defined(ENABLE_BOOT_TESTS)
    ai_hailo_req.posts++;
#endif
    bool have = ai_hailo_req.have_action;
    if (have && slm_get_time_ns() - ai_hailo_req.action_ns
                    > (uint64_t)AI_POLICY_HAILO_ACTION_MAX_AGE_MS * 1000000u) {
        have = false;   /* too old to serve (age bound, D6) */
#if defined(ENABLE_BOOT_TESTS)
        ai_hailo_req.aged_out++;
#endif
    }
    if (have) {
        *action = ai_hailo_req.action;
    }
    spin_unlock_irqrestore(&ai_hailo_req_lock, f);
    return have ? 0 : -1;
}

/* The worker side: run the device on one state vector (task context,
 * IRQs on; the Hailo backend sleeps). */
static int ai_hailo_run_device(const float *state,
                               struct ai_sched_action *action)
{
    /* Acquire-load loaded: on true, we see all set_model field writes. */
    if (!__atomic_load_n(&ai_hailo_model.loaded, __ATOMIC_ACQUIRE)
     || !cached_hailo_dev) {
        /* No model yet — return failure; ai_assign_cpu_common will
         * fall back to heuristic and bump the fallbacks counter. */
        return -1;
    }

    /* Audit F-08 (2026-04-24): backend transport buffers can exceed
     * the policy's logical AI_STATE_DIM / AI_SCHED_N_ACTIONS due to
     * HEF padding. Size the stack buffers to a generous fixed cap so
     * the HEF transport size determines the in/out byte count, not
     * the policy semantic dim. quantize_fp32_to_int8 still only
     * writes AI_STATE_DIM int8s; the trailing in_int8[AI_STATE_DIM..]
     * stays zero (buffer is stack-zeroed below) which is the conservative
     * pad value for HEFs whose extra input bytes are alignment slack. */
    uint32_t in_n  = ai_hailo_model.input_n  ? ai_hailo_model.input_n
                                             : (uint32_t)AI_STATE_DIM;
    uint32_t out_n = ai_hailo_model.output_n ? ai_hailo_model.output_n
                                             : (uint32_t)AI_SCHED_N_ACTIONS;
    if (in_n > HAILO_AI_TRANSPORT_MAX || out_n > HAILO_AI_TRANSPORT_MAX) {
        /* HEF demands more transport than we statically reserve. Fall
         * back to the heuristic; warn ONCE so the operator sees the
         * policy demotion (PR #355 review). Subsequent loads/calls of
         * a too-big HEF stay silent — the WARN is to surface the
         * downgrade, not flood the log on every assign_cpu.
         *
         * Atomic exchange (relaxed ordering — we don't need any
         * memory barrier, just dedupe of the WARN call) so concurrent
         * cross-CPU calls into this path emit the WARN exactly once
         * total instead of once per CPU. Same `__atomic_*` style as
         * the loaded flag above. */
        static bool transport_too_big_warned = false;
        if (!__atomic_exchange_n(&transport_too_big_warned, true,
                                 __ATOMIC_RELAXED)) {
            WARN("AI Hailo: HEF transport (in=%u out=%u) exceeds "
                 "HAILO_AI_TRANSPORT_MAX=%u; ai_hailo policy will "
                 "fall back to heuristic on every assign_cpu. Raise "
                 "HAILO_AI_TRANSPORT_MAX in sched_ai.c if this HEF "
                 "is intended for AI scheduling.",
                 in_n, out_n, HAILO_AI_TRANSPORT_MAX);
        }
        return -1;
    }

    int8_t in_int8[HAILO_AI_TRANSPORT_MAX]  = {0};
    int8_t out_int8[HAILO_AI_TRANSPORT_MAX] = {0};

    quantize_fp32_to_int8(state, in_int8, AI_STATE_DIM,
                          ai_hailo_model.input_scale,
                          ai_hailo_model.input_zp);

    inference_tensor_t in = {
        .data    = in_int8,
        .n_elems = in_n,
        .dtype   = INF_DTYPE_INT8,
        .rank    = 1,
        .shape   = { (uint16_t)in_n, 0, 0, 0 },
    };
    inference_tensor_t out = {
        .data    = out_int8,
        .n_elems = out_n,
        .dtype   = INF_DTYPE_INT8,
        .rank    = 1,
        .shape   = { (uint16_t)out_n, 0, 0, 0 },
    };

    int rc = inference_run(cached_hailo_dev, ai_hailo_model.handle, &in, &out);
    if (rc != INF_OK) return -1;

    /* argmax INT8 — monotonic under dequant, so no need to float-ify. */
    uint32_t n = ai_hailo_model.output_n;
    if (n > (uint32_t)AI_SCHED_N_ACTIONS) n = AI_SCHED_N_ACTIONS;
    int best = 0;
    int8_t best_val = out_int8[0];
    for (uint32_t i = 1; i < n; i++) {
        if (out_int8[i] > best_val) { best_val = out_int8[i]; best = (int)i; }
    }
    ai_decode_action(best, action);
    return 0;
}

static uint32_t ai_hailo_assign_cpu(struct task *task)
{
    /* The worker's own wake posts nothing (see "Decision worker"):
     * otherwise every poll would post a request for the next poll and
     * the device would run forever on an idle system. */
    uint32_t wid = __atomic_load_n(&ai_hailo_worker_id, __ATOMIC_ACQUIRE);
    if (wid != 0u && task->id == wid) {
#if defined(ENABLE_BOOT_TESTS)
        irq_flags_t f = spin_lock_irqsave(&ai_hailo_req_lock);
        ai_hailo_req.self_skips++;
        spin_unlock_irqrestore(&ai_hailo_req_lock, f);
#endif
        return sched_policy_heuristic.assign_cpu(task);
    }
    return ai_assign_cpu_common(task, ai_schedule_mlp_via_hailo,
                                &ai_hailo_stats, ADMIN_TEL_AI_POLICY_HAILO);
}

const struct sched_policy_ops sched_policy_ai_hailo = {
    .name       = "ai_hailo",
    .init       = ai_hailo_init,
    .shutdown   = ai_hailo_shutdown,
    .assign_cpu = ai_hailo_assign_cpu,
    .tick       = NULL,
};

/* ============================================================================
 * Statistics Access
 * ============================================================================ */

void sched_ai_get_stats(const char *policy_name,
                        uint32_t *decisions, uint32_t *fallbacks,
                        uint64_t *avg_latency_ns,
                        const uint32_t **action_hist, int *n_actions)
{
    struct ai_policy_stats *stats = NULL;
    /* policy_name[3] disambiguates among "ai_mlp", "ai_ppo", "ai_hailo".
     * Length-validate the prefix first so a caller passing a 2-char
     * policy ("ai\0") doesn't read past the NUL terminator. The four
     * checked positions are policy_name[0..3] inclusive. */
    if (policy_name && policy_name[0] != '\0' &&
        policy_name[1] != '\0' && policy_name[2] != '\0' &&
        policy_name[3] != '\0' &&
        policy_name[0] == 'a') {
        if (policy_name[3] == 'm') {
            stats = &ai_mlp_stats;
        } else if (policy_name[3] == 'p') {
            stats = &ai_ppo_stats;
        } else if (policy_name[3] == 'h') {
            stats = &ai_hailo_stats;
        }
    }

    if (!stats) {
        *decisions = 0;
        *fallbacks = 0;
        *avg_latency_ns = 0;
        *action_hist = NULL;
        *n_actions = 0;
        return;
    }

    *decisions = stats->decisions;
    *fallbacks = stats->fallbacks;
    *avg_latency_ns = stats->decisions > 0
        ? stats->total_latency_ns / stats->decisions : 0;
    *action_hist = stats->action_hist;
    *n_actions = AI_SCHED_N_ACTIONS;
}

/* M1: per-policy decision-rate + bucketed latency snapshot. Exposed
 * via `slm.sched_decision_rate()` and `slm.latency_histogram("sched")`.
 * `out_hist` is filled by snapshot copy to give the reader a stable
 * view while the scheduler may write on another CPU. Returns 0 on
 * success, -1 if `policy_name` is not an AI policy. */
int sched_ai_get_rate_stats(const char *policy_name,
                            struct latency_hist *out_hist,
                            uint64_t *out_decision_rate_q16,
                            uint64_t *out_fallback_rate_q16,
                            uint64_t *out_total_decisions,
                            uint64_t *out_total_fallbacks,
                            uint64_t *out_total_ns)
{
    if (!policy_name) return -1;

    /* Length-validate before reading policy_name[3] — same pattern as
     * sched_ai_get_stats above. A caller passing "ai\0" must not read
     * past the NUL. */
    if (policy_name[0] == '\0' || policy_name[1] == '\0' ||
        policy_name[2] == '\0' || policy_name[3] == '\0') {
        return -1;
    }

    struct ai_policy_stats *stats = NULL;
    if (policy_name[0] == 'a' && policy_name[3] == 'm') {
        stats = &ai_mlp_stats;
    } else if (policy_name[0] == 'a' && policy_name[3] == 'p') {
        stats = &ai_ppo_stats;
    } else if (policy_name[0] == 'a' && policy_name[3] == 'h') {
        stats = &ai_hailo_stats;
    }

    if (!stats) return -1;

    uint64_t now_ns = slm_get_time_ns();

    if (out_hist) latency_hist_snapshot(&stats->latency_hist, out_hist);
    if (out_decision_rate_q16) {
        *out_decision_rate_q16 = rate_ewma_get_q16(&stats->decision_rate, now_ns);
    }
    if (out_fallback_rate_q16) {
        *out_fallback_rate_q16 = rate_ewma_get_q16(&stats->fallback_rate, now_ns);
    }
    if (out_total_decisions) *out_total_decisions = stats->decisions;
    if (out_total_fallbacks) *out_total_fallbacks = stats->fallbacks;
    if (out_total_ns) *out_total_ns = stats->total_latency_ns;
    return 0;
}

/* ============================================================================
 * Registration
 * ============================================================================ */

/* XGBoost cascade policy — defined in sched_xgb.c. Forward-declared
 * here (no separate header) because the only external caller is
 * `sched_ai_init` below; everything else routes through the
 * `sched_set_policy` name lookup. */
extern const struct sched_policy_ops sched_policy_ai_xgb;

void sched_ai_init(void)
{
    sched_register_policy(&sched_policy_ai_mlp);
    sched_register_policy(&sched_policy_ai_ppo);
    sched_register_policy(&sched_policy_ai_xgb);
#ifndef PLATFORM_X86_64
    sched_register_policy(&sched_policy_ai_hailo);
#endif
    /* AI decision-trace ring (#880). Allocates ~1.9 MB from PMM,
     * stays inert until `sched aitrace start` flips the enable flag.
     * Failure here just leaves the ring NULL — start/record_decision
     * become no-ops and the shell reports the missing buffer. */
    (void)sched_trace_ai_init();
}
