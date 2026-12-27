//! End-to-end storage-backed weight-cache harness (#979).
//!
//! Closes the gap between the eviction *policy* machinery and a real
//! storage reload path, on real hardware. The production inference
//! engine holds weights resident and never faults; the `model_mem`
//! pools are otherwise exercised only by synthetic latency
//! microbenchmarks. Here we replay the **simulator's actual per-scenario
//! access traces** (embedded via `include_bytes!`, exported by
//! `slm-os-page-sim/scripts/export_eviction_trace.py`) through the real
//! pools + the active eviction policy, so the per-policy fault rates can
//! be compared directly against the simulator's results — at real
//! reload latency.
//!
//! Two fidelity requirements make the comparison meaningful:
//!
//! 1. **Residency identity = `(model_id, layer_idx, pool_type)`** — the
//!    exact tuple the simulator keys on (`core.py` `content_key`). The
//!    trace records carry it, and on a miss `set_metadata` drives the
//!    same `EvictedContentTracker` feedback the simulator's core does.
//! 2. **Logical-tick time base** — feature-time is driven on the
//!    simulator's tick base (`SIM_TICK_NS` per access) via
//!    `set_clock_override` + `set_eviction_times`, so the recency
//!    feature doesn't collapse the way it would under a tight real-ns
//!    replay loop.
//!
//! Scope (honest): this replays *traces*, not a live LLM forward pass
//! (that maximal version is #980).

use alloc::collections::BTreeMap;
use alloc::vec::Vec;
use core::ptr::addr_of_mut;
use crate::sync::RtLock;

use crate::kernel_ffi;
use super::eviction;
use super::model_mem::{self, ModelHandle, BLOCK_SIZE};

/// Embedded simulator trace blob. Format documented in
/// `export_eviction_trace.py`: magic "EVT1", version u32, seed u32,
/// n_scenarios u32, then a directory of {name[16], n_accesses u32,
/// record_offset u32}, then 8-byte records {model_id u8, pool u8,
/// access_pattern u8, _pad u8, layer_idx i32 LE}.
static EVICTION_TRACE: &[u8] = include_bytes!("eviction_trace.bin");

const TRACE_MAGIC: &[u8; 4] = b"EVT1";
const DIR_ENTRY_LEN: usize = 24; // name[16] + n_accesses u32 + offset u32
const HEADER_LEN: usize = 16; // magic + version + seed + n_scenarios
const RECORD_LEN: usize = 8;
const PATH_MAX: usize = 128;

/// Model priority handed to `set_metadata` for harness blocks.
const HARNESS_PRIORITY: u8 = 4;

/// Number of file block-slots the `--read` path cycles offsets through,
/// so reads stay in-bounds for a modest staged file while still hitting
/// storage. The bytes are irrelevant to fault rate (latency only).
const HARNESS_READ_SLOTS: u64 = 16;

// -----------------------------------------------------------------------------
// Trace blob accessors (pure, on the embedded &[u8])
// -----------------------------------------------------------------------------

fn rd_u32(b: &[u8], off: usize) -> u32 {
    u32::from_le_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}
fn rd_i32(b: &[u8], off: usize) -> i32 {
    i32::from_le_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}

// Every accessor takes the blob, so the host-test evaluation driver
// (eviction-review-1, `mm::eviction::research`) can replay trace files
// other than the embedded one through the same path. A blob that is not
// the embedded one is checked record by record before it is read.

fn trace_valid_in(b: &[u8]) -> bool {
    if b.len() < HEADER_LEN || &b[0..4] != TRACE_MAGIC {
        return false;
    }
    // The directory must be fully present so scenario_dir/scenario_name
    // can't index past the blob.
    let n = rd_u32(b, 12) as usize;
    match n.checked_mul(DIR_ENTRY_LEN).and_then(|d| d.checked_add(HEADER_LEN)) {
        Some(end) => b.len() >= end,
        None => false,
    }
}

fn scenario_count_in(b: &[u8]) -> u32 {
    if !trace_valid_in(b) {
        return 0;
    }
    rd_u32(b, 12)
}

fn scenario_name_in(b: &[u8], idx: u32) -> &[u8] {
    if idx >= scenario_count_in(b) {
        return &[];
    }
    let base = HEADER_LEN + (idx as usize) * DIR_ENTRY_LEN;
    let name = &b[base..base + 16];
    let end = name.iter().position(|&c| c == 0).unwrap_or(16);
    &name[..end]
}

/// `(n_accesses, record_offset)` for scenario `idx` of `b`.
fn scenario_dir_in(b: &[u8], idx: u32) -> Option<(u32, u32)> {
    if idx >= scenario_count_in(b) {
        return None;
    }
    let base = HEADER_LEN + (idx as usize) * DIR_ENTRY_LEN;
    Some((rd_u32(b, base + 16), rd_u32(b, base + 20)))
}

/// Number of scenarios in the embedded trace (0 if the blob is invalid).
pub fn scenario_count() -> u32 {
    scenario_count_in(EVICTION_TRACE)
}

/// Scenario name (null-trimmed) for `idx`, or empty slice if out of range.
pub fn scenario_name(idx: u32) -> &'static [u8] {
    scenario_name_in(EVICTION_TRACE, idx)
}

// -----------------------------------------------------------------------------
// Lock + state
// -----------------------------------------------------------------------------

/// Task context only, `RtLock::lock_yielding` (#1104): held across a
/// whole scenario replay, which allocates from the model pools (and may
/// evict through the eviction registry) and grows `reload_ns`.
static LOCK: RtLock = RtLock::new("mm::weight_cache");

/// A resident block in the harness cache. The harness owns
/// `access_count` + `load_ns` so feature-time is fully under its control
/// (independent of the allocator's wall-clock stamps).
#[derive(Clone, Copy)]
struct Resident {
    handle: ModelHandle,
    access_count: u32,
    load_ns: u64,
}

struct CacheState {
    /// Residency index keyed on the simulator tuple
    /// `(model_id, layer_idx, pool_type)`.
    residency: BTreeMap<(u8, i16, u8), Resident>,
    /// Which residency key owns each pool slot `(pool_id, block_index)`.
    /// An allocation that lands in a slot evicts its previous owner from
    /// `residency`, so the map holds only blocks that are in the pools.
    /// (It was added when the handle generation had 8 bits and an evicted
    /// block's handle validated again after 256 reuses of its slot, a false
    /// hit: #1524.)
    slot_owner: BTreeMap<(u8, u16), (u8, i16, u8)>,
    path: [u8; PATH_MAX],
    block_len: usize,
    do_read: bool,
    tick: u64,
    accesses: u64,
    hits: u64,
    faults: u64,
    weight_faults: u64,
    bytes_reloaded: u64,
    reload_ns: Vec<u64>,
}

static mut STATE: Option<CacheState> = None;

/// Borrow the lazily-initialized state. Caller MUST hold `LOCK`.
///
/// # Safety
/// `LOCK` held; no other reference to `STATE` live.
unsafe fn state_mut() -> &'static mut CacheState {
    let slot = &mut *addr_of_mut!(STATE);
    if slot.is_none() {
        *slot = Some(CacheState {
            residency: BTreeMap::new(),
            slot_owner: BTreeMap::new(),
            path: [0u8; PATH_MAX],
            block_len: BLOCK_SIZE,
            do_read: false,
            tick: 0,
            accesses: 0,
            hits: 0,
            faults: 0,
            weight_faults: 0,
            bytes_reloaded: 0,
            reload_ns: Vec::new(),
        });
    }
    slot.as_mut().unwrap()
}

// -----------------------------------------------------------------------------
// Public API
// -----------------------------------------------------------------------------

/// Aggregate result of replaying one scenario under one policy.
#[derive(Clone, Copy)]
pub struct RunResult {
    pub accesses: u64,
    pub hits: u64,
    pub faults: u64,
    pub bytes_reloaded: u64,
    /// Faults in the weight pool (pool 0) only.
    pub weight_faults: u64,
    pub p50_ns: u64,
    pub p99_ns: u64,
    pub mean_ns: u64,
}

/// Free every block the harness still holds. Handles of evicted blocks are
/// stale, so freeing those does nothing.
fn free_residents(st: &mut CacheState) {
    for (_, res) in st.residency.iter() {
        let _ = model_mem::free(res.handle);
    }
    st.residency.clear();
    st.slot_owner.clear();
}

/// `reset` refused: an ONNX model is loaded, or something other than the
/// harness holds a block of the pools (#1868).
pub const RESET_IN_USE: i32 = -4;

/// (Re)size the pools to match the simulator's cache (weight 64 +
/// workspace 32 blocks by default) and clear harness state for a fresh
/// run. The reinit frees the pools' backing pages, so it is refused, with
/// the pools left alone, while a model is loaded or a block is in use.
///
/// Returns 0 on success, `RESET_IN_USE` if refused, -1 on another failure.
pub fn reset(
    weight_mb: u32,
    workspace_mb: u32,
    path: &[u8],
    block_len: usize,
    do_read: bool,
) -> i32 {
    let want_w = core::cmp::max((weight_mb as usize) & !1usize, 2);
    let want_ws = core::cmp::max((workspace_mb as usize) & !1usize, 2);
    // Always reinit, not just on a size change. `model_mem_reinit` is what
    // clears the global `EvictedContentTracker` (and rebuilds the pools
    // from scratch), so each scenario starts from an identical state. The
    // tracker holds evicted-content keys stamped with the logical-tick
    // clock, which the harness resets to 0 at the start of every scenario;
    // a stale entry from the previous scenario then carries a "future"
    // timestamp that never expires and feeds nondeterministic feedback to
    // stateful policies (ARC ghost lists, CACHEUS online weights). This is
    // the root of the run-to-run instability in #981 (adversarial swung
    // 6%->93% across back-to-back runs). The per-scenario policy reset in
    // `run_scenario` handles within-row cross-scenario policy state; this
    // handles the pool + tracker.
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held.
    let st = unsafe { state_mut() };
    // A run frees its blocks when it ends; this is for one that did not.
    free_residents(st);
    // The registry is asked as well as the pools: a loaded model whose
    // blocks were evicted holds none.
    if crate::loader::registry::count() != 0 {
        return RESET_IN_USE;
    }
    match model_mem::model_mem_reinit(want_w, want_ws) {
        Ok(()) => {}
        Err(model_mem::AllocError::InUse) => return RESET_IN_USE,
        Err(_) => return -1,
    }
    st.path = [0u8; PATH_MAX];
    let n = core::cmp::min(path.len(), PATH_MAX - 1);
    st.path[..n].copy_from_slice(&path[..n]);
    st.block_len = if block_len == 0 { BLOCK_SIZE } else { block_len };
    st.do_read = do_read;
    st.tick = 0;
    st.accesses = 0;
    st.hits = 0;
    st.faults = 0;
    st.weight_faults = 0;
    st.bytes_reloaded = 0;
    st.reload_ns.clear();
    0
}

/// One access on the simulator tuple `(model_id, layer_idx, pool)` with
/// the observed `access_pattern`. Returns `true` on a residency hit,
/// `false` on a miss (which ran a real eviction via the active policy +
/// an optional real storage read). Feature-time is driven on the
/// simulator's logical-tick base.
fn access(st: &mut CacheState, model_id: u8, layer_idx: i16, pool: u8, ap: u8) -> bool {
    st.tick += 1;
    let now_ns = st.tick.wrapping_mul(eviction::SIM_TICK_NS);
    // Drive feature-extraction `now` on the tick base — including the
    // eviction that may fire inside the alloc below.
    eviction::set_clock_override(now_ns);

    let key = (model_id, layer_idx, pool);
    st.accesses += 1;

    // Test builds: tell the research baselines about every request (ARC
    // must see hits as well as misses; the eviction trait shows it only
    // the candidates of a miss).
    #[cfg(test)]
    {
        let hit = st
            .residency
            .get(&key)
            .map_or(false, |r| model_mem::get_ptr(r.handle).is_some());
        eviction::research::observe_access(key, hit);
    }

    if let Some(res) = st.residency.get(&key).copied() {
        if model_mem::get_ptr(res.handle).is_some() {
            let count = res.access_count.saturating_add(1);
            let _ = model_mem::set_access_pattern(res.handle, ap);
            let _ = model_mem::set_eviction_times(res.handle, res.load_ns, now_ns, count);
            st.residency.insert(
                key,
                Resident { handle: res.handle, access_count: count, load_ns: res.load_ns },
            );
            st.hits += 1;
            return true;
        }
        st.residency.remove(&key);
    }

    // Miss: real eviction (if the target pool is full) + real reload.
    let t0 = kernel_ffi::get_time_ns(); // wall clock — for latency only
    let alloc = if pool == 0 {
        model_mem::alloc_weights(st.block_len)
    } else {
        model_mem::alloc_workspace(st.block_len)
    };
    let h = match alloc {
        Ok(h) => h,
        Err(_) => return false, // pool full + all pinned
    };
    if let Some(old) = st.slot_owner.insert(h.slot(), key) {
        if old != key {
            st.residency.remove(&old);
        }
    }
    let _ = model_mem::set_metadata(h, model_id, layer_idx, HARNESS_PRIORITY);
    let _ = model_mem::set_access_pattern(h, ap);
    let _ = model_mem::set_eviction_times(h, now_ns, now_ns, 1);
    if st.do_read {
        // Pinned while the read fills it: a model that another task loads
        // could otherwise evict the block, get its slot, and have its
        // weights overwritten by the rest of the read.
        let pin = model_mem::BlockPin::new(h);
        if let (Ok(_), Some(ptr)) = (&pin, model_mem::get_ptr(h)) {
            // Cycle offsets through the file's first 16 block-slots so
            // reads stay in-bounds for a modest staged file while still
            // hitting storage (the bytes are irrelevant to fault rate).
            let off = (st.tick % HARNESS_READ_SLOTS).wrapping_mul(st.block_len as u64);
            // SAFETY: ptr valid for BLOCK_SIZE; block_len <= BLOCK_SIZE.
            let dst = unsafe { core::slice::from_raw_parts_mut(ptr, st.block_len) };
            let _ = kernel_ffi::vfs_pread(&st.path, off, dst);
        }
    }
    st.residency
        .insert(key, Resident { handle: h, access_count: 1, load_ns: now_ns });

    let t1 = kernel_ffi::get_time_ns();
    st.faults += 1;
    if pool == 0 {
        st.weight_faults += 1;
    }
    st.bytes_reloaded += st.block_len as u64;
    st.reload_ns.push(t1.saturating_sub(t0));
    false
}

/// Replay scenario `idx` from the embedded trace through the active
/// policy + real pools, returning aggregate stats. Pools must already be
/// sized via `reset`.
pub fn run_scenario(idx: u32) -> Option<RunResult> {
    run_scenario_in(EVICTION_TRACE, idx)
}

/// Replay scenario `idx` of the EVT1 blob `blob` (the embedded trace,
/// or in host tests a trace file). Records past the end of `blob` stop
/// the replay.
fn run_scenario_in(blob: &[u8], idx: u32) -> Option<RunResult> {
    let (n_acc, rec_off) = scenario_dir_in(blob, idx)?;
    let rec_off = rec_off as usize;

    // Reset each pool's active policy so stateful policies start fresh per
    // scenario, matching the sibling sim's per-run `policy.reset()`
    // (`slm-os-page-sim/scripts/benchmark.py`). Stateless policies
    // (LRU/LFU/SLM/first_candidate) rank from the passed-in BlockMeta and
    // are unaffected; CACHEUS (online weights) and ARC (ghost lists) carry
    // learned state across scenarios otherwise, making fault counts depend
    // on run history (#981). Done outside the harness LOCK — `reset` takes
    // the registry lock, which `access()` also acquires while we hold LOCK.
    let _ = eviction::with_active_policy_for_pool(eviction::PoolType::Weight, |p| p.reset());
    let _ = eviction::with_active_policy_for_pool(eviction::PoolType::Workspace, |p| p.reset());

    // Pin the feature inputs that come from outside the replay (#1442):
    // the loaded-model count and the active-inference table depend on
    // what else ran on this boot. Pool utilisation stays live: `reset`
    // rebuilt the pools, so it is a function of the replay alone.
    let _pin = eviction::PinnedGlobals::new(eviction::GlobalsPin {
        num_models: Some(0),
        active_inferences: Some(0),
        ..Default::default()
    });

    {
        let _g = LOCK.lock_yielding();
        // SAFETY: LOCK held.
        let st = unsafe { state_mut() };
        // Fresh counters/residency for this scenario (pools already sized).
        free_residents(st);
        st.tick = 0;
        st.accesses = 0;
        st.hits = 0;
        st.faults = 0;
        st.weight_faults = 0;
        st.bytes_reloaded = 0;
        st.reload_ns.clear();

        for a in 0..n_acc as usize {
            let r = rec_off + a * RECORD_LEN;
            if r + RECORD_LEN > blob.len() {
                break;
            }
            let model_id = blob[r];
            let pool = blob[r + 1];
            let ap = blob[r + 2];
            let layer_idx = rd_i32(blob, r + 4) as i16;
            access(st, model_id, layer_idx, pool, ap);
        }
        // The harness is done with the blocks. Left allocated, they would
        // keep every later reinit from resizing the pools.
        free_residents(st);
    }

    // Revert the clock override so production feature extraction uses
    // wall-clock again.
    eviction::clear_clock_override();

    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held.
    let st = unsafe { state_mut() };
    let mut v = st.reload_ns.clone();
    v.sort_unstable();
    let pct = |q_num: u64, q_den: u64| -> u64 {
        if v.is_empty() {
            0
        } else {
            v[((v.len() as u64 - 1) * q_num / q_den) as usize]
        }
    };
    let mean = if v.is_empty() {
        0
    } else {
        v.iter().sum::<u64>() / (v.len() as u64)
    };
    Some(RunResult {
        accesses: st.accesses,
        hits: st.hits,
        faults: st.faults,
        bytes_reloaded: st.bytes_reloaded,
        weight_faults: st.weight_faults,
        p50_ns: pct(50, 100),
        p99_ns: pct(99, 100),
        mean_ns: mean,
    })
}

/// The residency keys of scenario `idx` of `blob`, in access order
/// (host tests: Bélády needs the future).
#[cfg(test)]
fn scenario_keys_in(blob: &[u8], idx: u32) -> Vec<(u8, i16, u8)> {
    let mut v = Vec::new();
    if let Some((n, off)) = scenario_dir_in(blob, idx) {
        for a in 0..n as usize {
            let r = off as usize + a * RECORD_LEN;
            if r + RECORD_LEN > blob.len() {
                break;
            }
            v.push((blob[r], rd_i32(blob, r + 4) as i16, blob[r + 1]));
        }
    }
    v
}

#[cfg(all(test, feature = "ai_eviction"))]
mod tests {
    //! End-to-end replay of the embedded simulator traces through the
    //! real pools and `evict_and_retry` (#1066). The classical policies
    //! are deterministic, so their fault rates are pinned to the table
    //! in docs/eviction.md ("Eviction E2E"). A change to the eviction
    //! path that alters any victim choice shows up here. The ML
    //! policies are left out: they take minutes on the host and their
    //! compiled-in models change between releases.
    use super::*;
    use crate::mm::eviction::registry::make_policy_by_name;
    extern crate std;

    #[test]
    fn classical_policy_fault_rates_match_reference_table() {
        let table: [(&str, [u64; 8]); 5] = [
            ("first_candidate", [55, 69, 69, 66, 56, 66, 4, 51]),
            ("lru", [79, 82, 75, 54, 86, 72, 100, 75]),
            ("lfu", [79, 82, 75, 54, 86, 72, 100, 50]),
            ("arc", [79, 81, 75, 46, 76, 72, 5, 59]),
            ("slm", [79, 82, 75, 54, 86, 72, 100, 75]),
        ];
        for (name, want) in table {
            for pool in [eviction::PoolType::Weight, eviction::PoolType::Workspace] {
                eviction::set_eviction_policy_for_pool(pool, make_policy_by_name(name).unwrap());
            }
            let mut got = [0u64; 8];
            for i in 0..scenario_count() {
                assert_eq!(reset(128, 64, b"x\0", 2048, false), 0);
                let r = run_scenario(i).unwrap();
                got[i as usize] = r.faults * 100 / r.accesses.max(1);
            }
            assert_eq!(got, want, "{} fault% row changed", name);
        }
        eviction::reset_to_default();
    }

    /// #1868: the replay resizes the pools, which would take the memory of a
    /// loaded model away, and its first block would get the model's slot and
    /// generation. It is refused, and the model stays as it is.
    #[test]
    fn a_replay_is_refused_while_a_model_is_loaded() {
        use crate::loader::registry;
        model_mem::ensure_pools_for_tests();
        for i in 0..registry::MAX_MODELS {
            let _ = registry::unload_model(i);
        }
        model_mem::free_all_blocks_for_tests();
        let mnist = include_bytes!("../../../models/test/mnist.onnx");
        let idx = registry::load_model(b"mnist", mnist).expect("load");
        let weights = registry::get_weights(idx).expect("weights");
        let p = model_mem::get_ptr(weights).expect("ptr");
        // SAFETY: the block is 2 MB and stays allocated while loaded.
        let head = |p: *mut u8| unsafe { core::slice::from_raw_parts(p, 4096) }.to_vec();
        let before = head(p);
        let blocks = model_mem::weight_pool_stats().total_blocks;

        assert_eq!(reset(8, 8, b"x\0", 2048, false), RESET_IN_USE);
        assert_eq!(crate::rust_model_mem_reinit(8, 8), -2);
        assert_eq!(model_mem::weight_pool_stats().total_blocks, blocks);
        assert_eq!(model_mem::get_ptr(weights), Some(p));
        assert!(head(p) == before);

        // Evicted blocks (#1763) don't count as a free pool: the model is
        // still in the registry.
        model_mem::free_all_blocks_for_tests();
        assert_eq!(reset(8, 8, b"x\0", 2048, false), RESET_IN_USE);
        assert_eq!(crate::rust_model_mem_reinit(8, 8), -2);

        registry::unload_model(idx).expect("unload");
        // An inference that outlives the unload: only its pin is left.
        let h = model_mem::alloc_weights(BLOCK_SIZE).expect("alloc");
        assert_eq!(crate::rust_eviction_e2e_check(), -4);
        let pin = model_mem::BlockPin::new(h).expect("pin");
        // Two references, as while a load fills the block: "shared" in the
        // statistics, not "allocated".
        assert_eq!(model_mem::weight_pool_stats().allocated_blocks, 0);
        assert_eq!(crate::rust_eviction_e2e_check(), -4);
        assert_eq!(reset(8, 8, b"x\0", 2048, false), RESET_IN_USE);
        model_mem::free(h).expect("free");
        assert_eq!(crate::rust_eviction_e2e_check(), -4);
        assert_eq!(reset(8, 8, b"x\0", 2048, false), RESET_IN_USE);
        drop(pin);
        assert_eq!(crate::rust_eviction_e2e_check(), 0);

        // Free again. A run leaves nothing allocated behind it, and the
        // model's old handle is stale in the new pool.
        assert_eq!(reset(8, 8, b"x\0", 2048, false), 0);
        assert!(run_scenario(0).unwrap().faults > 0);
        assert_eq!(model_mem::weight_pool_stats().free_blocks, 4);
        assert_eq!(model_mem::workspace_pool_stats().free_blocks, 4);
        let new = model_mem::alloc_weights(BLOCK_SIZE).expect("alloc");
        assert_eq!(new.slot(), weights.slot());
        assert!(model_mem::get_ptr(weights).is_none());
        model_mem::free(new).expect("free");
        assert_eq!(crate::rust_model_mem_reinit(blocks as u32 * 2, 8), 0);
    }

    /// A replay with `--read` writes the file through a raw pointer. While it
    /// does, another task's allocation from the full pool must not evict the
    /// block and get its memory.
    #[test]
    fn a_block_is_not_evicted_while_the_replay_reads_into_it() {
        use core::sync::atomic::{AtomicU32, Ordering};
        static READS: AtomicU32 = AtomicU32::new(0);
        static TAKEN: AtomicU32 = AtomicU32::new(0);
        fn other_task(dst: *mut u8) {
            READS.fetch_add(1, Ordering::SeqCst);
            // One of the pools is the one read into. The other may give up
            // its block.
            for h in [model_mem::alloc_weights(BLOCK_SIZE), model_mem::alloc_workspace(BLOCK_SIZE)]
                .into_iter()
                .flatten()
            {
                if model_mem::get_ptr(h) == Some(dst) {
                    TAKEN.fetch_add(1, Ordering::SeqCst);
                }
                model_mem::free(h).expect("free");
            }
        }
        model_mem::ensure_pools_for_tests();
        model_mem::free_all_blocks_for_tests();
        let blocks = |s: model_mem::PoolStats| s.total_blocks as u32;
        let home = (blocks(model_mem::weight_pool_stats()), blocks(model_mem::workspace_pool_stats()));

        // One block in each pool, so every allocation has one candidate.
        assert_eq!(reset(2, 2, b"x\0", 2048, true), 0);
        crate::test_ffi_stubs::on_vfs_pread(Some(other_task));
        let r = run_scenario(0);
        crate::test_ffi_stubs::on_vfs_pread(None);
        assert_eq!(u64::from(READS.load(Ordering::SeqCst)), r.unwrap().faults);
        assert!(READS.load(Ordering::SeqCst) > 0);
        assert_eq!(TAKEN.load(Ordering::SeqCst), 0);
        // Every pin was given back.
        assert_eq!(model_mem::weight_pool_stats().free_blocks, 1);
        assert_eq!(model_mem::workspace_pool_stats().free_blocks, 1);
        assert_eq!(crate::rust_model_mem_reinit(home.0 * 2, home.1 * 2), 0);
    }

    /// #1442: a replay must not depend on how fast the board runs it.
    /// CACHEUS learns online from the evicted-content tracker, which
    /// stamps and expires entries on wall-clock time (200 ms window), not
    /// on the replay's logical ticks. A slow board could therefore feed it
    /// different feedback from a fast one. The host wall clock here moves
    /// 0, 1 or 20 ms per read; every scenario must give the same count.
    #[test]
    fn cacheus_replay_does_not_depend_on_replay_speed() {
        use core::sync::atomic::Ordering;
        use crate::slm::decoder::tests::{TEST_WALL_CLOCK_NS, TEST_WALL_CLOCK_STEP_NS};
        let speeds = [0u64, 1_000_000, 20_000_000];
        let mut faults = [[0u64; 8]; 3];
        for (i, step_ns) in speeds.iter().enumerate() {
            for s in 0..scenario_count() {
                for pool in [eviction::PoolType::Weight, eviction::PoolType::Workspace] {
                    eviction::set_eviction_policy_for_pool(pool, make_policy_by_name("cacheus").unwrap());
                }
                TEST_WALL_CLOCK_NS.store(0, Ordering::Relaxed);
                TEST_WALL_CLOCK_STEP_NS.store(*step_ns, Ordering::Relaxed);
                assert_eq!(reset(128, 64, b"x\0", 2048, false), 0);
                faults[i][s as usize] = run_scenario(s).unwrap().faults;
            }
        }
        TEST_WALL_CLOCK_STEP_NS.store(0, Ordering::Relaxed);
        TEST_WALL_CLOCK_NS.store(0, Ordering::Relaxed);
        eviction::reset_to_default();
        extern crate std;
        std::println!("cacheus e2e faults by replay speed: {:?}", faults);
        assert_eq!(faults[0], faults[1], "CACHEUS e2e faults depend on replay speed");
        assert_eq!(faults[0], faults[2], "CACHEUS e2e faults depend on replay speed");
    }

    // ---------------------------------------------------------------------
    // eviction-review-1: research baselines, hand traces, first_candidate
    // audit and the evaluation driver.
    // ---------------------------------------------------------------------

    use crate::mm::eviction::research::{self, Key};
    use std::vec::Vec;
    use std::string::String;
    use std::sync::{Arc, Mutex};

    /// EVT1 blob from a list of `(name, records)`; a record is
    /// `(model_id, pool, access_pattern, layer_idx)`.
    fn make_blob(scen: &[(&str, Vec<(u8, u8, u8, i32)>)]) -> &'static [u8] {
        let mut out = Vec::new();
        out.extend_from_slice(b"EVT1");
        out.extend_from_slice(&1u32.to_le_bytes());
        out.extend_from_slice(&0u32.to_le_bytes());
        out.extend_from_slice(&(scen.len() as u32).to_le_bytes());
        let mut off = HEADER_LEN + DIR_ENTRY_LEN * scen.len();
        let mut body = Vec::new();
        for (name, recs) in scen {
            let mut nm = [0u8; 16];
            nm[..name.len()].copy_from_slice(name.as_bytes());
            out.extend_from_slice(&nm);
            out.extend_from_slice(&(recs.len() as u32).to_le_bytes());
            out.extend_from_slice(&(off as u32).to_le_bytes());
            for &(m, p, ap, l) in recs {
                body.extend_from_slice(&[m, p, ap, 0]);
                body.extend_from_slice(&l.to_le_bytes());
            }
            off += recs.len() * RECORD_LEN;
        }
        out.extend_from_slice(&body);
        std::boxed::Box::leak(out.into_boxed_slice())
    }

    /// Replay scenario `idx` of `blob` under `policy` (both pools), with
    /// pools of `wb` weight and `wsb` workspace blocks. Returns faults.
    fn replay(blob: &'static [u8], idx: u32, policy: &str, wb: usize, wsb: usize, seed: u64)
        -> RunResult
    {
        let keys: Vec<Key> = scenario_keys_in(blob, idx);
        let (pw, aw) = research::make(policy, &keys, seed, wb, 0).expect(policy);
        let (pws, aws) = research::make(policy, &keys, seed, wsb, 1).expect(policy);
        eviction::set_eviction_policy_for_pool(eviction::PoolType::Weight, pw);
        eviction::set_eviction_policy_for_pool(eviction::PoolType::Workspace, pws);
        let states: Vec<Arc<Mutex<research::ArcState>>> =
            [aw, aws].into_iter().flatten().collect();
        if !states.is_empty() {
            research::set_access_observer(Some(std::boxed::Box::new(move |k, _hit| {
                for s in &states {
                    s.lock().unwrap().access(k);
                }
            })));
        }
        assert_eq!(reset((wb * 2) as u32, (wsb * 2) as u32, b"x\0", 2048, false), 0);
        let r = run_scenario_in(blob, idx).unwrap();
        research::set_access_observer(None);
        eviction::reset_to_default();
        r
    }

    /// Audit (ignored; eviction-review-1 §2.2): how a learned policy picks
    /// its victim. Replays each trace of `AUDIT_MANIFEST` (the
    /// `eviction_review_eval` format; column 5 lists the policies, default
    /// `mlp`) with the policy wrapped in a probe that scores the candidates
    /// through the policy's own `score` (the path `select_victim` takes),
    /// and appends one CSV row per (trace, policy, pool) to `AUDIT_OUT`:
    /// `file,scenario,policy,pool,decisions,pick_newest_load,pick_lru,
    /// pick_index0,top_tied,newest_unique_top`.
    /// `top_tied`: decisions with more than one candidate at the top score;
    /// `newest_unique_top`: decisions where the most recently loaded block
    /// alone has the top score (chosen from the features, not by tie order).
    #[test]
    #[ignore]
    fn audit_learned_decisions() {
        use std::io::Write;
        #[derive(Default)]
        struct Tally {
            decisions: u64,
            newest: u64,
            lru: u64,
            idx0: u64,
            tied: u64,
            newest_unique_top: u64,
        }
        struct Probe {
            inner: std::boxed::Box<dyn eviction::EvictionPolicy + Send>,
            t: Arc<Mutex<Tally>>,
        }
        impl eviction::EvictionPolicy for Probe {
            fn select_victim(&mut self, c: &[eviction::BlockMeta]) -> usize {
                let scores = self.inner.score(c);
                let v = self.inner.select_victim(c);
                let top = scores.iter().cloned().fold(f32::MIN, f32::max);
                let at_top = scores.iter().filter(|&&s| s == top).count();
                let newest = c.iter().map(|b| b.load_time).max().unwrap();
                let oldest = c.iter().map(|b| b.last_access_time).min().unwrap();
                let newest_idx: Vec<usize> =
                    (0..c.len()).filter(|&i| c[i].load_time == newest).collect();
                let mut t = self.t.lock().unwrap();
                t.decisions += 1;
                t.newest += (c[v].load_time == newest) as u64;
                t.lru += (c[v].last_access_time == oldest) as u64;
                t.idx0 += (v == 0) as u64;
                t.tied += (at_top > 1) as u64;
                t.newest_unique_top +=
                    (at_top == 1 && newest_idx.len() == 1 && scores[newest_idx[0]] == top) as u64;
                v
            }
            fn update_feedback(&mut self, id: u32, fault: bool) {
                self.inner.update_feedback(id, fault)
            }
            fn reset(&mut self) { self.inner.reset() }
            fn name(&self) -> &'static str { "LearnedProbe" }
        }
        let manifest = std::env::var("AUDIT_MANIFEST").expect("AUDIT_MANIFEST");
        let mut out = std::fs::OpenOptions::new().create(true).append(true)
            .open(std::env::var("AUDIT_OUT").expect("AUDIT_OUT")).unwrap();
        for line in std::fs::read_to_string(&manifest).unwrap().lines() {
            if line.trim().is_empty() || line.starts_with('#') {
                continue;
            }
            let f: Vec<&str> = line.split('\t').collect();
            let (wb, wsb): (usize, usize) = (f[1].parse().unwrap(), f[2].parse().unwrap());
            let pols: Vec<&str> = match f.get(4) {
                Some(p) if !p.is_empty() => p.split(',').collect(),
                _ => std::vec!["mlp"],
            };
            let blob: &'static [u8] = std::boxed::Box::leak(
                std::fs::read(f[0]).unwrap().into_boxed_slice());
            for s in 0..scenario_count_in(blob) {
                let name = String::from_utf8_lossy(scenario_name_in(blob, s)).into_owned();
                for pol in &pols {
                    let tw = Arc::new(Mutex::new(Tally::default()));
                    let tws = Arc::new(Mutex::new(Tally::default()));
                    eviction::set_eviction_policy_for_pool(eviction::PoolType::Weight,
                        std::boxed::Box::new(Probe { inner: make_policy_by_name(pol).unwrap(), t: tw.clone() }));
                    eviction::set_eviction_policy_for_pool(eviction::PoolType::Workspace,
                        std::boxed::Box::new(Probe { inner: make_policy_by_name(pol).unwrap(), t: tws.clone() }));
                    assert_eq!(reset((wb * 2) as u32, (wsb * 2) as u32, b"x\0", 2048, false), 0);
                    let _ = run_scenario_in(blob, s).unwrap();
                    eviction::reset_to_default();
                    for (pool, t) in [(0, tw), (1, tws)] {
                        let t = t.lock().unwrap();
                        if t.decisions == 0 {
                            continue;
                        }
                        writeln!(out, "{},{},{},{},{},{},{},{},{},{}",
                                 f[0].rsplit('/').next().unwrap(), name, pol, pool, t.decisions,
                                 t.newest, t.lru, t.idx0, t.tied, t.newest_unique_top).unwrap();
                    }
                }
            }
        }
    }

    fn letters(s: &str) -> Vec<(u8, u8, u8, i32)> {
        s.split(' ').map(|c| (1u8, 0u8, 0u8, (c.as_bytes()[0] - b'A') as i32)).collect()
    }

    /// The hand-computed traces of docs/evidence/eviction-review-1/
    /// reference/hand_traces.md, replayed through the real pools with a
    /// 3-block weight pool. Bélády's counts are the hand derivations; the
    /// others are reference/refsim.py's (an independent simulator).
    #[test]
    fn belady_matches_hand_computed_traces() {
        let blob = make_blob(&[
            ("H1", letters("A B C D A B E A B C D E")),
            ("H2", letters("A B C D A B C D A B C D")),
            ("H3", letters("A A B B C D A E A F A B")),
        ]);
        // policy -> misses on H1, H2, H3
        let want: [(&str, [u64; 3]); 6] = [
            ("belady", [7, 6, 6]),
            ("lru", [10, 12, 8]),
            ("lfu", [10, 12, 6]),
            ("clock", [9, 12, 8]),
            ("arc_ref", [10, 12, 6]),
            ("load_mru", [8, 8, 6]),
        ];
        for (pol, w) in want {
            for i in 0..3u32 {
                let r = replay(blob, i, pol, 3, 1, 1);
                assert_eq!(r.faults, w[i as usize], "{} on H{}", pol, i + 1);
            }
        }
    }

    /// Audit (review §2): in this replay the candidate list is in slot
    /// order and allocation is first-fit, so the slot an eviction frees
    /// is the slot the incoming block takes. After a pool's first
    /// eviction, slot-order index 0 therefore always holds the block
    /// loaded last: `first_candidate` is "evict the most recently loaded
    /// block" (MRU by load time). Checked decision by decision on every
    /// embedded scenario.
    /// Candidate-order control: LRU and Bélády decide from block contents,
    /// so reversing or shuffling the candidate list changes nothing;
    /// first_candidate reads the slot order, so it does change.
    #[test]
    fn permuted_candidates_change_only_order_dependent_policies() {
        let mut t = Vec::new();
        for i in 0..400i32 {
            t.push((1u8, 0u8, 0u8, (i * 7) % 23));
            t.push((1u8, 0u8, 0u8, i % 5));
        }
        let blob = make_blob(&[("perm", t)]);
        for p in ["lru", "belady"] {
            let base = replay(blob, 0, p, 6, 1, 1).faults;
            for v in ["@rev", "@shuf"] {
                let name = alloc::format!("{p}{v}");
                assert_eq!(replay(blob, 0, &name, 6, 1, 1).faults, base, "{name}");
            }
        }
        let fc = replay(blob, 0, "first_candidate", 6, 1, 1).faults;
        assert_ne!(replay(blob, 0, "first_candidate@rev", 6, 1, 1).faults, fc);
        assert_ne!(replay(blob, 0, "first_candidate@shuf", 6, 1, 1).faults, fc);
    }

    #[test]
    fn first_candidate_evicts_the_most_recently_loaded_block() {
        struct Probe {
            log: Arc<Mutex<Vec<(usize, bool)>>>,
        }
        impl eviction::EvictionPolicy for Probe {
            fn select_victim(&mut self, c: &[eviction::BlockMeta]) -> usize {
                let newest = c.iter().map(|b| b.load_time).max().unwrap();
                self.log.lock().unwrap().push((c.len(), c[0].load_time == newest));
                0
            }
            fn name(&self) -> &'static str { "FirstCandidateProbe" }
        }
        for s in 0..scenario_count() {
            let wlog = Arc::new(Mutex::new(Vec::new()));
            let slog = Arc::new(Mutex::new(Vec::new()));
            eviction::set_eviction_policy_for_pool(
                eviction::PoolType::Weight, std::boxed::Box::new(Probe { log: wlog.clone() }));
            eviction::set_eviction_policy_for_pool(
                eviction::PoolType::Workspace, std::boxed::Box::new(Probe { log: slog.clone() }));
            assert_eq!(reset(128, 64, b"x\0", 2048, false), 0);
            let probe = run_scenario(s).unwrap();
            for log in [wlog, slog] {
                let l = log.lock().unwrap();
                // Every decision after the pool's first one picks the newest block.
                assert!(l.iter().skip(1).all(|&(_, newest)| newest),
                        "scenario {}: first candidate was not the newest block", s);
            }
            eviction::reset_to_default();
            // Same fault count as first_candidate itself.
            let fc = replay(EVICTION_TRACE, s, "first_candidate", 64, 32, 0);
            assert_eq!(probe.faults, fc.faults);
        }
    }

    /// Audit excerpt (ignored; eviction-review-1): the candidate lists
    /// first_candidate sees in the e2e replay of one embedded scenario, with
    /// each candidate's slot, key, load tick, last-access tick and access
    /// count, written to `AUDIT_OUT`. Shows that index 0 is the lowest slot
    /// and, after the first eviction, the block loaded last.
    #[test]
    #[ignore]
    fn audit_first_candidate_excerpt() {
        use std::io::Write;
        struct Log {
            log: Arc<Mutex<Vec<Vec<eviction::BlockMeta>>>>,
        }
        impl eviction::EvictionPolicy for Log {
            fn select_victim(&mut self, c: &[eviction::BlockMeta]) -> usize {
                self.log.lock().unwrap().push(c.to_vec());
                0
            }
            fn name(&self) -> &'static str { "FirstCandidateLog" }
        }
        let scen: u32 = std::env::var("AUDIT_SCENARIO").ok().and_then(|v| v.parse().ok()).unwrap_or(0);
        let wlog = Arc::new(Mutex::new(Vec::new()));
        eviction::set_eviction_policy_for_pool(
            eviction::PoolType::Weight, std::boxed::Box::new(Log { log: wlog.clone() }));
        eviction::set_eviction_policy_for_pool(
            eviction::PoolType::Workspace, std::boxed::Box::new(Log { log: Arc::new(Mutex::new(Vec::new())) }));
        assert_eq!(reset(128, 64, b"x\0", 2048, false), 0);
        let r = run_scenario(scen).unwrap();
        eviction::reset_to_default();
        let mut out = std::fs::File::create(std::env::var("AUDIT_OUT").expect("AUDIT_OUT")).unwrap();
        let l = wlog.lock().unwrap();
        writeln!(out, "# scenario {} ({}), weight pool 64 blocks: {} accesses, {} faults, {} weight-pool decisions",
                 scen, core::str::from_utf8(scenario_name(scen)).unwrap_or("?").trim_end_matches(char::from(0)), r.accesses, r.faults, l.len()).unwrap();
        writeln!(out, "# ticks = feature clock / SIM_TICK_NS (one tick per replayed access); * = victim (index 0)").unwrap();
        let tick = eviction::SIM_TICK_NS;
        for &d in &[0usize, 1, 2, 3, 200, 201] {
            let Some(c) = l.get(d) else { continue };
            let newest = c.iter().map(|b| b.load_time).max().unwrap();
            let lru = c.iter().map(|b| b.last_access_time).min().unwrap();
            writeln!(out, "\ndecision {d}: {} candidates; newest load tick {}, oldest last-access tick {}",
                     c.len(), newest / tick, lru / tick).unwrap();
            writeln!(out, "  idx slot model layer load_tick last_tick count").unwrap();
            for (i, b) in c.iter().enumerate() {
                if i < 5 || i + 2 >= c.len() {
                    writeln!(out, "{} {:3} {:4} {:5} {:5} {:9} {:9} {:5}{}",
                             if i == 0 { "*" } else { " " }, i, b.block_id & 0x00FF_FFFF, b.model_id,
                             b.layer_idx, b.load_time / tick, b.last_access_time / tick, b.access_count,
                             if b.load_time == newest { "  <- newest load" } else if b.last_access_time == lru { "  <- LRU" } else { "" }).unwrap();
                } else if i == 5 {
                    writeln!(out, "  ...").unwrap();
                }
            }
        }
    }

    /// Evaluation driver (ignored: run by docs/evidence/eviction-review-1/
    /// run_eval.sh). Reads `EVAL_MANIFEST`, one replay job per line:
    /// `<evt1 path>\t<weight blocks>\t<workspace blocks>\t<seed>\t<policies,comma>`
    /// and appends CSV rows to `EVAL_OUT`:
    /// `file,scenario,policy,accesses,hits,faults,weight_faults,elapsed_ms`.
    #[test]
    #[ignore]
    fn eviction_review_eval() {
        use std::io::Write;
        let manifest = std::env::var("EVAL_MANIFEST").expect("EVAL_MANIFEST");
        let out_path = std::env::var("EVAL_OUT").expect("EVAL_OUT");
        let mut out = std::fs::OpenOptions::new().create(true).append(true)
            .open(&out_path).unwrap();
        for line in std::fs::read_to_string(&manifest).unwrap().lines() {
            if line.trim().is_empty() || line.starts_with('#') {
                continue;
            }
            let f: Vec<&str> = line.split('\t').collect();
            let path = f[0];
            let wb: usize = f[1].parse().unwrap();
            let wsb: usize = f[2].parse().unwrap();
            let seed: u64 = f[3].parse().unwrap();
            let pols: Vec<String> = match f.get(4) {
                Some(p) if !p.is_empty() => p.split(',').map(String::from).collect(),
                _ => research::default_policies(),
            };
            let blob: &'static [u8] = std::boxed::Box::leak(
                std::fs::read(path).unwrap().into_boxed_slice());
            assert!(trace_valid_in(blob), "{}: not an EVT1 trace", path);
            for s in 0..scenario_count_in(blob) {
                let name = String::from_utf8_lossy(scenario_name_in(blob, s)).into_owned();
                for pol in &pols {
                    let t0 = std::time::Instant::now();
                    let r = replay(blob, s, pol, wb, wsb, seed);
                    let ms = t0.elapsed().as_millis();
                    writeln!(out, "{},{},{},{},{},{},{},{}",
                             path.rsplit('/').next().unwrap(), name, pol,
                             r.accesses, r.hits, r.faults, r.weight_faults, ms).unwrap();
                }
            }
        }
    }

}
