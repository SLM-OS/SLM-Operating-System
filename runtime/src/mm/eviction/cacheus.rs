//! CACHEUS-style adaptive expert selector.
//!
//! Ported from `slm_os_integration/src/cacheus.rs` in the sibling
//! `slm-os-page-sim` project, after the Phase 5 fixes:
//!
//! - `EvictionRecord` stores the ensemble's **actual choice**, not the
//!   last expert's choice. The original bug made all experts appear
//!   to agree with the last one and distorted weight updates.
//! - On `was_fault=true` (evicted block was re-accessed), agreeing
//!   experts are penalised and disagreeing ones get a small reward.
//! - On `was_fault=false`, agreeing experts are rewarded.
//! - Weights are floored at `min_weight` and renormalised so no expert
//!   is permanently silenced.
//!
//! The Phase 5 sweep in the sibling project showed that the `ml_only`
//! pool (XGBoost + MLP, `lr=0.4`, `window=200`) wins at 0.212 mean
//! normalised fault rate — beating `all_5` (0.427) by ~2×. Adding the
//! classical experts dilutes the ensemble on the SLM workload.
//! [`CacheusSelector::ml_only`] is the recommended runtime default;
//! [`CacheusSelector::all_5`] is provided for ablation experiments.
//!
//! ## Runtime contract
//!
//! - **Task context only.** `select_victim` allocates a scratch
//!   `Vec<f32>` on each call and pushes into a history `VecDeque`;
//!   both go through the global heap. Do not call from an interrupt
//!   handler: the heap's lock is IRQ-saving (#1435), but allocating
//!   there lengthens the IRQs-off window.
//! - **FP state.** Weight updates use `f32` arithmetic. ARM64 context
//!   switches save the full NEON register file
//!   (`kernel/arch/arm64/context.S`), so preemption mid-`select_victim`
//!   is safe. See `docs/eviction.md` → Runtime Contracts for detail.

use alloc::boxed::Box;
use alloc::collections::VecDeque;
use alloc::vec::Vec;

use super::blob::BlobKind;
use super::lru::LruPolicy;
use super::lfu::LfuPolicy;
use super::slm_heuristic::SlmHeuristicPolicy;
use super::mlp::MlpPolicy;
use super::store::active_blob;
use super::policy::{BlockFeatures, BlockMeta, EvictionPolicy, TrajectoryEntry, MAX_EXPERTS};
use super::runtime_cacheus::{ExpertPool, RuntimeCacheusConfig};
use super::xgboost::XGBoostPolicy;

/// Trajectory ring capacity (#111). Caps memory at
/// ~128 * (8 + 4 + 5*4) = ~4 KB per CACHEUS instance. Wide enough
/// for interactive demos without straining the heap.
const TRAJECTORY_CAPACITY: usize = 128;

// Use the canonical declaration from kernel_ffi rather than a local
// duplicate `extern "C"` block. Multiple declarations of the same C
// symbol risk silent signature divergence on a future API change.
use crate::kernel_ffi::slm_get_time_ns;

/// Default expert-pool tuning from the sibling Phase 5 sweep.
pub const CACHEUS_DEFAULT_LR: f32 = 0.4;
pub const CACHEUS_DEFAULT_WINDOW: usize = 200;
const DEFAULT_MIN_WEIGHT: f32 = 0.01;

/// Records one ensemble decision so feedback can later reward or
/// penalise the experts that agreed with it.
#[derive(Clone)]
struct EvictionRecord {
    victim_block_id: u32,
    expert_choices: Vec<usize>, // per-expert candidate index at decision time
    ensemble_choice: usize,
}

/// Weighted ensemble of `EvictionPolicy` experts with online weight
/// updates. Weights are non-negative, sum to 1, and are floored at
/// `min_weight` after every update so no expert is silenced forever.
pub struct CacheusSelector {
    default_expert_pool: ExpertPool,
    default_learning_rate: f32,
    default_min_weight: f32,
    default_window_size: usize,
    experts: Vec<Box<dyn EvictionPolicy + Send>>,
    weights: Vec<f32>,
    learning_rate: f32,
    min_weight: f32,
    window_size: usize,
    history: VecDeque<EvictionRecord>,
    expert_faults: Vec<u32>,
    expert_decisions: Vec<u32>,
    /// Ring of `(timestamp, weight_snapshot)` pushed after every
    /// `update_weights` call. Pre-allocated to TRAJECTORY_CAPACITY so
    /// runtime push operations never hit the heap after init.
    trajectory: VecDeque<TrajectoryEntry>,
    runtime_config_checksum: Option<u32>,
}

impl CacheusSelector {
    /// Build a selector with uniform initial weights.
    ///
    /// Panics (in debug) if the expert pool is empty.
    pub fn new(
        experts: Vec<Box<dyn EvictionPolicy + Send>>,
        learning_rate: f32,
        window_size: usize,
    ) -> Self {
        Self::new_with_defaults(experts, learning_rate, window_size, ExpertPool::MlOnly)
    }

    fn new_with_defaults(
        experts: Vec<Box<dyn EvictionPolicy + Send>>,
        learning_rate: f32,
        window_size: usize,
        default_expert_pool: ExpertPool,
    ) -> Self {
        debug_assert!(!experts.is_empty(), "CACHEUS requires at least one expert");
        let n = experts.len();
        let weights = alloc::vec![1.0 / n as f32; n];
        Self {
            default_expert_pool,
            default_learning_rate: learning_rate,
            default_min_weight: DEFAULT_MIN_WEIGHT,
            default_window_size: window_size,
            experts,
            weights,
            learning_rate,
            min_weight: DEFAULT_MIN_WEIGHT,
            window_size,
            history: VecDeque::with_capacity(window_size),
            expert_faults: alloc::vec![0; n],
            expert_decisions: alloc::vec![0; n],
            trajectory: VecDeque::with_capacity(TRAJECTORY_CAPACITY),
            runtime_config_checksum: None,
        }
    }

    /// Recommended runtime default: XGBoost + int8 MLP, `lr=0.4`,
    /// `window=200`. Matches the sibling's winning `ml_only` pool.
    pub fn ml_only() -> Self {
        let experts: Vec<Box<dyn EvictionPolicy + Send>> = alloc::vec![
            Box::new(XGBoostPolicy::new()),
            Box::new(MlpPolicy::ensemble_expert()),
        ];
        Self::new_with_defaults(
            experts, CACHEUS_DEFAULT_LR, CACHEUS_DEFAULT_WINDOW, ExpertPool::MlOnly)
    }

    /// Ablation-experiment constructor: LRU + LFU + SLM-Heuristic +
    /// XGBoost + int8 MLP. Underperforms `ml_only` on the sibling
    /// workload but remains useful for comparison.
    pub fn all_5() -> Self {
        let experts: Vec<Box<dyn EvictionPolicy + Send>> = alloc::vec![
            Box::new(LruPolicy::new()),
            Box::new(LfuPolicy::new()),
            Box::new(SlmHeuristicPolicy::new()),
            Box::new(XGBoostPolicy::new()),
            Box::new(MlpPolicy::ensemble_expert()),
        ];
        Self::new_with_defaults(
            experts, CACHEUS_DEFAULT_LR, CACHEUS_DEFAULT_WINDOW, ExpertPool::All5)
    }

    pub fn weights(&self) -> &[f32] { &self.weights }
    pub fn expert_names(&self) -> Vec<&'static str> {
        self.experts.iter().map(|e| e.name()).collect()
    }
    pub fn expert_faults(&self) -> &[u32] { &self.expert_faults }
    pub fn expert_decisions(&self) -> &[u32] { &self.expert_decisions }
    pub fn history_len(&self) -> usize { self.history.len() }

    /// Apply a multiplicative weight update for one feedback signal.
    fn update_weights(&mut self, record: &EvictionRecord, was_fault: bool) {
        for (i, &expert_choice) in record.expert_choices.iter().enumerate() {
            self.expert_decisions[i] += 1;
            let agreed = expert_choice == record.ensemble_choice;
            if was_fault {
                if agreed {
                    self.weights[i] *= 1.0 - self.learning_rate;
                    self.expert_faults[i] += 1;
                } else {
                    self.weights[i] *= 1.0 + 0.5 * self.learning_rate;
                }
            } else if agreed {
                self.weights[i] *= 1.0 + self.learning_rate;
            }
        }

        // Floor + renormalise.
        let mut total = 0.0_f32;
        for w in self.weights.iter_mut() {
            if *w < self.min_weight { *w = self.min_weight; }
            total += *w;
        }
        if total > 0.0 {
            for w in self.weights.iter_mut() {
                *w /= total;
            }
        }

        self.push_trajectory_snapshot();
    }

    /// Append a weight snapshot to the trajectory ring, dropping the
    /// oldest entry when at capacity. Called after every
    /// `update_weights` so the trajectory covers all adaptation
    /// events (not just the last window). #111.
    fn push_trajectory_snapshot(&mut self) {
        // SAFETY: kernel FFI — always safe to call.
        let ts = unsafe { slm_get_time_ns() };
        let mut entry = TrajectoryEntry {
            timestamp_ns: ts,
            n_experts: self.weights.len().min(MAX_EXPERTS) as u32,
            weights: [0.0; MAX_EXPERTS],
        };
        for (i, w) in self.weights.iter().take(MAX_EXPERTS).enumerate() {
            entry.weights[i] = *w;
        }
        if self.trajectory.len() == TRAJECTORY_CAPACITY {
            self.trajectory.pop_front();
        }
        self.trajectory.push_back(entry);
    }

    fn rebuild_for_runtime_config(&mut self, cfg: RuntimeCacheusConfig, checksum: u32) {
        let experts: Vec<Box<dyn EvictionPolicy + Send>> = match cfg.expert_pool {
            ExpertPool::MlOnly => alloc::vec![
                Box::new(XGBoostPolicy::new()),
                Box::new(MlpPolicy::ensemble_expert()),
            ],
            ExpertPool::All5 => alloc::vec![
                Box::new(LruPolicy::new()),
                Box::new(LfuPolicy::new()),
                Box::new(SlmHeuristicPolicy::new()),
                Box::new(XGBoostPolicy::new()),
                Box::new(MlpPolicy::ensemble_expert()),
            ],
        };
        let n = experts.len();
        self.experts = experts;
        self.weights = alloc::vec![1.0 / n as f32; n];
        self.learning_rate = cfg.learning_rate;
        self.min_weight = cfg.min_weight;
        self.window_size = cfg.window_size;
        self.history = VecDeque::with_capacity(cfg.window_size);
        self.expert_faults = alloc::vec![0; n];
        self.expert_decisions = alloc::vec![0; n];
        self.trajectory.clear();
        self.runtime_config_checksum = Some(checksum);
    }

    fn ensure_runtime_config(&mut self) {
        if let Some(blob) = active_blob(BlobKind::CacheusConfig) {
            let checksum = blob.header.checksum;
            if self.runtime_config_checksum != Some(checksum) {
                if let Ok(cfg) = super::runtime_cacheus::parse_payload(&blob.payload) {
                    self.rebuild_for_runtime_config(cfg, checksum);
                }
            }
        } else if self.runtime_config_checksum.is_some() {
            self.rebuild_for_runtime_config(RuntimeCacheusConfig {
                expert_pool: self.default_expert_pool,
                learning_rate: self.default_learning_rate,
                window_size: self.default_window_size,
                min_weight: self.default_min_weight,
            }, 0);
            self.runtime_config_checksum = None;
        }
    }
}

impl CacheusSelector {
    /// One ensemble decision. `gpu_scores`, when `Some`, came from the
    /// registry's batched dispatch of the features that the first
    /// GPU-capable expert supplied in `gpu_batch_features` (#965); that
    /// expert scores from them (falling back to its CPU path if they
    /// don't fit), and every other expert scores on the CPU. With
    /// `None` everything is CPU, exactly as before.
    fn decide(&mut self, candidates: &[BlockMeta], gpu_scores: Option<&[f32]>) -> usize {
        self.ensure_runtime_config();
        debug_assert!(
            !candidates.is_empty(),
            "CACHEUS select_victim on empty list"
        );

        let n = candidates.len();
        let mut combined = alloc::vec![0.0_f32; n];
        let mut expert_choices = Vec::with_capacity(self.experts.len());
        let mut gpu_pending = gpu_scores;

        for (i, expert) in self.experts.iter_mut().enumerate() {
            let scores = if gpu_pending.is_some() && expert.provides_gpu_expert_scores() {
                expert.score_with_gpu(candidates, gpu_pending.take())
            } else {
                expert.score(candidates)
            };
            let mut best_idx = 0;
            let mut best_score = f32::MIN;
            for (j, &s) in scores.iter().enumerate() {
                combined[j] += self.weights[i] * s;
                if s > best_score {
                    best_score = s;
                    best_idx = j;
                }
            }
            expert_choices.push(best_idx);
        }

        // Seeded from f32::MIN over every index (as MlpPolicy's argmax),
        // so a NaN can never win. Seeding from combined[0] let a NaN at
        // index 0 beat everything, since no comparison with NaN is true.
        let mut victim = 0;
        let mut max_combined = f32::MIN;
        for (j, &s) in combined.iter().enumerate() {
            if s > max_combined {
                max_combined = s;
                victim = j;
            }
        }

        // Drop the oldest record if the history is at capacity.
        if self.history.len() == self.window_size {
            self.history.pop_front();
        }
        self.history.push_back(EvictionRecord {
            victim_block_id: candidates[victim].block_id,
            expert_choices,
            ensemble_choice: victim,
        });

        victim
    }
}

impl EvictionPolicy for CacheusSelector {
    /// Direct (non-registry) entry point, like `MlpPolicy::select_victim`:
    /// runs the three phases inline, dispatching the MLP expert's rows
    /// once when eligible. The registry never calls this with its lock
    /// held; it goes through `gpu_batch_features` / `finish_gpu_select`
    /// so the dispatch runs unlocked.
    fn select_victim(&mut self, candidates: &[BlockMeta]) -> usize {
        let gpu_scores = self
            .gpu_batch_features(candidates)
            .and_then(|rows| super::mlp::gpu_score_batch(&rows));
        self.decide(candidates, gpu_scores.as_deref())
    }

    /// Phase 1 of a registry decision (#965): if the pool has a
    /// GPU-capable expert (the MLP) and it is eligible, its feature
    /// rows go to the registry's batched dispatch, which runs with
    /// REGISTRY_LOCK dropped. Only that one expert is offloaded; the
    /// others (XGBoost, and the classical ones in `all_5`) stay CPU.
    fn gpu_batch_features(&mut self, candidates: &[BlockMeta])
        -> Option<Vec<BlockFeatures>>
    {
        self.ensure_runtime_config();
        if candidates.is_empty() {
            return None;
        }
        self.experts
            .iter_mut()
            .find(|e| e.provides_gpu_expert_scores())
            .and_then(|e| e.gpu_expert_features(candidates))
    }

    /// Phase 3 (#965). Never dispatches. A config rebuild between the
    /// phases is harmless: the MLP expert re-checks that the scores
    /// fit before using them.
    fn finish_gpu_select(&mut self, candidates: &[BlockMeta],
                         gpu_scores: Option<&[f32]>) -> usize
    {
        self.decide(candidates, gpu_scores)
    }

    /// True when the expert pool contains the MLP, so `gpu use eviction
    /// on` under CACHEUS reports a real GPU path rather than "scaffold
    /// only" (#965). Both shipped pools (`ml_only`, `all_5`) do.
    fn has_gpu_backend(&self) -> bool {
        self.experts.iter().any(|e| e.provides_gpu_expert_scores())
    }

    /// Per-candidate score is the weighted sum of expert scores —
    /// lets CACHEUS nest inside another CACHEUS as an expert, though
    /// we don't exercise that today.
    fn score(&mut self, candidates: &[BlockMeta]) -> Vec<f32> {
        self.ensure_runtime_config();
        let n = candidates.len();
        if n == 0 { return Vec::new(); }
        let mut combined = alloc::vec![0.0_f32; n];
        for (i, expert) in self.experts.iter_mut().enumerate() {
            let scores = expert.score(candidates);
            for (j, &s) in scores.iter().enumerate() {
                combined[j] += self.weights[i] * s;
            }
        }
        combined
    }

    fn update_feedback(&mut self, block_id: u32, was_fault: bool) {
        self.ensure_runtime_config();
        // Search history newest-to-oldest for the matching eviction.
        let found = self
            .history
            .iter()
            .rev()
            .find(|r| r.victim_block_id == block_id)
            .cloned();
        if let Some(record) = found {
            self.update_weights(&record, was_fault);
        }
    }

    fn reset(&mut self) {
        let n = self.experts.len();
        for w in self.weights.iter_mut() { *w = 1.0 / n as f32; }
        self.history.clear();
        for v in self.expert_faults.iter_mut() { *v = 0; }
        for v in self.expert_decisions.iter_mut() { *v = 0; }
        for e in self.experts.iter_mut() { e.reset(); }
        self.trajectory.clear();
    }

    fn name(&self) -> &'static str { "CACHEUS" }

    fn ensemble_weights(&self) -> Option<&[f32]> {
        Some(&self.weights)
    }

    fn ensemble_expert_names(&self) -> Option<Vec<&'static str>> {
        Some(self.experts.iter().map(|e| e.name()).collect())
    }

    fn ensemble_trajectory(&self) -> Option<&[TrajectoryEntry]> {
        // VecDeque's `as_slices` can return two halves when the ring
        // has wrapped. The FFI only iterates in oldest-first order via
        // an indexed copy in `rust_eviction_get_trajectory`, so we
        // return only the contiguous front slice here. Callers that
        // want all entries should go through `trajectory_snapshot`.
        let (front, _) = self.trajectory.as_slices();
        Some(front)
    }

    fn ensemble_trajectory_snapshot(&self, out: &mut [TrajectoryEntry]) -> usize {
        self.trajectory_snapshot(out)
    }
}

impl CacheusSelector {
    /// Copy the full trajectory ring into a caller-owned slice in
    /// oldest-first order. Returns the number of entries written,
    /// capped at `out.len()`. Used by the FFI shim to flatten the
    /// ring across its two halves.
    pub fn trajectory_snapshot(&self, out: &mut [TrajectoryEntry]) -> usize {
        let n = self.trajectory.len().min(out.len());
        for (i, entry) in self.trajectory.iter().take(n).enumerate() {
            out[i] = *entry;
        }
        n
    }

    /// Number of entries currently retained in the trajectory ring.
    pub fn trajectory_len(&self) -> usize { self.trajectory.len() }
}
