//! Model registry — static storage for loaded ONNX models.
//!
//! Follows the same pattern as `component/registry.rs`: a fixed-size array
//! of model entries protected by a spinlock.

use core::cell::UnsafeCell;
use crate::sync::RtLock;

use crate::mm::{self, BlockPin, ModelHandle};
use crate::loader::error::LoadError;
use super::onnx_parser::{self, OnnxDataType, ParsedOnnx, TensorInfo};
use super::graph::{OperatorGraph, OpType, WeightTable, WeightEntry, TensorName, TensorShape,
                   ElemType, MAX_GRAPH_NODES};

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
        let fp32_exp = exp + (127 - 15);
        (sign << 31) | (fp32_exp << 23) | (mant << 13)
    };

    f32::from_bits(f32_bits)
}

/// Room for a model's name and its NUL (`RUST_MODEL_NAME_LEN` in the C
/// header). Any path fits (`VFS_MAX_PATH`); the C entry points refuse a longer
/// name, because cut it could be another model's (#1882).
pub const MODEL_NAME_LEN: usize = 128;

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
    pub load_id: u64,     // this load or swap and no other; never 0
    pub node_count: u32,
    pub input_count: u32,
    pub output_count: u32,
    pub pinned: u8,       // 1 if pinned, 0 if evictable (#37)
    pub _pad2: [u8; 3],
    pub use_count: u32,   // Number of inference calls (#37)
    pub last_used_ms: u32, // ms since boot of last access (#37)
}

// As the C header asserts it for RustModelInfo.
const _: () = assert!(core::mem::size_of::<ModelInfoC>() == 192);

impl ModelInfoC {
    pub const EMPTY: Self = Self {
        name: [0; MODEL_NAME_LEN],
        format: 0,
        _pad: [0; 3],
        param_count: 0,
        weight_size: 0,
        workspace_size: 0,
        load_id: 0,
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
    last_load_id: u64,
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
            last_load_id: 0,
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

/// Bytes an initializer takes in the weight block, 0 if it is not copied there.
/// Its shape and data have to agree (`data_matches_shape`), so nothing overflows.
fn loaded_size(t: &TensorInfo) -> usize {
    let has_data = t.raw_data.is_some() || t.float_data.is_some() || t.int64_data.is_some();
    match t.data_type {
        _ if !has_data => 0,
        // The engine reads every weight as FP32 (a Reshape target as int64).
        // One-byte elements would be read four times past their end, and the
        // size of an unknown type was not checked, so neither is bound.
        OnnxDataType::UInt8 | OnnxDataType::Int8 | OnnxDataType::Unknown => 0,
        // Widened to FP32.
        OnnxDataType::Float16 => t.num_elements() * 4,
        _ => t.num_elements() * t.data_type.element_size(),
    }
}

/// The first arithmetic operator that uses a weight which is not FP32 or FP16,
/// directly or through Reshape and Flatten nodes, and whether that is one of the
/// integer types. The engine would take the weight's bits for FP32 values.
fn wrong_weight_type(parsed: &ParsedOnnx, graph: &OperatorGraph) -> Option<LoadError> {
    let nodes = &graph.nodes[..graph.node_count];
    // Per node: its output is such a weight, passed on (`Some(integer)`).
    let mut passed_on = [None; MAX_GRAPH_NODES];
    for (i, node) in nodes.iter().enumerate() {
        let wrong = |name: &TensorName| {
            let weight = parsed.initializers[..parsed.initializer_count].iter()
                .find(|t| t.name.as_bytes() == name.as_bytes());
            match weight.map(|t| t.data_type) {
                Some(OnnxDataType::Float | OnnxDataType::Float16) => None,
                Some(ty) => Some(ty != OnnxDataType::Unknown),
                None => (0..i).rev()
                    .find(|&j| nodes[j].outputs[0].as_bytes() == name.as_bytes())
                    .and_then(|j| passed_on[j]),
            }
        };
        let mut inputs = node.inputs[..node.input_count as usize].iter();
        if node.op_type.is_arithmetic() {
            if let Some(integer) = inputs.find_map(wrong) {
                return Some(LoadError::WeightType { op: node.op_type, integer });
            }
        } else if matches!(node.op_type, OpType::Reshape | OpType::Flatten) {
            passed_on[i] = inputs.next().and_then(wrong);
        }
    }
    None
}

/// Parse an ONNX buffer and check all that can be checked without memory for
/// the model.
fn check_onnx(data: &[u8]) -> Result<(ParsedOnnx<'_>, OperatorGraph), LoadError> {
    let parsed = onnx_parser::parse_onnx(data)?;
    let graph = onnx_parser::build_graph(&parsed)?;
    let initializers = &parsed.initializers[..parsed.initializer_count];
    if !initializers.iter().all(|t| t.data_matches_shape()) {
        return Err(LoadError::CorruptedData);
    }
    if let Some(e) = wrong_weight_type(&parsed, &graph) {
        return Err(e);
    }
    // The pool hands out one block whatever the request (#1395).
    let bytes = initializers.iter().map(loaded_size).fold(0, usize::saturating_add);
    if bytes > mm::BLOCK_SIZE {
        return Err(LoadError::WeightsTooLarge { bytes });
    }
    if parsed.total_weight_size_expanded() == 0 {
        return Err(LoadError::InvalidFormat);
    }
    Ok((parsed, graph))
}

/// Why `data` can't be loaded, for the user. Call it after a load or swap of
/// `data` failed: it repeats the checks, so that the reason of one caller can't
/// be mistaken for another's.
pub fn load_failure(data: &[u8]) -> LoadError {
    // A sound file: no memory, or no free slot.
    check_onnx(data).err().unwrap_or(LoadError::AllocFailed)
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
    let (parsed, graph) = check_onnx(data)?;
    let total_weight_size = parsed.total_weight_size_expanded();

    let weights = mm::alloc_weights(total_weight_size)?;
    // Pinned while this function writes the weights through `weight_ptr`.
    // Another task's allocation from a full pool could otherwise evict the
    // block, get its slot, and have it overwritten by the rest of the copy.
    // An error path frees the block with the pin: it goes back when the pin
    // drops.
    let _pin = mm::model_mem::BlockPin::new(weights)?;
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
        if loaded_size(tensor) == 0 {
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
        // `check_onnx` compared the size of all weights with the block;
        // the block's size is here too because this is what the copy relies on.
        match offset.checked_add(stored_size) {
            Some(end) if end <= total_weight_size.min(mm::BLOCK_SIZE) => {}
            _ => {
                let _ = mm::free(weights);
                return Err(LoadError::CorruptedData);
            }
        }

        // SAFETY: weight_ptr is valid for BLOCK_SIZE bytes from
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
///
/// A `kill` of the task (a `model preload`) waits until the model is in the
/// registry or its blocks are free again: a block that no entry names stays
/// allocated, and here also pinned, until a reboot, and no pool resize would
/// be possible.
pub fn load_model(name: &[u8], data: &[u8]) -> Result<usize, LoadError> {
    load_model_with_id(name, data).map(|(idx, _)| idx)
}

/// As [`load_model`], with this load's `ModelInfoC::load_id`. Read later, the
/// slot could have another load already.
pub fn load_model_with_id(name: &[u8], data: &[u8]) -> Result<(usize, u64), LoadError> {
    // None: the task is about to end.
    crate::kernel_ffi::kill_deferred(|| load_in_kill_section(name, data))
        .unwrap_or(Err(LoadError::AllocFailed))
}

fn load_in_kill_section(name: &[u8], data: &[u8]) -> Result<(usize, u64), LoadError> {
    // Also for `kill <pid> <ms>` with a shorter wait.
    crate::kernel_ffi::set_kill_bound_ms(crate::kernel_ffi::KILL_BOUND_LONG_MS);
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
                    reg.last_load_id += 1;
                    entry.info.load_id = reg.last_load_id;
                    entry.active = true;
                    entry.last_used = crate::kernel_ffi::get_time_ns();
                    entry.backend_kind = BackendKind::CpuOnnx;
                    reg.entries[idx] = entry;
                    Ok((idx, reg.last_load_id))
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
/// **In-flight inferences are safe.** `run_inference` holds a
/// `ModelLease` on the graph, weights and workspace it started with, and
/// the GPU map/unmap helpers a `WeightLease`. The `mm::free` calls at the
/// bottom of this function only drop the registry's reference; the old
/// blocks go back to the pools, or become evictable, when the last lease
/// drops.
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
///
/// A `kill` of the task waits for the end of the swap, as in `load_model`.
pub fn swap_model(index: usize, name: &[u8], data: &[u8]) -> Result<(), LoadError> {
    crate::kernel_ffi::kill_deferred(|| swap_in_kill_section(index, name, data))
        .unwrap_or(Err(LoadError::AllocFailed))
}

fn swap_in_kill_section(index: usize, name: &[u8], data: &[u8]) -> Result<(), LoadError> {
    crate::kernel_ffi::set_kill_bound_ms(crate::kernel_ffi::KILL_BOUND_LONG_MS);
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
                reg.last_load_id += 1;
                entry.info.load_id = reg.last_load_id;
                entry.last_used = crate::kernel_ffi::get_time_ns();
                entry.use_count = 0;
                Ok((old_weights, old_workspace))
            }
        }
    };

    match outcome {
        Ok((old_w, old_ws)) => {
            // Free the OLD allocations. An inference that leased them
            // keeps them until it ends.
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

/// Pins a model's weight block for a caller that holds a raw pointer into
/// it. An `unload`, `swap_model` or eviction meanwhile leaves the block in
/// place; it goes back to the pool once the last lease drops.
pub struct WeightLease(BlockPin);

impl WeightLease {
    /// Acquire a lease on the given model slot. Returns `None` if the
    /// slot is empty or its weights were evicted.
    pub fn acquire(index: usize) -> Option<Self> {
        with_entry(index, |e| BlockPin::new(e.weights).ok()).map(Self)
    }

    /// The leased block, for `mm::get_ptr` while the lease lives.
    pub fn handle(&self) -> ModelHandle {
        self.0.handle()
    }
}

/// Everything an inference takes from its registry slot, read under one hold
/// of the registry lock, so all of it belongs to one model (#1694). The
/// memory stays the inference's own until the lease drops, whatever happens
/// to the slot meanwhile.
///
/// A task killed during its inference never drops its lease: that model's two
/// blocks (4 MB) stay allocated until a reboot. It is one pair at most,
/// because the engine lock is not released either (#1500).
pub struct ModelLease {
    pub weights: BlockPin,
    /// `None` if the workspace was already evicted (#1763).
    pub workspace: Option<BlockPin>,
    name: [u8; MODEL_NAME_LEN],
    /// The per-model GPU switch.
    pub gpu_dispatch_enabled: bool,
}

impl ModelLease {
    /// Lease the model at `index` and copy its graph and weight table. They go
    /// straight to the caller's buffers: about 10 KB is too much for the stack.
    /// `None` if the slot is empty or the weights were evicted.
    pub fn acquire(index: usize, graph: &mut OperatorGraph, weight_table: &mut WeightTable)
                   -> Option<Self> {
        with_entry(index, |e| {
            let weights = BlockPin::new(e.weights).ok()?;
            // SAFETY: both are plain data without drop glue, and the caller's
            // buffers cannot overlap the registry.
            unsafe {
                core::ptr::copy_nonoverlapping(&e.graph, graph, 1);
                core::ptr::copy_nonoverlapping(&e.weight_table, weight_table, 1);
            }
            Some(Self {
                weights,
                workspace: BlockPin::new(e.workspace).ok(),
                name: e.name,
                gpu_dispatch_enabled: e.gpu_dispatch_enabled,
            })
        })
    }

    /// The model's name, without the padding.
    pub fn name(&self) -> &[u8] {
        let len = self.name.iter().position(|&b| b == 0).unwrap_or(self.name.len());
        &self.name[..len]
    }
}

/// Run `f` on a loaded model's entry, under the registry lock. `None` if the
/// slot is empty.
fn with_entry<T>(index: usize, f: impl FnOnce(&LoadedModelEntry) -> Option<T>) -> Option<T> {
    let _g = LOCK.lock_yielding();
    // SAFETY: LOCK held — exclusive access to REGISTRY.
    let reg = unsafe { &*REGISTRY.get() };
    if index >= MAX_MODELS {
        return None;
    }
    // SYS_INFER's model index comes here from a user process: masked after
    // the check, so a mispredicted check cannot index past the table
    // (nospec.rs, #1673).
    let index = crate::nospec::index_nospec(index, MAX_MODELS);
    Some(&reg.entries[index]).filter(|e| e.active).and_then(f)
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
    find_by_name_with_id(name).map(|(idx, _)| idx)
}

/// As [`find_by_name`], with the `ModelInfoC::load_id` of the model found.
pub fn find_by_name_with_id(name: &[u8]) -> Option<(usize, u64)> {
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
                    found = Some((i, entry.info.load_id));
                    break;
                }
            }
        }
        found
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
    pub(crate) const RAW_DATA: u64 = 9;
    pub(crate) const FLOAT: u64 = 1;
    pub(crate) const UINT8: u64 = 2;
    pub(crate) const INT8: u64 = 3;
    pub(crate) const INT32: u64 = 6;
    pub(crate) const INT64: u64 = 7;
    pub(crate) const BOOL: u64 = 9;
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

    /// #1882: names alike in their first 31 bytes are two models, and a list
    /// shows each name whole. Each load and swap has an id of its own (#1869).
    #[test]
    fn long_names_are_kept_whole() {
        crate::mm::model_mem::ensure_pools_for_tests();
        super::init();
        let one = floats(&[1.0]);
        let w = init("w", FLOAT, &[1, 1], Some((FLOAT_DATA, &one)));
        let m = model("Relu", &["x"], &[1, 1], &[w]);
        let (a, b) = (b"/mnt/files/models/long-name-test-a.onnx",
                      b"/mnt/files/models/long-name-test-b.onnx");
        let ia = load_model(a, &m).expect("load a");
        assert_eq!(find_by_name(a), Some(ia));
        assert_eq!(find_by_name(b), None);
        let ib = load_model(b, &m).expect("load b");
        assert_eq!(find_by_name(b), Some(ib));
        assert_eq!(find_by_name(a), Some(ia));
        assert_eq!(find_by_name(&a[..31]), None);
        let (info_a, info_b) = (get_info(ia).unwrap(), get_info(ib).unwrap());
        assert_eq!(&info_a.name[..a.len() + 1], b"/mnt/files/models/long-name-test-a.onnx\0");
        assert_eq!(&info_b.name[..b.len() + 1], b"/mnt/files/models/long-name-test-b.onnx\0");
        assert!(info_a.load_id != 0 && info_b.load_id != 0 && info_a.load_id != info_b.load_id);
        swap_model(ia, b"/mnt/files/models/long-name-test-c.onnx", &m).expect("swap");
        assert_eq!(find_by_name(a), None);
        let swapped = get_info(ia).unwrap().load_id;
        assert!(swapped != info_a.load_id && swapped != info_b.load_id);
        assert_eq!(find_by_name_with_id(b), Some((ib, info_b.load_id)));
        assert_eq!(find_by_name(b"/mnt/files/models/long-name-test-c.onnx"), Some(ia));
        unload_model(ia).expect("unload");
        unload_model(ib).expect("unload");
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
    /// unknown size must not reach it: it would read four bytes for each. A
    /// node that computes with one is refused at load (#1726).
    #[test]
    fn narrow_types_are_not_bound() {
        for ty in [UINT8, INT8, BOOL] {
            let w = init("w", ty, &[2, 1], Some((RAW_DATA, &[1, 2])));
            assert!(load(&model("MatMul", &["x", "w"], &[1, 2], &[w.clone()])).is_err(), "type {}", ty);
            // Beside it one that is bound, or the model has no weights.
            let one = init("o", FLOAT, &[1], Some((RAW_DATA, &floats(&[1.0]))));
            let idx = load(&model("Flatten", &["w"], &[1, 2], &[w, one])).expect("load");
            let (x, mut y) = ([1.0f32, 2.0], [0.0f32; 2]);
            // SAFETY: both arrays are live and sized as passed.
            let r = unsafe { run_inference(idx, x.as_ptr(), 2, y.as_mut_ptr(), 2) };
            unload_model(idx).expect("unload");
            assert_eq!(r, Err(crate::inference::engine::EngineError::WeightNotFound), "type {}", ty);
        }
    }

    /// #1726: weights in another file. An `external_data` entry beside data of
    /// the tensor's own is a leftover, unless `data_location` says otherwise.
    #[test]
    fn external_data_is_refused() {
        const EXTERNAL_DATA: u64 = 13;
        const DATA_LOCATION: u64 = 14;
        let one = floats(&[1.0]);
        let entry = bytes_field(EXTERNAL_DATA, &bytes_field(1, b"location"));
        let location = |v| int_field(DATA_LOCATION, v);
        let raw = bytes_field(RAW_DATA, &one);
        let float = bytes_field(FLOAT_DATA, &one);
        let external = Err(LoadError::ExternalData);
        for (what, fields, want) in [
            ("entry and location", [entry.clone(), location(1)].concat(), external),
            ("location first", [location(1), entry.clone()].concat(), external),
            ("location only", location(1), external),
            ("entry only", entry.clone(), external),
            ("entry and empty data", [entry.clone(), bytes_field(RAW_DATA, &[])].concat(), external),
            ("location and data", [raw.clone(), location(1)].concat(), external),
            ("default location", [raw.clone(), location(0)].concat(), Ok(())),
            ("leftover entry", [entry.clone(), raw.clone()].concat(), Ok(())),
            ("leftover entry, float_data", [float, entry, location(0)].concat(), Ok(())),
        ] {
            let t = [int_field(1, 1), int_field(2, FLOAT), bytes_field(8, b"t"), fields].concat();
            assert_eq!(load_with(bytes_field(5, &t)), want, "{}", what);
        }
        // The type does not matter: the message should still name the cause.
        let t = [int_field(1, 1), int_field(2, BOOL), location(1)].concat();
        assert_eq!(load_with(bytes_field(5, &t)), external);
    }

    /// ONNX allows one data field per tensor. An empty one does not hide the
    /// other, and typed data beside raw data gives the result it always gave.
    #[test]
    fn a_second_data_field_does_not_change_the_weights() {
        let (f, other) = (floats(&[3.0, 4.0]), floats(&[5.0, 6.0]));
        for (typed, raw) in [(&f[..], &[][..]), (&[], &f), (&f, &other)] {
            for swap in [false, true] {
                let mut fields = [bytes_field(FLOAT_DATA, typed), bytes_field(RAW_DATA, raw)];
                if swap {
                    fields.reverse();
                }
                let t = [int_field(1, 2), int_field(1, 1), int_field(2, FLOAT),
                         bytes_field(8, b"w"), fields.concat()].concat();
                assert_eq!(infer_matmul(bytes_field(5, &t)), Ok(11.0));
            }
        }
    }

    /// A `raw_data` length that the file does not hold, alone and with the
    /// lengths of the enclosing messages set to match.
    #[test]
    fn hostile_raw_data_lengths_are_refused() {
        let head = [int_field(1, 1), int_field(2, FLOAT), bytes_field(8, b"t")].concat();
        for len in [5u64, 0x7F, 1 << 31, 1 << 32, (1 << 32) + 4, i64::MAX as u64, u64::MAX - 3,
                    u64::MAX] {
            let t = [head.clone(), varint(RAW_DATA << 3 | 2), varint(len),
                     floats(&[1.0])].concat();
            assert_eq!(load_with(bytes_field(5, &t)), Err(LoadError::CorruptedData), "len {}", len);
            let t = [varint(5 << 3 | 2), varint(len), t].concat();
            assert_eq!(load(&bytes_field(7, &t)), Err(LoadError::CorruptedData), "outer {}", len);
        }
        // Another wire type is no data: a node that uses the tensor fails.
        let t = [head, int_field(RAW_DATA, 4)].concat();
        assert_eq!(load_with(bytes_field(5, &t)), Ok(()));
        // Every truncation of a good model gives an error or loads; none panics.
        let f = floats(&[3.0, 4.0]);
        let m = model("MatMul", &["x", "w"], &[1, 2], &[init("w", FLOAT, &[2, 1], Some((RAW_DATA, &f)))]);
        for n in 1..m.len() {
            if let Ok(idx) = load(&m[..n]) {
                unload_model(idx).expect("unload");
            }
        }
    }

    /// #1395: weights that fill one block load; more than that is refused and
    /// the block after it is untouched. FP16 weights count at their FP32 size,
    /// and tensors that are not copied do not count.
    #[test]
    fn weights_beyond_one_block_are_refused() {
        crate::mm::model_mem::ensure_pools_for_tests();
        // The model gets the lower one of two adjacent blocks.
        let mut blocks: Vec<_> = (0..2).map(|_| mm::alloc_weights(1).expect("alloc")).collect();
        blocks.sort_by_key(|&h| mm::get_ptr(h).expect("ptr") as usize);
        let (low, next) = (mm::get_ptr(blocks[0]).unwrap(), mm::get_ptr(blocks[1]).unwrap());
        assert_eq!(next as usize - low as usize, mm::BLOCK_SIZE);
        // SAFETY: this test holds the block.
        unsafe { core::ptr::write_bytes(next, 0x55, mm::BLOCK_SIZE) };
        mm::free(blocks[0]).expect("free");
        let free = mm::weight_pool_stats().free_blocks;

        let raw = vec![0xAAu8; mm::BLOCK_SIZE + 8];
        let too_large = |bytes| Err(LoadError::WeightsTooLarge { bytes });
        let mut results = Vec::new();
        for (ty, size, stored) in [(FLOAT, 4, 4), (FLOAT16, 2, 4), (INT64, 8, 8), (UINT8, 1, 0)] {
            // `load_with` adds a tensor of four bytes before this one.
            let fits = (mm::BLOCK_SIZE - 4) / if stored == 0 { size } else { stored };
            for n in [fits, fits + 1] {
                let t = init("t", ty, &[n as i64], Some((RAW_DATA, &raw[..n * size])));
                let bytes = 4 + n * stored;
                let want = if bytes > mm::BLOCK_SIZE { too_large(bytes) } else { Ok(()) };
                results.push((ty, n, want, load_with(t)));
            }
        }
        // One byte above is no whole element; two tensors add up.
        let t = init("t", FLOAT, &[(mm::BLOCK_SIZE / 4 - 1) as i64],
                     Some((RAW_DATA, &raw[..mm::BLOCK_SIZE - 3])));
        results.push((FLOAT, 0, Err(LoadError::CorruptedData), load_with(t)));
        let first = init("a", FLOAT, &[1 << 18], Some((RAW_DATA, &raw[..1 << 20])));
        let second = init("b", FLOAT, &[1 << 18], Some((RAW_DATA, &raw[..1 << 20])));
        results.push((FLOAT, 2 << 18, too_large(mm::BLOCK_SIZE + 4), load_with([first, second].concat())));
        // SAFETY: as above.
        let intact = unsafe { core::slice::from_raw_parts(next, mm::BLOCK_SIZE) }
            .iter().all(|&b| b == 0x55);
        let free_after = mm::weight_pool_stats().free_blocks;
        mm::free(blocks[1]).expect("free");

        for (ty, n, want, r) in results {
            assert_eq!(r, want, "type {} x {}", ty, n);
        }
        assert!(intact);
        assert_eq!(free_after, free, "a refused model keeps no block");
    }

    /// A load writes the weights through a raw pointer, so nothing may evict
    /// the block before the load is done with it, and a kill must not leave
    /// the pin behind. The policy of the full workspace pool runs inside the
    /// load, after the copy, and looks. The same for a swap.
    #[cfg(feature = "ai_eviction")]
    #[test]
    fn a_load_pins_the_weights_it_writes() {
        use crate::mm::eviction::{self, BlockMeta, EvictionPolicy, PoolType};
        use core::sync::atomic::{AtomicUsize, Ordering};
        use crate::test_ffi_stubs::{kill_section_bound_ms, kill_section_depth};
        static EVICTABLE: AtomicUsize = AtomicUsize::new(usize::MAX);
        static KILL_DEPTH: AtomicUsize = AtomicUsize::new(0);
        struct Look;
        impl EvictionPolicy for Look {
            fn select_victim(&mut self, _: &[BlockMeta]) -> usize {
                let weights = mm::model_mem::snapshot_evictable_blocks().iter()
                    .filter(|b| b.pool_type == PoolType::Weight).count();
                EVICTABLE.store(weights, Ordering::SeqCst);
                // Counted only if the section also has the long bound.
                let long = kill_section_bound_ms() == crate::kernel_ffi::KILL_BOUND_LONG_MS;
                KILL_DEPTH.store(if long { kill_section_depth() } else { 0 }, Ordering::SeqCst);
                0
            }
            fn name(&self) -> &'static str { "Look" }
        }

        mm::model_mem::ensure_pools_for_tests();
        for i in 0..MAX_MODELS {
            let _ = unload_model(i);
        }
        mm::model_mem::free_all_blocks_for_tests();
        let blocks: Vec<_> = (0..mm::workspace_pool_stats().total_blocks)
            .map(|_| mm::alloc_workspace(1).expect("alloc")).collect();
        eviction::set_eviction_policy_for_pool(PoolType::Workspace, alloc::boxed::Box::new(Look));
        let one = floats(&[1.0]);
        let file = model("Flatten", &["x"], &[1, 1], &[init("w", FLOAT, &[1, 1], Some((FLOAT_DATA, &one)))]);
        let r = load(&file);
        let in_load = (EVICTABLE.load(Ordering::SeqCst), KILL_DEPTH.swap(0, Ordering::SeqCst));
        // The model's own old weights are the one evictable block.
        let swapped = r.and_then(|idx| swap_model(idx, b"swapped", &file));
        let in_swap = (EVICTABLE.load(Ordering::SeqCst), KILL_DEPTH.load(Ordering::SeqCst));
        eviction::reset_to_default();
        let idx = r.expect("load");
        swapped.expect("swap");
        assert_eq!((in_load, in_swap), ((0, 1), (1, 1)));
        assert_eq!(kill_section_depth(), 0);
        // The pin is gone with the load: an idle model is evictable.
        let after = mm::model_mem::snapshot_evictable_blocks().iter()
            .filter(|b| b.pool_type == PoolType::Weight).count();
        unload_model(idx).expect("unload");
        for b in blocks {
            let _ = mm::free(b);
        }
        assert_eq!(after, 1);
        assert_eq!(mm::weight_pool_stats().allocated_blocks, 0);
    }

    /// FP16 values of every exponent; those below 0.5 used to overflow a
    /// subtraction, which stops a debug build.
    #[test]
    fn fp16_widens_at_every_exponent() {
        for e in 1..=30i32 {
            assert_eq!(fp16_to_f32((e as u16) << 10), 2.0f32.powi(e - 15), "exponent {}", e);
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
