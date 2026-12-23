//! Row dot products for the weight types that used to go through the scalar
//! dequantize-then-multiply fallback: Q5_0, Q8_0 and Q6_K (#1544). The Q4_K
//! kernel lives in [`crate::inference::quant`].
//!
//! # Q5_0 and Q8_0: integer dots
//!
//! As ggml does (`ggml_vec_dot_q5_0_q8_0`, `ggml_vec_dot_q8_0_q8_0`), the
//! activation row is quantized once per matmul to Q8_0, 32 elements at a time:
//! `step = max|x| / 127`, `q = round(x / step)`. Each weight block then costs
//! one integer dot product and one multiplication by `d * step`. The activation
//! rounding is the only approximation: against an exact dot the error is at
//! most `sum |w_i| * step_i / 2` plus F32 noise, which the host tests check.
//!
//! SLM-OS keeps `step` in F32 where ggml rounds it to FP16, and rounds ties
//! away from zero like ggml's reference (its NEON code rounds them to even).
//!
//! # Q6_K: F32 dot
//!
//! The golden tests and the GPU program hold the CPU's Q6_K path to an F32 dot
//! over the dequantized weights (`golden.rs`, `Q6K_DOT_NOISE`), so this one
//! converts the 6-bit weights to F32 and multiplies them with the F32
//! activations. Nothing is quantized.
//!
//! # References and NEON
//!
//! Every kernel has a scalar reference (`*_scalar`) that other architectures
//! run, so a dot product gives the same bits everywhere: products are rounded
//! before they are added (or are exact, Q6_K), and the order of additions is fixed (see
//! [`dot_blocks_scalar`] and [`dot_q6_k_scalar`]). `quant_dot_neon_self_test`
//! compares the NEON kernels with them at boot.
//!
//! The NEON kernels are single asm blocks per row, for the reasons in
//! [`crate::inference::fp16`], and read weights and scratch with byte-element
//! loads (`ld1 {v.16b}`), which have no alignment requirement: a Q5_0 block is
//! 22 bytes, so rows start anywhere.

#![cfg(feature = "slm")]

use crate::slm::gguf::{
    f16_to_f32, Q5_0_BLOCK_ELEMENTS, Q5_0_BLOCK_SIZE, Q6_K_BLOCK_ELEMENTS, Q6_K_BLOCK_SIZE,
    Q8_0_BLOCK_ELEMENTS, Q8_0_BLOCK_SIZE,
};

// ---------------------------------------------------------------------------
// Activation quantization to Q8_0
// ---------------------------------------------------------------------------

/// Elements per activation block, the weight block size of Q5_0 and Q8_0.
pub const ACT_BLOCK: usize = 32;

/// Scratch bytes for `cols` quantized activations: one F32 step per block,
/// all steps first, then the `cols` signed bytes. Never more than
/// [`crate::inference::quant::q8_k_byte_size`], so one scratch serves both.
/// `None` if `cols` is not a whole number of blocks.
pub fn acts_q8_0_bytes(cols: usize) -> Option<usize> {
    if cols % ACT_BLOCK != 0 {
        return None;
    }
    (cols / ACT_BLOCK).checked_mul(4 + ACT_BLOCK)
}

/// Quantize an F32 activation row into `out` (layout: [`acts_q8_0_bytes`]).
/// Returns the bytes written, `None` on a shape mismatch.
///
/// A block that holds an infinity or a NaN gets a NaN step, so every dot that
/// uses it is NaN rather than plausible. A block whose step would be too small
/// to invert (`max|x|` below about 4e-37) is stored as zeros.
pub fn quantize_acts_q8_0(x: &[f32], out: &mut [u8]) -> Option<usize> {
    quantize_acts_with(x, out, act_max_bits, act_round)
}

/// Scalar reference for [`quantize_acts_q8_0`].
pub fn quantize_acts_q8_0_scalar(x: &[f32], out: &mut [u8]) -> Option<usize> {
    quantize_acts_with(x, out, act_max_bits_scalar, act_round_scalar)
}

type ActIn = [f32; ACT_BLOCK];
type ActOut = [u8; ACT_BLOCK];

#[inline(always)]
fn quantize_acts_with(
    x: &[f32],
    out: &mut [u8],
    max_bits: impl Fn(&ActIn) -> u32,
    round: impl Fn(&ActIn, f32, &mut ActOut),
) -> Option<usize> {
    let bytes = acts_q8_0_bytes(x.len())?;
    let nb = x.len() / ACT_BLOCK;
    let (steps, qs) = out.get_mut(..bytes)?.split_at_mut(nb * 4);
    for ((x, step), q) in
        x.chunks_exact(ACT_BLOCK).zip(steps.chunks_exact_mut(4)).zip(qs.chunks_exact_mut(ACT_BLOCK))
    {
        let x: &ActIn = x.try_into().ok()?;
        let q: &mut ActOut = q.try_into().ok()?;
        let (d, inv) = act_step(max_bits(x));
        step.copy_from_slice(&d.to_le_bytes());
        if inv == 0.0 {
            q.fill(0);
        } else {
            round(x, inv, q);
        }
    }
    Some(bytes)
}

/// Step and its inverse for a block whose largest magnitude has these F32
/// bits. The inverse is 0 where the block is stored as zeros.
fn act_step(max_bits: u32) -> (f32, f32) {
    if max_bits >= 0x7F80_0000 {
        return (f32::NAN, 0.0);
    }
    let d = f32::from_bits(max_bits) / 127.0;
    let inv = 1.0 / d;
    if inv.is_finite() { (d, inv) } else { (0.0, 0.0) }
}

/// Largest magnitude, as F32 bits with the sign cleared. Compared as integers,
/// which orders finite values, infinity and NaN in that order.
fn act_max_bits_scalar(x: &ActIn) -> u32 {
    x.iter().fold(0, |m, v| m.max(v.to_bits() & 0x7FFF_FFFF))
}

/// `round(x * inv)`, ties away from zero. `|x * inv|` is at most 127 plus
/// rounding noise, so the cast never saturates.
fn act_round_scalar(x: &ActIn, inv: f32, q: &mut ActOut) {
    for (q, &v) in q.iter_mut().zip(x) {
        *q = libm::roundf(v * inv) as i8 as u8;
    }
}

#[cfg(not(target_arch = "aarch64"))]
use {act_max_bits_scalar as act_max_bits, act_round_scalar as act_round};

#[cfg(target_arch = "aarch64")]
fn act_max_bits(x: &ActIn) -> u32 {
    // SAFETY: `x` is 32 floats.
    unsafe { neon_act_max_bits(x.as_ptr()) }
}

#[cfg(target_arch = "aarch64")]
fn act_round(x: &ActIn, inv: f32, q: &mut ActOut) {
    // SAFETY: `x` is 32 floats and `q` 32 bytes.
    unsafe { neon_act_round(x.as_ptr(), inv, q.as_mut_ptr()) }
}

// ---------------------------------------------------------------------------
// Q5_0 and Q8_0 weights
// ---------------------------------------------------------------------------

/// Split a quantized activation row for `nb` blocks into steps and values.
fn split_acts(acts: &[u8], nb: usize) -> Option<(&[u8], &[u8])> {
    if acts.len() != nb.checked_mul(4 + ACT_BLOCK)? {
        return None;
    }
    Some(acts.split_at(nb * 4))
}

/// Blocks in a weight row of `block`-byte blocks; `None` for a partial block.
fn row_blocks(weights: &[u8], block: usize) -> Option<usize> {
    if weights.len() % block != 0 {
        return None;
    }
    Some(weights.len() / block)
}

/// Dot product of a Q5_0 weight row and activations from
/// [`quantize_acts_q8_0`]. `None` if the block counts differ.
#[cfg(target_arch = "aarch64")]
pub fn vec_dot_q5_0(weights: &[u8], acts: &[u8]) -> Option<f32> {
    let nb = row_blocks(weights, Q5_0_BLOCK_SIZE)?;
    split_acts(acts, nb)?;
    // SAFETY: the checks above give `nb` weight blocks and `nb * 36` bytes of
    // activations.
    Some(unsafe { neon_dot_q5_0(weights.as_ptr(), acts.as_ptr(), nb) })
}

/// Scalar reference for [`vec_dot_q5_0`].
pub fn vec_dot_q5_0_scalar(weights: &[u8], acts: &[u8]) -> Option<f32> {
    let nb = row_blocks(weights, Q5_0_BLOCK_SIZE)?;
    let (steps, q) = split_acts(acts, nb)?;
    Some(dot_blocks_scalar(weights, Q5_0_BLOCK_SIZE, steps, q, isum_q5_0))
}

/// Dot product of a Q8_0 weight row and activations from
/// [`quantize_acts_q8_0`]. `None` if the block counts differ.
#[cfg(target_arch = "aarch64")]
pub fn vec_dot_q8_0(weights: &[u8], acts: &[u8]) -> Option<f32> {
    let nb = row_blocks(weights, Q8_0_BLOCK_SIZE)?;
    split_acts(acts, nb)?;
    // SAFETY: the checks above give `nb` weight blocks and `nb * 36` bytes of
    // activations.
    Some(unsafe { neon_dot_q8_0(weights.as_ptr(), acts.as_ptr(), nb) })
}

// Elsewhere the references are the kernels.
#[cfg(not(target_arch = "aarch64"))]
pub use {
    vec_dot_q5_0_scalar as vec_dot_q5_0, vec_dot_q6_k_scalar as vec_dot_q6_k,
    vec_dot_q8_0_scalar as vec_dot_q8_0,
};

/// Scalar reference for [`vec_dot_q8_0`].
pub fn vec_dot_q8_0_scalar(weights: &[u8], acts: &[u8]) -> Option<f32> {
    let nb = row_blocks(weights, Q8_0_BLOCK_SIZE)?;
    let (steps, q) = split_acts(acts, nb)?;
    Some(dot_blocks_scalar(weights, Q8_0_BLOCK_SIZE, steps, q, isum_q8_0))
}

/// Integer dot of one Q5_0 block (layout in `quant.rs`): nibble `i` with bit
/// `i` of `qh` above it, minus 16.
fn isum_q5_0(block: &[u8], q: &[u8]) -> i32 {
    let qh = u32::from_le_bytes([block[2], block[3], block[4], block[5]]);
    let mut sum = 0i32;
    for i in 0..Q5_0_BLOCK_ELEMENTS {
        let byte = block[6 + i % 16];
        let nibble = if i < 16 { byte & 0x0F } else { byte >> 4 };
        let w = (nibble as i32 | (((qh >> i) & 1) as i32) << 4) - 16;
        sum += w * (q[i] as i8 as i32);
    }
    sum
}

/// Integer dot of one Q8_0 block.
fn isum_q8_0(block: &[u8], q: &[u8]) -> i32 {
    (0..Q8_0_BLOCK_ELEMENTS).map(|i| block[2 + i] as i8 as i32 * (q[i] as i8 as i32)).sum()
}

/// Sum over blocks of `isum * (d * step)`, where a block starts with its FP16
/// scale `d`. The order of additions is part of the definition: whole groups of
/// four blocks feed four running sums (block `b` goes to sum `b % 4`), the sums
/// are added as `(s0+s1) + (s2+s3)`, and the last `nb % 4` blocks are added to
/// that one by one.
fn dot_blocks_scalar(
    weights: &[u8],
    block_size: usize,
    steps: &[u8],
    q: &[u8],
    isum: impl Fn(&[u8], &[u8]) -> i32,
) -> f32 {
    let nb = weights.len() / block_size;
    let term = |b: usize| {
        let block = &weights[b * block_size..(b + 1) * block_size];
        let s = &steps[b * 4..b * 4 + 4];
        let step = f32::from_le_bytes([s[0], s[1], s[2], s[3]]);
        let d = f16_to_f32(u16::from_le_bytes([block[0], block[1]]));
        isum(block, &q[b * ACT_BLOCK..(b + 1) * ACT_BLOCK]) as f32 * (d * step)
    };
    let grouped = nb / 4 * 4;
    let mut s = [0.0f32; 4];
    for b in 0..grouped {
        s[b % 4] += term(b);
    }
    let mut total = (s[0] + s[1]) + (s[2] + s[3]);
    for b in grouped..nb {
        total += term(b);
    }
    total
}

// ---------------------------------------------------------------------------
// Q6_K weights
// ---------------------------------------------------------------------------

/// Dot product of a Q6_K weight row and F32 activations. `None` unless
/// `weights` is whole blocks covering exactly `x.len()` elements.
///
/// `x` must hold FP16 values, as every matmul's activations do: only then are
/// the products exact and the NEON result bit for bit that of the reference.
/// With other values the two may differ in rounding.
#[cfg(target_arch = "aarch64")]
pub fn vec_dot_q6_k(weights: &[u8], x: &[f32]) -> Option<f32> {
    let nb = row_blocks(weights, Q6_K_BLOCK_SIZE)?;
    if x.len() != nb.checked_mul(Q6_K_BLOCK_ELEMENTS)? {
        return None;
    }
    // SAFETY: `weights` is `nb` 210-byte blocks and `x` `nb * 256` floats.
    Some(unsafe { neon_dot_q6_k(weights.as_ptr(), x.as_ptr(), nb) })
}

/// Scalar reference for [`vec_dot_q6_k`].
pub fn vec_dot_q6_k_scalar(weights: &[u8], x: &[f32]) -> Option<f32> {
    let nb = row_blocks(weights, Q6_K_BLOCK_SIZE)?;
    if x.len() != nb.checked_mul(Q6_K_BLOCK_ELEMENTS)? {
        return None;
    }
    Some(dot_q6_k_scalar(weights, x))
}

/// Four running sums throughout, element `i` in sum `i % 4`. Per group of 16
/// elements (one scale): the four products of a sum are added pairwise, times
/// the scale; groups add up per block, times `d`; blocks add up per row; then
/// `(s0+s1) + (s2+s3)`. Layout of a block: see `quant.rs`.
fn dot_q6_k_scalar(weights: &[u8], x: &[f32]) -> f32 {
    let mut total = [0.0f32; 4];
    for (block, x) in weights.chunks_exact(Q6_K_BLOCK_SIZE).zip(x.chunks_exact(Q6_K_BLOCK_ELEMENTS)) {
        let d = f16_to_f32(u16::from_le_bytes([block[208], block[209]]));
        let mut acc = [0.0f32; 4];
        for g in 0..16 {
            let scale = block[192 + g] as i8 as f32;
            let p = |i: usize| q6_k_weight(block, g * 16 + i) as f32 * x[g * 16 + i];
            for (l, a) in acc.iter_mut().enumerate() {
                *a += ((p(l) + p(l + 4)) + (p(l + 8) + p(l + 12))) * scale;
            }
        }
        for (t, a) in total.iter_mut().zip(acc) {
            *t += a * d;
        }
    }
    (total[0] + total[1]) + (total[2] + total[3])
}

/// Weight `i` (0..256) of a Q6_K block, -32..=31. Each half of 128 weights has
/// 64 bytes of low nibbles (the first 64 weights in the low halves) and 32
/// bytes of 2-bit high parts (weight `32*s + l` at bits `2s` of byte `l`).
fn q6_k_weight(block: &[u8], i: usize) -> i32 {
    let (half, i) = (i / 128, i % 128);
    let byte = block[half * 64 + i % 64];
    let low = if i < 64 { byte & 0x0F } else { byte >> 4 };
    let high = (block[128 + half * 32 + i % 32] >> (2 * (i / 32))) & 3;
    (low | (high << 4)) as i32 - 32
}

// ---------------------------------------------------------------------------
// NEON
// ---------------------------------------------------------------------------

/// Bits of the largest magnitude of 32 floats.
///
/// # Safety
/// `x` must be readable for 32 elements.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_act_max_bits(x: *const f32) -> u32 {
    let out: u32;
    // SAFETY: the caller's contract bounds both loads.
    unsafe {
        core::arch::asm!(
            "ld1 {{v0.4s, v1.4s, v2.4s, v3.4s}}, [{x}], #64",
            "ld1 {{v4.4s, v5.4s, v6.4s, v7.4s}}, [{x}]",
            // Shift the sign out, compare as integers, shift back at the end.
            "shl v0.4s, v0.4s, #1",
            "shl v1.4s, v1.4s, #1",
            "shl v2.4s, v2.4s, #1",
            "shl v3.4s, v3.4s, #1",
            "shl v4.4s, v4.4s, #1",
            "shl v5.4s, v5.4s, #1",
            "shl v6.4s, v6.4s, #1",
            "shl v7.4s, v7.4s, #1",
            "umax v0.4s, v0.4s, v1.4s",
            "umax v2.4s, v2.4s, v3.4s",
            "umax v4.4s, v4.4s, v5.4s",
            "umax v6.4s, v6.4s, v7.4s",
            "umax v0.4s, v0.4s, v2.4s",
            "umax v4.4s, v4.4s, v6.4s",
            "umax v0.4s, v0.4s, v4.4s",
            "umaxv s0, v0.4s",
            "fmov {o:w}, s0",
            "lsr {o:w}, {o:w}, #1",
            x = inout(reg) x => _,
            o = out(reg) out,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _,
            out("v4") _, out("v5") _, out("v6") _, out("v7") _,
            options(nostack, readonly, preserves_flags),
        );
    }
    out
}

/// `round(x * inv)` for 32 floats, ties away from zero.
///
/// # Safety
/// `x` must be readable for 32 elements and `q` writable for 32 bytes.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_act_round(x: *const f32, inv: f32, q: *mut u8) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "ld1 {{v0.4s, v1.4s, v2.4s, v3.4s}}, [{x}], #64",
            "ld1 {{v4.4s, v5.4s, v6.4s, v7.4s}}, [{x}]",
            "fmul v0.4s, v0.4s, v16.s[0]",
            "fmul v1.4s, v1.4s, v16.s[0]",
            "fmul v2.4s, v2.4s, v16.s[0]",
            "fmul v3.4s, v3.4s, v16.s[0]",
            "fmul v4.4s, v4.4s, v16.s[0]",
            "fmul v5.4s, v5.4s, v16.s[0]",
            "fmul v6.4s, v6.4s, v16.s[0]",
            "fmul v7.4s, v7.4s, v16.s[0]",
            "fcvtas v0.4s, v0.4s",
            "fcvtas v1.4s, v1.4s",
            "fcvtas v2.4s, v2.4s",
            "fcvtas v3.4s, v3.4s",
            "fcvtas v4.4s, v4.4s",
            "fcvtas v5.4s, v5.4s",
            "fcvtas v6.4s, v6.4s",
            "fcvtas v7.4s, v7.4s",
            "sqxtn v0.4h, v0.4s",
            "sqxtn2 v0.8h, v1.4s",
            "sqxtn v2.4h, v2.4s",
            "sqxtn2 v2.8h, v3.4s",
            "sqxtn v4.4h, v4.4s",
            "sqxtn2 v4.8h, v5.4s",
            "sqxtn v6.4h, v6.4s",
            "sqxtn2 v6.8h, v7.4s",
            "sqxtn v0.8b, v0.8h",
            "sqxtn2 v0.16b, v2.8h",
            "sqxtn v1.8b, v4.8h",
            "sqxtn2 v1.16b, v6.8h",
            "st1 {{v0.16b, v1.16b}}, [{q}]",
            x = inout(reg) x => _,
            q = in(reg) q,
            in("v16") inv,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _,
            out("v4") _, out("v5") _, out("v6") _, out("v7") _,
            // Not preserves_flags: the arithmetic sets FPSR bits.
            options(nostack),
        );
    }
}

/// One Q5_0 block: header to `$hdr`, integer dot to the four lanes of `$acc`.
///
/// The header load covers `d`, `qh` and the first quant bytes. `qh` is
/// inverted and spread so that a byte is 0xFF where the weight's fifth bit is
/// clear; `sli #4` puts 0xF there above the nibble, which is the nibble minus
/// 16 as a signed byte, and 0 where the bit is set, which is the nibble itself
/// (16 + nibble - 16).
#[cfg(target_arch = "aarch64")]
macro_rules! q5_0_block {
    ($hdr:literal, $acc:literal) => {
        concat!(
            "ld1 {{", $hdr, ".16b}}, [{w}], {six}\n",
            "ld1 {{v21.16b}}, [{w}], #16\n",
            "ld1 {{v22.16b, v23.16b}}, [{q}], #32\n",
            "mvn v24.16b, ", $hdr, ".16b\n",
            "ushr v25.16b, v21.16b, #4\n",
            "tbl v26.16b, {{v24.16b}}, v29.16b\n",
            "tbl v27.16b, {{v24.16b}}, v30.16b\n",
            "movi ", $acc, ".4s, #0\n",
            "cmtst v26.16b, v26.16b, v31.16b\n",
            "cmtst v27.16b, v27.16b, v31.16b\n",
            "sli v21.16b, v26.16b, #4\n",
            "sli v25.16b, v27.16b, #4\n",
            "sdot ", $acc, ".4s, v21.16b, v22.16b\n",
            "sdot ", $acc, ".4s, v25.16b, v23.16b\n",
        )
    };
}

/// One Q8_0 block: header to `$hdr`, integer dot to the four lanes of `$acc`.
/// The header load covers `d` and the first 14 quants, all inside the block.
#[cfg(target_arch = "aarch64")]
macro_rules! q8_0_block {
    ($hdr:literal, $acc:literal) => {
        concat!(
            "ld1 {{", $hdr, ".16b}}, [{w}], {two}\n",
            "ld1 {{v21.16b, v22.16b}}, [{w}], #32\n",
            "ld1 {{v23.16b, v24.16b}}, [{q}], #32\n",
            "movi ", $acc, ".4s, #0\n",
            "sdot ", $acc, ".4s, v21.16b, v23.16b\n",
            "sdot ", $acc, ".4s, v22.16b, v24.16b\n",
        )
    };
}

/// The row loop of [`dot_blocks_scalar`] around a block macro: groups of four
/// blocks into `v28`, then the remaining blocks one by one into `s28`.
///
/// The steps are read 16 bytes at a time. For the last blocks that runs past
/// the steps into the activation bytes behind them, which are in bounds (32 per
/// block) and unused.
#[cfg(target_arch = "aarch64")]
macro_rules! dot_row_asm {
    ($block:ident) => {
        concat!(
            "movi v28.4s, #0\n",
            "cbz {groups}, 3f\n",
            "2:\n",
            $block!("v16", "v0"),
            $block!("v17", "v1"),
            $block!("v18", "v2"),
            $block!("v19", "v3"),
            // v0 = the four block sums, v16 = the four `d * step`.
            "addp v0.4s, v0.4s, v1.4s\n",
            "addp v2.4s, v2.4s, v3.4s\n",
            "zip1 v16.8h, v16.8h, v17.8h\n",
            "zip1 v18.8h, v18.8h, v19.8h\n",
            "addp v0.4s, v0.4s, v2.4s\n",
            "zip1 v16.4s, v16.4s, v18.4s\n",
            "ld1 {{v17.16b}}, [{s}], #16\n",
            "fcvtl v16.4s, v16.4h\n",
            "scvtf v0.4s, v0.4s\n",
            "fmul v16.4s, v16.4s, v17.4s\n",
            "subs {groups}, {groups}, #1\n",
            "fmul v0.4s, v0.4s, v16.4s\n",
            "fadd v28.4s, v28.4s, v0.4s\n",
            "b.ne 2b\n",
            "3:\n",
            "faddp v28.4s, v28.4s, v28.4s\n",
            "faddp s28, v28.2s\n",
            "cbz {tail}, 5f\n",
            "4:\n",
            $block!("v16", "v0"),
            "addv s0, v0.4s\n",
            "ld1 {{v17.16b}}, [{s}], {four}\n",
            "fcvt s16, h16\n",
            "scvtf s0, s0\n",
            "fmul s16, s16, s17\n",
            "subs {tail}, {tail}, #1\n",
            "fmul s0, s0, s16\n",
            "fadd s28, s28, s0\n",
            "b.ne 4b\n",
            "5:\n",
        )
    };
}

/// Shuffles for [`neon_dot_q5_0`]: bytes 2-3 and 4-5 of the header, eight
/// times each, then the bit each byte tests.
#[cfg(target_arch = "aarch64")]
static Q5_0_TABLES: [u8; 48] = [
    2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, //
    4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5, //
    1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128,
];

/// Row kernel for [`vec_dot_q5_0`].
///
/// # Safety
/// `w` must be readable for `nb * 22` bytes and `acts` for `nb * 36`
/// ([`acts_q8_0_bytes`]). Needs FEAT_DotProd, which every supported CPU has
/// (`runtime/.cargo/config.toml`).
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_dot_q5_0(w: *const u8, acts: *const u8, nb: usize) -> f32 {
    let out: f32;
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "ld1 {{v29.16b, v30.16b, v31.16b}}, [{tables}]",
            dot_row_asm!(q5_0_block),
            tables = in(reg) Q5_0_TABLES.as_ptr(),
            w = inout(reg) w => _,
            s = inout(reg) acts => _,
            q = inout(reg) acts.add(nb * 4) => _,
            groups = inout(reg) nb / 4 => _,
            tail = inout(reg) nb % 4 => _,
            six = in(reg) 6usize,
            four = in(reg) 4usize,
            out("v28") out,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _,
            out("v16") _, out("v17") _, out("v18") _, out("v19") _,
            out("v21") _, out("v22") _, out("v23") _, out("v24") _,
            out("v25") _, out("v26") _, out("v27") _, out("v29") _,
            out("v30") _, out("v31") _,
            options(nostack, readonly),
        );
    }
    out
}

/// Row kernel for [`vec_dot_q8_0`].
///
/// # Safety
/// As [`neon_dot_q5_0`], with `nb * 34` bytes at `w`.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_dot_q8_0(w: *const u8, acts: *const u8, nb: usize) -> f32 {
    let out: f32;
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            dot_row_asm!(q8_0_block),
            w = inout(reg) w => _,
            s = inout(reg) acts => _,
            q = inout(reg) acts.add(nb * 4) => _,
            groups = inout(reg) nb / 4 => _,
            tail = inout(reg) nb % 4 => _,
            two = in(reg) 2usize,
            four = in(reg) 4usize,
            out("v28") out,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _,
            out("v16") _, out("v17") _, out("v18") _, out("v19") _,
            out("v21") _, out("v22") _, out("v23") _, out("v24") _,
            options(nostack, readonly),
        );
    }
    out
}

/// Sixteen Q6_K weights, unsigned (0..=63) in `v20`, times 16 activations and
/// the scale in lane `$lane` of `$sc`, added to `v28`.
///
/// A two-register table lookup puts each weight into the low byte of a word
/// with 0x4B on top, which read as F32 is `2^23 + u`; subtracting `2^23 + 32`
/// leaves exactly `u - 32`. That is cheaper than widening and `scvtf`, which
/// has a quarter of the throughput of `fsub` on the Cortex-A76.
///
/// `fmla` gives the bits of a multiplication and an addition here: a weight has
/// at most 6 significant bits and an activation, widened from FP16, at most 11,
/// so their product is exact in F32.
#[cfg(target_arch = "aarch64")]
macro_rules! q6_k_group {
    ($sc:literal, $lane:literal) => {
        concat!(
            "ld1 {{v0.4s, v1.4s, v2.4s, v3.4s}}, [{x}], #64\n",
            "tbl v16.16b, {{v20.16b, v21.16b}}, v22.16b\n",
            "tbl v17.16b, {{v20.16b, v21.16b}}, v23.16b\n",
            "tbl v18.16b, {{v20.16b, v21.16b}}, v24.16b\n",
            "tbl v19.16b, {{v20.16b, v21.16b}}, v25.16b\n",
            "fsub v16.4s, v16.4s, v26.4s\n",
            "fsub v17.4s, v17.4s, v26.4s\n",
            "fsub v18.4s, v18.4s, v26.4s\n",
            "fsub v19.4s, v19.4s, v26.4s\n",
            "fmul v0.4s, v0.4s, v16.4s\n",
            "fmul v2.4s, v2.4s, v18.4s\n",
            "fmla v0.4s, v1.4s, v17.4s\n",
            "fmla v2.4s, v3.4s, v19.4s\n",
            "fadd v0.4s, v0.4s, v2.4s\n",
            "fmul v0.4s, v0.4s, ", $sc, ".s[", $lane, "]\n",
            "fadd v28.4s, v28.4s, v0.4s\n",
        )
    };
}

/// `v20` = the low nibbles of `$ql` with two bits of `$qh` (from bit `$shift`)
/// above them.
#[cfg(target_arch = "aarch64")]
macro_rules! q6_k_low {
    ($ql:literal, $qh:literal, 0) => {
        concat!(
            "and v31.16b, ", $qh, ".16b, v27.16b\n",
            "mov v20.16b, ", $ql, ".16b\n",
            "sli v20.16b, v31.16b, #4\n",
        )
    };
    ($ql:literal, $qh:literal, $shift:literal) => {
        concat!(
            "ushr v31.16b, ", $qh, ".16b, #", $shift, "\n",
            "mov v20.16b, ", $ql, ".16b\n",
            "and v31.16b, v31.16b, v27.16b\n",
            "sli v20.16b, v31.16b, #4\n",
        )
    };
}

/// As `q6_k_low` for the high nibbles.
#[cfg(target_arch = "aarch64")]
macro_rules! q6_k_high {
    ($ql:literal, $qh:literal, $shift:literal) => {
        concat!(
            "ushr v31.16b, ", $qh, ".16b, #", $shift, "\n",
            "ushr v20.16b, ", $ql, ".16b, #4\n",
            "and v31.16b, v31.16b, v27.16b\n",
            "sli v20.16b, v31.16b, #4\n",
        )
    };
}

/// One half (128 weights) of a Q6_K block; `$a` and `$b` hold its 8 scales.
#[cfg(target_arch = "aarch64")]
macro_rules! q6_k_half {
    ($a:literal, $b:literal) => {
        concat!(
            "ld1 {{v4.16b, v5.16b, v6.16b, v7.16b}}, [{ql}], #64\n",
            "ld1 {{v29.16b, v30.16b}}, [{qh}], #32\n",
            q6_k_low!("v4", "v29", 0),
            q6_k_group!($a, 0),
            q6_k_low!("v5", "v30", 0),
            q6_k_group!($a, 1),
            q6_k_low!("v6", "v29", 2),
            q6_k_group!($a, 2),
            q6_k_low!("v7", "v30", 2),
            q6_k_group!($a, 3),
            q6_k_high!("v4", "v29", 4),
            q6_k_group!($b, 0),
            q6_k_high!("v5", "v30", 4),
            q6_k_group!($b, 1),
            q6_k_high!("v6", "v29", 6),
            q6_k_group!($b, 2),
            q6_k_high!("v7", "v30", 6),
            q6_k_group!($b, 3),
        )
    };
}

/// Tables for [`neon_dot_q6_k`]: the second lookup register (0, then 0x4B),
/// then the four shuffles that build words `[u, 0, 0, 0x4B]`.
#[cfg(target_arch = "aarch64")]
static Q6_K_TABLES: [u8; 80] = [
    0, 0x4B, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, //
    0, 16, 16, 17, 1, 16, 16, 17, 2, 16, 16, 17, 3, 16, 16, 17, //
    4, 16, 16, 17, 5, 16, 16, 17, 6, 16, 16, 17, 7, 16, 16, 17, //
    8, 16, 16, 17, 9, 16, 16, 17, 10, 16, 16, 17, 11, 16, 16, 17, //
    12, 16, 16, 17, 13, 16, 16, 17, 14, 16, 16, 17, 15, 16, 16, 17,
];

/// Row kernel for [`vec_dot_q6_k`].
///
/// # Safety
/// `w` must be readable for `nb * 210` bytes and `x` for `nb * 256` elements.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_dot_q6_k(w: *const u8, x: *const f32, nb: usize) -> f32 {
    /// 2^23 + 32.
    const BIAS: u32 = 0x4B00_0020;
    let out: f32;
    // SAFETY: the caller's contract bounds every access; the last load of a
    // block covers its bytes 194..210.
    unsafe {
        core::arch::asm!(
            "ld1 {{v21.16b, v22.16b, v23.16b, v24.16b}}, [{t}], #64",
            "ld1 {{v25.16b}}, [{t}]",
            "dup v26.4s, {bias:w}",
            "movi v27.16b, #3",
            "movi v12.4s, #0",
            "cbz {n}, 3f",
            "2:",
            "add {qh}, {ql}, #128",
            "add {sc}, {ql}, #192",
            "movi v28.4s, #0",
            // The 16 signed scales as F32, in v8-v11.
            "ld1 {{v8.16b}}, [{sc}], {two}",
            "ld1 {{v13.16b}}, [{sc}]",
            "sshll2 v10.8h, v8.16b, #0",
            "sshll v8.8h, v8.8b, #0",
            "sshll2 v11.4s, v10.8h, #0",
            "sshll v10.4s, v10.4h, #0",
            "sshll2 v9.4s, v8.8h, #0",
            "sshll v8.4s, v8.4h, #0",
            "scvtf v8.4s, v8.4s",
            "scvtf v9.4s, v9.4s",
            "scvtf v10.4s, v10.4s",
            "scvtf v11.4s, v11.4s",
            q6_k_half!("v8", "v9"),
            q6_k_half!("v10", "v11"),
            // Bytes 194..210 of the block end with `d`.
            "fcvtl2 v13.4s, v13.8h",
            "add {ql}, {ql}, #82",
            "fmul v28.4s, v28.4s, v13.s[3]",
            "subs {n}, {n}, #1",
            "fadd v12.4s, v12.4s, v28.4s",
            "b.ne 2b",
            "3:",
            "faddp v12.4s, v12.4s, v12.4s",
            "faddp s12, v12.2s",
            t = inout(reg) Q6_K_TABLES.as_ptr() => _,
            bias = in(reg) BIAS,
            ql = inout(reg) w => _,
            qh = out(reg) _,
            sc = out(reg) _,
            x = inout(reg) x => _,
            n = inout(reg) nb => _,
            two = in(reg) 2usize,
            out("v12") out,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _,
            out("v4") _, out("v5") _, out("v6") _, out("v7") _,
            out("v8") _, out("v9") _, out("v10") _, out("v11") _,
            out("v13") _, out("v16") _, out("v17") _, out("v18") _,
            out("v19") _, out("v20") _, out("v21") _, out("v22") _,
            out("v23") _, out("v24") _, out("v25") _, out("v26") _,
            out("v27") _, out("v28") _, out("v29") _, out("v30") _,
            out("v31") _,
            options(nostack, readonly),
        );
    }
    out
}

// ---------------------------------------------------------------------------
// Boot-time self-test (aarch64: NEON against the scalar references)
// ---------------------------------------------------------------------------

/// FP16 scales a weight block can carry: ordinary, zero, subnormal, negative,
/// the largest, and from a damaged file infinity and NaN.
#[cfg(target_arch = "aarch64")]
const EDGE_D: [u16; 12] = [
    0x3C00, 0x0000, 0x8000, 0x0001, 0x83FF, 0x0400, 0xB123, 0x1234, 0x7BFF, 0xFBFF, 0x7C00, 0x7E00,
];

/// Fill a weight row: payload pattern by `kind` (random, or one byte
/// throughout, or a ramp over all 256 bytes), then each block's FP16 scale at
/// `d_at`, an edge value when `edge_d`.
#[cfg(target_arch = "aarch64")]
fn fill_weights(
    rng: &mut crate::inference::fp16::Lcg,
    row: &mut [u8],
    block: usize,
    d_at: usize,
    kind: usize,
    edge_d: bool,
) {
    const FILL: [u8; 6] = [0x00, 0xFF, 0x80, 0x7F, 0x0F, 0xF0];
    for (i, b) in row.iter_mut().enumerate() {
        *b = match kind % 8 {
            k @ 0..=5 => FILL[k],
            6 => i as u8,
            _ => rng.next() as u8,
        };
    }
    for (i, b) in row.chunks_exact_mut(block).enumerate() {
        let r = rng.next();
        let d = if edge_d {
            EDGE_D[(i + kind) % EDGE_D.len()]
        } else {
            // Sign, exponent 2^-9 to 2^-2, any mantissa.
            (r as u16 & 0x83FF) | (((6 + (r >> 20) % 8) as u16) << 10)
        };
        b[d_at..d_at + 2].copy_from_slice(&d.to_le_bytes());
    }
}

/// Activation patterns: random, zeros, random with zero blocks, plus and minus
/// the largest FP16, the smallest, exact rounding ties, one element per block,
/// F32 extremes, and (last two) infinity and NaN.
#[cfg(target_arch = "aarch64")]
const ACT_KINDS: usize = 11;

#[cfg(target_arch = "aarch64")]
fn fill_acts(rng: &mut crate::inference::fp16::Lcg, x: &mut [f32], kind: usize) {
    for (i, v) in x.iter_mut().enumerate() {
        let r = rng.next();
        let uniform = r as i32 as f32 / (1u32 << 28) as f32;
        let sign = if r & 1 == 0 { 1.0 } else { -1.0 };
        *v = match kind {
            0 => uniform,
            1 => 0.0,
            2 => if i / 32 % 2 == 0 { -0.0 } else { uniform },
            3 => sign * 65504.0,
            4 => sign * 5.960_464_5e-8,
            // max 127 makes the step 1, so k + 0.5 is an exact tie.
            5 => if i % 32 == 0 { 127.0 } else { sign * ((r >> 8) % 127) as f32 + sign * 0.5 },
            6 => if i % 32 == i / 32 % 32 { sign * 3.0 } else { 0.0 },
            7 => sign * 1.0e30,
            8 => sign * [1.0e-36, 1.0e-37, 1.0e-40, 1.0e-45][i / 32 % 4],
            9 => if i == 40 { f32::INFINITY } else { uniform },
            _ => if i == 7 { f32::NAN } else { uniform },
        };
    }
}

/// Q5_0, Q8_0, Q6_K and the activation quantizer against their scalar
/// references, bit for bit: row lengths of 1 to 48 blocks (576 and 1536
/// elements included), weight rows at offsets 0 to 3 in memory, every weight
/// and activation pattern above (for Q6_K rounded to FP16).
#[cfg(target_arch = "aarch64")]
pub fn quant_dot_neon_self_test() -> crate::inference::fp16::SelfTest {
    use crate::inference::fp16::{Lcg, SelfTest};
    use crate::slm::gguf::f32_to_f16;
    extern crate alloc;

    let mut t = SelfTest::default();
    let mut rng = Lcg(0x1544_0505);
    for (i, nb) in [1usize, 2, 3, 4, 5, 7, 8, 18, 18, 48].into_iter().enumerate() {
        let mut x = alloc::vec![0.0f32; nb * ACT_BLOCK];
        let bytes = nb * (4 + ACT_BLOCK);
        let (mut a, mut b) = (alloc::vec![0u8; bytes], alloc::vec![1u8; bytes]);
        for act in 0..ACT_KINDS {
            fill_acts(&mut rng, &mut x, act);
            t.eq(quantize_acts_q8_0(&x, &mut a) == Some(bytes));
            t.eq(quantize_acts_q8_0_scalar(&x, &mut b) == Some(bytes));
            t.eq(a == b);
            for kind in 0..16 {
                let off = (i + act + kind) % 4;
                let edge = kind >= 8;
                let mut w = alloc::vec![0u8; off + nb * Q5_0_BLOCK_SIZE];
                fill_weights(&mut rng, &mut w[off..], Q5_0_BLOCK_SIZE, 0, kind, edge);
                both(&mut t, vec_dot_q5_0(&w[off..], &a), vec_dot_q5_0_scalar(&w[off..], &a));
                let mut w = alloc::vec![0u8; off + nb * Q8_0_BLOCK_SIZE];
                fill_weights(&mut rng, &mut w[off..], Q8_0_BLOCK_SIZE, 0, kind, edge);
                both(&mut t, vec_dot_q8_0(&w[off..], &a), vec_dot_q8_0_scalar(&w[off..], &a));
            }
        }
    }
    for nb in [1usize, 2, 3, 6] {
        let mut x = alloc::vec![0.0f32; nb * Q6_K_BLOCK_ELEMENTS];
        for act in 0..ACT_KINDS {
            fill_acts(&mut rng, &mut x, act);
            for v in x.iter_mut() {
                *v = f16_to_f32(f32_to_f16(*v));
            }
            for kind in 0..16 {
                let off = (nb + act + kind) % 4;
                let mut w = alloc::vec![0u8; off + nb * Q6_K_BLOCK_SIZE];
                fill_weights(&mut rng, &mut w[off..], Q6_K_BLOCK_SIZE, 208, kind, kind >= 8);
                both(&mut t, vec_dot_q6_k(&w[off..], &x), vec_dot_q6_k_scalar(&w[off..], &x));
            }
        }
    }
    t
}

#[cfg(target_arch = "aarch64")]
fn both(t: &mut crate::inference::fp16::SelfTest, got: Option<f32>, want: Option<f32>) {
    match (got, want) {
        (Some(g), Some(w)) => t.f32(g, w),
        _ => t.eq(false),
    }
}

// ---------------------------------------------------------------------------
// Host tests
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    use crate::inference::fp16::Lcg;
    use crate::inference::quant::{dequantize_row_q5_0, dequantize_row_q6_k, dequantize_row_q8_0};
    use crate::slm::gguf::f32_to_f16;
    extern crate alloc;
    use alloc::vec;
    use alloc::vec::Vec;

    /// In -1.0..=1.0.
    fn uniform(rng: &mut Lcg) -> f32 {
        rng.next() as i32 as f32 / i32::MAX as f32
    }

    /// Random blocks with a plausible positive or negative FP16 scale.
    fn weights(rng: &mut Lcg, nb: usize, block: usize, d_at: usize) -> Vec<u8> {
        let mut w: Vec<u8> = (0..nb * block).map(|_| rng.next() as u8).collect();
        for b in w.chunks_exact_mut(block) {
            b[d_at..d_at + 2].copy_from_slice(&f32_to_f16(0.01 * uniform(rng)).to_le_bytes());
        }
        w
    }

    fn quantized(x: &[f32]) -> Vec<u8> {
        let mut a = vec![0u8; acts_q8_0_bytes(x.len()).unwrap()];
        assert_eq!(quantize_acts_q8_0(x, &mut a), Some(a.len()));
        a
    }

    #[test]
    fn act_scratch_fits_in_the_q8_k_scratch() {
        for nb in 1..400 {
            let cols = nb * ACT_BLOCK;
            assert!(acts_q8_0_bytes(cols).unwrap()
                <= crate::inference::quant::q8_k_byte_size(cols).unwrap());
        }
        assert_eq!(acts_q8_0_bytes(33), None);
    }

    #[test]
    fn acts_round_to_the_nearest_step_with_ties_away() {
        let mut x = [0.0f32; 64];
        x[..6].copy_from_slice(&[127.0, 0.5, -0.5, 1.5, 2.49, -126.5]);
        let a = quantized(&x);
        assert_eq!(f32::from_le_bytes(a[..4].try_into().unwrap()), 1.0);
        let q: Vec<i8> = a[8..14].iter().map(|&b| b as i8).collect();
        assert_eq!(q, [127, 1, -1, 2, 2, -127]);
        // The all-zero second block: step 0, values 0.
        assert!(a[4..8].iter().chain(&a[40..]).all(|&b| b == 0));
    }

    #[test]
    fn non_finite_acts_poison_the_dot() {
        let mut rng = Lcg(3);
        let w = weights(&mut rng, 2, Q8_0_BLOCK_SIZE, 0);
        for bad in [f32::INFINITY, f32::NEG_INFINITY, f32::NAN] {
            let mut x = [1.0f32; 64];
            x[40] = bad;
            assert!(vec_dot_q8_0(&w, &quantized(&x)).unwrap().is_nan());
        }
        // Too small to invert the step: stored as zeros.
        assert_eq!(vec_dot_q8_0(&w, &quantized(&[1.0e-40; 64])), Some(0.0));
    }

    /// Known answers, worked out by hand from the block layouts.
    #[test]
    fn known_blocks() {
        // Activations 1..=32 in steps of 32/127.
        let x: Vec<f32> = (1..=32).map(|i| i as f32).collect();
        let a = quantized(&x);
        let sum: f32 = a[4..].iter().map(|&b| b as i8 as f32).sum::<f32>() * (32.0 / 127.0);
        let mut q8 = [0u8; Q8_0_BLOCK_SIZE];
        q8[1] = 0x40; // d = 2
        q8[2..].fill(0x80); // -128
        assert!((vec_dot_q8_0(&q8, &a).unwrap() - -256.0 * sum).abs() < 0.1);
        let mut q5 = [0u8; Q5_0_BLOCK_SIZE];
        q5[1] = 0x3C; // d = 1; nibbles 0, high bits 0: every weight is -16
        assert!((vec_dot_q5_0(&q5, &a).unwrap() - -16.0 * sum).abs() < 0.01);
        // High bit and low nibble of element 31 alone: 16 + 15 - 16 = 15.
        q5[5] = 0x80;
        q5[21] = 0xF0;
        assert!((vec_dot_q5_0(&q5, &a).unwrap() - (-16.0 * (sum - 32.0) + 15.0 * 32.0)).abs() < 0.01);
        let mut q6 = [0u8; Q6_K_BLOCK_SIZE];
        q6[209] = 0x3C; // d = 1
        q6[192..208].fill(0xFF); // every scale -1, weights 0 - 32
        let x = [0.5f32; 256];
        assert_eq!(vec_dot_q6_k(&q6, &x), Some(32.0 * 128.0));
    }

    /// The integer path against an exact dot over the dequantized weights: off
    /// by at most `sum |w| * step / 2` (the activation rounding, the bound
    /// `golden.rs` uses for Q6_K through Q8_K) plus F32 noise on the terms.
    #[test]
    fn integer_dots_stay_within_the_activation_step_bound() {
        let mut rng = Lcg(1544);
        let mut used = 0.0f64;
        for (q5, block) in [(true, Q5_0_BLOCK_SIZE), (false, Q8_0_BLOCK_SIZE)] {
            for round in 0..400 {
                let nb = [1, 3, 18, 48][round % 4];
                let cols = nb * 32;
                let w = weights(&mut rng, nb, block, 0);
                let scale = [1.0f32, 40.0, 1e-4][round % 3];
                let x: Vec<f32> = (0..cols).map(|_| scale * uniform(&mut rng)).collect();
                let mut dq = vec![0.0f32; cols];
                if q5 {
                    dequantize_row_q5_0(&w, &mut dq).unwrap();
                } else {
                    dequantize_row_q8_0(&w, &mut dq).unwrap();
                }
                let (mut exact, mut bound, mut mag) = (0.0f64, 0.0f64, 0.0f64);
                for b in 0..nb {
                    let r = b * 32..(b + 1) * 32;
                    let max = x[r.clone()].iter().fold(0.0f32, |m, v| m.max(v.abs())) as f64;
                    for i in r {
                        exact += dq[i] as f64 * x[i] as f64;
                        bound += (dq[i] as f64).abs() * 0.5 * max / 127.0;
                        mag += (dq[i] as f64 * x[i] as f64).abs();
                    }
                }
                let a = quantized(&x);
                let got = if q5 { vec_dot_q5_0(&w, &a) } else { vec_dot_q8_0(&w, &a) }.unwrap() as f64;
                let tol = bound + 2e-6 * mag;
                assert!((got - exact).abs() <= tol, "{got} vs {exact}, tolerance {tol}");
                used = used.max((got - exact).abs() / tol);
            }
        }
        // The bound is the worst case of every rounding going the same way.
        assert!(used > 0.0 && used < 1.0, "{used}");
    }

    /// Q6_K quantizes nothing, so only F32 rounding separates it from an exact
    /// dot over the dequantized weights.
    #[test]
    fn q6_k_dot_is_an_f32_dot_over_the_dequantized_row() {
        let mut rng = Lcg(66);
        for round in 0..200 {
            let nb = 1 + round % 6;
            let cols = nb * 256;
            let w = weights(&mut rng, nb, Q6_K_BLOCK_SIZE, 208);
            let x: Vec<f32> = (0..cols).map(|_| uniform(&mut rng)).collect();
            let mut dq = vec![0.0f32; cols];
            dequantize_row_q6_k(&w, &mut dq).unwrap();
            let exact: f64 = dq.iter().zip(&x).map(|(&w, &x)| w as f64 * x as f64).sum();
            let mag: f64 = dq.iter().zip(&x).map(|(&w, &x)| (w as f64 * x as f64).abs()).sum();
            let got = vec_dot_q6_k(&w, &x).unwrap() as f64;
            assert!((got - exact).abs() <= 1e-6 * mag, "{got} vs {exact}");
        }
    }

    #[test]
    fn shape_mismatches_are_rejected() {
        let a = quantized(&[1.0; 64]);
        for (f, block) in [
            (vec_dot_q5_0 as fn(&[u8], &[u8]) -> Option<f32>, Q5_0_BLOCK_SIZE),
            (vec_dot_q5_0_scalar, Q5_0_BLOCK_SIZE),
            (vec_dot_q8_0, Q8_0_BLOCK_SIZE),
            (vec_dot_q8_0_scalar, Q8_0_BLOCK_SIZE),
        ] {
            assert!(f(&vec![0; 2 * block], &a).is_some());
            assert!(f(&vec![0; 2 * block - 1], &a).is_none(), "partial block");
            assert!(f(&vec![0; 3 * block], &a).is_none(), "more weights than activations");
            assert!(f(&vec![0; block], &a).is_none(), "fewer weights than activations");
            assert!(f(&vec![0; 2 * block], &a[1..]).is_none(), "short activations");
        }
        for f in [vec_dot_q6_k as fn(&[u8], &[f32]) -> Option<f32>, vec_dot_q6_k_scalar] {
            assert!(f(&[0; Q6_K_BLOCK_SIZE], &[0.0; 256]).is_some());
            assert!(f(&[0; Q6_K_BLOCK_SIZE], &[0.0; 255]).is_none());
            assert!(f(&[0; Q6_K_BLOCK_SIZE - 1], &[0.0; 256]).is_none());
        }
        assert!(quantize_acts_q8_0(&[0.0; 33], &mut [0; 99]).is_none());
        assert!(quantize_acts_q8_0(&[0.0; 32], &mut [0; 35]).is_none());
    }
}
