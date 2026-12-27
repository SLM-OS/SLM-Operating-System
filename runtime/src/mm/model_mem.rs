//! Model memory allocator for AI inference.
//!
//! Provides specialized allocation for:
//! - Weight pool: Read-only model parameters
//! - Workspace pool: Per-inference scratch space
//!
//! All allocations are 2MB aligned for ARM L2 block efficiency.

use core::ptr::addr_of_mut;
use core::sync::atomic::{AtomicU8, Ordering};
use crate::sync::RtLock;
use crate::kernel_ffi;

// =============================================================================
// Constants
// =============================================================================

/// Block size: 2MB (ARM L2 block size for huge page efficiency)
pub const BLOCK_SIZE: usize = 2 * 1024 * 1024;

/// Maximum blocks per pool (16-bit index in handle).
///
/// At `BLOCK_SIZE = 2 MB` this is also the per-pool size cap in MB.
/// `model_mem_init(weight_mb, workspace_mb)` returns
/// `AllocError::Oversized` when either request exceeds
/// `MAX_BLOCKS_PER_POOL × BLOCK_SIZE`, so a future bump of the
/// C-side `MODEL_MEM_WEIGHT_MB` past 1024 fails loudly until this
/// constant is bumped in lockstep (see the `_Static_assert` block in
/// `kernel/include/config.h`).
///
/// Sized for Jetson's `MODEL_MEM_WEIGHT_MB = 1024` so the requested
/// 1 GB is fully addressable; smaller platforms (Pi 5 512, QEMU 256)
/// fit comfortably below the cap. Each `BlockSlot` is ~48 B, so the
/// BSS footprint is `2 pools × 512 slots × 48 B ≈ 48 KB`.
const MAX_BLOCKS_PER_POOL: usize = 512;

/// Pool identifiers
const POOL_WEIGHT: u8 = 0;
const POOL_WORKSPACE: u8 = 1;

// =============================================================================
// Error Types
// =============================================================================

/// Allocation error type.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AllocError {
    /// Pool exhausted, no free blocks available.
    OutOfMemory,
    /// Handle doesn't correspond to allocated block.
    InvalidHandle,
    /// Generation mismatch - block was freed and reallocated.
    StaleHandle,
    /// Internal alignment error.
    AlignmentError,
    /// model_mem_init() not called.
    NotInitialized,
    /// Allocation failed in underlying PMM.
    PmmFailed,
    /// Requested pool size exceeds the static `MAX_BLOCKS_PER_POOL`
    /// cap. Surfaced from `model_mem_init` so a caller asking for
    /// (e.g.) 2 GB never quietly gets 1 GB. Bumping the C-side
    /// `MODEL_MEM_WEIGHT_MB` past `MAX_BLOCKS_PER_POOL × BLOCK_SIZE`
    /// requires bumping `MAX_BLOCKS_PER_POOL` in lockstep.
    Oversized,
    /// `model_mem_reinit` found an allocated block, or `model_mem_init` found
    /// pools already there. Those pools are as they were (#1868).
    InUse,
}

// =============================================================================
// Handle Type
// =============================================================================

/// Opaque handle to allocated model memory.
///
/// Contains block index, pool ID, and generation for validation.
///
/// Passed by value over the C ABI. The C copies of this struct
/// (`kernel/src/syscall.c`, `kernel/src/shell_sys.c`, `kernel/tests/`) must
/// have the same layout.
#[repr(C)]
#[derive(Clone, Copy, PartialEq, Eq)]
pub struct ModelHandle {
    block_index: u16,
    pool_id: u8,
    _reserved: u8,
    generation: u32,
}

const _: () = assert!(
    core::mem::size_of::<ModelHandle>() == 8
        && core::mem::align_of::<ModelHandle>() == 4
        && core::mem::offset_of!(ModelHandle, generation) == 4
);

impl ModelHandle {
    /// Create a null/invalid handle.
    pub const fn null() -> Self {
        Self {
            block_index: 0xFFFF,
            pool_id: 0xFF,
            _reserved: 0,
            generation: 0,
        }
    }

    /// `(pool_id, block_index)`: the slot this handle names, whatever
    /// its generation. The e2e replay (`mm::weight_cache`) uses it to
    /// drop the previous owner of a slot from its residency map.
    #[cfg(feature = "ai_eviction")]
    pub(crate) fn slot(&self) -> (u8, u16) {
        (self.pool_id, self.block_index)
    }

    /// Check if handle is null/invalid.
    ///
    /// The "null" sentinel requires BOTH fields to match (block_index ==
    /// 0xFFFF AND pool_id == 0xFF). A handle with one but not both is
    /// treated as live by this check — that is intentional, because
    /// `null()` is the only constructor that produces both sentinels
    /// together, so a single-sentinel handle would itself be an
    /// internal corruption (e.g. stale partial write from a torn
    /// memcpy on the FFI boundary). Such a handle would still fail
    /// validation in the allocator's bounds + generation checks
    /// downstream — keep the strict AND so callers can distinguish
    /// "constructor-produced null" from "garbage".
    pub fn is_null(&self) -> bool {
        self.block_index == 0xFFFF && self.pool_id == 0xFF
    }
}

impl core::fmt::Debug for ModelHandle {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        if self.is_null() {
            write!(f, "ModelHandle(null)")
        } else {
            write!(f, "ModelHandle(pool={}, block={}, gen={})",
                   self.pool_id, self.block_index, self.generation)
        }
    }
}

// =============================================================================
// Block Metadata
// =============================================================================

/// Block state.
#[derive(Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
enum BlockState {
    Free = 0,
    Allocated = 1,
    Shared = 2,
}

/// Per-slot pool metadata.
///
/// Represents one 2 MB slot in a `MemoryPool`. The first group of
/// fields is the allocator's own bookkeeping; the second group is
/// eviction-policy tracking (populated on alloc and bumped by
/// `touch()`) that M6 will feed into `ACTIVE_POLICY.select_victim`.
struct BlockSlot {
    // Allocator bookkeeping.
    state: BlockState,
    refcount: u16,
    /// How many of the references are pins (`BlockPin`): in use right now.
    pins: u16,
    /// Goes up each time the slot is freed or its pool is set up again, and
    /// never back: a handle is good only while its slot has the generation it
    /// was made with. It would take 2^32 reuses of one slot to repeat a value
    /// (it was 8 bits, 256 reuses, until #1524).
    generation: u32,
    size_blocks: u8,    // Contiguous blocks (for future multi-block alloc)
    owner_task: u32,

    // Eviction-policy tracking (always on; ~24 B / slot).
    //
    // Units match the sibling `slm-os-page-sim` simulator: timestamps
    // are a monotonic tick counter in whatever resolution the kernel
    // feeds in (initially `kernel_ffi::tick_ns` — callers pick). Set
    // to 0 when the slot is free.
    load_time: u64,
    last_access_time: u64,
    access_count: u32,
    model_id: u8,
    layer_idx: i16,
    gpu_mapped: bool,
    is_dirty: bool,
    model_priority: u8,
    /// Observed access pattern (sibling `AccessPattern`: 0=SEQUENTIAL,
    /// 1=RANDOM, 2=STRIDED, 3=BURST). Default 0. Set via
    /// `set_access_pattern`; feeds the `predicted_reuse_dist` feature.
    access_pattern: u8,
    /// Which fill of the SLM weight pager (`slm::pager`) the slot holds; 0
    /// for none, so it also tells the pager's blocks from others. Never
    /// reused.
    #[cfg(feature = "weight_pager")]
    serial: u64,
}

impl BlockSlot {
    const fn new() -> Self {
        Self {
            state: BlockState::Free,
            refcount: 0,
            pins: 0,
            generation: 0,
            size_blocks: 0,
            owner_task: 0,

            load_time: 0,
            last_access_time: 0,
            access_count: 0,
            model_id: 0,
            layer_idx: 0,
            gpu_mapped: false,
            is_dirty: false,
            model_priority: 0,
            access_pattern: 0,
            #[cfg(feature = "weight_pager")]
            serial: 0,
        }
    }

    /// True when the eviction path may reclaim this slot: allocated
    /// without extra references (`refcount <= 1`, the M6 policy filter)
    /// and not pinned. The pin counts on its own: after a swap or an
    /// unload it is the only reference left (#1694). `gpu_mapped` is
    /// deliberately NOT a filter: it is a soft cost feature the policies
    /// weigh (features.rs), and the real GPU weight path pins through a
    /// `WeightLease` rather than the flag (#1066).
    #[cfg(feature = "ai_eviction")]
    fn is_evictable(&self) -> bool {
        self.state != BlockState::Free && self.refcount <= 1 && self.pins == 0
    }

    /// Clear eviction-tracking fields when the slot goes back to the free list.
    fn clear_tracking(&mut self) {
        self.load_time = 0;
        self.last_access_time = 0;
        self.access_count = 0;
        self.model_id = 0;
        self.layer_idx = 0;
        self.gpu_mapped = false;
        self.is_dirty = false;
        self.model_priority = 0;
        self.access_pattern = 0;
        #[cfg(feature = "weight_pager")]
        {
            self.serial = 0;
        }
    }
}

// =============================================================================
// Memory Pool
// =============================================================================

/// A pool of 2MB-aligned memory blocks.
struct MemoryPool {
    base_addr: usize,
    block_count: usize,
    blocks: [BlockSlot; MAX_BLOCKS_PER_POOL],
    free_count: usize,
    peak_usage: usize,
    read_only: bool,
    /// Count of evictions performed on this pool — surfaced through
    /// `PoolStats.evictions_total` for the `eviction` shell command.
    evictions_total: u64,
}

impl MemoryPool {
    const fn new() -> Self {
        Self {
            base_addr: 0,
            block_count: 0,
            blocks: [const { BlockSlot::new() }; MAX_BLOCKS_PER_POOL],
            free_count: 0,
            peak_usage: 0,
            read_only: false,
            evictions_total: 0,
        }
    }

    /// Initialize pool with given base address and block count.
    ///
    /// Caller must ensure `count <= MAX_BLOCKS_PER_POOL`;
    /// `model_mem_init` enforces this and returns
    /// `AllocError::Oversized` otherwise. The `min` here is a
    /// belt-and-braces guard for direct callers (currently none in
    /// production); it keeps the array index sound but masks bugs,
    /// so prefer the upstream check.
    fn init(&mut self, base: usize, count: usize, read_only: bool) {
        self.base_addr = base;
        self.block_count = count.min(MAX_BLOCKS_PER_POOL);
        self.free_count = self.block_count;
        self.peak_usage = 0;
        self.read_only = read_only;

        self.retire_blocks();
    }

    /// Mark every slot as free and give it a new generation, so that no
    /// handle made before this validates again (#1868). All
    /// `MAX_BLOCKS_PER_POOL` slots, not only the first `block_count`: a
    /// smaller pool can be followed by a larger one.
    fn retire_blocks(&mut self) {
        for slot in self.blocks.iter_mut() {
            let generation = slot.generation.wrapping_add(1);
            *slot = BlockSlot::new();
            slot.generation = generation;
        }
    }

    /// The pool has no memory any more: no slots, and no handle validates.
    /// The caller has freed the backing pages.
    fn clear(&mut self) {
        self.base_addr = 0;
        self.block_count = 0;
        self.free_count = 0;
        self.peak_usage = 0;
        self.read_only = false;
        self.evictions_total = 0;
        self.retire_blocks();
    }

    /// Whether any block is allocated, shared or pinned.
    fn in_use(&self) -> bool {
        self.blocks[..self.block_count].iter().any(|b| b.state != BlockState::Free)
    }

    /// Find and allocate a free block.
    fn alloc(&mut self, pool_id: u8) -> Result<ModelHandle, AllocError> {
        if self.free_count == 0 {
            return Err(AllocError::OutOfMemory);
        }

        // Linear scan for free block (simple, works for small pools)
        let now = kernel_ffi::get_time_ns();
        for i in 0..self.block_count {
            if self.blocks[i].state == BlockState::Free {
                self.blocks[i].state = BlockState::Allocated;
                self.blocks[i].refcount = 1;
                self.blocks[i].size_blocks = 1;
                self.blocks[i].owner_task = kernel_ffi::task_current().0;

                // Eviction tracking: mark load time, treat alloc as the
                // first access so LRU never sees an apparent zero.
                self.blocks[i].load_time = now;
                self.blocks[i].last_access_time = now;
                self.blocks[i].access_count = 1;

                self.free_count -= 1;
                let used = self.block_count - self.free_count;
                if used > self.peak_usage {
                    self.peak_usage = used;
                }

                return Ok(ModelHandle {
                    block_index: i as u16,
                    pool_id,
                    _reserved: 0,
                    generation: self.blocks[i].generation,
                });
            }
        }

        Err(AllocError::OutOfMemory)
    }

    /// Free a block by handle.
    fn free(&mut self, handle: ModelHandle) -> Result<(), AllocError> {
        let idx = handle.block_index as usize;
        if idx >= self.block_count {
            return Err(AllocError::InvalidHandle);
        }
        let idx = crate::nospec::index_nospec(idx, self.block_count);

        let block = &mut self.blocks[idx];
        if block.generation != handle.generation {
            return Err(AllocError::StaleHandle);
        }
        if block.state == BlockState::Free {
            return Err(AllocError::InvalidHandle);
        }

        // Decrement refcount
        if block.refcount > 1 {
            block.refcount -= 1;
            if block.refcount == 1 {
                block.state = BlockState::Allocated;
            }
            return Ok(());
        }

        // Actually free the block
        block.state = BlockState::Free;
        block.refcount = 0;
        block.pins = 0;
        block.generation = block.generation.wrapping_add(1);
        block.owner_task = 0;
        block.clear_tracking();
        self.free_count += 1;

        Ok(())
    }

    /// Share a block (increment refcount).
    fn share(&mut self, handle: ModelHandle) -> Result<ModelHandle, AllocError> {
        let idx = handle.block_index as usize;
        if idx >= self.block_count {
            return Err(AllocError::InvalidHandle);
        }
        let idx = crate::nospec::index_nospec(idx, self.block_count);

        let block = &mut self.blocks[idx];
        if block.generation != handle.generation {
            return Err(AllocError::StaleHandle);
        }
        if block.state == BlockState::Free {
            return Err(AllocError::InvalidHandle);
        }

        block.refcount = block.refcount.saturating_add(1);
        block.state = BlockState::Shared;

        // Return new handle (same as input for now)
        Ok(handle)
    }

    /// Add a reference that also keeps the block from being evicted.
    fn pin(&mut self, handle: ModelHandle) -> Result<(), AllocError> {
        self.share(handle)?;
        let slot = self.slot_mut(handle)?;
        slot.pins = slot.pins.saturating_add(1);
        Ok(())
    }

    /// Take back one `pin`. A block that was freed since, or has no pin, is
    /// left alone.
    fn unpin(&mut self, handle: ModelHandle) -> Result<(), AllocError> {
        let slot = self.slot_mut(handle)?;
        slot.pins = slot.pins.checked_sub(1).ok_or(AllocError::InvalidHandle)?;
        self.free(handle)
    }

    /// Get pointer for a block.
    fn get_ptr(&self, handle: ModelHandle) -> Option<*mut u8> {
        let idx = handle.block_index as usize;
        if idx >= self.block_count {
            return None;
        }
        let idx = crate::nospec::index_nospec(idx, self.block_count);

        let block = &self.blocks[idx];
        if block.generation != handle.generation || block.state == BlockState::Free {
            return None;
        }

        Some((self.base_addr + idx * BLOCK_SIZE) as *mut u8)
    }

    /// Get allocation size.
    fn get_size(&self, handle: ModelHandle) -> Option<usize> {
        let idx = handle.block_index as usize;
        if idx >= self.block_count {
            return None;
        }
        let idx = crate::nospec::index_nospec(idx, self.block_count);

        let block = &self.blocks[idx];
        if block.generation != handle.generation || block.state == BlockState::Free {
            return None;
        }

        Some(block.size_blocks as usize * BLOCK_SIZE)
    }

    /// Validate a handle and return a mutable slot reference.
    fn slot_mut(&mut self, handle: ModelHandle) -> Result<&mut BlockSlot, AllocError> {
        let idx = handle.block_index as usize;
        if idx >= self.block_count {
            return Err(AllocError::InvalidHandle);
        }
        let idx = crate::nospec::index_nospec(idx, self.block_count);
        let block = &mut self.blocks[idx];
        if block.state == BlockState::Free {
            return Err(AllocError::InvalidHandle);
        }
        if block.generation != handle.generation {
            return Err(AllocError::StaleHandle);
        }
        Ok(block)
    }

    /// Bump access tracking fields. Called by `touch()`.
    fn touch(&mut self, handle: ModelHandle) -> Result<(), AllocError> {
        let now = kernel_ffi::get_time_ns();
        let slot = self.slot_mut(handle)?;
        slot.last_access_time = now;
        slot.access_count = slot.access_count.saturating_add(1);
        Ok(())
    }

    /// Assign identity metadata (model_id / layer_idx / priority) to a slot.
    fn set_metadata(
        &mut self,
        handle: ModelHandle,
        model_id: u8,
        layer_idx: i16,
        model_priority: u8,
    ) -> Result<(), AllocError> {
        let slot = self.slot_mut(handle)?;
        slot.model_id = model_id;
        slot.layer_idx = layer_idx;
        slot.model_priority = model_priority;
        Ok(())
    }

    /// Mark a slot as currently mapped for GPU DMA.
    fn set_gpu_mapped(&mut self, handle: ModelHandle, mapped: bool) -> Result<(), AllocError> {
        let slot = self.slot_mut(handle)?;
        slot.gpu_mapped = mapped;
        Ok(())
    }

    /// Mark a slot as dirty (written since last flush).
    fn set_dirty(&mut self, handle: ModelHandle, dirty: bool) -> Result<(), AllocError> {
        let slot = self.slot_mut(handle)?;
        slot.is_dirty = dirty;
        Ok(())
    }

    /// Stamp a slot's observed access pattern (0=SEQUENTIAL, 1=RANDOM,
    /// 2=STRIDED, 3=BURST — matches the sibling `AccessPattern`).
    fn set_access_pattern(&mut self, handle: ModelHandle, pattern: u8) -> Result<(), AllocError> {
        let slot = self.slot_mut(handle)?;
        slot.access_pattern = pattern;
        Ok(())
    }

    /// Overwrite a slot's eviction-tracking time fields + access count.
    /// The trace-replay harness (#979) drives these on the simulator's
    /// logical-tick base so the recency/frequency features match the sim.
    fn set_eviction_times(
        &mut self,
        handle: ModelHandle,
        load_time: u64,
        last_access_time: u64,
        access_count: u32,
    ) -> Result<(), AllocError> {
        let slot = self.slot_mut(handle)?;
        slot.load_time = load_time;
        slot.last_access_time = last_access_time;
        slot.access_count = access_count;
        Ok(())
    }

    /// Snapshot a slot into an eviction-policy `BlockMeta`.
    ///
    /// The `block_id` packs `(pool_id, slot_index)` into a u32 so the
    /// policy can later pass it back through `update_feedback` and the
    /// runtime can route the id to the correct pool.
    #[cfg(feature = "ai_eviction")]
    fn snapshot_at(&self, idx: usize, pool_id: u8) -> Option<super::eviction::BlockMeta> {
        use super::eviction::{BlockMeta, PoolType};
        if idx >= self.block_count {
            return None;
        }
        let idx = crate::nospec::index_nospec(idx, self.block_count);
        let slot = &self.blocks[idx];
        if slot.state == BlockState::Free {
            return None;
        }
        let pool_type = match pool_id {
            POOL_WEIGHT => PoolType::Weight,
            POOL_WORKSPACE => PoolType::Workspace,
            _ => return None,
        };
        Some(BlockMeta {
            block_id: ((pool_id as u32) << 24) | (idx as u32 & 0x00FF_FFFF),
            pool_type,
            model_id: slot.model_id,
            layer_idx: slot.layer_idx,
            last_access_time: slot.last_access_time,
            load_time: slot.load_time,
            access_count: slot.access_count,
            ref_count: slot.refcount.min(u8::MAX as u16) as u8,
            gpu_mapped: slot.gpu_mapped,
            is_dirty: slot.is_dirty,
            model_priority: slot.model_priority,
            access_pattern: slot.access_pattern,
        })
    }

    /// Get pool statistics.
    fn stats(&self) -> PoolStats {
        let mut allocated = 0;
        let mut shared = 0;

        for i in 0..self.block_count {
            match self.blocks[i].state {
                BlockState::Free => {}
                BlockState::Allocated => allocated += 1,
                BlockState::Shared => shared += 1,
            }
        }

        PoolStats {
            total_blocks: self.block_count,
            free_blocks: self.free_count,
            allocated_blocks: allocated,
            shared_blocks: shared,
            peak_usage: self.peak_usage,
            evictions_total: self.evictions_total,
        }
    }
}

// =============================================================================
// Pool Statistics
// =============================================================================

/// Pool usage statistics.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct PoolStats {
    pub total_blocks: usize,
    pub free_blocks: usize,
    pub allocated_blocks: usize,
    pub shared_blocks: usize,
    pub peak_usage: usize,
    /// Total number of blocks the allocator evicted to satisfy an
    /// incoming request. Monotonically increasing; reset only on
    /// `model_mem_init`. M6 wires this counter; earlier phases saw 0.
    pub evictions_total: u64,
}

impl PoolStats {
    /// Total memory in bytes.
    pub fn total_bytes(&self) -> usize {
        self.total_blocks * BLOCK_SIZE
    }

    /// Free memory in bytes.
    pub fn free_bytes(&self) -> usize {
        self.free_blocks * BLOCK_SIZE
    }

    /// Allocated memory in bytes.
    pub fn allocated_bytes(&self) -> usize {
        self.allocated_blocks * BLOCK_SIZE
    }
}

// =============================================================================
// Global Allocator State
// =============================================================================

/// Lock for the allocator state, always taken with
/// `RtLock::lock_irqsave` (#1104).
///
/// IRQs stay masked while it is held, like `spin_lock_irqsave` and the
/// msg_router lock (#1093). The pool stats are also read from
/// IRQs-off context: net_pump's 1 Hz telemetry publish runs inside the
/// lwIP core lock. With IRQs left on, a task preempted while holding
/// LOCK on CPU 0 (the telnet shell running `bench eviction-e2e`) could
/// never run again once net_pump, pinned to the same CPU, spun on LOCK
/// with IRQs masked: CPU 0 hung, taking the network and the serial
/// shell with it. Under lockdep a holder of this class with IRQs on
/// prints a `LOCKDEP: rust class=mm::model_mem` line.
///
/// Nothing may allocate, free, or take a `lock_yielding` lock while
/// LOCK is held: the eviction registry lock leaves IRQs on, so the same
/// deadlock would come back through it, and the heap (IRQ-saving since
/// #1435) would lengthen the IRQs-off section. Callers size their Vecs before taking LOCK
/// (snapshot helpers, `drain_expired_into`), build or drop the tracker
/// outside it, and call into the eviction registry after releasing it.
/// The only nested lock is the kernel PMM's (`spin_lock_irqsave`),
/// when a reinit frees the pool backing.
static LOCK: RtLock = RtLock::new("mm::model_mem");

/// Initialization state.
static INITIALIZED: AtomicU8 = AtomicU8::new(0);

/// Global allocator instance.
/// SAFETY: Only accessed while holding LOCK.
static mut WEIGHT_POOL: MemoryPool = MemoryPool::new();
static mut WORKSPACE_POOL: MemoryPool = MemoryPool::new();

// SAFETY: The static-mut pools above are accessed only while holding
// `LOCK` (the RAII guard pattern). MemoryPool itself contains plain
// data (a free-list array of usizes plus block-state metadata) — no
// interior mutability primitive is needed because the lock provides
// exclusive access. Spelling out the impl makes the soundness
// contract visible to callers and to future maintainers.
unsafe impl Sync for MemoryPool {}

/// Recently-evicted content tracker. `None` until `model_mem_init`
/// constructs it; retained for the life of the runtime. Protected by
/// the allocator's `LOCK` so callers holding it can
/// inspect or mutate it freely.
///
/// The tracker lives behind the `ai_eviction` feature gate; in
/// baseline builds the static is still present (as `None`) for
/// allocator simplicity but is never read. LTO drops it.
#[cfg(feature = "ai_eviction")]
static mut EVICTED_CONTENT_TRACKER: Option<super::eviction::EvictedContentTracker> = None;

/// Check if initialized.
fn is_initialized() -> bool {
    INITIALIZED.load(Ordering::Acquire) == 1
}

/// Public view of `is_initialized` for callers that must avoid a
/// double `model_mem_init` (which is refused). The
/// weight-cache harness (#979) uses this to size the pool only when
/// no model has been loaded yet.
pub fn is_pool_initialized() -> bool {
    is_initialized()
}

// =============================================================================
// Public API
// =============================================================================

/// Host tests: initialise the model memory pools exactly once per test
/// process (64 MB weights, 8 MB workspace), however many tests and
/// threads ask. Pools a test has already set up stay as they are.
#[cfg(test)]
pub(crate) fn ensure_pools_for_tests() {
    static ONCE: std::sync::Once = std::sync::Once::new();
    ONCE.call_once(|| {
        let _ = model_mem_init(64, 8);
    });
}

/// Host tests: free every block of both pools, whoever holds it, so that a
/// test that left blocks behind doesn't keep the next one from resizing the
/// pools.
#[cfg(all(test, feature = "ai_eviction"))]
pub(crate) fn free_all_blocks_for_tests() {
    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to the pool statics.
    for pool in unsafe { [&mut *addr_of_mut!(WEIGHT_POOL), &mut *addr_of_mut!(WORKSPACE_POOL)] } {
        pool.retire_blocks();
        pool.free_count = pool.block_count;
    }
}

/// The blocks of a weight and a workspace pool of these sizes, or why such
/// pools can't be. `MemoryPool::init` would silently `count.min(MAX)` and give
/// back a smaller pool than the caller asked for.
fn pool_blocks(weight_mb: usize, workspace_mb: usize) -> Result<(usize, usize), AllocError> {
    if weight_mb == 0 || weight_mb % 2 != 0 || workspace_mb == 0 || workspace_mb % 2 != 0 {
        return Err(AllocError::AlignmentError);
    }
    let blocks = (weight_mb / 2, workspace_mb / 2);
    if blocks.0 > MAX_BLOCKS_PER_POOL || blocks.1 > MAX_BLOCKS_PER_POOL {
        return Err(AllocError::Oversized);
    }
    Ok(blocks)
}

/// Initialize model memory pools.
///
/// Allocates memory from C PMM and sets up weight and workspace pools.
/// Each pool is allocated separately to work efficiently with buddy allocator.
///
/// # Arguments
/// * `weight_mb` - Size of weight pool in megabytes (must be multiple of 2)
/// * `workspace_mb` - Size of workspace pool in megabytes (must be multiple of 2)
///
/// # Errors
/// * `AllocError::AlignmentError` — `weight_mb` or `workspace_mb` is 0 or
///   not a multiple of 2 (the pool block size in MB).
/// * `AllocError::Oversized` — either pool would exceed
///   `MAX_BLOCKS_PER_POOL × BLOCK_SIZE`. Surface a loud error rather
///   than silently truncate; callers must keep the C-side
///   `MODEL_MEM_*_MB` knobs in lockstep with `MAX_BLOCKS_PER_POOL`.
/// * `AllocError::PmmFailed` — underlying PMM allocation failed.
/// * `AllocError::InUse` — the pools exist already, also when another task
///   created them during this call. They are left alone: writing over them
///   would lose their pages and any block in use (#1868).
pub fn model_mem_init(weight_mb: usize, workspace_mb: usize) -> Result<(), AllocError> {
    // Up front, before touching PMM.
    let (weight_blocks, workspace_blocks) = pool_blocks(weight_mb, workspace_mb)?;

    // Allocate weight pool (power-of-2 pages work well with buddy allocator)
    // 256 MB = 65536 pages = order 16, exactly power of 2
    let weight_pages = weight_mb * 256; // MB to pages (4KB each)
    let weight_base_ptr = kernel_ffi::alloc_pages(weight_pages)
        .map_err(|_| AllocError::PmmFailed)?;
    let weight_base = weight_base_ptr.as_ptr() as usize;

    // Allocate workspace pool separately
    // 128 MB = 32768 pages = order 15, exactly power of 2
    let workspace_pages = workspace_mb * 256; // MB to pages (4KB each)
    let workspace_base_ptr = kernel_ffi::alloc_pages(workspace_pages)
        .map_err(|_| {
            // Free weight pool on failure
            unsafe { kernel_ffi::free_pages(weight_base_ptr, weight_pages); }
            AllocError::PmmFailed
        })?;
    let workspace_base = workspace_base_ptr.as_ptr() as usize;

    // Built before taking LOCK, which masks IRQs: the tracker's
    // VecDeque comes from the heap, whose lock does not (#1093).
    #[cfg(feature = "ai_eviction")]
    let tracker = super::eviction::EvictedContentTracker::new();
    #[cfg(feature = "ai_eviction")]
    let mut old_tracker: Option<super::eviction::EvictedContentTracker> = None;
    let exists = {
        let _g = LOCK.lock_irqsave();
        let exists = is_initialized();
        if !exists {
            // SAFETY: LOCK held — exclusive access to the pool statics.
            // `addr_of_mut!` avoids creating a reference to the mutable static.
            unsafe {
                (*addr_of_mut!(WEIGHT_POOL)).init(weight_base, weight_blocks, true);
                (*addr_of_mut!(WORKSPACE_POOL)).init(workspace_base, workspace_blocks, false);

                // Install the eviction-feedback tracker once the heap is up.
                #[cfg(feature = "ai_eviction")]
                {
                    old_tracker = (*addr_of_mut!(EVICTED_CONTENT_TRACKER)).replace(tracker);
                }
            }
            INITIALIZED.store(1, Ordering::Release);
        }
        exists
    };
    if exists {
        // SAFETY: both ranges were allocated above with these page counts,
        // and no pool got them.
        unsafe {
            kernel_ffi::free_pages(weight_base_ptr, weight_pages);
            kernel_ffi::free_pages(workspace_base_ptr, workspace_pages);
        }
        return Err(AllocError::InUse);
    }
    // After LOCK: freeing a previous tracker takes the heap lock, and
    // eviction::init() takes the registry lock (held across policy
    // consults) and boxes the default policies. Idempotent.
    #[cfg(feature = "ai_eviction")]
    {
        drop(old_tracker);
        super::eviction::init();
    }

    Ok(())
}

/// Free the PMM pages backing a pool. Caller MUST hold `LOCK`.
///
/// # Safety
/// `pool` must point at a live `MemoryPool` whose `base_addr` /
/// `block_count` were set by `init` from a `kernel_ffi::alloc_pages`
/// allocation. `model_mem_init` rejects oversized requests before
/// allocating, so `block_count` is never clamped below the allocation
/// — `block_count * (BLOCK_SIZE / 4096)` equals the page count that was
/// allocated.
unsafe fn free_pool_backing(pool: *mut MemoryPool) {
    let base = (*pool).base_addr;
    let blocks = (*pool).block_count;
    if base == 0 || blocks == 0 {
        return;
    }
    let pages = blocks * (BLOCK_SIZE / 4096);
    if let Some(ptr) = core::ptr::NonNull::new(base as *mut u8) {
        kernel_ffi::free_pages(ptr, pages);
    }
}

/// Whether a block of either pool is allocated, shared or pinned: what
/// `model_mem_reinit` refuses for. It may change as soon as this returns.
pub fn pools_in_use() -> bool {
    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to the pool statics.
    unsafe { (*addr_of_mut!(WEIGHT_POOL)).in_use() || (*addr_of_mut!(WORKSPACE_POOL)).in_use() }
}

/// Tear down the current pools and re-create them at new sizes.
///
/// Intended only for diagnostic harnesses (the #979 `bench eviction-e2e`
/// path, the SLM weight pager) that must constrain the pool *after* boot
/// has already sized it.
///
/// Refused with `AllocError::InUse`, and nothing changed, while any block of
/// either pool is allocated (#1868). The backing pages go back to the PMM
/// here, so whoever holds a block (a loaded model, a load that still fills
/// its block, an inference with a `BlockPin`) would lose its memory. The
/// check and the teardown are one step under LOCK. An ONNX model whose
/// blocks were evicted holds none, so callers also refuse while
/// `loader::registry::count()` is not 0. That check is theirs, because the
/// registry's lock must not be taken under theirs.
///
/// Sizes that no pool can have are refused first, with the pools left alone.
/// If the PMM has no memory for a possible size, there are no pools
/// afterwards; a call with a smaller one sets them up again.
///
/// Of two reinits that get their pages at the same time, the first to publish
/// its pools wins, and the other one returns `InUse` (see `model_mem_init`).
/// A reinit that starts after that replaces them as usual, if they are not in
/// use. No claim is held in between, so a task killed there does not block
/// later calls.
///
/// No handle from before the call validates after it: every slot gets a new
/// generation.
///
/// Idempotent w.r.t. an uninitialized pool: if nothing is initialized
/// yet, this is just `model_mem_init`.
pub fn model_mem_reinit(weight_mb: usize, workspace_mb: usize) -> Result<(), AllocError> {
    pool_blocks(weight_mb, workspace_mb)?;
    #[cfg(feature = "ai_eviction")]
    let stale_tracker: Option<super::eviction::EvictedContentTracker>;
    {
        let _g = LOCK.lock_irqsave();
        // SAFETY: LOCK held — exclusive access to the pool
        // statics. We free each pool's backing pages, then reset the
        // pool structs and the eviction tracker so a fresh
        // model_mem_init starts from a clean slate. The tracker is
        // taken out here and dropped after LOCK is released: freeing
        // its VecDeque takes the heap lock (#1093). Pools that were never
        // set up have no blocks and no backing, so all this does nothing
        // to them.
        unsafe {
            if (*addr_of_mut!(WEIGHT_POOL)).in_use() || (*addr_of_mut!(WORKSPACE_POOL)).in_use() {
                return Err(AllocError::InUse);
            }
            free_pool_backing(addr_of_mut!(WEIGHT_POOL));
            free_pool_backing(addr_of_mut!(WORKSPACE_POOL));
            (*addr_of_mut!(WEIGHT_POOL)).clear();
            (*addr_of_mut!(WORKSPACE_POOL)).clear();
            #[cfg(feature = "ai_eviction")]
            {
                stale_tracker = (*addr_of_mut!(EVICTED_CONTENT_TRACKER)).take();
            }
        }
        INITIALIZED.store(0, Ordering::Release);
    }
    #[cfg(feature = "ai_eviction")]
    drop(stale_tracker);
    model_mem_init(weight_mb, workspace_mb)
}

/// Allocate model memory from the weight pool.
///
/// Weight memory is intended for read-only model parameters.
/// Returns a 2MB-aligned block. On pool exhaustion the active
/// eviction policy (gated on `ai_eviction`) selects a victim and the
/// alloc is retried once; if every block is pinned (`refcount > 1`)
/// the call still returns `AllocError::OutOfMemory`.
pub fn alloc_weights(_size: usize) -> Result<ModelHandle, AllocError> {
    alloc_with_eviction(POOL_WEIGHT)
}

/// Allocate model memory from the workspace pool.
///
/// Workspace memory is for per-inference scratch space.
/// Returns a 2MB-aligned block. Eviction semantics as `alloc_weights`.
pub fn alloc_workspace(_size: usize) -> Result<ModelHandle, AllocError> {
    alloc_with_eviction(POOL_WORKSPACE)
}

/// Fast-path allocation with optional eviction retry.
///
/// Takes the pool lock, tries the pool's `alloc`, and on
/// `OutOfMemory` hands the candidate list to the registered eviction
/// policy (when `ai_eviction` is on). The picked victim is freed
/// inside the same lock so no caller observes an empty pool between
/// eviction and retry.
fn alloc_with_eviction(pool_id: u8) -> Result<ModelHandle, AllocError> {
    if !is_initialized() {
        return Err(AllocError::NotInitialized);
    }

    // First attempt — the common case, lock held once.
    let first = {
        let _g = LOCK.lock_irqsave();
        // SAFETY: LOCK held — exclusive access to the pool static.
        unsafe { pool_alloc_raw(pool_id) }
    };
    match first {
        Ok(h) => return Ok(h),
        Err(AllocError::OutOfMemory) => {
            #[cfg(feature = "ai_eviction")]
            {
                return evict_and_retry(pool_id);
            }
            #[cfg(not(feature = "ai_eviction"))]
            {
                return Err(AllocError::OutOfMemory);
            }
        }
        Err(e) => return Err(e),
    }
}

/// Invoke `alloc` on the pool identified by `pool_id`.
/// Caller must hold the allocator LOCK.
///
/// # Safety
/// Callers must hold `LOCK` before invoking.
unsafe fn pool_alloc_raw(pool_id: u8) -> Result<ModelHandle, AllocError> {
    // Enforce the SAFETY contract in debug builds. Cheap and catches
    // a future caller that forgets to take LOCK before
    // invoking pool_alloc_raw — which would otherwise be silent UB.
    debug_assert!(
        LOCK.is_locked(),
        "pool_alloc_raw called without holding LOCK"
    );
    match pool_id {
        POOL_WEIGHT => (*addr_of_mut!(WEIGHT_POOL)).alloc(pool_id),
        POOL_WORKSPACE => (*addr_of_mut!(WORKSPACE_POOL)).alloc(pool_id),
        _ => Err(AllocError::InvalidHandle),
    }
}

/// Re-consults `evict_and_retry` makes after victims that went stale
/// while the pool lock was dropped, before it gives up on evicting and
/// just retries the allocation. Each consult can be a batched GPU
/// dispatch (#1038), so contention must not multiply them unboundedly.
#[cfg(feature = "ai_eviction")]
const MAX_STALE_VICTIMS: usize = 4;

/// Eviction retry path — only compiled when the `ai_eviction`
/// feature is on. Snapshots the requested pool's evictable
/// candidates together with each slot's generation, consults the
/// active policy, frees the victim, and retries the allocation. A
/// victim whose slot changed while the pool lock was dropped (freed,
/// reallocated, or pinned by a `share`) is skipped and the policy is
/// re-consulted over the remaining candidates, at most
/// `MAX_STALE_VICTIMS` times (#1066).
#[cfg(feature = "ai_eviction")]
fn evict_and_retry(pool_id: u8) -> Result<ModelHandle, AllocError> {
    use super::eviction;

    // Flush expired tracker entries up-front. This is a cheap
    // background-cleanup step and produces a stream of
    // `was_fault=false` feedback for the CACHEUS selector. We
    // collect IDs under the allocator lock and drive feedback after
    // releasing it so the registry lock is never nested inside ours.
    let now = kernel_ffi::get_time_ns();
    // Reserved before LOCK (it masks IRQs); the drain never grows it.
    let mut expired_ids: alloc::vec::Vec<u32> =
        alloc::vec::Vec::with_capacity(eviction::EVICTION_TRACKER_CAPACITY);
    {
        let _g = LOCK.lock_irqsave();
        // SAFETY: _g held — exclusive access.
        unsafe {
            if let Some(t) = &mut *addr_of_mut!(EVICTED_CONTENT_TRACKER) {
                t.drain_expired_into(now, &mut expired_ids);
            }
        }
    }
    for id in expired_ids {
        eviction::update_feedback(id, false);
    }

    // Candidate set for this pool. The generation of each slot is
    // captured in the same locked pass as the metadata so the free
    // below can prove the slot is untouched since the snapshot.
    let (mut candidates, mut generations): (
        alloc::vec::Vec<eviction::BlockMeta>,
        alloc::vec::Vec<u32>,
    ) = snapshot_pool_candidates(pool_id).into_iter().unzip();

    let mut stale_victims = 0usize;
    loop {
        if candidates.is_empty() || stale_victims >= MAX_STALE_VICTIMS {
            // Every candidate is pinned or went stale under us, or
            // enough of them did that another consult (each can be a
            // GPU dispatch since #1038) isn't worth it. A stale victim
            // may have been FREED (not reallocated) by another CPU
            // during the consult, so fall through to the retry — it
            // reports the genuine OutOfMemory itself when the pool
            // really is full.
            break;
        }

        // Ask the active policy to pick a victim. The pool lock is
        // NOT held here — the registry lock must never nest inside it.
        let victim_idx = match eviction::select_victim(&candidates) {
            Some(idx) => idx,
            None => return Err(AllocError::OutOfMemory), // no policy installed
        };
        let victim = candidates[victim_idx];

        // Decode block_id → slot. block_id encoding is
        // `(pool_id << 24) | slot_idx`.
        let slot_idx = (victim.block_id & 0x00FF_FFFF) as usize;

        // Content key for the tracker so a subsequent alloc with the
        // same (model_id, layer_idx, pool_type) can credit CACHEUS.
        let content_key = eviction::ContentKey {
            pool_type: victim.pool_type,
            model_id: victim.model_id,
            layer_idx: victim.layer_idx,
        };

        // Perform the free under the pool lock, using the generation
        // captured at SNAPSHOT time. `MemoryPool::free`'s generation
        // check then rejects (`StaleHandle`) a slot that was freed and
        // reallocated while the lock was dropped for the policy call.
        // A pin (`share`) in that window leaves the generation
        // intact, so `is_evictable` is re-checked too —
        // `free` on a re-pinned block would silently steal the
        // sharer's reference. Only a free that actually reclaimed the
        // slot counts as an eviction.
        let freed = {
            let _g = LOCK.lock_irqsave();
            // SAFETY: _g held — exclusive access.
            unsafe {
                let pool_ptr = match pool_id {
                    POOL_WEIGHT => addr_of_mut!(WEIGHT_POOL),
                    POOL_WORKSPACE => addr_of_mut!(WORKSPACE_POOL),
                    _ => return Err(AllocError::InvalidHandle),
                };
                let pool = &mut *pool_ptr;
                if slot_idx >= pool.block_count {
                    return Err(AllocError::InvalidHandle);
                }
                let h = ModelHandle {
                    block_index: slot_idx as u16,
                    pool_id,
                    _reserved: 0,
                    generation: generations[victim_idx],
                };
                let freed = pool.blocks[slot_idx].is_evictable()
                    && pool.free(h).is_ok();
                if freed {
                    pool.evictions_total = pool.evictions_total.saturating_add(1);
                    if let Some(t) = &mut *addr_of_mut!(EVICTED_CONTENT_TRACKER) {
                        t.record_eviction(content_key, victim.block_id, now);
                    }
                }
                freed
            }
        };

        if freed {
            // #114: inform the active policy that this block was
            // evicted so ARC can populate its ghost lists proactively.
            // Called outside the pool lock — the registry lock is
            // independent. `victim.pool_type` was derived from
            // pool_id at snapshot time, so the registry dispatches to
            // the correct per-pool policy.
            eviction::notify_eviction(victim.block_id, victim.pool_type);
            break;
        }

        // The victim went hot while the pool lock was dropped — drop
        // it from the candidate list and re-consult the policy.
        stale_victims += 1;
        candidates.remove(victim_idx);
        generations.remove(victim_idx);
    }

    // Retry allocation. Reached after a reclaim, or with the
    // candidate list exhausted — a concurrent free may still have
    // opened a slot in the latter case, so the retry is unconditional.
    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held.
    unsafe { pool_alloc_raw(pool_id) }
}

/// Free model memory.
///
/// If the block is shared (refcount > 1), this decrements the refcount.
/// The block is only actually freed when refcount reaches 0.
pub fn free(handle: ModelHandle) -> Result<(), AllocError> {
    if !is_initialized() {
        return Err(AllocError::NotInitialized);
    }
    if handle.is_null() {
        return Err(AllocError::InvalidHandle);
    }

    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        match handle.pool_id {
            POOL_WEIGHT => (*addr_of_mut!(WEIGHT_POOL)).free(handle),
            POOL_WORKSPACE => (*addr_of_mut!(WORKSPACE_POOL)).free(handle),
            _ => Err(AllocError::InvalidHandle),
        }
    }
}

/// Share model memory with another component.
///
/// Increments reference count, allowing multiple users of the same memory.
/// Returns a new handle (identical to input for now).
pub fn share(handle: ModelHandle) -> Result<ModelHandle, AllocError> {
    if !is_initialized() {
        return Err(AllocError::NotInitialized);
    }
    if handle.is_null() {
        return Err(AllocError::InvalidHandle);
    }

    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        match handle.pool_id {
            POOL_WEIGHT => (*addr_of_mut!(WEIGHT_POOL)).share(handle),
            POOL_WORKSPACE => (*addr_of_mut!(WORKSPACE_POOL)).share(handle),
            _ => Err(AllocError::InvalidHandle),
        }
    }
}

/// Release a shared reference to model memory.
///
/// Alias for `free()` - decrements refcount, frees if it reaches 0.
pub fn unshare(handle: ModelHandle) -> Result<(), AllocError> {
    free(handle)
}

/// Keeps one block allocated, and safe from eviction, until it is dropped.
/// For whoever reads or writes the block through a raw pointer: `share` alone
/// doesn't stop the eviction of a block whose other references are gone.
pub struct BlockPin(ModelHandle);

impl BlockPin {
    /// Pin the block. An error if it is not allocated any more.
    pub fn new(handle: ModelHandle) -> Result<Self, AllocError> {
        with_pool(handle, |pool| pool.pin(handle)).map(|()| Self(handle))
    }

    pub fn handle(&self) -> ModelHandle {
        self.0
    }
}

impl Drop for BlockPin {
    fn drop(&mut self) {
        // Fails only if someone freed the block once too often; nothing is
        // left to undo. A pinned block keeps the pools from being rebuilt.
        let _ = with_pool(self.0, |pool| pool.unpin(self.0));
    }
}

/// The weight-pool calls of the SLM weight pager (`slm::pager`). A pager block
/// is known by the serial number of its fill, never by its handle alone.
#[cfg(feature = "weight_pager")]
pub(crate) mod paged {
    use super::*;

    /// Name a block from `alloc_weights` with `serial` (not 0) and pin it.
    pub fn adopt(handle: ModelHandle, serial: u64) -> Result<(BlockPin, *mut u8), AllocError> {
        with_pool(handle, |pool| {
            pool.pin(handle)?;
            pool.slot_mut(handle)?.serial = serial;
            pool.get_ptr(handle).ok_or(AllocError::StaleHandle)
        })
        .map(|p| (BlockPin(handle), p))
    }

    /// Pin the block if it still holds fill `serial`, and count an access if
    /// `touch`. One step under the lock, so it can't be evicted in between.
    pub fn pin(handle: ModelHandle, serial: u64, touch: bool) -> Result<(BlockPin, *mut u8), AllocError> {
        with_pool(handle, |pool| {
            if serial == 0 || pool.slot_mut(handle)?.serial != serial {
                return Err(AllocError::StaleHandle);
            }
            pool.pin(handle)?;
            if touch {
                pool.touch(handle)?;
            }
            pool.get_ptr(handle).ok_or(AllocError::StaleHandle)
        })
        .map(|p| (BlockPin(handle), p))
    }

    /// Free the block if it still holds fill `serial` and nobody has it pinned.
    pub fn free(handle: ModelHandle, serial: u64) -> Result<(), AllocError> {
        with_pool(handle, |pool| {
            let slot = pool.slot_mut(handle)?;
            if serial == 0 || slot.serial != serial || slot.pins != 0 {
                return Err(AllocError::StaleHandle);
            }
            pool.free(handle)
        })
    }

    /// Free every pager block, pinned or not: a prompt that was killed in a
    /// forward step leaves its pin behind. The caller must know that nothing
    /// reads the blocks any more.
    pub fn free_all() {
        if !is_initialized() {
            return;
        }
        let _g = LOCK.lock_irqsave();
        // SAFETY: LOCK held — exclusive access to the pool static.
        let pool = unsafe { &mut *addr_of_mut!(WEIGHT_POOL) };
        for i in 0..pool.block_count {
            if pool.blocks[i].serial != 0 {
                pool.blocks[i].refcount = 1;
                let h = ModelHandle {
                    block_index: i as u16,
                    pool_id: POOL_WEIGHT,
                    _reserved: 0,
                    generation: pool.blocks[i].generation,
                };
                let _ = pool.free(h);
            }
        }
    }

    /// Evictions from the weight pool since it was made, without the walk
    /// over all slots that `weight_pool_stats` does.
    pub fn evictions() -> u64 {
        let _g = LOCK.lock_irqsave();
        // SAFETY: LOCK held — exclusive access to the pool static.
        unsafe { (*addr_of_mut!(WEIGHT_POOL)).evictions_total }
    }
}

/// Run `f` on the pool of `handle`, under LOCK.
fn with_pool<T>(handle: ModelHandle, f: impl FnOnce(&mut MemoryPool) -> Result<T, AllocError>)
                -> Result<T, AllocError> {
    if !is_initialized() {
        return Err(AllocError::NotInitialized);
    }
    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        match handle.pool_id {
            POOL_WEIGHT => f(&mut *addr_of_mut!(WEIGHT_POOL)),
            POOL_WORKSPACE => f(&mut *addr_of_mut!(WORKSPACE_POOL)),
            _ => Err(AllocError::InvalidHandle),
        }
    }
}

/// Get raw pointer to model memory.
///
/// Returns `None` if handle is invalid or stale.
pub fn get_ptr(handle: ModelHandle) -> Option<*mut u8> {
    if !is_initialized() || handle.is_null() {
        return None;
    }

    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        match handle.pool_id {
            POOL_WEIGHT => (*addr_of_mut!(WEIGHT_POOL)).get_ptr(handle),
            POOL_WORKSPACE => (*addr_of_mut!(WORKSPACE_POOL)).get_ptr(handle),
            _ => None,
        }
    }
}

/// Get size of allocation in bytes.
///
/// Returns `None` if handle is invalid or stale.
pub fn get_size(handle: ModelHandle) -> Option<usize> {
    if !is_initialized() || handle.is_null() {
        return None;
    }

    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        match handle.pool_id {
            POOL_WEIGHT => (*addr_of_mut!(WEIGHT_POOL)).get_size(handle),
            POOL_WORKSPACE => (*addr_of_mut!(WORKSPACE_POOL)).get_size(handle),
            _ => None,
        }
    }
}

/// Get weight pool statistics.
pub fn weight_pool_stats() -> PoolStats {
    if !is_initialized() {
        return PoolStats {
            total_blocks: 0,
            free_blocks: 0,
            allocated_blocks: 0,
            shared_blocks: 0,
            peak_usage: 0,
            evictions_total: 0,
        };
    }

    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to WEIGHT_POOL.
    unsafe { (*addr_of_mut!(WEIGHT_POOL)).stats() }
}

/// Get workspace pool statistics.
pub fn workspace_pool_stats() -> PoolStats {
    if !is_initialized() {
        return PoolStats {
            total_blocks: 0,
            free_blocks: 0,
            allocated_blocks: 0,
            shared_blocks: 0,
            peak_usage: 0,
            evictions_total: 0,
        };
    }

    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to WORKSPACE_POOL.
    unsafe { (*addr_of_mut!(WORKSPACE_POOL)).stats() }
}

// =============================================================================
// Eviction-Policy Tracking API
// =============================================================================

/// Update access tracking for a block.
///
/// Bumps `access_count` and `last_access_time` so eviction policies see
/// recent activity. Callers MUST invoke this for the policy to learn —
/// reads/writes through `get_ptr` are opaque to the allocator.
pub fn touch(handle: ModelHandle) -> Result<(), AllocError> {
    if !is_initialized() {
        return Err(AllocError::NotInitialized);
    }
    if handle.is_null() {
        return Err(AllocError::InvalidHandle);
    }

    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        match handle.pool_id {
            POOL_WEIGHT => (*addr_of_mut!(WEIGHT_POOL)).touch(handle),
            POOL_WORKSPACE => (*addr_of_mut!(WORKSPACE_POOL)).touch(handle),
            _ => Err(AllocError::InvalidHandle),
        }
    }
}

/// Attach identity metadata to a block for eviction-policy use.
///
/// `model_id` groups blocks belonging to the same model; `layer_idx`
/// orders them within the model (negative values reserved for
/// non-layered blocks like tokeniser tables); `model_priority` lets
/// policies weight critical models (e.g. a safety monitor) higher.
pub fn set_metadata(
    handle: ModelHandle,
    model_id: u8,
    layer_idx: i16,
    model_priority: u8,
) -> Result<(), AllocError> {
    if !is_initialized() {
        return Err(AllocError::NotInitialized);
    }
    if handle.is_null() {
        return Err(AllocError::InvalidHandle);
    }

    let result = {
        let _g = LOCK.lock_irqsave();
        // SAFETY: LOCK held — exclusive access to pool statics.
        unsafe {
            match handle.pool_id {
                POOL_WEIGHT => (*addr_of_mut!(WEIGHT_POOL))
                    .set_metadata(handle, model_id, layer_idx, model_priority),
                POOL_WORKSPACE => (*addr_of_mut!(WORKSPACE_POOL))
                    .set_metadata(handle, model_id, layer_idx, model_priority),
                _ => Err(AllocError::InvalidHandle),
            }
        }
    };
    // After the caller labels the block, probe the content tracker —
    // a hit means this alloc just "re-admitted" a content key that
    // was evicted recently, which is the CACHEUS fault signal. Done
    // with the allocator lock released so the registry's lock isn't
    // nested inside ours.
    #[cfg(feature = "ai_eviction")]
    if result.is_ok() {
        let pool_type = match handle.pool_id {
            POOL_WEIGHT => super::eviction::PoolType::Weight,
            POOL_WORKSPACE => super::eviction::PoolType::Workspace,
            _ => return result,
        };
        let key = super::eviction::ContentKey {
            pool_type, model_id, layer_idx,
        };
        let now = kernel_ffi::get_time_ns();
        let hit_id = {
            let _g = LOCK.lock_irqsave();
            // SAFETY: _g held — exclusive access.
            unsafe {
                match &mut *addr_of_mut!(EVICTED_CONTENT_TRACKER) {
                    Some(t) => t.probe_on_alloc(key, now),
                    None => None,
                }
            }
        };
        if let Some(old_id) = hit_id {
            super::eviction::update_feedback(old_id, true);
        }
    }
    result
}

/// Flag or un-flag a block as currently GPU-mapped for DMA.
pub fn set_gpu_mapped(handle: ModelHandle, mapped: bool) -> Result<(), AllocError> {
    if !is_initialized() {
        return Err(AllocError::NotInitialized);
    }
    if handle.is_null() {
        return Err(AllocError::InvalidHandle);
    }

    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        match handle.pool_id {
            POOL_WEIGHT => (*addr_of_mut!(WEIGHT_POOL)).set_gpu_mapped(handle, mapped),
            POOL_WORKSPACE => (*addr_of_mut!(WORKSPACE_POOL)).set_gpu_mapped(handle, mapped),
            _ => Err(AllocError::InvalidHandle),
        }
    }
}

/// Flag or un-flag a block as dirty (written since last flush).
pub fn set_dirty(handle: ModelHandle, dirty: bool) -> Result<(), AllocError> {
    if !is_initialized() {
        return Err(AllocError::NotInitialized);
    }
    if handle.is_null() {
        return Err(AllocError::InvalidHandle);
    }

    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        match handle.pool_id {
            POOL_WEIGHT => (*addr_of_mut!(WEIGHT_POOL)).set_dirty(handle, dirty),
            POOL_WORKSPACE => (*addr_of_mut!(WORKSPACE_POOL)).set_dirty(handle, dirty),
            _ => Err(AllocError::InvalidHandle),
        }
    }
}

/// Stamp a block's observed access pattern (0=SEQUENTIAL, 1=RANDOM,
/// 2=STRIDED, 3=BURST). Feeds the `predicted_reuse_dist` feature so the
/// eviction policies see the real workload signal (#979 quality path).
pub fn set_access_pattern(handle: ModelHandle, pattern: u8) -> Result<(), AllocError> {
    if !is_initialized() {
        return Err(AllocError::NotInitialized);
    }
    if handle.is_null() {
        return Err(AllocError::InvalidHandle);
    }

    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        match handle.pool_id {
            POOL_WEIGHT => (*addr_of_mut!(WEIGHT_POOL)).set_access_pattern(handle, pattern),
            POOL_WORKSPACE => (*addr_of_mut!(WORKSPACE_POOL)).set_access_pattern(handle, pattern),
            _ => Err(AllocError::InvalidHandle),
        }
    }
}

/// Overwrite a block's eviction-tracking time fields + access count.
/// Used by the #979 trace-replay harness to drive feature-time on the
/// simulator's logical-tick base. Pair with
/// `eviction::set_clock_override` so feature extraction's `now` matches.
pub fn set_eviction_times(
    handle: ModelHandle,
    load_time: u64,
    last_access_time: u64,
    access_count: u32,
) -> Result<(), AllocError> {
    if !is_initialized() {
        return Err(AllocError::NotInitialized);
    }
    if handle.is_null() {
        return Err(AllocError::InvalidHandle);
    }

    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        match handle.pool_id {
            POOL_WEIGHT => (*addr_of_mut!(WEIGHT_POOL))
                .set_eviction_times(handle, load_time, last_access_time, access_count),
            POOL_WORKSPACE => (*addr_of_mut!(WORKSPACE_POOL))
                .set_eviction_times(handle, load_time, last_access_time, access_count),
            _ => Err(AllocError::InvalidHandle),
        }
    }
}

/// Read-only accessor for a block's tracking fields.
///
/// `None` on invalid / stale / free handles. Tuple is
/// `(load_time, last_access_time, access_count, model_id, layer_idx,
/// model_priority, gpu_mapped, is_dirty)`. Useful for tests that need
/// to inspect state between operations; hot-path consumers should use
/// `snapshot_evictable_blocks` instead.
pub fn get_tracking(
    handle: ModelHandle,
) -> Option<(u64, u64, u32, u8, i16, u8, bool, bool)> {
    if !is_initialized() || handle.is_null() {
        return None;
    }
    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        let pool_ptr = match handle.pool_id {
            POOL_WEIGHT => addr_of_mut!(WEIGHT_POOL),
            POOL_WORKSPACE => addr_of_mut!(WORKSPACE_POOL),
            _ => return None,
        };
        let pool = &*pool_ptr;
        let idx = handle.block_index as usize;
        if idx >= pool.block_count {
            return None;
        }
        let idx = crate::nospec::index_nospec(idx, pool.block_count);
        let slot = &pool.blocks[idx];
        if slot.state == BlockState::Free || slot.generation != handle.generation {
            return None;
        }
        Some((
            slot.load_time,
            slot.last_access_time,
            slot.access_count,
            slot.model_id,
            slot.layer_idx,
            slot.model_priority,
            slot.gpu_mapped,
            slot.is_dirty,
        ))
    }
}

/// Build a snapshot of every allocated, non-pinned block across both
/// pools for the active eviction policy.
///
/// A block is "evictable" when it is allocated and not shared
/// (`refcount <= 1` — shared blocks are considered pinned, matching
/// the M6 policy filter). See `BlockSlot::is_evictable`.
/// The resulting `Vec` is heap-allocated; callers on the hot path
/// should pre-size / reuse if this becomes a bottleneck.
#[cfg(feature = "ai_eviction")]
pub fn snapshot_evictable_blocks() -> alloc::vec::Vec<super::eviction::BlockMeta> {
    if !is_initialized() {
        return alloc::vec::Vec::new();
    }
    // Allocate before taking LOCK (it masks IRQs); push never grows it.
    let mut out: alloc::vec::Vec<super::eviction::BlockMeta> =
        alloc::vec::Vec::with_capacity(pool_block_capacity(None));
    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        for (pool_id, pool_ptr) in [
            (POOL_WEIGHT, addr_of_mut!(WEIGHT_POOL)),
            (POOL_WORKSPACE, addr_of_mut!(WORKSPACE_POOL)),
        ] {
            let pool = &*pool_ptr;
            for i in 0..pool.block_count {
                if !pool.blocks[i].is_evictable() {
                    continue;
                }
                if out.len() == out.capacity() {
                    break;
                }
                if let Some(meta) = pool.snapshot_at(i, pool_id) {
                    out.push(meta);
                }
            }
        }
    }
    out
}

/// Number of evictable blocks across both pools, without allocating
/// (the telemetry publish calls this from IRQs-off context).
#[cfg(feature = "ai_eviction")]
pub fn count_evictable_blocks() -> usize {
    if !is_initialized() {
        return 0;
    }
    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        let mut n = 0usize;
        for pool_ptr in [addr_of_mut!(WEIGHT_POOL), addr_of_mut!(WORKSPACE_POOL)] {
            let pool = &*pool_ptr;
            for i in 0..pool.block_count {
                if pool.blocks[i].is_evictable() {
                    n += 1;
                }
            }
        }
        n
    }
}

/// Block slots in one pool (`Some(id)`) or both (`None`): the Vec
/// capacity the snapshot helpers reserve before taking LOCK. Reads
/// `block_count` under the lock; a concurrent reinit between this and
/// the fill only truncates the snapshot.
#[cfg(feature = "ai_eviction")]
fn pool_block_capacity(pool_id: Option<u8>) -> usize {
    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        let w = (*addr_of_mut!(WEIGHT_POOL)).block_count;
        let ws = (*addr_of_mut!(WORKSPACE_POOL)).block_count;
        match pool_id {
            Some(POOL_WEIGHT) => w,
            Some(POOL_WORKSPACE) => ws,
            Some(_) => 0,
            None => w + ws,
        }
    }
}

/// Snapshot one pool's evictable blocks together with each slot's
/// generation at snapshot time. Same candidacy filter as
/// `snapshot_evictable_blocks`. `evict_and_retry` frees its victim
/// with the snapshot generation so a slot recycled while the pool
/// lock was dropped for the policy consult is rejected by
/// `MemoryPool::free`'s generation check instead of being reclaimed
/// out from under its new owner.
#[cfg(feature = "ai_eviction")]
fn snapshot_pool_candidates(
    pool_id: u8,
) -> alloc::vec::Vec<(super::eviction::BlockMeta, u32)> {
    if !is_initialized() {
        return alloc::vec::Vec::new();
    }
    // Allocate before taking LOCK (it masks IRQs); push never grows it.
    let mut out: alloc::vec::Vec<(super::eviction::BlockMeta, u32)> =
        alloc::vec::Vec::with_capacity(pool_block_capacity(Some(pool_id)));
    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held — exclusive access to pool statics.
    unsafe {
        let pool_ptr = match pool_id {
            POOL_WEIGHT => addr_of_mut!(WEIGHT_POOL),
            POOL_WORKSPACE => addr_of_mut!(WORKSPACE_POOL),
            _ => return out,
        };
        let pool = &*pool_ptr;
        for i in 0..pool.block_count {
            if !pool.blocks[i].is_evictable() {
                continue;
            }
            if out.len() == out.capacity() {
                break;
            }
            if let Some(meta) = pool.snapshot_at(i, pool_id) {
                out.push((meta, pool.blocks[i].generation));
            }
        }
    }
    out
}

// =============================================================================
// GPU Integration (Stubs)
// =============================================================================

/// Error type for GPU operations.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum GpuError {
    /// Model memory handle is invalid.
    InvalidHandle,
    /// GPU mapping not supported (placeholder driver).
    NotSupported,
    /// Cache flush/invalidate failed.
    CacheError,
}

/// Map model memory for GPU DMA access.
///
/// Flushes CPU caches so the GPU sees the latest data, then returns the
/// physical address (identity-mapped in the kernel). On platforms with
/// unified memory (Jetson Orin), this is sufficient for GPU access.
pub fn gpu_map(handle: ModelHandle) -> Result<u64, GpuError> {
    let ptr = get_ptr(handle).ok_or(GpuError::InvalidHandle)?;
    let size = get_size(handle).ok_or(GpuError::InvalidHandle)?;

    // Flush CPU caches so GPU sees latest data
    unsafe {
        crate::kernel_ffi::slm_gpu_sync_for_device(ptr as *mut u8, size);
    }

    // Flag the block as GPU-mapped for eviction policies; ignore a
    // stale-handle error — the handle was validated by `get_ptr` above.
    let _ = set_gpu_mapped(handle, true);

    // Return physical address (identity mapped in our kernel)
    Ok(ptr as u64)
}

/// Unmap model memory from GPU.
///
/// Invalidates CPU caches so the CPU sees any GPU-written data.
pub fn gpu_unmap(handle: ModelHandle) -> Result<(), GpuError> {
    let ptr = get_ptr(handle).ok_or(GpuError::InvalidHandle)?;
    let size = get_size(handle).ok_or(GpuError::InvalidHandle)?;

    // Invalidate CPU caches so CPU sees GPU-written data
    unsafe {
        crate::kernel_ffi::slm_gpu_sync_for_cpu(ptr as *mut u8, size);
    }

    // Clear the GPU-mapped flag for eviction policies.
    let _ = set_gpu_mapped(handle, false);

    Ok(())
}

#[cfg(test)]
mod tests {
    //! Unit tests for `model_mem_init`'s precondition checks.
    //!
    //! Both `AlignmentError` and `Oversized` short-circuit before any
    //! `kernel_ffi::alloc_pages` call, so they're reachable from
    //! `cargo test` without a stubbed PMM. Coverage for the success
    //! path lives in `kernel/tests/test_model_mem_smoke.c` because it
    //! requires real PMM.
    use super::*;
    // The runtime crate is `no_std`; tests run on the host where the
    // panic + format machinery used by `assert_eq!` lives in `std`.
    extern crate std;

    /// Smallest pool request (in MB) that exceeds the
    /// `MAX_BLOCKS_PER_POOL` cap. `MAX × 2 MB` is exactly the
    /// boundary; one more block (+2 MB) puts us one legal increment
    /// past it. Defined once so the boundary expression has a single
    /// source of truth across the four tests below.
    const FIRST_OVERSIZED_MB: usize = (MAX_BLOCKS_PER_POOL + 1) * 2;

    #[test]
    fn rejects_misaligned_weight_request() {
        // Odd MB violates the 2 MB block alignment.
        assert_eq!(model_mem_init(3, 2), Err(AllocError::AlignmentError));
    }

    #[test]
    fn rejects_misaligned_workspace_request() {
        assert_eq!(model_mem_init(2, 3), Err(AllocError::AlignmentError));
    }

    #[test]
    fn rejects_oversized_weight_request() {
        assert_eq!(
            model_mem_init(FIRST_OVERSIZED_MB, 2),
            Err(AllocError::Oversized)
        );
    }

    #[test]
    fn rejects_oversized_workspace_request() {
        assert_eq!(
            model_mem_init(2, FIRST_OVERSIZED_MB),
            Err(AllocError::Oversized)
        );
    }

    #[test]
    fn alignment_check_fires_before_oversized_check() {
        // A request that's both oversized AND misaligned should
        // surface AlignmentError first, matching the order of the
        // checks in `model_mem_init`. Pinning the order so a future
        // refactor that swaps them surfaces here, not in production.
        // `+ 1` makes the value odd, tripping the alignment check.
        assert_eq!(
            model_mem_init(FIRST_OVERSIZED_MB + 1, 2),
            Err(AllocError::AlignmentError)
        );
    }
}

#[cfg(all(test, feature = "ai_eviction"))]
mod eviction_tests {
    //! Host-side tests for the eviction retry path. Run with
    //! `cargo test --features ai_eviction` (the default `slm` feature
    //! must stay on — it supplies the host `slm_get_time_ns` stub in
    //! `slm::decoder::tests`; `lib.rs::test_ffi_stubs` supplies the
    //! PMM and telemetry stubs). `make runtime-test` runs it in its
    //! second pass (`--features slm,ai_eviction_models`).
    use super::*;
    use crate::mm::eviction::{self, BlockMeta, EvictionPolicy, PoolType};
    use alloc::boxed::Box;
    use core::sync::atomic::{AtomicBool, AtomicU64};

    /// Tests here mutate the global pools + policy registry, so they
    /// must not interleave. Same TestSerialGuard pattern as
    /// `slm::registry::tests`.
    static TEST_SERIAL: AtomicBool = AtomicBool::new(false);

    struct TestSerialGuard;

    impl TestSerialGuard {
        fn new() -> Self {
            while TEST_SERIAL
                .compare_exchange_weak(false, true, Ordering::Acquire, Ordering::Relaxed)
                .is_err()
            {
                core::hint::spin_loop();
            }
            TestSerialGuard
        }
    }

    impl Drop for TestSerialGuard {
        fn drop(&mut self) {
            TEST_SERIAL.store(false, Ordering::Release);
        }
    }

    /// Reinits the pools to a small test size and, on drop, back to
    /// whatever size they had before (when they were initialized), and
    /// restores the default eviction policies, so these tests don't
    /// leak state into later ones.
    struct TestPools {
        prior: Option<(usize, usize)>,
    }

    impl TestPools {
        fn new(weight_mb: usize, workspace_mb: usize) -> Self {
            let mb = |blocks: usize| blocks * (BLOCK_SIZE / (1024 * 1024));
            let prior = if is_initialized() {
                Some((mb(weight_pool_stats().total_blocks),
                      mb(workspace_pool_stats().total_blocks)))
            } else {
                None
            };
            free_all_blocks_for_tests();
            model_mem_reinit(weight_mb, workspace_mb).expect("reinit");
            TestPools { prior }
        }
    }

    impl Drop for TestPools {
        fn drop(&mut self) {
            eviction::reset_to_default();
            if let Some((w, ws)) = self.prior {
                free_all_blocks_for_tests();
                let _ = model_mem_reinit(w, ws);
            }
        }
    }

    /// Policy that recreates the free→realloc race inside the window
    /// where `evict_and_retry` has dropped the pool lock to consult
    /// the policy: on the first call it frees the hot block behind
    /// candidate slot 0 and immediately reallocates the slot (bumping
    /// its generation), then nominates that same stale candidate.
    struct EvictRacer {
        hot: ModelHandle,
        raced: bool,
        realloced: &'static AtomicU64,
    }

    impl EvictionPolicy for EvictRacer {
        fn select_victim(&mut self, candidates: &[BlockMeta]) -> usize {
            if !self.raced {
                self.raced = true;
                free(self.hot).expect("race free");
                let h = alloc_workspace(BLOCK_SIZE).expect("race realloc");
                self.realloced.store(handle_bits(h), Ordering::Relaxed);
                return candidates
                    .iter()
                    .position(|m| (m.block_id & 0x00FF_FFFF) == 0)
                    .expect("slot 0 in candidates");
            }
            // Second consult after the stale candidate was pruned.
            0
        }

        fn name(&self) -> &'static str {
            "EvictRacer"
        }
    }

    #[test]
    fn stale_snapshot_victim_is_skipped_not_evicted() {
        static REALLOCED: AtomicU64 = AtomicU64::new(0);
        let _s = TestSerialGuard::new();
        let _p = TestPools::new(4, 4);
        let h0 = alloc_workspace(BLOCK_SIZE).expect("alloc h0");
        let h1 = alloc_workspace(BLOCK_SIZE).expect("alloc h1");
        let p1 = get_ptr(h1).expect("h1 ptr");

        eviction::set_eviction_policy_for_pool(
            PoolType::Workspace,
            Box::new(EvictRacer { hot: h0, raced: false, realloced: &REALLOCED }),
        );

        // Pool is full → this alloc must evict. The racer recycles
        // slot 0 mid-decision; the snapshot generation no longer
        // matches, so the allocator must skip it and evict slot 1.
        let h2 = alloc_workspace(BLOCK_SIZE).expect("alloc with eviction");
        assert_eq!(
            get_ptr(h2),
            Some(p1),
            "stale victim must be skipped; eviction falls back to slot 1"
        );
        assert!(get_ptr(h1).is_none(), "slot 1 must have been evicted");
        // Only the successful reclaim counts — the stale skip doesn't.
        assert_eq!(workspace_pool_stats().evictions_total, 1);

        free(h2).expect("free h2");
        free(handle_from_bits(REALLOCED.load(Ordering::Relaxed)))
            .expect("free the racer's reallocated slot");
    }

    /// #1093: the count-only path the IRQs-off telemetry publish uses
    /// agrees with the snapshot, and the snapshot reserves its Vec
    /// before taking the (IRQ-masking) pool lock: capacity is fixed at
    /// the slot count, so a push under the lock never reallocates.
    #[test]
    fn evictable_count_matches_snapshot_without_growing_under_lock() {
        let _s = TestSerialGuard::new();
        let _p = TestPools::new(4, 4);
        assert_eq!(count_evictable_blocks(), 0);
        let w0 = alloc_weights(BLOCK_SIZE).expect("alloc w0");
        let k0 = alloc_workspace(BLOCK_SIZE).expect("alloc k0");
        let k1 = alloc_workspace(BLOCK_SIZE).expect("alloc k1");
        let pinned = share(k1).expect("pin k1");   // refcount 2: not evictable

        let snap = snapshot_evictable_blocks();
        assert_eq!(snap.len(), 2, "w0 and k0; k1 is pinned");
        assert_eq!(count_evictable_blocks(), snap.len());
        // Reserved up front (with_capacity may round up, never down).
        assert!(snap.capacity() >= pool_block_capacity(None));
        assert_eq!(pool_block_capacity(None), 4);   // 4 MB + 4 MB of 2 MB blocks
        assert!(snapshot_pool_candidates(POOL_WORKSPACE).capacity()
                >= pool_block_capacity(Some(POOL_WORKSPACE)));

        unshare(pinned).expect("unpin k1");
        assert_eq!(count_evictable_blocks(), 3);
        free(w0).expect("free w0");
        free(k0).expect("free k0");
        free(k1).expect("free k1");
        assert_eq!(count_evictable_blocks(), 0);
    }

    /// Policy that frees the sole candidate during the consult (the
    /// pool lock is dropped there), then nominates it anyway.
    struct FreeRacer {
        hot: ModelHandle,
    }

    impl EvictionPolicy for FreeRacer {
        fn select_victim(&mut self, _candidates: &[BlockMeta]) -> usize {
            free(self.hot).expect("race free");
            0
        }

        fn name(&self) -> &'static str {
            "FreeRacer"
        }
    }

    #[test]
    fn exhausted_candidates_fall_through_to_retry_alloc() {
        let _s = TestSerialGuard::new();
        let _p = TestPools::new(4, 4);
        let h0 = alloc_workspace(BLOCK_SIZE).expect("alloc h0");
        let h1 = alloc_workspace(BLOCK_SIZE).expect("alloc h1");
        // Pin h1 (refcount 2) so h0 is the sole candidate.
        let h1b = share(h1).expect("share h1");

        eviction::set_eviction_policy_for_pool(
            PoolType::Workspace,
            Box::new(FreeRacer { hot: h0 }),
        );

        // The sole candidate is freed mid-consult, so no eviction can
        // land and the candidate list is exhausted — but the pool now
        // has a free block, which the unconditional retry must pick
        // up instead of reporting a spurious OutOfMemory.
        let h2 = alloc_workspace(BLOCK_SIZE)
            .expect("concurrent free during consult must not surface as OOM");
        assert_eq!(
            workspace_pool_stats().evictions_total, 0,
            "no reclaim happened — nothing may count as an eviction"
        );

        free(h2).expect("free h2");
        free(h1b).expect("free h1b (drop share)");
        free(h1).expect("free h1");
    }

    /// Policy that takes a second reference (`share`) on the block
    /// behind candidate slot 0 during the consult, the way a
    /// `WeightLease::acquire` on another CPU would, then nominates it.
    struct ShareRacer {
        target: ModelHandle,
        shared: &'static AtomicU64,
    }

    impl EvictionPolicy for ShareRacer {
        fn select_victim(&mut self, candidates: &[BlockMeta]) -> usize {
            if self.shared.load(Ordering::Relaxed) == 0 {
                let h = share(self.target).expect("race share");
                self.shared.store(handle_bits(h), Ordering::Relaxed);
                return candidates
                    .iter()
                    .position(|m| (m.block_id & 0x00FF_FFFF) == 0)
                    .expect("slot 0 in candidates");
            }
            0
        }

        fn name(&self) -> &'static str {
            "ShareRacer"
        }
    }

    /// The use-after-free #1066 is about: before the fix, a victim
    /// shared during the consult kept its generation, so `free` just
    /// dropped refcount 2->1 and returned Ok. The eviction was counted,
    /// the sharer's reference was silently consumed, and the slot was
    /// later freed under it. Now the shared victim must be skipped:
    /// its refcount stays 2 and the eviction lands on slot 1.
    #[test]
    fn victim_shared_during_consult_is_not_evicted() {
        static SHARED: AtomicU64 = AtomicU64::new(0);
        let _s = TestSerialGuard::new();
        let _p = TestPools::new(4, 4);
        let h0 = alloc_workspace(BLOCK_SIZE).expect("alloc h0");
        let h1 = alloc_workspace(BLOCK_SIZE).expect("alloc h1");
        let p0 = get_ptr(h0).expect("h0 ptr");
        let p1 = get_ptr(h1).expect("h1 ptr");

        eviction::set_eviction_policy_for_pool(
            PoolType::Workspace,
            Box::new(ShareRacer { target: h0, shared: &SHARED }),
        );

        let h2 = alloc_workspace(BLOCK_SIZE).expect("alloc with eviction");
        assert_eq!(get_ptr(h2), Some(p1), "eviction must land on slot 1");
        assert_eq!(get_ptr(h0), Some(p0), "shared victim must survive");
        assert_eq!(workspace_pool_stats().shared_blocks, 1,
                   "the sharer's reference must still be held");
        assert_eq!(workspace_pool_stats().evictions_total, 1);

        let h0b = handle_from_bits(SHARED.load(Ordering::Relaxed));
        free(h0b).expect("drop the share");
        free(h0).expect("free h0");
        free(h2).expect("free h2");
    }

    /// #1694: a block that only an inference still holds, because
    /// `swap_model` or `unload_model` gave up the registry's reference,
    /// is in use and must not be evicted.
    #[test]
    fn block_held_by_a_lease_alone_is_not_evicted() {
        let _s = TestSerialGuard::new();
        let _p = TestPools::new(4, 4);
        let h0 = alloc_weights(BLOCK_SIZE).expect("alloc h0");
        let p0 = get_ptr(h0).expect("h0 ptr");
        let lease = BlockPin::new(h0).expect("lease h0");
        free(h0).expect("the registry's reference goes");
        let h1 = alloc_weights(BLOCK_SIZE).expect("alloc h1");

        // h1 has the later access time, so LRU would take h0.
        let h2 = alloc_weights(BLOCK_SIZE).expect("h1 is evicted");
        assert_eq!(get_ptr(lease.handle()), Some(p0), "the leased block was evicted");
        assert!(get_ptr(h1).is_none());

        // With h2 in use as well there is nothing to evict.
        let lease2 = BlockPin::new(h2).expect("lease h2");
        assert_eq!(alloc_weights(BLOCK_SIZE).err(), Some(AllocError::OutOfMemory));
        assert_eq!(count_evictable_blocks(), 0);

        drop(lease);
        assert_eq!(weight_pool_stats().free_blocks, 1, "h0 is freed with its lease");
        drop(lease2);
        assert_eq!(count_evictable_blocks(), 1, "h2 can be evicted again");
        free(h2).expect("free h2");
    }

    /// A pin that outlives its block, which takes one `free` too many, does
    /// nothing to the next block in the slot.
    #[test]
    fn a_stale_pin_leaves_the_next_block_alone() {
        let _s = TestSerialGuard::new();
        let _p = TestPools::new(4, 4);
        let h0 = alloc_weights(BLOCK_SIZE).expect("alloc h0");
        let pin = BlockPin::new(h0).expect("pin h0");
        free(h0).expect("first free");
        free(h0).expect("second free");
        let h1 = alloc_weights(BLOCK_SIZE).expect("alloc h1");
        assert_eq!(h1.block_index, h0.block_index);
        assert_eq!(BlockPin::new(h0).err(), Some(AllocError::StaleHandle));
        assert_eq!(count_evictable_blocks(), 1, "h1 is not pinned");
        drop(pin);
        assert!(get_ptr(h1).is_some());
        free(h1).expect("free h1");
    }

    /// #1868: a reinit gives every slot a new generation. The first block
    /// after it lands in the slot the old handle names; the old handle must
    /// not read, pin or free it. That includes a slot the pool in between was
    /// too small to have.
    #[test]
    fn a_handle_from_before_a_reinit_never_validates_again() {
        let _s = TestSerialGuard::new();
        let _p = TestPools::new(4, 4);
        let old: alloc::vec::Vec<_> = (0..2).map(|_| alloc_weights(BLOCK_SIZE).expect("alloc")).collect();
        let old_ws = alloc_workspace(BLOCK_SIZE).expect("alloc ws");
        for h in old.iter().chain([&old_ws]) {
            free(*h).expect("free");
        }
        model_mem_reinit(2, 2).expect("smaller");
        model_mem_reinit(4, 4).expect("back");

        let new: alloc::vec::Vec<_> = (0..2).map(|_| alloc_weights(BLOCK_SIZE).expect("alloc")).collect();
        let new_ws = alloc_workspace(BLOCK_SIZE).expect("alloc ws");
        for (o, n) in old.iter().zip(&new).chain([(&old_ws, &new_ws)]) {
            assert_eq!(o.block_index, n.block_index);
            assert!(get_ptr(*o).is_none(), "{o:?} validates as {n:?}");
            assert_eq!(BlockPin::new(*o).err(), Some(AllocError::StaleHandle));
            assert_eq!(free(*o), Err(AllocError::StaleHandle));
            assert!(get_ptr(*n).is_some());
        }
        for h in new.into_iter().chain([new_ws]) {
            free(h).expect("free");
        }
    }

    /// #1868, without the refusal in the way: the pools are set up again over
    /// a block that is still allocated.
    #[test]
    fn setting_up_a_pool_again_retires_the_handles_in_use() {
        let mut pool = alloc::boxed::Box::new(MemoryPool::new());
        pool.init(BLOCK_SIZE, 1, true);
        let old = pool.alloc(POOL_WEIGHT).expect("alloc");
        pool.init(BLOCK_SIZE, 1, true);
        let new = pool.alloc(POOL_WEIGHT).expect("alloc");
        assert_eq!(old.block_index, new.block_index);
        assert!(pool.get_ptr(old).is_none());
        assert_eq!(pool.free(old), Err(AllocError::StaleHandle));
        assert!(pool.get_ptr(new).is_some());
    }

    /// #1868: a reinit while a block is held, by its owner or by a pin alone,
    /// is refused and leaves the block, its bytes and the pool sizes.
    #[test]
    fn a_reinit_is_refused_while_a_block_is_in_use() {
        let _s = TestSerialGuard::new();
        let _p = TestPools::new(4, 4);
        let sizes = || (weight_pool_stats().total_blocks, workspace_pool_stats().total_blocks);

        let h = alloc_weights(BLOCK_SIZE).expect("alloc");
        let p = get_ptr(h).expect("ptr");
        // SAFETY: the block is 2 MB and allocated to this test.
        unsafe { p.write(0xA5) };
        assert_eq!(model_mem_reinit(2, 2), Err(AllocError::InUse));
        let pin = BlockPin::new(h).expect("pin");
        free(h).expect("the owner goes, the pin stays");
        assert_eq!(model_mem_reinit(2, 2), Err(AllocError::InUse));
        assert_eq!(get_ptr(h), Some(p));
        // SAFETY: pinned, so still allocated.
        assert_eq!(unsafe { p.read() }, 0xA5);
        assert_eq!(sizes(), (2, 2));
        drop(pin);

        let ws = alloc_workspace(BLOCK_SIZE).expect("alloc ws");
        assert_eq!(model_mem_reinit(2, 2), Err(AllocError::InUse));
        free(ws).expect("free");
        assert_eq!(model_mem_reinit(2, 2), Ok(()));
        assert_eq!(sizes(), (1, 1));
    }

    /// A size no pool can have must not cost the pools that are there.
    #[test]
    fn a_reinit_with_an_impossible_size_leaves_the_pools_alone() {
        let _s = TestSerialGuard::new();
        let _p = TestPools::new(4, 4);
        let too_big = (MAX_BLOCKS_PER_POOL + 1) * 2;
        for (w, ws, e) in [(3, 4, AllocError::AlignmentError), (4, 3, AllocError::AlignmentError),
                           (0, 4, AllocError::AlignmentError), (4, 0, AllocError::AlignmentError),
                           (too_big, 4, AllocError::Oversized), (4, too_big, AllocError::Oversized)] {
            assert_eq!(model_mem_reinit(w, ws), Err(e));
            assert_eq!(weight_pool_stats().free_blocks, 2);
            assert_eq!(workspace_pool_stats().free_blocks, 2);
        }
        free(alloc_weights(BLOCK_SIZE).expect("alloc")).expect("free");
    }

    /// #1868: a second reinit runs while the first one gets its pages, and a
    /// block of the new pools is taken. The first one must not write its own
    /// pools over those. It gives its pages back.
    #[test]
    fn a_reinit_leaves_the_pools_of_another_one_alone() {
        static BLOCK: AtomicU64 = AtomicU64::new(0);
        fn second_reinit() {
            model_mem_reinit(2, 2).expect("the second reinit");
            let p = get_ptr(alloc_weights(BLOCK_SIZE).expect("alloc")).expect("ptr");
            BLOCK.store(p as u64, Ordering::SeqCst);
        }
        let _s = TestSerialGuard::new();
        let _p = TestPools::new(4, 4);
        let freed = crate::test_ffi_stubs::free_page_calls();
        crate::test_ffi_stubs::on_next_alloc_pages(second_reinit);
        assert_eq!(model_mem_reinit(8, 8), Err(AllocError::InUse));
        // The old pools, and what the first one had allocated. Other tests
        // may free pages at the same time.
        assert!(crate::test_ffi_stubs::free_page_calls() >= freed + 4);
        let s = weight_pool_stats();
        assert_eq!((s.total_blocks, s.allocated_blocks), (1, 1));
        // SAFETY: LOCK is not needed: this test has the pools to itself.
        let base = unsafe { (*addr_of_mut!(WEIGHT_POOL)).base_addr };
        assert_eq!(base as u64, BLOCK.load(Ordering::SeqCst));

        // Nothing of the lost race is left behind.
        free_all_blocks_for_tests();
        assert_eq!(model_mem_reinit(4, 4), Ok(()));
    }

    /// #1524: the generation had 8 bits, so the handle of a slot's first block
    /// validated again after 256 reuses.
    #[test]
    fn a_handle_stays_stale_after_256_reuses_of_its_slot() {
        let _s = TestSerialGuard::new();
        let _p = TestPools::new(4, 4);
        let first = alloc_weights(BLOCK_SIZE).expect("alloc");
        free(first).expect("free");
        for i in 1..=1024 {
            let h = alloc_weights(BLOCK_SIZE).expect("alloc");
            assert_eq!(h.block_index, first.block_index);
            assert!(get_ptr(first).is_none(), "validates after {i} reuses");
            assert_eq!(free(first), Err(AllocError::StaleHandle));
            free(h).expect("free");
        }
    }

    fn handle_bits(h: ModelHandle) -> u64 {
        (h.block_index as u64) | ((h.pool_id as u64) << 16) | ((h.generation as u64) << 32)
    }

    fn handle_from_bits(b: u64) -> ModelHandle {
        ModelHandle {
            block_index: (b & 0xFFFF) as u16,
            pool_id: ((b >> 16) & 0xFF) as u8,
            _reserved: 0,
            generation: (b >> 32) as u32,
        }
    }
}
