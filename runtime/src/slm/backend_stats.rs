//! Which backend each per-op hybrid wrapper ran (#1349).
//!
//! The per-op path (`ForwardPath::PerOp`, `forward.rs`) tries the GPU
//! operator library for RMSNorm, embedding, GQA attention, Q4_K matmul and
//! (when a caller exists) SwiGLU, and runs the CPU kernel when that does
//! not happen. Before this module nothing recorded which one ran, so a
//! passing test said nothing about the backend: a GPU defect caught by a
//! failed dispatch, or a tier that never flipped, looked the same as a GPU
//! result.
//!
//! Every hybrid call records exactly one [`Outcome`] here: the GPU ran, the
//! CPU ran by design (the session is not on the per-op path, the tier table
//! says CPU, the shape is outside the kernel, the weight is not staged), or
//! the CPU ran after the GPU dispatch failed (with the error kind and the
//! dispatcher's return code). The counters are relaxed atomics: no lock and
//! no console output, so recording is safe from any context, including
//! next to `g_gpu_dispatch_lock` (the dispatch has returned by then). The
//! shell prints them with `slm gpu ops`; tests read them through
//! [`count`] or `rust_slm_backend_count`.
//!
//! The counters are global, not per session: two sessions on the per-op
//! path at once add to the same rows. Tests reset before they run.

use core::sync::atomic::{AtomicI32, AtomicU64, AtomicU8, Ordering};

use crate::inference::gpu_slm::BackendError;

/// A hybrid wrapper in `forward.rs`. Mirrored by `SLM_HYBRID_OP_*` in
/// `kernel/include/slm_ffi.h`; keep the discriminants in sync.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub enum HybridOp {
    RmsNorm = 0,
    Embedding = 1,
    GqaAttn = 2,
    Q4kDot = 3,
    SwiGlu = 4,
}

impl HybridOp {
    pub const COUNT: usize = 5;
    pub const ALL: [HybridOp; Self::COUNT] =
        [HybridOp::RmsNorm, HybridOp::Embedding, HybridOp::GqaAttn, HybridOp::Q4kDot, HybridOp::SwiGlu];

    pub fn from_u32(v: u32) -> Option<Self> {
        Self::ALL.get(v as usize).copied()
    }
}

/// What one hybrid call ran. Mirrored by `SLM_HYBRID_*` in
/// `kernel/include/slm_ffi.h`; keep the discriminants in sync.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub enum Outcome {
    /// The GPU operator library computed the result.
    Gpu = 0,
    /// CPU by design: the session is not on the per-op path (`--gpu cpu`,
    /// or a session the GPU program gave up on).
    CpuPath = 1,
    /// CPU by design: the tier table says CPU for this op.
    CpuTier = 2,
    /// CPU by design: a shape, quant type or size the GPU kernel does not
    /// take (e.g. GQA past 64 KB of KV, a non-Q4_K weight).
    CpuShape = 3,
    /// CPU by design: the weight this op reads was not staged on the GPU.
    CpuUnstaged = 4,
    /// CPU after a GPU error: the dispatcher rejected the shape forward.rs
    /// passed (`BackendError::BadShape`), a forward.rs defect.
    ErrBadShape = 5,
    /// CPU after a GPU error: no GPU channel (`BackendError::NoHandoff`,
    /// the FFI's `SLM_GPU_ERR_CHANNEL_DOWN`).
    ErrNoChannel = 6,
    /// CPU after a GPU error: the dispatch FFI failed after it counted an
    /// attempt (`BackendError::Dispatch`); [`last_rc`] holds the code.
    ErrDispatch = 7,
}

impl Outcome {
    pub const COUNT: usize = 8;
    pub const ALL: [Outcome; Self::COUNT] = [
        Outcome::Gpu,
        Outcome::CpuPath,
        Outcome::CpuTier,
        Outcome::CpuShape,
        Outcome::CpuUnstaged,
        Outcome::ErrBadShape,
        Outcome::ErrNoChannel,
        Outcome::ErrDispatch,
    ];

    pub fn from_u32(v: u32) -> Option<Self> {
        Self::ALL.get(v as usize).copied()
    }

    /// True for every CPU outcome, by design or after an error.
    pub fn is_fallback(self) -> bool {
        self != Outcome::Gpu
    }

    /// True for the outcomes where the GPU was tried and failed.
    pub fn is_gpu_error(self) -> bool {
        matches!(self, Outcome::ErrBadShape | Outcome::ErrNoChannel | Outcome::ErrDispatch)
    }

    /// The outcome for a dispatch that returned `e`. `NotAvailable` is the
    /// dispatcher's own tier check, so it is by design, not an error.
    pub fn from_error(e: BackendError) -> Self {
        match e {
            BackendError::NotAvailable => Outcome::CpuTier,
            BackendError::BadShape => Outcome::ErrBadShape,
            BackendError::NoHandoff => Outcome::ErrNoChannel,
            BackendError::Timeout | BackendError::Dispatch(_) => Outcome::ErrDispatch,
        }
    }
}

#[allow(clippy::declare_interior_mutable_const)]
const ZERO: AtomicU64 = AtomicU64::new(0);
#[allow(clippy::declare_interior_mutable_const)]
const ROW: [AtomicU64; Outcome::COUNT] = [ZERO; Outcome::COUNT];
static COUNTS: [[AtomicU64; Outcome::COUNT]; HybridOp::COUNT] = [ROW; HybridOp::COUNT];

/// Last outcome per op, `NEVER` until the first call.
const NEVER: u8 = 0xFF;
#[allow(clippy::declare_interior_mutable_const)]
const LAST_INIT: AtomicU8 = AtomicU8::new(NEVER);
static LAST: [AtomicU8; HybridOp::COUNT] = [LAST_INIT; HybridOp::COUNT];

/// Last non-zero dispatch FFI return code per op (0 = none since reset).
#[allow(clippy::declare_interior_mutable_const)]
const RC_INIT: AtomicI32 = AtomicI32::new(0);
static LAST_RC: [AtomicI32; HybridOp::COUNT] = [RC_INIT; HybridOp::COUNT];

/// Record what one call of `op` ran.
#[inline]
pub fn record(op: HybridOp, outcome: Outcome) {
    COUNTS[op as usize][outcome as usize].fetch_add(1, Ordering::Relaxed);
    LAST[op as usize].store(outcome as u8, Ordering::Relaxed);
}

/// Record a call of `op` whose GPU dispatch returned `e`, then ran the CPU.
#[inline]
pub fn record_error(op: HybridOp, e: BackendError) {
    if let BackendError::Dispatch(rc) = e {
        LAST_RC[op as usize].store(rc, Ordering::Relaxed);
    }
    record(op, Outcome::from_error(e));
}

/// Calls of `op` that ended in `outcome` since the last [`reset`].
pub fn count(op: HybridOp, outcome: Outcome) -> u64 {
    COUNTS[op as usize][outcome as usize].load(Ordering::Relaxed)
}

/// Calls of `op` that ran the CPU, for any reason.
pub fn fallbacks(op: HybridOp) -> u64 {
    Outcome::ALL.iter().filter(|o| o.is_fallback()).map(|&o| count(op, o)).sum()
}

/// What the last call of `op` ran, `None` before the first call.
pub fn last(op: HybridOp) -> Option<Outcome> {
    Outcome::from_u32(LAST[op as usize].load(Ordering::Relaxed) as u32)
}

/// The last failing dispatch FFI return code for `op`, 0 if none.
pub fn last_rc(op: HybridOp) -> i32 {
    LAST_RC[op as usize].load(Ordering::Relaxed)
}

/// Zero every counter. Not atomic as a whole: a call recorded during the
/// reset may survive it.
pub fn reset() {
    for op in 0..HybridOp::COUNT {
        for c in COUNTS[op].iter() {
            c.store(0, Ordering::Relaxed);
        }
        LAST[op].store(NEVER, Ordering::Relaxed);
        LAST_RC[op].store(0, Ordering::Relaxed);
    }
}

/// `count` from C. Unknown op or outcome reads 0.
#[no_mangle]
pub extern "C" fn rust_slm_backend_count(op: u32, outcome: u32) -> u64 {
    match (HybridOp::from_u32(op), Outcome::from_u32(outcome)) {
        (Some(o), Some(k)) => count(o, k),
        _ => 0,
    }
}

/// `last` from C: the outcome code, -1 before the first call or for an
/// unknown op.
#[no_mangle]
pub extern "C" fn rust_slm_backend_last(op: u32) -> i32 {
    HybridOp::from_u32(op).and_then(last).map_or(-1, |o| o as i32)
}

/// `last_rc` from C; 0 for an unknown op.
#[no_mangle]
pub extern "C" fn rust_slm_backend_last_rc(op: u32) -> i32 {
    HybridOp::from_u32(op).map_or(0, last_rc)
}

/// `reset` from C.
#[no_mangle]
pub extern "C" fn rust_slm_backend_reset() {
    reset();
}

#[cfg(test)]
mod tests {
    use super::*;

    // The counters are global: run with --test-threads=1 (make runtime-test).

    #[test]
    fn record_counts_each_outcome_separately() {
        reset();
        record(HybridOp::RmsNorm, Outcome::Gpu);
        record(HybridOp::RmsNorm, Outcome::Gpu);
        record(HybridOp::RmsNorm, Outcome::CpuTier);
        record(HybridOp::GqaAttn, Outcome::CpuShape);
        assert_eq!(count(HybridOp::RmsNorm, Outcome::Gpu), 2);
        assert_eq!(count(HybridOp::RmsNorm, Outcome::CpuTier), 1);
        assert_eq!(fallbacks(HybridOp::RmsNorm), 1);
        assert_eq!(count(HybridOp::GqaAttn, Outcome::CpuShape), 1);
        assert_eq!(count(HybridOp::Embedding, Outcome::Gpu), 0);
        assert_eq!(last(HybridOp::RmsNorm), Some(Outcome::CpuTier));
        assert_eq!(last(HybridOp::Q4kDot), None);
    }

    #[test]
    fn record_error_keeps_the_dispatch_rc() {
        reset();
        record_error(HybridOp::Q4kDot, BackendError::Dispatch(-7));
        record_error(HybridOp::Q4kDot, BackendError::NoHandoff);
        assert_eq!(count(HybridOp::Q4kDot, Outcome::ErrDispatch), 1);
        assert_eq!(count(HybridOp::Q4kDot, Outcome::ErrNoChannel), 1);
        assert_eq!(last_rc(HybridOp::Q4kDot), -7);
        assert_eq!(last(HybridOp::Q4kDot), Some(Outcome::ErrNoChannel));
    }

    #[test]
    fn error_mapping_separates_design_from_failure() {
        assert_eq!(Outcome::from_error(BackendError::NotAvailable), Outcome::CpuTier);
        assert!(!Outcome::CpuTier.is_gpu_error());
        for e in [BackendError::BadShape, BackendError::NoHandoff, BackendError::Timeout, BackendError::Dispatch(-1)] {
            assert!(Outcome::from_error(e).is_gpu_error(), "{e:?}");
            assert!(Outcome::from_error(e).is_fallback());
        }
        assert!(!Outcome::Gpu.is_fallback());
    }

    #[test]
    fn reset_clears_counts_last_and_rc() {
        record_error(HybridOp::SwiGlu, BackendError::Dispatch(-3));
        reset();
        for op in HybridOp::ALL {
            for o in Outcome::ALL {
                assert_eq!(count(op, o), 0);
            }
            assert_eq!(last(op), None);
            assert_eq!(last_rc(op), 0);
        }
    }

    #[test]
    fn ffi_accessors_reject_unknown_codes() {
        reset();
        record(HybridOp::Embedding, Outcome::CpuUnstaged);
        assert_eq!(rust_slm_backend_count(1, 4), 1);
        assert_eq!(rust_slm_backend_count(99, 0), 0);
        assert_eq!(rust_slm_backend_count(1, 99), 0);
        assert_eq!(rust_slm_backend_last(1), Outcome::CpuUnstaged as i32);
        assert_eq!(rust_slm_backend_last(2), -1);
        assert_eq!(rust_slm_backend_last(99), -1);
        rust_slm_backend_reset();
        assert_eq!(rust_slm_backend_count(1, 4), 0);
    }

    /// The C mirror in kernel/include/slm_ffi.h hard-codes these.
    #[test]
    fn discriminants_match_the_c_header() {
        assert_eq!(HybridOp::SwiGlu as u32, 4);
        assert_eq!(Outcome::ErrDispatch as u32, 7);
        for (i, o) in Outcome::ALL.iter().enumerate() {
            assert_eq!(*o as usize, i);
        }
        for (i, o) in HybridOp::ALL.iter().enumerate() {
            assert_eq!(*o as usize, i);
        }
    }
}
