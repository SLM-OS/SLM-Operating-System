//! Transformer operator kernels (M4 of the SLM integration plan).
//! Forms the per-layer building blocks the M5 decoder composes.
//!
//! All ops follow the `(input: &[u16], weight/state: &..., output: &mut [u16])`
//! shape: borrowed FP16-as-bits inputs, borrowed-or-owned mutable outputs.
//! Numeric accumulators are FP32; storage is FP16. FP16 storage shrinks the
//! activation footprint to fit Qwen2.5-1.5B's ~230 MB KV cache; FP32
//! accumulators preserve numerical fidelity through long reduction chains
//! (RMS, attention softmax, etc.).
//! FP32 activations were measured against llama.cpp and do not bring greedy
//! output closer: see "Numeric fidelity against llama.cpp" in
//! `docs/design/slm-integration.md`.
//!
//! Includes the simpler ops (RMSNorm, RoPE, FP16 embedding lookup, SiLU)
//! from M4.1 plus the matmul-heavy `gqa_decode_step`, `swiglu_mlp`,
//! `lm_head`, and `matmul_q4k_*` kernels from M4.2 — together the full
//! per-layer building blocks the M5 decoder composes.
//!
//! # Numeric conventions
//!
//! - Storage:    FP16 bit pattern as `u16` (stable Rust has no `f16` type).
//! - Accumulators: `f32`.
//! - Conversion: [`crate::inference::fp16`] for rows, and
//!   `crate::slm::gguf::{f16_to_f32, f32_to_f16}` for single values. Both give
//!   the same bits.
//!
//! # SIMD
//!
//! The loops that dominate a decode step run on NEON on aarch64 (#1544): the
//! weight dot products ([`crate::inference::quant`] and
//! [`crate::inference::quant_dot`]), attention over the KV cache and the FP16
//! conversions ([`crate::inference::fp16`]). Each has a scalar reference with
//! the same result bit for bit. What stays scalar is the arithmetic between
//! conversions in the norms, the residual adds and SwiGLU, `expf` in SiLU and
//! the attention softmax, RoPE, the Q8_K activation quantizer, and the matmul
//! fallback for F16, F32 and partial-block Q4_K rows.
//!
//! # Several CPUs
//!
//! The matmul rows and the attention heads are split over the CPUs that
//! `forward_one` claimed for the step (#1170, [`crate::inference::par`]). The
//! other ops run on the calling CPU.
//!
//! The ops are `no_std`.

#![cfg(feature = "slm")]

use alloc::vec;
use alloc::vec::Vec;

use crate::inference::fp16::{axpy_f16, dot_f32_f16, narrow, widen, CHUNK};
use crate::inference::mathf::sqrtf;
use crate::inference::par;
use crate::inference::quant::{q8_k_byte_size, quantize_row_q8_k, vec_dot_q4_k_q8_k};
use crate::inference::quant_dot::{
    quantize_acts_q8_0, vec_dot_q5_0, vec_dot_q6_k, vec_dot_q8_0,
};
use crate::slm::gguf::{Q4_K_BLOCK_ELEMENTS, f16_to_f32, f32_to_f16, q4_k_byte_size};

// ---------------------------------------------------------------------------
// RMSNorm
// ---------------------------------------------------------------------------

/// Root Mean Square layer norm with per-channel learned scale (`gamma`).
///
/// `x` is one row of FP16 storage of length `n`; `gamma` is the learned
/// per-channel scale of the same length. `out` is the pre-allocated FP16
/// output of the same length. `eps` is a small number (Qwen2.5 uses 1e-6)
/// added inside the sqrt to avoid division by zero.
///
/// Computes:
///
/// ```text
/// rms_inv = 1 / sqrt(mean(x_i^2) + eps)
/// out_i   = x_i * rms_inv * gamma_i
/// ```
///
/// Accumulator is FP32. `mathf::sqrtf` is used (see `runtime/CLAUDE.md`
/// "mathf — scalar libm replacements" for why we don't call `libm::sqrtf`).
///
/// Returns `Some(())` on success, `None` if `x`, `gamma`, and `out` don't
/// all have the same length (or are empty).
pub fn rmsnorm(x: &[u16], gamma: &[u16], eps: f32, out: &mut [u16]) -> Option<()> {
    let n = x.len();
    if n == 0 || gamma.len() != n || out.len() != n {
        return None;
    }

    // Sum of squares in FP32 to avoid the precision loss that would
    // come from accumulating ~thousands of FP16 values.
    let mut acc_sq: f32 = 0.0;
    let mut xf = [0.0f32; CHUNK];
    let mut gf = [0.0f32; CHUNK];
    for x in x.chunks(CHUNK) {
        let xf = &mut xf[..x.len()];
        widen(x, xf)?;
        for v in xf.iter() {
            acc_sq += v * v;
        }
    }

    let mean_sq = acc_sq / (n as f32);
    let rms_inv = 1.0 / sqrtf(mean_sq + eps);

    for ((x, gamma), out) in x.chunks(CHUNK).zip(gamma.chunks(CHUNK)).zip(out.chunks_mut(CHUNK)) {
        let (xf, gf) = (&mut xf[..x.len()], &mut gf[..x.len()]);
        widen(x, xf)?;
        widen(gamma, gf)?;
        for (xv, gv) in xf.iter_mut().zip(gf.iter()) {
            *xv = *xv * rms_inv * gv;
        }
        narrow(xf, out)?;
    }

    Some(())
}

/// `out[i] = a[i] + b[i]`, FP16 plus FP32 rounded to FP16: the residual adds.
///
/// Returns `None` unless all three lengths match.
pub fn add_fp16_f32(a: &[u16], b: &[f32], out: &mut [u16]) -> Option<()> {
    if a.len() != b.len() || a.len() != out.len() {
        return None;
    }
    let mut sum = [0.0f32; CHUNK];
    for ((a, b), out) in a.chunks(CHUNK).zip(b.chunks(CHUNK)).zip(out.chunks_mut(CHUNK)) {
        let sum = &mut sum[..a.len()];
        widen(a, sum)?;
        for (s, b) in sum.iter_mut().zip(b) {
            *s += b;
        }
        narrow(sum, out)?;
    }
    Some(())
}

// ---------------------------------------------------------------------------
// RoPE
// ---------------------------------------------------------------------------

/// Which elements of a head vector RoPE rotates together. The two conventions
/// are not interchangeable: they go with how the Q and K weights were laid out
/// at conversion, so the choice follows the model's architecture.
///
/// Mirrors ggml's rope modes, which llama.cpp selects in
/// `llama_model_rope_type`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RopePairing {
    /// Pair `i` is `(vec[i], vec[i + head_dim/2])`: `GGML_ROPE_TYPE_NEOX`,
    /// HF `rotate_half`. Qwen2.
    HalfSplit,
    /// Pair `i` is `(vec[2i], vec[2i+1])`: `GGML_ROPE_TYPE_NORMAL`. The `llama`
    /// architecture (SmolLM2 here), whose Q and K weights are permuted at
    /// conversion to suit it.
    Interleaved,
}

impl RopePairing {
    /// The pairing an architecture's weights were converted for.
    pub fn for_arch(arch: crate::slm::gguf::ArchKind) -> Self {
        match arch {
            crate::slm::gguf::ArchKind::Qwen2 => RopePairing::HalfSplit,
            crate::slm::gguf::ArchKind::Llama => RopePairing::Interleaved,
        }
    }
}

/// Precomputed RoPE cos/sin table for a given `head_dim` and `theta_base`.
///
/// Built once per session (head_dim is per-arch, theta_base comes from the
/// GGUF metadata `*.rope.freq_base`). The table stores cos/sin pairs as
/// `f32` since head_dim is small (~128) and the LUT footprint is tiny
/// even at long context: 128 dims x 4096 positions x 4 B = 2 MB.
///
/// # Layout
///
/// `cos_sin` is a flat `f32` vector of length `max_pos * head_dim`, the same
/// for either [`RopePairing`]. For position `pos` and pair index `i` (i in
/// `0..head_dim/2`):
///
/// ```text
/// cos_sin[pos * head_dim + 2*i]     = cos(pos * theta_i)
/// cos_sin[pos * head_dim + 2*i + 1] = sin(pos * theta_i)
/// ```
///
/// where `theta_i = theta_base ^ (-2 * i / head_dim)`, divided by
/// `freq_factors[i]` when the model has them ([`Self::with_factors`]).
pub struct RopeTable {
    /// Per-position cos/sin pairs. Layout: `[pos][i]` interleaved cos at
    /// even idx, sin at odd idx; total `max_pos * head_dim` entries.
    pub cos_sin: Vec<f32>,
    pub head_dim: usize,
    pub max_pos: usize,
    pub pairing: RopePairing,
}

impl RopeTable {
    /// Precompute cos and sin for every (position, pair) combination.
    ///
    /// `head_dim` must be even (RoPE rotates pairs); odd head_dim is
    /// rejected via an empty table to keep the API infallible.
    ///
    /// `head_dim * max_pos` is checked for `usize` overflow before
    /// allocation.
    pub fn new(head_dim: usize, max_pos: usize, theta_base: f32, pairing: RopePairing) -> Self {
        Self::with_factors(head_dim, max_pos, theta_base, pairing, None)
    }

    /// As [`Self::new`], with Llama 3's per-pair frequency factors (the
    /// GGUF's `rope_freqs.weight`, #1431): pair `i`'s angle is divided by
    /// `freq_factors[i]`, as ggml's `rope_cache_init` divides `theta` by
    /// `freq_factors[i0/2]`. Factors of the wrong length give an empty table
    /// (no rotation is better than a wrong one only if nobody uses it, so
    /// callers validate the length first: `registry::rope_freq_factors_of`).
    pub fn with_factors(
        head_dim: usize,
        max_pos: usize,
        theta_base: f32,
        pairing: RopePairing,
        freq_factors: Option<&[f32]>,
    ) -> Self {
        // Reject odd head_dim or zero dims by returning an empty table
        // — `apply` will then fall through with no-op behaviour.
        if head_dim == 0
            || max_pos == 0
            || head_dim % 2 != 0
            || freq_factors.is_some_and(|f| f.len() != head_dim / 2)
        {
            return Self {
                cos_sin: Vec::new(),
                head_dim,
                max_pos,
                pairing,
            };
        }

        let total = match head_dim.checked_mul(max_pos) {
            Some(v) => v,
            None => {
                return Self {
                    cos_sin: Vec::new(),
                    head_dim,
                    max_pos,
                    pairing,
                };
            }
        };

        let mut cos_sin = vec![0.0f32; total];
        let half = head_dim / 2;
        // Each pair's angle is the previous one times a fixed scale, the same
        // float sequence as ggml_rope_cache_init. libm::powf is allowed (mathf
        // only replaces sqrtf/tanhf), as are libm::cosf and sinf.
        let theta_scale = libm::powf(theta_base, -2.0 / (head_dim as f32));

        for pos in 0..max_pos {
            let mut angle = pos as f32;
            for i in 0..half {
                let base = pos * head_dim + 2 * i;
                let a = match freq_factors {
                    Some(f) => angle / f[i],
                    None => angle,
                };
                cos_sin[base] = libm::cosf(a);
                cos_sin[base + 1] = libm::sinf(a);
                angle *= theta_scale;
            }
        }

        Self {
            cos_sin,
            head_dim,
            max_pos,
            pairing,
        }
    }

    /// Apply rotary embedding to `vec` in-place.
    ///
    /// `vec` is a single query or key vector of length `head_dim`, rotated pair
    /// by pair per [`RopePairing`] by the position's angle. FP16 storage, FP32
    /// trig already baked into the LUT.
    ///
    /// No-op when `pos >= max_pos`, `vec.len() != head_dim`, or the LUT
    /// is empty (degenerate `head_dim` / overflow).
    pub fn apply(&self, pos: usize, vec: &mut [u16]) {
        if self.cos_sin.is_empty()
            || pos >= self.max_pos
            || vec.len() != self.head_dim
            || self.head_dim % 2 != 0
        {
            return;
        }
        let half = self.head_dim / 2;
        let base = pos * self.head_dim;
        for i in 0..half {
            let (a, b) = match self.pairing {
                RopePairing::HalfSplit => (i, i + half),
                RopePairing::Interleaved => (2 * i, 2 * i + 1),
            };
            let c = self.cos_sin[base + 2 * i];
            let s = self.cos_sin[base + 2 * i + 1];
            let v0 = f16_to_f32(vec[a]);
            let v1 = f16_to_f32(vec[b]);
            vec[a] = f32_to_f16(v0 * c - v1 * s);
            vec[b] = f32_to_f16(v0 * s + v1 * c);
        }
    }
}

// ---------------------------------------------------------------------------
// Embedding lookup (FP16 path)
// ---------------------------------------------------------------------------

/// Gather one row from an FP16 embedding table.
///
/// `table` is the `vocab_size * embedding_dim` FP16 weight matrix in
/// row-major order. `token_id` selects which row. `out` is the
/// `embedding_dim`-length FP16 destination.
///
/// Returns `None` on any of:
///   - `embedding_dim == 0`
///   - `out.len() != embedding_dim`
///   - `table.len()` is not a multiple of `embedding_dim`
///   - `token_id` is out of range (`>= vocab_size`)
///   - row offset arithmetic overflows `usize`
///
/// # Note on Q4_K embeddings
///
/// For Qwen2.5-1.5B the embedding table is **Q4_K-quantized**, not FP16.
/// The Q4_K variant is M4.2 / M5 territory; this PR ships the FP16
/// reference for testing and the M5 GPU path's fallback. The function
/// is named with the `_fp16` suffix to make the storage format explicit.
pub fn embedding_lookup_fp16(
    table: &[u16],
    embedding_dim: usize,
    token_id: u32,
    out: &mut [u16],
) -> Option<()> {
    if embedding_dim == 0 || out.len() != embedding_dim {
        return None;
    }
    if table.len() % embedding_dim != 0 {
        return None;
    }
    let vocab_size = table.len() / embedding_dim;
    // `usize::try_from` keeps hygiene on 32-bit hosts even though
    // bare-metal targets are 64-bit.
    let tok = match usize::try_from(token_id) {
        Ok(v) => v,
        Err(_) => return None,
    };
    if tok >= vocab_size {
        return None;
    }

    let start = tok.checked_mul(embedding_dim)?;
    let end = start.checked_add(embedding_dim)?;
    if end > table.len() {
        return None;
    }

    out.copy_from_slice(&table[start..end]);
    Some(())
}

// ---------------------------------------------------------------------------
// SiLU activation
// ---------------------------------------------------------------------------

/// SiLU activation in-place: `x = x * sigmoid(x)`.
///
/// `sigmoid(x) = 1 / (1 + exp(-x))`. FP16 storage, FP32 internally.
///
/// `libm::expf` is allowed (only `sqrtf` and `tanhf` triggered the #141
/// f16 soften crash and were moved to `mathf`).
pub fn silu(x: &mut [u16]) {
    let mut f = [0.0f32; CHUNK];
    for x in x.chunks_mut(CHUNK) {
        let f = &mut f[..x.len()];
        // `widen` and `narrow` only fail on a length mismatch.
        let _ = widen(x, f);
        for v in f.iter_mut() {
            *v /= 1.0 + libm::expf(-*v);
        }
        let _ = narrow(f, x);
    }
}

/// SiLU with a separate output buffer, leaving `x` untouched.
///
/// Returns `None` when `x` and `out` differ in length.
pub fn silu_out(x: &[u16], out: &mut [u16]) -> Option<()> {
    if x.len() != out.len() {
        return None;
    }
    out.copy_from_slice(x);
    silu(out);
    Some(())
}

// ---------------------------------------------------------------------------
// Q4_K matmul (M4.2)
// ---------------------------------------------------------------------------

/// Single-row Q4_K-weight × FP16-activation matmul.
///
/// `weights` is one Q4_K-packed row of `cols` elements (`cols` must be a
/// multiple of 256 — Qwen2.5-1.5B uses {1536, 8960}). `acts_fp16` is the
/// FP16 activation row of `cols` elements. `q8k_scratch` is caller-owned
/// scratch of `q8_k_byte_size(cols)` bytes used to quantize the
/// activations into Q8_K before the dot product.
///
/// Routes through M3's `quantize_row_q8_k` + `vec_dot_q4_k_q8_k`.
///
/// Returns `None` on shape mismatch.
pub fn matmul_q4k_row(
    weights: &[u8],
    acts_fp16: &[u16],
    q8k_scratch: &mut [u8],
    cols: usize,
) -> Option<f32> {
    if cols == 0 || cols % Q4_K_BLOCK_ELEMENTS != 0 {
        return None;
    }
    if acts_fp16.len() != cols {
        return None;
    }
    if weights.len() != q4_k_byte_size(cols)? {
        return None;
    }
    if q8k_scratch.len() < q8_k_byte_size(cols)? {
        return None;
    }

    // Not on the decode path, which uses `matmul_q4k_rows` with caller
    // scratch, so the widened activations are allocated here.
    let mut acts_f32: Vec<f32> = vec![0.0; cols];
    widen(acts_fp16, &mut acts_f32)?;

    let q8k_len = q8_k_byte_size(cols)?;
    quantize_row_q8_k(&acts_f32, &mut q8k_scratch[..q8k_len])?;
    vec_dot_q4_k_q8_k(weights, &q8k_scratch[..q8k_len])
}

/// Multi-row Q4_K-weight × FP16-activation matmul.
///
/// `weights` is `rows * q4_k_byte_size(cols)` packed bytes laid out
/// row-major. `acts_fp16` is the FP16 input vector of `cols` elements
/// (shared across all output rows). `out_fp32` receives the per-row
/// dot products. `q8k_scratch` is reused across rows so the activation
/// quantization is paid once; `acts_f32_scratch` (at least `cols` long)
/// holds the widened activations, so a call allocates nothing.
///
/// Returns `None` on shape mismatch.
pub fn matmul_q4k_rows(
    weights: &[u8],
    rows: usize,
    cols: usize,
    acts_fp16: &[u16],
    q8k_scratch: &mut [u8],
    acts_f32_scratch: &mut [f32],
    out_fp32: &mut [f32],
) -> Option<()> {
    if cols == 0 || cols % Q4_K_BLOCK_ELEMENTS != 0 {
        return None;
    }
    if acts_fp16.len() != cols || out_fp32.len() != rows {
        return None;
    }
    let row_bytes = q4_k_byte_size(cols)?;
    let total = row_bytes.checked_mul(rows)?;
    if weights.len() != total {
        return None;
    }
    let q8k = q8k_scratch.get_mut(..q8_k_byte_size(cols)?)?;

    // Quantize the shared activations once.
    let acts_f32 = acts_f32_scratch.get_mut(..cols)?;
    widen(acts_fp16, acts_f32)?;
    quantize_row_q8_k(acts_f32, q8k)?;
    dot_rows(weights, row_bytes, out_fp32, q8k, vec_dot_q4_k_q8_k)
}

/// `out[r] = dot(row r, acts)` over rows of `row_bytes` packed weights, split
/// over the CPUs this task holds (#1170). `None` unless `weights` holds exactly
/// `out.len()` rows. As an op run inside a [`par::Scope`], its slices must not
/// be on the caller's stack ([`par::Job`]).
fn dot_rows<A: Copy>(
    weights: &[u8],
    row_bytes: usize,
    out: &mut [f32],
    acts: &[A],
    dot: fn(&[u8], &[A]) -> Option<f32>,
) -> Option<()> {
    if weights.len() != out.len().checked_mul(row_bytes)? {
        return None;
    }
    let job = DotRows { weights, row_bytes, acts, dot, out: out.as_mut_ptr() };
    par::run(&job, out.len(), row_bytes)
}

/// The job of [`dot_rows`]; an item is a row.
struct DotRows<'a, A> {
    weights: &'a [u8],
    row_bytes: usize,
    acts: &'a [A],
    dot: fn(&[u8], &[A]) -> Option<f32>,
    /// One element per row, borrowed mutably by [`dot_rows`].
    out: *mut f32,
}

impl<A> Clone for DotRows<'_, A> {
    fn clone(&self) -> Self {
        *self
    }
}
impl<A> Copy for DotRows<'_, A> {}

// SAFETY: it reads `weights` and `acts` and stores only `out[items]`, which
// `dot_rows` holds as `&mut`, so nothing it reads overlaps it. The kernels
// neither lock nor allocate.
unsafe impl<A> par::Job for DotRows<'_, A> {
    fn run(&self, rows: core::ops::Range<usize>, _lane: usize) -> Option<()> {
        let bytes = rows.start * self.row_bytes..rows.end * self.row_bytes;
        // SAFETY: `rows` is within `0..out.len()` and no other lane has it.
        let out = unsafe { core::slice::from_raw_parts_mut(self.out.add(rows.start), rows.len()) };
        for (o, row) in out.iter_mut().zip(self.weights[bytes].chunks_exact(self.row_bytes)) {
            *o = (self.dot)(row, self.acts)?;
        }
        Some(())
    }
}

/// Dispatching multi-row matmul over any supported GGML quant type.
///
/// Real-world Q4_K_M GGUFs mix quant types within a single file —
/// Q4_K dominates, with Q6_K sprinkled on the LM head and a handful of
/// "important" weights, plus Q5_0 / Q8_0 on legacy-quant SmolLM
/// builds. This function is the single dispatch surface the M5 forward
/// pass uses:
///
/// | Weights | Activations | Kernel |
/// |---|---|---|
/// | Q4_K, `cols` a multiple of 256 | quantized to Q8_K | `vec_dot_q4_k_q8_k` |
/// | Q5_0, Q8_0 | quantized to Q8_0 | `vec_dot_q5_0`, `vec_dot_q8_0` |
/// | Q6_K | F32 | `vec_dot_q6_k` |
/// | other Q4_K, F16, F32 | F32 | dequantize a row, then a scalar dot |
///
/// The last row is the slow fallback; no tensor of the models in use takes it.
///
/// `weights` is `rows × quant_row_bytes(quant_type, cols)` packed
/// bytes laid out row-major. `acts_fp16` is the FP16 input vector
/// of `cols` elements (shared across all output rows). `q8k_scratch`
/// holds the quantized activations and needs `q8_k_byte_size(cols)`
/// bytes, which covers the Q8_0 form too. `dequant_scratch` holds one
/// dequantized row of FP32 weights for the fallback path; sized at the
/// largest `cols` the caller will ever pass. `out_fp32` receives the
/// per-row dot products.
///
/// Returns `None` on shape mismatch or unsupported quant type.
///
/// `acts_f32_scratch` is caller-owned scratch for the FP32-widened
/// activations, which every path starts from. It must have length ≥
/// `cols`. Pre-allocated by [`crate::slm::forward::ForwardScratch`]
/// so the per-token decode loop is allocation-free.
pub fn matmul_quant_rows(
    quant_type: crate::slm::gguf::GgmlType,
    weights: &[u8],
    rows: usize,
    cols: usize,
    acts_fp16: &[u16],
    q8k_scratch: &mut [u8],
    dequant_scratch: &mut [f32],
    acts_f32_scratch: &mut [f32],
    out_fp32: &mut [f32],
) -> Option<()> {
    use crate::inference::quant::{dequantize_row_any, quant_row_bytes};
    use crate::slm::gguf::GgmlType;

    if cols == 0 || acts_fp16.len() != cols || out_fp32.len() != rows {
        return None;
    }

    // Q4_K stays on the optimized vec_dot path when `cols` is a clean
    // multiple of 256 (Qwen2.5-1.5B's 1536-element rows qualify; the
    // M5.3.x synthetic fixture qualifies). Other widths fall through to
    // the per-row dequant path. llama.cpp's quantizer stores such tensors
    // as Q5_0 or Q8_0 instead (SmolLM2, 576 wide).
    if quant_type == GgmlType::Q4_K && cols % Q4_K_BLOCK_ELEMENTS == 0 {
        return matmul_q4k_rows(
            weights, rows, cols, acts_fp16, q8k_scratch, acts_f32_scratch, out_fp32,
        );
    }

    let row_bytes = quant_row_bytes(quant_type, cols)?;
    let total = row_bytes.checked_mul(rows)?;
    if weights.len() != total {
        return None;
    }

    // Widen activations once into the caller-supplied scratch. Only the
    // first `cols` are written and read; the rest keeps stale data.
    let acts = acts_f32_scratch.get_mut(..cols)?;
    widen(acts_fp16, acts)?;
    let acts: &[f32] = acts;

    match quant_type {
        GgmlType::Q5_0 | GgmlType::Q8_0 => {
            let n = quantize_acts_q8_0(acts, q8k_scratch)?;
            let q = &q8k_scratch[..n];
            return if quant_type == GgmlType::Q5_0 {
                dot_rows(weights, row_bytes, out_fp32, q, vec_dot_q5_0)
            } else {
                dot_rows(weights, row_bytes, out_fp32, q, vec_dot_q8_0)
            };
        }
        GgmlType::Q6_K => {
            return dot_rows(weights, row_bytes, out_fp32, acts, vec_dot_q6_k);
        }
        _ => {}
    }

    // Generic fallback: per-row dequantize to F32, then a scalar dot
    // product with the widened activations. Correct for any type
    // `dequantize_row_any` supports, and many times slower than the
    // kernels above. On one CPU: the rows share `dequant_scratch`.

    // For Q4_K (and other K-quants with super-block padding), the
    // stored row may be larger than `cols` floats: `q4_k_byte_size`
    // pads partial trailing super-blocks out to the next 256-element
    // boundary. SmolLM2's hidden dim 576 is NOT divisible by 256,
    // so a 576-element Q4_K row is stored as 3 super-blocks = 768
    // elements with 192 padding. The dequant kernel writes the full
    // padded count; we only dot-product the first `cols` of those.
    let n_per_row = match quant_type {
        GgmlType::Q4_K => {
            let nb = row_bytes / 144;
            nb.checked_mul(256)?
        }
        GgmlType::F32 | GgmlType::F16 => cols,
        _ => return None,
    };
    // n_per_row >= cols by construction in every branch above (Q4_K's
    // ceil-rounded count, identity for the rest); the assert documents
    // the invariant for future maintainers without paying a release-
    // build branch.
    debug_assert!(n_per_row >= cols, "n_per_row {} < cols {}", n_per_row, cols);
    if dequant_scratch.len() < n_per_row {
        return None;
    }

    for r in 0..rows {
        let start = r.checked_mul(row_bytes)?;
        let end = start.checked_add(row_bytes)?;
        let row = &weights[start..end];
        let n = dequantize_row_any(quant_type, row, &mut dequant_scratch[..n_per_row])?;
        if n < cols {
            return None;
        }
        let mut acc: f32 = 0.0;
        for i in 0..cols {
            acc += dequant_scratch[i] * acts[i];
        }
        out_fp32[r] = acc;
    }
    Some(())
}

// ---------------------------------------------------------------------------
// Grouped-Query Attention (decode step)
// ---------------------------------------------------------------------------

/// One-step grouped-query attention for the decode loop.
///
/// At decode time the model has just produced one new token. For that
/// position we have:
/// - one query row per attention head (`n_head_q × head_dim`),
/// - the cumulative key/value cache covering positions `0..seq_len`
///   (`seq_len × n_head_kv × head_dim` for each of K and V),
/// - we want the attention output (`n_head_q × head_dim`) that the
///   subsequent output projection consumes.
///
/// **GQA pairing:** every `g = n_head_q / n_head_kv` query heads share one
/// KV head. Qwen2.5-1.5B has `g = 6` (12 query heads, 2 KV heads).
///
/// **Causal mask:** implicit. `seq_len` is the count of past+current
/// positions to attend to; future positions simply aren't passed in.
///
/// `scratch_logits` holds the FP32 logits of the head being computed, at
/// least `seq_len`. Inside a [`par::Scope`] the heads are split over the
/// CPUs if it has `seq_len` for each of [`par::lanes`]; the slices must then
/// not be on the caller's stack ([`par::Job`]).
///
/// Returns `None` on shape mismatch or when `n_head_q % n_head_kv != 0`.
pub fn gqa_decode_step(
    q: &[u16],
    k: &[u16],
    v: &[u16],
    n_head_q: usize,
    n_head_kv: usize,
    head_dim: usize,
    seq_len: usize,
    scratch_logits: &mut [f32],
    out: &mut [u16],
) -> Option<()> {
    if head_dim == 0
        || n_head_q == 0
        || n_head_kv == 0
        || seq_len == 0
        || n_head_q % n_head_kv != 0
    {
        return None;
    }
    let q_len = n_head_q.checked_mul(head_dim)?;
    let kv_per_pos = n_head_kv.checked_mul(head_dim)?;
    let kv_len = seq_len.checked_mul(kv_per_pos)?;
    if q.len() != q_len || k.len() != kv_len || v.len() != kv_len || out.len() != q_len {
        return None;
    }
    if scratch_logits.len() < seq_len {
        return None;
    }

    let lanes_fit = seq_len.checked_mul(par::lanes()).is_some_and(|n| n <= scratch_logits.len());
    let job = GqaHeads {
        q,
        k,
        v,
        group: n_head_q / n_head_kv,
        kv_per_pos,
        head_dim,
        seq_len,
        inv_sqrt_head: 1.0 / sqrtf(head_dim as f32),
        logits: scratch_logits.as_mut_ptr(),
        out: out.as_mut_ptr(),
    };
    if !lanes_fit {
        return par::Job::run(&job, 0..n_head_q, 0);
    }
    // A head reads its part of K and V, 2 bytes an element.
    let head_bytes = seq_len.saturating_mul(head_dim).saturating_mul(4);
    let chunk = heads_per_chunk(n_head_q, job.group, par::lanes());
    par::run_chunks(&job, n_head_q, head_bytes, chunk)
}

/// Query heads a lane takes at a time: all that share a KV head (`group`), so
/// that they can be done together, or an even part of a group when whole ones
/// would leave lanes idle that could help. No chunk spans two groups.
///
/// With 4 lanes, Qwen2.5-1.5B (2 groups of 6) gets 4 chunks of 3 heads.
/// SmolLM2-135M (3 groups of 3) keeps whole groups: 9 heads on 4 lanes put 3 on
/// some lane however they are dealt, so attention gets at most 3 times faster
/// there. Only a split inside a head could do better, at the price of two more
/// loops per layer.
fn heads_per_chunk(n_head_q: usize, group: usize, lanes: usize) -> usize {
    let most = n_head_q.div_ceil(lanes.max(1));
    (1..=group).rev().find(|&d| group % d == 0 && d <= most).unwrap_or(1)
}

/// The job of [`gqa_decode_step`], which checked the lengths; an item is a
/// query head.
#[derive(Clone, Copy)]
struct GqaHeads<'a> {
    q: &'a [u16],
    k: &'a [u16],
    v: &'a [u16],
    /// Query heads per KV head.
    group: usize,
    kv_per_pos: usize,
    head_dim: usize,
    seq_len: usize,
    inv_sqrt_head: f32,
    /// `seq_len` elements per lane.
    logits: *mut f32,
    /// `head_dim` elements per query head.
    out: *mut u16,
}

// SAFETY: it reads `q`, `k` and `v` and stores the output rows of `heads` and
// the logits of `lane`, which `gqa_decode_step` holds as `&mut`, so nothing it
// reads overlaps them. The kernels neither lock nor allocate.
unsafe impl par::Job for GqaHeads<'_> {
    fn run(&self, heads: core::ops::Range<usize>, lane: usize) -> Option<()> {
        for hq in heads {
            // SAFETY: `gqa_decode_step` checked that `logits` has `seq_len`
            // elements for every lane, or runs only lane 0, and that `out` has
            // `head_dim` for every head. No other lane has this lane or head.
            let (logits, out) = unsafe {
                (
                    core::slice::from_raw_parts_mut(
                        self.logits.add(lane * self.seq_len),
                        self.seq_len,
                    ),
                    core::slice::from_raw_parts_mut(
                        self.out.add(hq * self.head_dim),
                        self.head_dim,
                    ),
                )
            };
            self.head(hq, logits, out)?;
        }
        Some(())
    }
}

impl GqaHeads<'_> {
    /// Attention output of query head `hq`.
    fn head(&self, hq: usize, scratch_logits: &mut [f32], out_row: &mut [u16]) -> Option<()> {
        let Self { q, k, v, kv_per_pos, head_dim, seq_len, inv_sqrt_head, .. } = *self;
        let hkv = hq / self.group;
        let q_off = hq.checked_mul(head_dim)?;
        let q_row = &q[q_off..q_off + head_dim];

        // FP32 working row: the widened query, then the output sums. Head
        // dimensions up to GQA_CHUNK (64 and 128 in the models in use) take
        // one pass; a larger one is processed in slices of that size.
        let mut wide = [0.0f32; GQA_CHUNK];

        // 1. Logits[t] = (q · k_t) / sqrt(head_dim) for t in 0..seq_len.
        // The K and V rows are used in FP16 as the cache stores them. The
        // index arithmetic cannot overflow: `kv_len = seq_len * kv_per_pos`
        // passed `checked_mul`, and `k` and `v` have that length.
        let logits = &mut scratch_logits[..seq_len];
        logits.fill(0.0);
        for (c, q_part) in q_row.chunks(GQA_CHUNK).enumerate() {
            let n = q_part.len();
            widen(q_part, &mut wide[..n])?;
            let mut k_off = hkv * head_dim + c * GQA_CHUNK;
            for logit in logits.iter_mut() {
                *logit += dot_f32_f16(&wide[..n], &k[k_off..k_off + n])?;
                k_off += kv_per_pos;
            }
        }
        let mut max_logit = f32::NEG_INFINITY;
        for logit in logits.iter_mut() {
            *logit *= inv_sqrt_head;
            if *logit > max_logit {
                max_logit = *logit;
            }
        }

        // 2. Softmax (numerically stable: subtract max, exp, normalize).
        let mut denom: f32 = 0.0;
        for t in 0..seq_len {
            let e = libm::expf(scratch_logits[t] - max_logit);
            scratch_logits[t] = e;
            denom += e;
        }
        // `denom` is strictly positive after at least one finite
        // exp() call, but keep the guard for the degenerate case.
        let inv_denom = if denom > 0.0 { 1.0 / denom } else { 0.0 };
        for t in 0..seq_len {
            scratch_logits[t] *= inv_denom;
        }

        // 3. out[hq] = sum_t softmax[t] * v[t, hkv].
        for (c, out_part) in out_row.chunks_mut(GQA_CHUNK).enumerate() {
            let n = out_part.len();
            let sums = &mut wide[..n];
            sums.fill(0.0);
            let mut v_off = hkv * head_dim + c * GQA_CHUNK;
            for &weight in scratch_logits[..seq_len].iter() {
                axpy_f16(weight, &v[v_off..v_off + n], sums)?;
                v_off += kv_per_pos;
            }
            narrow(sums, out_part)?;
        }
        Some(())
    }
}

/// Elements of a head [`gqa_decode_step`] handles per pass (1 KB of stack).
const GQA_CHUNK: usize = 256;

// ---------------------------------------------------------------------------
// SwiGLU MLP block
// ---------------------------------------------------------------------------

/// SwiGLU MLP block: `down(silu(gate(x)) * up(x))`.
///
/// Three Q4_K matmuls plus an element-wise SiLU and an element-wise
/// multiply. `gate_w` and `up_w` project from `hidden_size` to
/// `intermediate_size`; `down_w` projects back. `gate_scratch` and
/// `up_scratch` hold the intermediate FP16 vectors. `q8k_scratch`
/// must be `q8_k_byte_size(max(hidden_size, intermediate_size))`
/// bytes.
///
/// Returns `None` on shape mismatch.
pub fn swiglu_mlp(
    x: &[u16],
    gate_w: &[u8],
    up_w: &[u8],
    down_w: &[u8],
    hidden_size: usize,
    intermediate_size: usize,
    gate_scratch: &mut [u16],
    up_scratch: &mut [u16],
    q8k_scratch: &mut [u8],
    out: &mut [u16],
) -> Option<()> {
    // Q4_K-only legacy signature kept for the existing test fixture.
    // Real models use the dispatching variant below. Both scratch
    // buffers are allocated locally because the legacy callers don't
    // reach this far in the hot path — fixture tests only. Pre-size
    // to `max(hidden, intermediate)` so `swiglu_mlp_q`'s resize-up
    // path doesn't reallocate during fixture runs.
    let max_cols = hidden_size.max(intermediate_size);
    let mut tmp_dequant: Vec<f32> = Vec::with_capacity(max_cols);
    let mut tmp_acts_f32: Vec<f32> = Vec::with_capacity(max_cols);
    let mut tmp_matmul: Vec<f32> = Vec::with_capacity(max_cols);
    swiglu_mlp_q(
        x,
        crate::slm::gguf::GgmlType::Q4_K,
        gate_w,
        crate::slm::gguf::GgmlType::Q4_K,
        up_w,
        crate::slm::gguf::GgmlType::Q4_K,
        down_w,
        hidden_size,
        intermediate_size,
        gate_scratch,
        up_scratch,
        q8k_scratch,
        &mut tmp_dequant,
        &mut tmp_acts_f32,
        &mut tmp_matmul,
        out,
    )
}

/// W7: element-wise SwiGLU step extracted from `swiglu_mlp_q` so
/// the GPU hybrid wrapper (in `forward.rs`) has a single CPU
/// reference to fall back to.
///
/// Computes `gate[i] = silu(gate[i]) * up[i]` in-place over the
/// first `n` elements. `gate` and `up` are both FP16; the loop
/// widens to FP32 internally because `mathf::tanhf`-based silu
/// works in FP32. Caller pre-checks `gate.len() >= n` and
/// `up.len() >= n`.
pub fn swiglu_elementwise(gate: &mut [u16], up: &[u16], n: usize) {
    silu(&mut gate[..n]);
    let mut gf = [0.0f32; CHUNK];
    let mut uf = [0.0f32; CHUNK];
    for (gate, up) in gate[..n].chunks_mut(CHUNK).zip(up[..n].chunks(CHUNK)) {
        let (gf, uf) = (&mut gf[..gate.len()], &mut uf[..gate.len()]);
        // `widen` and `narrow` only fail on a length mismatch.
        let _ = widen(gate, gf);
        let _ = widen(up, uf);
        for (g, u) in gf.iter_mut().zip(uf.iter()) {
            *g *= u;
        }
        let _ = narrow(gf, gate);
    }
}

/// SwiGLU MLP block accepting per-weight quant types.
///
/// `gate_w`/`up_w`/`down_w` may each carry a different GGML quant
/// (Qwen2.5 Q4_K_M and SmolLM both mix Q4_K and Q6_K within one
/// FFN block). `dequant_scratch` is shared scratch for the
/// dispatcher's per-row dequantization fallback; sized at the
/// largest of `hidden_size` and `intermediate_size`. `acts_f32_scratch`
/// is the FP32-widened activation buffer that `matmul_quant_rows`
/// reads, and `matmul_f32` receives each matmul's output. All three are
/// caller-owned and grown only if too short, so a decode step doesn't
/// allocate here.
pub fn swiglu_mlp_q(
    x: &[u16],
    gate_quant: crate::slm::gguf::GgmlType,
    gate_w: &[u8],
    up_quant: crate::slm::gguf::GgmlType,
    up_w: &[u8],
    down_quant: crate::slm::gguf::GgmlType,
    down_w: &[u8],
    hidden_size: usize,
    intermediate_size: usize,
    gate_scratch: &mut [u16],
    up_scratch: &mut [u16],
    q8k_scratch: &mut [u8],
    dequant_scratch: &mut Vec<f32>,
    acts_f32_scratch: &mut Vec<f32>,
    matmul_f32: &mut Vec<f32>,
    out: &mut [u16],
) -> Option<()> {
    // 256-block alignment was enforced when the only supported quant
    // was Q4_K. With the multi-quant dispatcher in `matmul_quant_rows`,
    // partial-block rows are handled inline (SmolLM2's hidden=576 is
    // a multiple of Q5_0/Q8_0's 32 but not Q4_K's 256).
    if hidden_size == 0 || intermediate_size == 0 {
        return None;
    }
    if x.len() != hidden_size
        || out.len() != hidden_size
        || gate_scratch.len() != intermediate_size
        || up_scratch.len() != intermediate_size
    {
        return None;
    }

    // Make sure the dequant scratch can hold the largest inner-row
    // we'll dequantize. Both gate/up consume `hidden_size`-element
    // rows; down consumes `intermediate_size`. Same sizing for
    // `acts_f32_scratch` since the matmul widens activations of
    // length `cols` (= hidden for gate/up, = intermediate for down).
    let max_cols = hidden_size.max(intermediate_size);
    if dequant_scratch.len() < max_cols {
        dequant_scratch.resize(max_cols, 0.0);
    }
    if acts_f32_scratch.len() < max_cols {
        acts_f32_scratch.resize(max_cols, 0.0);
    }
    if matmul_f32.len() < max_cols {
        matmul_f32.resize(max_cols, 0.0);
    }

    // gate = matmul(x, gate_w) [intermediate_size]
    // up   = matmul(x, up_w)   [intermediate_size]
    matmul_quant_rows(
        gate_quant,
        gate_w,
        intermediate_size,
        hidden_size,
        x,
        q8k_scratch,
        dequant_scratch,
        acts_f32_scratch,
        &mut matmul_f32[..intermediate_size],
    )?;
    narrow(&matmul_f32[..intermediate_size], gate_scratch)?;
    matmul_quant_rows(
        up_quant,
        up_w,
        intermediate_size,
        hidden_size,
        x,
        q8k_scratch,
        dequant_scratch,
        acts_f32_scratch,
        &mut matmul_f32[..intermediate_size],
    )?;
    narrow(&matmul_f32[..intermediate_size], up_scratch)?;

    // gate ← silu(gate); gate ← gate ⊙ up. Extracted as
    // `swiglu_elementwise` so forward.rs's W7 hybrid wrapper
    // (`swiglu_elementwise_hybrid`) has a CPU fallback target.
    swiglu_elementwise(gate_scratch, up_scratch, intermediate_size);

    // out = matmul(gate, down_w) [hidden_size]
    matmul_quant_rows(
        down_quant,
        down_w,
        hidden_size,
        intermediate_size,
        gate_scratch,
        q8k_scratch,
        dequant_scratch,
        acts_f32_scratch,
        &mut matmul_f32[..hidden_size],
    )?;
    narrow(&matmul_f32[..hidden_size], out)
}

// ---------------------------------------------------------------------------
// LM head
// ---------------------------------------------------------------------------

/// Final FP16 hidden → FP32 logits projection over the vocab.
///
/// `x` is the post-final-RMSNorm hidden state of `hidden_size` floats
/// (FP16). `weight` is the Q4_K-packed `[vocab_size, hidden_size]`
/// matrix. `q8k_scratch` is `q8_k_byte_size(hidden_size)` bytes.
/// `logits` receives `vocab_size` FP32 outputs.
///
/// Returns `None` on shape mismatch.
pub fn lm_head(
    x: &[u16],
    weight: &[u8],
    hidden_size: usize,
    vocab_size: usize,
    q8k_scratch: &mut [u8],
    logits: &mut [f32],
) -> Option<()> {
    // Q4_K-only legacy signature kept for the existing test fixture.
    // Real LM heads in Qwen2.5 Q4_K_M and SmolLM are Q6_K — call the
    // dispatching variant directly from forward.rs. Pre-size both
    // scratch buffers to `hidden_size` (the matmul inner dim) so
    // `lm_head_q`'s resize-up path doesn't reallocate.
    let mut tmp_dequant: Vec<f32> = Vec::with_capacity(hidden_size);
    let mut tmp_acts_f32: Vec<f32> = Vec::with_capacity(hidden_size);
    lm_head_q(
        x,
        crate::slm::gguf::GgmlType::Q4_K,
        weight,
        hidden_size,
        vocab_size,
        q8k_scratch,
        &mut tmp_dequant,
        &mut tmp_acts_f32,
        logits,
    )
}

/// LM-head projection accepting an explicit weight quant type.
///
/// LM head ("output.weight") in any K_M-tier GGUF is typically Q6_K
/// for accuracy; some variants ship F16. Tied embeddings (no
/// dedicated `output.weight`) reuse `token_embd.weight` which can be
/// Q4_K, Q6_K, or Q8_0 depending on quant tier.
pub fn lm_head_q(
    x: &[u16],
    weight_quant: crate::slm::gguf::GgmlType,
    weight: &[u8],
    hidden_size: usize,
    vocab_size: usize,
    q8k_scratch: &mut [u8],
    dequant_scratch: &mut Vec<f32>,
    acts_f32_scratch: &mut Vec<f32>,
    logits: &mut [f32],
) -> Option<()> {
    if hidden_size == 0 || vocab_size == 0 {
        return None;
    }
    if dequant_scratch.len() < hidden_size {
        dequant_scratch.resize(hidden_size, 0.0);
    }
    if acts_f32_scratch.len() < hidden_size {
        acts_f32_scratch.resize(hidden_size, 0.0);
    }
    matmul_quant_rows(
        weight_quant,
        weight,
        vocab_size,
        hidden_size,
        x,
        q8k_scratch,
        dequant_scratch,
        acts_f32_scratch,
        logits,
    )
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    use alloc::vec;

    /// Helper: build an FP16 buffer from an `f32` slice.
    fn from_f32(values: &[f32]) -> Vec<u16> {
        values.iter().copied().map(f32_to_f16).collect()
    }

    /// Helper: convert an FP16 buffer back to FP32 for assertions.
    fn to_f32(values: &[u16]) -> Vec<f32> {
        values.iter().copied().map(f16_to_f32).collect()
    }

    fn approx_eq(a: f32, b: f32, eps: f32) -> bool {
        (a - b).abs() <= eps
    }

    // ---- RMSNorm ------------------------------------------------------

    #[test]
    fn rmsnorm_zero_input_returns_zero() {
        let x = from_f32(&[0.0, 0.0, 0.0, 0.0]);
        let g = from_f32(&[1.0, 2.0, 3.0, 4.0]);
        let mut out = vec![0u16; 4];
        // rms_inv = 1/sqrt(0 + eps), but each x_i is 0 so the product
        // x_i * rms_inv * g_i is 0 regardless of gamma.
        rmsnorm(&x, &g, 1e-6, &mut out).expect("shape ok");
        for v in to_f32(&out) {
            assert!(approx_eq(v, 0.0, 1e-6), "expected 0, got {}", v);
        }
    }

    #[test]
    fn rmsnorm_unit_input_with_unit_gamma_is_one() {
        // rms = sqrt(mean(1)) = 1, rms_inv = 1, so out_i = 1 * 1 * 1 = 1.
        let x = from_f32(&[1.0; 8]);
        let g = from_f32(&[1.0; 8]);
        let mut out = vec![0u16; 8];
        rmsnorm(&x, &g, 1e-6, &mut out).expect("shape ok");
        for v in to_f32(&out) {
            // FP16 epsilon is ~1e-3; eps=1e-6 inside the sqrt nudges
            // the result very slightly below 1.0.
            assert!(approx_eq(v, 1.0, 2e-3), "expected 1, got {}", v);
        }
    }

    #[test]
    fn rmsnorm_known_vector() {
        // Input [1, 2, 3, 4]. mean(x^2) = (1+4+9+16)/4 = 7.5.
        // rms = sqrt(7.5) ≈ 2.7386. rms_inv ≈ 0.3651.
        // With gamma all-ones, out ≈ [0.3651, 0.7303, 1.0954, 1.4606].
        let x = from_f32(&[1.0, 2.0, 3.0, 4.0]);
        let g = from_f32(&[1.0, 1.0, 1.0, 1.0]);
        let mut out = vec![0u16; 4];
        rmsnorm(&x, &g, 1e-6, &mut out).expect("shape ok");
        let result = to_f32(&out);
        let expected = [0.3651f32, 0.7303, 1.0954, 1.4606];
        for (i, (&got, &want)) in result.iter().zip(expected.iter()).enumerate() {
            // 1e-2 tolerance per the spec; FP16 storage is the dominant
            // error term here.
            assert!(
                approx_eq(got, want, 1e-2),
                "index {}: got {}, want {}",
                i,
                got,
                want
            );
        }
    }

    #[test]
    fn rmsnorm_rejects_shape_mismatch() {
        let x = from_f32(&[1.0, 2.0, 3.0, 4.0]);
        let g = from_f32(&[1.0, 1.0, 1.0]); // wrong length
        let mut out = vec![0u16; 4];
        assert!(rmsnorm(&x, &g, 1e-6, &mut out).is_none());
    }

    // ---- RoPE ---------------------------------------------------------

    #[test]
    fn rope_table_position_zero_is_identity() {
        // At pos=0, every angle is 0, so every cos=1 and sin=0.
        // Applying RoPE leaves the vector unchanged.
        let head_dim = 8usize;
        let table = RopeTable::new(head_dim, 16, 10000.0, RopePairing::HalfSplit);
        let original = from_f32(&[0.5, -1.5, 2.0, -0.25, 0.75, 1.0, -0.5, 0.125]);
        let mut vec_buf = original.clone();
        table.apply(0, &mut vec_buf);
        // Compare in FP32 — bit-for-bit equality holds here too, but
        // the FP32 path is the one the spec gives a tolerance for.
        let before = to_f32(&original);
        let after = to_f32(&vec_buf);
        for (i, (&a, &b)) in before.iter().zip(after.iter()).enumerate() {
            assert!(
                approx_eq(a, b, 1e-3),
                "index {}: before {} after {}",
                i,
                a,
                b
            );
        }
    }

    #[test]
    fn rope_norm_preserved() {
        // RoPE is a rotation: ||apply(pos, v)|| == ||v||.
        let head_dim = 8usize;
        let table = RopeTable::new(head_dim, 32, 10000.0, RopePairing::HalfSplit);
        let original = from_f32(&[0.5, -1.5, 2.0, -0.25, 0.75, 1.0, -0.5, 0.125]);
        let norm_before: f32 = to_f32(&original).iter().map(|x| x * x).sum::<f32>();

        for &pos in &[0usize, 1, 5, 17, 31] {
            let mut v = original.clone();
            table.apply(pos, &mut v);
            let norm_after: f32 = to_f32(&v).iter().map(|x| x * x).sum::<f32>();
            // FP16 storage gives ~1e-3 relative error; the squared norm
            // amplifies that by roughly 2x.
            let rel = (norm_after - norm_before).abs() / norm_before;
            assert!(rel < 5e-3, "pos {}: norm drift {} (rel)", pos, rel);
        }
    }

    /// Which elements move together is the whole difference between the two
    /// pairings (#1156): position 1, pair 0 rotates by exactly 1 radian.
    #[test]
    fn rope_pairing_decides_which_elements_rotate_together() {
        let input = [1.0f32, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0];
        let (c, s) = (libm::cosf(1.0), libm::sinf(1.0));

        let table = RopeTable::new(8, 2, 10000.0, RopePairing::HalfSplit);
        let mut v = from_f32(&input);
        table.apply(1, &mut v);
        let got = to_f32(&v);
        assert!(approx_eq(got[0], c, 1e-3) && approx_eq(got[4], s, 1e-3), "{got:?}");
        assert!(approx_eq(got[1], 0.0, 1e-6), "{got:?}");

        let table = RopeTable::new(8, 2, 10000.0, RopePairing::Interleaved);
        let mut v = from_f32(&input);
        table.apply(1, &mut v);
        let got = to_f32(&v);
        assert!(approx_eq(got[0], c, 1e-3) && approx_eq(got[1], s, 1e-3), "{got:?}");
        assert!(approx_eq(got[4], 0.0, 1e-6), "{got:?}");
    }

    /// Llama 3's frequency factors divide each pair's angle (#1431); factors
    /// of 1 change nothing, and factors of the wrong length give no table.
    #[test]
    fn rope_freq_factors_divide_the_angle() {
        let plain = RopeTable::new(8, 4, 10000.0, RopePairing::Interleaved);
        let ones = RopeTable::with_factors(8, 4, 10000.0, RopePairing::Interleaved, Some(&[1.0; 4]));
        assert_eq!(plain.cos_sin, ones.cos_sin);
        let f = [1.0f32, 2.0, 4.0, 8.0];
        let t = RopeTable::with_factors(8, 4, 10000.0, RopePairing::Interleaved, Some(&f));
        let scale = libm::powf(10000.0, -2.0 / 8.0);
        for pos in 0..4usize {
            let mut angle = pos as f32;
            for i in 0..4 {
                let a = angle / f[i];
                assert!(approx_eq(t.cos_sin[pos * 8 + 2 * i], libm::cosf(a), 1e-6));
                assert!(approx_eq(t.cos_sin[pos * 8 + 2 * i + 1], libm::sinf(a), 1e-6));
                angle *= scale;
            }
        }
        assert!(RopeTable::with_factors(8, 4, 10000.0, RopePairing::Interleaved, Some(&[1.0; 3]))
            .cos_sin
            .is_empty());
    }

    /// Qwen2's Q and K are not permuted at conversion; the `llama` arch's are.
    #[test]
    fn rope_pairing_follows_the_architecture() {
        use crate::slm::gguf::ArchKind;
        assert_eq!(RopePairing::for_arch(ArchKind::Qwen2), RopePairing::HalfSplit);
        assert_eq!(RopePairing::for_arch(ArchKind::Llama), RopePairing::Interleaved);
    }

    #[test]
    fn rope_table_rejects_odd_head_dim() {
        let table = RopeTable::new(7, 16, 10000.0, RopePairing::HalfSplit);
        assert!(table.cos_sin.is_empty(), "odd head_dim should yield empty LUT");
        // apply() with mismatched head_dim is a no-op.
        let mut v = from_f32(&[1.0; 7]);
        table.apply(0, &mut v);
        // Buffer should be untouched.
        for &b in &v {
            assert_eq!(f16_to_f32(b), 1.0);
        }
    }

    // ---- Embedding lookup --------------------------------------------

    #[test]
    fn embedding_lookup_returns_correct_row() {
        // 8x4 synthetic table: row r is [10*r, 10*r+1, 10*r+2, 10*r+3].
        let mut table_f32 = Vec::with_capacity(8 * 4);
        for r in 0..8u32 {
            for c in 0..4u32 {
                table_f32.push((10 * r + c) as f32);
            }
        }
        let table = from_f32(&table_f32);
        let mut out = vec![0u16; 4];
        embedding_lookup_fp16(&table, 4, 5, &mut out).expect("in range");
        let got = to_f32(&out);
        let want = [50.0, 51.0, 52.0, 53.0];
        for (i, (&a, &b)) in got.iter().zip(want.iter()).enumerate() {
            assert!(approx_eq(a, b, 1e-1), "idx {}: got {} want {}", i, a, b);
        }
    }

    #[test]
    fn embedding_lookup_rejects_oob_token() {
        let table = from_f32(&[0.0; 8 * 4]);
        let mut out = vec![0u16; 4];
        // vocab_size = 8, so token_id == 8 is out of range.
        assert!(embedding_lookup_fp16(&table, 4, 8, &mut out).is_none());
        // And anything beyond.
        assert!(embedding_lookup_fp16(&table, 4, 100, &mut out).is_none());
    }

    #[test]
    fn embedding_lookup_rejects_bad_shape() {
        let table = from_f32(&[0.0; 8 * 4]);
        let mut out = vec![0u16; 3]; // wrong length
        assert!(embedding_lookup_fp16(&table, 4, 0, &mut out).is_none());

        let mut out_ok = vec![0u16; 4];
        // Table not a multiple of embedding_dim.
        let bad_table = from_f32(&[0.0; 31]);
        assert!(embedding_lookup_fp16(&bad_table, 4, 0, &mut out_ok).is_none());
    }

    // ---- SiLU --------------------------------------------------------

    #[test]
    fn silu_zero_returns_zero() {
        let mut buf = from_f32(&[0.0]);
        silu(&mut buf);
        assert!(approx_eq(f16_to_f32(buf[0]), 0.0, 1e-4));
    }

    #[test]
    fn silu_known_value() {
        // silu(1.0) = 1.0 * sigmoid(1.0) = 1.0 / (1 + e^-1) ≈ 0.7311.
        let mut buf = from_f32(&[1.0]);
        silu(&mut buf);
        let got = f16_to_f32(buf[0]);
        assert!(
            approx_eq(got, 0.7311, 1e-2),
            "silu(1.0) ≈ 0.7311, got {}",
            got
        );
    }

    #[test]
    fn silu_negative_pulls_toward_zero() {
        // silu(-2.0) is negative but |silu(-x)| < |x| for x > 0.
        // silu(-2.0) ≈ -2.0 * sigmoid(-2.0) ≈ -2.0 * 0.1192 ≈ -0.2384.
        let mut buf = from_f32(&[-2.0]);
        silu(&mut buf);
        let got = f16_to_f32(buf[0]);
        assert!(got < 0.0, "expected negative, got {}", got);
        assert!(got.abs() < 2.0, "|silu(-2.0)| < 2.0, got {}", got.abs());
        assert!(
            approx_eq(got, -0.2384, 1e-2),
            "silu(-2.0) ≈ -0.2384, got {}",
            got
        );
    }

    #[test]
    fn silu_out_preserves_input() {
        let x = from_f32(&[1.0, -2.0, 0.0, 3.0]);
        let original = x.clone();
        let mut out = vec![0u16; 4];
        silu_out(&x, &mut out).expect("shape ok");
        // Input untouched.
        assert_eq!(x, original);
        // Output matches in-place SiLU.
        let mut inplace = original.clone();
        silu(&mut inplace);
        assert_eq!(out, inplace);
    }

    #[test]
    fn silu_out_rejects_shape_mismatch() {
        let x = from_f32(&[1.0; 4]);
        let mut out = vec![0u16; 3];
        assert!(silu_out(&x, &mut out).is_none());
    }

    // ---- M4.2: Q4_K matmul + GQA + SwiGLU + LMHead --------------------

    use crate::inference::quant::q8_k_byte_size;
    use crate::slm::gguf::Q4_K_BLOCK_SIZE;

    /// Build a Q4_K-encoded weight row of `cols` elements from a
    /// known FP32 vector. Reuses M3's vec_dot test fixture builder
    /// approach: dequantize-then-quantize would be lossy, so we
    /// construct a block with d=1.0, dmin=0, scales=[1; 8], mins=[0; 8]
    /// and qs encoding the integers 0..15 per nibble. That gives a
    /// known integer dot product for the activation pattern below.
    fn q4k_block_zeros() -> [u8; Q4_K_BLOCK_SIZE] {
        // d = +0.0 (f16 0x0000) → dequant always = 0.
        [0u8; Q4_K_BLOCK_SIZE]
    }

    #[test]
    fn matmul_q4k_row_zero_weights_zero_dot() {
        let cols = Q4_K_BLOCK_ELEMENTS;
        let weights = q4k_block_zeros();
        let acts = from_f32(&vec![1.0; cols]);
        let mut q8k = vec![0u8; q8_k_byte_size(cols).unwrap()];
        let dot = matmul_q4k_row(&weights, &acts, &mut q8k, cols).expect("matmul");
        assert!(dot.abs() < 1e-3, "zero weights → zero dot, got {}", dot);
    }

    #[test]
    fn matmul_q4k_row_zero_acts_zero_dot() {
        let cols = Q4_K_BLOCK_ELEMENTS;
        let weights = q4k_block_zeros();
        // Even with zero weights, the path still has to handle
        // zero activations cleanly (no div-by-zero in iscale).
        let acts = vec![0u16; cols];
        let mut q8k = vec![0u8; q8_k_byte_size(cols).unwrap()];
        let dot = matmul_q4k_row(&weights, &acts, &mut q8k, cols).expect("matmul");
        assert!(dot.abs() < 1e-3);
    }

    #[test]
    fn matmul_q4k_row_rejects_shape_mismatch() {
        let cols = Q4_K_BLOCK_ELEMENTS;
        let weights = q4k_block_zeros();
        let acts_short = from_f32(&vec![1.0; cols - 1]);
        let mut q8k = vec![0u8; q8_k_byte_size(cols).unwrap()];
        assert!(matmul_q4k_row(&weights, &acts_short, &mut q8k, cols).is_none());
    }

    #[test]
    fn matmul_q4k_row_rejects_non_block_cols() {
        // 200 isn't a multiple of 256.
        let weights = vec![0u8; 200];
        let acts = vec![0u16; 200];
        let mut q8k = vec![0u8; 200];
        assert!(matmul_q4k_row(&weights, &acts, &mut q8k, 200).is_none());
    }

    #[test]
    fn matmul_q4k_rows_consistent_with_per_row() {
        let cols = Q4_K_BLOCK_ELEMENTS;
        let rows = 3;
        // Three identical zero-weight blocks → zero dot for each row.
        let mut weights: Vec<u8> = Vec::with_capacity(rows * Q4_K_BLOCK_SIZE);
        for _ in 0..rows {
            weights.extend_from_slice(&q4k_block_zeros());
        }
        let acts = from_f32(&vec![1.0; cols]);
        let mut q8k = vec![0u8; q8_k_byte_size(cols).unwrap()];
        let mut out = vec![0.0f32; rows];
        let mut wide = vec![0.0f32; cols];
        matmul_q4k_rows(&weights, rows, cols, &acts, &mut q8k, &mut wide, &mut out).expect("rows");
        for v in &out {
            assert!(v.abs() < 1e-3, "zero-weight row → 0 dot");
        }

        // Compare against per-row matmul.
        for r in 0..rows {
            let row = &weights[r * Q4_K_BLOCK_SIZE..(r + 1) * Q4_K_BLOCK_SIZE];
            let mut q8k_each = vec![0u8; q8_k_byte_size(cols).unwrap()];
            let single = matmul_q4k_row(row, &acts, &mut q8k_each, cols).expect("single");
            assert!((single - out[r]).abs() < 1e-3);
        }
    }

    /// Each weight type reaches its kernel with the right row and activation
    /// form: every output equals the kernel called by hand (#1544).
    #[test]
    fn matmul_quant_rows_uses_the_kernel_of_each_type() {
        use crate::inference::quant::quant_row_bytes;
        use crate::slm::gguf::GgmlType;
        let rows = 3;
        let mut rng = crate::inference::fp16::Lcg(1544);
        for (ty, cols, d_at) in [
            (GgmlType::Q5_0, 576usize, 0usize),
            (GgmlType::Q8_0, 576, 0),
            (GgmlType::Q6_K, 1536, 208),
            (GgmlType::Q4_K, 1536, 0),
        ] {
            let row_bytes = quant_row_bytes(ty, cols).unwrap();
            let block = match ty {
                GgmlType::Q5_0 => 22,
                GgmlType::Q8_0 => 34,
                GgmlType::Q6_K => 210,
                _ => 144,
            };
            let mut w: Vec<u8> = (0..rows * row_bytes).map(|_| rng.next() as u8).collect();
            for b in w.chunks_exact_mut(block) {
                b[d_at..d_at + 2].copy_from_slice(&0x1C00u16.to_le_bytes());
                if ty == GgmlType::Q4_K {
                    b[2..4].copy_from_slice(&0x1C00u16.to_le_bytes());
                }
            }
            let acts: Vec<u16> =
                (0..cols).map(|_| f32_to_f16(rng.next() as i32 as f32 / i32::MAX as f32)).collect();
            let x = to_f32(&acts);
            let mut q = vec![0u8; q8_k_byte_size(cols).unwrap()];
            let n = if ty == GgmlType::Q4_K {
                quantize_row_q8_k(&x, &mut q).unwrap();
                q.len()
            } else {
                quantize_acts_q8_0(&x, &mut q).unwrap()
            };
            let want: Vec<f32> = w
                .chunks_exact(row_bytes)
                .map(|row| match ty {
                    GgmlType::Q5_0 => vec_dot_q5_0(row, &q[..n]),
                    GgmlType::Q8_0 => vec_dot_q8_0(row, &q[..n]),
                    GgmlType::Q6_K => vec_dot_q6_k(row, &x),
                    _ => vec_dot_q4_k_q8_k(row, &q[..n]),
                })
                .map(|v| v.unwrap())
                .collect();
            assert!(want[0] != want[1] && want[1] != want[2] && want.iter().all(|v| v.is_finite()));

            // Scratch longer than needed and full of stale data.
            let mut q8k = vec![0xAAu8; q.len() + 7];
            let (mut dq, mut wide) = (vec![7.0f32; cols + 256], vec![7.0f32; cols + 5]);
            let mut out = vec![0.0f32; rows];
            let mut run = |w: &[u8], q8k: &mut [u8], wide: &mut [f32], out: &mut [f32]| {
                matmul_quant_rows(ty, w, rows, cols, &acts, q8k, &mut dq, wide, out)
            };
            run(&w, &mut q8k, &mut wide, &mut out).unwrap();
            assert_eq!(out, want, "{ty:?}");
            // Short weights, output and scratch are refused, not read past.
            assert!(run(&w[1..], &mut q8k, &mut wide, &mut out).is_none());
            assert!(run(&w, &mut q8k, &mut wide, &mut out[1..]).is_none());
            assert!(run(&w, &mut q8k, &mut wide[..cols - 1], &mut out).is_none());
            if ty != GgmlType::Q6_K {
                assert!(run(&w, &mut q8k[..n - 1], &mut wide, &mut out).is_none());
            }
        }
    }

    #[test]
    fn add_fp16_f32_rounds_the_sum_once() {
        let a: Vec<u16> = (0..150).map(|i| f32_to_f16(i as f32 * 0.37 - 20.0)).collect();
        let b: Vec<f32> = (0..150).map(|i| 3.0e-3 * i as f32 - 0.1).collect();
        let mut out = vec![0u16; 150];
        add_fp16_f32(&a, &b, &mut out).unwrap();
        for i in 0..150 {
            assert_eq!(out[i], f32_to_f16(f16_to_f32(a[i]) + b[i]), "{i}");
        }
        assert!(add_fp16_f32(&a, &b[1..], &mut out).is_none());
        assert!(add_fp16_f32(&a, &b, &mut out[1..]).is_none());
    }

    /// Several heads and positions against a direct F64 evaluation, with head
    /// dimensions below, at and above one pass of the kernel, and not a
    /// multiple of its 8 lanes.
    #[test]
    fn gqa_decode_matches_a_direct_evaluation() {
        let mut rng = crate::inference::fp16::Lcg(475);
        let (n_q, n_kv, seq) = (4usize, 2usize, 5usize);
        for head_dim in [12usize, 64, GQA_CHUNK, GQA_CHUNK + 44] {
            let mut random = |n: usize| -> Vec<u16> {
                (0..n).map(|_| f32_to_f16(rng.next() as i32 as f32 / i32::MAX as f32)).collect()
            };
            let q = random(n_q * head_dim);
            let k = random(seq * n_kv * head_dim);
            let v = random(seq * n_kv * head_dim);
            let mut scratch = vec![0.0f32; seq];
            let mut out = vec![0u16; n_q * head_dim];
            gqa_decode_step(&q, &k, &v, n_q, n_kv, head_dim, seq, &mut scratch, &mut out).unwrap();
            let at = |b: &[u16], i: usize| f16_to_f32(b[i]) as f64;
            for hq in 0..n_q {
                let base = |t: usize| (t * n_kv + hq / (n_q / n_kv)) * head_dim;
                let w: Vec<f64> = (0..seq)
                    .map(|t| (0..head_dim).map(|d| at(&q, hq * head_dim + d) * at(&k, base(t) + d)).sum())
                    .map(|dot: f64| (dot / (head_dim as f64).sqrt()).exp())
                    .collect();
                let total: f64 = w.iter().sum();
                for d in 0..head_dim {
                    let want: f64 = (0..seq).map(|t| w[t] / total * at(&v, base(t) + d)).sum();
                    let got = at(&out, hq * head_dim + d);
                    assert!((got - want).abs() < 6e-4, "dim {head_dim} head {hq} [{d}]: {got} {want}");
                }
            }
        }
    }

    /// Each op that is split over CPUs gives the same bits for any number of
    /// them, below, at and above its rows or heads (#1170).
    #[test]
    fn split_ops_do_not_depend_on_the_threads() {
        use crate::inference::quant::quant_row_bytes;
        use crate::slm::gguf::GgmlType;
        let mut rng = crate::inference::fp16::Lcg(1170);
        let mut fp16 = |n: usize| -> Vec<u16> {
            (0..n).map(|_| f32_to_f16(rng.next() as i32 as f32 / i32::MAX as f32)).collect()
        };
        let threads = [1u32, 2, 3, 4, 5, 9];

        let rows = 5;
        for (ty, cols, block, d_at) in [
            (GgmlType::Q5_0, 576usize, 22usize, 0usize),
            (GgmlType::Q8_0, 576, 34, 0),
            (GgmlType::Q6_K, 768, 210, 208),
            (GgmlType::Q4_K, 768, 144, 0),
        ] {
            let bytes = rows * quant_row_bytes(ty, cols).unwrap();
            let mut w: Vec<u8> = fp16(bytes).iter().map(|&h| (h ^ (h >> 8)) as u8).collect();
            for b in w.chunks_exact_mut(block) {
                b[d_at..d_at + 2].copy_from_slice(&0x1C00u16.to_le_bytes());
                if ty == GgmlType::Q4_K {
                    b[2..4].copy_from_slice(&0x1C00u16.to_le_bytes());
                }
            }
            let acts = fp16(cols);
            let results = threads.map(|t| {
                let mut q8k = vec![0u8; q8_k_byte_size(cols).unwrap()];
                let (mut dq, mut wide) = (vec![0.0f32; cols], vec![0.0f32; cols]);
                let mut out = vec![f32::NAN; rows];
                let (r, split) = par::with_threads_for_test(t, || {
                    matmul_quant_rows(ty, &w, rows, cols, &acts, &mut q8k, &mut dq, &mut wide, &mut out)
                });
                r.unwrap();
                assert_eq!(split, u32::from(t > 1), "{ty:?} on {t}");
                out.iter().map(|v| v.to_bits()).collect::<Vec<_>>()
            });
            assert!(results[0].iter().all(|&b| f32::from_bits(b).is_finite()));
            assert!(results.iter().all(|r| *r == results[0]), "{ty:?}");
        }

        let (n_q, n_kv, dim, seq) = (6usize, 2usize, 64usize, 11usize);
        let (q, k, v) = (fp16(n_q * dim), fp16(seq * n_kv * dim), fp16(seq * n_kv * dim));
        let run = |t: u32, scratch: usize| {
            let mut logits = vec![f32::NAN; scratch];
            let mut out = vec![0xFFFFu16; n_q * dim];
            let (r, split) = par::with_threads_for_test(t, || {
                gqa_decode_step(&q, &k, &v, n_q, n_kv, dim, seq, &mut logits, &mut out)
            });
            r.unwrap();
            (out, split)
        };
        let (want, _) = run(1, seq);
        for t in threads {
            assert_eq!(run(t, seq * t as usize), (want.clone(), u32::from(t > 1)), "gqa on {t}");
            // Too little scratch for the lanes: one lane does it all.
            let short = (seq * t as usize - 1).max(seq);
            assert_eq!(run(t, short), (want.clone(), 0), "gqa on {t}, short scratch");
        }
    }

    /// Chunks stay inside a KV group, and are smaller than one only if that
    /// lets more lanes work.
    #[test]
    fn heads_per_chunk_keeps_kv_groups_together() {
        for (n_q, group, lanes, want) in [
            (12, 6, 1, 6),
            (12, 6, 2, 6),
            (12, 6, 3, 3),
            (12, 6, 4, 3),
            (12, 6, 6, 2),
            (9, 3, 2, 3),
            (9, 3, 3, 3),
            (9, 3, 4, 3),
            (9, 3, 6, 1),
            (32, 4, 4, 4),
            (8, 8, 5, 2),
            (8, 1, 4, 1),
            (12, 6, 64, 1),
        ] {
            assert_eq!(heads_per_chunk(n_q, group, lanes), want, "{n_q}/{group} on {lanes}");
        }
    }

    // ---- GQA --------------------------------------------------------

    #[test]
    fn gqa_decode_single_position_returns_v() {
        // n_head_q=2, n_head_kv=1 (group=2), head_dim=4, seq_len=1.
        // With seq_len=1, softmax([logit]) = [1.0], so out == v.
        let n_head_q = 2;
        let n_head_kv = 1;
        let head_dim = 4;
        let seq_len = 1;
        let q = from_f32(&[1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0]); // 2 heads × 4 dims
        let k = from_f32(&[0.5, 0.5, 0.5, 0.5]); // 1 kv-head × 4 dims × 1 pos
        let v = from_f32(&[0.1, 0.2, 0.3, 0.4]);
        let mut scratch = vec![0.0f32; seq_len];
        let mut out = vec![0u16; n_head_q * head_dim];
        gqa_decode_step(
            &q, &k, &v, n_head_q, n_head_kv, head_dim, seq_len, &mut scratch, &mut out,
        )
        .expect("gqa");
        let out_f32 = to_f32(&out);
        // Both query heads share the single KV head; output is v
        // for both.
        for h in 0..n_head_q {
            for d in 0..head_dim {
                let expected = [0.1, 0.2, 0.3, 0.4][d];
                assert!(
                    approx_eq(out_f32[h * head_dim + d], expected, 1e-2),
                    "head {h} dim {d} = {} expected {expected}",
                    out_f32[h * head_dim + d]
                );
            }
        }
    }

    #[test]
    fn gqa_decode_two_positions_softmax_blends_v() {
        // 1 head, 1 kv-head, head_dim=2, seq_len=2.
        // q=[1,0]; k0=[0,1] (logit≈0); k1=[1,0] (logit≈1/sqrt(2)).
        // Softmax favours k1, so output blends toward v1.
        let q = from_f32(&[1.0, 0.0]);
        let k = from_f32(&[0.0, 1.0, 1.0, 0.0]); // pos 0, pos 1
        let v = from_f32(&[1.0, 1.0, 10.0, 10.0]); // v0=[1,1], v1=[10,10]
        let mut scratch = vec![0.0f32; 2];
        let mut out = vec![0u16; 2];
        gqa_decode_step(&q, &k, &v, 1, 1, 2, 2, &mut scratch, &mut out).expect("gqa");
        let got = to_f32(&out);
        // Expected: softmax([0, 1/sqrt(2)]) = [α, β], β > α, output ≈ α*1 + β*10.
        let inv = 1.0 / sqrtf(2.0);
        let e0 = libm::expf(0.0 - inv);
        let e1 = libm::expf(inv - inv);
        let denom = e0 + e1;
        let alpha = e0 / denom;
        let beta = e1 / denom;
        let expected = alpha * 1.0 + beta * 10.0;
        assert!(approx_eq(got[0], expected, 5e-2));
        assert!(approx_eq(got[1], expected, 5e-2));
    }

    #[test]
    fn gqa_decode_rejects_bad_head_ratio() {
        // 5 query heads, 2 kv heads → 5 % 2 != 0.
        let q = vec![0u16; 5 * 4];
        let k = vec![0u16; 1 * 2 * 4];
        let v = vec![0u16; 1 * 2 * 4];
        let mut scratch = vec![0.0f32; 1];
        let mut out = vec![0u16; 5 * 4];
        assert!(
            gqa_decode_step(&q, &k, &v, 5, 2, 4, 1, &mut scratch, &mut out).is_none()
        );
    }

    // ---- SwiGLU MLP -------------------------------------------------

    #[test]
    fn swiglu_mlp_zero_input_zero_output() {
        // x=0 ⇒ gate=up=0 ⇒ silu(0)*0 = 0 ⇒ down(0) = 0.
        let hidden = Q4_K_BLOCK_ELEMENTS;
        let inter = Q4_K_BLOCK_ELEMENTS;
        let row = Q4_K_BLOCK_SIZE;
        let gate_w = vec![0u8; inter * row];
        let up_w = vec![0u8; inter * row];
        let down_w = vec![0u8; hidden * row];
        let x = vec![0u16; hidden];
        let mut gate_s = vec![0u16; inter];
        let mut up_s = vec![0u16; inter];
        let mut q8k =
            vec![0u8; q8_k_byte_size(hidden.max(inter)).unwrap()];
        let mut out = vec![0u16; hidden];
        swiglu_mlp(
            &x, &gate_w, &up_w, &down_w, hidden, inter, &mut gate_s, &mut up_s, &mut q8k,
            &mut out,
        )
        .expect("swiglu");
        for &b in &out {
            assert_eq!(f16_to_f32(b), 0.0);
        }
    }

    #[test]
    fn swiglu_mlp_rejects_non_block_dims() {
        let bad_hidden = 200;
        let inter = Q4_K_BLOCK_ELEMENTS;
        let mut q8k = vec![0u8; 4096];
        let mut gate_s = vec![0u16; inter];
        let mut up_s = vec![0u16; inter];
        let mut out = vec![0u16; bad_hidden];
        let res = swiglu_mlp(
            &vec![0u16; bad_hidden],
            &[],
            &[],
            &[],
            bad_hidden,
            inter,
            &mut gate_s,
            &mut up_s,
            &mut q8k,
            &mut out,
        );
        assert!(res.is_none());
    }

    // ---- LM head ----------------------------------------------------

    #[test]
    fn lm_head_returns_logit_per_vocab() {
        // 8-vocab × 256-hidden, all zero weights → all-zero logits.
        let hidden = Q4_K_BLOCK_ELEMENTS;
        let vocab = 8;
        let row = Q4_K_BLOCK_SIZE;
        let weight = vec![0u8; vocab * row];
        let x = from_f32(&vec![1.0; hidden]);
        let mut q8k = vec![0u8; q8_k_byte_size(hidden).unwrap()];
        let mut logits = vec![1.0f32; vocab]; // pre-fill non-zero
        lm_head(&x, &weight, hidden, vocab, &mut q8k, &mut logits).expect("lm_head");
        for &v in &logits {
            assert!(v.abs() < 1e-3, "zero weight → zero logit, got {v}");
        }
    }

    #[test]
    fn lm_head_rejects_zero_dims() {
        let mut q8k = vec![0u8; 256];
        let mut logits = vec![0.0f32; 4];
        assert!(lm_head(&[], &[], 0, 4, &mut q8k, &mut logits).is_none());
        assert!(
            lm_head(&[0u16; 4], &[], 4, 0, &mut q8k, &mut logits).is_none()
        );
    }
}
