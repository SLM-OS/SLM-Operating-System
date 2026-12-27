//! Inference engine — walks an OperatorGraph and executes operators.
//!
//! The engine resolves tensor names to data pointers using a flat binding table,
//! dispatches each operator, and manages intermediate tensor memory via the
//! workspace bump allocator.

use core::cell::UnsafeCell;
use core::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use crate::sync::RtLock;
use crate::loader::graph::*;
use crate::loader::registry;
use crate::mm;
use crate::kernel_ffi;
use super::tensor::Tensor;
use super::workspace::BumpAllocator;
use super::ops;

/// Maximum named tensors tracked during inference.
const MAX_BINDINGS: usize = 32;

// =============================================================================
// Inference Statistics
// =============================================================================

/// Inference performance statistics (thread-safe via atomics).
#[repr(C)]
#[derive(Debug)]
pub struct InferenceStats {
    pub total_inferences: u64,
    pub total_time_ns: u64,
    pub min_time_ns: u64,
    pub max_time_ns: u64,
    pub last_time_ns: u64,
    pub errors: u64,
}

/// Atomic counters for inference stats.
static STATS_TOTAL: AtomicU64 = AtomicU64::new(0);
static STATS_TIME: AtomicU64 = AtomicU64::new(0);
static STATS_MIN: AtomicU64 = AtomicU64::new(u64::MAX);
static STATS_MAX: AtomicU64 = AtomicU64::new(0);
static STATS_LAST: AtomicU64 = AtomicU64::new(0);
static STATS_ERRORS: AtomicU64 = AtomicU64::new(0);

/// Get a snapshot of inference statistics.
pub fn get_stats() -> InferenceStats {
    let min = STATS_MIN.load(Ordering::Relaxed);
    InferenceStats {
        total_inferences: STATS_TOTAL.load(Ordering::Relaxed),
        total_time_ns: STATS_TIME.load(Ordering::Relaxed),
        min_time_ns: if min == u64::MAX { 0 } else { min },
        max_time_ns: STATS_MAX.load(Ordering::Relaxed),
        last_time_ns: STATS_LAST.load(Ordering::Relaxed),
        errors: STATS_ERRORS.load(Ordering::Relaxed),
    }
}

/// Record a successful inference.
fn record_inference(elapsed_ns: u64) {
    STATS_TOTAL.fetch_add(1, Ordering::Relaxed);
    STATS_TIME.fetch_add(elapsed_ns, Ordering::Relaxed);
    STATS_LAST.store(elapsed_ns, Ordering::Relaxed);

    // Update min (CAS loop)
    let mut cur = STATS_MIN.load(Ordering::Relaxed);
    while elapsed_ns < cur {
        match STATS_MIN.compare_exchange_weak(cur, elapsed_ns, Ordering::Relaxed, Ordering::Relaxed) {
            Ok(_) => break,
            Err(actual) => cur = actual,
        }
    }

    // Update max (CAS loop)
    cur = STATS_MAX.load(Ordering::Relaxed);
    while elapsed_ns > cur {
        match STATS_MAX.compare_exchange_weak(cur, elapsed_ns, Ordering::Relaxed, Ordering::Relaxed) {
            Ok(_) => break,
            Err(actual) => cur = actual,
        }
    }
}

fn record_error() {
    STATS_ERRORS.fetch_add(1, Ordering::Relaxed);
}

// =============================================================================
// Per-operator profiling (#56)
// =============================================================================

/// Number of buckets in the per-operator profile table.
///
/// One bucket per known `OpType` variant plus one for `OpType::Unknown`,
/// so a graph with an unhandled op still gets counted instead of being
/// silently lost. `op_type_to_index` maps the enum onto this index space.
pub const PROFILE_NUM_OPS: usize = 18;

/// One row of the per-operator profile snapshot.
///
/// `op_type` is the same `u8` discriminant the engine stores in
/// `GraphNode.op_type` (so the C side can label rows without copying
/// any strings across the FFI). `count == 0` means the op never ran in
/// the current measurement window.
///
/// Layout MUST match `RustOpProfileEntry` in `kernel/include/slm_ffi.h`.
/// `#[repr(C)]` on a `(u8, u64, ...)` would natively pad 7 bytes after
/// `op_type` anyway, but the explicit `_pad` field documents the
/// guarantee and lets the snapshot writer zero-init the bytes (no
/// kernel-stack contents leak across the FFI to the shell printer).
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct OpProfileEntry {
    pub op_type: u8,
    /// Explicit padding for FFI layout parity with
    /// `RustOpProfileEntry` in `kernel/include/slm_ffi.h`. Treat as
    /// private — `pub` only because `#[repr(C)]` requires all fields
    /// be visible to layout consumers; `#[doc(hidden)]` keeps it out
    /// of rustdoc so consumers aren't tempted to read or write it.
    #[doc(hidden)]
    pub _pad: [u8; 7],
    pub count: u64,
    pub total_ns: u64,
    pub min_ns: u64,
    pub max_ns: u64,
    // PMU sums (#871). Zero on x86-64 (#870) and on QEMU TCG (event
    // counters not modelled). See `kernel/include/slm_ffi.h` for the
    // bucket-to-event mapping.
    pub cache_misses: u64,
    pub l2_misses: u64,
    pub instructions_retired: u64,
    pub branch_mispredictions: u64,
    pub cache_references: u64,
    pub backend_stalls: u64,
    pub cycles: u64,
}

impl OpProfileEntry {
    pub const EMPTY: Self = Self {
        op_type: 0,
        _pad: [0; 7],
        count: 0,
        total_ns: 0,
        min_ns: 0,
        max_ns: 0,
        cache_misses: 0,
        l2_misses: 0,
        instructions_retired: 0,
        branch_mispredictions: 0,
        cache_references: 0,
        backend_stalls: 0,
        cycles: 0,
    };
}

static OP_PROFILE_ENABLED: AtomicBool = AtomicBool::new(false);

// One `AtomicU64` per (bucket, field). Split arrays (rather than an
// `[OpProfileEntry; N]` struct) so that the hot path can update a
// single field without a CAS-the-whole-struct dance.
static PROF_COUNT: [AtomicU64; PROFILE_NUM_OPS] = {
    const Z: AtomicU64 = AtomicU64::new(0);
    [Z; PROFILE_NUM_OPS]
};
static PROF_TOTAL_NS: [AtomicU64; PROFILE_NUM_OPS] = {
    const Z: AtomicU64 = AtomicU64::new(0);
    [Z; PROFILE_NUM_OPS]
};
static PROF_MIN_NS: [AtomicU64; PROFILE_NUM_OPS] = {
    const M: AtomicU64 = AtomicU64::new(u64::MAX);
    [M; PROFILE_NUM_OPS]
};
static PROF_MAX_NS: [AtomicU64; PROFILE_NUM_OPS] = {
    const Z: AtomicU64 = AtomicU64::new(0);
    [Z; PROFILE_NUM_OPS]
};
// PMU per-bucket accumulators (#871). Same shape as the timing fields;
// snapshot reads use Relaxed loads, recorder uses fetch_add.
const fn z_arr() -> [AtomicU64; PROFILE_NUM_OPS] {
    const Z: AtomicU64 = AtomicU64::new(0);
    [Z; PROFILE_NUM_OPS]
}
static PROF_CACHE_MISSES: [AtomicU64; PROFILE_NUM_OPS] = z_arr();
static PROF_L2_MISSES: [AtomicU64; PROFILE_NUM_OPS] = z_arr();
static PROF_INST_RETIRED: [AtomicU64; PROFILE_NUM_OPS] = z_arr();
static PROF_BR_MISPRED: [AtomicU64; PROFILE_NUM_OPS] = z_arr();
static PROF_CACHE_REFS: [AtomicU64; PROFILE_NUM_OPS] = z_arr();
static PROF_BACKEND_STALLS: [AtomicU64; PROFILE_NUM_OPS] = z_arr();
static PROF_CYCLES: [AtomicU64; PROFILE_NUM_OPS] = z_arr();

/// Map an `OpType` discriminant into the `[0, PROFILE_NUM_OPS)` index
/// space the profile arrays use. `OpType::Unknown` is intentionally
/// folded onto the last slot rather than being dropped on the floor.
fn op_type_to_index(op: OpType) -> usize {
    match op {
        OpType::MatMul => 0,
        OpType::Add => 1,
        OpType::Relu => 2,
        OpType::Softmax => 3,
        OpType::LayerNorm => 4,
        OpType::Reshape => 5,
        OpType::Transpose => 6,
        OpType::Gather => 7,
        OpType::Concat => 8,
        OpType::Unsqueeze => 9,
        OpType::Gemm => 10,
        OpType::Flatten => 11,
        OpType::Shape => 12,
        OpType::Constant => 13,
        OpType::Cast => 14,
        OpType::Conv => 15,
        OpType::MaxPool => 16,
        OpType::Unknown => 17,
    }
}

/// Reverse of `op_type_to_index` — used by snapshot consumers to label
/// rows with the original `OpType` discriminant.
fn index_to_op_type_u8(i: usize) -> u8 {
    match i {
        0 => OpType::MatMul as u8,
        1 => OpType::Add as u8,
        2 => OpType::Relu as u8,
        3 => OpType::Softmax as u8,
        4 => OpType::LayerNorm as u8,
        5 => OpType::Reshape as u8,
        6 => OpType::Transpose as u8,
        7 => OpType::Gather as u8,
        8 => OpType::Concat as u8,
        9 => OpType::Unsqueeze as u8,
        10 => OpType::Gemm as u8,
        11 => OpType::Flatten as u8,
        12 => OpType::Shape as u8,
        13 => OpType::Constant as u8,
        14 => OpType::Cast as u8,
        15 => OpType::Conv as u8,
        16 => OpType::MaxPool as u8,
        _ => OpType::Unknown as u8,
    }
}

/// Enable or disable per-op profiling. When disabled, `execute_node`
/// takes the same fast path it did before #56 (single match dispatch,
/// no timestamps). When enabled, every op invocation pays two CNTPCT
/// reads + one `fetch_add` triple — measured at ~250 ns/op on Pi 5,
/// negligible against op latencies in the µs range but enough that the
/// flag stays opt-in.
pub fn op_profile_set_enabled(enabled: bool) {
    OP_PROFILE_ENABLED.store(enabled, Ordering::Relaxed);
}

pub fn op_profile_is_enabled() -> bool {
    OP_PROFILE_ENABLED.load(Ordering::Relaxed)
}

/// Zero every bucket. `min_ns` resets to `u64::MAX` so the first
/// recorded sample wins the CAS unconditionally; the snapshot getter
/// reports it as 0 if `count == 0`.
///
/// **Not atomic** with respect to a concurrent `op_profile_record`:
/// a record interleaved with the reset can yield COUNT=0 while
/// TOTAL/MIN/MAX still carry pre-reset data (or vice-versa). The
/// intended usage is `reset` → run the workload → `snapshot`; the
/// engine's `ENGINE_LOCK` already serialises ops in practice so an
/// interleaving is only possible if the operator runs `model profile
/// reset` mid-bench, which is a user-error pattern.
pub fn op_profile_reset() {
    for i in 0..PROFILE_NUM_OPS {
        PROF_COUNT[i].store(0, Ordering::Relaxed);
        PROF_TOTAL_NS[i].store(0, Ordering::Relaxed);
        PROF_MIN_NS[i].store(u64::MAX, Ordering::Relaxed);
        PROF_MAX_NS[i].store(0, Ordering::Relaxed);
        PROF_CACHE_MISSES[i].store(0, Ordering::Relaxed);
        PROF_L2_MISSES[i].store(0, Ordering::Relaxed);
        PROF_INST_RETIRED[i].store(0, Ordering::Relaxed);
        PROF_BR_MISPRED[i].store(0, Ordering::Relaxed);
        PROF_CACHE_REFS[i].store(0, Ordering::Relaxed);
        PROF_BACKEND_STALLS[i].store(0, Ordering::Relaxed);
        PROF_CYCLES[i].store(0, Ordering::Relaxed);
    }
}

/// PMU counter snapshot captured at op start (#871). Built from the
/// FFI `slm_pmu_*` reads after `slm_pmu_reset`, so every field is a
/// delta-from-zero for the wrapped op.
///
/// On x86-64 and on platforms where the PMU has not been enabled on
/// the calling CPU, every field reads as zero — the harness records
/// zero per-op deltas and the snapshot consumer sees blank PMU columns
/// instead of garbage. This matches how QEMU TCG behaves (cycle counter
/// works but event counters return zero).
#[derive(Default, Clone, Copy)]
struct PmuSnapshot {
    cycles: u64,
    cache_misses: u64,
    l2_misses: u64,
    instructions_retired: u64,
    branch_mispredictions: u64,
    cache_references: u64,
    backend_stalls: u64,
}

impl PmuSnapshot {
    fn capture() -> Self {
        // SAFETY: every FFI call is a pure register read with no
        // pointer arguments. On platforms without a PMU the C wrappers
        // return zero.
        unsafe {
            Self {
                cycles: kernel_ffi::slm_pmu_read_cycles(),
                cache_misses: kernel_ffi::slm_pmu_read_event(0) as u64,
                l2_misses: kernel_ffi::slm_pmu_read_event(1) as u64,
                instructions_retired: kernel_ffi::slm_pmu_read_event(2) as u64,
                branch_mispredictions: kernel_ffi::slm_pmu_read_event(3) as u64,
                cache_references: kernel_ffi::slm_pmu_read_event(4) as u64,
                backend_stalls: kernel_ffi::slm_pmu_read_event(5) as u64,
            }
        }
    }
}

/// Record one op invocation. Called from `execute_node` only when
/// profiling is enabled — the caller does the enable check so that the
/// disabled path doesn't even read `OP_PROFILE_ENABLED`. The `pmu`
/// snapshot is the delta captured between `pmu_reset` and the
/// post-dispatch read.
fn op_profile_record(op_type: OpType, ns: u64, pmu: &PmuSnapshot) {
    let i = op_type_to_index(op_type);
    PROF_COUNT[i].fetch_add(1, Ordering::Relaxed);
    PROF_TOTAL_NS[i].fetch_add(ns, Ordering::Relaxed);
    let mut cur = PROF_MIN_NS[i].load(Ordering::Relaxed);
    while ns < cur {
        match PROF_MIN_NS[i].compare_exchange_weak(
            cur, ns, Ordering::Relaxed, Ordering::Relaxed,
        ) {
            Ok(_) => break,
            Err(actual) => cur = actual,
        }
    }
    cur = PROF_MAX_NS[i].load(Ordering::Relaxed);
    while ns > cur {
        match PROF_MAX_NS[i].compare_exchange_weak(
            cur, ns, Ordering::Relaxed, Ordering::Relaxed,
        ) {
            Ok(_) => break,
            Err(actual) => cur = actual,
        }
    }
    PROF_CACHE_MISSES[i].fetch_add(pmu.cache_misses, Ordering::Relaxed);
    PROF_L2_MISSES[i].fetch_add(pmu.l2_misses, Ordering::Relaxed);
    PROF_INST_RETIRED[i].fetch_add(pmu.instructions_retired, Ordering::Relaxed);
    PROF_BR_MISPRED[i].fetch_add(pmu.branch_mispredictions, Ordering::Relaxed);
    PROF_CACHE_REFS[i].fetch_add(pmu.cache_references, Ordering::Relaxed);
    PROF_BACKEND_STALLS[i].fetch_add(pmu.backend_stalls, Ordering::Relaxed);
    PROF_CYCLES[i].fetch_add(pmu.cycles, Ordering::Relaxed);
}

/// Copy at most `max_entries` rows into `out` (one per op bucket, in
/// fixed `op_type_to_index` order). Returns the number of rows written.
/// Caller is responsible for sizing `out` to at least `PROFILE_NUM_OPS`
/// entries when they want the full table.
///
/// **Not atomic across rows.** Each row's four fields (count, total,
/// min, max) are read with independent Relaxed loads, and the
/// row-to-row loop is not synchronised against
/// `op_profile_record`. A concurrent record can land between two
/// rows of the same snapshot. For a diagnostic profiler this is fine
/// — the inference engine serialises ops through `ENGINE_LOCK` so
/// the only "concurrent" recorder in practice is the very op the
/// shell command interleaves with, and the loop completes in tens of
/// nanoseconds. Do not use this snapshot for hard correctness checks.
///
/// # Safety
///
/// `out` must be writable for `min(max_entries, PROFILE_NUM_OPS)`
/// `OpProfileEntry` values and properly aligned.
pub unsafe fn op_profile_snapshot(
    out: *mut OpProfileEntry,
    max_entries: usize,
) -> usize {
    let n = core::cmp::min(max_entries, PROFILE_NUM_OPS);
    for i in 0..n {
        let count = PROF_COUNT[i].load(Ordering::Relaxed);
        let min = PROF_MIN_NS[i].load(Ordering::Relaxed);
        let entry = OpProfileEntry {
            op_type: index_to_op_type_u8(i),
            _pad: [0; 7],
            count,
            total_ns: PROF_TOTAL_NS[i].load(Ordering::Relaxed),
            // When no samples have been recorded, `min` is still
            // `u64::MAX` from reset. Surface 0 to the consumer so a
            // `model profile show` line for an unused op reads cleanly
            // instead of as a 64-bit poison value.
            min_ns: if count == 0 || min == u64::MAX { 0 } else { min },
            max_ns: PROF_MAX_NS[i].load(Ordering::Relaxed),
            cache_misses: PROF_CACHE_MISSES[i].load(Ordering::Relaxed),
            l2_misses: PROF_L2_MISSES[i].load(Ordering::Relaxed),
            instructions_retired: PROF_INST_RETIRED[i].load(Ordering::Relaxed),
            branch_mispredictions: PROF_BR_MISPRED[i].load(Ordering::Relaxed),
            cache_references: PROF_CACHE_REFS[i].load(Ordering::Relaxed),
            backend_stalls: PROF_BACKEND_STALLS[i].load(Ordering::Relaxed),
            cycles: PROF_CYCLES[i].load(Ordering::Relaxed),
        };
        unsafe { *out.add(i) = entry; }
    }
    n
}

/// Errors from the inference engine.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EngineError {
    ModelNotFound,
    WorkspaceExhausted,
    UnsupportedOp,
    ShapeMismatch,
    /// Shape dimensions multiplied past `usize::MAX` — malformed model input.
    ShapeOverflow,
    InvalidInput,
    WeightNotFound,
    InternalError,
}

/// A binding from a tensor name to its data.
#[derive(Clone, Copy)]
struct TensorBinding {
    name: TensorName,
    tensor: Tensor,
    active: bool,
}

impl TensorBinding {
    const EMPTY: Self = Self {
        name: TensorName::EMPTY,
        tensor: Tensor::EMPTY,
        active: false,
    };
}

/// CPU inference engine for a single model.
///
/// Uses a static buffer (~10KB) to avoid both stack overflow and heap
/// allocation issues. Only one inference can run at a time (spinlock).
pub struct InferenceEngine {
    graph: OperatorGraph,
    weight_table: WeightTable,
    weight_base: *const u8,
    workspace: BumpAllocator,
    bindings: [TensorBinding; MAX_BINDINGS],
    binding_count: usize,
    gpu_caps: super::gpu::GpuCapabilities,
    initialized: bool,
}

// SAFETY: InferenceEngine operates on kernel-managed memory.
// Access is serialized by ENGINE_LOCK.
unsafe impl Send for InferenceEngine {}
unsafe impl Sync for InferenceEngine {}

/// Static wrapper for the engine (same pattern as component/registry.rs).
#[repr(transparent)]
struct SyncWrapper<T>(UnsafeCell<T>);
unsafe impl<T> Sync for SyncWrapper<T> {}
impl<T> SyncWrapper<T> {
    const fn new(value: T) -> Self { SyncWrapper(UnsafeCell::new(value)) }
    fn get(&self) -> *mut T { self.0.get() }
}

static ENGINE: SyncWrapper<InferenceEngine> = SyncWrapper::new(InferenceEngine::empty());
/// Task context only, `RtLock::lock_yielding` (#1104): held across a
/// whole `run_inference` (CPU ops or a GPU fast path), so a contending
/// caller yields to the holder. Inference never runs from IRQs-off code.
static ENGINE_LOCK: RtLock = RtLock::new("inference::engine");

/// Who releases a lock taken by [`test_hold_engine_lock`]: the holder or
/// the test's rescue, never both (see `sync::test_hold`).
#[cfg(feature = "boot_test_hooks")]
static ENGINE_TEST_HOLD: crate::sync::test_hold::Handoff = crate::sync::test_hold::Handoff::new();

/// Kernel-test hook (`test_s5_syscall_infer_with_engine_lock_held`,
/// #1439): take `ENGINE_LOCK` from task context and keep it after
/// returning (the guard is forgotten), as a task preempted in the middle
/// of an inference would. The holder ends with
/// [`test_release_engine_lock`]; a rescue from another CPU uses
/// [`test_rescue_engine_lock`]. Boot-test builds only.
#[cfg(feature = "boot_test_hooks")]
pub fn test_hold_engine_lock() {
    core::mem::forget(ENGINE_LOCK.lock_yielding());
    ENGINE_TEST_HOLD.held();
}

/// The holder's release of a lock taken by [`test_hold_engine_lock`]: a
/// no-op if a rescue already released it.
#[cfg(feature = "boot_test_hooks")]
pub fn test_release_engine_lock() {
    if ENGINE_TEST_HOLD.holder_release() {
        // SAFETY: the handshake made this side the only releaser, and
        // the holder forgot its guard.
        unsafe { ENGINE_LOCK.force_unlock_for_test() };
    }
}

/// The test's rescue: from another CPU, free a waiter stuck behind a
/// holder that cannot run. Returns whether it released the lock (false:
/// the holder had already released it).
#[cfg(feature = "boot_test_hooks")]
pub fn test_rescue_engine_lock() -> bool {
    if ENGINE_TEST_HOLD.rescue() {
        // SAFETY: the handshake made this side the only releaser; the
        // holder touches no engine state while it holds the lock.
        unsafe { ENGINE_LOCK.force_unlock_for_test() };
        true
    } else {
        false
    }
}

/// Whether `ENGINE_LOCK` is held (kernel test diagnostics).
#[cfg(feature = "boot_test_hooks")]
pub fn test_engine_lock_held() -> bool {
    ENGINE_LOCK.is_locked()
}

impl InferenceEngine {
    const fn empty() -> Self {
        Self {
            graph: OperatorGraph::EMPTY,
            weight_table: WeightTable::EMPTY,
            weight_base: core::ptr::null(),
            workspace: BumpAllocator::empty(),
            bindings: [TensorBinding::EMPTY; MAX_BINDINGS],
            binding_count: 0,
            gpu_caps: super::gpu::GpuCapabilities::NONE,
            initialized: false,
        }
    }

    /// Take everything this engine needs from the registry: the graph and the
    /// weight table are copied here, the rest is in the lease. Must be called
    /// with ENGINE_LOCK held.
    fn lease(&mut self, model_index: usize) -> Result<registry::ModelLease, EngineError> {
        registry::ModelLease::acquire(model_index, &mut self.graph, &mut self.weight_table)
            .ok_or(EngineError::ModelNotFound)
    }

    /// Point the engine at the leased memory. The registry is not read again:
    /// the slot may hold another model by now (#1694). The lease must outlive
    /// the run.
    fn init(&mut self, lease: &registry::ModelLease) -> Result<(), EngineError> {
        let workspace_handle = lease.workspace.as_ref()
            .ok_or(EngineError::InternalError)?.handle();
        let weight_base = mm::get_ptr(lease.weights.handle())
            .ok_or(EngineError::InternalError)?;
        let ws_ptr = mm::get_ptr(workspace_handle)
            .ok_or(EngineError::InternalError)?;
        let ws_size = mm::get_size(workspace_handle)
            .unwrap_or(0);

        self.weight_base = weight_base as *const u8;
        self.workspace = BumpAllocator::new(ws_ptr, ws_size);
        self.binding_count = 0;
        self.gpu_caps = super::gpu::GpuCapabilities::detect();
        self.initialized = true;
        Ok(())
    }

    /// Create an engine for the given model, returning Err if model not found.
    ///
    /// This is a lightweight check — actual work happens in `run_inference`.
    pub fn new(model_index: usize) -> Result<(), EngineError> {
        // Just verify the model exists
        registry::get_graph(model_index).ok_or(EngineError::ModelNotFound)?;
        Ok(())
    }

    /// Run inference on FP32 input data.
    ///
    /// Returns the number of output floats written to `output`.
    pub fn run(
        &mut self,
        input: *const f32,
        input_len: usize,
        output: *mut f32,
        output_len: usize,
    ) -> Result<usize, EngineError> {
        self.run_batch(1, input, input_len, output, output_len)
    }

    /// Run inference treating `input` as a stack of `batch_size`
    /// samples laid out contiguously. Each declared graph input is
    /// bound with its first dimension overridden to `batch_size`; the
    /// per-sample element count is `declared_elements / declared_dim0`.
    ///
    /// `batch_size == 1` is equivalent to `run()` and is the path the
    /// existing FFI callers take.
    pub fn run_batch(
        &mut self,
        batch_size: usize,
        input: *const f32,
        input_len: usize,
        output: *mut f32,
        output_len: usize,
    ) -> Result<usize, EngineError> {
        if batch_size == 0 {
            return Err(EngineError::InvalidInput);
        }
        // Reset workspace and bindings
        self.workspace.reset();
        self.binding_count = 0;

        // Bind graph input(s)
        self.bind_graph_inputs(batch_size, input, input_len)?;

        // Bind all weights from the weight table
        self.bind_weights()?;

        // Execute nodes in topological order
        for i in 0..self.graph.node_count {
            #[cfg(test)]
            tests::before_node(i);
            self.execute_node(i)?;
        }

        // Copy graph output(s) to caller's buffer
        self.copy_output(output, output_len)
    }

    /// Bind graph input names to the provided input data.
    ///
    /// When `batch_size > 1`, the first dimension of every graph input
    /// is overridden from the declared value (usually 1) to
    /// `batch_size`. The remaining dimensions describe the per-sample
    /// shape, so `input_len` must equal `batch_size *
    /// per_sample_elements`. This is the only seam the batched
    /// dispatcher needs — every downstream op (Conv2D, MatMul, Gemm,
    /// Softmax, MaxPool, Reshape) already iterates over `input.dim(0)`
    /// and handles the batch dimension correctly.
    ///
    /// ASSUMPTION (load-bearing): every supported model declares the
    /// batch dimension at index 0 of its first input. The MNIST
    /// model and every other model SLM-OS loads today follow this
    /// convention; if a future model puts channels or another
    /// dimension first, this override silently corrupts the shape.
    /// Add a per-model "batch_dim_index" property and pass it
    /// through to break that assumption.
    fn bind_graph_inputs(
        &mut self,
        batch_size: usize,
        input: *const f32,
        input_len: usize,
    ) -> Result<(), EngineError> {
        if input.is_null() || input_len == 0 {
            return Err(EngineError::InvalidInput);
        }

        for i in 0..self.graph.input_count {
            let name = &self.graph.input_names[i];
            let shape = &self.graph.input_shapes[i];

            // Build shape array from TensorShape, overriding dim 0.
            let mut dims = [0u32; 8];
            let ndim = shape.ndim as usize;
            for d in 0..ndim {
                dims[d] = shape.dims[d];
            }
            if batch_size > 1 {
                if ndim == 0 {
                    return Err(EngineError::ShapeMismatch);
                }
                // Override the leading dimension with the actual batch
                // size. The declared value is typically 1 (training-
                // time batch dimension) or a dynamic placeholder.
                let bs_u32: u32 = u32::try_from(batch_size)
                    .map_err(|_| EngineError::ShapeOverflow)?;
                dims[0] = bs_u32;
            }

            let tensor = Tensor::new(input, &dims[..ndim]);

            // Verify element count matches the provided buffer. The
            // `> input_len` check catches under-sized buffers; the
            // debug_assert pins the stronger invariant that the caller
            // sized the buffer to exactly `batch_size * per_sample`
            // elements (oversized buffers technically still work but
            // are a sign of caller confusion — flag in debug builds).
            if tensor.num_elements() > input_len {
                return Err(EngineError::InvalidInput);
            }
            debug_assert_eq!(
                tensor.num_elements(),
                input_len,
                "bind_graph_inputs: input_len ({}) should match batch_size * per_sample ({})",
                input_len,
                tensor.num_elements()
            );

            self.bind(*name, tensor);
        }

        Ok(())
    }

    /// Bind all weight initializers from the weight table.
    fn bind_weights(&mut self) -> Result<(), EngineError> {
        for i in 0..self.weight_table.count {
            let entry = &self.weight_table.entries[i];

            // Build shape
            let mut dims = [0u32; 8];
            let ndim = entry.shape.ndim as usize;
            for d in 0..ndim {
                dims[d] = entry.shape.dims[d];
            }

            // Create tensor with appropriate elem_type
            let tensor = unsafe {
                let raw_ptr = self.weight_base.add(entry.offset as usize);
                match entry.shape.elem_type {
                    ElemType::Float16 => Tensor::new_fp16(raw_ptr as *const u16, &dims[..ndim]),
                    ElemType::Int64 => Tensor::new_int64(raw_ptr as *const i64, &dims[..ndim]),
                    _ => Tensor::new(raw_ptr as *const f32, &dims[..ndim]),
                }
            };
            self.bind(entry.name, tensor);
        }

        Ok(())
    }

    /// Execute a single graph node.
    ///
    /// Wraps the op dispatch in CNTPCT timestamps when per-op profiling
    /// is enabled (#56). The unwrapped path is unchanged when profiling
    /// is off: a single load of `OP_PROFILE_ENABLED` and a branch.
    fn execute_node(&mut self, node_idx: usize) -> Result<(), EngineError> {
        let node = self.graph.nodes[node_idx];

        if op_profile_is_enabled() {
            // Reset PMU counters so the post-op reads are absolute
            // per-op deltas — no subtraction-with-overflow corner case
            // even though event counters are only 32-bit. PMU pre-reset
            // is cheap (one MSR) compared to a typical op latency (µs+).
            // SAFETY: pure register write on the calling CPU; no-op on
            // platforms without PMU.
            unsafe { kernel_ffi::slm_pmu_reset(); }
            let start = kernel_ffi::get_time_ns();
            let result = self.dispatch_node(&node);
            let elapsed = kernel_ffi::get_time_ns().saturating_sub(start);
            let pmu = PmuSnapshot::capture();
            // Record the timing even on error so the profile reflects
            // wall-clock cost paid by the engine, not just successful
            // ops. Callers that want success-only numbers can filter
            // by `result.is_ok()` themselves.
            op_profile_record(node.op_type, elapsed, &pmu);
            result
        } else {
            self.dispatch_node(&node)
        }
    }

    /// Inner op dispatch, separated from `execute_node` so the
    /// profiling wrapper above can time it without the match having to
    /// be duplicated. The body is exactly what `execute_node` did
    /// before #56.
    fn dispatch_node(&mut self, node: &GraphNode) -> Result<(), EngineError> {
        match node.op_type {
            OpType::Reshape => self.exec_reshape(node),
            OpType::MatMul => {
                // Hybrid dispatch: try GPU for large MatMul, fall back to CPU
                let backend = super::gpu::select_backend(
                    OpType::MatMul,
                    self.estimate_input_elements(node),
                    &self.gpu_caps,
                );
                if backend == super::gpu::Backend::Gpu {
                    if self.exec_matmul_gpu(node).is_ok() {
                        return Ok(());
                    }
                }
                self.exec_matmul(node)
            }
            OpType::Add => self.exec_add(node),
            OpType::Relu => self.exec_relu(node),
            OpType::Softmax => self.exec_softmax(node),
            OpType::Gemm => self.exec_gemm(node),
            OpType::Flatten => self.exec_flatten(node),
            OpType::Conv => self.exec_conv(node),
            OpType::MaxPool => self.exec_maxpool(node),
            // Shape/Constant/Cast are handled implicitly (weights already bound)
            OpType::Shape | OpType::Constant | OpType::Cast | OpType::Unsqueeze => {
                // These ops produce values that should already be in the weight table
                // or can be skipped for inference
                Ok(())
            }
            _ => Err(EngineError::UnsupportedOp),
        }
    }

    /// Reshape: reinterpret tensor with new shape.
    ///
    /// Reads the target shape from the second input, an int64 initializer.
    /// Flattens to 2D when the target is not bound or its shape does not hold
    /// the input's elements, also because a -1 does not divide evenly. ONNX
    /// has no such fallback. It lets a model whose target was written for one
    /// batch size run with another.
    fn exec_reshape(&mut self, node: &GraphNode) -> Result<(), EngineError> {
        let input = self.resolve(&node.inputs[0])?;
        if node.input_count >= 2 {
            if let Ok(target) = self.resolve(&node.inputs[1]) {
                if let Some((shape, ndim)) = reshape_target(&input, &target)? {
                    match ops::reshape(&input, &shape[..ndim]) {
                        Ok(result) => {
                            self.bind_output(node, 0, result);
                            return Ok(());
                        }
                        Err(EngineError::ShapeMismatch) => {}
                        Err(e) => return Err(e),
                    }
                }
            }
        }
        self.bind_flat(node, &input)
    }

    /// MatMul: C = A × B
    fn exec_matmul(&mut self, node: &GraphNode) -> Result<(), EngineError> {
        let a = self.resolve(&node.inputs[0])?;
        let b = self.resolve(&node.inputs[1])?;

        let m = a.rows() as usize;
        let n = b.cols() as usize;

        let mut out = self.workspace.alloc_tensor(&[m as u32, n as u32])?;

        ops::matmul(&a, &b, &mut out)?;
        self.bind_output(node, 0, out);
        Ok(())
    }

    /// Add: out = a + b
    fn exec_add(&mut self, node: &GraphNode) -> Result<(), EngineError> {
        let a = self.resolve(&node.inputs[0])?;
        let b = self.resolve(&node.inputs[1])?;
        // ops::add broadcasts its second operand into the first, so put
        // the larger tensor first (on a tie, the higher rank: [N] +
        // [1, N] gives [1, N], as in ONNX). A one-way broadcast in either
        // direction works; a two-way broadcast ([3,1] + [1,4]) is
        // rejected.
        let swap = add_swap_operands(a.num_elements(), a.ndim, b.num_elements(), b.ndim);
        let (a, b) = if swap { (b, a) } else { (a, b) };

        // Output shape matches the larger input
        let mut out_shape = [0u32; 8];
        let ndim = a.ndim as usize;
        for i in 0..ndim {
            out_shape[i] = a.shape[i];
        }

        let mut out = self.workspace.alloc_tensor(&out_shape[..ndim])?;

        ops::add(&a, &b, &mut out)?;
        self.bind_output(node, 0, out);
        Ok(())
    }

    /// Relu: out = max(0, input)
    fn exec_relu(&mut self, node: &GraphNode) -> Result<(), EngineError> {
        let input = self.resolve(&node.inputs[0])?;

        let mut out_shape = [0u32; 8];
        let ndim = input.ndim as usize;
        for i in 0..ndim {
            out_shape[i] = input.shape[i];
        }

        let mut out = self.workspace.alloc_tensor(&out_shape[..ndim])?;

        ops::relu(&input, &mut out)?;
        self.bind_output(node, 0, out);
        Ok(())
    }

    /// Softmax: out = softmax(input) along last axis
    fn exec_softmax(&mut self, node: &GraphNode) -> Result<(), EngineError> {
        let input = self.resolve(&node.inputs[0])?;

        let mut out_shape = [0u32; 8];
        let ndim = input.ndim as usize;
        for i in 0..ndim {
            out_shape[i] = input.shape[i];
        }

        let mut out = self.workspace.alloc_tensor(&out_shape[..ndim])?;

        ops::softmax(&input, &mut out)?;
        self.bind_output(node, 0, out);
        Ok(())
    }

    /// Gemm: Y = A × B + C
    fn exec_gemm(&mut self, node: &GraphNode) -> Result<(), EngineError> {
        let a = self.resolve(&node.inputs[0])?;
        let b = self.resolve(&node.inputs[1])?;
        let c = if node.input_count >= 3 {
            Some(self.resolve(&node.inputs[2])?)
        } else {
            None
        };

        let m = a.rows() as usize;
        let n = b.cols() as usize;

        let mut out = self.workspace.alloc_tensor(&[m as u32, n as u32])?;

        ops::gemm(&a, &b, c.as_ref(), &mut out)?;
        self.bind_output(node, 0, out);
        Ok(())
    }

    /// Flatten: reshape to 2D [batch, features]
    fn exec_flatten(&mut self, node: &GraphNode) -> Result<(), EngineError> {
        let input = self.resolve(&node.inputs[0])?;
        // Reshape can make a zero batch out of a scalar (#1727).
        if input.ndim > 0 && input.shape[0] == 0 {
            return Err(EngineError::ShapeMismatch);
        }
        self.bind_flat(node, &input)
    }

    /// Bind `input` as [batch, features] to the node's output. Default axis=1:
    /// keep the first dimension, flatten the rest.
    fn bind_flat(&mut self, node: &GraphNode, input: &Tensor) -> Result<(), EngineError> {
        let total = input.num_elements();
        let batch = if input.ndim > 0 { input.shape[0] } else { 1 };
        // Without elements there may be no batch to divide by.
        let features = u32::try_from(total.checked_div(batch as usize).unwrap_or(0))
            .map_err(|_| EngineError::ShapeOverflow)?;

        let result = ops::reshape(input, &[batch, features])?;
        self.bind_output(node, 0, result);
        Ok(())
    }

    /// Conv2D: out = conv(input, weight) + bias
    ///
    /// Kernel size from the weight tensor; stride / padding / auto_pad
    /// from the node's attributes (ONNX defaults: stride 1, pad 0).
    fn exec_conv(&mut self, node: &GraphNode) -> Result<(), EngineError> {
        let input = self.resolve(&node.inputs[0])?;
        let weight = self.resolve(&node.inputs[1])?;
        let bias = if node.input_count >= 3 {
            Some(self.resolve(&node.inputs[2])?)
        } else {
            None
        };

        if input.ndim < 4 || weight.ndim < 4 {
            return Err(EngineError::ShapeMismatch);
        }

        let batch = input.dim(0) as usize;
        let c_out = weight.dim(0) as usize;
        let kh = weight.dim(2);
        let kw = weight.dim(3);

        // Stride, padding and auto_pad come from the node's attributes
        // (#1086). They used to be hard-coded to stride 1 / pad 0, which
        // ran the ONNX-zoo MNIST model (auto_pad=SAME_UPPER, i.e. pad 2
        // for its 5x5 kernels) with the wrong geometry: shapes still
        // lined up at the MatMul, so the logits were silently wrong.
        let a = &node.attrs;
        if a.unsupported || a.group != 1 || a.dilations != [1, 1] {
            return Err(EngineError::UnsupportedOp);
        }
        if a.has_kernel_shape && (a.kernel_shape[0] as u32 != kh || a.kernel_shape[1] as u32 != kw) {
            return Err(EngineError::ShapeMismatch);
        }
        let (sh, sw) = (a.strides[0] as u32, a.strides[1] as u32);
        if sh == 0 || sw == 0 {
            return Err(EngineError::UnsupportedOp);   // malformed node
        }
        let (ph0, ph1) = resolve_pads(a.auto_pad, (a.pads[0] as u32, a.pads[2] as u32),
                                      input.dim(2), kh, sh, 1)
            .ok_or(EngineError::ShapeMismatch)?;
        let (pw0, pw1) = resolve_pads(a.auto_pad, (a.pads[1] as u32, a.pads[3] as u32),
                                      input.dim(3), kw, sw, 1)
            .ok_or(EngineError::ShapeMismatch)?;
        // ops::conv2d pads both sides by the same amount.
        if ph0 != ph1 || pw0 != pw1 {
            return Err(EngineError::UnsupportedOp);
        }
        let (ph, pw) = (ph0, pw0);

        // Use checked arithmetic throughout so a kernel larger than
        // the padded input doesn't underflow u32 to a giant h_out/
        // w_out (which would then alloc_tensor a huge — and probably
        // failed — workspace, or for unbounded sizes silently
        // corrupt). `2 * ph` is also checked so a future caller
        // threading a large `ph` through can't wrap before the add
        // even reaches checked_add.
        let two_ph = 2u32.checked_mul(ph)
            .ok_or(EngineError::ShapeMismatch)?;
        let two_pw = 2u32.checked_mul(pw)
            .ok_or(EngineError::ShapeMismatch)?;
        let h_padded = input.dim(2)
            .checked_add(two_ph)
            .ok_or(EngineError::ShapeMismatch)?;
        let w_padded = input.dim(3)
            .checked_add(two_pw)
            .ok_or(EngineError::ShapeMismatch)?;
        let h_out = h_padded.checked_sub(kh)
            .ok_or(EngineError::ShapeMismatch)? / sh + 1;
        let w_out = w_padded.checked_sub(kw)
            .ok_or(EngineError::ShapeMismatch)? / sw + 1;

        let mut out = self.workspace.alloc_tensor(
            &[batch as u32, c_out as u32, h_out, w_out],
        )?;

        ops::conv2d(&input, &weight, bias.as_ref(), &mut out, kh, kw, sh, sw, ph, pw)?;
        self.bind_output(node, 0, out);
        Ok(())
    }

    /// MaxPool2D: out = maxpool(input)
    ///
    /// Kernel and strides from the node's attributes (#1086; the ONNX
    /// MNIST model's second pool is 3x3 / stride 3). A node without a
    /// kernel_shape (graphs built in code) keeps the old 2x2 / stride 2.
    fn exec_maxpool(&mut self, node: &GraphNode) -> Result<(), EngineError> {
        let input = self.resolve(&node.inputs[0])?;

        if input.ndim < 4 {
            return Err(EngineError::ShapeMismatch);
        }

        let batch = input.dim(0) as usize;
        let channels = input.dim(1) as usize;

        let a = &node.attrs;
        // ops::maxpool2d has no padding or dilation. ONNX requires
        // kernel_shape; strides without it is a malformed node.
        if a.unsupported || a.dilations != [1, 1] || (a.has_strides && !a.has_kernel_shape) {
            return Err(EngineError::UnsupportedOp);
        }
        let (kh, kw, sh, sw) = if a.has_kernel_shape {
            // ONNX: strides default to 1 when absent.
            let (sh, sw) = if a.has_strides {
                (a.strides[0] as u32, a.strides[1] as u32)
            } else {
                (1, 1)
            };
            (a.kernel_shape[0] as u32, a.kernel_shape[1] as u32, sh, sw)
        } else {
            (2, 2, 2, 2)
        };
        if kh == 0 || kw == 0 || sh == 0 || sw == 0 {
            return Err(EngineError::ShapeMismatch);
        }
        // Padding (explicit, or SAME_*) is fine only when it resolves to
        // zero, e.g. SAME_UPPER on 28 with a 2x2 / stride 2 window.
        let ph = resolve_pads(a.auto_pad, (a.pads[0] as u32, a.pads[2] as u32),
                              input.dim(2), kh, sh, 1)
            .ok_or(EngineError::ShapeMismatch)?;
        let pw = resolve_pads(a.auto_pad, (a.pads[1] as u32, a.pads[3] as u32),
                              input.dim(3), kw, sw, 1)
            .ok_or(EngineError::ShapeMismatch)?;
        if ph != (0, 0) || pw != (0, 0) {
            return Err(EngineError::UnsupportedOp);
        }

        // Same checked-subtraction pattern as exec_conv: a kh > input.dim(2)
        // input would otherwise underflow u32 and produce a giant h_out.
        let h_out = input.dim(2).checked_sub(kh)
            .ok_or(EngineError::ShapeMismatch)? / sh + 1;
        let w_out = input.dim(3).checked_sub(kw)
            .ok_or(EngineError::ShapeMismatch)? / sw + 1;

        let mut out = self.workspace.alloc_tensor(
            &[batch as u32, channels as u32, h_out, w_out],
        )?;

        ops::maxpool2d(&input, &mut out, kh, kw, sh, sw)?;
        self.bind_output(node, 0, out);
        Ok(())
    }

    /// Estimate total input elements for a node (for GPU placement decisions).
    fn estimate_input_elements(&self, node: &GraphNode) -> usize {
        let mut total = 0;
        for i in 0..node.input_count as usize {
            if let Ok(t) = self.resolve(&node.inputs[i]) {
                total += t.num_elements();
            }
        }
        total
    }

    /// Attempt to execute MatMul on GPU. Falls back on any error.
    fn exec_matmul_gpu(&mut self, node: &GraphNode) -> Result<(), EngineError> {
        let a = self.resolve(&node.inputs[0])?;
        let b = self.resolve(&node.inputs[1])?;

        let (m, k, n) = ops::matmul_dims(&a, &b)?;

        let out = self.workspace.alloc_tensor(&[m as u32, n as u32])?;

        super::gpu::gpu_execute_matmul(a.data, b.data, out.data_mut(), m, k, n)
            .map_err(|_| EngineError::UnsupportedOp)?;

        self.bind_output(node, 0, out);
        Ok(())
    }

    /// Copy graph output to the caller's buffer.
    fn copy_output(&self, output: *mut f32, output_len: usize) -> Result<usize, EngineError> {
        if self.graph.output_count == 0 {
            return Err(EngineError::InternalError);
        }

        let out_name = &self.graph.output_names[0];
        let out_tensor = self.resolve(out_name)?;
        let n = out_tensor.num_elements();

        if n > output_len {
            return Err(EngineError::InvalidInput);
        }

        unsafe {
            core::ptr::copy_nonoverlapping(out_tensor.data, output, n);
        }

        Ok(n)
    }

    // =========================================================================
    // Binding table operations
    // =========================================================================

    /// Bind a tensor name to a tensor descriptor.
    fn bind(&mut self, name: TensorName, tensor: Tensor) {
        // Check if name already exists (update in place)
        for i in 0..self.binding_count {
            if self.bindings[i].active && self.bindings[i].name.eq_bytes(name.as_bytes()) {
                self.bindings[i].tensor = tensor;
                return;
            }
        }
        // Add new binding
        if self.binding_count < MAX_BINDINGS {
            self.bindings[self.binding_count] = TensorBinding {
                name,
                tensor,
                active: true,
            };
            self.binding_count += 1;
        }
    }

    /// Bind a node's output to the binding table.
    fn bind_output(&mut self, node: &GraphNode, output_idx: usize, tensor: Tensor) {
        if output_idx < node.output_count as usize {
            self.bind(node.outputs[output_idx], tensor);
        }
    }

    /// Resolve a tensor name to its tensor descriptor.
    fn resolve(&self, name: &TensorName) -> Result<Tensor, EngineError> {
        if name.is_empty() {
            return Err(EngineError::WeightNotFound);
        }
        for i in 0..self.binding_count {
            if self.bindings[i].active && self.bindings[i].name.eq_bytes(name.as_bytes()) {
                return Ok(self.bindings[i].tensor);
            }
        }
        Err(EngineError::WeightNotFound)
    }
}

// =============================================================================
// Public API — uses the static engine with lock
// =============================================================================

/// Detect whether the leased model is a "mnist"
/// model and the GPU has compute ready. When true, the MNIST graph
/// can be dispatched whole via `gpu::run_mnist_gpu_fastpath` rather
/// than walked op-by-op. Per the M7 plan, this is the first end-to-
/// end Backend::Gpu integration: the per-op dispatch path lacks a
/// general GEMM/Conv FFI today.
///
/// Goes by the leased model's name (rather than asking the
/// registry to resolve "mnist" → index) so repeated `model_load_mnist`
/// calls — each producing a fresh registry slot — all qualify, not
/// just the first one.
fn mnist_gpu_fastpath_eligible(lease: &registry::ModelLease) -> bool {
    extern "C" {
        fn slm_gpu_inference_enabled() -> i32;
    }

    // Master operator-intent toggle: `gpu use inference on` must be
    // set. Default at boot is OFF so existing CPU behavior is the
    // baseline until an operator opts in. SAFETY: pure FFI read,
    // no aliasing/lifetime concerns.
    let master_on = unsafe { slm_gpu_inference_enabled() } != 0;
    if !master_on {
        return false;
    }

    // Per-model toggle layered on top — flipping a single model
    // back to CPU without disturbing others is `model use-gpu
    // <name|idx> off`.
    if !lease.gpu_dispatch_enabled {
        return false;
    }

    let caps = super::gpu::GpuCapabilities::detect();
    caps.has_compute() && lease.name() == b"mnist"
}

/// Run inference on a loaded model using the static engine.
///
/// Thread-safe: only one inference at a time via spinlock.
///
/// # Safety
///
/// Caller must ensure that:
/// - `input` is non-null and points to at least `input_len` `f32` values
///   (4-byte aligned). The buffer must remain valid and unaliased for
///   the duration of the call.
/// - `output` is non-null and points to at least `output_len` `f32`
///   slots (4-byte aligned), valid for writes and unaliased for the
///   duration of the call.
/// - Both buffers stay live across the spinlock-protected inference
///   step (the engine reads `input` and writes up to `output_len`
///   elements into `output`).
///
/// Callers that already hold typed Rust slice / array references
/// (`as_ptr()` / `as_mut_ptr()` from a stack array or `static`) trivially
/// satisfy these. The signature stays raw because the kernel C side
/// passes through plain `*const float` / `*mut float` from
/// `pmm_alloc_pages` etc. and a typed Rust wrapper would impose
/// conversions for no benefit.
pub unsafe fn run_inference(
    model_index: usize,
    input: *const f32,
    input_len: usize,
    output: *mut f32,
    output_len: usize,
) -> Result<usize, EngineError> {
    run_inference_inner(model_index, 1, input, input_len, output, output_len)
}

/// Batched variant of `run_inference`.
///
/// Treats the input buffer as `batch_size` samples laid out
/// contiguously and runs the model's full op pipeline once across the
/// whole batch. The output buffer receives `batch_size * output_dim`
/// floats.
///
/// The MNIST GPU fast path is single-sample only (its FFI asserts
/// `input_len == 784`), so batched dispatches always take the CPU
/// path. This is documented in `docs/architecture.md` and surfaces in
/// the #858 benchmark matrix.
///
/// # Safety
///
/// Same preconditions as `run_inference`: buffers are non-null,
/// 4-byte-aligned, sized to cover `input_len` / `output_len` floats,
/// and live through the call.
pub unsafe fn run_inference_batched(
    model_index: usize,
    batch_size: usize,
    input: *const f32,
    input_len: usize,
    output: *mut f32,
    output_len: usize,
) -> Result<usize, EngineError> {
    run_inference_inner(model_index, batch_size, input, input_len, output, output_len)
}

unsafe fn run_inference_inner(
    model_index: usize,
    batch_size: usize,
    input: *const f32,
    input_len: usize,
    output: *mut f32,
    output_len: usize,
) -> Result<usize, EngineError> {
    let _guard = ENGINE_LOCK.lock_yielding();

    // Clocks up (#39). Every ONNX inference comes through here (infer,
    // classify, bench, stress, batched), the scheduling and eviction
    // policies do not. Behind the lock, so there is one of these at a time.
    let _boost = kernel_ffi::CpuBoost::new(kernel_ffi::BoostUse::Onnx);

    // SAFETY: We hold ENGINE_LOCK, exclusive access guaranteed.
    let engine = unsafe { &mut *ENGINE.get() };

    // The graph, weights and workspace of this call. A concurrent `unload`,
    // `swap_model` or eviction leaves them alone until the lease drops at
    // function exit, before ENGINE_LOCK is released.
    let lease = match engine.lease(model_index) {
        Ok(l) => l,
        Err(e) => {
            record_error();
            return Err(e);
        }
    };

    let start = kernel_ffi::get_time_ns();

    // GPU fast path: when the active model is "mnist", the GPU is
    // compute-ready, and the call is a single MNIST sample, route the
    // whole graph through the GPU MNIST pipeline. Batched dispatches always
    // take the CPU path because the GPU FFI's input slot is sized for
    // exactly one 1×1×28×28 sample.
    if batch_size == 1 && mnist_gpu_fastpath_eligible(&lease) {
        // Successful dispatch is the steady-state happy path; logging
        // it every iteration drowns the console at >1 inf/s. The
        // failure path is rare and operator-actionable, so it stays.
        match super::gpu::run_mnist_gpu_fastpath(input, input_len, output, output_len) {
            Ok(n) => {
                let elapsed = kernel_ffi::get_time_ns().saturating_sub(start);
                record_inference(elapsed);
                return Ok(n);
            }
            // No MNIST pipeline on this boot: the cold bring-up said so
            // once, so don't repeat it for every inference (#1870).
            Err(super::gpu::GpuError::NotAvailable) => {}
            Err(_) => {
                crate::log::log_info(b"[engine] mnist GPU fastpath failed -- falling back to CPU\0");
                // Fall through to CPU path. Caller still gets a valid
                // result. The rc isn't surfaced today; once a diagnostic
                // ring lands, log it here.
            }
        }
    }

    let result = engine.init(&lease)
        .and_then(|()| engine.run_batch(batch_size, input, input_len, output, output_len));

    let elapsed = kernel_ffi::get_time_ns().saturating_sub(start);

    match &result {
        Ok(_) => record_inference(elapsed),
        Err(_) => record_error(),
    }

    result
}

/// The shape that Reshape `target` asks for: 0 copies the input's dimension,
/// -1 is inferred. The caller compares its element count with the input's.
/// `None`: the target has no dimensions or too many.
///
/// Two targets that ONNX forbids still give the shape they always gave: a 0
/// beyond the input's dimensions counts as 1, and of several -1 the last is
/// inferred and the others count as 1.
fn reshape_target(input: &Tensor, target: &Tensor)
                  -> Result<Option<([u32; MAX_DIMS], usize)>, EngineError> {
    let ndim = target.num_elements();
    if ndim == 0 || ndim > MAX_DIMS {
        return Ok(None);
    }
    // Another type has fewer bytes per element than are read below.
    if !target.is_int64() {
        return Err(EngineError::ShapeMismatch);
    }

    let mut shape = [0u32; MAX_DIMS];
    let mut inferred = None;
    let mut known: usize = 1;
    for i in 0..ndim {
        // SAFETY: the target holds `ndim` int64 values; the loader checked its
        // shape against its data. It is aligned to 4 bytes only.
        let dim = unsafe { (target.data as *const i64).add(i).read_unaligned() };
        shape[i] = match dim {
            -1 => {
                inferred = Some(i);
                1
            }
            0 if i < input.ndim as usize => input.shape[i],
            0 => 1,
            _ => u32::try_from(dim).map_err(|_| EngineError::ShapeOverflow)?,
        };
        known = known.checked_mul(shape[i] as usize).ok_or(EngineError::ShapeOverflow)?;
    }
    if let Some(i) = inferred {
        // A copied dimension can be 0; the inferred one then stays 1. An uneven
        // division gives a shape with fewer elements than the input.
        if let Some(d) = input.num_elements().checked_div(known) {
            shape[i] = u32::try_from(d).map_err(|_| EngineError::ShapeOverflow)?;
        }
    }
    Ok(Some((shape, ndim)))
}

/// exec_add operand order: true when b should become the first operand
/// (ops::add broadcasts its second operand into the first) — b has more
/// elements, or as many with a higher rank.
fn add_swap_operands(a_n: usize, a_ndim: u8, b_n: usize, b_ndim: u8) -> bool {
    b_n > a_n || (b_n == a_n && b_ndim > a_ndim)
}

#[cfg(test)]
mod tests {
    use super::*;

    static MNIST: &[u8] = include_bytes!("../../../models/test/mnist.onnx");

    #[test]
    fn add_operand_order() {
        // [C,1,1] + [1,C,H,W]: the activation goes first.
        assert!(add_swap_operands(8, 3, 8 * 28 * 28, 4));
        assert!(!add_swap_operands(8 * 28 * 28, 4, 8, 3));
        // [N] + [1,N] -> [1,N] (ONNX: max rank), in either order.
        assert!(add_swap_operands(10, 1, 10, 2));
        assert!(!add_swap_operands(10, 2, 10, 1));
        // Identical shapes keep their order.
        assert!(!add_swap_operands(10, 2, 10, 2));
    }

    /// #1086: the CPU path computes the same logits as onnxruntime 1.24
    /// on models/test/mnist.onnx (which the GA10B GPU pipeline matches
    /// to ~1e-3). Asymmetric inputs, so a transposed layout fails too.
    #[test]
    fn mnist_cpu_logits_match_onnxruntime() {
        let cases: [((usize, usize), (usize, usize), usize, [f32; 10]); 2] = [
            ((4, 24), (13, 15), 1,
             [-4.2782, 14.5679, -7.1510, -7.3986, 2.8744,
              -2.9450, -0.3030, -0.2807, -1.6662, -6.6280]),
            ((13, 15), (4, 24), 4,
             [-6.5396, -6.3542, 8.3823, 0.5812, 9.9540,
              5.6430, -3.8846, 8.3275, 1.7407, -7.7055]),
        ];
        crate::mm::model_mem::ensure_pools_for_tests();
        registry::init();
        let idx = registry::load_model(b"mnist_ref_host", MNIST).expect("load mnist");
        for (rows, cols, want_argmax, want) in cases.iter() {
            let mut input = [0.0f32; 784];
            for (i, px) in input.iter_mut().enumerate() {
                let (r, c) = (i / 28, i % 28);
                if r >= rows.0 && r < rows.1 && c >= cols.0 && c < cols.1 {
                    *px = 1.0;
                }
            }
            let mut out = [0.0f32; 10];
            unsafe {
                run_inference(idx, input.as_ptr(), 784, out.as_mut_ptr(), 10).expect("run");
            }
            let argmax = (0..10).fold(0, |b, k| if out[k] > out[b] { k } else { b });
            assert_eq!(argmax, *want_argmax, "logits {:?}", out);
            // Per element, so a NaN logit fails (f32::max would drop it).
            assert!(out.iter().zip(want.iter()).all(|(o, w)| (o - w).abs() <= 5e-3),
                    "logits {:?} want {:?}", out, want);
        }
        let _ = registry::unload_model(idx);
    }

    type NodeHook = std::boxed::Box<dyn FnMut(usize)>;
    std::thread_local! {
        static BEFORE_NODE: core::cell::RefCell<Option<NodeHook>> =
            const { core::cell::RefCell::new(None) };
    }

    /// Called before each graph node: lets a test act in the middle of an
    /// inference on its own thread.
    pub(super) fn before_node(i: usize) {
        BEFORE_NODE.with_borrow_mut(|f| {
            if let Some(f) = f {
                f(i);
            }
        });
    }

    /// #1694: an inference keeps the graph, weights and workspace it started
    /// with.
    mod lease {
        use super::*;
        use crate::loader::registry::shape_tests::*;
        use std::boxed::Box;
        use std::vec::Vec;

        /// y = x * (w * identity) * [1, 1]: 3w for x = [1, 2]. The first
        /// product goes to the workspace.
        fn two_steps(w: f32) -> Vec<u8> {
            model_of(&[node("MatMul", &["x", "w"], "a"), node("MatMul", &["a", "v"], "y")],
                     &[1, 2],
                     &[init("w", FLOAT, &[2, 2], Some((RAW_DATA, &floats(&[w, 0.0, 0.0, w])))),
                       init("v", FLOAT, &[2, 1], Some((RAW_DATA, &floats(&[1.0, 1.0]))))])
        }

        fn infer(idx: usize) -> Result<f32, EngineError> {
            let (x, mut y) = ([1.0f32, 2.0], [0.0f32; 2]);
            // SAFETY: both arrays are live and sized as passed.
            unsafe { run_inference(idx, x.as_ptr(), 2, y.as_mut_ptr(), 2) }.map(|_| y[0])
        }

        /// Free and shared blocks of both pools, and the evictable ones.
        fn pools() -> [usize; 5] {
            let (w, ws) = (mm::weight_pool_stats(), mm::workspace_pool_stats());
            #[cfg(feature = "ai_eviction")]
            let evictable = mm::model_mem::count_evictable_blocks();
            #[cfg(not(feature = "ai_eviction"))]
            let evictable = 0;
            [w.free_blocks, w.shared_blocks, ws.free_blocks, ws.shared_blocks, evictable]
        }

        /// Overwrite every free block of both pools, as other models would.
        fn overwrite_free_blocks() {
            let w: Vec<_> = (0..mm::weight_pool_stats().free_blocks)
                .map(|_| mm::alloc_weights(1).expect("alloc")).collect();
            let ws: Vec<_> = (0..mm::workspace_pool_stats().free_blocks)
                .map(|_| mm::alloc_workspace(1).expect("alloc")).collect();
            for h in w.into_iter().chain(ws) {
                let p = mm::get_ptr(h).expect("ptr") as *mut f32;
                // SAFETY: a block is 2 MB, and this one was just allocated.
                unsafe { core::slice::from_raw_parts_mut(p, 4096).fill(-7.0) };
                mm::free(h).expect("free");
            }
        }

        /// Swap or unload the model before node 0 or 1 of its own inference.
        #[test]
        fn a_running_inference_keeps_its_model() {
            crate::mm::model_mem::ensure_pools_for_tests();
            registry::init();
            let before = pools();
            for (at, swap) in [(0, true), (1, true), (0, false), (1, false)] {
                let idx = load(&two_steps(2.0)).expect("load");
                let new = two_steps(5.0);
                BEFORE_NODE.set(Some(Box::new(move |i| {
                    if i == at {
                        if swap {
                            registry::swap_model(idx, b"new", &new).expect("swap");
                        } else {
                            registry::unload_model(idx).expect("unload");
                        }
                        overwrite_free_blocks();
                    }
                })));
                let running = infer(idx);
                BEFORE_NODE.set(None);
                assert_eq!(running, Ok(6.0), "node {}, swap {}", at, swap);
                let next = if swap { Ok(15.0) } else { Err(EngineError::ModelNotFound) };
                assert_eq!(infer(idx), next);
                assert_eq!(registry::unload_model(idx).is_ok(), swap);
                assert_eq!(pools(), before, "the old blocks went back");
            }
        }

        /// Another thread swaps the model and overwrites free blocks during
        /// inferences. Ends on counts, so a slow host only takes longer.
        #[test]
        fn a_swap_from_another_thread() {
            use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering::SeqCst};
            const COUNT: usize = 300;   // about 6 s if both threads share one CPU
            static STOP: AtomicBool = AtomicBool::new(false);
            static SWAPS: AtomicUsize = AtomicUsize::new(0);
            crate::mm::model_mem::ensure_pools_for_tests();
            registry::init();
            let before = pools();
            let idx = load(&two_steps(2.0)).expect("load");
            let swapper = std::thread::spawn(move || {
                while !STOP.load(SeqCst) {
                    let w = if SWAPS.load(SeqCst) % 2 == 0 { 5.0 } else { 2.0 };
                    registry::swap_model(idx, b"m", &two_steps(w)).expect("swap");
                    SWAPS.fetch_add(1, SeqCst);
                    // Only with blocks to spare: a full pool evicts idle models.
                    let mut blocks = Vec::new();
                    for _ in 0..4 {
                        if mm::weight_pool_stats().free_blocks > 8 {
                            blocks.push(mm::alloc_weights(1).expect("alloc"));
                        }
                        if mm::workspace_pool_stats().free_blocks > 8 {
                            blocks.push(mm::alloc_workspace(1).expect("alloc"));
                        }
                    }
                    for h in blocks {
                        let p = mm::get_ptr(h).expect("ptr") as *mut f32;
                        // SAFETY: a block is 2 MB, and this one was just allocated.
                        unsafe { core::slice::from_raw_parts_mut(p, 4096).fill(-7.0) };
                        mm::free(h).expect("free");
                    }
                }
            });
            BEFORE_NODE.set(Some(Box::new(|_| std::thread::yield_now())));
            let (mut old, mut new, mut wrong) = (0, 0, None);
            while wrong.is_none() && !swapper.is_finished()
                && old.min(new).min(SWAPS.load(SeqCst)) < COUNT {
                match infer(idx) {
                    Ok(6.0) => old += 1,
                    Ok(15.0) => new += 1,
                    other => wrong = Some(other),
                }
            }
            BEFORE_NODE.set(None);
            STOP.store(true, SeqCst);
            swapper.join().expect("swapper");
            assert_eq!(wrong, None, "after {} good runs", old + new);
            registry::unload_model(idx).expect("unload");
            assert_eq!(pools(), before, "blocks leaked");
        }

        /// A swap between the lease and `init`: name, graph and both blocks
        /// are still those of the leased model.
        #[test]
        fn a_lease_is_of_one_model() {
            crate::mm::model_mem::ensure_pools_for_tests();
            registry::init();
            let idx = registry::load_model(b"mnist", MNIST).expect("load");
            let blocks = [registry::get_weights(idx), registry::get_workspace(idx)]
                .map(|h| h.and_then(mm::get_ptr).expect("ptr"));
            let mut e = Box::new(InferenceEngine::empty());
            let lease = e.lease(idx).expect("lease");
            registry::swap_model(idx, b"other", &two_steps(1.0)).expect("swap");
            e.init(&lease).expect("init");
            assert_eq!(lease.name(), b"mnist");
            assert_eq!(e.graph.node_count, 12);
            assert_eq!(e.weight_base, blocks[0] as *const u8);
            assert_eq!(e.workspace.alloc(1, 1), blocks[1]);
            drop(lease);
            registry::unload_model(idx).expect("unload");
        }

        /// A good run, an error in a node, an empty slot, and a workspace that
        /// was evicted earlier: no pin or reference stays behind.
        #[test]
        fn every_way_out_releases_the_lease() {
            crate::mm::model_mem::ensure_pools_for_tests();
            registry::init();
            let good = load(&two_steps(2.0)).expect("load");
            let bad = load(&model_of(&[node("Transpose", &["x"], "y")], &[1, 2],
                                     &[init("w", FLOAT, &[1], Some((RAW_DATA, &floats(&[1.0]))))]))
                .expect("load");
            let evicted = load(&two_steps(2.0)).expect("load");
            mm::free(registry::get_workspace(evicted).expect("workspace")).expect("free");
            let before = pools();
            for (idx, want) in [(good, Ok(6.0)),
                                (bad, Err(EngineError::UnsupportedOp)),
                                (registry::MAX_MODELS - 1, Err(EngineError::ModelNotFound)),
                                (evicted, Err(EngineError::InternalError))] {
                assert_eq!(infer(idx), want);
                assert_eq!(pools(), before, "model {}", idx);
            }
            for idx in [good, bad, evicted] {
                registry::unload_model(idx).expect("unload");
            }
        }
    }

    /// #1726: files written by the `onnx` package
    /// (`scripts/tools/make-onnx-fixtures.py`), not by the encoder of the
    /// other tests, which would share a wrong field number with the parser.
    mod onnx_files {
        use crate::loader::{registry::{shape_tests::load, unload_model}, LoadError};
        use super::*;

        static RAW_DATA: &[u8] = include_bytes!("../../../models/test/raw_data.onnx");

        /// FP32, FP16 and INT64 initializers, all in `raw_data`. The values are
        /// those of the package's reference evaluator.
        #[test]
        fn weights_in_raw_data_are_used() {
            let idx = load(RAW_DATA).expect("load");
            let x: [f32; 16] = core::array::from_fn(|i| i as f32);
            let mut y = [0.0f32; 6];
            // SAFETY: both arrays are live and sized as passed.
            let r = unsafe { run_inference(idx, x.as_ptr(), 16, y.as_mut_ptr(), 6) };
            unload_model(idx).expect("unload");
            assert_eq!(r, Ok(6));
            assert_eq!(y, [-1468.25, -1726.25, -1984.25, 1807.75, 2156.25, 2504.75]);
        }

        /// The same model with its weights in another file.
        #[test]
        fn weights_in_another_file_are_refused() {
            static EXTERNAL_DATA: &[u8] =
                include_bytes!("../../../models/test/external_data.onnx");
            assert_eq!(load(EXTERNAL_DATA), Err(LoadError::ExternalData));
            let idx = load(RAW_DATA).expect("load");
            let swapped = registry::swap_model(idx, b"external", EXTERNAL_DATA);
            unload_model(idx).expect("unload");
            assert_eq!(swapped, Err(LoadError::ExternalData));
        }
    }

    /// #1727: Reshape targets, and tensors without elements.
    mod reshape {
        extern crate std;
        use std::boxed::Box;
        use std::vec;
        use std::vec::Vec;
        use super::*;
        use crate::loader::{registry::shape_tests::*, LoadError};

        fn int64s(v: &[i64]) -> Vec<u8> {
            v.iter().flat_map(|d| d.to_le_bytes()).collect()
        }

        /// An INT64 initializer `t` holding `dims`.
        fn target(dims: &[i64]) -> Vec<u8> {
            init("t", INT64, &[dims.len() as i64], Some((RAW_DATA, &int64s(dims))))
        }

        /// Run a model on x = 1, 2, 3, ...: the shape and the values of `y`.
        fn run(nodes: &[Vec<u8>], x_dims: &[i64], batch: usize, inits: &[Vec<u8>])
               -> Result<(Vec<u32>, Vec<f32>), EngineError> {
            let idx = load(&model_of(nodes, x_dims, inits)).expect("load");
            // A batch other than 1 replaces the first dimension.
            let first = if batch > 1 { batch as i64 } else { x_dims[0] };
            let len = (first * x_dims[1..].iter().product::<i64>()) as usize;
            let x: Vec<f32> = (1..=len).map(|v| v as f32).collect();
            let mut out = vec![0.0f32; 64];
            let mut e = Box::new(InferenceEngine::empty());
            let lease = e.lease(idx).expect("lease");
            e.init(&lease).expect("init");
            let r = e.run_batch(batch, x.as_ptr(), len, out.as_mut_ptr(), out.len()).map(|n| {
                let y = e.resolve(&TensorName::from_bytes(b"y")).expect("y");
                (y.shape[..y.ndim as usize].to_vec(), out[..n].to_vec())
            });
            registry::unload_model(idx).expect("unload");
            r
        }

        /// The shape of Reshape(x, t); x has `x_dims`. The values must not move.
        fn reshape_x(x_dims: &[i64], t: Vec<u8>) -> Result<Vec<u32>, EngineError> {
            let (shape, y) = run(&[node("Reshape", &["x", "t"], "y")], x_dims, 1, &[t])?;
            assert!(y.iter().enumerate().all(|(i, &v)| v == (i + 1) as f32), "{:?}", y);
            assert_eq!(y.len() as i64, x_dims.iter().product::<i64>());
            Ok(shape)
        }

        #[test]
        fn valid_targets_give_the_onnx_shape() {
            for (dims, want) in [
                (&[4i64, 3, 2][..], &[4u32, 3, 2][..]),
                (&[24], &[24]),
                (&[-1], &[24]),
                (&[6, -1], &[6, 4]),
                (&[-1, 8, 1], &[3, 8, 1]),
                // 0 copies the input's dimension at the same place.
                (&[0, 0, 0], &[2, 3, 4]),
                (&[0, 12], &[2, 12]),
                (&[0, -1], &[2, 12]),
                (&[-1, 0, 2], &[4, 3, 2]),
                (&[1, 2, 1, 3, 1, 4, 1, 1], &[1, 2, 1, 3, 1, 4, 1, 1]),
            ] {
                assert_eq!(reshape_x(&[2, 3, 4], target(dims)).as_deref(), Ok(want), "{:?}", dims);
                // The same target as a list of varints.
                let list: Vec<u8> = dims.iter().flat_map(|&d| varint(d as u64)).collect();
                let t = init("t", INT64, &[dims.len() as i64], Some((INT64_DATA, &list)));
                assert_eq!(reshape_x(&[2, 3, 4], t).as_deref(), Ok(want), "varints {:?}", dims);
            }
        }

        #[test]
        fn invalid_targets_are_refused() {
            const MAX: i64 = u32::MAX as i64;
            for dims in [
                &[-2i64, 12][..],
                &[i64::MIN],
                &[MAX + 1],
                &[MAX + 25],                // 24 when cut to 32 bits
                &[1 << 31, 1 << 31, 4],     // the product is 2^64
                &[1 << 31, 1 << 31, 4, -1],
                &[MAX, MAX, MAX, -1],
            ] {
                assert_eq!(reshape_x(&[2, 3, 4], target(dims)), Err(EngineError::ShapeOverflow),
                           "{:?}", dims);
            }
        }

        /// ONNX forbids these targets, but they ran before #1727 and gave the
        /// shapes below; a model that has one must go on running.
        #[test]
        fn targets_onnx_forbids_run_as_before() {
            for (dims, want) in [
                (&[-1i64, 5][..], &[2u32, 12][..]),     // 24 is not a multiple of 5
                (&[-1, 48], &[2, 12]),
                (&[5, 5], &[2, 12]),                    // another element count
                (&[1, 1, 1, 1, 1, 1, 2, 3, 4], &[2, 12]),   // nine dimensions
                (&[-1, -1], &[1, 24]),
                (&[2, -1, 3, -1], &[2, 1, 3, 4]),
                (&[2, 3, 4, 0], &[2, 3, 4, 1]),         // the input has no dimension 3
                (&[-1, 1, 1, 0], &[24, 1, 1, 1]),
            ] {
                assert_eq!(reshape_x(&[2, 3, 4], target(dims)).as_deref(), Ok(want), "{:?}", dims);
            }
        }

        /// A model exported for a batch of 2, run with a batch of 3: the -1 does
        /// not divide evenly, the tensor is flattened, and the rest of the model
        /// gives one result per sample.
        #[test]
        fn a_model_for_another_batch_size_runs_as_before() {
            let f = floats(&[1.0, 10.0, 100.0]);
            let inits = [init("w", FLOAT, &[3, 1], Some((RAW_DATA, &f))), target(&[2, -1])];
            let nodes = [node("Reshape", &["x", "t"], "r"), node("MatMul", &["r", "w"], "y")];
            // Batch 1 leaves the declared [2, 3] alone.
            for (batch, want) in [(1, &[321.0f32, 654.0][..]), (3, &[321.0, 654.0, 987.0])] {
                assert_eq!(run(&nodes, &[2, 3], batch, &inits),
                           Ok((vec![want.len() as u32, 1], want.to_vec())), "batch {}", batch);
            }
        }

        /// The product of these three is 6 x 2^64 + 24: wrapped, it would pass
        /// as the right element count.
        #[test]
        fn a_product_that_wraps_is_not_a_match() {
            let dims = [1_539_092i64, 1_484_310, 48_448_661];
            assert_eq!(dims.iter().fold(1u64, |n, &d| n.wrapping_mul(d as u64)), 24);
            assert_eq!(reshape_x(&[2, 3, 4], target(&dims)), Err(EngineError::ShapeOverflow));
        }

        /// Only INT64 is a legal target type. The others hold four bytes per
        /// element, so an int64 read would go past their end. `next` is what it
        /// would find there: with it the target would be valid, [24, 1] and
        /// [0, 0, 0].
        #[test]
        fn a_target_of_another_type_is_refused() {
            let i32s = |v: &[i32]| v.iter().flat_map(|d| d.to_le_bytes()).collect::<Vec<u8>>();
            for (ty, data, next) in [(INT32, i32s(&[24, 0]), i32s(&[1, 0])),
                                     (FLOAT, floats(&[0.0; 3]), i32s(&[0; 3]))] {
                let n = (data.len() / 4) as i64;
                let inits = [init("t", ty, &[n], Some((RAW_DATA, &data))),
                             init("next", INT32, &[n], Some((RAW_DATA, &next)))];
                let r = run(&[node("Reshape", &["x", "t"], "y")], &[2, 3, 4], 1, &inits);
                assert_eq!(r, Err(EngineError::ShapeMismatch), "type {}", ty);
            }
            let f = floats(&[4.0, 6.0]);
            // Computed by a node, and the graph input itself.
            let w = init("w", FLOAT, &[2], Some((RAW_DATA, &f)));
            for nodes in [&[node("Relu", &["w"], "r"), node("Reshape", &["x", "r"], "y")][..],
                          &[node("Reshape", &["w", "x"], "y")]] {
                assert!(run(nodes, &[2], 1, &[w.clone()]).is_err());
            }
            // Nothing is read from a scalar, so its type does not matter.
            for t in [init("t", INT64, &[], Some((RAW_DATA, &int64s(&[24])))),
                      init("t", FLOAT, &[], Some((RAW_DATA, &floats(&[24.0]))))] {
                assert_eq!(reshape_x(&[2, 3, 4], t), Ok(vec![2, 12]));
            }
        }

        /// #1726: the arithmetic operators read FP32. Integer data used to pass
        /// for it and gave a wrong result; it is refused at load, in every
        /// position, also when Reshape and Flatten pass it on. FP32 in the same
        /// place runs.
        #[test]
        fn integer_operands_are_refused() {
            let x4 = &[1i64, 1, 2, 2][..];
            for (op, inputs, x_dims, dims) in [
                ("MatMul", &["x", "w"][..], &[1i64, 2][..], &[2i64, 1][..]),
                ("MatMul", &["w", "x"], &[1, 2], &[2, 1]),
                ("Gemm", &["x", "f", "w"], &[1, 2], &[1]),
                ("Gemm", &["x", "w"], &[1, 2], &[2, 1]),
                ("Add", &["x", "w"], &[1, 2], &[2]),
                ("Add", &["w", "x"], &[1, 2], &[2]),
                ("Relu", &["w"], &[1, 2], &[1, 2]),
                ("Softmax", &["w"], &[1, 2], &[1, 2]),
                ("MaxPool", &["w"], &[1, 2], &[1, 1, 2, 2]),
                ("Conv", &["x", "w"], x4, &[1, 1, 2, 2]),
                ("Conv", &["w", "c"], x4, &[1, 1, 2, 2]),
                ("Conv", &["x", "c", "w"], x4, &[1]),
            ] {
                let n: i64 = dims.iter().product();
                let raw = |size: i64| vec![1u8; (n * size) as usize];
                let list: Vec<u8> = (1..=n as u64).flat_map(varint).collect();
                let f: Vec<f32> = (1..=n).map(|v| v as f32).collect();
                for passed_on in [false, true] {
                    let what = std::format!("{} {:?} {}", op, inputs, passed_on);
                    let nodes = if passed_on {
                        // `w` reaches the operator through two nodes, with its
                        // own shape.
                        let through: Vec<&str> =
                            inputs.iter().map(|&i| if i == "w" { "p" } else { i }).collect();
                        vec![node("Flatten", &["w"], "q"), node("Reshape", &["q", "t"], "p"),
                             node(op, &through, "y")]
                    } else {
                        vec![node(op, inputs, "y")]
                    };
                    let inits = |ty, field, data: &[u8]| {
                        let one = |name, dims: &[i64]| {
                            let n = dims.iter().product::<i64>() as usize;
                            init(name, FLOAT, dims, Some((RAW_DATA, &floats(&vec![1.0; n]))))
                        };
                        [init("w", ty, dims, Some((field, data))), target(dims),
                         one("f", &[2, 1]), one("c", &[1, 1, 2, 2])]
                    };
                    assert!(run(&nodes, x_dims, 1, &inits(FLOAT, RAW_DATA, &floats(&f))).is_ok(),
                            "{}", what);
                    for (ty, field, data, integer) in [
                        (INT32, RAW_DATA, raw(4), true),
                        (INT64, RAW_DATA, raw(8), true),
                        (INT64, INT64_DATA, list.clone(), true),
                        (INT8, RAW_DATA, raw(1), true),
                        (UINT8, RAW_DATA, raw(1), true),
                        // Types the parser has no name for: INT16 and BOOL.
                        (5, RAW_DATA, raw(2), false),
                        (BOOL, RAW_DATA, raw(1), false),
                    ] {
                        let op = OpType::from_name(op.as_bytes());
                        assert_eq!(load(&model_of(&nodes, x_dims, &inits(ty, field, &data))),
                                   Err(LoadError::WeightType { op, integer }),
                                   "{} type {} field {}", what, ty, field);
                    }
                }
            }
        }

        /// Integers that no arithmetic operator uses are no reason to refuse a
        /// model.
        #[test]
        fn integers_outside_arithmetic_load() {
            let unused = init("u", INT32, &[2], Some((RAW_DATA, &[0; 8])));
            let nodes = [node("Reshape", &["x", "t"], "r"), node("Relu", &["r"], "y")];
            let (shape, y) = run(&nodes, &[1, 2], 1, &[target(&[2, 1]), unused]).expect("run");
            assert_eq!((shape, y), (vec![2, 1], vec![1.0, 2.0]));
        }

        /// One FP32 value before it leaves the target on a 4-byte boundary. A
        /// debug build aborts on an aligned read of it.
        #[test]
        fn a_target_need_not_be_aligned() {
            let one = floats(&[1.0]);
            let w = init("w", FLOAT, &[1], Some((RAW_DATA, &one)));
            let r = run(&[node("Reshape", &["x", "t"], "y")], &[2, 3], 1, &[w, target(&[3, -1])]);
            assert_eq!(r.map(|(shape, _)| shape), Ok(vec![3, 2]));
        }

        /// A reshaped target is still INT64.
        #[test]
        fn reshape_keeps_the_element_type() {
            let u = init("u", INT64, &[1], Some((RAW_DATA, &int64s(&[-1]))));
            let t = init("t", INT64, &[1, 2], Some((RAW_DATA, &int64s(&[3, 2]))));
            let nodes = [node("Reshape", &["t", "u"], "v"), node("Reshape", &["x", "v"], "y")];
            assert_eq!(run(&nodes, &[2, 3], 1, &[u, t]).map(|(shape, _)| shape), Ok(vec![3, 2]));
        }

        /// The model of the issue: a scalar has no elements here, so `[-1, 5]`
        /// made it `[0, 5]`, and Flatten divided by that 0.
        #[test]
        fn flatten_refuses_a_zero_batch() {
            let one = floats(&[1.0]);
            let s = || init("s", FLOAT, &[], Some((RAW_DATA, &one)));
            for dims in [&[-1i64, 5][..], &[-1]] {
                let nodes = [node("Reshape", &["s", "t"], "z"), node("Flatten", &["z"], "y")];
                assert_eq!(run(&nodes, &[1, 1], 1, &[s(), target(dims)]),
                           Err(EngineError::ShapeMismatch), "{:?}", dims);
            }
            // The product is 2^64; wrapped to 0, it would match the scalar.
            let nodes = [node("Reshape", &["s", "t"], "y")];
            assert_eq!(run(&nodes, &[1, 1], 1, &[s(), target(&[1 << 31, 1 << 31, 4])]),
                       Err(EngineError::ShapeOverflow));
        }

        /// Everything else a scalar went through before #1727 still runs, and
        /// gives a tensor without elements.
        #[test]
        fn a_scalar_runs_as_before() {
            let one = floats(&[1.0]);
            let s = || init("s", FLOAT, &[], Some((RAW_DATA, &one)));
            let y = |nodes: &[Vec<u8>], inits: &[Vec<u8>]| {
                let (shape, values) = run(nodes, &[1, 1], 1, inits).expect("run");
                assert!(values.is_empty());
                shape
            };
            for (dims, want) in [(&[-1i64, 5][..], &[0u32, 5][..]), (&[-1], &[0]),
                                 (&[1, 1], &[1, 0]), (&[1], &[1, 0])] {
                assert_eq!(y(&[node("Reshape", &["s", "t"], "y")], &[s(), target(dims)]), want,
                           "{:?}", dims);
            }
            assert_eq!(y(&[node("Flatten", &["s"], "y")], &[s()]), [1, 0]);
            assert_eq!(y(&[node("Reshape", &["s"], "y")], &[s()]), [1, 0]);
            // [0, 5] once more: a copied 0 with a -1, and a target that does not fit.
            for (dims, want) in [(&[0i64, -1][..], [0u32, 1]), (&[2, 3], [0, 0])] {
                let u = init("u", INT64, &[2], Some((RAW_DATA, &int64s(dims))));
                let nodes = [node("Reshape", &["s", "t"], "z"), node("Reshape", &["z", "u"], "y")];
                assert_eq!(y(&nodes, &[s(), target(&[-1, 5]), u]), want, "{:?}", dims);
            }
        }

        /// The GPU MatMul gets bare pointers and sizes, so the shapes are
        /// checked before it. UnsupportedOp is the stub's answer.
        #[test]
        fn gpu_matmul_checks_its_inputs() {
            let v = [1.0f32; 16];
            let mut ws = [0u64; 64];
            let mut e = Box::new(InferenceEngine::empty());
            e.workspace = BumpAllocator::new(ws.as_mut_ptr() as *mut u8, 512);
            let mut n = GraphNode::EMPTY;
            n.op_type = OpType::MatMul;
            (n.inputs[0], n.inputs[1]) = (TensorName::from_bytes(b"a"), TensorName::from_bytes(b"b"));
            for (a, b, want) in [(&[2u32, 4][..], &[4u32, 1][..], EngineError::UnsupportedOp),
                                 (&[0, 2, 4], &[4, 1], EngineError::ShapeMismatch),
                                 (&[2, 4], &[0, 4, 1], EngineError::ShapeMismatch),
                                 (&[2, 4], &[3, 1], EngineError::ShapeMismatch)] {
                e.bind(n.inputs[0], Tensor::new(v.as_ptr(), a));
                e.bind(n.inputs[1], Tensor::new(v.as_ptr(), b));
                assert_eq!(e.exec_matmul_gpu(&n), Err(want), "{:?} {:?}", a, b);
            }
        }

        /// #1098: Conv refuses a weight, bias or input that does not fit the
        /// others. Each of these models passes the loader.
        #[test]
        fn conv_checks_its_inputs() {
            // Values 1, 2, 3, ... so that a filter read at the wrong place shows.
            let count = |name: &str, dims: &[i64]| {
                let v: Vec<f32> = (1..=dims.iter().product::<i64>()).map(|i| i as f32).collect();
                init(name, FLOAT, dims, Some((RAW_DATA, &floats(&v))))
            };
            // x is [1, 2, 2, 2] = 1..8; `e` has five dimensions and no elements.
            let conv = |inputs: &[&str], w: &[i64], b: &[i64], e: &[i64]| {
                let nodes = [node("Reshape", &["s", "t"], "e"), node("Conv", inputs, "y")];
                run(&nodes, &[1, 2, 2, 2], 1, &[count("s", &[]), target(e), count("w", w), count("b", b)])
            };
            let refused = Err(EngineError::ShapeMismatch);
            let (xw, xwb) = (&["x", "w"][..], &["x", "w", "b"][..]);
            let none = &[-1i64, 1, 1, 1, 1][..];

            let plain = Ok((vec![1, 2, 1, 1], vec![204.0, 492.0]));
            let biased = Ok((vec![1, 2, 1, 1], vec![205.0, 494.0]));
            assert_eq!(conv(xw, &[2, 2, 2, 2], &[1], none), plain);
            assert_eq!(conv(xwb, &[2, 2, 2, 2], &[2], none), biased);
            // Further dimensions of 1, the bias's shape and extra bias values
            // are ignored.
            assert_eq!(conv(xwb, &[2, 2, 2, 2, 1], &[1, 2, 1, 1], none), biased);
            assert_eq!(conv(xwb, &[2, 2, 2, 2], &[3], none), biased);

            // Before #1098: [204, 492], the second filter read from the end of
            // the first. Its own values give 636.
            assert_eq!(conv(xw, &[2, 3, 2, 2], &[1], none), refused, "too many channels");
            assert_eq!(conv(xw, &[2, 1, 2, 2], &[1], none), refused, "too few channels");
            assert_eq!(conv(xwb, &[2, 2, 2, 2], &[1], none), refused, "short bias");
            assert_eq!(conv(&["x", "e"], &[1], &[1], &[2, 2, 2, 2, -1]), refused, "empty weight");
            assert_eq!(conv(&["e", "w"], &[2, 2, 2, 2], &[1], &[1, 2, 2, 2, -1]), refused, "empty input");
            // An output without elements reads nothing, so this still runs.
            assert_eq!(conv(&["e", "w"], &[2, 1, 2, 2], &[1], &[-1, 2, 2, 2]), Ok((vec![0, 2, 1, 1], vec![])));
        }

        /// A target with the batch size written in does not fit a larger batch,
        /// and a target the parser found no data for is not bound. Both give
        /// `[batch, features]`; batched MNIST depends on the first.
        #[test]
        fn a_target_that_cannot_apply_flattens() {
            let reshape = || [node("Reshape", &["x", "t"], "y")];
            for (dims, batch, want) in [(&[1i64, 6][..], 1, [1, 6]), (&[1, 6], 4, [4, 6]),
                                        (&[-1, 6], 4, [4, 6]), (&[0, -1], 4, [4, 6])] {
                let r = run(&reshape(), &[1, 2, 3], batch, &[target(dims)]);
                assert_eq!(r.map(|(shape, _)| shape), Ok(want.to_vec()), "{:?} x{}", dims, batch);
            }
            let one = floats(&[1.0]);
            let inits = [init("w", FLOAT, &[1], Some((RAW_DATA, &one))),
                         init("t", INT64, &[2], None)];
            let r = run(&reshape(), &[2, 3, 4], 1, &inits);
            assert_eq!(r.map(|(shape, _)| shape), Ok(vec![2, 12]));
        }

        /// A failed inference leaves the engine usable.
        #[test]
        fn a_good_inference_follows_a_failed_one() {
            let f = floats(&[3.0, 4.0]);
            let w = init("w", FLOAT, &[2, 1], Some((RAW_DATA, &f)));
            let good = load(&model_of(&[node("MatMul", &["x", "w"], "y")], &[1, 2], &[w]))
                .expect("load");
            let bad = load(&model_of(&[node("Reshape", &["x", "t"], "y")], &[1, 2],
                                     &[target(&[-2, 1])])).expect("load");
            let x = [1.0f32, 2.0];
            for (idx, want) in [(good, Some(11.0)), (bad, None), (good, Some(11.0))] {
                let mut y = [0.0f32; 4];
                // SAFETY: both arrays are live and sized as passed.
                let r = unsafe { run_inference(idx, x.as_ptr(), 2, y.as_mut_ptr(), 4) };
                assert_eq!(r.ok().map(|_| y[0]), want);
            }
            registry::unload_model(good).expect("unload");
            registry::unload_model(bad).expect("unload");
        }
    }
}
