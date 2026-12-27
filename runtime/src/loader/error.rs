//! Errors from loading a model, shared by the ONNX and GGUF loaders.

use core::fmt;

use super::graph::OpType;
use super::protobuf::ParseError;
use crate::mm::model_mem::{AllocError, BLOCK_SIZE};

/// Error type for model loading operations.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LoadError {
    /// Pool out of memory or PMM exhaustion.
    AllocFailed,
    /// Concurrent free/reuse race against the loader's handle.
    AllocStaleHandle,
    /// Allocation handle no longer corresponds to a live slot.
    AllocInvalidHandle,
    /// Allocator internal precondition violated.
    AllocInternal,
    /// Invalid model format
    InvalidFormat,
    /// Model too large for available memory
    ModelTooLarge,
    /// Model data is corrupted
    CorruptedData,
    /// An ONNX model keeps weights in a separate file, which the loader does
    /// not read.
    ExternalData,
    /// An ONNX model's weights take `bytes` bytes once loaded, more than the one
    /// weight-pool block it can have. #1790 is the feature that lifts this.
    WeightsTooLarge { bytes: usize },
    /// An arithmetic operator of an ONNX model uses a weight that is not FP32 or
    /// FP16. `integer`: its type is INT8, UINT8, INT32 or INT64 (#1790).
    WeightType { op: OpType, integer: bool },
    /// Registry index does not point at an active slot. Distinct from
    /// `InvalidFormat` so swap_model can report "no model in this slot"
    /// without conflating it with a malformed payload.
    InvalidIndex,
    /// The backend at this slot does not implement weight hot-swap.
    /// Currently only the CPU ONNX backend supports it; Hailo's
    /// CCW-reupload swap path is tracked separately in #532.
    SwapNotSupported,
    /// Something still uses the slot's memory (a session's GPU program
    /// maps its weights), so it can't be freed now.
    InUse,
}

/// The reason as the shell and Lua show it, after "failed to load <name>".
impl fmt::Display for LoadError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match *self {
            LoadError::ExternalData =>
                f.write_str("its weights are in a separate file, which is not supported"),
            LoadError::WeightsTooLarge { bytes } => {
                // Rounded up, so that the size never reads as the limit.
                let tenths = bytes.saturating_mul(10).div_ceil(1 << 20);
                write!(f, "weights take {}.{} MB, the limit is {} MB per model",
                       tenths / 10, tenths % 10, BLOCK_SIZE >> 20)
            }
            LoadError::WeightType { op, integer } =>
                write!(f, "{} in {} are not supported, only FP32/FP16",
                       if integer { "integer weights" } else { "weights of this type" }, op.as_str()),
            LoadError::InvalidFormat | LoadError::CorruptedData => f.write_str("parse error"),
            _ => f.write_str("parse or alloc error"),
        }
    }
}

impl From<ParseError> for LoadError {
    fn from(e: ParseError) -> Self {
        match e {
            ParseError::ExternalData => LoadError::ExternalData,
            _ => LoadError::CorruptedData,
        }
    }
}

impl From<AllocError> for LoadError {
    fn from(e: AllocError) -> Self {
        // Map per-variant so a caller observing LoadError can
        // distinguish "real OOM" from "stale handle race" from
        // "internal allocator precondition violated". Collapsing
        // every variant to AllocFailed loses signal that's useful
        // to higher-level retry / fallback logic.
        match e {
            AllocError::OutOfMemory | AllocError::PmmFailed => LoadError::AllocFailed,
            AllocError::StaleHandle => LoadError::AllocStaleHandle,
            AllocError::InvalidHandle => LoadError::AllocInvalidHandle,
            AllocError::AlignmentError
            | AllocError::NotInitialized
            | AllocError::InUse
            | AllocError::Oversized => LoadError::AllocInternal,
        }
    }
}

#[cfg(test)]
mod tests {
    extern crate std;
    use std::string::ToString;
    use super::*;

    #[test]
    fn refusals_name_the_limit() {
        const MB: usize = 1 << 20;
        for (bytes, size) in [(2 * MB + 1, "2.1"), (2 * MB + 4, "2.1"), (3 * MB, "3.0"),
                              (3 * MB + MB / 10, "3.1"), (120 * MB, "120.0")] {
            assert_eq!(LoadError::WeightsTooLarge { bytes }.to_string(),
                       std::format!("weights take {} MB, the limit is 2 MB per model", size));
        }
        let of = |integer| LoadError::WeightType { op: OpType::MatMul, integer }.to_string();
        assert_eq!(of(true), "integer weights in MatMul are not supported, only FP32/FP16");
        assert_eq!(of(false), "weights of this type in MatMul are not supported, only FP32/FP16");
    }

    /// No caller acts on these yet, but the mapping keeps a real out-of-memory, a
    /// stale handle and an allocator bug apart for any that need to.
    #[test]
    fn alloc_errors_keep_their_meaning() {
        let cases = [
            (AllocError::OutOfMemory, LoadError::AllocFailed),
            (AllocError::PmmFailed, LoadError::AllocFailed),
            (AllocError::StaleHandle, LoadError::AllocStaleHandle),
            (AllocError::InvalidHandle, LoadError::AllocInvalidHandle),
            (AllocError::AlignmentError, LoadError::AllocInternal),
            (AllocError::NotInitialized, LoadError::AllocInternal),
            (AllocError::Oversized, LoadError::AllocInternal),
        ];
        for (alloc_error, load_error) in cases {
            assert_eq!(LoadError::from(alloc_error), load_error);
        }
    }
}
