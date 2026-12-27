//! Demand paging of SLM weights through the 2 MB weight pool (#1534).
//!
//! While the pager is on (`slm pager on`), [`forward_one`] reads every weight
//! from blocks of the weight pool (`mm::model_mem`) instead of the loaded
//! model. A block is one 2 MB piece of the GGUF file. The first read of a
//! block fills it, from the loaded copy in RAM or from the same file on the
//! SD card, and a full pool evicts with the active eviction policy. The
//! output has the same bits as without the pager. Built only with
//! `WEIGHT_PAGER=ON`; for measuring eviction policies on real accesses.
//!
//! **Accesses.** A run of reads in one block is one access, also across
//! tensors and tokens. The first of a run counts as a hit (and `touch`es the
//! block) or a fault. `scripts/slm-trace-to-evt.py` cuts a recorded trace the
//! same way, so an offline replay gives the same faults.
//!
//! **Pins.** A [`Step`] holds at most one block pinned, and lets go of it
//! before it asks for the next one, so the policy sees every other block. A
//! read that crosses a block border is copied together first ([`Step::bytes`]).
//!
//! **Locking.** The state belongs to the `slm::registry` lock, which a forward
//! pass holds from start to end. The counters are atomics, so `slm pager
//! stats` works during a prompt. A task killed in a forward pass leaves its
//! block pinned and maybe a CPU worker that still reads it:
//! `registry::recover_killed_holder` calls [`holder_was_killed`], and the next
//! user of the pager waits for that worker and empties the pool (`repair`).
//!
//! [`forward_one`]: crate::slm::forward::forward_one

use alloc::vec::Vec;
use core::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering};

use crate::inference::ops_transformer::matmul_quant_rows;
use crate::inference::par;
use crate::inference::quant::quant_row_bytes;
use crate::kernel_ffi;
use crate::mm::eviction::{self, PoolType};
use crate::mm::model_mem::{self, paged, AllocError, BlockPin, ModelHandle, BLOCK_SIZE};
use crate::slm::access_trace;
use crate::slm::gguf::GgmlType;
use crate::slm::registry::{self, LoadedSlm, SLM_MAX_SLOTS};
use crate::try_vec;

extern "C" {
    /// `kernel/src/slm_pager_sd.c`: read `len` bytes at `offset` of the file
    /// mapped for registry slot `slot`. 0 on success. Sleeps.
    fn slm_pager_sd_read(slot: u32, offset: u64, dst: *mut u8, len: u32) -> i32;
}

/// Bytes per SD read: a kill of the prompt is noticed between two.
const SD_PIECE: usize = 256 * 1024;

/// How long `repair` waits for the workers of a killed prompt.
const DEAD_OP_WAIT_MS: u32 = 2000;

/// Eviction priority of the blocks: every model the same, the middle of 0-7.
const PRIORITY: u8 = 4;

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

static ACTIVE: AtomicBool = AtomicBool::new(false);
static FROM_SD: AtomicBool = AtomicBool::new(false);
/// A forward pass was killed, and what it left has not been cleaned up.
static NEEDS_REPAIR: AtomicBool = AtomicBool::new(false);

/// Where a file block is. `serial` names the fill (`paged`).
#[derive(Clone, Copy, Default)]
struct Entry {
    handle: Option<ModelHandle>,
    serial: u64,
}

struct Model {
    /// The registry's load number of the model this is about; 0 for none.
    seq: u64,
    blocks: Vec<Entry>,
    /// Blocks that were compared with the RAM copy.
    verified: Vec<bool>,
}

struct State {
    models: [Model; SLM_MAX_SLOTS],
    /// Slot and block of the last access.
    last: Option<(usize, usize)>,
    next_serial: u64,
    verify_all: bool,
    /// The load number each slot's SD mapping was made for.
    sd_seq: [u64; SLM_MAX_SLOTS],
    /// Pool sizes in MB to go back to.
    home_mb: (usize, usize),
    /// For reads across a block border. Static, not on the task's stack: CPU
    /// workers read it.
    bounce: Vec<u8>,
}

static mut STATE: State = State {
    models: [const { Model { seq: 0, blocks: Vec::new(), verified: Vec::new() } }; SLM_MAX_SLOTS],
    last: None,
    next_serial: 1,
    verify_all: false,
    sd_seq: [0; SLM_MAX_SLOTS],
    home_mb: (0, 0),
    bounce: Vec::new(),
};

/// # Safety
/// The caller holds the registry lock and has no other reference from here.
unsafe fn state() -> &'static mut State {
    // SAFETY: the caller's contract.
    unsafe { &mut *core::ptr::addr_of_mut!(STATE) }
}

/// Bytes of a file block: a pool block, except in host tests, whose models
/// are smaller than one.
#[cfg(not(test))]
fn block_bytes() -> usize {
    BLOCK_SIZE
}
#[cfg(test)]
fn block_bytes() -> usize {
    tests::BLOCK.load(Ordering::Relaxed)
}

// ---------------------------------------------------------------------------
// Counters
// ---------------------------------------------------------------------------

static HITS: AtomicU64 = AtomicU64::new(0);
static FAULTS: AtomicU64 = AtomicU64::new(0);
static EVICTIONS: AtomicU64 = AtomicU64::new(0);
static FILL_BYTES: AtomicU64 = AtomicU64::new(0);
static FILL_NS: AtomicU64 = AtomicU64::new(0);
static DECIDE_NS: AtomicU64 = AtomicU64::new(0);
static STRADDLE_ROWS: AtomicU64 = AtomicU64::new(0);
static VERIFIED: AtomicU64 = AtomicU64::new(0);
static VERIFY_FAIL: AtomicU64 = AtomicU64::new(0);
static ERRORS: AtomicU64 = AtomicU64::new(0);

/// Fill times: 16 buckets for each power of two, so a percentile is within
/// 1/32 of the true value.
const HIST: usize = 61 * 16;
static FILL_HIST: [AtomicU32; HIST] = [const { AtomicU32::new(0) }; HIST];

fn add(c: &AtomicU64, n: u64) {
    c.fetch_add(n, Ordering::Relaxed);
}

fn bucket(ns: u64) -> usize {
    if ns < 16 {
        return ns as usize;
    }
    let shift = 59 - ns.leading_zeros() as usize; // the top five bits stay
    (shift + 1) * 16 + ((ns >> shift) as usize & 15)
}

/// The middle of bucket `i`.
fn bucket_ns(i: usize) -> u64 {
    if i < 16 {
        return i as u64;
    }
    let shift = i / 16 - 1;
    ((16 + (i % 16) as u64) << shift) + ((1u64 << shift) >> 1)
}

fn percentile(p: u64) -> u64 {
    let count = |c: &AtomicU32| u64::from(c.load(Ordering::Relaxed));
    let total: u64 = FILL_HIST.iter().map(count).sum();
    let rank = (total * p).div_ceil(100).max(1);
    let mut seen = 0;
    for (i, c) in FILL_HIST.iter().enumerate() {
        seen += count(c);
        if seen >= rank {
            return bucket_ns(i);
        }
    }
    0
}

/// `RustSlmPagerStats` in `kernel/include/slm_ffi.h`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct PagerStats {
    pub on: u32,
    pub from_sd: u32,
    pub pool_blocks: u64,
    pub resident: u64,
    pub accesses: u64,
    pub hits: u64,
    pub faults: u64,
    pub evictions: u64,
    pub fill_bytes: u64,
    pub fill_ns: u64,
    pub fill_p50_ns: u64,
    pub fill_p99_ns: u64,
    pub decide_ns: u64,
    pub straddle_rows: u64,
    pub verified: u64,
    pub verify_fail: u64,
    pub errors: u64,
}

const _: () = assert!(core::mem::size_of::<PagerStats>() == 128);

/// The counters since the last `on` or `reset`. Waits for no forward pass.
pub fn stats() -> PagerStats {
    let get = |c: &AtomicU64| c.load(Ordering::Relaxed);
    let pool = model_mem::weight_pool_stats();
    let on = active();
    let (hits, faults) = (get(&HITS), get(&FAULTS));
    PagerStats {
        on: u32::from(on),
        from_sd: u32::from(FROM_SD.load(Ordering::Relaxed)),
        pool_blocks: pool.total_blocks as u64,
        resident: if on { (pool.total_blocks - pool.free_blocks) as u64 } else { 0 },
        accesses: hits + faults,
        hits,
        faults,
        evictions: get(&EVICTIONS),
        fill_bytes: get(&FILL_BYTES),
        fill_ns: get(&FILL_NS),
        fill_p50_ns: percentile(50),
        fill_p99_ns: percentile(99),
        decide_ns: get(&DECIDE_NS),
        straddle_rows: get(&STRADDLE_ROWS),
        verified: get(&VERIFIED),
        verify_fail: get(&VERIFY_FAIL),
        errors: get(&ERRORS),
    }
}

// ---------------------------------------------------------------------------
// On, off, reset
// ---------------------------------------------------------------------------

/// Whether forward passes page their weights.
pub fn active() -> bool {
    ACTIVE.load(Ordering::Acquire)
}

/// No prompt runs, and no session has a GPU program: that one reads the
/// model's own pages, so its accesses would be missing from the counts.
fn check_sessions() -> Result<(), &'static str> {
    use crate::slm::session::{snapshot, ForwardPath, SLM_MAX_SESSIONS};
    for s in (0..SLM_MAX_SESSIONS).filter_map(snapshot) {
        if s.busy {
            return Err("a prompt is running");
        }
        if s.path == ForwardPath::Program {
            return Err("a session runs on the GPU; close it first");
        }
    }
    if (0..SLM_MAX_SLOTS).any(registry::gpu_pinned) {
        return Err("a GPU program still maps a model");
    }
    Ok(())
}

/// Start paging every loaded model through a weight pool of `weight_mb`, with
/// nothing resident and the counters at 0. `sd`: fill from the SD card, by the
/// mappings `slm_pager_sd.c` made for the models with these load numbers.
pub fn on(weight_mb: usize, sd: Option<[u64; SLM_MAX_SLOTS]>, verify_all: bool) -> Result<(), &'static str> {
    if active() {
        return Err("already on");
    }
    // Two blocks: one that is read, one to evict.
    if weight_mb < 4 || weight_mb % 2 != 0 {
        return Err("the pool size must be an even number of MB, 4 or more");
    }
    if crate::loader::registry::count() != 0 {
        return Err("an ONNX model is loaded; its weights are in the pool");
    }
    check_sessions()?;
    registry::with_slots(|slots, seqs| {
        // SAFETY: with_slots holds the registry lock.
        let st = unsafe { state() };
        if !repair(st) {
            return Err(WORKER_LEFT);
        }
        if let Some(sd) = sd {
            for (i, _) in slots.iter().enumerate().filter(|(_, s)| s.is_some()) {
                if sd[i] != seqs[i] {
                    return Err("a model changed while its SD file was looked up");
                }
            }
        }
        let mb = |blocks: usize| blocks * (BLOCK_SIZE >> 20);
        let home = (
            mb(model_mem::weight_pool_stats().total_blocks),
            mb(model_mem::workspace_pool_stats().total_blocks),
        );
        if home.0 == 0 {
            return Err("the model memory pools are not set up");
        }
        match model_mem::model_mem_reinit(weight_mb, home.1) {
            Ok(()) => {}
            Err(AllocError::InUse) => return Err(POOLS_IN_USE),
            // Found before the old pools were taken down.
            Err(AllocError::Oversized) => return Err("no pool can be that large"),
            Err(_) => {
                return Err(match model_mem::model_mem_reinit(home.0, home.1) {
                    Ok(()) => "no memory for a pool of that size; the old one is back",
                    Err(_) => "no memory for the pool, nor for the old one; reboot",
                });
            }
        }
        st.home_mb = home;
        st.verify_all = verify_all;
        st.sd_seq = sd.unwrap_or_default();
        FROM_SD.store(sd.is_some(), Ordering::Relaxed);
        start_cold(st);
        ACTIVE.store(true, Ordering::Release);
        Ok(())
    })
}

/// Stop paging and give the pools their old size. The counters stay.
pub fn off() -> Result<(), &'static str> {
    if !active() {
        return Err("not on");
    }
    check_sessions()?;
    registry::with_slots(|_, _| {
        // SAFETY: with_slots holds the registry lock.
        let st = unsafe { state() };
        if !repair(st) {
            return Err(WORKER_LEFT);
        }
        // The resize is refused while a block is allocated (#1868). If one is
        // not the pager's, the pager stays on, with nothing resident.
        paged::free_all();
        forget_all(st);
        let resized = model_mem::model_mem_reinit(st.home_mb.0, st.home_mb.1);
        if resized == Err(AllocError::InUse) {
            return Err(POOLS_IN_USE);
        }
        ACTIVE.store(false, Ordering::Release);
        st.bounce = Vec::new();
        resized.map_err(|_| "off, but there is no memory for the old pool; reboot")
    })
}

/// Empty the pool and zero the counters, as `on` does.
pub fn reset() -> Result<(), &'static str> {
    if !active() {
        return Err("not on");
    }
    check_sessions()?;
    registry::with_slots(|_, _| {
        // SAFETY: with_slots holds the registry lock.
        let st = unsafe { state() };
        if !repair(st) {
            return Err(WORKER_LEFT);
        }
        paged::free_all();
        start_cold(st);
        Ok(())
    })
}

/// Nothing resident (the caller emptied the pool), nothing counted, and a
/// policy without memories.
fn start_cold(st: &mut State) {
    forget_all(st);
    eviction::with_active_policy_for_pool(PoolType::Weight, |p| p.reset());
    for c in [
        &HITS, &FAULTS, &EVICTIONS, &FILL_BYTES, &FILL_NS, &DECIDE_NS, &STRADDLE_ROWS, &VERIFIED,
        &VERIFY_FAIL, &ERRORS,
    ] {
        c.store(0, Ordering::Relaxed);
    }
    for c in &FILL_HIST {
        c.store(0, Ordering::Relaxed);
    }
}

fn forget_all(st: &mut State) {
    for m in &mut st.models {
        *m = Model { seq: 0, blocks: Vec::new(), verified: Vec::new() };
    }
    st.last = None;
}

const POOLS_IN_USE: &str = "something else holds a block of the model memory; try again";
const WORKER_LEFT: &str = "a CPU worker of a killed prompt still reads the pool; try again";

/// Clean up after a killed forward pass. False if one of its workers still
/// runs; the pool must then stay as it is.
fn repair(st: &mut State) -> bool {
    if !NEEDS_REPAIR.load(Ordering::Acquire) {
        return true;
    }
    if !par::stop_dead_op(DEAD_OP_WAIT_MS) {
        return false;
    }
    paged::free_all();
    forget_all(st);
    NEEDS_REPAIR.store(false, Ordering::Release);
    true
}

/// The registry lock was taken back from a killed task. Never waits.
pub fn holder_was_killed() {
    if active() {
        NEEDS_REPAIR.store(true, Ordering::Release);
        eviction::registry::recover_killed_pager();
    }
}

/// Free the blocks of the model in `slot`, which is being unloaded. The caller
/// holds the registry lock.
pub fn forget_model(slot: usize) {
    if !active() {
        return;
    }
    // SAFETY: the caller holds the registry lock.
    let st = unsafe { state() };
    let m = core::mem::replace(
        &mut st.models[slot],
        Model { seq: 0, blocks: Vec::new(), verified: Vec::new() },
    );
    for e in &m.blocks {
        if let Some(h) = e.handle {
            // An error means it was evicted, or a killed prompt pinned it and
            // `repair` will free it.
            let _ = paged::free(h, e.serial);
        }
    }
    if st.last.is_some_and(|(s, _)| s == slot) {
        st.last = None;
    }
}

// ---------------------------------------------------------------------------
// One forward pass
// ---------------------------------------------------------------------------

/// The paged weights of one model during one forward pass.
pub struct Step<'a> {
    slm: &'a LoadedSlm,
    slot: usize,
    /// The block being read: its number, its pin and its address.
    held: Option<(usize, BlockPin, *const u8)>,
}

/// Where a tensor is in the file.
#[derive(Clone, Copy)]
pub struct Weight {
    start: usize,
    len: usize,
    quant: GgmlType,
}

impl<'a> Step<'a> {
    /// `Ok(None)` when the pager is off. An error, printed here, must end the
    /// forward pass. Call it inside `with_loaded_slm`, before `par::Scope`.
    pub fn begin(slm: &'a LoadedSlm) -> Result<Option<Self>, ()> {
        if !active() {
            return Ok(None);
        }
        Self::attach(slm).map(Some).map_err(|why| {
            add(&ERRORS, 1);
            let mut m = alloc::format!("[slm] pager: {why}\n");
            m.push('\0');
            kernel_ffi::print(m.as_bytes());
        })
    }

    fn attach(slm: &'a LoadedSlm) -> Result<Self, &'static str> {
        let (slot, seq) = registry::slot_of(slm).ok_or("the model is not in the registry")?;
        // SAFETY: slot_of's caller is inside with_loaded_slm: lock held.
        let st = unsafe { state() };
        if !repair(st) {
            return Err(WORKER_LEFT);
        }
        if FROM_SD.load(Ordering::Relaxed) && st.sd_seq[slot] != seq {
            return Err("the model was loaded after `slm pager on`, so its SD file is not known");
        }
        if st.models[slot].seq != seq {
            forget_model(slot);
            const NO_MEMORY: &str = "out of memory for the block table";
            let n = slm.weight_bytes().ok_or("the model has no weights")?.len().div_ceil(block_bytes());
            let blocks = try_vec::zeroed(n).ok_or(NO_MEMORY)?;
            let verified = try_vec::zeroed(n).ok_or(NO_MEMORY)?;
            // SAFETY: as above; `st` is not used after forget_model.
            unsafe { state() }.models[slot] = Model { seq, blocks, verified };
        }
        Ok(Self { slm, slot, held: None })
    }

    /// Find a tensor, and record that it is read.
    pub fn weight(&self, name: &str) -> Option<Weight> {
        let (start, len, quant) = self.slm.tensor_range(name)?;
        access_trace::record_weight(name, start, len);
        Some(Weight { start, len, quant })
    }

    /// All bytes of a small tensor.
    pub fn tensor(&mut self, name: &str) -> Option<&[u8]> {
        let w = self.weight(name)?;
        self.bytes(w.start, w.len)
    }

    /// `out` = `x` times the matrix `name`, as `matmul_quant_rows` on the whole
    /// tensor computes it: rows don't depend on each other. Runs of whole rows
    /// are computed in their block; a row across a border from a copy.
    #[allow(clippy::too_many_arguments)]
    pub fn matmul(
        &mut self,
        name: &str,
        rows: usize,
        cols: usize,
        x: &[u16],
        q8k: &mut [u8],
        dequant: &mut [f32],
        acts_f32: &mut [f32],
        out: &mut [f32],
    ) -> Option<()> {
        let w = self.weight(name)?;
        let row = quant_row_bytes(w.quant, cols)?;
        if row == 0 || rows.checked_mul(row)? != w.len || out.len() != rows {
            return None;
        }
        let mut r = 0;
        while r < rows {
            let at = w.start + r * row;
            let whole = (block_bytes() - at % block_bytes()) / row;
            let n = whole.clamp(1, rows - r);
            if whole == 0 {
                add(&STRADDLE_ROWS, 1);
            }
            let weights = self.bytes(at, n * row)?;
            matmul_quant_rows(w.quant, weights, n, cols, x, q8k, dequant, acts_f32, &mut out[r..r + n])?;
            r += n;
        }
        Some(())
    }

    /// The embedding of `token_id`. Reads, and records, only its row.
    pub fn embedding(&mut self, token_id: u32, out: &mut [u16], scratch: &mut Vec<f32>) -> Option<()> {
        const NAME: &str = "token_embd.weight";
        let (start, len, quant) = self.slm.tensor_range(NAME)?;
        let row = quant_row_bytes(quant, out.len())?;
        let first = usize::try_from(token_id).ok()?.checked_mul(row)?;
        if first.checked_add(row)? > len {
            return None;
        }
        access_trace::record_weight(NAME, start + first, row);
        let bytes = self.bytes(start + first, row)?;
        crate::slm::forward::embedding_lookup_any(quant, bytes, out.len(), 0, out, scratch)
    }

    /// `len` bytes at `start` of the file: in place if they are in one block,
    /// else copied together, block by block.
    fn bytes(&mut self, start: usize, len: usize) -> Option<&[u8]> {
        let size = block_bytes();
        let (first, off) = (start / size, start % size);
        if off + len <= size {
            let p = self.block(first)?;
            // SAFETY: the pinned block holds `size` bytes (the last of a file
            // fewer, but tensor_range checked that the tensor is inside).
            return Some(unsafe { core::slice::from_raw_parts(p.add(off), len) });
        }
        // SAFETY: a Step exists only inside with_loaded_slm: lock held.
        let grown = try_vec::grow(unsafe { &mut state().bounce }, len);
        if grown.is_none() {
            return self.fail(first, "out of memory for a read across blocks");
        }
        let mut done = 0;
        while done < len {
            let at = start + done;
            let n = (size - at % size).min(len - done);
            let p = self.block(at / size)?;
            // SAFETY: lock held; `done + n <= len <= bounce.len()`, and the
            // pinned block has `n` bytes at that offset, as above.
            unsafe {
                let to = state().bounce.as_mut_ptr().add(done);
                core::ptr::copy_nonoverlapping(p.add(at % size), to, n);
            }
            done += n;
        }
        // SAFETY: lock held; nothing writes `bounce` until the next call,
        // which needs `self` again.
        Some(unsafe { core::slice::from_raw_parts(state().bounce.as_ptr(), len) })
    }

    /// Pin `block`, which replaces the one held before, and return its address.
    fn block(&mut self, block: usize) -> Option<*const u8> {
        if let Some((held, _, p)) = &self.held {
            if *held == block {
                return Some(*p);
            }
        }
        self.held = None; // unpinned before the policy looks for a victim
        match self.acquire(block) {
            Ok((pin, p)) => {
                self.held = Some((block, pin, p));
                Some(p)
            }
            Err(why) => self.fail(block, why),
        }
    }

    fn fail<T>(&self, block: usize, why: &str) -> Option<T> {
        add(&ERRORS, 1);
        let mut m = alloc::format!("[slm] pager: model {} block {block}: {why}\n", self.slot);
        m.push('\0');
        kernel_ffi::print(m.as_bytes());
        None
    }

    fn acquire(&self, block: usize) -> Result<(BlockPin, *const u8), &'static str> {
        // SAFETY: a Step exists only inside with_loaded_slm: lock held.
        let st = unsafe { state() };
        let here = Some((self.slot, block));
        let again = st.last == here;
        let e = *st.models[self.slot].blocks.get(block).ok_or("outside the file")?;
        if let Some(h) = e.handle {
            if let Ok((pin, p)) = paged::pin(h, e.serial, !again) {
                if !again {
                    add(&HITS, 1);
                    st.last = here;
                }
                return Ok((pin, p));
            }
        }
        add(&FAULTS, 1);
        if kernel_ffi::kill_requested() {
            return Err("the prompt was killed");
        }
        let (evictions, decide_ns) = (paged::evictions(), eviction::registry::latency_total_ns());
        let handle = model_mem::alloc_weights(BLOCK_SIZE);
        add(&EVICTIONS, paged::evictions().saturating_sub(evictions));
        add(&DECIDE_NS, eviction::registry::latency_total_ns().saturating_sub(decide_ns));
        let handle = handle.map_err(|_| "no block can be evicted")?;

        let serial = st.next_serial;
        st.next_serial += 1;
        let Ok((pin, p)) = paged::adopt(handle, serial) else {
            return Err("the new block is gone");
        };
        let _ = model_mem::set_metadata(handle, self.slot as u8, i16::try_from(block).unwrap_or(i16::MAX), PRIORITY);
        // Only a block with the right bytes gets into the table.
        if let Err(why) = self.fill(st, block, p) {
            drop(pin);
            let _ = paged::free(handle, serial);
            return Err(why);
        }
        st.models[self.slot].blocks[block] = Entry { handle: Some(handle), serial };
        st.last = here;
        Ok((pin, p))
    }

    fn fill(&self, st: &mut State, block: usize, dst: *mut u8) -> Result<(), &'static str> {
        let file = self.slm.weight_bytes().ok_or("the model has no weights")?;
        let start = block * block_bytes();
        let ram = &file[start..file.len().min(start + block_bytes())];
        let t0 = kernel_ffi::get_time_ns();
        if FROM_SD.load(Ordering::Relaxed) {
            for at in (0..ram.len()).step_by(SD_PIECE) {
                if kernel_ffi::kill_requested() {
                    return Err("the prompt was killed");
                }
                let n = SD_PIECE.min(ram.len() - at);
                // SAFETY: `dst` is a pinned pool block of BLOCK_SIZE bytes
                // that nothing reads yet, and `at + n <= ram.len()` is in it.
                if unsafe { slm_pager_sd_read(self.slot as u32, (start + at) as u64, dst.add(at), n as u32) } != 0 {
                    return Err("SD read failed");
                }
            }
        } else {
            // SAFETY: as above; the pool and the model's pages don't overlap.
            unsafe { core::ptr::copy_nonoverlapping(ram.as_ptr(), dst, ram.len()) };
        }
        let ns = kernel_ffi::get_time_ns().saturating_sub(t0);
        add(&FILL_NS, ns);
        add(&FILL_BYTES, ram.len() as u64);
        FILL_HIST[bucket(ns)].fetch_add(1, Ordering::Relaxed);

        let verified = &mut st.models[self.slot].verified[block];
        if st.verify_all || !*verified {
            // SAFETY: the bytes were written above.
            if unsafe { core::slice::from_raw_parts(dst, ram.len()) } != ram {
                add(&VERIFY_FAIL, 1);
                return Err("the filled block differs from the loaded model");
            }
            *verified = true;
            add(&VERIFIED, 1);
        }
        Ok(())
    }
}

#[cfg(test)]
#[path = "pager_tests.rs"]
mod tests;
