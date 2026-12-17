//! Bare-metal SLM-OS GPU backend (M6.A wired, M6.B HMMA deferred).
//!
//! Exposes a backend the M5 decoder dispatches through, over the
//! operator library on the cold-channel (UEFI-direct) GPU path. (It
//! first read a channel handoff staged by a Linux helper before kexec;
//! that parser went with Jetson kexec boot, #1252.)
//! Per-op tier is read from `TIER_TABLE`,
//! populated at boot by `oplib_probe_run` (kernel-side) calling
//! `slm_runtime_set_tier_simt`.
//!
//! Status: **W1–W7 SIMT kernels wired** (RMSNORM, EMBEDDING, Q4K_DOT,
//! GQA_ATTN, SWIGLU, Q4K_DEQUANT, ROPE) and validated end-to-end on
//! Jetson Orin Nano (1169 dispatches in a single SmolLM2 prompt run,
//! 2026-05-10). M6.B HMMA tensor-core kernels are still deferred —
//! tier table just keeps those ops on SIMT.
//!
//! Every `OperatorLibraryBackend::dispatch_*` method self-gates on
//! `select_tier(op_kind) == Tier::Simt`; if the boot probe didn't
//! flip the op to SIMT (no SASS, no cold channel, etc.), the dispatch
//! returns `BackendError::NotAvailable` and `forward.rs` falls back
//! to the M4 CPU NEON kernel.
//!
//! Hosted `cargo test` builds (`#[cfg(test)]`) link in always-fail
//! FFI stubs so the backend tests run without a real GPU channel.
//!
//! See `docs/archive/plans/gpu-slm-handoff.md` for the full design and
//! per-section bring-up plan.

#![cfg(feature = "slm")]

use core::sync::atomic::{AtomicU8, Ordering};

/// Op kind. Mirror of `enum slm_gpu_op_kind` in
/// `kernel/include/gpu_handoff.h` — keep the discriminants in sync.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum OpKind {
    RmsNorm   = 0,
    Rope      = 1,
    Embedding = 2,
    Q4kDot    = 3,
    Q4kGemm   = 4,
    GqaAttn   = 5,
    SwiGlu    = 6,
    LmHead    = 7,
}

impl OpKind {
    /// Total number of op kinds. Keep in sync with the enum.
    pub const COUNT: usize = 8;
}

/// Tier preference. Mirror of `SLM_GPU_TIER_*` in
/// `kernel/include/gpu_handoff.h`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum Tier {
    /// Pick Tier1 if available; fall back to Tier2 then CPU.
    Auto = 0,
    /// Tier 1: HMMA tensor cores. Highest throughput.
    Hmma = 1,
    /// Tier 2: CUDA-core FP16 SIMT. Slower but always present.
    Simt = 2,
    /// Skip GPU entirely; route to the M4 CPU NEON path.
    Cpu  = 3,
}

/// Backend error codes. The CPU fallback computes the same thing
/// whatever the variant; the variant says why the GPU did not, and
/// `slm::backend_stats` counts it (#1349, `slm gpu ops`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BackendError {
    /// No GPU channel is available to dispatch on: the dispatch FFI
    /// returned `SLM_GPU_ERR_CHANNEL_DOWN`. (Named for the staged
    /// handoff page of the removed kexec path, #1252.)
    NoHandoff,
    /// The tier table says CPU for this op kind.
    NotAvailable,
    /// Slice / dimension mismatch with the op descriptor.
    BadShape,
    /// The semaphore poll timed out.
    Timeout,
    /// The dispatch FFI failed with this return code (no operator-library
    /// scratch, no bring-up, a size cap, or the dispatch itself).
    Dispatch(i32),
}

/// `SLM_GPU_ERR_CHANNEL_DOWN` in `kernel/include/slm_ffi.h`.
pub const SLM_GPU_ERR_CHANNEL_DOWN: i32 = -21;

/// The error for a non-zero dispatch FFI return code.
pub fn dispatch_error(rc: i32) -> BackendError {
    if rc == SLM_GPU_ERR_CHANNEL_DOWN {
        BackendError::NoHandoff
    } else {
        BackendError::Dispatch(rc)
    }
}

// =====================================================================
// Backend trait + stub
// =====================================================================

/// The trait M5 dispatches through. M6.A-3 wires the actual
/// pushbuffer generation / semaphore polling for each op kind on
/// top of this; until then, callers see `StubBackend` which always
/// reports `NotAvailable` so the engine falls through to CPU.
pub trait Backend {
    fn execute(
        &self,
        op_kind: OpKind,
        tier: Tier,
        weight_va: u64,
        input: &[u8],
        output: &mut [u8],
    ) -> Result<(), BackendError>;
}

/// Stub backend used when no GPU channel is available. Always errors
/// out to `NotAvailable` so M5 falls through to CPU.
pub struct StubBackend;

impl Backend for StubBackend {
    fn execute(
        &self,
        _op_kind: OpKind,
        _tier: Tier,
        _weight_va: u64,
        _input: &[u8],
        _output: &mut [u8],
    ) -> Result<(), BackendError> {
        Err(BackendError::NotAvailable)
    }
}

// =====================================================================
// OperatorLibraryBackend — real GPU-dispatch backend (#714 §B.3)
// =====================================================================
//
// The original `Backend` trait above is one-input/one-output shaped,
// which doesn't fit ops like RMSNORM (x + gamma → out) or GQA_ATTN
// (Q + K + V → out). `OperatorLibraryBackend` instead exposes per-op
// methods whose signatures match each op's natural shape; forward.rs
// calls the one matching the op it's about to execute. The methods
// route through per-op extern "C" FFI shims that handle the
// CPU↔GPU staging round-trip via the operator library scratch slots.
//
// Self-gating: each method first reads `select_tier(op_kind)` and
// returns `BackendError::NotAvailable` if the entry is `Tier::Cpu`
// (i.e. the boot probe in #714 §B.2 didn't flip it to `Tier::Simt`).
// That keeps the dispatch path inert on platforms / boot states
// where the operator library isn't staged — forward.rs's CPU
// fallback then handles the op as it does today.

/// Real backend for the SLM operator library. Sits behind every
/// hybrid-forward call site in `runtime/src/slm/forward.rs`; per-op
/// methods route through FFI to `slm_oplib_dispatch` on the kernel
/// side.
pub struct OperatorLibraryBackend;

#[cfg(not(test))]
unsafe extern "C" {
    /// See `kernel/include/slm_ffi.h` for the full contract.
    fn slm_runtime_dispatch_rmsnorm_simt(
        x_cpu_in: *const u8,
        gamma_cpu_in: *const u8,
        out_cpu_out: *mut u8,
        n_rows: u32,
        n: u32,
        eps_bits: u32,
    ) -> i32;

    /// W2: stage `len` bytes of CPU-resident weight data into the
    /// GPU weights pool. Returns 0 + writes `*out_gpu_va` on success;
    /// returns -1 on null arg, zero len, no weights pool, pool
    /// exhausted, or a failed copy into the pool's chunks. See
    /// `kernel/include/slm_ffi.h` for the full contract.
    fn slm_runtime_stage_weight(
        cpu_bytes: *const u8,
        len: u64,
        out_gpu_va: *mut u64,
    ) -> i32;

    /// Give back a tensor `slm_runtime_stage_weight` staged: its GPU VA
    /// and length (#1556). 0, or -1 when no staged tensor matches.
    fn slm_runtime_release_weight(gpu_va: u64, len: u64) -> i32;

    /// W4: dispatch EMBEDDING against a GPU-resident table previously
    /// staged via `slm_runtime_stage_weight`. Output FP16 row of
    /// `embedding_length * 2` bytes is written into `out_cpu_out`.
    fn slm_runtime_dispatch_embedding_simt(
        table_gpu_va: u64,
        table_size_bytes: u64,
        token_id: u32,
        out_cpu_out: *mut u8,
        embedding_length: u32,
        table_row_bytes: u32,
    ) -> i32;

    /// W5: dispatch Q4K_DOT against a GPU-resident weight matrix.
    /// `x_cpu_in` is FP16 of length `k`; `out_cpu_out` is FP32 of
    /// length `n`. The kernel-side FFI memcpys both ends through
    /// scratch slots; caller does not deal with GPU staging.
    fn slm_runtime_dispatch_q4k_dot_simt(
        x_cpu_in: *const u8,
        weights_gpu_va: u64,
        weights_size_bytes: u64,
        out_cpu_out: *mut u8,
        k: u32,
        n: u32,
    ) -> i32;

    /// W6: dispatch GQA_ATTN with per-call CPU staging of Q/K/V.
    /// FP16 throughout. seq_len capped by 64 KB scratch slot.
    fn slm_runtime_dispatch_gqa_attn_simt(
        q_cpu_in: *const u8,
        k_cpu_in: *const u8,
        v_cpu_in: *const u8,
        out_cpu_out: *mut u8,
        n_head_q: u32,
        n_head_kv: u32,
        head_dim: u32,
        seq_len: u32,
    ) -> i32;

    /// W7: dispatch SWIGLU element-wise on n FP16 elements.
    /// `out[i] = silu(gate[i]) * up[i]`. n capped at 32 768 by
    /// the 64 KB scratch slot.
    fn slm_runtime_dispatch_swiglu_simt(
        gate_cpu_in: *const u8,
        up_cpu_in: *const u8,
        out_cpu_out: *mut u8,
        n: u32,
    ) -> i32;
}

/// `cargo test` doesn't link the kernel-side FFI; the host-side
/// stub returns -1 so backend tests can verify the
/// `BackendError::NotAvailable` fall-through path without staging
/// a real GPU channel. Marked `unsafe` to match the production
/// `extern "C"` signature so callers don't trip the
/// `unused_unsafe` lint when both branches compile.
#[cfg(test)]
unsafe fn slm_runtime_dispatch_rmsnorm_simt(
    _x_cpu_in: *const u8,
    _gamma_cpu_in: *const u8,
    _out_cpu_out: *mut u8,
    _n_rows: u32,
    _n: u32,
    _eps_bits: u32,
) -> i32 {
    -1
}

/// `cargo test` stand-in for the kernel's weights pool: the tensors this
/// thread has staged, or `None` (the default) for a boot with no pool,
/// where staging fails. The kernel tests run the real pool.
#[cfg(test)]
pub(crate) mod test_pool {
    use alloc::vec::Vec;
    use core::cell::RefCell;

    std::thread_local! {
        static LIVE: RefCell<Option<Vec<(u64, u64)>>> = const { RefCell::new(None) };
        static NEXT: core::cell::Cell<u64> = const { core::cell::Cell::new(0x1000) };
    }

    /// Give this thread an empty pool, or take it away.
    pub fn enable(on: bool) {
        LIVE.with(|l| *l.borrow_mut() = on.then(Vec::new));
    }

    /// Tensors staged and not released.
    pub fn live() -> usize {
        LIVE.with(|l| l.borrow().as_ref().map_or(0, Vec::len))
    }

    pub fn stage(len: u64) -> Option<u64> {
        LIVE.with(|l| {
            let mut l = l.borrow_mut();
            let live = l.as_mut()?;
            let va = NEXT.with(|n| n.replace(n.get() + len.next_multiple_of(256)));
            live.push((va, len));
            Some(va)
        })
    }

    /// Panics on a release that matches nothing: the caller freed twice.
    pub fn release(va: u64, len: u64) -> i32 {
        LIVE.with(|l| {
            let mut l = l.borrow_mut();
            let Some(live) = l.as_mut() else { return -1 };
            let i = live.iter().position(|&e| e == (va, len)).expect("released a tensor that is not staged");
            live.swap_remove(i);
            0
        })
    }
}

#[cfg(test)]
unsafe fn slm_runtime_stage_weight(
    _cpu_bytes: *const u8,
    len: u64,
    out_gpu_va: *mut u64,
) -> i32 {
    match test_pool::stage(len) {
        Some(va) => {
            // SAFETY: the caller passes a valid out-pointer.
            unsafe { *out_gpu_va = va };
            0
        }
        None => -1,
    }
}

#[cfg(test)]
unsafe fn slm_runtime_release_weight(gpu_va: u64, len: u64) -> i32 {
    test_pool::release(gpu_va, len)
}

#[cfg(test)]
unsafe fn slm_runtime_dispatch_embedding_simt(
    _table_gpu_va: u64,
    _table_size_bytes: u64,
    _token_id: u32,
    _out_cpu_out: *mut u8,
    _embedding_length: u32,
    _table_row_bytes: u32,
) -> i32 {
    -1
}

#[cfg(test)]
unsafe fn slm_runtime_dispatch_q4k_dot_simt(
    _x_cpu_in: *const u8,
    _weights_gpu_va: u64,
    _weights_size_bytes: u64,
    _out_cpu_out: *mut u8,
    _k: u32,
    _n: u32,
) -> i32 {
    -1
}

#[cfg(test)]
unsafe fn slm_runtime_dispatch_gqa_attn_simt(
    _q_cpu_in: *const u8,
    _k_cpu_in: *const u8,
    _v_cpu_in: *const u8,
    _out_cpu_out: *mut u8,
    _n_head_q: u32,
    _n_head_kv: u32,
    _head_dim: u32,
    _seq_len: u32,
) -> i32 {
    -1
}

#[cfg(test)]
unsafe fn slm_runtime_dispatch_swiglu_simt(
    _gate_cpu_in: *const u8,
    _up_cpu_in: *const u8,
    _out_cpu_out: *mut u8,
    _n: u32,
) -> i32 {
    -1
}

impl OperatorLibraryBackend {
    /// Dispatch an RMSNORM through the GPU operator library. Returns
    /// `Ok(())` on success (output bytes written to `out`), or
    /// `BackendError::NotAvailable` if the tier table says CPU, or
    /// [`dispatch_error`] of the FFI's code if it failed (`NoHandoff`
    /// when the cold channel is down, else `Dispatch(rc)`). Caller —
    /// usually `forward.rs` — falls back to the CPU NEON kernel on
    /// any error.
    ///
    /// Shapes: `x` and `out` are `[n_rows × n]` FP16; `gamma` is
    /// `[n]` FP16. `eps` is converted to its IEEE 754 FP32 bit
    /// pattern at the FFI boundary because the kernel build forbids
    /// FP types (`-mgeneral-regs-only`); the Rust side handles the
    /// conversion since FP arithmetic is allowed here.
    pub fn dispatch_rmsnorm(
        x: &[u16],
        gamma: &[u16],
        out: &mut [u16],
        n_rows: u32,
        n: u32,
        eps: f32,
    ) -> Result<(), BackendError> {
        if select_tier(OpKind::RmsNorm) != Tier::Simt {
            return Err(BackendError::NotAvailable);
        }
        /* Defensive shape checks: the FFI itself validates these but
         * surfacing them here as `BadShape` rather than `NotAvailable`
         * helps diagnose forward.rs bugs vs missing-staging. */
        let expected = (n_rows as usize) * (n as usize);
        if x.len() != expected || out.len() != expected ||
           gamma.len() != (n as usize) {
            return Err(BackendError::BadShape);
        }
        if n_rows == 0 || n == 0 {
            return Err(BackendError::BadShape);
        }

        let eps_bits = eps.to_bits();
        // SAFETY: `x`, `gamma` are valid for `expected*2 / n*2` bytes
        // respectively; `out` is valid for `expected*2` bytes mutable.
        // The FFI copies these into GPU scratch slots and writes the
        // result back into `out`'s memory; no aliasing because `out`
        // is a `&mut` slice and `x` / `gamma` are `&` slices. The
        // FFI never retains the pointers past return.
        let rc = unsafe {
            slm_runtime_dispatch_rmsnorm_simt(
                x.as_ptr() as *const u8,
                gamma.as_ptr() as *const u8,
                out.as_mut_ptr() as *mut u8,
                n_rows,
                n,
                eps_bits,
            )
        };
        if rc != 0 {
            return Err(dispatch_error(rc));
        }
        Ok(())
    }

    /// W4: dispatch EMBEDDING against a GPU-resident table. The
    /// table's `gpu_va` and `size_bytes` come from
    /// `LoadedSlm::gpu_tensor_map`. The FFI memcpys the FP16 output
    /// row into `out` (caller pre-sizes to `embedding_length`
    /// elements).
    pub fn dispatch_embedding(
        table_gpu_va: u64,
        table_size_bytes: usize,
        token_id: u32,
        out: &mut [u16],
        embedding_length: u32,
        table_row_bytes: u32,
    ) -> Result<(), BackendError> {
        if select_tier(OpKind::Embedding) != Tier::Simt {
            return Err(BackendError::NotAvailable);
        }
        if embedding_length == 0 || table_row_bytes == 0 ||
           table_gpu_va == 0 {
            return Err(BackendError::BadShape);
        }
        if (out.len() as u32) != embedding_length {
            return Err(BackendError::BadShape);
        }
        // SAFETY: `out` is valid for `out.len() * 2` bytes mutable;
        // FFI writes exactly `embedding_length * 2` bytes there and
        // does not retain the pointer past return.
        let rc = unsafe {
            slm_runtime_dispatch_embedding_simt(
                table_gpu_va,
                table_size_bytes as u64,
                token_id,
                out.as_mut_ptr() as *mut u8,
                embedding_length,
                table_row_bytes,
            )
        };
        if rc != 0 {
            return Err(dispatch_error(rc));
        }
        Ok(())
    }

    /// W5: dispatch Q4K_DOT against a GPU-resident weight matrix.
    /// `x` is FP16 length `k`; `out` is FP32 length `n`. The
    /// caller is responsible for shape validity (`k % 256 == 0`)
    /// and ensuring the weights tensor was previously staged so
    /// `weights_gpu_va` is non-zero.
    pub fn dispatch_q4k_dot(
        x: &[u16],
        weights_gpu_va: u64,
        weights_size_bytes: usize,
        out: &mut [f32],
        k: u32,
        n: u32,
    ) -> Result<(), BackendError> {
        if select_tier(OpKind::Q4kDot) != Tier::Simt {
            return Err(BackendError::NotAvailable);
        }
        if k == 0 || n == 0 || (k & 255) != 0 || weights_gpu_va == 0 {
            return Err(BackendError::BadShape);
        }
        if x.len() != k as usize || out.len() != n as usize {
            return Err(BackendError::BadShape);
        }
        // SAFETY: `x` valid for `x.len() * 2` bytes; `out` valid for
        // `out.len() * 4` bytes mutable. FFI doesn't retain pointers.
        let rc = unsafe {
            slm_runtime_dispatch_q4k_dot_simt(
                x.as_ptr() as *const u8,
                weights_gpu_va,
                weights_size_bytes as u64,
                out.as_mut_ptr() as *mut u8,
                k,
                n,
            )
        };
        if rc != 0 {
            return Err(dispatch_error(rc));
        }
        Ok(())
    }

    /// W6: dispatch GQA_ATTN with per-call CPU staging of Q/K/V.
    /// All inputs/outputs FP16. The KV scratch slot caps `seq_len`
    /// — for Qwen2.5-1.5B (n_head_kv=2, head_dim=128) that's 128
    /// positions; longer contexts must fall back to CPU.
    pub fn dispatch_gqa_attn(
        q: &[u16],
        k: &[u16],
        v: &[u16],
        out: &mut [u16],
        n_head_q: u32,
        n_head_kv: u32,
        head_dim: u32,
        seq_len: u32,
    ) -> Result<(), BackendError> {
        if select_tier(OpKind::GqaAttn) != Tier::Simt {
            return Err(BackendError::NotAvailable);
        }
        if n_head_q == 0 || n_head_kv == 0 || head_dim == 0 || seq_len == 0 {
            return Err(BackendError::BadShape);
        }
        if (n_head_q % n_head_kv) != 0 {
            return Err(BackendError::BadShape);
        }
        let q_len  = (n_head_q  as usize).checked_mul(head_dim as usize)
            .ok_or(BackendError::BadShape)?;
        let kv_len = (seq_len as usize).checked_mul(n_head_kv as usize)
            .and_then(|v| v.checked_mul(head_dim as usize))
            .ok_or(BackendError::BadShape)?;
        if q.len() != q_len || out.len() != q_len ||
           k.len() != kv_len || v.len() != kv_len {
            return Err(BackendError::BadShape);
        }
        // SAFETY: q/k/v valid for q.len()*2 / k.len()*2 / v.len()*2
        // bytes; out valid for out.len()*2 bytes mutable. FFI doesn't
        // retain pointers past return.
        let rc = unsafe {
            slm_runtime_dispatch_gqa_attn_simt(
                q.as_ptr() as *const u8,
                k.as_ptr() as *const u8,
                v.as_ptr() as *const u8,
                out.as_mut_ptr() as *mut u8,
                n_head_q,
                n_head_kv,
                head_dim,
                seq_len,
            )
        };
        if rc != 0 {
            return Err(dispatch_error(rc));
        }
        Ok(())
    }

    /// W7: dispatch SWIGLU element-wise on n FP16 elements.
    /// `out[i] = silu(gate[i]) * up[i]`. Caller pre-computes
    /// gate and up via the per-projection matmul path; this
    /// shim only handles the silu+multiply step.
    pub fn dispatch_swiglu(
        gate: &[u16],
        up: &[u16],
        out: &mut [u16],
        n: u32,
    ) -> Result<(), BackendError> {
        if select_tier(OpKind::SwiGlu) != Tier::Simt {
            return Err(BackendError::NotAvailable);
        }
        if n == 0 {
            return Err(BackendError::BadShape);
        }
        if gate.len() != n as usize ||
           up.len() != n as usize ||
           out.len() != n as usize {
            return Err(BackendError::BadShape);
        }
        // SAFETY: gate/up valid for n*2 bytes each; out valid for
        // n*2 bytes mutable. FFI doesn't retain pointers.
        let rc = unsafe {
            slm_runtime_dispatch_swiglu_simt(
                gate.as_ptr() as *const u8,
                up.as_ptr() as *const u8,
                out.as_mut_ptr() as *mut u8,
                n,
            )
        };
        if rc != 0 {
            return Err(dispatch_error(rc));
        }
        Ok(())
    }

    /// W2: stage `bytes` into the GPU weights pool. Returns the
    /// `(gpu_va, size)` pair that `slm load` (W3) records in the
    /// model's `gpu_tensor_map`. On any failure (no weights pool,
    /// pool exhausted, walk failure) returns
    /// `BackendError::NotAvailable` — the load path treats it as
    /// "skip this tensor; forward.rs falls through to CPU".
    ///
    /// Empty input is rejected with `BadShape` to surface caller
    /// bugs rather than silently no-op.
    pub fn stage_tensor(bytes: &[u8]) -> Result<crate::slm::registry::GpuTensorRef,
                                                BackendError> {
        if bytes.is_empty() {
            return Err(BackendError::BadShape);
        }
        let mut gpu_va: u64 = 0;
        // SAFETY: `bytes` is valid for `bytes.len()` bytes for the
        // duration of the call; the FFI copies and does not retain
        // the pointer. `&mut gpu_va` is exclusive.
        let rc = unsafe {
            slm_runtime_stage_weight(
                bytes.as_ptr(),
                bytes.len() as u64,
                &mut gpu_va as *mut u64,
            )
        };
        if rc != 0 {
            return Err(BackendError::NotAvailable);
        }
        Ok(crate::slm::registry::GpuTensorRef {
            gpu_va,
            size_bytes: bytes.len(),
        })
    }

    /// Give a tensor [`Self::stage_tensor`] staged back to the pool
    /// (#1556). Nothing may dispatch with `t` afterwards. False when the
    /// kernel has no such tensor, which means it was released already.
    pub fn release_tensor(t: crate::slm::registry::GpuTensorRef) -> bool {
        // SAFETY: plain values; the kernel checks them against its table.
        unsafe { slm_runtime_release_weight(t.gpu_va, t.size_bytes as u64) == 0 }
    }
}

// =====================================================================
// Per-op tier preference table
// =====================================================================

/// Per-op tier preference, defaulting to CPU on every op. The
/// session-launch smoke test (M6.A-4) flips entries to `Hmma` /
/// `Simt` after dispatching a tiny test kernel for each op kind.
/// On a fresh boot — and during M6.A-1 scaffolding — the table
/// stays all-CPU so the engine routes every op to the M4 NEON
/// path.
static TIER_TABLE: [AtomicTier; OpKind::COUNT] = [
    AtomicTier::new(Tier::Cpu), // RmsNorm
    AtomicTier::new(Tier::Cpu), // Rope
    AtomicTier::new(Tier::Cpu), // Embedding
    AtomicTier::new(Tier::Cpu), // Q4kDot
    AtomicTier::new(Tier::Cpu), // Q4kGemm
    AtomicTier::new(Tier::Cpu), // GqaAttn
    AtomicTier::new(Tier::Cpu), // SwiGlu
    AtomicTier::new(Tier::Cpu), // LmHead
];

/// Look up the preferred tier for an op. Reads are lock-free.
pub fn select_tier(op_kind: OpKind) -> Tier {
    TIER_TABLE[op_kind as usize].load()
}

/// Set the preferred tier for an op. The session-launch smoke
/// test calls this after probing each Tier-1 kernel.
pub fn set_tier(op_kind: OpKind, tier: Tier) {
    TIER_TABLE[op_kind as usize].store(tier);
}

/// Reset every op back to CPU. Used by tests; future uses include
/// a `slm gpu reset` shell verb that re-runs the smoke probes.
#[cfg(test)]
pub(crate) fn reset_tier_table() {
    for slot in TIER_TABLE.iter() {
        slot.store(Tier::Cpu);
    }
}

/// FFI shim for the C-side oplib probe (#714 §B.2). Called once per
/// successfully-probed op_kind; flips the matching `TIER_TABLE`
/// entry from `Tier::Cpu` (the boot default) to `Tier::Simt` so the
/// SLM forward path routes that op through the GPU dispatcher
/// instead of the CPU NEON kernel.
///
/// Returns 0 on success, -1 if `op_kind` is out of range. Never
/// panics; safe to call from C without an unwind handler. Caller
/// responsibility: only invoke after the dispatcher has validated
/// the op (today: registry hit + cbuf/launch-shape build accepted
/// a fixture; once #714 §B.3 lands: real Backend::execute against
/// the embedded CPU reference).
///
/// SAFETY: no pointer arguments; bounds-checks `op_kind` before
/// indexing `TIER_TABLE`. The atomic store is lock-free, so
/// concurrent callers can't corrupt the table.
#[cfg(not(test))]
#[unsafe(no_mangle)]
pub extern "C" fn slm_runtime_set_tier_simt(op_kind: u32) -> i32 {
    if (op_kind as usize) >= OpKind::COUNT {
        return -1;
    }
    TIER_TABLE[op_kind as usize].store(Tier::Simt);
    0
}

/// Readback shim for the `slm gpu` shell verb. Returns the current
/// `Tier` value (`SLM_GPU_TIER_*`) for `op_kind`, or `-1` on out-of-
/// range. Lock-free atomic load.
///
/// SAFETY: no pointer arguments; bounds-checks `op_kind`.
#[cfg(not(test))]
#[unsafe(no_mangle)]
pub extern "C" fn slm_runtime_get_tier(op_kind: u32) -> i32 {
    if (op_kind as usize) >= OpKind::COUNT {
        return -1;
    }
    TIER_TABLE[op_kind as usize].load() as i32
}

// =====================================================================
// AtomicTier — atomic wrapper around `Tier`
// =====================================================================

/// `core::sync::atomic` does not have a generic enum atomic, so wrap
/// `AtomicU8` with safe `Tier` accessors.
struct AtomicTier(AtomicU8);

impl AtomicTier {
    const fn new(t: Tier) -> Self {
        Self(AtomicU8::new(t as u8))
    }

    fn load(&self) -> Tier {
        match self.0.load(Ordering::Relaxed) {
            0 => Tier::Auto,
            1 => Tier::Hmma,
            2 => Tier::Simt,
            _ => Tier::Cpu,
        }
    }

    fn store(&self, t: Tier) {
        self.0.store(t as u8, Ordering::Relaxed);
    }
}

// =====================================================================
// Tests (hosted)
// =====================================================================

#[cfg(test)]
mod tests {
    use super::*;

    /// Helper: every test that touches `TIER_TABLE` should reset it
    /// first since the table is global. `cargo test` runs tests
    /// concurrently by default, so these tests must run single-threaded
    /// (`cargo test -- --test-threads=1`); document that here so a
    /// future maintainer doesn't get confused by spurious flakes.
    fn reset_globals() {
        reset_tier_table();
    }

    #[test]
    fn tier_table_defaults_to_cpu() {
        reset_globals();
        let kinds = [
            OpKind::RmsNorm,   OpKind::Rope,    OpKind::Embedding,
            OpKind::Q4kDot,    OpKind::Q4kGemm, OpKind::GqaAttn,
            OpKind::SwiGlu,    OpKind::LmHead,
        ];
        for k in kinds {
            assert_eq!(select_tier(k), Tier::Cpu, "{:?} should default to Cpu", k);
        }
    }

    #[test]
    fn tier_table_set_then_get_round_trips() {
        reset_globals();
        set_tier(OpKind::Q4kDot, Tier::Hmma);
        assert_eq!(select_tier(OpKind::Q4kDot), Tier::Hmma);

        set_tier(OpKind::Q4kDot, Tier::Simt);
        assert_eq!(select_tier(OpKind::Q4kDot), Tier::Simt);

        set_tier(OpKind::Q4kDot, Tier::Auto);
        assert_eq!(select_tier(OpKind::Q4kDot), Tier::Auto);

        set_tier(OpKind::Q4kDot, Tier::Cpu);
        assert_eq!(select_tier(OpKind::Q4kDot), Tier::Cpu);
    }

    #[test]
    fn stub_backend_always_returns_not_available() {
        reset_globals();
        let backend = StubBackend;
        let kinds = [
            OpKind::RmsNorm,   OpKind::Rope,    OpKind::Embedding,
            OpKind::Q4kDot,    OpKind::Q4kGemm, OpKind::GqaAttn,
            OpKind::SwiGlu,    OpKind::LmHead,
        ];
        let tiers = [Tier::Auto, Tier::Hmma, Tier::Simt, Tier::Cpu];
        let mut input  = [0u8; 16];
        let mut output = [0u8; 16];
        for k in kinds {
            for t in tiers {
                let r = backend.execute(k, t, 0, &mut input, &mut output);
                assert_eq!(r, Err(BackendError::NotAvailable),
                           "kind={:?} tier={:?} should be NotAvailable", k, t);
            }
        }
    }

    /* OperatorLibraryBackend::dispatch_rmsnorm — #714 §B.3 hosted
     * tests. The kernel-side FFI is stubbed to always return -1 in
     * `cargo test` (the `#[cfg(test)]` shim above), so dispatch
     * goes through the early `Tier::Cpu` short-circuit when the
     * tier table holds the boot default (`NotAvailable`), and falls
     * through to the "FFI returned -1 → Dispatch(-1)" branch when
     * the tier is forced to Simt (#1349). Both paths surface as `NotAvailable` to the
     * caller so forward.rs's CPU fallback fires; the tests below
     * verify that mapping plus the BadShape pre-flight checks. */

    #[test]
    fn oplib_backend_returns_not_available_when_tier_is_cpu() {
        reset_globals();
        /* Boot default for every op is Tier::Cpu. */
        assert_eq!(select_tier(OpKind::RmsNorm), Tier::Cpu);
        let x = [0u16; 256];
        let gamma = [0u16; 256];
        let mut out = [0u16; 256];
        let r = OperatorLibraryBackend::dispatch_rmsnorm(
            &x, &gamma, &mut out, 1, 256, 1.0e-6,
        );
        assert_eq!(r, Err(BackendError::NotAvailable));
    }

    #[test]
    fn oplib_backend_returns_dispatch_rc_when_ffi_fails() {
        reset_globals();
        /* Force Simt so the tier short-circuit doesn't fire; the
         * cfg(test) FFI stub returns -1, which dispatch_rmsnorm
         * reports as Dispatch(-1): the GPU was tried and failed, not
         * skipped by the tier table (#1349). */
        set_tier(OpKind::RmsNorm, Tier::Simt);
        let x = [0u16; 256];
        let gamma = [0u16; 256];
        let mut out = [0u16; 256];
        let r = OperatorLibraryBackend::dispatch_rmsnorm(
            &x, &gamma, &mut out, 1, 256, 1.0e-6,
        );
        assert_eq!(r, Err(BackendError::Dispatch(-1)));
    }

    #[test]
    fn dispatch_error_maps_channel_down_to_no_handoff() {
        assert_eq!(dispatch_error(SLM_GPU_ERR_CHANNEL_DOWN), BackendError::NoHandoff);
        assert_eq!(dispatch_error(-1), BackendError::Dispatch(-1));
        assert_eq!(dispatch_error(-20), BackendError::Dispatch(-20));
    }

    #[test]
    fn oplib_backend_rejects_shape_mismatch() {
        reset_globals();
        set_tier(OpKind::RmsNorm, Tier::Simt);
        let x = [0u16; 256];
        let gamma = [0u16; 128];   /* gamma.len() != n */
        let mut out = [0u16; 256];
        let r = OperatorLibraryBackend::dispatch_rmsnorm(
            &x, &gamma, &mut out, 1, 256, 1.0e-6,
        );
        assert_eq!(r, Err(BackendError::BadShape));
    }

    #[test]
    fn oplib_backend_rejects_zero_dims() {
        reset_globals();
        set_tier(OpKind::RmsNorm, Tier::Simt);
        let x: [u16; 0]     = [];
        let gamma: [u16; 0] = [];
        let mut out: [u16; 0] = [];
        let r = OperatorLibraryBackend::dispatch_rmsnorm(
            &x, &gamma, &mut out, 0, 0, 1.0e-6,
        );
        assert_eq!(r, Err(BackendError::BadShape));
    }

    /* W2 stage_tensor — backend-side shape gate + FFI fall-through. */

    #[test]
    fn stage_tensor_rejects_empty_input() {
        let r = OperatorLibraryBackend::stage_tensor(&[]);
        assert_eq!(r, Err(BackendError::BadShape));
    }

    #[test]
    fn stage_tensor_returns_not_available_when_ffi_fails() {
        /* No test_pool: the cfg(test) stub returns -1, mirroring the
         * kernel-side path on a non-Jetson build (no cold channel,
         * pool size = 0). */
        let bytes = [0u8; 64];
        let r = OperatorLibraryBackend::stage_tensor(&bytes);
        assert_eq!(r, Err(BackendError::NotAvailable));
    }
}
