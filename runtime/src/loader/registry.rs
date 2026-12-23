//! Model registry — static storage for loaded ONNX models.
//!
//! Follows the same pattern as `component/registry.rs`: a fixed-size array
//! of model entries protected by a spinlock.

use core::cell::UnsafeCell;
use crate::sync::RtLock;

use crate::mm::{self, ModelHandle};
use crate::loader::error::LoadError;
use super::onnx_parser::{self, OnnxDataType};
use super::graph::{OperatorGraph, WeightTable, WeightEntry, TensorName, TensorShape, ElemType};

/// Maximum simultaneously loaded models.
pub const MAX_MODELS: usize = 8;

/// Backend that owns a registry slot's weights. Set at load time and
/// consulted by `swap_model` to decide between the trivial CPU-pool
/// replace path and a backend-specific swap (which today only exists
/// as a stub for Hailo, tracked in #532).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BackendKind {
    /// CPU-only ONNX inference; weights live in the model_mem
    /// weight pool and the engine consumes them through `mm::get_ptr`.
    /// Hot-swap is the trivial registry-replace path.
    CpuOnnx,
    /// Hailo accelerator backend. Weights are the on-device CCW image;
    /// the registry slot's `weights` handle is a host-side staging
    /// buffer. `swap_model` returns `LoadError::SwapNotSupported` until
    /// #532 lands the CCW re-upload path.
    Hailo,
    /// GSP-based GPU compute (placeholder; reserved for future GA10x
    /// dispatch). Today no slot ever loads with this kind, but the
    /// variant exists so backend dispatch is forward-compatible.
    Gpu,
}

/// Convert an IEEE 754 half-precision (FP16) value to single-precision (FP32).
///
/// FP16: 1 sign + 5 exponent (bias 15) + 10 mantissa
/// FP32: 1 sign + 8 exponent (bias 127) + 23 mantissa
pub(crate) fn fp16_to_f32(half: u16) -> f32 {
    let sign = ((half >> 15) & 1) as u32;
    let exp = ((half >> 10) & 0x1F) as u32;
    let mant = (half & 0x3FF) as u32;

    let f32_bits = if exp == 0 {
        if mant == 0 {
            // Zero (positive or negative)
            sign << 31
        } else {
            // Subnormal: normalize to FP32
            let mut m = mant;
            let mut e: i32 = -14; // FP16 subnormal exponent
            while (m & 0x400) == 0 {
                m <<= 1;
                e -= 1;
            }
            m &= 0x3FF; // Remove implicit 1
            let fp32_exp = ((e + 127) as u32) & 0xFF;
            (sign << 31) | (fp32_exp << 23) | (m << 13)
        }
    } else if exp == 0x1F {
        // Inf or NaN
        (sign << 31) | (0xFF << 23) | (mant << 13)
    } else {
        // Normal: rebias exponent from 15 to 127
        let fp32_exp = exp - 15 + 127;
        (sign << 31) | (fp32_exp << 23) | (mant << 13)
    };

    f32::from_bits(f32_bits)
}

/// Model name length (matches C-side struct).
pub const MODEL_NAME_LEN: usize = 32;

// =============================================================================
// FFI-safe model metadata
// =============================================================================

/// Model info struct passed to C via FFI.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct ModelInfoC {
    pub name: [u8; MODEL_NAME_LEN],
    pub format: u8,       // 0=GGUF, 1=ONNX, 2=Raw
    pub _pad: [u8; 3],
    pub param_count: u64,
    pub weight_size: u64,
    pub workspace_size: u64,
    pub node_count: u32,
    pub input_count: u32,
    pub output_count: u32,
    pub pinned: u8,       // 1 if pinned, 0 if evictable (#37)
    pub _pad2: [u8; 3],
    pub use_count: u32,   // Number of inference calls (#37)
    pub last_used_ms: u32, // ms since boot of last access (#37)
}

impl ModelInfoC {
    pub const EMPTY: Self = Self {
        name: [0; MODEL_NAME_LEN],
        format: 0,
        _pad: [0; 3],
        param_count: 0,
        weight_size: 0,
        workspace_size: 0,
        node_count: 0,
        input_count: 0,
        output_count: 0,
        pinned: 0,
        _pad2: [0; 3],
        use_count: 0,
        last_used_ms: 0,
    };
}

// =============================================================================
// Registry internals
// =============================================================================

/// A loaded model entry in the registry.
struct LoadedModelEntry {
    name: [u8; MODEL_NAME_LEN],
    weights: ModelHandle,
    workspace: ModelHandle,
    graph: OperatorGraph,
    weight_table: WeightTable,
    info: ModelInfoC,
    active: bool,
    last_used: u64,   // Timestamp from slm_get_time_ns for LRU eviction
    use_count: u32,   // Number of inference calls
    pinned: bool,     // If true, cannot be evicted by LRU
    /// Per-model GPU-dispatch toggle. Layered on top of the master
    /// `slm_gpu_inference_enabled()` flag — the engine fastpath
    /// requires both to be true. Default ON at load so flipping
    /// just the master switch enables every loaded model; flip
    /// per-model OFF via `model use-gpu <name|idx> off` to force
    /// a specific model back to CPU without disturbing the master.
    gpu_dispatch_enabled: bool,
    /// Backend that owns this slot. Populated at load. `swap_model`
    /// short-circuits to `LoadError::SwapNotSupported` for any kind
    /// other than `CpuOnnx`.
    backend_kind: BackendKind,
}

impl LoadedModelEntry {
    const fn empty() -> Self {
        Self {
            name: [0; MODEL_NAME_LEN],
            weights: ModelHandle::null(),
            workspace: ModelHandle::null(),
            graph: OperatorGraph::EMPTY,
            weight_table: WeightTable::EMPTY,
            info: ModelInfoC::EMPTY,
            active: false,
            last_used: 0,
            use_count: 0,
            pinned: false,
            gpu_dispatch_enabled: true,
            backend_kind: BackendKind::CpuOnnx,
        }
    }
}

/// The model registry state.
struct ModelRegistry {
    entries: [LoadedModelEntry; MAX_MODELS],
    initialized: bool,
}

impl ModelRegistry {
    const fn new() -> Self {
        Self {
            entries: [
                LoadedModelEntry::empty(),
                LoadedModelEntry::empty(),
                LoadedModelEntry::empty(),
                LoadedModelEntry::empty(),
                LoadedModelEntry::empty(),
                LoadedModelEntry::empty(),
                LoadedModelEntry::empty(),
                LoadedModelEntry::empty(),
            ],
            initialized: false,
        }
    }
}

/// SyncWrapper for static storage (same pattern as component/registry.rs).
/// SAFETY: Access is protected by LOCK spinlock.
#[repr(transparent)]
struct SyncWrapper<T>(UnsafeCell<T>);

unsafe impl<T> Sync for SyncWrapper<T> {}

impl<T> SyncWrapper<T> {
    const fn new(value: T) -> Self {
        SyncWrapper(UnsafeCell::new(value))
    }

    fn get(&self) -> *mut T {
        self.0.get()
    }
}

static REGISTRY: SyncWrapper<ModelRegistry> = SyncWrapper::new(ModelRegistry::new());
/// Task context only, `RtLock::lock_yielding` (#1104): sections clone
/// operator graphs and weight tables and free model memory on unload
/// (heap work), and no IRQs-off path reads the model registry.
static LOCK: RtLock = RtLock::new("loader::registry");

// =============================================================================
// Public API
// =============================================================================

/// Initialize the model registry.
pub fn init() {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive access to REGISTRY.
    unsafe {
        let reg = &mut *REGISTRY.get();
        if !reg.initialized {
            for entry in reg.entries.iter_mut() {
                *entry = LoadedModelEntry::empty();
            }
            reg.initialized = true;
        }
    }
}

/// Prepared payload returned by `prepare_onnx_payload`. Owns the
/// freshly allocated weight + workspace blocks and the parsed
/// graph/weight-table/info, ready to be installed into a registry
/// slot. The caller is responsible for either moving the contents
/// into a `LoadedModelEntry` (success) or freeing `weights` /
/// `workspace` (failure of the install step).
struct PreparedPayload {
    weights: ModelHandle,
    workspace: ModelHandle,
    graph: OperatorGraph,
    weight_table: WeightTable,
    info: ModelInfoC,
    name_buf: [u8; MODEL_NAME_LEN],
}

/// Parse an ONNX buffer, allocate weight + workspace blocks, populate
/// the weight memory, and assemble the metadata. Frees its own
/// allocations on any error before returning. Holds no registry lock —
/// callers may invoke this outside any critical section so the
/// multi-MB allocation + memcpy doesn't extend the registry's
/// serialization window.
fn prepare_onnx_payload(name: &[u8], data: &[u8]) -> Result<PreparedPayload, LoadError> {
    // CPU and memory clocks up (#39): a load and a swap both do their work here.
    let _boost = crate::kernel_ffi::CpuBoost::new(crate::kernel_ffi::BoostUse::Load);
    let parsed = onnx_parser::parse_onnx(data).map_err(|_| LoadError::CorruptedData)?;
    let graph = onnx_parser::build_graph(&parsed)?;
    if !parsed.initializers[..parsed.initializer_count].iter().all(|t| t.data_matches_shape()) {
        return Err(LoadError::CorruptedData);
    }

    let total_weight_size = parsed.total_weight_size_expanded();
    if total_weight_size == 0 {
        return Err(LoadError::InvalidFormat);
    }

    let weights = mm::alloc_weights(total_weight_size)?;
    let weight_ptr = match mm::get_ptr(weights) {
        Some(ptr) => ptr,
        None => {
            let _ = mm::free(weights);
            return Err(LoadError::AllocFailed);
        }
    };

    let mut weight_table = WeightTable::EMPTY;
    let mut offset: usize = 0;
    for i in 0..parsed.initializer_count {
        let tensor = &parsed.initializers[i];
        let data_size = tensor.data_size();
        if data_size == 0 {
            continue;
        }
        // The engine reads every weight as FP32 (a Reshape target as int64).
        // One-byte elements would be read four times past their end, and the
        // size of an unknown type was not checked, so neither is bound.
        if matches!(tensor.data_type, OnnxDataType::UInt8 | OnnxDataType::Int8
                                      | OnnxDataType::Unknown) {
            continue;
        }

        // Determine data source and handle varint-encoded int64_data specially.
        // int64_data is varint-encoded in protobuf, but we need raw little-endian
        // bytes for the inference engine to read directly as *const i64.
        //
        // Stack-allocated decode buffer (per-call). A prior version
        // stashed this in a `static mut` for stack savings under the
        // assumption that load was serialized — that assumption was
        // wrong (LOCK is acquired much later) and concurrent
        // loaders / swaps would have raced on the buffer. MAX_DIMS=8
        // → 64 bytes is small enough to be safe on the kernel stack.
        let mut i64_decode_buf = [0u8; 64];
        let src = if let Some(raw) = tensor.raw_data {
            raw
        } else if let Some(floats) = tensor.float_data {
            floats
        } else if let Some(i64_packed) = tensor.int64_data {
            let max_items = i64_decode_buf.len() / 8;
            let mut item_count: usize = 0;
            let mut had_overflow = false;
            for val in super::protobuf::packed_varint_i64(i64_packed) {
                if item_count >= max_items {
                    had_overflow = true;
                    break;
                }
                if let Ok(v) = val {
                    let bytes = (v as i64).to_le_bytes();
                    let off = item_count * 8;
                    i64_decode_buf[off..off + 8].copy_from_slice(&bytes);
                    item_count += 1;
                }
            }
            if had_overflow {
                // The reshape op consumes this verbatim as the target
                // shape. Silently dropping dims past the buffer cap
                // would corrupt the model — fail the load instead.
                let _ = mm::free(weights);
                return Err(LoadError::CorruptedData);
            }
            &i64_decode_buf[..item_count * 8]
        } else {
            continue;
        };

        let is_fp16 = tensor.data_type == OnnxDataType::Float16;
        let stored_size = if is_fp16 {
            (src.len() / 2) * 4
        } else {
            src.len()
        };

        if weight_table.count < super::graph::MAX_WEIGHT_ENTRIES {
            let mut shape = TensorShape::EMPTY;
            let ndim = core::cmp::min(tensor.shape.ndim as usize, 8);
            for d in 0..ndim {
                shape.dims[d] = if tensor.shape.dims[d] > 0 {
                    tensor.shape.dims[d] as u32
                } else {
                    1
                };
            }
            shape.ndim = ndim as u8;
            shape.elem_type = if is_fp16 {
                ElemType::Float
            } else {
                ElemType::from_onnx(tensor.data_type as u32)
            };

            weight_table.entries[weight_table.count] = WeightEntry {
                name: TensorName::from_bytes(tensor.name.as_bytes()),
                offset: offset as u32,
                size: stored_size as u32,
                shape,
            };
            weight_table.count += 1;
        }

        // Bounds-check `[offset, offset + stored_size)` against the
        // allocation we got from alloc_weights. `total_weight_size`
        // comes from `parsed.total_weight_size_expanded()` which uses
        // `saturating_mul` over per-tensor sizes. A tensor of another
        // type that carries int64_data is budgeted by its varint
        // bytes, which can be fewer than the decoded ones; without
        // this check the copy_nonoverlapping below would write past
        // the budget.
        match offset.checked_add(stored_size) {
            Some(end) if end <= total_weight_size => {}
            _ => {
                let _ = mm::free(weights);
                return Err(LoadError::CorruptedData);
            }
        }

        // SAFETY: weight_ptr is valid for total_weight_size bytes from
        // alloc_weights, and the bounds check above confirms
        // [offset, offset + stored_size) fits inside that block.
        unsafe {
            let dest = weight_ptr.add(offset);
            if is_fp16 {
                let n_elements = src.len() / 2;
                // The FP16 read indices `e*2` and `e*2+1` are
                // bounded by 2*n_elements - 1 < 2*n_elements ≤
                // src.len() by construction of n_elements above, so
                // direct indexing cannot panic. Pin the invariant
                // with a debug_assert! so a future refactor that
                // computes n_elements from a different source
                // surfaces the dependency at test time. Release
                // builds elide the assert and the loop runs without
                // per-element bounds-check overhead.
                debug_assert!(src.len() >= 2 * n_elements);
                let dest_f32 = dest as *mut f32;
                for e in 0..n_elements {
                    let half = u16::from_le_bytes([src[e * 2], src[e * 2 + 1]]);
                    *dest_f32.add(e) = fp16_to_f32(half);
                }
            } else {
                core::ptr::copy_nonoverlapping(src.as_ptr(), dest, src.len());
            }
        }
        offset += stored_size;
    }

    // Workspace: 25% of weight size or minimum 64KB.
    let workspace_size = core::cmp::max(total_weight_size / 4, 64 * 1024);
    let workspace = match mm::alloc_workspace(workspace_size) {
        Ok(w) => w,
        Err(e) => {
            let _ = mm::free(weights);
            return Err(e.into());
        }
    };

    let mut param_count: u64 = 0;
    for i in 0..parsed.initializer_count {
        param_count += parsed.initializers[i].num_elements() as u64;
    }

    let mut info = ModelInfoC::EMPTY;
    let name_len = core::cmp::min(name.len(), MODEL_NAME_LEN - 1);
    info.name[..name_len].copy_from_slice(&name[..name_len]);
    info.format = 1; // ONNX
    info.param_count = param_count;
    info.weight_size = total_weight_size as u64;
    info.workspace_size = workspace_size as u64;
    info.node_count = graph.node_count as u32;
    info.input_count = graph.input_count as u32;
    info.output_count = graph.output_count as u32;

    let mut name_buf = [0u8; MODEL_NAME_LEN];
    name_buf[..name_len].copy_from_slice(&name[..name_len]);

    Ok(PreparedPayload {
        weights,
        workspace,
        graph,
        weight_table,
        info,
        name_buf,
    })
}

/// Load an ONNX model from a buffer.
///
/// Returns the registry slot index on success.
pub fn load_model(name: &[u8], data: &[u8]) -> Result<usize, LoadError> {
    let payload = prepare_onnx_payload(name, data)?;
    // Save handles up-front so the install-failure cleanup path
    // doesn't need to keep payload alive after partial moves.
    let payload_weights = payload.weights;
    let payload_workspace = payload.workspace;

    let result = {
        let _g = LOCK.lock_yielding();
        // SAFETY: LOCK held — exclusive access to REGISTRY.
        unsafe {
            let reg = &mut *REGISTRY.get();

            let mut slot_idx = None;
            for (i, entry) in reg.entries.iter().enumerate() {
                if !entry.active {
                    slot_idx = Some(i);
                    break;
                }
            }

            if slot_idx.is_none() {
                let mut lru_idx: Option<usize> = None;
                let mut lru_time: u64 = u64::MAX;
                for (i, entry) in reg.entries.iter().enumerate() {
                    if entry.active && !entry.pinned && entry.last_used < lru_time {
                        lru_time = entry.last_used;
                        lru_idx = Some(i);
                    }
                }
                if let Some(evict_idx) = lru_idx {
                    let evicted = &mut reg.entries[evict_idx];
                    let _ = mm::free(evicted.weights);
                    let _ = mm::free(evicted.workspace);
                    *evicted = LoadedModelEntry::empty();
                    slot_idx = Some(evict_idx);
                }
            }

            match slot_idx {
                Some(idx) => {
                    // Start from `empty()` and override only the fields
                    // that differ — keeps the post-load default in one
                    // place (`LoadedModelEntry::empty`) so a future
                    // change to e.g. the per-model GPU-dispatch default
                    // doesn't have to be mirrored at both sites.
                    let mut entry = LoadedModelEntry::empty();
                    entry.name = payload.name_buf;
                    entry.weights = payload.weights;
                    entry.workspace = payload.workspace;
                    entry.graph = payload.graph;
                    entry.weight_table = payload.weight_table;
                    entry.info = payload.info;
                    entry.active = true;
                    entry.last_used = crate::kernel_ffi::get_time_ns();
                    entry.backend_kind = BackendKind::CpuOnnx;
                    reg.entries[idx] = entry;
                    Ok(idx)
                }
                None => Err(LoadError::ModelTooLarge), // All slots pinned
            }
        }
    };

    if result.is_err() {
        let _ = mm::free(payload_weights);
        let _ = mm::free(payload_workspace);
    }

    result
}

/// Atomically replace the weights, workspace, graph, and metadata at
/// a registry slot with a freshly parsed ONNX payload.
///
/// The new payload is parsed and allocated *outside* the registry
/// lock, so the heavy work (multi-MB `mm::alloc_weights` + memcpy)
/// does not extend the lock-hold window. Inside the lock we snapshot
/// the OLD handles, swap in the new ones, and release. The OLD
/// `mm::free` then runs after the lock is released.
///
/// **In-flight inferences are safe.** `run_inference` and the GPU
/// map/unmap helpers each hold a `WeightLease` for the duration of
/// the call, which bumps the weight block's refcount. The
/// `mm::free(old_weights)` at the bottom of this function decrements
/// the refcount, but the actual deallocation is deferred until every
/// outstanding lease drops — so a swap arriving mid-flight cannot
/// invalidate a `*mut u8` an inference is currently reading.
///
/// Slot identity is preserved across the swap: `pinned`,
/// `gpu_dispatch_enabled`, and the slot's `active` flag carry over.
/// `use_count` resets to 0 (this is a different model now) and
/// `last_used` updates to the current time.
///
/// Returns `LoadError::InvalidIndex` if the slot is empty,
/// `LoadError::SwapNotSupported` if the slot's backend is not
/// `BackendKind::CpuOnnx` (Hailo CCW re-upload swap is tracked in
/// #532), and the parser's error for malformed payloads.
pub fn swap_model(index: usize, name: &[u8], data: &[u8]) -> Result<(), LoadError> {
    if index >= MAX_MODELS {
        return Err(LoadError::InvalidIndex);
    }

    // Quick pre-flight check: reject obvious failures before doing
    // the expensive parse + allocate.
    //
    // The lock is dropped between this check and the atomic swap
    // below, so the slot's `active` and `backend_kind` are read
    // again under the second lock acquisition. Today nothing in the
    // codebase mutates `backend_kind` on an existing slot
    // (`load_model` only writes to empty slots; `swap_model` never
    // changes the kind), so the pre-flight is effectively
    // race-free. If a future operation ever changes a slot's
    // backend in place, the inside-lock recheck still catches the
    // race correctly — at the cost of one wasted multi-MB parse.
    {
        let _g = LOCK.lock_yielding();
        // SAFETY: LOCK held — exclusive read access to REGISTRY.
        unsafe {
            let reg = &*REGISTRY.get();
            let entry = &reg.entries[index];
            if !entry.active {
                return Err(LoadError::InvalidIndex);
            }
            if entry.backend_kind != BackendKind::CpuOnnx {
                return Err(LoadError::SwapNotSupported);
            }
        }
    }

    // Build the new payload OUTSIDE the lock.
    let payload = prepare_onnx_payload(name, data)?;
    let new_weights = payload.weights;
    let new_workspace = payload.workspace;

    // Atomic replacement under the lock. Re-check active + backend
    // because the slot could have been unloaded between the
    // pre-flight read and now.
    let outcome: Result<(ModelHandle, ModelHandle), LoadError> = {
        let _g = LOCK.lock_yielding();
        // SAFETY: LOCK held — exclusive access to REGISTRY.
        unsafe {
            let reg = &mut *REGISTRY.get();
            let entry = &mut reg.entries[index];
            if !entry.active {
                Err(LoadError::InvalidIndex)
            } else if entry.backend_kind != BackendKind::CpuOnnx {
                Err(LoadError::SwapNotSupported)
            } else {
                let old_weights = entry.weights;
                let old_workspace = entry.workspace;
                entry.name = payload.name_buf;
                entry.weights = payload.weights;
                entry.workspace = payload.workspace;
                entry.graph = payload.graph;
                entry.weight_table = payload.weight_table;
                entry.info = payload.info;
                entry.last_used = crate::kernel_ffi::get_time_ns();
                entry.use_count = 0;
                Ok((old_weights, old_workspace))
            }
        }
    };

    match outcome {
        Ok((old_w, old_ws)) => {
            // Free the OLD allocations. Refcount semantics keep them
            // alive for any in-flight WeightLease.
            let _ = mm::free(old_w);
            let _ = mm::free(old_ws);
            Ok(())
        }
        Err(e) => {
            let _ = mm::free(new_weights);
            let _ = mm::free(new_workspace);
            Err(e)
        }
    }
}

/// Touch a model (update last_used timestamp and use_count).
/// Called on each inference to maintain LRU ordering.
pub fn touch_model(index: usize) {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive access to REGISTRY.
    unsafe {
        let reg = &mut *REGISTRY.get();
        if index < MAX_MODELS && reg.entries[index].active {
            reg.entries[index].last_used = crate::kernel_ffi::get_time_ns();
            reg.entries[index].use_count += 1;
        }
    }
}

/// Pin a model to prevent LRU eviction.
pub fn pin_model(index: usize) -> bool {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive access to REGISTRY.
    unsafe {
        let reg = &mut *REGISTRY.get();
        if index < MAX_MODELS && reg.entries[index].active {
            reg.entries[index].pinned = true;
            true
        } else {
            false
        }
    }
}

/// Set the per-model GPU-dispatch toggle. Returns true if the index
/// is a loaded model and the flag was updated; false otherwise.
pub fn set_gpu_dispatch_enabled(index: usize, enabled: bool) -> bool {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive access to REGISTRY.
    unsafe {
        let reg = &mut *REGISTRY.get();
        if index < MAX_MODELS && reg.entries[index].active {
            reg.entries[index].gpu_dispatch_enabled = enabled;
            true
        } else {
            false
        }
    }
}

/// Read the per-model GPU-dispatch toggle. Returns false (CPU-only)
/// for any index outside the active set, so a stale call from a
/// pre-unload code path can't accidentally enable GPU dispatch.
pub fn gpu_dispatch_enabled(index: usize) -> bool {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive read access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        index < MAX_MODELS
            && reg.entries[index].active
            && reg.entries[index].gpu_dispatch_enabled
    }
}

/// Total flat fp32 element count expected for the model's input
/// tensor(s). Used by the shell `model infer-file` command to reject
/// shape-mismatched files before handing them to the engine, so an
/// operator-readable error replaces the engine's opaque `EngineError`.
///
/// Returns `None` for an inactive index. Returns `Some(0)` only if
/// the graph carries a zero-product shape, which the loader should
/// have already rejected — callers should treat `Some(0)` the same
/// as `None`.
pub fn expected_input_floats(index: usize) -> Option<usize> {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive read access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        if index >= MAX_MODELS || !reg.entries[index].active {
            return None;
        }
        let graph = &reg.entries[index].graph;
        let mut total: usize = 0;
        for i in 0..graph.input_count {
            let shape = &graph.input_shapes[i];
            let ndim = shape.ndim as usize;
            let mut elems: usize = 1;
            for d in 0..ndim {
                elems = elems.saturating_mul(shape.dims[d] as usize);
            }
            total = total.saturating_add(elems);
        }
        Some(total)
    }
}

/// Unpin a model (allow LRU eviction).
pub fn unpin_model(index: usize) -> bool {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive access to REGISTRY.
    unsafe {
        let reg = &mut *REGISTRY.get();
        if index < MAX_MODELS && reg.entries[index].active {
            reg.entries[index].pinned = false;
            true
        } else {
            false
        }
    }
}

/// Unload a model by registry index.
pub fn unload_model(index: usize) -> Result<(), LoadError> {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive access to REGISTRY.
    unsafe {
        let reg = &mut *REGISTRY.get();
        if index >= MAX_MODELS || !reg.entries[index].active {
            Err(LoadError::InvalidFormat)
        } else {
            let entry = &mut reg.entries[index];
            let w = entry.weights;
            let ws = entry.workspace;
            *entry = LoadedModelEntry::empty();
            // Free memory outside lock would be better, but these are quick ops
            let _ = mm::free(w);
            let _ = mm::free(ws);
            Ok(())
        }
    }
}

/// Get model info by index.
pub fn get_info(index: usize) -> Option<ModelInfoC> {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive read access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        if index >= MAX_MODELS || !reg.entries[index].active {
            None
        } else {
            let e = &reg.entries[index];
            let mut info = e.info;
            // #37: populate dynamic fields from the live entry.
            info.pinned = if e.pinned { 1 } else { 0 };
            info.use_count = e.use_count;
            // Convert ns to ms for the C side (avoids 64-bit division
            // in kernel -mgeneral-regs-only code).
            info.last_used_ms = (e.last_used / 1_000_000) as u32;
            Some(info)
        }
    }
}

/// Get the operator graph for a loaded model.
pub fn get_graph(index: usize) -> Option<OperatorGraph> {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive read access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        if index >= MAX_MODELS || !reg.entries[index].active {
            None
        } else {
            Some(reg.entries[index].graph.clone())
        }
    }
}

/// Get the weight memory handle for a loaded model.
pub fn get_weights(index: usize) -> Option<ModelHandle> {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive read access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        if index >= MAX_MODELS || !reg.entries[index].active {
            None
        } else {
            Some(reg.entries[index].weights)
        }
    }
}

/// Share a model's weight memory with another consumer.
///
/// Increments the refcount on the weight block so it stays alive
/// even if the original model is unloaded. The caller must call
/// `mm::free()` on the returned handle when done.
pub fn share_weights(index: usize) -> Option<ModelHandle> {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive read access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        if index >= MAX_MODELS || !reg.entries[index].active {
            None
        } else {
            mm::share(reg.entries[index].weights).ok()
        }
    }
}

/// RAII lease that pins a model's weight block in memory for the
/// duration of an inference (or any other slot consumer that holds a
/// raw pointer into the weights). Constructed via `WeightLease::acquire`,
/// it bumps the refcount on construction and unshares on drop, so an
/// `unload` or `swap_model` racing against the call freezes the OLD
/// weight block in place until every outstanding lease releases. The
/// underlying memory only goes back on the pool's free list once the
/// last lease drops.
///
/// The handle is exposed via `handle()` so callers can resolve it to
/// a `*mut u8` through `mm::get_ptr`. The struct auto-impls `Send`
/// and `Sync` (it wraps a `Copy` `ModelHandle`); both are sound — the
/// only side effect is the `Drop` impl, which runs once when the
/// lease falls out of scope and goes through the model_mem allocator
/// lock.
pub struct WeightLease {
    handle: ModelHandle,
}

impl WeightLease {
    /// Acquire a lease on the given model slot. Returns `None` if the
    /// slot is empty or the underlying refcount bump fails.
    pub fn acquire(index: usize) -> Option<Self> {
        share_weights(index).map(|h| Self { handle: h })
    }

    /// Returns the underlying handle. The lease keeps the refcount
    /// bumped until it is dropped, so the caller may freely use this
    /// handle with `mm::get_ptr` for the lease's lifetime.
    pub fn handle(&self) -> ModelHandle {
        self.handle
    }
}

impl Drop for WeightLease {
    fn drop(&mut self) {
        // The handle is non-null because acquire only returns Some on
        // a successful share. unshare's only failure modes here are
        // "already-freed" or "stale generation", both of which are
        // benign at drop time and intentionally swallowed.
        let _ = mm::unshare(self.handle);
    }
}

/// Get the workspace memory handle for a loaded model.
pub fn get_workspace(index: usize) -> Option<ModelHandle> {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive read access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        if index >= MAX_MODELS || !reg.entries[index].active {
            None
        } else {
            Some(reg.entries[index].workspace)
        }
    }
}

/// Get the weight table for a loaded model.
pub fn get_weight_table(index: usize) -> Option<WeightTable> {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive read access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        if index >= MAX_MODELS || !reg.entries[index].active {
            None
        } else {
            Some(reg.entries[index].weight_table.clone())
        }
    }
}

/// Find a model by name (null-terminated or exact-length byte slice).
pub fn find_by_name(name: &[u8]) -> Option<usize> {
    // Trim trailing null
    let name = if name.last() == Some(&0) {
        &name[..name.len() - 1]
    } else {
        name
    };

    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive read access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        let mut found = None;
        for (i, entry) in reg.entries.iter().enumerate() {
            if entry.active {
                let entry_name_len = entry.name.iter()
                    .position(|&b| b == 0)
                    .unwrap_or(entry.name.len());
                let entry_name = &entry.name[..entry_name_len];
                if entry_name == name {
                    found = Some(i);
                    break;
                }
            }
        }
        found
    }
}

/// Copy a model's operator graph directly into a caller-provided buffer.
///
/// Avoids returning the 6KB OperatorGraph by value (stack overflow in debug).
pub fn copy_graph_into(index: usize, dest: &mut OperatorGraph) -> bool {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive read access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        if index >= MAX_MODELS || !reg.entries[index].active {
            false
        } else {
            // Direct field copy into destination (no intermediate stack variable)
            core::ptr::copy_nonoverlapping(
                &reg.entries[index].graph as *const OperatorGraph,
                dest as *mut OperatorGraph,
                1,
            );
            true
        }
    }
}

/// Copy a model's weight table directly into a caller-provided buffer.
pub fn copy_weight_table_into(index: usize, dest: &mut WeightTable) -> bool {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive read access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        if index >= MAX_MODELS || !reg.entries[index].active {
            false
        } else {
            core::ptr::copy_nonoverlapping(
                &reg.entries[index].weight_table as *const WeightTable,
                dest as *mut WeightTable,
                1,
            );
            true
        }
    }
}

/// Get the number of loaded models.
pub fn count() -> usize {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive read access to REGISTRY.
    unsafe {
        let reg = &*REGISTRY.get();
        reg.entries.iter().filter(|e| e.active).count()
    }
}

/// #1700: an initializer whose declared shape and data disagree is refused at
/// load. The models are encoded here, one protobuf field at a time; the engine's
/// Reshape tests use the encoder too.
#[cfg(test)]
pub(crate) mod shape_tests {
    extern crate std;
    use std::vec;
    use std::vec::Vec;
    use super::*;
    use crate::inference::engine::run_inference;

    // TensorProto data fields as the parser reads them, and data types.
    const FLOAT_DATA: u64 = 4;
    pub(crate) const INT64_DATA: u64 = 7;
    pub(crate) const RAW_DATA: u64 = 13;
    pub(crate) const FLOAT: u64 = 1;
    const UINT8: u64 = 2;
    const INT8: u64 = 3;
    pub(crate) const INT32: u64 = 6;
    pub(crate) const INT64: u64 = 7;
    const BOOL: u64 = 9;
    const FLOAT16: u64 = 10;

    pub(crate) fn varint(mut v: u64) -> Vec<u8> {
        let mut out = Vec::new();
        while v >= 0x80 {
            out.push(v as u8 | 0x80);
            v >>= 7;
        }
        out.push(v as u8);
        out
    }

    fn int_field(field: u64, v: u64) -> Vec<u8> {
        [varint(field << 3), varint(v)].concat()
    }

    fn bytes_field(field: u64, b: &[u8]) -> Vec<u8> {
        [varint(field << 3 | 2), varint(b.len() as u64), b.to_vec()].concat()
    }

    pub(crate) fn floats(v: &[f32]) -> Vec<u8> {
        v.iter().flat_map(|f| f.to_le_bytes()).collect()
    }

    /// An initializer; `data` is (field, bytes), or None for no data at all.
    pub(crate) fn init(name: &str, ty: u64, dims: &[i64], data: Option<(u64, &[u8])>) -> Vec<u8> {
        let mut t: Vec<u8> = dims.iter().flat_map(|&d| int_field(1, d as u64)).collect();
        t.extend(int_field(2, ty));
        t.extend(bytes_field(8, name.as_bytes()));
        if let Some((field, bytes)) = data {
            t.extend(bytes_field(field, bytes));
        }
        bytes_field(5, &t)
    }

    /// A graph input (field 11) or output (field 12).
    fn value_info(field: u64, name: &str, dims: &[i64]) -> Vec<u8> {
        let shape: Vec<u8> = dims.iter()
            .flat_map(|&d| bytes_field(1, &int_field(1, d as u64))).collect();
        let tensor = [int_field(1, FLOAT), bytes_field(2, &shape)].concat();
        bytes_field(field, &[bytes_field(1, name.as_bytes()),
                             bytes_field(2, &bytes_field(1, &tensor))].concat())
    }

    /// One node `y = op(inputs)` over graph input `x` of shape `x_dims`.
    fn model(op: &str, inputs: &[&str], x_dims: &[i64], inits: &[Vec<u8>]) -> Vec<u8> {
        model_of(&[node(op, inputs, "y")], x_dims, inits)
    }

    pub(crate) fn node(op: &str, inputs: &[&str], output: &str) -> Vec<u8> {
        let mut node: Vec<u8> = inputs.iter()
            .flat_map(|i| bytes_field(1, i.as_bytes())).collect();
        node.extend(bytes_field(2, output.as_bytes()));
        node.extend(bytes_field(4, op.as_bytes()));
        bytes_field(1, &node)
    }

    /// A model of `nodes` from graph input `x` to graph output `y`.
    pub(crate) fn model_of(nodes: &[Vec<u8>], x_dims: &[i64], inits: &[Vec<u8>]) -> Vec<u8> {
        let graph = [nodes.concat(), inits.concat(),
                     value_info(11, "x", x_dims), value_info(12, "y", &[1, 1])].concat();
        bytes_field(7, &graph)
    }

    pub(crate) fn load(model: &[u8]) -> Result<usize, LoadError> {
        crate::mm::model_mem::ensure_pools_for_tests();
        super::init();
        load_model(b"shape_test", model)
    }

    /// Load a model holding `t` beside a sound tensor, and unload it again.
    fn load_with(t: Vec<u8>) -> Result<(), LoadError> {
        let one = floats(&[1.0]);
        let w = init("w", FLOAT, &[1, 1], Some((FLOAT_DATA, &one)));
        let idx = load(&model("Relu", &["x"], &[1, 1], &[w, t]))?;
        unload_model(idx)
    }

    /// `y = MatMul(x, w)` with x = [1, 2]; the outcome of the inference.
    fn infer_matmul(w: Vec<u8>) -> Result<f32, crate::inference::engine::EngineError> {
        let idx = load(&model("MatMul", &["x", "w"], &[1, 2], &[w])).expect("load");
        let (x, mut y) = ([1.0f32, 2.0], [0.0f32]);
        // SAFETY: both arrays are live and sized as passed.
        let r = unsafe { run_inference(idx, x.as_ptr(), 2, y.as_mut_ptr(), 1) };
        unload_model(idx).expect("unload");
        r.map(|_| y[0])
    }

    #[test]
    fn matching_initializers_load_and_infer() {
        let f = floats(&[3.0, 4.0]);
        for field in [FLOAT_DATA, RAW_DATA] {
            assert_eq!(infer_matmul(init("w", FLOAT, &[2, 1], Some((field, &f)))), Ok(11.0));
        }
        // FP16 3.0 and 4.0, widened at load.
        let half = [0x00, 0x42, 0x00, 0x44];
        assert_eq!(infer_matmul(init("w", FLOAT16, &[2, 1], Some((RAW_DATA, &half)))), Ok(11.0));
    }

    #[test]
    fn every_data_type_loads_when_shape_and_data_agree() {
        for (ty, size) in [(FLOAT, 4), (UINT8, 1), (INT8, 1), (INT32, 4), (INT64, 8), (FLOAT16, 2)] {
            for dims in [&[][..], &[1], &[2, 3], &[1; 8]] {
                let n: i64 = dims.iter().product();
                let raw = vec![0u8; n as usize * size];
                assert_eq!(load_with(init("t", ty, dims, Some((RAW_DATA, &raw)))), Ok(()),
                           "type {} dims {:?}", ty, dims);
            }
        }
        // int64_data is a list of varints: -1 takes ten bytes, 256 takes two.
        let list = [varint(-1i64 as u64), varint(256)].concat();
        assert_eq!(load_with(init("t", INT64, &[2], Some((INT64_DATA, &list)))), Ok(()));
    }

    #[test]
    fn mismatched_initializers_are_refused() {
        for (ty, size) in [(FLOAT, 4), (UINT8, 1), (INT8, 1), (INT32, 4), (INT64, 8), (FLOAT16, 2)] {
            let raw = vec![0u8; 6 * size];
            for dims in [&[][..], &[5], &[7], &[2, 4], &[1_000_000], &[0], &[0, 6]] {
                assert_eq!(load_with(init("t", ty, dims, Some((RAW_DATA, &raw)))),
                           Err(LoadError::CorruptedData), "type {} dims {:?}", ty, dims);
            }
            // The byte count is not a whole number of elements, or zero.
            for len in [6 * size + 1, 0] {
                let raw = vec![0u8; len];
                let dims = if size == 1 && len != 0 { [6] } else { [6 * size as i64 + 1] };
                assert_eq!(load_with(init("t", ty, &dims, Some((RAW_DATA, &raw)))),
                           Err(LoadError::CorruptedData), "type {} len {}", ty, len);
            }
        }
        let f = floats(&[1.0, 2.0]);
        assert_eq!(load_with(init("t", FLOAT, &[3], Some((FLOAT_DATA, &f)))),
                   Err(LoadError::CorruptedData));
        // Two values in three bytes: neither the bytes nor 3 is the count.
        let list = [varint(5), varint(256)].concat();
        for n in [1, 3] {
            assert_eq!(load_with(init("t", INT64, &[n], Some((INT64_DATA, &list)))),
                       Err(LoadError::CorruptedData), "int64_data count {}", n);
        }
    }

    /// The decode loop used to retry a bad varint forever.
    #[test]
    fn broken_int64_data_is_refused() {
        assert_eq!(load_with(init("t", INT64, &[1], Some((INT64_DATA, &[5, 0x80])))),
                   Err(LoadError::CorruptedData));
    }

    #[test]
    fn bad_initializer_dimensions_are_refused() {
        let one = floats(&[1.0]);
        for dims in [&[-1i64][..], &[-1, -1], &[1 << 32], &[(1 << 32) + 1], &[i64::MAX],
                     &[1 << 31, 1 << 31, 4], &[1; 9]] {
            for data in [Some((FLOAT_DATA, &one[..])), None] {
                assert_eq!(load_with(init("t", FLOAT, dims, data)),
                           Err(LoadError::CorruptedData), "dims {:?} data {:?}", dims, data);
            }
            // The same dimensions in the packed encoding.
            let packed: Vec<u8> = dims.iter().flat_map(|&d| varint(d as u64)).collect();
            let t = [bytes_field(1, &packed), int_field(2, FLOAT),
                     bytes_field(8, b"t"), bytes_field(FLOAT_DATA, &one)].concat();
            assert_eq!(load_with(bytes_field(5, &t)),
                       Err(LoadError::CorruptedData), "packed dims {:?}", dims);
        }
    }

    /// An empty tensor and one without data hold nothing to read past. They
    /// load, and are not bound.
    #[test]
    fn empty_and_dataless_initializers_load() {
        assert_eq!(load_with(init("t", FLOAT, &[0], None)), Ok(()));
        assert_eq!(load_with(init("t", FLOAT, &[0, 4], Some((RAW_DATA, &[])))), Ok(()));
        assert!(infer_matmul(init("w", FLOAT, &[2, 1], None)).is_err());
    }

    /// The engine reads weights as FP32, so one-byte elements and types of
    /// unknown size must not reach it: it would read four bytes for each.
    #[test]
    fn narrow_types_are_not_bound() {
        for ty in [UINT8, INT8, BOOL] {
            assert!(infer_matmul(init("w", ty, &[2, 1], Some((RAW_DATA, &[1, 2])))).is_err(),
                    "type {}", ty);
        }
    }

    #[test]
    fn oversized_graph_input_dimensions_are_refused() {
        let one = floats(&[1.0]);
        let w = || init("w", FLOAT, &[1, 1], Some((FLOAT_DATA, &one)));
        for dims in [&[1i64 << 32, 1][..], &[(1 << 32) + 1], &[1 << 31, 2],
                     &[1 << 31, 1 << 31, 4]] {
            assert_eq!(load(&model("Flatten", &["x"], dims, &[w()])),
                       Err(LoadError::CorruptedData), "dims {:?}", dims);
        }
        // Exporters write 0 or -1 for a dynamic dimension; it stays 1.
        for dims in [[0, 3], [-1, 3]] {
            let idx = load(&model("Flatten", &["x"], &dims, &[w()])).expect("load");
            assert_eq!(expected_input_floats(idx), Some(3));
            unload_model(idx).expect("unload");
        }
    }
}
