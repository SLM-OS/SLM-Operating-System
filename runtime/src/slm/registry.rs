//! SLM registry — slot-table for loaded GGUF models.
//!
//! Phase-5's `loader::registry` is purpose-built for ONNX vision
//! models (parsed graph, weight-table-into-pool, MNIST shortcuts).
//! GGUFs have a different shape: ~339 tensors organized by name,
//! Q4_K-packed weights (decoded on-the-fly during MatMul), and a
//! per-arch `ArchInfo` that drives the M5 decoder. Rather than
//! widening the ONNX entry to carry both worlds, M1.4 ships a
//! parallel slot table here.
//!
//! M1.4 stored **only metadata** — enough for `slm info` to report
//! architecture, layer count, hidden size, vocab size, etc. M5.3.1
//! extends each slot to **own the GGUF byte buffer in the weight
//! pool** plus a pre-built [`Bbpe`] tokenizer and a snapshot of
//! tensor descriptors. Sessions opened against a slot reuse the
//! tokenizer and look up tensor bytes by name — there's no separate
//! reparse, and the source buffer the caller passed to [`load_slm`]
//! can be freed immediately after the call returns.

use core::sync::atomic::{compiler_fence, AtomicU32, AtomicUsize, Ordering};

use crate::sync::{RtGuard, RtLock};

use alloc::collections::BTreeMap;
use alloc::string::String;
use alloc::vec::Vec;

use crate::inference::par;
use crate::kernel_ffi;
use crate::loader::error::LoadError;
use crate::slm::gguf::{
    ArchInfo, ArchKind, GgmlType, Gguf, GgufError, MetaValue,
};
use crate::slm::tokenizer::{pre_tokenizer_name, Bbpe, TokenizerError};

/// Maximum number of SLMs that can be loaded concurrently. The
/// Jetson SLM weight pool sized in M0.2 (2 GB) realistically only
/// fits two or three models at this quant; the slot count is small
/// on purpose.
pub const SLM_MAX_SLOTS: usize = 4;

/// Maximum length (in bytes) of the architecture string in
/// [`SlmModelInfoC`]. "qwen2" / "llama" fit easily.
pub const SLM_ARCH_LEN: usize = 16;

/// Maximum length of a model's user-facing name.
pub const SLM_NAME_LEN: usize = 32;

/// 2 GiB ceiling on a single GGUF buffer. Matches the PMM buddy
/// allocator's max order (`PMM_MAX_ORDER = 19` in
/// `kernel/include/pmm.h`, bumped from 18 to 19 on 2026-05-02 to
/// fit Qwen2.5-1.5B-Q4_K_M which is 1.04 GB on disk). Anything
/// larger fails inside [`crate::kernel_ffi::alloc_pages`]; catching
/// it at this gate gives a clearer error than the buddy walk's
/// "no contiguous run".
pub const MAX_PLAUSIBLE_GGUF_BYTES: usize = 2 * 1024 * 1024 * 1024;

/// Snapshot of one tensor descriptor, owned by the registry slot.
///
/// The borrow-based [`crate::slm::gguf::TensorInfo`] ties tensor names
/// to the lifetime of the parsed GGUF buffer. M5.3.1 needs to free
/// that parser as soon as the load completes, so each tensor's
/// metadata is cloned into an owning struct here. The `offset` is
/// **relative to the tensor-data section start** — combine with
/// [`LoadedSlm::tensor_data_start`] to get the file-absolute offset
/// inside the owned weight buffer.
#[derive(Debug, Clone)]
pub struct OwnedTensorInfo {
    /// Tensor name (e.g. `"blk.0.attn_q.weight"`).
    pub name: String,
    /// Per-dimension element counts (typically 1-4 entries).
    pub dims: Vec<u64>,
    /// GGML element-type tag (raw `u32`; well-known values in
    /// [`GgmlType`]).
    pub ggml_type: u32,
    /// Offset (in bytes) of this tensor's data, relative to the
    /// tensor-data section start.
    pub offset: u64,
}

/// W2 reference into the GPU weights pool. Returned by
/// [`crate::inference::gpu_slm::OperatorLibraryBackend::stage_tensor`]
/// and stored in [`LoadedSlm::gpu_tensor_map`] keyed by tensor name.
/// `gpu_va` is the GPU virtual address inside the cold channel's
/// weights pool (4 KB-aligned in practice — the kernel side uses 256-byte
/// alignment, but pool slots end up page-aligned because every slot
/// is multi-page); `size_bytes` matches the CPU-side tensor byte
/// count exactly so forward.rs's hybrid wrappers can shape-check.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct GpuTensorRef {
    pub gpu_va: u64,
    pub size_bytes: usize,
}

/// Per-slot record in the SLM registry. Exposed publicly only via
/// the closure-based [`with_loaded_slm`] accessor — the slot table
/// owns the value, callers borrow it under the registry lock.
pub struct LoadedSlm {
    name: String,
    info: ArchInfo,
    vocab_size: u32,
    /// On-disk size of the GGUF bytes used to load this model (for
    /// telemetry; not the resident memory size).
    source_bytes: u32,
    /// Total number of tensor descriptors in the GGUF — proxy for
    /// "complexity" the shell can surface to the user.
    tensor_count: u32,

    /// Owned copy of the entire GGUF byte buffer in PMM-allocated
    /// pages.
    ///
    /// Allocated directly via [`crate::kernel_ffi::alloc_pages`]
    /// rather than [`mm::alloc_weights`]. The Phase-3 model_mem
    /// allocator returns a fixed 2 MB single block regardless of
    /// the requested size — too small for production GGUFs
    /// (Qwen2.5-1.5B-Q4_K_M is ~1 GB). Multi-block model_mem
    /// allocation is tracked separately as a Phase-3 enhancement;
    /// the registry bypasses it via the PMM until that lands.
    ///
    /// Stored as `Option<NonNull<u8>>` so `unload_slm` can detect
    /// the "not yet allocated" state explicitly. The first
    /// [`Self::weight_data_len`] bytes are valid; the rest is
    /// padding up to the rounded page count.
    weight_pages: Option<core::ptr::NonNull<u8>>,
    /// Number of 4 KB pages held by [`Self::weight_pages`]. Required
    /// by [`crate::kernel_ffi::free_pages`] on unload.
    weight_pages_count: u32,
    /// Number of valid bytes inside [`Self::weight_pages`].
    weight_data_len: usize,
    /// True when [`Self::weight_pages`] belongs to someone else (the
    /// boot-delivered models, which stay reserved for the life of the
    /// boot): unloading drops the slot and leaves the pages alone.
    weight_borrowed: bool,

    /// Pre-built tokenizer for this model. Sessions reuse this via
    /// [`with_loaded_slm`] / [`LoadedSlm::tokenizer`] rather than
    /// reparsing the GGUF on every prompt.
    tokenizer: Option<Bbpe>,

    /// Cached tensor descriptors. Looking up a tensor by name during
    /// `forward_step` doesn't have to re-walk the GGUF.
    tensors: Vec<OwnedTensorInfo>,

    /// File-absolute offset where the tensor-data section begins in
    /// [`Self::weight_pages`]. Adding a tensor's relative `offset`
    /// gives the absolute byte address of that tensor's data.
    tensor_data_start: usize,

    /// W2: per-tensor GPU VA cache. Populated by `slm load` (W3) when
    /// a v8 channel handoff exposes a non-zero weights pool; empty
    /// otherwise. Forward.rs's hybrid wrappers (W4-W7) consult this
    /// map; on miss they fall through to the CPU path. Keys are
    /// owned `String`s because per-layer tensor names
    /// (`blk.<i>.attn_q.weight`) are constructed at runtime.
    /// `BTreeMap` rather than `HashMap` because the runtime crate
    /// has no allocator-friendly hash impl by default and the
    /// O(log n) lookup over ~250 tensors is negligible.
    gpu_tensor_map: BTreeMap<String, GpuTensorRef>,
}

impl LoadedSlm {
    /// The architecture metadata extracted at load time. The decoder
    /// caches a copy on the [`crate::slm::session::Session`]; this
    /// accessor is for consumers (tests, `slm info`) that need to
    /// read it through the registry.
    pub fn arch(&self) -> &ArchInfo {
        &self.info
    }

    /// Tokenizer associated with this loaded model. Always `Some`
    /// once [`load_slm`] has succeeded.
    pub fn tokenizer(&self) -> Option<&Bbpe> {
        self.tokenizer.as_ref()
    }

    /// Llama 3's RoPE frequency factors ([`ROPE_FREQS_TENSOR`]), `None`
    /// when the model has none (qwen2, Llama 2 shapes). Checked at load, so
    /// `Err` means the weight buffer is gone; callers then refuse to run.
    /// Every RoPE table built for this model passes these (#1431).
    pub fn rope_freq_factors(&self) -> Result<Option<Vec<f32>>, &'static str> {
        if self.tensor_info(ROPE_FREQS_TENSOR).is_none() {
            return Ok(None);
        }
        let (t, b) = self.tensor_info_and_bytes(ROPE_FREQS_TENSOR).ok_or("rope_freqs is outside the weights")?;
        rope_freq_factors_of(t.ggml_type, &t.dims, b, self.info.head_dim).map(Some)
    }

    /// The RoPE table for this model at `max_pos` positions: its pairing,
    /// base and frequency factors.
    pub fn rope_table(&self, max_pos: usize) -> Result<crate::inference::ops_transformer::RopeTable, &'static str> {
        use crate::inference::ops_transformer::{RopePairing, RopeTable};
        let f = self.rope_freq_factors()?;
        RopeTable::with_factors(
            self.info.head_dim as usize,
            max_pos,
            self.info.rope_freq_base,
            RopePairing::for_arch(self.info.architecture),
            f.as_deref(),
        )
        .ok_or(crate::slm::session::NO_ROPE_MEMORY)
    }

    /// Look up a tensor descriptor by name. Linear scan over the
    /// snapshot — fine for ~340 tensors per Qwen2.5-1.5B.
    pub fn tensor_info(&self, name: &str) -> Option<&OwnedTensorInfo> {
        self.tensors.iter().find(|t| t.name == name)
    }

    /// A tensor's descriptor to corrupt, for tests of what checks it.
    #[cfg(test)]
    pub fn tensor_info_mut_for_tests<'a>(slm: &'a mut LoadedSlm, name: &str) -> Option<&'a mut OwnedTensorInfo> {
        slm.tensors.iter_mut().find(|t| t.name == name)
    }

    /// All cached tensor descriptors in file order.
    pub fn tensors(&self) -> &[OwnedTensorInfo] {
        &self.tensors
    }

    /// Borrow this tensor's raw bytes from the owned weight buffer.
    /// Returns `None` if the tensor is missing, the slot's
    /// [`Self::weight_pages`] isn't backed (degenerate state), or
    /// the computed byte range falls outside the buffer.
    pub fn tensor_bytes(&self, name: &str) -> Option<&[u8]> {
        Some(self.tensor_info_and_bytes(name)?.1)
    }

    /// Look up a tensor's descriptor and its raw byte slice in a
    /// single pass over the tensor table. Callers that need both
    /// (the M5 forward pass dispatches on `info.ggml_type` and reads
    /// the bytes — see `crate::slm::forward::tensor_q` and
    /// `crate::slm::forward::layer_tensor_q`) save the second linear
    /// scan that `tensor_info(name)` followed by `tensor_bytes(name)`
    /// would otherwise pay — `~340 string compares × 7 tensors × 30
    /// layers` per token on Qwen2.5-1.5B.
    pub fn tensor_info_and_bytes(&self, name: &str) -> Option<(&OwnedTensorInfo, &[u8])> {
        let info = self.tensor_info(name)?;
        let n_elements = elements_of(&info.dims)?;
        let size = ggml_type_byte_size(info.ggml_type, n_elements)? as usize;
        let abs_start = self.tensor_data_start.checked_add(info.offset as usize)?;
        let abs_end = abs_start.checked_add(size)?;
        let bytes = self.weight_buffer()?;
        if abs_end > bytes.len() {
            return None;
        }
        // While the pager is on, its reads are the ones to record, and this
        // is something else (the RoPE factors, at session open).
        #[cfg(feature = "weight_pager")]
        if crate::slm::pager::active() {
            return Some((info, &bytes[abs_start..abs_end]));
        }
        #[cfg(feature = "weight_pager")]
        if crate::slm::access_trace::armed() {
            crate::slm::access_trace::set_model(self);
        }
        crate::slm::access_trace::record_weight(name, abs_start, size);
        Some((info, &bytes[abs_start..abs_end]))
    }

    /// Where a tensor is in the file (start, length) and its type, checked
    /// like [`Self::tensor_info_and_bytes`], without a read.
    #[cfg(feature = "weight_pager")]
    pub fn tensor_range(&self, name: &str) -> Option<(usize, usize, GgmlType)> {
        let info = self.tensor_info(name)?;
        let r = tensor_byte_range(info, self.tensor_data_start, self.weight_data_len)?;
        Some((r.start, r.len(), GgmlType(info.ggml_type)))
    }

    /// Borrow the full owned weight buffer (header + tensor data).
    /// Returns `None` only in the degenerate "load failed before slot
    /// insert" state.
    pub fn weight_bytes(&self) -> Option<&[u8]> {
        self.weight_buffer()
    }

    /// The weight buffer's base, with write access, for the one caller
    /// that changes weights in place: the real-model golden's deliberate
    /// mutation (`crate::slm::golden::real_golden_run`), which restores
    /// them before returning. Writing through it while any reader runs
    /// (a forward pass, a GPU program) is a data race.
    pub(crate) fn weight_base_for_mutation(&self) -> Option<core::ptr::NonNull<u8>> {
        self.weight_pages
    }

    /// Resident byte cost of this slot, including page-rounding
    /// padding. `slm status` aggregates this across slots so the
    /// shell can show a "real" memory footprint rather than just
    /// the on-disk source size — the bypass'd PMM allocation is
    /// not visible to `model pools` (M9 follow-up #N could
    /// surface it via the model-mem stats path too).
    pub fn bytes_resident(&self) -> usize {
        const PAGE_SIZE: usize = 4096;
        (self.weight_pages_count as usize).saturating_mul(PAGE_SIZE)
    }

    /// File-absolute offset where the tensor-data section begins.
    /// Useful for tests; callers usually prefer
    /// [`Self::tensor_bytes`].
    pub fn tensor_data_start(&self) -> usize {
        self.tensor_data_start
    }

    /// W2 read accessor for the GPU-tensor map. Returns an empty
    /// map until `slm load` (W3) populates it. Forward.rs hybrid
    /// wrappers call `.get(name)` and fall through to CPU on `None`.
    pub fn gpu_tensor_map(&self) -> &BTreeMap<String, GpuTensorRef> {
        &self.gpu_tensor_map
    }

    /// W2 mutating helper: record a freshly-staged tensor in the
    /// map. Caller is `slm load` (W3) once it has called the
    /// staging FFI and gotten a `GpuTensorRef` back. The model owns the
    /// staged tensor from here: an entry it replaces (a GGUF that names
    /// a tensor twice) goes back to the pool, and the rest do when the
    /// model is dropped.
    pub fn insert_gpu_tensor(&mut self, name: String, ref_: GpuTensorRef) {
        if let Some(old) = self.gpu_tensor_map.insert(name, ref_) {
            release_gpu_tensor(old);
        }
    }

    fn weight_buffer(&self) -> Option<&[u8]> {
        let ptr = self.weight_pages?;
        // SAFETY: the NonNull was returned by
        // `crate::kernel_ffi::alloc_pages(weight_pages_count)` and
        // lives until `unload_slm` frees it. The first
        // `weight_data_len` bytes were written by `load_slm` via
        // `copy_nonoverlapping` and remain valid + initialized for
        // the slot's lifetime (PMM pages are pinned — no swap, no
        // compaction). The slice is read-only and never mutated
        // through this view.
        let slice = unsafe {
            core::slice::from_raw_parts(ptr.as_ptr(), self.weight_data_len)
        };
        Some(slice)
    }
}

fn release_gpu_tensor(t: GpuTensorRef) {
    if !crate::inference::gpu_slm::OperatorLibraryBackend::release_tensor(t) {
        // SAFETY: a NUL-terminated literal. The dispatch lock is free again.
        // `unload_slm` and a refused load hold no registry lock here either;
        // the test-only callers (`reset_for_tests`, `with_loaded_slm_mut`)
        // hold SLM_LOCK, taken before the dispatch lock as in `forward_one`.
        unsafe { kernel_ffi::uart_puts(b"[slm] GPU weights pool refused a release\n\0".as_ptr()) };
    }
}

/// Gives the model's staged tensors back to the GPU weights pool (#1556),
/// however it goes: `slm unload`, or a load that staged them and then found
/// no free slot. The forward pass looks tensors up under the registry lock,
/// and a model is dropped only once it is out of the table, so nothing can
/// start a dispatch on them any more.
impl Drop for LoadedSlm {
    fn drop(&mut self) {
        for t in core::mem::take(&mut self.gpu_tensor_map).into_values() {
            release_gpu_tensor(t);
        }
    }
}

// SAFETY: `LoadedSlm` is reachable only through the SLOTS table
// guarded by SLM_LOCK. `weight_pages` is a raw pointer into PMM
// pages that are stable for the lifetime of the slot; the table
// guard guarantees no two CPUs read or mutate the same slot
// concurrently. Marking the type Send + Sync lets the static
// table compile in Rust 2024 edition without introducing the
// `*mut`-based race hazards those auto-traits normally guard
// against.
unsafe impl Send for LoadedSlm {}
unsafe impl Sync for LoadedSlm {}

/// Empty slot constant — usable in `static` initializers because
/// `Option::None` is `const`. A method form (`LoadedSlm::empty()`)
/// would require const-fn, which doesn't extend cleanly to `Option`
/// of a struct that owns a `String`.
const EMPTY_SLOT: Option<LoadedSlm> = None;

/// C-friendly view returned by [`get_info`]. Mirrors the layout the
/// `slm info <handle>` shell command expects.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct SlmModelInfoC {
    /// Null-padded ASCII architecture name (e.g. b"qwen2\0\0\0…").
    pub architecture: [u8; SLM_ARCH_LEN],
    /// Null-padded ASCII model name (whatever the caller passed to
    /// `rust_slm_load`).
    pub name: [u8; SLM_NAME_LEN],
    /// Decoder block (layer) count.
    pub block_count: u32,
    /// Hidden-state width.
    pub embedding_length: u32,
    /// Attention query head count.
    pub head_count: u32,
    /// Attention KV head count (== head_count for vanilla MHA).
    pub head_count_kv: u32,
    /// Per-head dimension (`embedding_length / head_count`).
    pub head_dim: u32,
    /// SwiGLU intermediate width.
    pub feed_forward_length: u32,
    /// Trained context length.
    pub context_length: u32,
    /// Tokenizer vocab size.
    pub vocab_size: u32,
    /// Number of tensor descriptors in the source GGUF.
    pub tensor_count: u32,
    /// On-disk size of the source GGUF in bytes (for telemetry).
    pub source_bytes: u32,
    /// RoPE base frequency.
    pub rope_freq_base: f32,
    /// RMSNorm epsilon the model runs with (#1468).
    pub rms_norm_eps: f32,
    /// 1 when `rms_norm_eps` came from the GGUF's
    /// `<arch>.attention.layer_norm_rms_epsilon`, 0 when it is the default.
    pub rms_norm_eps_from_file: u32,
}

// SAFETY: SlmModelInfoC is `#[repr(C)]` with only POD fields; the
// fixed-size byte arrays are standalone bytes (not pointers). It
// crosses the FFI boundary as a value type and never contains
// borrowed data.

// FFI size pin: paired with `_Static_assert(sizeof(SlmModelInfoC) ==
// 100, ...)` in `kernel/include/slm_ffi.h`. Field layout is 16 +
// 32 + 10×u32 + 2×f32 + u32 = 100 bytes; all naturally 4-byte aligned so no
// padding. Adding/reordering a field breaks the C side's struct
// reads; failing here at compile time surfaces the drift before
// anything links.
const _: () = assert!(core::mem::size_of::<SlmModelInfoC>() == 100);

// ---------------------------------------------------------------------------
// Slot table + spinlock
// ---------------------------------------------------------------------------

/// Task context only, `RtLock::lock_yielding` (#1104): `with_loaded_slm`
/// runs its closure (a forward pass, a GPU program setup) under it, and
/// load/unload allocate and free. Callers are shell verbs, the SLM runner
/// and sessions.
static SLM_LOCK: RtLock = RtLock::new("slm::registry");
static mut SLOTS: [Option<LoadedSlm>; SLM_MAX_SLOTS] = [EMPTY_SLOT; SLM_MAX_SLOTS];

/// The slot the lock's holder is changing, plus one; 0 while it only reads.
/// If the holder is killed there, the slot may be half written (#1641).
static WRITING: AtomicUsize = AtomicUsize::new(0);

/// Marks slot `index` as being changed while it lives. Lock held.
struct SlotWrite;

impl SlotWrite {
    fn new(index: usize) -> Self {
        WRITING.store(index + 1, Ordering::Relaxed);
        // The holder is stopped on its own CPU, between two instructions, and
        // `recover_killed_holder` reads this only after the holder is off
        // it: the compiler's order is all that matters here.
        compiler_fence(Ordering::SeqCst);
        SlotWrite
    }
}

impl Drop for SlotWrite {
    fn drop(&mut self) {
        compiler_fence(Ordering::SeqCst);
        WRITING.store(0, Ordering::Relaxed);
    }
}

/// Take the registry lock. A holder that was killed (a forward step holds the
/// lock, and `task_kill` runs no destructor) is cleaned up after first, or
/// this would wait for ever.
fn lock_registry() -> RtGuard<'static> {
    recover_killed_holder();
    SLM_LOCK.lock_yielding()
}

/// Release the registry lock if the task that held it was killed (#1641).
/// Returns whether it did. Most holders only read, so the table is whole; a
/// slot that was being written is emptied, and what it held is lost.
/// Never waits.
pub fn recover_killed_holder() -> bool {
    let Some(guard) = SLM_LOCK.take_over_gone() else {
        return false;
    };
    let writing = WRITING.load(Ordering::Relaxed);
    if writing != 0 {
        // SAFETY: lock held (`guard`), index from SlotWrite. `write` drops
        // nothing: the old bytes may not be a whole LoadedSlm.
        unsafe {
            let slot = core::ptr::addr_of_mut!(SLOTS).cast::<Option<LoadedSlm>>().add(writing - 1);
            core::ptr::write(slot, None);
        }
        // Only now: this task can be killed here too, and the next one to
        // take the lock over must then empty the slot again.
        compiler_fence(Ordering::SeqCst);
        WRITING.store(0, Ordering::Relaxed);
    }
    #[cfg(feature = "weight_pager")]
    crate::slm::pager::holder_was_killed();
    drop(guard);
    true
}

/// Run `f` on the whole table and each slot's load number, under the registry
/// lock. Same rule as [`with_loaded_slm`]: `f` must not come back here.
#[cfg(feature = "weight_pager")]
pub(crate) fn with_slots<R>(f: impl FnOnce(&[Option<LoadedSlm>; SLM_MAX_SLOTS], &[u64; SLM_MAX_SLOTS]) -> R) -> R {
    let _g = lock_registry();
    // SAFETY: lock held for the duration of `f`.
    unsafe { f(&*core::ptr::addr_of!(SLOTS), &*core::ptr::addr_of!(SLOT_LOAD_SEQ)) }
}

/// The slot that holds `slm`, and its load number. Call only from inside
/// [`with_loaded_slm`]'s closure, as [`pin_for_gpu`]. `None` for a test's own
/// model.
#[cfg(feature = "weight_pager")]
pub(crate) fn slot_of(slm: &LoadedSlm) -> Option<(usize, u64)> {
    // SAFETY: the caller is inside with_loaded_slm, so the lock is held.
    let (slots, seqs) = unsafe { (&*core::ptr::addr_of!(SLOTS), &*core::ptr::addr_of!(SLOT_LOAD_SEQ)) };
    let index = slots.iter().position(|e| e.as_ref().is_some_and(|e| core::ptr::eq(e, slm)))?;
    Some((index, seqs[index]))
}

/// Test-only: take the lock and never release it, as a task killed in a
/// forward pass on slot `index`.
#[cfg(all(test, feature = "weight_pager"))]
pub(crate) fn hold_lock_for_kill_test(index: usize) -> &'static LoadedSlm {
    core::mem::forget(lock_registry());
    // SAFETY: lock held, until the test kills this task.
    unsafe { (*core::ptr::addr_of!(SLOTS))[index].as_ref().unwrap() }
}

/// Test-only: free the registry lock if the task of a killed prompt died
/// holding it (#1636). Returns whether it was held. Call it only once that
/// task is gone, with no other registry user running.
#[cfg(feature = "boot_test_hooks")]
pub fn abandon_lock_for_test() -> bool {
    let held = SLM_LOCK.is_locked();
    if held {
        // SAFETY: the caller says the only possible holder never runs again.
        unsafe { SLM_LOCK.force_unlock_for_test() };
    }
    held
}

/// When each occupied slot was filled, counting loads since boot from 1.
/// Tells "most recently loaded" apart from "highest slot", and a reloaded
/// slot from the model that used to be there. Guarded by the slot lock.
static mut SLOT_LOAD_SEQ: [u64; SLM_MAX_SLOTS] = [0; SLM_MAX_SLOTS];
static mut NEXT_LOAD_SEQ: u64 = 1;

/// GPU programs mapping each slot's weights. A program maps the weight
/// pages into the GPU VM for as long as it lives, including in an idle
/// session, so `unload_slm` refuses while this is nonzero: freeing them
/// would leave the GPU reading reused pages. Atomic so [`GpuPin`] can drop
/// without the slot lock (a program may be dropped anywhere).
static GPU_PINS: [AtomicU32; SLM_MAX_SLOTS] = [const { AtomicU32::new(0) }; SLM_MAX_SLOTS];

/// Holds a slot's weights against [`unload_slm`] while a GPU program maps
/// them. Dropping it releases the hold.
pub struct GpuPin(usize);

impl Drop for GpuPin {
    fn drop(&mut self) {
        GPU_PINS[self.0].fetch_sub(1, Ordering::AcqRel);
    }
}

/// Pin the slot that holds `slm`. Call only from inside
/// [`with_loaded_slm`]'s closure, which holds the slot lock this reads
/// under. `None` if `slm` isn't a registry slot (a test's own model).
pub fn pin_for_gpu(slm: &LoadedSlm) -> Option<GpuPin> {
    // SAFETY: the caller is inside with_loaded_slm, so the slot lock is
    // held and SLOTS can't change; only addresses are compared.
    let slots = unsafe { &*core::ptr::addr_of!(SLOTS) };
    let index = slots.iter().position(|e| e.as_ref().is_some_and(|e| core::ptr::eq(e, slm)))?;
    GPU_PINS[index].fetch_add(1, Ordering::AcqRel);
    Some(GpuPin(index))
}

/// Whether some task holds the slot lock, for tests that check nothing
/// waits under it.
#[cfg(test)]
pub fn lock_held_for_tests() -> bool {
    SLM_LOCK.is_locked()
}

/// Whether a GPU program still maps slot `index`'s weights.
pub fn gpu_pinned(index: usize) -> bool {
    index < SLM_MAX_SLOTS && GPU_PINS[index].load(Ordering::Acquire) != 0
}

extern "C" {
    /// `kernel/gpu/slm_prog.c`: 1 while a GPU program session maps any
    /// byte of `[cpu, cpu + bytes)`, a closed one whose close was deferred
    /// included. Takes no lock.
    fn slm_prog_weights_mapped(cpu: *const u8, bytes: u64) -> i32;
}

/// Whether the GPU VM still maps `e`'s weights although no [`GpuPin`]
/// holds them (#1159). A close that finds the GPU program lock held
/// elsewhere (another session's step timeout, an operator-library VM
/// writer) is finished by that holder later; the program and its pin are
/// gone by then, but its PTEs are not. Unload waits for those too.
fn gpu_still_maps(e: &LoadedSlm) -> bool {
    let Some(p) = e.weight_pages else { return false };
    let bytes = (e.weight_pages_count as u64).saturating_mul(4096);
    // SAFETY: the kernel only compares the address range with its session
    // table; it takes no lock and dereferences nothing.
    unsafe { slm_prog_weights_mapped(p.as_ptr(), bytes) != 0 }
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

/// Most characters of a GGUF's `tokenizer.ggml.pre` a refusal prints: the
/// GGUF parser accepts strings up to 16 MiB, and a malformed file must not
/// push that through the UART.
const PRE_NAME_PRINT_MAX: usize = 64;

/// The named reason a load refuses a tokenizer for (#1486), or `None` when
/// the error is not about the pre-tokenizer. `name` is the GGUF's
/// `tokenizer.ggml.pre` (None when absent or not a string); it is cut to
/// [`PRE_NAME_PRINT_MAX`] characters.
fn pre_tokenizer_refusal(e: &TokenizerError, name: Option<&str>) -> Option<String> {
    match e {
        TokenizerError::MissingPreTokenizer => Some(String::from(
            "the GGUF names no tokenizer.ggml.pre; refusing to guess its pre-tokenizer",
        )),
        TokenizerError::UnknownPreTokenizer => {
            let name = name.unwrap_or("<not a string>");
            let cut: String = name.chars().take(PRE_NAME_PRINT_MAX).collect();
            let more = if cut.len() < name.len() { "..." } else { "" };
            Some(alloc::format!(
                "tokenizer.ggml.pre {cut:?}{more} is not a pre-tokenizer SLM-OS implements \
                 (llama-bpe and its llama.cpp aliases, qwen2 and its aliases, smollm); \
                 refusing to guess its split"
            ))
        }
        _ => None,
    }
}

/// Parse + validate a GGUF byte slice and emit the metadata pieces
/// that go into a [`LoadedSlm`]. Both load entry points
/// ([`load_slm`] copying-in and [`load_slm_take_pages`]
/// taking-ownership) share the same parse/validate/tokenize/
/// snapshot pipeline; this helper is the single place where it lives
/// so a future quant or arch addition only has one site to update.
///
/// `tag` is included in the UART error logs so a failure in the
/// take-pages path is distinguishable from a failure in the copy
/// path during post-mortem. Typed as `&CStr` (not `&[u8]`) so the
/// type system enforces the NUL-termination that the `uart_puts`
/// FFI relies on — no implicit per-call-site invariant for future
/// callers to break.
/// Llama 3's RoPE frequency factors (`llama3` rope scaling): one F32 per
/// rotated pair, which divides that pair's angle (#1431).
pub const ROPE_FREQS_TENSOR: &str = "rope_freqs.weight";

/// The frequency factors a tensor holds, checked: F32, one dimension of
/// `head_dim / 2`, every factor finite and positive. `Err` names what is
/// wrong; a model with such a tensor is refused at load, never run with a
/// guessed table.
pub fn rope_freq_factors_of(ggml_type: u32, dims: &[u64], bytes: &[u8], head_dim: u32) -> Result<Vec<f32>, &'static str> {
    let n = (head_dim / 2) as usize;
    if ggml_type != GgmlType::F32.0 {
        return Err("rope_freqs is not F32");
    }
    if dims.len() != 1 || dims[0] != n as u64 || bytes.len() != n * 4 {
        return Err("rope_freqs is not one factor per rotated pair");
    }
    let f: Vec<f32> = bytes.chunks_exact(4).map(|c| f32::from_le_bytes([c[0], c[1], c[2], c[3]])).collect();
    if f.iter().any(|&x| !x.is_finite() || x <= 0.0) {
        return Err("rope_freqs has a factor that is not finite and positive");
    }
    Ok(f)
}

struct ParsedGguf {
    info: ArchInfo,
    vocab_size: u32,
    tensor_count: u32,
    source_bytes: u32,
    tokenizer: Bbpe,
    tensors: Vec<OwnedTensorInfo>,
    tensor_data_start: usize,
}

fn parse_gguf_for_registry(
    data: &[u8],
    tag: &core::ffi::CStr,
) -> Result<ParsedGguf, LoadError> {
    if data.len() > MAX_PLAUSIBLE_GGUF_BYTES {
        // Reject implausibly large GGUFs early. Matches the M7 shell
        // cap; also stops a u32 source_bytes overflow path with one
        // clear error code instead of two paths.
        return Err(LoadError::ModelTooLarge);
    }

    let gguf = Gguf::parse(data).map_err(map_gguf_err)?;
    let info = gguf.validate_for_inference().map_err(map_gguf_err)?;
    if let Some(t) = gguf.tensor(ROPE_FREQS_TENSOR) {
        let bytes = gguf.tensor_data(t).unwrap_or(&[]);
        if let Err(why) = rope_freq_factors_of(t.ggml_type.0, &t.dims, bytes, info.head_dim) {
            let mut m = alloc::format!("[slm] gguf parse: {why}");
            m.push('\0');
            crate::log::log_error(m.as_bytes());
            return Err(LoadError::CorruptedData);
        }
    }
    let vocab_size = vocab_size_of(&gguf).inspect_err(|_| {
        // Emit the tag at runtime so the same helper produces
        // distinguishable log lines for `load` vs `take_pages` paths.
        // SAFETY: each `uart_puts` call gets a NUL-terminated C
        // string. `tag.as_ptr()` is guaranteed NUL-terminated by
        // the `&CStr` type; the byte-string literals end in `\0`.
        unsafe {
            kernel_ffi::uart_puts(b"[slm] \0".as_ptr());
            kernel_ffi::uart_puts(tag.as_ptr() as *const u8);
            kernel_ffi::uart_puts(
                b": vocab_size_of failed (CorruptedData)\n\0".as_ptr(),
            );
        }
    })?;
    let tensor_count = u32::try_from(gguf.tensor_count())
        .map_err(|_| LoadError::CorruptedData)?;
    // `data.len()` is already bounded above by `MAX_PLAUSIBLE_GGUF_BYTES`
    // (2 GiB — see the const above for why), so the u32 cast is
    // provably loss-free. Earlier revisions had a saturating fallback
    // for > 4 GiB inputs; the M5.3.1 review pointed out it was dead
    // code, and the M5.3.3 cap-tighten makes it doubly so.
    let source_bytes = data.len() as u32;

    // Build the tokenizer up-front. If this fails the GGUF lacked a
    // tokens/merges array — surface as CorruptedData rather than a
    // separate variant, mirroring the existing GgufError mapping.
    let tokenizer = Bbpe::from_gguf(&gguf).map_err(|e| {
        // A split SLM-OS does not implement is refused by name, not
        // guessed (#1486): the model would get ids it never saw. Printed
        // with uart_puts like the other load failures, so the reason shows
        // at every log level.
        if let Some(why) = pre_tokenizer_refusal(&e, pre_tokenizer_name(&gguf)) {
            let mut m = alloc::format!(": {why} (#1486)\n");
            m.push('\0');
            // SAFETY: each `uart_puts` call gets a NUL-terminated C
            // string: the literal, `tag` (a `CStr`) and `m` (pushed above).
            unsafe {
                kernel_ffi::uart_puts(b"[slm] \0".as_ptr());
                kernel_ffi::uart_puts(tag.as_ptr() as *const u8);
                kernel_ffi::uart_puts(m.as_ptr());
            }
            return LoadError::InvalidFormat;
        }
        if e == TokenizerError::OutOfMemory {
            // SAFETY: as above, NUL-terminated strings.
            unsafe {
                kernel_ffi::uart_puts(b"[slm] \0".as_ptr());
                kernel_ffi::uart_puts(tag.as_ptr() as *const u8);
                kernel_ffi::uart_puts(b": not enough memory for the tokenizer\n\0".as_ptr());
            }
            return LoadError::AllocFailed;
        }
        // SAFETY: same as the vocab_size_of error block above.
        unsafe {
            kernel_ffi::uart_puts(b"[slm] \0".as_ptr());
            kernel_ffi::uart_puts(tag.as_ptr() as *const u8);
            kernel_ffi::uart_puts(
                b": Bbpe::from_gguf failed (CorruptedData)\n\0".as_ptr(),
            );
        }
        LoadError::CorruptedData
    })?;

    // Snapshot tensor descriptors with owned `String` names so the
    // GGUF-borrowed `'a` lifetime can be dropped after this function.
    let tensor_data_start = gguf.tensor_data_start();
    let mut tensors: Vec<OwnedTensorInfo> = Vec::with_capacity(gguf.tensors().len());
    for t in gguf.tensors() {
        tensors.push(OwnedTensorInfo {
            name: String::from(t.name),
            dims: t.dims.clone(),
            ggml_type: t.ggml_type.0,
            offset: t.offset,
        });
    }
    // Drop the borrowed parser before returning so the caller's
    // source slice is no longer aliased.
    drop(gguf);

    Ok(ParsedGguf {
        info,
        vocab_size,
        tensor_count,
        source_bytes,
        tokenizer,
        tensors,
        tensor_data_start,
    })
}

/// Attempt to load a GGUF buffer into the SLM registry. On success
/// returns the slot index; on error a typed [`LoadError`].
///
/// M5.3.1 owns the source bytes in the weight pool, builds the
/// [`Bbpe`] tokenizer, and snapshots tensor descriptors so the
/// caller can drop `data` immediately after this call returns.
///
/// `name` is a UTF-8 byte slice (not null-terminated) used for
/// display in `slm list` / `slm info`. It's clamped to
/// [`SLM_NAME_LEN`] - 1 bytes; truncation is silent and recorded as
/// a UART warning.
pub fn load_slm(name: &[u8], data: &[u8]) -> Result<usize, LoadError> {
    let parsed = parse_gguf_for_registry(data, c"load")?;
    #[cfg(feature = "boot_test_hooks")]
    crate::kill_hold::wait(crate::kill_hold::LOAD);
    // Killed meanwhile (#1641): the task ends as soon as this returns, so
    // nobody sees which error it was.
    if kernel_ffi::kill_requested() {
        return Err(LoadError::AllocFailed);
    }

    // Allocate the GGUF buffer directly from the PMM. The Phase-3
    // `mm::alloc_weights` is single-block-only (fixed 2 MB) and
    // would silently truncate any real-sized GGUF. Bypassing it via
    // `kernel_ffi::alloc_pages` gives us the buddy allocator's full
    // ceiling (order 18 = 1 GiB on Jetson) — enough for
    // Qwen2.5-1.5B-Q4_K_M (~1 GB). The model_mem multi-block
    // allocator is tracked separately; the SLM registry doesn't
    // currently use any of model_mem's higher-level features
    // (refcounting, eviction, eviction metadata) for SLM slots, so
    // the bypass is functionally equivalent today.
    const PAGE_SIZE: usize = 4096;
    let pages = data
        .len()
        .checked_add(PAGE_SIZE - 1)
        .map(|n| n / PAGE_SIZE)
        .ok_or(LoadError::AllocFailed)?;
    let pages_u32 = u32::try_from(pages).map_err(|_| LoadError::ModelTooLarge)?;
    let weight_ptr = match kernel_ffi::alloc_pages(pages) {
        Ok(p) => p,
        Err(_) => {
            // The buddy allocator failed (out of memory or no
            // contiguous run at the requested order). The cap above
            // catches the order-overflow case; this branch covers
            // genuine pressure / fragmentation.
            unsafe {
                kernel_ffi::uart_puts(
                    b"[slm] alloc_pages refused: PMM has no contiguous run for this GGUF\n\0"
                        .as_ptr(),
                );
            }
            return Err(LoadError::AllocFailed);
        }
    };

    // Copy `data` into the owned pages. Once this returns the
    // caller can drop the source buffer; everything the registry
    // and decoder touch lives inside the PMM allocation from here.
    //
    // SAFETY: `weight_ptr` was just returned by `alloc_pages(pages)`
    // which guarantees `pages * PAGE_SIZE >= data.len()` writable
    // bytes (rounded up). Source and destination cannot overlap
    // (PMM pages vs. caller's heap-side input). `data` is
    // initialized for `data.len()` bytes per the caller's contract.
    unsafe {
        core::ptr::copy_nonoverlapping(data.as_ptr(), weight_ptr.as_ptr(), data.len());
    }

    let mut entry = LoadedSlm {
        name: clamp_name(name),
        info: parsed.info,
        vocab_size: parsed.vocab_size,
        source_bytes: parsed.source_bytes,
        tensor_count: parsed.tensor_count,
        weight_pages: Some(weight_ptr),
        weight_pages_count: pages_u32,
        weight_data_len: data.len(),
        weight_borrowed: false,
        tokenizer: Some(parsed.tokenizer),
        tensors: parsed.tensors,
        tensor_data_start: parsed.tensor_data_start,
        gpu_tensor_map: BTreeMap::new(),
    };

    /* W3: stage every supported tensor into the GPU weights pool.
     * Failures are non-fatal — `OperatorLibraryBackend::stage_tensor`
     * returns `Err(NotAvailable)` when there is no weights pool (no
     * cold channel), the pool is full, or the staging backend
     * itself is unavailable. In all those cases the tensor stays out
     * of `gpu_tensor_map` and forward.rs's hybrid wrappers (W4-W7)
     * fall through to the CPU path on lookup miss.
     *
     * SAFETY: `weight_ptr` was just returned by `alloc_pages(pages)`
     * and `data.len()` bytes were just `copy_nonoverlapping`'d into
     * it. The slice lives until `unload_slm` frees the pages — well
     * past the end of this function. */
    populate_gpu_tensor_map(&mut entry, weight_ptr, data.len());

    match insert_entry(entry) {
        Ok(idx) => Ok(idx),
        Err(e) => {
            // Insert failed (registry full); release the PMM pages
            // we just took so we don't leak the allocation.
            // SAFETY: `weight_ptr` was returned by `alloc_pages(pages)`;
            // free with the same page count. The bytes haven't been
            // exposed to any other reader yet (the slot was never
            // inserted), so no aliasing concerns.
            unsafe {
                kernel_ffi::free_pages(weight_ptr, pages);
            }
            Err(e)
        }
    }
}

/// Like [`load_slm`], but takes ownership of a caller-supplied PMM
/// allocation instead of allocating a fresh weight buffer and
/// copying. Used by `slm xload` (the streaming load path) where the
/// caller has already allocated PMM pages large enough to hold the
/// GGUF and streamed bytes directly into them — copying into a second
/// 1 GB buddy block isn't possible on systems where the buddy
/// allocator can only produce one such block at a time.
///
/// `weight_ptr` MUST be a `kernel_ffi::alloc_pages(pages)` allocation
/// containing `data_len` bytes of valid GGUF data. On success the
/// registry takes ownership of the allocation and the caller MUST
/// NOT free it (`unload_slm` will). On error the caller MUST free it
/// itself — this function does NOT free the input on the error path,
/// because the caller still has valid `weight_ptr` and may want to
/// retry or report an error before releasing it.
///
/// Safety mirrors [`load_slm`]'s expectations on the input bytes: the
/// caller must guarantee `weight_ptr` points to `data_len` initialized
/// bytes that remain valid for the duration of this call.
pub fn load_slm_take_pages(
    name: &[u8],
    weight_ptr: core::ptr::NonNull<u8>,
    pages: usize,
    data_len: usize,
) -> Result<usize, LoadError> {
    adopt_pages(name, weight_ptr, pages, data_len, false)
}

/// Like [`load_slm_take_pages`], but the registry only borrows the
/// pages: neither an error here nor [`unload_slm`] frees them. Used for
/// models the EFI stub read into reserved boot memory (`slm load
/// /boot/models/...`, docs/adr/0002-uefi-model-delivery.md); there is no
/// copy, so peak memory is the file size, and the same pages can be
/// loaded again after an unload.
///
/// The caller must guarantee that the `data_len` initialized bytes at
/// `weight_ptr` stay valid and unmodified for as long as the slot lives.
pub fn load_slm_borrow_pages(
    name: &[u8],
    weight_ptr: core::ptr::NonNull<u8>,
    pages: usize,
    data_len: usize,
) -> Result<usize, LoadError> {
    adopt_pages(name, weight_ptr, pages, data_len, true)
}

fn adopt_pages(
    name: &[u8],
    weight_ptr: core::ptr::NonNull<u8>,
    pages: usize,
    data_len: usize,
    borrowed: bool,
) -> Result<usize, LoadError> {
    let pages_u32 = u32::try_from(pages).map_err(|_| LoadError::ModelTooLarge)?;

    // SAFETY: The caller's contract requires `weight_ptr` to point to
    // `data_len` initialized bytes living inside a `pages * 4096`-byte
    // PMM allocation that they have not freed and will not free for
    // the duration of this call.
    let data: &[u8] = unsafe { core::slice::from_raw_parts(weight_ptr.as_ptr(), data_len) };

    let parsed = parse_gguf_for_registry(data, c"take_pages")?;

    let mut entry = LoadedSlm {
        name: clamp_name(name),
        info: parsed.info,
        vocab_size: parsed.vocab_size,
        source_bytes: parsed.source_bytes,
        tensor_count: parsed.tensor_count,
        weight_pages: Some(weight_ptr),
        weight_pages_count: pages_u32,
        weight_data_len: data_len,
        weight_borrowed: borrowed,
        tokenizer: Some(parsed.tokenizer),
        tensors: parsed.tensors,
        tensor_data_start: parsed.tensor_data_start,
        gpu_tensor_map: BTreeMap::new(),
    };
    /* W3: same staging pass as load_slm — see the comment there. */
    populate_gpu_tensor_map(&mut entry, weight_ptr, data_len);
    insert_entry(entry)
}

/// How long [`unload_slm`] waits for the workers of a terminated prompt. They
/// need the rest of one chunk, microseconds to milliseconds, and their CPU.
const DEAD_OP_WAIT_MS: u32 = 2000;

/// Free the slot at `index`. Returns `LoadError::InvalidFormat` if
/// the slot is empty or the index is out of range, and `LoadError::InUse`
/// while a session on it is checked out ([`session::model_busy`]), a GPU
/// program (even an idle session's) maps its weights, or a closed program's
/// deferred close has not yet removed its mappings. An idle session without
/// a program doesn't keep the model: its [`ModelRef`] goes stale (#1159).
///
/// [`session::model_busy`]: crate::slm::session::model_busy
pub fn unload_slm(index: usize) -> Result<(), LoadError> {
    if index >= SLM_MAX_SLOTS {
        return Err(LoadError::InvalidFormat);
    }
    // Take the slot out under the lock so the page free runs
    // without the registry lock held. Pins are taken under the same
    // lock, so none can appear between the check and the take, and a
    // program can only map these weights while it holds a pin: once
    // the kernel says no session maps them, none will.
    let taken = {
        let _g = lock_registry();
        // Under the registry lock (#1865): a prompt checks its session out
        // first and looks its model up after, so either it is seen here, or
        // its lookup waits for this lock and finds the model gone. Lock
        // order: registry, then session table; never the other way round.
        if crate::slm::session::model_busy(index as u32) || gpu_pinned(index) {
            return Err(LoadError::InUse);
        }
        // SAFETY: lock held — exclusive access to SLOTS.
        let slot = unsafe { &mut *core::ptr::addr_of_mut!(SLOTS) };
        // After the pin check: a pin is dropped only after its program's
        // close returned, deferred or not (#1159).
        if slot[index].as_ref().is_some_and(gpu_still_maps) {
            return Err(LoadError::InUse);
        }
        let _w = SlotWrite::new(index);
        #[cfg(feature = "boot_test_hooks")]
        crate::kill_hold::wait(crate::kill_hold::UNLOAD);
        #[cfg(feature = "weight_pager")]
        crate::slm::pager::forget_model(index);
        slot[index].take()
    };
    let entry = match taken {
        Some(e) => e,
        None => return Err(LoadError::InvalidFormat),
    };
    if entry.weight_borrowed {
        return Ok(());
    }
    if let Some(ptr) = entry.weight_pages {
        // A forward step holds the registry lock from start to end, so no
        // live task is in one on this model. A prompt that was killed by
        // force in one (#1641) may have left workers that still read these
        // pages (#1170), and `lock_registry` above has taken the lock back
        // from it. The wait only decides to keep the pages, never to free
        // them.
        if !par::stop_dead_op(DEAD_OP_WAIT_MS) {
            kernel_ffi::print(
                b"[WARN] slm unload: a worker of a terminated prompt still reads the model; \
its memory is kept until a reboot (#1170)\n\0",
            );
            return Ok(());
        }
        // SAFETY: `ptr` was returned by `alloc_pages(weight_pages_count)`
        // in `load_slm` and has not been freed since. The slot was
        // taken out of the table above, so no concurrent reader can
        // observe the now-stale pointer, and no worker is left in a loop
        // that was given it.
        unsafe {
            kernel_ffi::free_pages(ptr, entry.weight_pages_count as usize);
        }
    }
    Ok(())
}

/// Return a C-layout snapshot of the slot at `index`, or `None` if
/// the slot is empty.
pub fn get_info(index: usize) -> Option<SlmModelInfoC> {
    if index >= SLM_MAX_SLOTS {
        return None;
    }
    let _g = lock_registry();
    // SAFETY: lock held — exclusive access to SLOTS.
    let slot = unsafe { &*core::ptr::addr_of!(SLOTS) };
    let entry = slot[index].as_ref()?;
    Some(slm_info_to_c(entry))
}

/// Run a closure with read access to a loaded SLM's owned state.
/// Returns `None` if the slot is empty or `index` is out of range.
///
/// The registry lock is held for the duration of `f`, so the closure
/// must not re-enter the registry (would deadlock). The closure may
/// return any value; typical use is to look up the tokenizer or a
/// tensor by name and copy out the result.
pub fn with_loaded_slm<F, R>(index: usize, f: F) -> Option<R>
where
    F: FnOnce(&LoadedSlm) -> R,
{
    with_slot(index, None, f)
}

/// [`with_loaded_slm`], and with `load_seq` only if the slot still holds the
/// model of that load, checked under the lock `f` runs under.
fn with_slot<F, R>(index: usize, load_seq: Option<u64>, f: F) -> Option<R>
where
    F: FnOnce(&LoadedSlm) -> R,
{
    if index >= SLM_MAX_SLOTS {
        return None;
    }
    let _g = lock_registry();
    #[cfg(feature = "boot_test_hooks")]
    crate::kill_hold::wait(crate::kill_hold::REGISTRY);
    // SAFETY: lock held — exclusive access to SLOTS for the
    // duration of `f`.
    let slot = unsafe { &*core::ptr::addr_of!(SLOTS) };
    let entry = slot[index].as_ref()?;
    // SAFETY: lock held.
    if load_seq.is_some_and(|want| want != unsafe { SLOT_LOAD_SEQ[index] }) {
        return None;
    }
    Some(f(entry))
}

/// One load of a model: its slot and that load's sequence number. A slot
/// index alone names whatever is loaded there now; this stops matching once
/// the model is unloaded, also when another one takes the slot (#1159).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ModelRef {
    index: u32,
    load_seq: u64,
}

impl ModelRef {
    /// The model loaded in slot `index` now, `None` if there is none.
    pub fn of(index: u32) -> Option<Self> {
        load_seq(index as usize).map(|load_seq| Self { index, load_seq })
    }

    /// Its registry slot, for display and for [`unload_slm`]'s busy check.
    /// Not a way to reach the model: that is [`Self::with`].
    pub fn index(self) -> u32 {
        self.index
    }

    /// [`with_loaded_slm`] on this load of the model only: `None` once it
    /// was unloaded, whatever the slot holds now.
    pub fn with<F, R>(self, f: F) -> Option<R>
    where
        F: FnOnce(&LoadedSlm) -> R,
    {
        with_slot(self.index as usize, Some(self.load_seq), f)
    }

    /// Whether the model is still loaded.
    pub fn is_loaded(self) -> bool {
        load_seq(self.index as usize) == Some(self.load_seq)
    }
}

/// Mutable variant of [`with_loaded_slm`] for callers that need to
/// update slot state (W3's GPU-tensor staging populates
/// `gpu_tensor_map` this way). Same locking + non-reentrancy
/// requirements; the closure must not re-enter the registry.
pub fn with_loaded_slm_mut<F, R>(index: usize, f: F) -> Option<R>
where
    F: FnOnce(&mut LoadedSlm) -> R,
{
    if index >= SLM_MAX_SLOTS {
        return None;
    }
    let _g = lock_registry();
    let _w = SlotWrite::new(index);
    // SAFETY: lock held — exclusive access to SLOTS for the
    // duration of `f`.
    let slot = unsafe { &mut *core::ptr::addr_of_mut!(SLOTS) };
    let entry = slot[index].as_mut()?;
    Some(f(entry))
}

/// Load sequence number of the model in slot `index`, `None` if it is empty.
pub fn load_seq(index: usize) -> Option<u64> {
    if index >= SLM_MAX_SLOTS {
        return None;
    }
    let _g = lock_registry();
    // SAFETY: lock held.
    let slot = unsafe { &*core::ptr::addr_of!(SLOTS) };
    slot[index].as_ref()?;
    // SAFETY: lock held.
    Some(unsafe { SLOT_LOAD_SEQ[index] })
}

/// The occupied slot loaded last, with its load sequence number.
pub fn latest_loaded() -> Option<(usize, u64)> {
    let _g = lock_registry();
    // SAFETY: lock held.
    let slot = unsafe { &*core::ptr::addr_of!(SLOTS) };
    let mut best = None;
    for (i, s) in slot.iter().enumerate() {
        if s.is_some() {
            // SAFETY: lock held.
            let seq = unsafe { SLOT_LOAD_SEQ[i] };
            if best.map_or(true, |(_, b)| seq > b) {
                best = Some((i, seq));
            }
        }
    }
    best
}

/// Number of currently-occupied slots.
pub fn count() -> usize {
    let _g = lock_registry();
    // SAFETY: lock held.
    let slot = unsafe { &*core::ptr::addr_of!(SLOTS) };
    slot.iter().filter(|s| s.is_some()).count()
}

#[cfg(test)]
pub(crate) fn reset_for_tests() {
    // First, free any pool blocks held by occupied slots so we don't
    // leak weight-pool capacity across tests.
    {
        let _g = SLM_LOCK.lock_yielding();
        // SAFETY: lock held; only used in cfg(test).
        let slot = unsafe { &mut *core::ptr::addr_of_mut!(SLOTS) };
        for s in slot.iter_mut() {
            if let Some(entry) = s.take() {
                if entry.weight_borrowed {
                    continue;
                }
                if let Some(ptr) = entry.weight_pages {
                    // SAFETY: ptr came from `alloc_pages(count)` in
                    // `load_slm`. The slot was just taken out of the
                    // table so nobody else holds the pointer.
                    unsafe {
                        kernel_ffi::free_pages(
                            ptr,
                            entry.weight_pages_count as usize,
                        );
                    }
                }
            }
        }
    }
}

/// Lazy one-shot init of the host-side weight pool. Tests call this
/// before [`load_slm`] because the pool requires
/// [`crate::mm::model_mem_init`] before any `alloc_weights` call.
/// The host `slm_alloc_pages` stub in `lib.rs::test_ffi_stubs`
/// services the underlying page request via `std::alloc`.
#[cfg(test)]
pub(crate) fn ensure_mm_initialized_for_tests() {
    // One shared once-guard for every host test that loads a model
    // (the ONNX engine tests use it too).
    crate::mm::model_mem::ensure_pools_for_tests();
}

// ---------------------------------------------------------------------------
// Internals
// ---------------------------------------------------------------------------

fn insert_entry(entry: LoadedSlm) -> Result<usize, LoadError> {
    let _g = lock_registry();
    // SAFETY: lock held.
    let slot = unsafe { &mut *core::ptr::addr_of_mut!(SLOTS) };
    for (i, s) in slot.iter_mut().enumerate() {
        if s.is_none() {
            let _w = SlotWrite::new(i);
            *s = Some(entry);
            // SAFETY: lock held.
            unsafe {
                SLOT_LOAD_SEQ[i] = NEXT_LOAD_SEQ;
                NEXT_LOAD_SEQ += 1;
            }
            return Ok(i);
        }
    }
    // TODO(M5): replace with `LoadError::RegistryFull`. Reusing
    // `ModelTooLarge` here keeps the FFI shape stable for M1.4 but
    // misreads as "the model is too large" rather than "the
    // registry is full" — once M5 widens `LoadError`, callers can
    // discriminate.
    Err(LoadError::ModelTooLarge)
}

fn clamp_name(name: &[u8]) -> String {
    let limit = SLM_NAME_LEN - 1;
    let bytes = if name.len() > limit { &name[..limit] } else { name };
    // Replace non-UTF-8 bytes with '?' rather than failing. The name
    // is for display only.
    match core::str::from_utf8(bytes) {
        Ok(s) => String::from(s),
        Err(_) => {
            unsafe {
                kernel_ffi::uart_puts(b"[slm] non-UTF-8 model name; replacing with '?'\n\0".as_ptr());
            }
            let mut out = String::with_capacity(bytes.len());
            for b in bytes {
                // `is_ascii_graphic()` on a `char` already implies
                // ASCII, so the previous `b.is_ascii() && …` was
                // redundant. Parenthesize the disjunction explicitly
                // so a future edit can't accidentally repartition it.
                if (*b as char).is_ascii_graphic() || *b == b' ' {
                    out.push(*b as char);
                } else {
                    out.push('?');
                }
            }
            out
        }
    }
}

fn vocab_size_of(g: &Gguf<'_>) -> Result<u32, LoadError> {
    let v = g
        .metadata("tokenizer.ggml.tokens")
        .ok_or(LoadError::CorruptedData)?;
    match v {
        MetaValue::Array(arr) => u32::try_from(arr.values.len()).map_err(|_| LoadError::CorruptedData),
        _ => Err(LoadError::CorruptedData),
    }
}

pub(crate) fn slm_info_to_c(entry: &LoadedSlm) -> SlmModelInfoC {
    let mut arch_buf = [0u8; SLM_ARCH_LEN];
    let arch = match entry.info.architecture {
        ArchKind::Qwen2 => b"qwen2".as_ref(),
        ArchKind::Llama => b"llama".as_ref(),
    };
    copy_into(&mut arch_buf, arch);
    let mut name_buf = [0u8; SLM_NAME_LEN];
    copy_into(&mut name_buf, entry.name.as_bytes());
    SlmModelInfoC {
        architecture: arch_buf,
        name: name_buf,
        block_count: entry.info.block_count,
        embedding_length: entry.info.embedding_length,
        head_count: entry.info.head_count,
        head_count_kv: entry.info.head_count_kv,
        head_dim: entry.info.head_dim,
        feed_forward_length: entry.info.feed_forward_length,
        context_length: entry.info.context_length,
        vocab_size: entry.vocab_size,
        tensor_count: entry.tensor_count,
        source_bytes: entry.source_bytes,
        rope_freq_base: entry.info.rope_freq_base,
        rms_norm_eps: entry.info.rms_norm_eps,
        rms_norm_eps_from_file: entry.info.rms_norm_eps_from_file as u32,
    }
}

fn copy_into(dst: &mut [u8], src: &[u8]) {
    let n = if src.len() < dst.len() { src.len() } else { dst.len() };
    dst[..n].copy_from_slice(&src[..n]);
}

fn map_gguf_err(e: GgufError) -> LoadError {
    /* Diagnostic: log the specific GgufError variant before collapsing
     * to LoadError::CorruptedData. The C shell currently prints a
     * single "failed to parse" message for every non-success return —
     * without this UART trace, debugging real-world GGUFs requires a
     * source patch + redeploy per failure mode. Cheap (one fixed-
     * length string per failed load), and quietly absent on the happy
     * path. */
    let label: &[u8] = match e {
        GgufError::BadMagic => b"[slm] gguf parse: bad magic\0",
        GgufError::BadVersion => b"[slm] gguf parse: unsupported version (expected 3)\0",
        GgufError::Truncated => b"[slm] gguf parse: input truncated\0",
        GgufError::BadAlignment => b"[slm] gguf parse: bad alignment\0",
        GgufError::OversizedTensorCount => b"[slm] gguf parse: tensor_count cap\0",
        GgufError::OversizedKvCount => b"[slm] gguf parse: kv_count cap\0",
        GgufError::OversizedString => b"[slm] gguf parse: string-length cap\0",
        GgufError::OversizedArrayLen => b"[slm] gguf parse: array-length cap\0",
        GgufError::DimTooLarge => b"[slm] gguf parse: tensor dim > 2^40\0",
        GgufError::TooManyDims => b"[slm] gguf parse: too many tensor dims\0",
        GgufError::UnknownMetaType => b"[slm] gguf parse: unknown meta type tag\0",
        GgufError::BadUtf8 => b"[slm] gguf parse: bad utf-8\0",
        GgufError::MissingMetadataKey(_) => b"[slm] gguf parse: missing required metadata key\0",
        GgufError::BadMetadataType(_) => b"[slm] gguf parse: required metadata key wrong type\0",
        GgufError::UnsupportedArchitecture => b"[slm] gguf parse: unsupported architecture\0",
    };
    crate::log::log_error(label);
    LoadError::CorruptedData
}

/// On-disk byte size of a GGML tensor with `n_elements` of type
/// `ggml_type`. Returns `None` for unsupported types so callers
/// (M5.3.2's forward pass) can branch on "fall back to CPU".
///
/// Currently understood:
/// - F32 (id 0): 4 × n_elements
/// - F16 (id 1): 2 × n_elements
/// - Q4_K (id 12): 144 × ceil(n_elements / 256) bytes
/// - Q5_0 (id 6): 22 × (n_elements / 32)
/// - Q6_K (id 14): 210 × (n_elements / 256)
/// - Q8_0 (id 8): 34 × (n_elements / 32)
///
/// Q8_K (id 15) is intentionally not sized here — it appears in
/// activation paths, never as a stored tensor type. Other types
/// (Q4_0, Q5_1, Q3_K, etc.) return `None`.
pub fn ggml_type_byte_size(ggml_type: u32, n_elements: u64) -> Option<u64> {
    let n = n_elements as usize;
    // Single source of truth: dispatch through quant_row_bytes so
    // every "is this type supported" decision lives in one place.
    let bytes = crate::inference::quant::quant_row_bytes(GgmlType(ggml_type), n)?;
    u64::try_from(bytes).ok()
}

/// Element count for a tensor with the given dim shape, returning
/// `None` on multiplication overflow.
fn elements_of(dims: &[u64]) -> Option<u64> {
    dims.iter().try_fold(1u64, |acc, &d| acc.checked_mul(d))
}

/// W3: walk every tensor in `entry`, stage its bytes into the GPU
/// weights pool via `OperatorLibraryBackend::stage_tensor`, and
/// record successes in `entry.gpu_tensor_map`. Failures (no pool,
/// pool exhausted, staging backend currently unavailable) are
/// silenced after the first to avoid spamming the UART when the
/// pool simply isn't available — the diagnostic is sufficient.
///
/// `weight_ptr` + `weight_len` describe the same byte buffer that
/// `entry.weight_pages` / `entry.weight_data_len` point at, just
/// passed in directly so the caller can avoid re-deriving the
/// slice through the (still-being-built) `LoadedSlm`.
fn populate_gpu_tensor_map(
    entry: &mut LoadedSlm,
    weight_ptr: core::ptr::NonNull<u8>,
    weight_len: usize,
) {
    // SAFETY: `weight_ptr` was returned by the caller's recent
    // `alloc_pages(pages)` and `weight_len` bytes were just
    // initialized via `copy_nonoverlapping`. The slice is read-only
    // and tied to the local stack frame — released when the function
    // returns. The pages stay valid for the registry slot's lifetime
    // (we're still pre-`insert_entry`).
    let buffer: &[u8] = unsafe {
        core::slice::from_raw_parts(weight_ptr.as_ptr(), weight_len)
    };

    let tensor_data_start = entry.tensor_data_start;
    let mut staged = 0usize;
    let mut failed = 0usize;

    for i in 0..entry.tensors.len() {
        let info = &entry.tensors[i];
        let Some(range) = tensor_byte_range(info, tensor_data_start, buffer.len())
        else {
            /* Unsupported quant or shape overflow — skip silently;
             * the CPU forward path will fail on its own lookup if
             * this tensor is actually used. */
            continue;
        };
        let bytes = &buffer[range];
        match crate::inference::gpu_slm::OperatorLibraryBackend::stage_tensor(bytes) {
            Ok(gref) => {
                let name = info.name.clone();
                entry.insert_gpu_tensor(name, gref);
                staged += 1;
            }
            Err(_) => {
                failed += 1;
            }
        }
    }

    let msg = gpu_load_message(
        staged,
        failed,
        crate::slm::gpu_program::backend_available(),
    );
    if let Some(m) = msg {
        // SAFETY: every message is a NUL-terminated static string.
        unsafe { kernel_ffi::uart_puts(m.as_ptr()) };
    }
}

/// What `slm load` says about the GPU: the GPU program is built when a
/// session opens, so when it can run that is the message. Only say "CPU"
/// when no tensor could be staged and there is no GPU program. (The
/// "staged in the weights pool" messages were for the kexec per-op weights
/// pool, removed with Jetson kexec boot, #1252.)
fn gpu_load_message(staged: usize, failed: usize, program: bool) -> Option<&'static [u8]> {
    if program {
        return Some(b"[slm] GPU: the GPU program is built at `slm launch` (--gpu auto|on); no per-op weight staging on this boot\n\0");
    }
    if staged == 0 && failed > 0 {
        return Some(b"[slm] GPU: no weights pool and no GPU program on this boot; forward path stays on CPU\n\0");
    }
    None
}

/// W3: byte range for a tensor inside the owned weight buffer,
/// computed without needing a `LoadedSlm` reference. Used by
/// `load_slm` to slice tensor bytes for GPU staging before the
/// slot lands in the registry. Returns `None` on overflow,
/// unsupported quant type, or out-of-bounds indices.
fn tensor_byte_range(
    info: &OwnedTensorInfo,
    tensor_data_start: usize,
    buffer_len: usize,
) -> Option<core::ops::Range<usize>> {
    let n_elements = elements_of(&info.dims)?;
    let size = ggml_type_byte_size(info.ggml_type, n_elements)? as usize;
    let abs_start = tensor_data_start.checked_add(info.offset as usize)?;
    let abs_end = abs_start.checked_add(size)?;
    if abs_end > buffer_len {
        return None;
    }
    Some(abs_start..abs_end)
}

// ---------------------------------------------------------------------------
// Test-fixture builder (callable from kernel tests via FFI)
// ---------------------------------------------------------------------------

/// Build a synthetic Qwen2.5-shaped GGUF with the given vocab size
/// and write the bytes into `out`. Returns the number of bytes
/// written, or `None` if the buffer was too small.
///
/// Public so the kernel C tests can call it via an FFI shim
/// (`rust_slm_test_build_qwen_fixture`). The shape exactly matches
/// Qwen2.5-1.5B-Instruct so the same fixture exercises every key
/// `validate_for_inference` reads.
///
/// **M5.3.1 update.** The fixture now ships with two tiny tensors
/// — `output_norm.weight` (4-element F32, bytes `[1.0, 2.0, 3.0,
/// 4.0]`) and `token_embd.weight` (Q4_K, 32 × 4 = 1 super-block × 4
/// rows = 144 bytes, zero-filled). The exact shapes don't matter for
/// the metadata path; they just give `tensor_bytes` lookups
/// something concrete to check against.
pub fn build_qwen_test_fixture(vocab_size: usize, out: &mut [u8]) -> Option<usize> {
    let dims = FixtureDims { block_count: 28, embedding: 1536, head_count: 12, feed_forward: 8960 };
    build_fixture(vocab_size, dims, false, None, out)
}

/// Vocab of [`build_cli_test_fixture`]: ids below 256 are the bytes, the
/// last three are the specials.
pub const CLI_FIXTURE_VOCAB: usize = 512;
/// `<|endoftext|>` in [`build_cli_test_fixture`].
pub const CLI_FIXTURE_ENDOFTEXT: u32 = CLI_FIXTURE_VOCAB as u32 - 3;
/// `<|im_start|>` in [`build_cli_test_fixture`].
pub const CLI_FIXTURE_IM_START: u32 = CLI_FIXTURE_VOCAB as u32 - 2;
/// `<|im_end|>` in [`build_cli_test_fixture`]; deliberately not 2.
pub const CLI_FIXTURE_IM_END: u32 = CLI_FIXTURE_VOCAB as u32 - 1;
/// `tokenizer.ggml.eos_token_id` in [`build_cli_test_fixture`]: a plain
/// token, so tests can tell the metadata EOS from the named specials.
pub const CLI_FIXTURE_EOS: u32 = 300;

/// Small fixture for the prompt path: one block, so a KV cache for a
/// whole rendered ChatML prompt fits the test kernel's 1 MB Rust heap,
/// with byte tokens for 0..=255, the ChatML specials and a metadata EOS.
/// Like [`build_qwen_test_fixture`] it has no layer weights, so tests
/// drive it with [`crate::slm::decoder::test_script_set`].
pub fn build_cli_test_fixture(out: &mut [u8]) -> Option<usize> {
    let dims = FixtureDims { block_count: 1, embedding: 16, head_count: 2, feed_forward: 32 };
    build_fixture(CLI_FIXTURE_VOCAB, dims, true, None, out)
}

/// Vocab of [`build_program_test_fixture`]: the ASCII bytes, then `tN`.
pub const PROGRAM_FIXTURE_VOCAB: usize = 256;

/// The smallest model a GPU program can be built from (#1327), for the
/// `slm launch` tests that must reach the program path on a Jetson
/// UEFI-direct boot. [`crate::slm::gpu_program::ModelDesc::from_slm`]
/// needs hidden, intermediate and `n_head * head_dim` to be multiples of
/// 256 (the Q4_K and Q6_K kernels decode whole 256-element blocks),
/// `head_dim` a multiple of 32 up to 256, and every layer tensor present
/// with dims and byte lengths that match. So: one block, hidden 256,
/// intermediate 256, two query heads of 128 sharing one KV head (head dim
/// 128 with whole groups is the HMMA GQA path the real Qwen2.5 model
/// takes), vocab 256, tied embeddings. Weights are Q4_K except
/// `ffn_down`, which is Q6_K as in a Q4_K_M file, so both matmul kernels
/// are planned.
///
/// The weights are deterministic and non-zero (#1336): every tensor comes
/// from a SplitMix64 stream seeded from [`PROGRAM_FIXTURE_SEED`] and the
/// tensor's index, so the GPU program and the CPU path compute real,
/// different-per-token logits that `slm::fixture_check` compares. Scales
/// (see [`program_tensors`]) keep every activation well inside FP16 and
/// the logits spread enough that greedy picks are not near-ties. No file
/// is committed: the bytes are generated here, about 0.29 MB, written
/// straight into the GGUF; [`PROGRAM_FIXTURE_MAX_BYTES`] bounds it.
pub fn build_program_test_fixture(out: &mut [u8]) -> Option<usize> {
    build_program_test_fixture_seeded(PROGRAM_FIXTURE_SEED, out)
}

/// [`build_program_test_fixture`] with another seed: for the seed survey
/// in `slm::fixture_check`'s tests only.
pub fn build_program_test_fixture_seeded(seed: u64, out: &mut [u8]) -> Option<usize> {
    let dims = FixtureDims { block_count: 1, embedding: 256, head_count: 2, feed_forward: 256 };
    build_fixture(PROGRAM_FIXTURE_VOCAB, dims, false, Some(ProgramShape { head_count_kv: 1, seed, llama: false }), out)
}

/// The Llama-shaped program fixture (#1431): what Llama-3.2-1B has and the
/// qwen2 fixture does not, at the smallest size a GPU program builds from.
/// Architecture `llama` (interleaved RoPE pairs), one block, hidden 256,
/// four query heads of 64 sharing one KV head (head dim 64, GQA ratio 4,
/// the W8 attention kernel), intermediate 256, vocab 256, no Q/K/V biases,
/// tied Q6_K embedding (no `output.weight`), `rope.freq_base` 500000 and
/// Llama 3's `rope_freqs.weight` (one factor per pair). The factors are
/// seeded in [0.1, 1), not Llama 3's real ones (1 for the fast pairs, up
/// to 32 for the slow ones): those move nothing measurable at the eleven
/// positions the check runs; these speed every pair up, so a program or
/// path that ignores them is caught. `attention.layer_norm_rms_epsilon` is
/// Llama's 1e-5 (#1468), and the embedding is small (mean square about
/// 2.5e-5, against about 0.45 in the qwen2 fixture), so that layer 0's
/// attention RMSNorm is in the range where the epsilon matters: a path that
/// uses 1e-6 instead fails the check (`llama_fixture_catches_hard_coded_eps`).
/// The output norm's gamma is 128 times larger to keep the tied head's
/// logits spread.
///
/// Weights are seeded as in [`build_program_test_fixture`], from
/// [`LLAMA_PROGRAM_FIXTURE_SEED`]. About 0.27 MB; same bound.
pub fn build_llama_program_test_fixture(out: &mut [u8]) -> Option<usize> {
    build_llama_program_test_fixture_seeded(LLAMA_PROGRAM_FIXTURE_SEED, out)
}

/// [`build_llama_program_test_fixture`] with another seed: for the seed
/// survey in `slm::fixture_check`'s tests only.
pub fn build_llama_program_test_fixture_seeded(seed: u64, out: &mut [u8]) -> Option<usize> {
    let dims = FixtureDims { block_count: 1, embedding: 256, head_count: 4, feed_forward: 256 };
    build_fixture(PROGRAM_FIXTURE_VOCAB, dims, false, Some(ProgramShape { head_count_kv: 1, seed, llama: true }), out)
}

/// Seed of [`build_llama_program_test_fixture`]'s weights, chosen by the
/// same survey as [`PROGRAM_FIXTURE_SEED`] (`slm::fixture_check`, module
/// docs). Changing it means regenerating `LLAMA_FIXTURE_CPU_TOKENS`.
pub const LLAMA_PROGRAM_FIXTURE_SEED: u64 = 0x143a;

/// Seed of [`build_program_test_fixture`]'s weights (#1336), chosen by the
/// survey in `slm::fixture_check` (module docs, "Seed"). Changing it changes
/// every logit: `slm::fixture_check::FIXTURE_CPU_TOKENS` must be regenerated
/// with it (its host test prints the new values).
pub const PROGRAM_FIXTURE_SEED: u64 = 0x133a;

/// Upper bound on [`build_program_test_fixture`]'s size, checked by its
/// tests: the test kernel loads it into PMM pages (`load_slm` copies), and
/// builds it on the Rust heap first.
pub const PROGRAM_FIXTURE_MAX_BYTES: usize = 320 * 1024;

/// What [`build_fixture`] adds for a program-buildable fixture: every layer
/// tensor at full size, not just the two placeholder tensors.
#[derive(Clone, Copy)]
struct ProgramShape {
    head_count_kv: u32,
    /// Seed of the weights ([`PROGRAM_FIXTURE_SEED`]).
    seed: u64,
    /// Llama-shaped ([`build_llama_program_test_fixture`]), not qwen2.
    llama: bool,
}

#[derive(Clone, Copy)]
struct FixtureDims {
    block_count: u32,
    embedding: u32,
    head_count: u32,
    feed_forward: u32,
}

fn build_fixture(
    vocab_size: usize,
    dims: FixtureDims,
    cli: bool,
    program: Option<ProgramShape>,
    out: &mut [u8],
) -> Option<usize> {
    use crate::slm::gguf::{
        DEFAULT_ALIGNMENT, GGUF_MAGIC, GGUF_VERSION, MetaArray, MetaType, Q4_K_BLOCK_SIZE,
    };

    // Build the wire format into a Vec, then memcpy into the
    // caller's buffer if it fits.
    //
    // To keep `Bbpe::encode("hi")` produce non-empty output the
    // first 128 entries (when the vocab is large enough) are the
    // direct ASCII byte fallback — id `i` maps to the single-byte
    // token whose UTF-8 representation is the byte `i`. This
    // mirrors how production GGUFs lay out byte-fallback tokens at
    // the start of the vocab. For tiny vocab counts (< 128 entries)
    // we skip past the byte fallback and fall back to the original
    // `t0/t1/...` form so the `from_gguf` path still has names to
    // populate.
    let mut tokens = Vec::with_capacity(vocab_size);
    let byte_fallback = vocab_size >= 128;
    for i in 0..vocab_size {
        if byte_fallback && i < 128 {
            // ASCII byte (0..127) — emit as a single-byte string.
            let s: String = core::iter::once((i as u8) as char).collect();
            tokens.push(MetaValue::String(s));
        } else if cli && i < 256 {
            // A high byte in the GPT-2 byte-to-unicode form real vocabs
            // use, so one token can end mid-way through a UTF-8 sequence.
            let c = crate::slm::tokenizer::byte_to_unicode_char(i as u8);
            tokens.push(MetaValue::String(core::iter::once(c).collect()));
        } else if cli && i as u32 == CLI_FIXTURE_ENDOFTEXT {
            tokens.push(MetaValue::String(String::from("<|endoftext|>")));
        } else if cli && i as u32 == CLI_FIXTURE_IM_START {
            tokens.push(MetaValue::String(String::from("<|im_start|>")));
        } else if cli && i as u32 == CLI_FIXTURE_IM_END {
            tokens.push(MetaValue::String(String::from("<|im_end|>")));
        } else {
            let mut s = String::with_capacity(8);
            s.push('t');
            s.push_str(itoa_simple(i).as_str());
            tokens.push(MetaValue::String(s));
        }
    }

    let llama = program.is_some_and(|p| p.llama);
    let head_count_kv = program.map_or(2, |p| p.head_count_kv);
    let mut kvs: Vec<(&'static str, MetaValue)> = if llama {
        let head_dim = dims.embedding / dims.head_count;
        alloc::vec![
            ("general.alignment", MetaValue::Uint32(DEFAULT_ALIGNMENT as u32)),
            ("general.architecture", MetaValue::String(String::from("llama"))),
            ("llama.block_count", MetaValue::Uint32(dims.block_count)),
            ("llama.embedding_length", MetaValue::Uint32(dims.embedding)),
            ("llama.attention.head_count", MetaValue::Uint32(dims.head_count)),
            ("llama.attention.head_count_kv", MetaValue::Uint32(head_count_kv)),
            ("llama.attention.key_length", MetaValue::Uint32(head_dim)),
            ("llama.attention.value_length", MetaValue::Uint32(head_dim)),
            ("llama.rope.dimension_count", MetaValue::Uint32(head_dim)),
            ("llama.feed_forward_length", MetaValue::Uint32(dims.feed_forward)),
            ("llama.context_length", MetaValue::Uint32(131_072)),
            ("llama.rope.freq_base", MetaValue::Float32(500_000.0)),
            ("llama.attention.layer_norm_rms_epsilon", MetaValue::Float32(1.0e-5)),
        ]
    } else {
        alloc::vec![
            ("general.alignment", MetaValue::Uint32(DEFAULT_ALIGNMENT as u32)),
            ("general.architecture", MetaValue::String(String::from("qwen2"))),
            ("qwen2.block_count", MetaValue::Uint32(dims.block_count)),
            ("qwen2.embedding_length", MetaValue::Uint32(dims.embedding)),
            ("qwen2.attention.head_count", MetaValue::Uint32(dims.head_count)),
            ("qwen2.attention.head_count_kv", MetaValue::Uint32(head_count_kv)),
            ("qwen2.feed_forward_length", MetaValue::Uint32(dims.feed_forward)),
            ("qwen2.context_length", MetaValue::Uint32(32_768)),
            ("qwen2.rope.freq_base", MetaValue::Float32(1_000_000.0)),
        ]
    };
    kvs.extend([
        // Bbpe::from_gguf refuses a GGUF that names no split (#1486).
        (
            "tokenizer.ggml.pre",
            MetaValue::String(String::from(if llama { "llama-bpe" } else { "qwen2" })),
        ),
        (
            "tokenizer.ggml.tokens",
            MetaValue::Array(MetaArray {
                elem_type: MetaType::String,
                values: tokens,
            }),
        ),
        // M5.3.1: `Bbpe::from_gguf` requires a merges array. Empty
        // merges are valid (encode falls back to per-byte tokens).
        (
            "tokenizer.ggml.merges",
            MetaValue::Array(MetaArray {
                elem_type: MetaType::String,
                values: Vec::new(),
            }),
        ),
    ]);
    if cli {
        kvs.push(("tokenizer.ggml.eos_token_id", MetaValue::Uint32(CLI_FIXTURE_EOS)));
    }

    // Tensor payloads. Each `(name, ggml_type, dims, data)` entry is
    // emitted in `tensors[]` order; the offsets in the descriptors
    // are computed below. F32 4-element norm vector + Q4_K
    // (32 cols × 4 rows = 1 super-block per row × 4 rows = 144 ×
    // 1 = 144 bytes, since 32 < 256 GGML still rounds up to one
    // 256-element block per row → 4 × 144 = 576 bytes). The exact
    // numerics aren't used by M5.3.1 — only the byte-pattern
    // round-trip matters.
    let f32_data: [u8; 16] = {
        let mut buf = [0u8; 16];
        buf[0..4].copy_from_slice(&1.0f32.to_le_bytes());
        buf[4..8].copy_from_slice(&2.0f32.to_le_bytes());
        buf[8..12].copy_from_slice(&3.0f32.to_le_bytes());
        buf[12..16].copy_from_slice(&4.0f32.to_le_bytes());
        buf
    };
    // Spec calls for `[32, 4]` Q4_K — 32 × 4 = 128 elements total.
    // GGML's q4_k block holds 256 elements; 128 < 256 rounds up to
    // one super-block, so the tensor occupies a single 144-byte
    // block on disk (zero-filled).
    let q4k_data = alloc::vec![0u8; Q4_K_BLOCK_SIZE];

    // Order matches the descriptor list below. Keep tensor data
    // packed back-to-back so offsets are simply running sums.
    let mut tensor_specs: Vec<(String, u32, Vec<u64>, Payload)> = Vec::new();
    match program {
        None => {
            tensor_specs.push((String::from("output_norm.weight"), GgmlType::F32.0, alloc::vec![4u64], Payload::Bytes(f32_data.to_vec())));
            tensor_specs.push((String::from("token_embd.weight"), GgmlType::Q4_K.0, alloc::vec![32u64, 4u64], Payload::Bytes(q4k_data)));
        }
        Some(p) => {
            program_tensors(&mut tensor_specs, vocab_size as u64, dims, p)?;
        }
    }

    // Sized up front: a program fixture's ~0.29 MB of tensor data would
    // otherwise grow the Vec by doubling on the test kernel's small heap.
    let data_len = tensor_specs.iter().try_fold(0usize, |a, t| a.checked_add(t.3.len()))?;
    let mut buf: Vec<u8> = Vec::with_capacity(
        (2048 + vocab_size * 12 + DEFAULT_ALIGNMENT as usize).checked_add(data_len)?,
    );
    buf.extend_from_slice(&GGUF_MAGIC.to_le_bytes());
    buf.extend_from_slice(&GGUF_VERSION.to_le_bytes());
    buf.extend_from_slice(&(tensor_specs.len() as u64).to_le_bytes());
    buf.extend_from_slice(&(kvs.len() as u64).to_le_bytes());
    for (k, v) in &kvs {
        write_string(&mut buf, k);
        write_meta_value(&mut buf, v);
    }
    // -- Tensor descriptors -----------------------------------------
    // Compute offsets as running sums so the on-disk layout matches
    // what `Gguf::parse` reconstructs from `(this offset .. next
    // offset)` deltas.
    let mut running_offset: u64 = 0;
    for (name, ggml_type, dims, data) in &tensor_specs {
        write_string(&mut buf, name.as_str());
        buf.extend_from_slice(&(dims.len() as u32).to_le_bytes());
        for d in dims {
            buf.extend_from_slice(&d.to_le_bytes());
        }
        buf.extend_from_slice(&ggml_type.to_le_bytes());
        buf.extend_from_slice(&running_offset.to_le_bytes());
        running_offset = running_offset.checked_add(data.len() as u64)?;
    }
    let pad = (DEFAULT_ALIGNMENT - (buf.len() as u64 % DEFAULT_ALIGNMENT))
        % DEFAULT_ALIGNMENT;
    buf.extend(core::iter::repeat_n(0u8, pad as usize));
    // -- Tensor data section ---------------------------------------
    for (_, _, _, data) in &tensor_specs {
        match data {
            Payload::Bytes(b) => buf.extend_from_slice(b),
            Payload::Seeded { fill, len, seed } => fill_seeded(&mut buf, *fill, *len, *seed),
        }
    }

    if out.len() < buf.len() {
        return None;
    }
    out[..buf.len()].copy_from_slice(&buf);
    Some(buf.len())
}

/// A fixture tensor's data: bytes, or that many seeded bytes. Seeded bytes
/// are generated straight into the GGUF, so a program fixture is never
/// held twice before it.
enum Payload {
    Bytes(Vec<u8>),
    Seeded { fill: Fill, len: usize, seed: u64 },
}

impl Payload {
    fn len(&self) -> usize {
        match self {
            Payload::Bytes(b) => b.len(),
            Payload::Seeded { len, .. } => *len,
        }
    }
}

/// How [`fill_seeded`] makes a tensor's bytes.
#[derive(Clone, Copy)]
enum Fill {
    /// F32 values uniform in `[lo, hi)`.
    F32 { lo: f32, hi: f32 },
    /// Q4_K blocks with this `d` and `dmin`, random 6-bit scales and mins
    /// and random nibbles.
    Q4k { d: f32, dmin: f32 },
    /// Q6_K blocks with this `d`, random int8 scales and random 6-bit
    /// quants.
    Q6k { d: f32 },
    /// As `Q6k`, but each int8 sub-block scale is random in [-8, 7]
    /// instead of [-128, 127]: weights 16 times smaller with `d` still an
    /// FP16 normal number (#1468).
    Q6kSmallScales { d: f32 },
}

/// SplitMix64 (Steele, Lea, Flood 2014): small, and the same sequence on
/// every target, so the fixture is bit-identical on host and kernel.
struct SplitMix64(u64);

impl SplitMix64 {
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        z ^ (z >> 31)
    }

    /// Uniform in `[0, 1)`, from the top 24 bits.
    fn unit(&mut self) -> f32 {
        (self.next() >> 40) as f32 / (1u32 << 24) as f32
    }
}

fn fill_seeded(buf: &mut Vec<u8>, fill: Fill, len: usize, seed: u64) {
    use crate::slm::gguf::{f32_to_f16, Q4_K_BLOCK_SIZE};
    let mut rng = SplitMix64(seed);
    let start = buf.len();
    match fill {
        Fill::F32 { lo, hi } => {
            for _ in 0..len / 4 {
                buf.extend_from_slice(&(lo + (hi - lo) * rng.unit()).to_le_bytes());
            }
        }
        Fill::Q4k { d, dmin } => {
            for _ in 0..len / Q4_K_BLOCK_SIZE {
                buf.extend_from_slice(&f32_to_f16(d).to_le_bytes());
                buf.extend_from_slice(&f32_to_f16(dmin).to_le_bytes());
                for _ in 0..Q4_K_BLOCK_SIZE - 4 {
                    buf.push(rng.next() as u8);
                }
            }
        }
        Fill::Q6k { d } => {
            // ql[128], qh[64], scales[16] (int8), then d.
            for _ in 0..len / Q6_K_BLOCK_BYTES {
                for _ in 0..Q6_K_BLOCK_BYTES - 2 {
                    buf.push(rng.next() as u8);
                }
                buf.extend_from_slice(&f32_to_f16(d).to_le_bytes());
            }
        }
        Fill::Q6kSmallScales { d } => {
            for _ in 0..len / Q6_K_BLOCK_BYTES {
                for i in 0..Q6_K_BLOCK_BYTES - 2 {
                    let b = rng.next() as u8;
                    // Bytes 192..208 are the scales: arithmetic shift of
                    // the random int8 keeps its sign, range [-8, 7].
                    buf.push(if i >= 192 { ((b as i8) >> 4) as u8 } else { b });
                }
                buf.extend_from_slice(&f32_to_f16(d).to_le_bytes());
            }
        }
    }
    // Whole blocks only: the sizes come from quant_row_bytes.
    debug_assert_eq!(buf.len() - start, len);
}

/// Q6_K super-block: 256 weights in 210 bytes.
const Q6_K_BLOCK_BYTES: usize = 210;

/// Every tensor [`crate::slm::gpu_program::ModelDesc::from_slm`] reads, at
/// the sizes it checks, seeded (#1336): `(name, type, GGUF dims, data)`.
/// GGUF dims are `[k, n]` for a `k`-in, `n`-out weight.
///
/// Scales. A Q4_K weight is `d*sc*q - dmin*mn` with `sc`, `mn` in 0..63
/// and `q` in 0..15; with random bytes its standard deviation is about
/// `258*d`, and `dmin = 7.5*d` centres it near zero. Layer weights use
/// `d = 2^-11` (sigma ~0.13), so a 256-wide projection of a unit-RMS row
/// stays near 2. A Q6_K weight is `d*sc*(q-32)`, sigma about `1370*d`;
/// `ffn_down` uses `d = 2^-14` (sigma ~0.08). The tied embedding uses
/// `d = 2^-9` (sigma ~0.5), so the logits (embedding rows dotted with the
/// final unit-RMS hidden row) spread with sigma ~8 and the top two are
/// rarely close. Norm weights are in [0.5, 1.5), biases in [-0.1, 0.1).
fn program_tensors(
    specs: &mut Vec<(String, u32, Vec<u64>, Payload)>,
    vocab: u64,
    dims: FixtureDims,
    p: ProgramShape,
) -> Option<()> {
    use crate::inference::quant::quant_row_bytes;
    let hidden = dims.embedding as u64;
    let inter = dims.feed_forward as u64;
    let head_dim = hidden / dims.head_count as u64;
    let nkv = head_dim.checked_mul(p.head_count_kv as u64)?;
    const NORM: Fill = Fill::F32 { lo: 0.5, hi: 1.5 };
    const BIAS: Fill = Fill::F32 { lo: -0.1, hi: 0.1 };
    const LAYER: Fill = Fill::Q4k { d: 1.0 / 2048.0, dmin: 7.5 / 2048.0 };
    const EMBED: Fill = Fill::Q4k { d: 1.0 / 512.0, dmin: 7.5 / 512.0 };
    const DOWN: Fill = Fill::Q6k { d: 1.0 / 16384.0 };
    // Llama: a small Q6_K embedding and RoPE frequency factors in [0.1, 1).
    // The embedding (sigma ~0.005, mean square ~2.5e-5) puts layer 0's
    // attention RMSNorm in the range where the epsilon matters: 1e-5
    // against 1e-6 changes its scale by about 17 % (#1468). The output
    // norm's gamma is 128 times the others, so the tied head's logits keep
    // the spread they had with a sigma ~0.67 embedding.
    const EMBED_Q6: Fill = Fill::Q6kSmallScales { d: 1.0 / 16384.0 };
    const OUT_NORM_LLAMA: Fill = Fill::F32 { lo: 64.0, hi: 192.0 };
    const FREQS: Fill = Fill::F32 { lo: 0.1, hi: 1.0 };
    // Each tensor its own stream: seed and index through SplitMix64's mix.
    let seed_of = |i: usize| SplitMix64(p.seed ^ (i as u64).wrapping_mul(0xD1B5_4A32_D192_ED03)).next();
    let f32s = |n: u64, fill: Fill, i: usize| -> Option<Payload> {
        Some(Payload::Seeded { fill, len: usize::try_from(n.checked_mul(4)?).ok()?, seed: seed_of(i) })
    };
    let quant = |t: GgmlType, k: u64, n: u64, fill: Fill, i: usize| -> Option<Payload> {
        let row = quant_row_bytes(t, usize::try_from(k).ok()?)?;
        Some(Payload::Seeded { fill, len: row.checked_mul(usize::try_from(n).ok()?)?, seed: seed_of(i) })
    };
    let mut push = |name: String, t: GgmlType, d: Vec<u64>, data: Payload| specs.push((name, t.0, d, data));
    let mut i = 0usize;
    let mut next = || {
        i += 1;
        i
    };
    let out_norm = if p.llama { OUT_NORM_LLAMA } else { NORM };
    push(String::from("output_norm.weight"), GgmlType::F32, alloc::vec![hidden], f32s(hidden, out_norm, next())?);
    if p.llama {
        push(String::from("token_embd.weight"), GgmlType::Q6_K, alloc::vec![hidden, vocab], quant(GgmlType::Q6_K, hidden, vocab, EMBED_Q6, next())?);
        let pairs = head_dim / 2;
        push(String::from(ROPE_FREQS_TENSOR), GgmlType::F32, alloc::vec![pairs], f32s(pairs, FREQS, next())?);
    } else {
        push(String::from("token_embd.weight"), GgmlType::Q4_K, alloc::vec![hidden, vocab], quant(GgmlType::Q4_K, hidden, vocab, EMBED, next())?);
    }
    for l in 0..dims.block_count {
        let blk = |s: &str| {
            let mut n = String::from("blk.");
            n.push_str(itoa_simple(l as usize).as_str());
            n.push('.');
            n.push_str(s);
            n
        };
        push(blk("attn_norm.weight"), GgmlType::F32, alloc::vec![hidden], f32s(hidden, NORM, next())?);
        push(blk("ffn_norm.weight"), GgmlType::F32, alloc::vec![hidden], f32s(hidden, NORM, next())?);
        for (w, b, n) in [("attn_q.weight", "attn_q.bias", hidden), ("attn_k.weight", "attn_k.bias", nkv), ("attn_v.weight", "attn_v.bias", nkv)] {
            push(blk(w), GgmlType::Q4_K, alloc::vec![hidden, n], quant(GgmlType::Q4_K, hidden, n, LAYER, next())?);
            // Llama has no Q/K/V biases.
            if !p.llama {
                push(blk(b), GgmlType::F32, alloc::vec![n], f32s(n, BIAS, next())?);
            }
        }
        push(blk("attn_output.weight"), GgmlType::Q4_K, alloc::vec![hidden, hidden], quant(GgmlType::Q4_K, hidden, hidden, LAYER, next())?);
        push(blk("ffn_gate.weight"), GgmlType::Q4_K, alloc::vec![hidden, inter], quant(GgmlType::Q4_K, hidden, inter, LAYER, next())?);
        push(blk("ffn_up.weight"), GgmlType::Q4_K, alloc::vec![hidden, inter], quant(GgmlType::Q4_K, hidden, inter, LAYER, next())?);
        push(blk("ffn_down.weight"), GgmlType::Q6_K, alloc::vec![inter, hidden], quant(GgmlType::Q6_K, inter, hidden, DOWN, next())?);
    }
    Some(())
}

fn write_string(out: &mut Vec<u8>, s: &str) {
    out.extend_from_slice(&(s.len() as u64).to_le_bytes());
    out.extend_from_slice(s.as_bytes());
}

fn write_meta_value(out: &mut Vec<u8>, v: &MetaValue) {
    use crate::slm::gguf::MetaArray;
    out.extend_from_slice(&v.meta_type().as_u32().to_le_bytes());
    match v {
        MetaValue::Uint32(x) => out.extend_from_slice(&x.to_le_bytes()),
        MetaValue::Float32(x) => out.extend_from_slice(&x.to_le_bytes()),
        MetaValue::String(s) => write_string(out, s),
        MetaValue::Array(MetaArray { elem_type, values }) => {
            out.extend_from_slice(&elem_type.as_u32().to_le_bytes());
            out.extend_from_slice(&(values.len() as u64).to_le_bytes());
            for elem in values {
                if let MetaValue::String(s) = elem {
                    write_string(out, s);
                } else {
                    // Fixture builder only emits string arrays.
                    // Anything else is a programming error in the
                    // builder itself, not a runtime input.
                    return;
                }
            }
        }
        // Other variants aren't needed by the Qwen fixture; bail
        // silently rather than write garbage.
        _ => {}
    }
}

/// Tiny integer-to-string for short token names. Avoids dragging in
/// `format!` here just for token labels.
fn itoa_simple(n: usize) -> String {
    if n == 0 {
        return String::from("0");
    }
    let mut digits: [u8; 20] = [0; 20];
    let mut idx = digits.len();
    let mut x = n;
    while x > 0 {
        idx -= 1;
        digits[idx] = b'0' + (x % 10) as u8;
        x /= 10;
    }
    let mut s = String::with_capacity(digits.len() - idx);
    for &d in &digits[idx..] {
        s.push(d as char);
    }
    s
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

#[cfg(test)]
mod gpu_load_message_tests {
    use super::gpu_load_message;

    fn text(m: Option<&'static [u8]>) -> &'static str {
        core::str::from_utf8(m.expect("a message")).unwrap()
    }

    /// UEFI-direct boot: the pool is absent (every stage fails) but the GPU
    /// program runs. The old message said "stays on CPU" here.
    #[test]
    fn cold_channel_says_gpu_program_not_cpu() {
        let m = text(gpu_load_message(0, 300, true));
        assert!(m.contains("GPU program is built at `slm launch`"), "{m}");
        assert!(!m.contains("CPU"), "{m}");
    }

    #[test]
    fn nothing_to_stage_says_nothing() {
        assert!(gpu_load_message(0, 0, false).is_none());
    }

    /// Staged tensors without a GPU program print nothing: the pool
    /// messages went with the kexec weights pool (#1252).
    #[test]
    fn staged_without_program_says_nothing() {
        assert!(gpu_load_message(1, 0, false).is_none());
        assert!(gpu_load_message(1, 1, false).is_none());
    }

    /// No pool and no GPU program (QEMU, Pi 5, x86-64, or a UEFI-direct
    /// boot whose cold bring-up failed): the forward path stays on CPU.
    /// The assertions kept from the deleted kexec_reports_per_op_staging.
    #[test]
    fn no_pool_no_program_says_cpu() {
        let m = text(gpu_load_message(0, 1, false));
        assert!(m.contains("stays on CPU"), "{m}");
        let m = text(gpu_load_message(0, 300, false));
        assert!(m.contains("no weights pool and no GPU program"), "{m}");
        assert!(m.contains("stays on CPU"), "{m}");
    }

    #[test]
    fn every_message_is_nul_terminated() {
        for m in [
            gpu_load_message(0, 1, true),
            gpu_load_message(1, 0, true),
            gpu_load_message(0, 1, false),
        ] {
            let m = m.unwrap();
            assert_eq!(m.last(), Some(&0u8));
            assert_eq!(m.iter().filter(|&&b| b == 0).count(), 1);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use alloc::vec;
    use core::sync::atomic::AtomicBool;

    /// `cargo test` runs tests in parallel by default. All five
    /// tests in this module mutate the global `SLOTS` table; without
    /// serialization they race on `reset_for_tests()`. A separate
    /// `TEST_SERIAL` flag (independent of `SLM_LOCK`, which is
    /// reentered by every registry call) holds for the duration of
    /// each test body. The guard's `Drop` releases it on every exit
    /// path including assertion panics (panics still abort under
    /// `panic = "abort"` per Cargo.toml, but `Drop` runs first).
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

    /// Build a Qwen-shaped fixture in a Vec for test convenience.
    /// Wraps the public `build_qwen_test_fixture` (which takes a
    /// caller-supplied buffer) so tests don't have to size it
    /// themselves.
    pub(crate) fn build_qwen_gguf_with_vocab(vocab_size: usize) -> Vec<u8> {
        // Headroom for metadata, tensor descriptors, alignment pad,
        // and tensor data (≈ 600 B). 4 KB + per-token slack covers
        // any reasonable vocab.
        let mut buf = vec![0u8; 4096 + vocab_size * 16];
        let n = build_qwen_test_fixture(vocab_size, &mut buf).expect("fixture fits");
        buf.truncate(n);
        buf
    }

    pub(crate) use super::ensure_mm_initialized_for_tests as ensure_mm_initialized;

    // -- Tests --

    #[test]
    fn load_qwen_records_arch_info_and_returns_handle() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        // M5.3.1: trimmed vocab from the production 152 064 down to
        // a value whose serialized GGUF fits in the single-block
        // (2 MB) weight pool. The full Qwen vocab needs the
        // multi-block allocator (M5.3.3 follow-up). The shape
        // assertions below pin the architecture metadata, which is
        // what the test was originally exercising — vocab size is
        // an architecture-independent dial.
        let bytes = build_qwen_gguf_with_vocab(2048);
        let idx = load_slm(b"qwen2.5-1.5b", &bytes).expect("load");
        assert_eq!(idx, 0);

        let info = get_info(idx).expect("info");
        assert_eq!(&info.architecture[..5], b"qwen2");
        assert_eq!(&info.name[..12], b"qwen2.5-1.5b");
        assert_eq!(info.block_count, 28);
        assert_eq!(info.embedding_length, 1536);
        assert_eq!(info.head_count, 12);
        assert_eq!(info.head_count_kv, 2);
        assert_eq!(info.head_dim, 128);
        assert_eq!(info.feed_forward_length, 8960);
        assert_eq!(info.context_length, 32768);
        assert_eq!(info.vocab_size, 2048);
        assert_eq!(info.rope_freq_base, 1_000_000.0);
        // M5.3.1: fixture now ships output_norm.weight + token_embd.weight.
        assert_eq!(info.tensor_count, 2);
        assert_eq!(info.source_bytes, bytes.len() as u32);
    }

    /// #1641: a registry lock whose holder was killed is freed by the next
    /// user; the slot that holder was changing is emptied, others stay, and a
    /// live holder is left alone.
    #[test]
    fn a_killed_holders_lock_is_recovered() {
        use crate::test_ffi_stubs::fake_task;
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let bytes = build_qwen_gguf_with_vocab(64);
        let a = load_slm(b"a", &bytes).expect("load a");
        let b = load_slm(b"b", &bytes).expect("load b");

        // Killed while it only read: nothing is lost.
        fake_task::become_task(0x1641_0021);
        core::mem::forget(SLM_LOCK.lock_yielding());
        assert!(!recover_killed_holder(), "the holder lives");
        fake_task::become_task(0x1641_0022);
        fake_task::kill(0x1641_0021);
        assert_eq!(count(), 2, "the lock was free and both slots are whole");

        // Killed while it changed slot a.
        core::mem::forget(SLM_LOCK.lock_yielding());
        core::mem::forget(SlotWrite::new(a));
        fake_task::become_task(0x1641_0023);
        fake_task::kill(0x1641_0022);
        assert!(recover_killed_holder());
        assert!(!recover_killed_holder(), "once");
        assert!(get_info(a).is_none());
        assert!(get_info(b).is_some());
        assert_eq!(load_slm(b"c", &bytes).expect("the slot is free again"), a);
        reset_for_tests();
    }

    #[test]
    fn borrowed_pages_are_not_freed_and_can_be_reloaded() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let mut bytes = build_qwen_gguf_with_vocab(64);
        let snapshot = bytes.clone();
        let len = bytes.len();
        let pages = len.div_ceil(4096);
        let ptr = core::ptr::NonNull::new(bytes.as_mut_ptr()).unwrap();
        let frees = crate::test_ffi_stubs::free_page_calls();

        let idx = load_slm_borrow_pages(b"boot", ptr, pages, len).expect("borrow");
        // Zero-copy: the slot's weights are the caller's bytes.
        let base = with_loaded_slm(idx, |m| m.weight_bytes().unwrap().as_ptr()).unwrap();
        assert_eq!(base, ptr.as_ptr() as *const u8);
        unload_slm(idx).expect("unload");
        assert_eq!(crate::test_ffi_stubs::free_page_calls(), frees);
        assert_eq!(bytes, snapshot);

        // Unloading left the pages usable, and a load that fails to
        // parse doesn't take them either.
        let idx = load_slm_borrow_pages(b"boot", ptr, pages, len).expect("reload");
        unload_slm(idx).expect("unload again");
        let mut junk = vec![0u8; 64];
        let junk_ptr = core::ptr::NonNull::new(junk.as_mut_ptr()).unwrap();
        assert!(load_slm_borrow_pages(b"junk", junk_ptr, 1, 64).is_err());
        assert_eq!(crate::test_ffi_stubs::free_page_calls(), frees);
    }

    #[test]
    fn take_pages_are_freed_on_unload() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let mut bytes = build_qwen_gguf_with_vocab(64);
        let len = bytes.len();
        let ptr = core::ptr::NonNull::new(bytes.as_mut_ptr()).unwrap();
        let frees = crate::test_ffi_stubs::free_page_calls();
        let idx = load_slm_take_pages(b"owned", ptr, len.div_ceil(4096), len).expect("take");
        unload_slm(idx).expect("unload");
        assert_eq!(crate::test_ffi_stubs::free_page_calls(), frees + 1);
    }

    #[test]
    fn unload_frees_slot_for_reuse() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let bytes = build_qwen_gguf_with_vocab(64);
        let idx = load_slm(b"a", &bytes).expect("load a");
        assert_eq!(idx, 0);
        unload_slm(idx).expect("unload");
        assert!(get_info(idx).is_none());
        let idx2 = load_slm(b"b", &bytes).expect("load b");
        assert_eq!(idx2, 0, "slot 0 should be reused after unload");
    }

    /// #1556: every way a model goes gives back what it staged, once (the
    /// stand-in pool panics on a second release).
    #[test]
    fn staged_tensors_are_released_once_with_their_model() {
        use crate::inference::gpu_slm::test_pool;
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        test_pool::enable(true);
        let bytes = build_qwen_gguf_with_vocab(8);
        let a = load_slm(b"a", &bytes).expect("load a");
        let per_model = test_pool::live();
        assert!(per_model > 0, "the load staged nothing");
        let b = load_slm(b"b", &bytes).expect("load b");
        unload_slm(a).expect("unload a");
        assert_eq!(test_pool::live(), per_model);
        assert_eq!(with_loaded_slm(b, |m| m.gpu_tensor_map().len()), Some(per_model));
        unload_slm(b).expect("unload b");
        assert_eq!(test_pool::live(), 0);

        // No free slot: the refused load keeps nothing.
        for _ in 0..SLM_MAX_SLOTS {
            load_slm(b"m", &bytes).expect("fill");
        }
        assert!(load_slm(b"extra", &bytes).is_err());
        assert_eq!(test_pool::live(), SLM_MAX_SLOTS * per_model);
        let mut copy = bytes.clone();
        let ptr = core::ptr::NonNull::new(copy.as_mut_ptr()).unwrap();
        assert!(load_slm_borrow_pages(b"extra", ptr, copy.len().div_ceil(4096), copy.len()).is_err());
        assert_eq!(test_pool::live(), SLM_MAX_SLOTS * per_model);
        reset_for_tests();
        assert_eq!(test_pool::live(), 0);

        // A tensor staged twice under one name: the first copy goes back.
        let i = load_slm(b"dup", &bytes).expect("load");
        with_loaded_slm_mut(i, |m| {
            let g = crate::inference::gpu_slm::OperatorLibraryBackend::stage_tensor(&[0u8; 16]).expect("stage");
            m.insert_gpu_tensor(String::from("output_norm.weight"), g);
        });
        assert_eq!(test_pool::live(), per_model);
        unload_slm(i).expect("unload");
        assert_eq!(test_pool::live(), 0);
        test_pool::enable(false);
    }

    #[test]
    fn registry_overflow_returns_error() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let bytes = build_qwen_gguf_with_vocab(8);
        for i in 0..SLM_MAX_SLOTS {
            let idx = load_slm(format!("m{i}").as_bytes(), &bytes).expect("load");
            assert_eq!(idx, i);
        }
        match load_slm(b"overflow", &bytes) {
            Err(LoadError::ModelTooLarge) => {}
            other => panic!("expected ModelTooLarge, got {other:?}"),
        }
    }

    #[test]
    fn load_rejects_non_gguf_bytes() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let mut bad = Vec::from(*b"NOTAFILE");
        bad.resize(64, 0);
        match load_slm(b"bad", &bad) {
            Err(LoadError::CorruptedData) => {}
            other => panic!("expected CorruptedData, got {other:?}"),
        }
    }

    /// #1486: a GGUF whose tokenizer.ggml.pre SLM-OS does not implement is
    /// refused at load, not given a guessed split.
    #[test]
    fn load_refuses_unknown_pre_tokenizer() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let mut bytes = build_qwen_gguf_with_vocab(8);
        assert!(load_slm(b"known", &bytes).is_ok());
        reset_for_tests();
        // Key, then u32 type and u64 length, then the 5-byte value "qwen2":
        // overwrite the value in place so the file stays well formed.
        let key = b"tokenizer.ggml.pre";
        let at = bytes.windows(key.len()).position(|w| w == key).expect("pre key") + key.len() + 12;
        assert_eq!(&bytes[at..at + 5], b"qwen2");
        bytes[at..at + 5].copy_from_slice(b"gpt-2");
        match load_slm(b"unknown", &bytes) {
            Err(LoadError::InvalidFormat) => {}
            other => panic!("expected InvalidFormat, got {other:?}"),
        }
        reset_for_tests();
    }

    /// #1486: the refusal names the split, and a huge name is cut.
    #[test]
    fn pre_tokenizer_refusal_names_and_bounds_the_split() {
        let m = pre_tokenizer_refusal(&TokenizerError::UnknownPreTokenizer, Some("gpt-2")).unwrap();
        assert!(m.starts_with("tokenizer.ggml.pre \"gpt-2\" is not"), "{m}");
        let m = pre_tokenizer_refusal(&TokenizerError::MissingPreTokenizer, None).unwrap();
        assert!(m.contains("names no tokenizer.ggml.pre"), "{m}");
        let m = pre_tokenizer_refusal(&TokenizerError::UnknownPreTokenizer, None).unwrap();
        assert!(m.contains("\"<not a string>\""), "{m}");
        let long = "é".repeat(1 << 20);
        let m = pre_tokenizer_refusal(&TokenizerError::UnknownPreTokenizer, Some(&long)).unwrap();
        assert!(m.len() < 400, "{} bytes", m.len());
        assert!(m.contains("\"...") && m.contains(&"é".repeat(PRE_NAME_PRINT_MAX)), "{m}");
        assert!(!m.contains(&"é".repeat(PRE_NAME_PRINT_MAX + 1)));
    }

    #[test]
    fn long_name_is_clamped_not_overflowed() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let bytes = build_qwen_gguf_with_vocab(8);
        let long = vec![b'x'; SLM_NAME_LEN + 32];
        let idx = load_slm(&long, &bytes).expect("load long");
        let info = get_info(idx).expect("info");
        // First (SLM_NAME_LEN - 1) bytes are 'x', last byte is '\0'.
        for &b in &info.name[..SLM_NAME_LEN - 1] {
            assert_eq!(b, b'x');
        }
        assert_eq!(info.name[SLM_NAME_LEN - 1], 0);
    }

    // -- M5.3.1 tests ---------------------------------------------

    #[test]
    fn load_slm_owns_weight_block() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let bytes = build_qwen_gguf_with_vocab(64);
        let idx = load_slm(b"qwen-test", &bytes).expect("load");
        let backed = with_loaded_slm(idx, |slm| slm.weight_pages.is_some())
            .expect("with_loaded_slm");
        assert!(backed, "expected weight_pages to be allocated");
        // The owned buffer round-trips the GGUF prologue (magic+version).
        let header_ok = with_loaded_slm(idx, |slm| {
            let buf = slm.weight_bytes().expect("weight_bytes");
            buf.len() >= 8 && &buf[..4] == b"GGUF"
        })
        .unwrap_or(false);
        assert!(header_ok);
        unload_slm(idx).expect("unload");
    }

    #[test]
    fn tensor_bytes_returns_correct_slice() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let bytes = build_qwen_gguf_with_vocab(8);
        let idx = load_slm(b"qwen-tb", &bytes).expect("load");

        // The fixture's output_norm.weight is F32 [1.0, 2.0, 3.0, 4.0].
        let observed = with_loaded_slm(idx, |slm| {
            slm.tensor_bytes("output_norm.weight").map(|b| b.to_vec())
        })
        .flatten()
        .expect("output_norm.weight bytes");
        assert_eq!(observed.len(), 16);
        assert_eq!(&observed[0..4], &1.0f32.to_le_bytes());
        assert_eq!(&observed[4..8], &2.0f32.to_le_bytes());
        assert_eq!(&observed[8..12], &3.0f32.to_le_bytes());
        assert_eq!(&observed[12..16], &4.0f32.to_le_bytes());

        // Q4_K tensor — 32×4 = 128 elements, padded to a single
        // 256-element super-block on disk (144 bytes).
        let q4k_len = with_loaded_slm(idx, |slm| {
            slm.tensor_bytes("token_embd.weight").map(|b| b.len())
        })
        .flatten();
        assert_eq!(q4k_len, Some(crate::slm::gguf::Q4_K_BLOCK_SIZE));
        unload_slm(idx).expect("unload");
    }

    #[test]
    fn tokenizer_built_from_loaded_gguf() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let bytes = build_qwen_gguf_with_vocab(64);
        let idx = load_slm(b"qwen-tok", &bytes).expect("load");
        let (have_tk, vocab) = with_loaded_slm(idx, |slm| {
            let tk = slm.tokenizer();
            (tk.is_some(), tk.map(|t| t.vocab_size()).unwrap_or(0))
        })
        .expect("with_loaded_slm");
        assert!(have_tk);
        assert!(vocab > 0);
        unload_slm(idx).expect("unload");
    }

    #[test]
    fn unload_frees_weight_block_repeatedly() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let bytes = build_qwen_gguf_with_vocab(16);
        // Two cycles: a weight-pool leak would fail the second
        // load with AllocFailed once the pool is exhausted (the
        // host stub allocates real memory on every alloc; the pool
        // tracks it as a fixed slot count).
        for _ in 0..2 {
            let idx = load_slm(b"x", &bytes).expect("load");
            unload_slm(idx).expect("unload");
        }
        assert_eq!(count(), 0);
    }

    #[test]
    fn unload_already_empty_slot_is_invalid_format() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        let bytes = build_qwen_gguf_with_vocab(16);
        let idx = load_slm(b"x", &bytes).expect("load");
        // First unload succeeds.
        assert!(matches!(unload_slm(idx), Ok(())));
        // Second unload on the now-empty slot must NOT double-free
        // the weight block; the slot table's `take()` returns None
        // and the registry surfaces InvalidFormat.
        assert!(matches!(
            unload_slm(idx),
            Err(LoadError::InvalidFormat)
        ));
        // And an out-of-range index is rejected the same way.
        assert!(matches!(
            unload_slm(SLM_MAX_SLOTS),
            Err(LoadError::InvalidFormat)
        ));
    }

    #[test]
    fn load_rejects_oversized_buffer() {
        let _serial = TestSerialGuard::new();
        ensure_mm_initialized();
        reset_for_tests();
        // Pretend the source buffer is bigger than the cap. Building
        // a real 2 GB Vec in tests is wasteful — we cheat by passing
        // a slice whose `len()` exceeds the limit even though the
        // backing storage is tiny. `from_raw_parts` builds such a
        // slice from a placeholder pointer; the early-return in
        // `load_slm` rejects the request before any read.
        let cap = MAX_PLAUSIBLE_GGUF_BYTES + 1;
        // SAFETY: we never deref the slice — `load_slm`'s cap check
        // returns before any pointer access. The borrow lasts only
        // for the duration of `load_slm`.
        let big_slice: &[u8] = unsafe {
            core::slice::from_raw_parts(core::ptr::NonNull::<u8>::dangling().as_ptr(), cap)
        };
        match load_slm(b"oversized", big_slice) {
            Err(LoadError::ModelTooLarge) => {}
            other => panic!("expected ModelTooLarge, got {other:?}"),
        }
    }
}
