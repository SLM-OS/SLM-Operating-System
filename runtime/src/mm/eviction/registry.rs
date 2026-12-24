//! Global eviction-policy registry.
//!
//! Holds the `ACTIVE_POLICY` that `ModelAllocator` consults when the
//! weight or workspace pool is full (wired up in M6). The registry is
//! protected by a dedicated spinlock so that policy swaps and
//! allocator-driven `select_victim` calls never race.
//!
//! The lock is a `sync::RtLock` (#1104) taken with `lock_yielding`, or
//! with `try_lock` by readers that must not wait.
//!
//! ## Runtime contract
//!
//! - **Task context only.** The lock is held while a policy runs (MLP
//!   inference, heap allocation), so it leaves IRQs on and a contending
//!   task yields (`RtLock::lock_yielding`). IRQs-off callers use
//!   [`try_with_active_policy`], which gives up when the lock is held;
//!   lockdep reports any other IRQs-off acquisition.
//! - **Lock ordering.** The allocator's pool `LOCK` (in
//!   `mm::model_mem`) must be released before calling any public
//!   function in this module; `mm::model_mem::evict_and_retry` already
//!   does. The two locks are independent — CACHEUS's own heap
//!   allocations go through `LockedHeap`, a third domain — so no ABBA
//!   cycle is possible.
//! - **Memory ordering.** Policy installation and lookup use the
//!   compare-exchange's `Acquire` / `Release` semantics, which emit
//!   `DMB ISH` on ARM64. That guarantees cross-CPU visibility of the
//!   new `ACTIVE_POLICY` pointer after `set_eviction_policy` returns.
//! - **No GPU dispatch under the lock (#1020).** `select_victim` asks
//!   the policy for feature rows under the lock, releases it for the
//!   batched GPU dispatch, then re-takes it to finish the decision
//!   (see [`select_victim`]). `score` still calls `EvictionPolicy::
//!   score` under the lock; it has no allocator caller (only the
//!   selftest), so an MLP dispatch from there cannot stall allocation.

use alloc::boxed::Box;
use alloc::vec::Vec;
use core::ptr::addr_of_mut;
use core::sync::atomic::{AtomicU64, Ordering};
use crate::sync::RtLock;

use super::policy::{BlockFeatures, BlockMeta, EvictionPolicy, PoolType};

// =============================================================================
// Per-policy counters (#115)
// =============================================================================
//
// Every `select_victim` call increments DECISIONS and accumulates the
// wall-clock latency. `update_feedback(_, true)` increments FALLBACKS.
// Counters are global to the installed policy — they reset on every
// policy swap (`set_eviction_policy` / `reset_to_default`) so the
// reading always reflects the lifetime of the *currently installed*
// policy, not of the registry itself.
//
// Relaxed ordering is sufficient: counters are observational, never
// consumed for control flow. Using relaxed avoids any extra barrier
// on the hot select_victim path.

static DECISIONS: AtomicU64 = AtomicU64::new(0);
static FALLBACKS: AtomicU64 = AtomicU64::new(0);
static LATENCY_TOTAL_NS: AtomicU64 = AtomicU64::new(0);
static LATENCY_SAMPLES: AtomicU64 = AtomicU64::new(0);

fn counters_reset() {
    DECISIONS.store(0, Ordering::Relaxed);
    FALLBACKS.store(0, Ordering::Relaxed);
    LATENCY_TOTAL_NS.store(0, Ordering::Relaxed);
    LATENCY_SAMPLES.store(0, Ordering::Relaxed);
}

/// Snapshot of the per-policy counters. All values are lifetime totals
/// for the currently-installed policy.
#[derive(Clone, Copy, Default)]
pub struct PolicyCounters {
    pub decisions: u64,
    pub fallbacks: u64,
    pub avg_latency_ns: u64,
}

/// Read a snapshot of the per-policy counters.
///
/// The four loads are independent `Ordering::Relaxed` reads — they
/// are not snapshot-atomic. A concurrent eviction can update
/// `LATENCY_TOTAL_NS` after we've already loaded `LATENCY_SAMPLES`,
/// producing an `avg = total_ns / samples` that uses a `total_ns`
/// from a slightly later moment than `samples`. The skew is bounded
/// by one in-flight eviction's latency contribution, which is
/// well within the noise of the metric (per-policy averaged
/// nanoseconds, consumed by AI / telemetry not by control logic).
/// A truly atomic snapshot would require either combining the two
/// fields into a single 128-bit atomic or holding a lock across the
/// hot path — neither is justified for an observational counter.
pub fn policy_counters() -> PolicyCounters {
    let decisions = DECISIONS.load(Ordering::Relaxed);
    let fallbacks = FALLBACKS.load(Ordering::Relaxed);
    let total_ns = LATENCY_TOTAL_NS.load(Ordering::Relaxed);
    let samples = LATENCY_SAMPLES.load(Ordering::Relaxed);
    let avg = if samples == 0 { 0 } else { total_ns / samples };
    PolicyCounters { decisions, fallbacks, avg_latency_ns: avg }
}

// `slm_get_time_ns` is declared in `kernel_ffi.rs` and used here via
// the canonical re-export. Avoiding a duplicate `extern "C"` block
// for the same C symbol keeps the Rust↔C signature in one place; a
// future change to the C-side prototype would otherwise risk silent
// signature divergence between the two declarations.
use crate::kernel_ffi::slm_get_time_ns;

extern "C" {
    /// M3: bucketed-histogram + EWMA rate hooks. Updates the global
    /// eviction-consumer telemetry stored in `kernel/src/admin_telemetry.c`.
    /// Same dt as the existing LATENCY_TOTAL_NS counter — these are
    /// additive, not replacements. C-side no-ops if M3 hasn't built
    /// in (won't happen — `admin_telemetry.c` is unconditionally
    /// compiled into the kernel).
    fn admin_telemetry_record_eviction_decision(dt_ns: u64);
    fn admin_telemetry_record_eviction_fallback();
}

/// Construct a policy instance from a stable ASCII config name.
pub fn make_policy_by_name(name: &str) -> Option<Box<dyn EvictionPolicy + Send>> {
    match name {
        "lru" => Some(Box::new(super::lru::LruPolicy::new())),
        "lfu" => Some(Box::new(super::lfu::LfuPolicy::new())),
        "arc" => Some(Box::new(super::arc::ARCPolicy::new())),
        "slm" => Some(Box::new(super::slm_heuristic::SlmHeuristicPolicy::new())),
        "xgboost" => Some(Box::new(super::xgboost::XGBoostPolicy::new())),
        "mlp" => Some(Box::new(super::mlp::MlpPolicy::new())),
        "cacheus" => Some(Box::new(super::cacheus::CacheusSelector::ml_only())),
        "cacheus_all5" => Some(Box::new(super::cacheus::CacheusSelector::all_5())),
        "first_candidate" => Some(Box::new(FirstCandidatePolicy)),
        _ => None,
    }
}

/// Construct the default eviction policy.
///
/// M3 picked LRU as the fallback default: it is the strongest
/// classical baseline in the sibling project's Phase 5 sweep, and it
/// matches the implicit first-fit-then-FIFO behaviour of the pre-M6
/// allocator most closely. Builders can override the compiled-in
/// default via the `SLM_DEFAULT_EVICTION_POLICY` environment variable
/// threaded through the top-level Makefile.
fn default_policy() -> Box<dyn EvictionPolicy + Send> {
    if let Some(name) = option_env!("SLM_DEFAULT_EVICTION_POLICY") {
        if let Some(policy) = make_policy_by_name(name) {
            return policy;
        }
    }
    make_policy_by_name("lru").expect("built-in LRU policy missing")
}

/// Deterministic policy that always picks index 0.
///
/// Kept public so tests can install it via [`set_eviction_policy`].
/// Not used as the default any more (see [`default_policy`]).
pub struct FirstCandidatePolicy;

impl EvictionPolicy for FirstCandidatePolicy {
    fn select_victim(&mut self, candidates: &[BlockMeta]) -> usize {
        debug_assert!(!candidates.is_empty(), "select_victim on empty list");
        0
    }

    fn name(&self) -> &'static str {
        "FirstCandidate"
    }
}

static REGISTRY_LOCK: RtLock = RtLock::new("mm::eviction::registry");
// SAFETY: Only accessed while holding REGISTRY_LOCK.
// Per-pool policies (#120): index 0 = Weight, index 1 = Workspace.
const NUM_POOLS: usize = 2;
static mut ACTIVE_POLICIES: [Option<Box<dyn EvictionPolicy + Send>>; NUM_POOLS] = [None, None];

/// Bumped (under REGISTRY_LOCK) every time an installed policy is
/// replaced. `select_victim` reads it before releasing the lock for a
/// GPU dispatch and compares on re-acquire: a mismatch means the
/// scores belong to a policy that is gone, so the new one decides on
/// its own (CPU) path.
static POLICY_GENERATION: AtomicU64 = AtomicU64::new(0);

fn bump_generation() {
    POLICY_GENERATION.fetch_add(1, Ordering::Relaxed);
}

fn pool_index(pool: PoolType) -> usize {
    match pool {
        PoolType::Weight => 0,
        PoolType::Workspace => 1,
    }
}

/// Install the default policy if none is set. Idempotent.
///
/// Called by `mm::eviction::init()` once the Rust heap is up. Safe to
/// call multiple times; the first call wins. Use `reset_to_default()`
/// to force a replacement.
pub fn init_default() {
    let _g = REGISTRY_LOCK.lock_yielding();
    // SAFETY: _g held — exclusive access.
    unsafe {
        let p = addr_of_mut!(ACTIVE_POLICIES);
        for slot in (*p).iter_mut() {
            if slot.is_none() {
                *slot = Some(default_policy());
            }
        }
    }
    bump_generation();
}

/// Force-replace both pool policies with the default. Used by the
/// selftest to leave the registry in a known state.
pub fn reset_to_default() {
    let _g = REGISTRY_LOCK.lock_yielding();
    // SAFETY: _g held — exclusive access.
    unsafe {
        let p = addr_of_mut!(ACTIVE_POLICIES);
        for slot in (*p).iter_mut() {
            *slot = Some(default_policy());
        }
    }
    bump_generation();
    counters_reset();
}

/// Replace the policy for ALL pools. Previous policies are dropped.
/// This is the backward-compatible entry point used by the shell's
/// `eviction policy <name>` command.
pub fn set_eviction_policy(policy: Box<dyn EvictionPolicy + Send>) {
    let _g = REGISTRY_LOCK.lock_yielding();
    // SAFETY: _g held — exclusive access.
    // Both pools share the same boxed policy instance — but we can't
    // share a Box across slots, so we install into weight and create a
    // fresh default for workspace... Actually, the simplest correct
    // approach: the caller's policy goes into weight (pool 0), and a
    // fresh copy of the same-named policy goes into workspace (pool 1).
    // But we can't clone a dyn EvictionPolicy. Instead: install the
    // caller's policy into weight, and create a fresh default for
    // workspace. The "set both pools to the same policy" use-case is
    // handled by calling set_eviction_policy_for_pool twice.
    unsafe {
        let p = addr_of_mut!(ACTIVE_POLICIES);
        // Weight pool gets the caller's policy; workspace gets default.
        // This matches the common "set a global policy" use pattern —
        // workspace eviction is less interesting in practice.
        (*p)[1] = Some(default_policy());
        (*p)[0] = Some(policy);
    }
    bump_generation();
    counters_reset();
}

/// Replace the policy for a single pool. #120.
pub fn set_eviction_policy_for_pool(
    pool: PoolType,
    policy: Box<dyn EvictionPolicy + Send>,
) {
    let _g = REGISTRY_LOCK.lock_yielding();
    // SAFETY: _g held — exclusive access.
    unsafe {
        (*addr_of_mut!(ACTIVE_POLICIES))[pool_index(pool)] = Some(policy);
    }
    bump_generation();
    counters_reset();
}

/// Name of the weight-pool policy, or `"none"` if uninitialized.
/// Use `get_eviction_policy_name_for_pool` for a specific pool.
pub fn get_eviction_policy_name() -> &'static str {
    get_eviction_policy_name_for_pool(PoolType::Weight)
}

/// Name of a specific pool's policy. #120.
pub fn get_eviction_policy_name_for_pool(pool: PoolType) -> &'static str {
    let _g = REGISTRY_LOCK.lock_yielding();
    // SAFETY: _g held — exclusive access.
    unsafe {
        match &(*addr_of_mut!(ACTIVE_POLICIES))[pool_index(pool)] {
            Some(p) => p.name(),
            None => "none",
        }
    }
}

/// Invoke the weight-pool policy under the registry lock. Backward
/// compat wrapper — callers that don't specify a pool get weight.
pub fn with_active_policy<R>(f: impl FnOnce(&mut dyn EvictionPolicy) -> R) -> Option<R> {
    with_active_policy_for_pool(PoolType::Weight, f)
}

/// Like [`with_active_policy`], but gives up instead of spinning when
/// the registry lock is held: returns `None` then. For callers in
/// IRQs-off context, such as the 1 Hz telemetry stats read inside the
/// lwIP core lock (#1093). REGISTRY_LOCK is held while a policy runs
/// (MLP inference, even a GPU dispatch), by tasks that can be
/// preempted; spinning on it with IRQs masked on the holder's CPU
/// would never end.
pub fn try_with_active_policy<R>(f: impl FnOnce(&mut dyn EvictionPolicy) -> R) -> Option<R> {
    let _g = REGISTRY_LOCK.try_lock()?;
    // SAFETY: _g held — exclusive access.
    unsafe {
        match &mut (*addr_of_mut!(ACTIVE_POLICIES))[pool_index(PoolType::Weight)] {
            Some(p) => Some(f(p.as_mut())),
            None => None,
        }
    }
}

/// Invoke a specific pool's policy under the registry lock. #120.
pub fn with_active_policy_for_pool<R>(
    pool: PoolType,
    f: impl FnOnce(&mut dyn EvictionPolicy) -> R,
) -> Option<R> {
    let _g = REGISTRY_LOCK.lock_yielding();
    // SAFETY: _g held — exclusive access.
    unsafe {
        match &mut (*addr_of_mut!(ACTIVE_POLICIES))[pool_index(pool)] {
            Some(p) => Some(f(p.as_mut())),
            None => None,
        }
    }
}

/// Total time of the current policies' decisions. The SLM weight pager
/// (`slm::pager`) adds up the differences around its own allocations.
#[cfg(feature = "weight_pager")]
pub(crate) fn latency_total_ns() -> u64 {
    LATENCY_TOTAL_NS.load(Ordering::Relaxed)
}

/// Release this lock and the blob store's if a task that was killed in a
/// weight pager allocation holds them (#1641); nothing else takes them inside
/// a forward pass. A policy stopped in the middle of a decision is replaced by
/// a new one of the same name and not dropped: its state may be half written.
/// Never waits. Returns whether a policy was replaced.
#[cfg(feature = "weight_pager")]
pub(crate) fn recover_killed_pager() -> bool {
    super::store::release_killed_reader();
    let Some(_g) = REGISTRY_LOCK.take_over_gone() else {
        return false;
    };
    // SAFETY: _g held — exclusive access.
    let slot = unsafe { &mut (*addr_of_mut!(ACTIVE_POLICIES))[pool_index(PoolType::Weight)] };
    let Some(old) = slot.take() else {
        return false;
    };
    let name = old.name();
    core::mem::forget(old);
    const NAMES: [&str; 8] = ["lru", "lfu", "arc", "slm", "xgboost", "mlp", "cacheus", "first_candidate"];
    *slot = NAMES
        .iter()
        .filter_map(|n| make_policy_by_name(n))
        .find(|p| p.name() == name)
        .or_else(|| Some(default_policy()));
    bump_generation();
    true
}

/// Test-only: leave the registry lock held, as a task killed in the middle of
/// a decision does.
#[cfg(all(test, feature = "weight_pager"))]
pub(crate) fn hold_lock_for_kill_test() {
    core::mem::forget(REGISTRY_LOCK.lock_yielding());
}

/// True if any pool's currently-installed eviction policy declares a
/// real GPU forward pass via `EvictionPolicy::has_gpu_backend()`.
///
/// Backs the C-side `gpu use eviction on` validation in
/// `kernel/src/gpu_consumer.c`: when this returns false, the toggle
/// accepts the operator's intent but emits a "scaffold only" warning
/// (mirroring the sched path). Today every shipped policy returns
/// false from `has_gpu_backend`; flipping that requires landing the
/// matching `slm_gpu_run_eviction_batch` dispatch
/// (`docs/design/gpu-policy-models.md` PR-6).
pub fn any_active_policy_has_gpu_backend() -> bool {
    let _g = REGISTRY_LOCK.lock_yielding();
    // SAFETY: _g held — exclusive access to ACTIVE_POLICIES.
    unsafe {
        let p = addr_of_mut!(ACTIVE_POLICIES);
        for slot in (*p).iter() {
            if let Some(policy) = slot.as_ref() {
                if policy.has_gpu_backend() {
                    return true;
                }
            }
        }
    }
    false
}

/// Drop the installed policies (test-only).
#[cfg(test)]
pub fn clear_for_test() {
    let _g = REGISTRY_LOCK.lock_yielding();
    // SAFETY: _g held — exclusive access.
    unsafe {
        let p = addr_of_mut!(ACTIVE_POLICIES);
        for slot in (*p).iter_mut() {
            *slot = None;
        }
    }
    bump_generation();
}

/// Select a victim using the active policy.
///
/// Convenience helper for M6's allocator path. Returns `None` if no
/// policy is installed or the candidate list is empty.
///
/// Per-policy counters (#115): increments DECISIONS and accumulates
/// the select_victim wall-clock latency (GPU dispatch included)
/// regardless of which concrete policy is installed. Fallbacks are
/// observed separately via `update_feedback(_, true)`.
pub fn select_victim(candidates: &[BlockMeta]) -> Option<usize> {
    select_victim_with_scorer(candidates, super::mlp::gpu_score_batch)
}

/// Outcome of phase 1 of a decision, decided under REGISTRY_LOCK.
enum Phase1 {
    Done(usize),
    Gpu(Vec<BlockFeatures>, u64),
}

/// `select_victim` with the GPU scorer injectable (the selftest drives
/// it with a fake that inspects the lock and swaps policies).
///
/// Three phases (#1020) so the batched GPU dispatch, which polls with
/// IRQs off for up to 2 s on a GR fault, never runs with
/// REGISTRY_LOCK held:
///
/// 1. Under the lock: `gpu_batch_features`. `None` → the policy
///    decides right there via `finish_gpu_select(_, None)`.
/// 2. Unlocked: `scorer(rows)` → `Some(scores)` or `None`.
/// 3. Under the lock again: `finish_gpu_select(_, scores)`, unless a
///    policy swap happened in between (POLICY_GENERATION moved), in
///    which case the new policy decides with `None`.
///
/// Candidate staleness across phase 2 needs no handling here: the
/// candidates are already a snapshot, and `model_mem::evict_and_retry`
/// re-validates the chosen block's generation before freeing it.
pub(crate) fn select_victim_with_scorer(
    candidates: &[BlockMeta],
    scorer: impl FnOnce(&[BlockFeatures]) -> Option<Vec<f32>>,
) -> Option<usize> {
    if candidates.is_empty() {
        return None;
    }
    // Determine pool from the first candidate (callers pre-filter by
    // pool, so all candidates share the same pool_type).
    let pool = candidates[0].pool_type;
    let t0 = unsafe { slm_get_time_ns() };
    let phase1 = with_active_policy_for_pool(pool, |p| {
        match p.gpu_batch_features(candidates) {
            Some(rows) => Phase1::Gpu(rows, POLICY_GENERATION.load(Ordering::Relaxed)),
            None => Phase1::Done(p.finish_gpu_select(candidates, None)),
        }
    });
    let out = match phase1 {
        None => None,
        Some(Phase1::Done(idx)) => Some(idx),
        Some(Phase1::Gpu(rows, generation)) => {
            let scores = scorer(&rows);
            with_active_policy_for_pool(pool, |p| {
                let same = POLICY_GENERATION.load(Ordering::Relaxed) == generation;
                let scores = if same { scores.as_deref() } else { None };
                p.finish_gpu_select(candidates, scores)
            })
        }
    };
    let t1 = unsafe { slm_get_time_ns() };
    if out.is_some() {
        DECISIONS.fetch_add(1, Ordering::Relaxed);
        let dt = t1.saturating_sub(t0);
        LATENCY_TOTAL_NS.fetch_add(dt, Ordering::Relaxed);
        LATENCY_SAMPLES.fetch_add(1, Ordering::Relaxed);
        // SAFETY: the C-side function is wait-free, takes only a scalar
        // argument, and never returns an error. The admin_telemetry_*
        // globals live in BSS so calling at any point post-boot is
        // safe. No locks, no allocation.
        unsafe { admin_telemetry_record_eviction_decision(dt); }
    }
    out
}

/// Whether REGISTRY_LOCK is currently held by anyone. Selftest-only
/// observability for the "dispatch runs unlocked" contract.
pub(crate) fn registry_lock_held_for_test() -> bool {
    REGISTRY_LOCK.is_locked()
}

/// Forward feedback to the active policy. No-op if the registry is
/// unset or the policy does not learn from feedback.
///
/// A `was_fault = true` callback indicates the active policy's victim
/// choice led to a re-fault — i.e. a fallback from the policy's
/// perspective. Bump the per-policy FALLBACKS counter here so
/// reporting does not need to crack open each concrete policy's
/// internal state.
pub fn update_feedback(block_id: u32, was_fault: bool) {
    if was_fault {
        FALLBACKS.fetch_add(1, Ordering::Relaxed);
        // SAFETY: same contract as `admin_telemetry_record_eviction_decision`
        // above — wait-free, scalar arg-less, BSS-resident.
        unsafe { admin_telemetry_record_eviction_fallback(); }
    }
    // `block_id` packs `(pool_id << 24) | slot_idx` (see the
    // `snapshot_at` encoding in `mm::model_mem`). Decode the pool so
    // the feedback trains the policy that made the decision —
    // routing everything to the weight-pool policy would train the
    // wrong policy for workspace evictions.
    let pool = if (block_id >> 24) as u8 == PoolType::Workspace as u8 {
        PoolType::Workspace
    } else {
        PoolType::Weight
    };
    with_active_policy_for_pool(pool, |p| p.update_feedback(block_id, was_fault));
}

/// Notify the active policy that `block_id` has been evicted.
/// Routes to `EvictionPolicy::notify_eviction` (no-op for most
/// policies; ARC uses it to populate ghost lists proactively). #114.
pub fn notify_eviction(block_id: u32, pool: PoolType) {
    with_active_policy_for_pool(pool, |p| p.notify_eviction(block_id));
}

/// Collect the scores the active policy assigns to a candidate list.
///
/// Returns an empty vector if no policy is installed.
pub fn score(candidates: &[BlockMeta]) -> Vec<f32> {
    with_active_policy(|p| p.score(candidates)).unwrap_or_default()
}

#[cfg(test)]
mod tests {
    use super::*;
    use alloc::string::ToString;

    struct NamedPolicy(&'static str);
    impl EvictionPolicy for NamedPolicy {
        fn select_victim(&mut self, _: &[BlockMeta]) -> usize { 0 }
        fn name(&self) -> &'static str { self.0 }
    }

    /// #1093: with the registry lock held (here by an outer
    /// with_active_policy, as a policy consult holds it), the try
    /// variant the IRQs-off telemetry read uses returns None at once
    /// instead of spinning; once the lock is free it runs the closure.
    #[test]
    fn try_with_active_policy_gives_up_while_locked() {
        init_default();
        let inner = with_active_policy(|_p| try_with_active_policy(|p| p.name()));
        assert_eq!(inner, Some(None), "lock held: try must not run the closure");
        assert!(try_with_active_policy(|p| p.name()).is_some());
    }

    #[test]
    fn default_is_lru() {
        init_default();
        assert_eq!(get_eviction_policy_name(), "LRU");
    }

    #[test]
    fn factory_accepts_known_policy_names() {
        assert_eq!(make_policy_by_name("lru").unwrap().name(), "LRU");
        assert_eq!(make_policy_by_name("lfu").unwrap().name(), "LFU");
        assert_eq!(make_policy_by_name("arc").unwrap().name(), "ARC");
        assert_eq!(make_policy_by_name("slm").unwrap().name(), "SLM-Heuristic");
        assert!(make_policy_by_name("nope").is_none());
    }

    #[test]
    fn swap_replaces_policy() {
        init_default();
        set_eviction_policy(Box::new(NamedPolicy("TestPolicyA")));
        assert_eq!(get_eviction_policy_name(), "TestPolicyA");
        set_eviction_policy(Box::new(NamedPolicy("TestPolicyB")));
        assert_eq!(get_eviction_policy_name(), "TestPolicyB");
    }

    #[test]
    fn name_is_none_when_uninitialised() {
        clear_for_test();
        assert_eq!(get_eviction_policy_name().to_string(), "none");
        init_default();
    }

    #[test]
    fn feedback_routes_to_pool_encoded_in_block_id() {
        use core::sync::atomic::AtomicU32;
        static WEIGHT_SEEN: AtomicU32 = AtomicU32::new(0);
        static WORKSPACE_SEEN: AtomicU32 = AtomicU32::new(0);

        struct Recorder(&'static AtomicU32);
        impl EvictionPolicy for Recorder {
            fn select_victim(&mut self, _: &[BlockMeta]) -> usize { 0 }
            fn update_feedback(&mut self, block_id: u32, _was_fault: bool) {
                self.0.store(block_id, Ordering::Relaxed);
            }
            fn name(&self) -> &'static str { "Recorder" }
        }

        set_eviction_policy_for_pool(
            PoolType::Weight, Box::new(Recorder(&WEIGHT_SEEN)));
        set_eviction_policy_for_pool(
            PoolType::Workspace, Box::new(Recorder(&WORKSPACE_SEEN)));

        // block_id bits 24+ carry the pool id (`snapshot_at` in
        // `mm::model_mem`): 0 = weight, 1 = workspace.
        let weight_id = 5;
        let workspace_id = (1 << 24) | 7;
        update_feedback(weight_id, false);
        update_feedback(workspace_id, false);

        assert_eq!(WEIGHT_SEEN.load(Ordering::Relaxed), weight_id);
        assert_eq!(WORKSPACE_SEEN.load(Ordering::Relaxed), workspace_id);

        reset_to_default();
    }
}
