//! Element-wise kernels of the SLM decoder that are not dot products (#1633):
//! `exp`, SwiGLU's activation, the attention softmax, RMSNorm, the residual
//! add and RoPE.
//!
//! As in [`crate::inference::fp16`], each kernel has a scalar reference
//! (`*_scalar`) that defines the result and runs on every other architecture,
//! and on aarch64 one asm loop that gives the same bits. `vec_ops_neon_self_test`
//! compares them at boot. Elements left over after the last whole vector go
//! through the reference.
//!
//! # `exp`
//!
//! [`exp_scalar`] is the definition; `libm::expf` is no longer used by these
//! ops. `x = n ln 2 + r` with `|r| <= ln 2 / 2`, `ln 2` split in two so that
//! `n * LN2_HI` is exact, then a degree 7 polynomial with Cephes' `expf`
//! coefficients, then `n` added to the exponent field. No step is fused, so
//! NEON and x86-64 agree. Against `libm::expf` (host test
//! `exp_is_close_to_libm`):
//!
//! - at most 1 ULP wherever the result is a normal number (every F32 checked by
//!   `exp_is_close_to_libm_for_every_input`, run by hand);
//! - 0 where the true result is subnormal or smaller (`x` below -87.33654), so
//!   off by less than 2^-126;
//! - infinity from the same input on, and NaN for NaN.

#![cfg(feature = "slm")]

use crate::inference::fp16::reduce_lanes;
use crate::inference::mathf::sqrtf;
use crate::slm::gguf::{f16_to_f32, f32_to_f16};

// ---------------------------------------------------------------------------
// exp
// ---------------------------------------------------------------------------

const LOG2_E: f32 = core::f32::consts::LOG2_E;
/// 1.5 * 2^23: adding it rounds to an integer, left in the low mantissa bits.
const ROUND: f32 = 12_582_912.0;
/// `ln 2` in 9 significant bits, and the rest.
const LN2_HI: f32 = 0.693_359_375;
const LN2_LO: f32 = -2.121_944_4e-4;
/// Polynomial, highest power first: `exp(r) = 1 + r + r^2 * P(r)`.
const P: [f32; 6] =
    [1.987_569_1e-4, 1.398_199_9e-3, 8.333_346e-3, 4.166_579_6e-2, 1.666_666_5e-1, 0.5];
/// Largest input with a finite result, and smallest with a normal one.
const EXP_HI: f32 = f32::from_bits(0x42B1_7217);
const EXP_LO: f32 = f32::from_bits(0xC2AE_AC4F);

/// `e^x`, the reference for the NEON kernels. Error bound: module header.
pub fn exp_scalar(x: f32) -> f32 {
    if x.is_nan() {
        return x;
    }
    if x > EXP_HI {
        return f32::INFINITY;
    }
    if x < EXP_LO {
        return 0.0;
    }
    let t = x * LOG2_E + ROUND;
    let n = t - ROUND;
    let r = (x - n * LN2_HI) - n * LN2_LO;
    let mut p = r * P[0];
    for c in &P[1..5] {
        p = (p + c) * r;
    }
    p += P[5];
    let y = (p * (r * r) + r) + 1.0;
    // The low bits of `t` are `n`; everything above falls out of the shift.
    f32::from_bits(y.to_bits().wrapping_add(t.to_bits() << 23))
}

// ---------------------------------------------------------------------------
// SwiGLU
// ---------------------------------------------------------------------------

/// `gate[i] = silu(gate[i]) * up[i]` with `silu(x) = x / (1 + exp(-x))`
/// rounded to FP16 before the product. `None` unless the lengths match.
pub fn silu_mul(gate: &mut [u16], up: &[u16]) -> Option<()> {
    if gate.len() != up.len() {
        return None;
    }
    #[cfg(not(target_arch = "aarch64"))]
    let done = 0;
    #[cfg(target_arch = "aarch64")]
    let done = {
        let groups = gate.len() / 8;
        if groups > 0 {
            // SAFETY: both slices hold at least `groups * 8` elements.
            unsafe { neon_silu_mul(gate.as_mut_ptr(), up.as_ptr(), groups) };
        }
        groups * 8
    };
    silu_mul_scalar(&mut gate[done..], &up[done..])
}

/// Scalar reference for [`silu_mul`].
pub fn silu_mul_scalar(gate: &mut [u16], up: &[u16]) -> Option<()> {
    if gate.len() != up.len() {
        return None;
    }
    for (g, &u) in gate.iter_mut().zip(up) {
        *g = f32_to_f16(f16_to_f32(silu_f16(*g)) * f16_to_f32(u));
    }
    Some(())
}

/// SiLU of one FP16 value, rounded to FP16.
pub fn silu_f16(x: u16) -> u16 {
    let x = f16_to_f32(x);
    f32_to_f16(x / (1.0 + exp_scalar(-x)))
}

// ---------------------------------------------------------------------------
// Softmax
// ---------------------------------------------------------------------------

/// `x = softmax(x * scale)` in place.
///
/// The maximum is subtracted first. The exponentials are added in four running
/// sums, element `i` in sum `i % 4`, then `(s0+s1) + (s2+s3)`. If that sum is
/// not positive (NaN), the exponentials are multiplied by 0 instead.
pub fn softmax(x: &mut [f32], scale: f32) {
    let max = scale_max(x, scale);
    let sum = exp_sum(x, max);
    scale_max(x, if sum > 0.0 { 1.0 / sum } else { 0.0 });
}

/// Scalar reference for [`softmax`].
pub fn softmax_scalar(x: &mut [f32], scale: f32) {
    let max = scale_max_from(x, scale, [f32::NEG_INFINITY; 4]);
    let sum = exp_sum_from(x, max, [0.0; 4]);
    scale_max_from(x, if sum > 0.0 { 1.0 / sum } else { 0.0 }, [f32::NEG_INFINITY; 4]);
}

/// `x[i] *= s`; returns the largest product, NaN ignored.
#[cfg(target_arch = "aarch64")]
fn scale_max(x: &mut [f32], s: f32) -> f32 {
    let mut lanes = [f32::NEG_INFINITY; 4];
    let groups = x.len() / 4;
    if groups > 0 {
        // SAFETY: `x` holds at least `groups * 4` elements, `lanes` 4.
        unsafe { neon_scale_max(x.as_mut_ptr(), s, lanes.as_mut_ptr(), groups) };
    }
    scale_max_from(&mut x[groups * 4..], s, lanes)
}

#[cfg(not(target_arch = "aarch64"))]
fn scale_max(x: &mut [f32], s: f32) -> f32 {
    scale_max_from(x, s, [f32::NEG_INFINITY; 4])
}

/// Finish [`scale_max`] from its running maxima. `x` starts at an index that
/// is a multiple of 4.
fn scale_max_from(x: &mut [f32], s: f32, mut m: [f32; 4]) -> f32 {
    for (i, v) in x.iter_mut().enumerate() {
        *v *= s;
        if *v > m[i % 4] {
            m[i % 4] = *v;
        }
    }
    m.iter().fold(f32::NEG_INFINITY, |a, &b| if b > a { b } else { a })
}

/// `x[i] = exp(x[i] - max)`; returns the sum.
#[cfg(target_arch = "aarch64")]
fn exp_sum(x: &mut [f32], max: f32) -> f32 {
    let mut lanes = [0.0f32; 4];
    let groups = x.len() / 4;
    if groups > 0 {
        // SAFETY: `x` holds at least `groups * 4` elements, `lanes` 4.
        unsafe { neon_exp_sum(x.as_mut_ptr(), max, lanes.as_mut_ptr(), groups) };
    }
    exp_sum_from(&mut x[groups * 4..], max, lanes)
}

#[cfg(not(target_arch = "aarch64"))]
fn exp_sum(x: &mut [f32], max: f32) -> f32 {
    exp_sum_from(x, max, [0.0; 4])
}

/// Finish [`exp_sum`] from its running sums, as [`scale_max_from`].
fn exp_sum_from(x: &mut [f32], max: f32, mut s: [f32; 4]) -> f32 {
    for (i, v) in x.iter_mut().enumerate() {
        *v = exp_scalar(*v - max);
        s[i % 4] += *v;
    }
    (s[0] + s[1]) + (s[2] + s[3])
}

// ---------------------------------------------------------------------------
// RMSNorm and the residual add
// ---------------------------------------------------------------------------

/// `out[i] = (x[i] / sqrt(mean(x^2) + eps)) * gamma[i]`, FP16 in and out.
/// `None` unless the lengths match and are not 0.
///
/// The squares are added in eight running sums, as in
/// [`crate::inference::fp16::dot_f32_f16`].
pub fn rmsnorm(x: &[u16], gamma: &[u16], eps: f32, out: &mut [u16]) -> Option<()> {
    if x.is_empty() || gamma.len() != x.len() || out.len() != x.len() {
        return None;
    }
    #[cfg(not(target_arch = "aarch64"))]
    let (done, lanes) = (0, [0.0f32; 8]);
    #[cfg(target_arch = "aarch64")]
    let (done, lanes) = {
        let mut lanes = [0.0f32; 8];
        let groups = x.len() / 8;
        if groups > 0 {
            // SAFETY: `x` holds at least `groups * 8` elements, `lanes` 8.
            unsafe { neon_f16_sum_sq(x.as_ptr(), lanes.as_mut_ptr(), groups) };
        }
        (groups * 8, lanes)
    };
    let inv = rms_inv(&x[done..], lanes, x.len(), eps);
    #[cfg(target_arch = "aarch64")]
    if done > 0 {
        // SAFETY: all three slices hold at least `done` elements.
        unsafe {
            neon_norm_scale(x.as_ptr(), gamma.as_ptr(), inv, out.as_mut_ptr(), done / 8);
        }
    }
    norm_scale_scalar(&x[done..], &gamma[done..], inv, &mut out[done..]);
    Some(())
}

/// Scalar reference for [`rmsnorm`].
pub fn rmsnorm_scalar(x: &[u16], gamma: &[u16], eps: f32, out: &mut [u16]) -> Option<()> {
    if x.is_empty() || gamma.len() != x.len() || out.len() != x.len() {
        return None;
    }
    norm_scale_scalar(x, gamma, rms_inv(x, [0.0; 8], x.len(), eps), out);
    Some(())
}

/// `1 / sqrt(mean + eps)` for a sum of squares that `lanes` holds up to where
/// `rest` starts (a multiple of 8).
fn rms_inv(rest: &[u16], mut lanes: [f32; 8], n: usize, eps: f32) -> f32 {
    for (i, &v) in rest.iter().enumerate() {
        let v = f16_to_f32(v);
        lanes[i % 8] += v * v;
    }
    1.0 / sqrtf(reduce_lanes(lanes) / n as f32 + eps)
}

fn norm_scale_scalar(x: &[u16], gamma: &[u16], inv: f32, out: &mut [u16]) {
    for ((o, &x), &g) in out.iter_mut().zip(x).zip(gamma) {
        *o = f32_to_f16(f16_to_f32(x) * inv * f16_to_f32(g));
    }
}

/// `out[i] = a[i] + b[i]`, FP16 plus F32 rounded to FP16. `None` unless the
/// lengths match.
pub fn add_f16_f32(a: &[u16], b: &[f32], out: &mut [u16]) -> Option<()> {
    if a.len() != b.len() || a.len() != out.len() {
        return None;
    }
    #[cfg(not(target_arch = "aarch64"))]
    let done = 0;
    #[cfg(target_arch = "aarch64")]
    let done = {
        let groups = a.len() / 8;
        if groups > 0 {
            // SAFETY: all three slices hold at least `groups * 8` elements.
            unsafe { neon_add_f16_f32(a.as_ptr(), b.as_ptr(), out.as_mut_ptr(), groups) };
        }
        groups * 8
    };
    add_f16_f32_scalar(&a[done..], &b[done..], &mut out[done..])
}

/// Scalar reference for [`add_f16_f32`].
pub fn add_f16_f32_scalar(a: &[u16], b: &[f32], out: &mut [u16]) -> Option<()> {
    if a.len() != b.len() || a.len() != out.len() {
        return None;
    }
    for ((o, &a), &b) in out.iter_mut().zip(a).zip(b) {
        *o = f32_to_f16(f16_to_f32(a) + b);
    }
    Some(())
}

// ---------------------------------------------------------------------------
// RoPE
// ---------------------------------------------------------------------------

/// Rotate the pairs `(v[2i], v[2i+1])` by the angles whose cosine and sine are
/// `cos_sin[2i]` and `cos_sin[2i+1]`. `None` unless the lengths match and are
/// even.
pub fn rope_interleaved(cos_sin: &[f32], v: &mut [u16]) -> Option<()> {
    if cos_sin.len() != v.len() || v.len() % 2 != 0 {
        return None;
    }
    #[cfg(not(target_arch = "aarch64"))]
    let done = 0;
    #[cfg(target_arch = "aarch64")]
    let done = {
        let groups = v.len() / 16;
        if groups > 0 {
            // SAFETY: both slices hold at least `groups * 16` elements.
            unsafe { neon_rope_interleaved(cos_sin.as_ptr(), v.as_mut_ptr(), groups) };
        }
        groups * 16
    };
    rope_interleaved_scalar(&cos_sin[done..], &mut v[done..])
}

/// Scalar reference for [`rope_interleaved`].
pub fn rope_interleaved_scalar(cos_sin: &[f32], v: &mut [u16]) -> Option<()> {
    if cos_sin.len() != v.len() || v.len() % 2 != 0 {
        return None;
    }
    for (p, cs) in v.chunks_exact_mut(2).zip(cos_sin.chunks_exact(2)) {
        (p[0], p[1]) = rotate(p[0], p[1], cs[0], cs[1]);
    }
    Some(())
}

/// As [`rope_interleaved`] for the pairs `(a[i], b[i])`. `None` unless `a` and
/// `b` have the same length and `cos_sin` twice that.
pub fn rope_split(cos_sin: &[f32], a: &mut [u16], b: &mut [u16]) -> Option<()> {
    if a.len() != b.len() || a.len().checked_mul(2) != Some(cos_sin.len()) {
        return None;
    }
    #[cfg(not(target_arch = "aarch64"))]
    let done = 0;
    #[cfg(target_arch = "aarch64")]
    let done = {
        let groups = a.len() / 8;
        if groups > 0 {
            // SAFETY: `a` and `b` hold at least `groups * 8` elements and
            // `cos_sin` twice as many; `a` and `b` are distinct slices.
            unsafe { neon_rope_split(cos_sin.as_ptr(), a.as_mut_ptr(), b.as_mut_ptr(), groups) };
        }
        groups * 8
    };
    rope_split_scalar(&cos_sin[2 * done..], &mut a[done..], &mut b[done..])
}

/// Scalar reference for [`rope_split`].
pub fn rope_split_scalar(cos_sin: &[f32], a: &mut [u16], b: &mut [u16]) -> Option<()> {
    if a.len() != b.len() || a.len().checked_mul(2) != Some(cos_sin.len()) {
        return None;
    }
    for ((a, b), cs) in a.iter_mut().zip(b).zip(cos_sin.chunks_exact(2)) {
        (*a, *b) = rotate(*a, *b, cs[0], cs[1]);
    }
    Some(())
}

fn rotate(a: u16, b: u16, c: f32, s: f32) -> (u16, u16) {
    let (a, b) = (f16_to_f32(a), f16_to_f32(b));
    (f32_to_f16(a * c - b * s), f32_to_f16(a * s + b * c))
}

// ---------------------------------------------------------------------------
// NEON
// ---------------------------------------------------------------------------

/// Constants of `exp_setup!`, in the order it unpacks them.
#[cfg(target_arch = "aarch64")]
static EXP_TABLE: [f32; 16] = [
    LOG2_E, LN2_HI, LN2_LO, P[0], //
    ROUND, P[1], P[2], P[3], //
    P[4], P[5], 1.0, EXP_HI, //
    EXP_LO, f32::INFINITY, 0.0, 0.0,
];

/// Load the constants of `exp_asm!` from `{t}` into v21-v31.
#[cfg(target_arch = "aarch64")]
macro_rules! exp_setup {
    () => {
        concat!(
            "ld1 {{v16.4s, v17.4s, v18.4s, v19.4s}}, [{t}]\n",
            "mov v24.16b, v16.16b\n",
            "dup v25.4s, v17.s[0]\n",
            "dup v26.4s, v17.s[1]\n",
            "dup v27.4s, v17.s[2]\n",
            "dup v28.4s, v17.s[3]\n",
            "dup v29.4s, v18.s[0]\n",
            "dup v30.4s, v18.s[1]\n",
            "dup v31.4s, v18.s[2]\n",
            "dup v22.4s, v18.s[3]\n",
            "dup v23.4s, v19.s[0]\n",
            "dup v21.4s, v19.s[1]\n",
        )
    };
}

/// `$y = exp($x)`, step by step as [`exp_scalar`]; `$x` is kept. The range
/// checks replace the result at the end. Uses v16-v20.
#[cfg(target_arch = "aarch64")]
macro_rules! exp_asm {
    ($x:literal, $y:literal) => {
        concat!(
            "fmul v16.4s, ", $x, ".4s, v24.s[0]\n",
            "fadd v16.4s, v16.4s, v25.4s\n",
            "fsub v17.4s, v16.4s, v25.4s\n",
            "fmul v18.4s, v17.4s, v24.s[1]\n",
            "fmul v19.4s, v17.4s, v24.s[2]\n",
            "fsub v18.4s, ", $x, ".4s, v18.4s\n",
            "fsub v18.4s, v18.4s, v19.4s\n",
            "fmul v17.4s, v18.4s, v24.s[3]\n",
            "fadd v17.4s, v17.4s, v26.4s\n",
            "fmul v17.4s, v17.4s, v18.4s\n",
            "fadd v17.4s, v17.4s, v27.4s\n",
            "fmul v17.4s, v17.4s, v18.4s\n",
            "fadd v17.4s, v17.4s, v28.4s\n",
            "fmul v17.4s, v17.4s, v18.4s\n",
            "fadd v17.4s, v17.4s, v29.4s\n",
            "fmul v17.4s, v17.4s, v18.4s\n",
            "fmul v19.4s, v18.4s, v18.4s\n",
            "fadd v17.4s, v17.4s, v30.4s\n",
            "fmul v17.4s, v17.4s, v19.4s\n",
            "fadd v17.4s, v17.4s, v18.4s\n",
            "fadd v17.4s, v17.4s, v31.4s\n",
            "shl v16.4s, v16.4s, #23\n",
            "add ", $y, ".4s, v17.4s, v16.4s\n",
            "fcmgt v18.4s, ", $x, ".4s, v22.4s\n",
            "fcmgt v19.4s, v23.4s, ", $x, ".4s\n",
            "fcmeq v20.4s, ", $x, ".4s, ", $x, ".4s\n",
            "bit ", $y, ".16b, v21.16b, v18.16b\n",
            "bic ", $y, ".16b, ", $y, ".16b, v19.16b\n",
            "bif ", $y, ".16b, ", $x, ".16b, v20.16b\n",
        )
    };
}

/// [`silu_mul`] over `groups * 8` elements.
///
/// # Safety
/// `gate` must be readable and writable and `up` readable for `groups * 8`
/// elements, with `groups > 0`.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_silu_mul(gate: *mut u16, up: *const u16, groups: usize) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            exp_setup!(),
            "2:",
            "ld1 {{v0.8h}}, [{g}]",
            "ld1 {{v1.8h}}, [{u}], #16",
            "subs {n}, {n}, #1",
            "fcvtl v2.4s, v0.4h",
            "fcvtl2 v3.4s, v0.8h",
            "fneg v4.4s, v2.4s",
            "fneg v5.4s, v3.4s",
            exp_asm!("v4", "v6"),
            exp_asm!("v5", "v7"),
            "fadd v6.4s, v6.4s, v31.4s",
            "fadd v7.4s, v7.4s, v31.4s",
            "fdiv v2.4s, v2.4s, v6.4s",
            "fdiv v3.4s, v3.4s, v7.4s",
            // Round to FP16 and widen again, then the product.
            "fcvtn v0.4h, v2.4s",
            "fcvtn2 v0.8h, v3.4s",
            "fcvtl v4.4s, v1.4h",
            "fcvtl2 v5.4s, v1.8h",
            "fcvtl v2.4s, v0.4h",
            "fcvtl2 v3.4s, v0.8h",
            "fmul v2.4s, v2.4s, v4.4s",
            "fmul v3.4s, v3.4s, v5.4s",
            "fcvtn v0.4h, v2.4s",
            "fcvtn2 v0.8h, v3.4s",
            "st1 {{v0.8h}}, [{g}], #16",
            "b.ne 2b",
            t = in(reg) EXP_TABLE.as_ptr(),
            g = inout(reg) gate => _,
            u = inout(reg) up => _,
            n = inout(reg) groups => _,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _,
            out("v4") _, out("v5") _, out("v6") _, out("v7") _,
            out("v16") _, out("v17") _, out("v18") _, out("v19") _,
            out("v20") _, out("v21") _, out("v22") _, out("v23") _,
            out("v24") _, out("v25") _, out("v26") _, out("v27") _,
            out("v28") _, out("v29") _, out("v30") _, out("v31") _,
            options(nostack),
        );
    }
}

/// The running sums of [`exp_sum`] over `groups * 4` elements.
///
/// # Safety
/// `x` must be readable and writable for `groups * 4` elements and `lanes`
/// writable for 4, with `groups > 0`.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_exp_sum(x: *mut f32, max: f32, lanes: *mut f32, groups: usize) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            exp_setup!(),
            "dup v1.4s, v1.s[0]",
            "movi v2.4s, #0",
            "2:",
            "ld1 {{v0.4s}}, [{x}]",
            "subs {n}, {n}, #1",
            "fsub v0.4s, v0.4s, v1.4s",
            exp_asm!("v0", "v3"),
            "st1 {{v3.4s}}, [{x}], #16",
            "fadd v2.4s, v2.4s, v3.4s",
            "b.ne 2b",
            "st1 {{v2.4s}}, [{l}]",
            t = in(reg) EXP_TABLE.as_ptr(),
            x = inout(reg) x => _,
            n = inout(reg) groups => _,
            l = in(reg) lanes,
            inout("v1") max => _,
            out("v0") _, out("v2") _, out("v3") _,
            out("v16") _, out("v17") _, out("v18") _, out("v19") _,
            out("v20") _, out("v21") _, out("v22") _, out("v23") _,
            out("v24") _, out("v25") _, out("v26") _, out("v27") _,
            out("v28") _, out("v29") _, out("v30") _, out("v31") _,
            options(nostack),
        );
    }
}

/// The running maxima of [`scale_max`] over `groups * 4` elements. Compare and
/// select, not `fmax`, so that NaN and signed zeros go as in the reference.
///
/// # Safety
/// As [`neon_exp_sum`].
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_scale_max(x: *mut f32, s: f32, lanes: *mut f32, groups: usize) {
    const NEG_INF: u32 = 0xFF80_0000;
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "dup v2.4s, {inf:w}",
            "2:",
            "ld1 {{v0.4s}}, [{x}]",
            "subs {n}, {n}, #1",
            "fmul v0.4s, v0.4s, v1.s[0]",
            "fcmgt v3.4s, v0.4s, v2.4s",
            "st1 {{v0.4s}}, [{x}], #16",
            "bit v2.16b, v0.16b, v3.16b",
            "b.ne 2b",
            "st1 {{v2.4s}}, [{l}]",
            inf = in(reg) NEG_INF,
            x = inout(reg) x => _,
            n = inout(reg) groups => _,
            l = in(reg) lanes,
            in("v1") s,
            out("v0") _, out("v2") _, out("v3") _,
            options(nostack),
        );
    }
}

/// Eight running sums of squares over `groups * 8` elements.
///
/// `fmla` gives the bits of a multiplication and an addition here: the product
/// of two FP16 values has at most 22 significant bits, so it is exact in F32.
///
/// # Safety
/// `x` must be readable for `groups * 8` elements and `lanes` writable for 8,
/// with `groups > 0`.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_f16_sum_sq(x: *const u16, lanes: *mut f32, groups: usize) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "movi v3.4s, #0",
            "movi v4.4s, #0",
            "2:",
            "ld1 {{v0.8h}}, [{x}], #16",
            "subs {n}, {n}, #1",
            "fcvtl v1.4s, v0.4h",
            "fcvtl2 v2.4s, v0.8h",
            "fmla v3.4s, v1.4s, v1.4s",
            "fmla v4.4s, v2.4s, v2.4s",
            "b.ne 2b",
            "st1 {{v3.4s, v4.4s}}, [{l}]",
            x = inout(reg) x => _,
            n = inout(reg) groups => _,
            l = in(reg) lanes,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _, out("v4") _,
            options(nostack),
        );
    }
}

/// `out[i] = (x[i] * inv) * gamma[i]` over `groups * 8` elements.
///
/// # Safety
/// `x` and `gamma` must be readable and `out` writable for `groups * 8`
/// elements, with `groups > 0`.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_norm_scale(
    x: *const u16,
    gamma: *const u16,
    inv: f32,
    out: *mut u16,
    groups: usize,
) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "2:",
            "ld1 {{v0.8h}}, [{x}], #16",
            "ld1 {{v1.8h}}, [{g}], #16",
            "subs {n}, {n}, #1",
            "fcvtl v2.4s, v0.4h",
            "fcvtl2 v3.4s, v0.8h",
            "fcvtl v4.4s, v1.4h",
            "fcvtl2 v5.4s, v1.8h",
            "fmul v2.4s, v2.4s, v6.s[0]",
            "fmul v3.4s, v3.4s, v6.s[0]",
            "fmul v2.4s, v2.4s, v4.4s",
            "fmul v3.4s, v3.4s, v5.4s",
            "fcvtn v0.4h, v2.4s",
            "fcvtn2 v0.8h, v3.4s",
            "st1 {{v0.8h}}, [{o}], #16",
            "b.ne 2b",
            x = inout(reg) x => _,
            g = inout(reg) gamma => _,
            o = inout(reg) out => _,
            n = inout(reg) groups => _,
            in("v6") inv,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _,
            out("v4") _, out("v5") _,
            options(nostack),
        );
    }
}

/// [`add_f16_f32`] over `groups * 8` elements.
///
/// # Safety
/// `a` and `b` must be readable and `out` writable for `groups * 8` elements,
/// with `groups > 0`.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_add_f16_f32(a: *const u16, b: *const f32, out: *mut u16, groups: usize) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "2:",
            "ld1 {{v0.8h}}, [{a}], #16",
            "ld1 {{v1.4s, v2.4s}}, [{b}], #32",
            "subs {n}, {n}, #1",
            "fcvtl v3.4s, v0.4h",
            "fcvtl2 v4.4s, v0.8h",
            "fadd v1.4s, v3.4s, v1.4s",
            "fadd v2.4s, v4.4s, v2.4s",
            "fcvtn v0.4h, v1.4s",
            "fcvtn2 v0.8h, v2.4s",
            "st1 {{v0.8h}}, [{o}], #16",
            "b.ne 2b",
            a = inout(reg) a => _,
            b = inout(reg) b => _,
            o = inout(reg) out => _,
            n = inout(reg) groups => _,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _, out("v4") _,
            options(nostack),
        );
    }
}

/// Rotate the eight pairs `(v0.h[i], v1.h[i])` by the next eight angles at
/// `{cs}`. Uses v2-v7 and v16-v25.
#[cfg(target_arch = "aarch64")]
macro_rules! rope_asm {
    () => {
        concat!(
            "ld2 {{v2.4s, v3.4s}}, [{cs}], #32\n",
            "ld2 {{v4.4s, v5.4s}}, [{cs}], #32\n",
            "subs {n}, {n}, #1\n",
            "fcvtl v6.4s, v0.4h\n",
            "fcvtl2 v7.4s, v0.8h\n",
            "fcvtl v16.4s, v1.4h\n",
            "fcvtl2 v17.4s, v1.8h\n",
            "fmul v18.4s, v6.4s, v2.4s\n",
            "fmul v19.4s, v16.4s, v3.4s\n",
            "fmul v20.4s, v6.4s, v3.4s\n",
            "fmul v21.4s, v16.4s, v2.4s\n",
            "fmul v22.4s, v7.4s, v4.4s\n",
            "fmul v23.4s, v17.4s, v5.4s\n",
            "fmul v24.4s, v7.4s, v5.4s\n",
            "fmul v25.4s, v17.4s, v4.4s\n",
            "fsub v18.4s, v18.4s, v19.4s\n",
            "fadd v20.4s, v20.4s, v21.4s\n",
            "fsub v22.4s, v22.4s, v23.4s\n",
            "fadd v24.4s, v24.4s, v25.4s\n",
            "fcvtn v0.4h, v18.4s\n",
            "fcvtn2 v0.8h, v22.4s\n",
            "fcvtn v1.4h, v20.4s\n",
            "fcvtn2 v1.8h, v24.4s\n",
        )
    };
}

/// [`rope_interleaved`] over `groups * 8` pairs.
///
/// # Safety
/// `cos_sin` must be readable and `v` readable and writable for `groups * 16`
/// elements, with `groups > 0`.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_rope_interleaved(cos_sin: *const f32, v: *mut u16, groups: usize) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "2:",
            "ld2 {{v0.8h, v1.8h}}, [{v}]",
            rope_asm!(),
            "st2 {{v0.8h, v1.8h}}, [{v}], #32",
            "b.ne 2b",
            cs = inout(reg) cos_sin => _,
            v = inout(reg) v => _,
            n = inout(reg) groups => _,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _,
            out("v4") _, out("v5") _, out("v6") _, out("v7") _,
            out("v16") _, out("v17") _, out("v18") _, out("v19") _,
            out("v20") _, out("v21") _, out("v22") _, out("v23") _,
            out("v24") _, out("v25") _,
            options(nostack),
        );
    }
}

/// [`rope_split`] over `groups * 8` pairs.
///
/// # Safety
/// `a` and `b` must be readable and writable for `groups * 8` elements each
/// and not overlap, `cos_sin` readable for `groups * 16`, with `groups > 0`.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_rope_split(cos_sin: *const f32, a: *mut u16, b: *mut u16, groups: usize) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "2:",
            "ld1 {{v0.8h}}, [{a}]",
            "ld1 {{v1.8h}}, [{b}]",
            rope_asm!(),
            "st1 {{v0.8h}}, [{a}], #16",
            "st1 {{v1.8h}}, [{b}], #16",
            "b.ne 2b",
            cs = inout(reg) cos_sin => _,
            a = inout(reg) a => _,
            b = inout(reg) b => _,
            n = inout(reg) groups => _,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _,
            out("v4") _, out("v5") _, out("v6") _, out("v7") _,
            out("v16") _, out("v17") _, out("v18") _, out("v19") _,
            out("v20") _, out("v21") _, out("v22") _, out("v23") _,
            out("v24") _, out("v25") _,
            options(nostack),
        );
    }
}

// ---------------------------------------------------------------------------
// Boot-time self-test (aarch64: NEON against the scalar references)
// ---------------------------------------------------------------------------

/// Every kernel above against its reference: `exp` on a sweep of F32 patterns
/// and around both limits, SiLU on all 65,536 halves, and the others over
/// random and edge values, lengths with and without a remainder, and offsets.
#[cfg(target_arch = "aarch64")]
pub fn vec_ops_neon_self_test() -> crate::inference::fp16::SelfTest {
    let mut t = crate::inference::fp16::SelfTest::default();
    exp_check(&mut t);
    silu_check(&mut t);
    softmax_check(&mut t);
    row_ops_check(&mut t);
    rope_cancel_check(&mut t);
    t
}

/// RoPE where one half of each result cancels: with `cos == sin` and
/// `b == a` (or `-a`) the reference's `a*c - b*s` (or `a*s + b*c`) is exactly
/// 0, while a kernel that fuses a multiplication with the addition leaves the
/// rounding error of the other product. Rounding to FP16 would hide that error
/// in a result of ordinary size.
#[cfg(target_arch = "aarch64")]
fn rope_cancel_check(t: &mut crate::inference::fp16::SelfTest) {
    const N: usize = 160;
    let mut rng = crate::inference::fp16::Lcg(0x1633_CA9C);
    for round in 0..8usize {
        let sign = ((round % 2) as u16) << 15;
        let (mut half, mut cs) = ([0u16; N / 2], [0f32; N]);
        for (h, cs) in half.iter_mut().zip(cs.chunks_exact_mut(2)) {
            let r = rng.next();
            *h = (r as u16 & 0x83FF) | ((15 + (r >> 20) % 4) as u16) << 10;
            cs.fill(rng.next() as i32 as f32 / (1u32 << 24) as f32);
        }
        let x: [u16; N] = core::array::from_fn(|i| half[i / 2] ^ (sign * (i % 2) as u16));
        let (mut a, mut b) = (x, x);
        t.eq(rope_interleaved(&cs, &mut a).is_some()
            && rope_interleaved_scalar(&cs, &mut b).is_some());
        for i in 0..N {
            t.f16(a[i], b[i]);
        }
        let other = half.map(|h| h ^ sign);
        let (mut a, mut b) = ((half, other), (half, other));
        t.eq(rope_split(&cs, &mut a.0, &mut a.1).is_some()
            && rope_split_scalar(&cs, &mut b.0, &mut b.1).is_some());
        for i in 0..N / 2 {
            t.f16(a.0[i], b.0[i]);
            t.f16(a.1[i], b.1[i]);
        }
    }
}

#[cfg(target_arch = "aarch64")]
fn exp_check(t: &mut crate::inference::fp16::SelfTest) {
    // With max = 0 the kernel returns exp(x).
    let mut run = |x: [f32; 64]| {
        let (mut a, mut b) = (x, x);
        let sums = (exp_sum(&mut a, 0.0), exp_sum_from(&mut b, 0.0, [0.0; 4]));
        t.f32(sums.0, sums.1);
        for i in 0..64 {
            t.f32(a[i], b[i]);
        }
    };
    // 131,072 values over every sign and exponent, NaN and infinity included.
    for base in 0..2048u32 {
        run(core::array::from_fn(|i| f32::from_bits((base * 64 + i as u32).wrapping_mul(32_771))));
    }
    // The neighbours of every point where the result changes kind.
    for c in [0x42B1_7217u32, 0xC2AE_AC4F, 0x7F80_0000, 0xFF80_0000, 0x7FC0_0000, 0x3EB1_7218] {
        run(core::array::from_fn(|i| f32::from_bits(c.wrapping_add(i as u32).wrapping_sub(32))));
    }
    // The range a softmax and SiLU use, finely.
    for base in 0..1024 {
        run(core::array::from_fn(|i| (base * 64 + i) as f32 * -0.0014 + 3.0));
    }
}

#[cfg(target_arch = "aarch64")]
fn silu_check(t: &mut crate::inference::fp16::SelfTest) {
    let mut rng = crate::inference::fp16::Lcg(0x1633_0051);
    for base in (0..=0xFFFFu32).step_by(64) {
        let gate: [u16; 64] = core::array::from_fn(|i| (base + i as u32) as u16);
        // Times 1, so that SiLU itself is compared, and times anything.
        for up in [[0x3C00u16; 64], core::array::from_fn(|_| rng.next() as u16)] {
            let (mut a, mut b) = (gate, gate);
            t.eq(silu_mul(&mut a, &up).is_some() && silu_mul_scalar(&mut b, &up).is_some());
            for i in 0..64 {
                t.f16(a[i], b[i]);
            }
        }
    }
}

#[cfg(target_arch = "aarch64")]
fn softmax_check(t: &mut crate::inference::fp16::SelfTest) {
    const EDGE: [f32; 6] = [f32::NEG_INFINITY, -1.0e30, -0.0, 0.0, f32::NAN, f32::INFINITY];
    let mut rng = crate::inference::fp16::Lcg(0x1633_50F7);
    for round in 0..160usize {
        let mut x = [0f32; 72];
        for v in x.iter_mut() {
            *v = rng.next() as i32 as f32 / (1u32 << 26) as f32;
            if round % 4 == 1 && rng.next() % 6 == 0 {
                // NaN and plus infinity in the later rounds only.
                *v = EDGE[rng.next() as usize % if round >= 80 { 6 } else { 4 }];
            }
        }
        if round == 0 {
            x = [f32::NEG_INFINITY; 72];
        }
        let n = [1usize, 2, 3, 4, 5, 7, 8, 31, 64, 65][round % 10];
        let off = round % 7;
        let (mut a, mut b) = (x, x);
        let scale = [0.125f32, 1.0, -0.3][round % 3];
        t.f32(
            scale_max(&mut a[off..off + n], scale),
            scale_max_from(&mut b[off..off + n], scale, [f32::NEG_INFINITY; 4]),
        );
        softmax(&mut a[off..off + n], scale);
        softmax_scalar(&mut b[off..off + n], scale);
        // The neighbours too.
        for i in 0..72 {
            t.f32(a[i], b[i]);
        }
    }
}

#[cfg(target_arch = "aarch64")]
fn row_ops_check(t: &mut crate::inference::fp16::SelfTest) {
    const N: usize = 160;
    const EDGE: [u16; 10] =
        [0, 0x8000, 0x0001, 0x83FF, 0x0400, 0x7BFF, 0xFBFF, 0x7C00, 0xFC00, 0x7E01];
    let mut rng = crate::inference::fp16::Lcg(0x1633_0A0B);
    for round in 0..200usize {
        let mut half = |_: usize| {
            let r = rng.next();
            if round % 4 == 0 && r % 7 == 0 {
                EDGE[(r >> 8) as usize % if round >= 160 { 10 } else { 7 }]
            } else {
                (r as u16 & 0x83FF) | ((9 + (r >> 20) % 9) as u16) << 10
            }
        };
        let x: [u16; N] = core::array::from_fn(&mut half);
        let y: [u16; N] = core::array::from_fn(&mut half);
        let f: [f32; N] = core::array::from_fn(|i| f16_to_f32(half(i)) * 1.000_3);
        let n = [2usize, 8, 14, 16, 18, 32, 64, 66, 128, 130][round % 10];
        let r = round % 8..round % 8 + n;
        let mut same = |a: &[u16; N], b: &[u16; N]| {
            for i in 0..N {
                t.f16(a[i], b[i]);
            }
        };
        let mut ok = true;

        let (mut a, mut b) = (x, x);
        ok &= rmsnorm(&x[r.clone()], &y[r.clone()], 1.0e-5, &mut a[r.clone()]).is_some();
        ok &= rmsnorm_scalar(&x[r.clone()], &y[r.clone()], 1.0e-5, &mut b[r.clone()]).is_some();
        same(&a, &b);

        ok &= add_f16_f32(&x[r.clone()], &f[r.clone()], &mut a[r.clone()]).is_some();
        ok &= add_f16_f32_scalar(&x[r.clone()], &f[r.clone()], &mut b[r.clone()]).is_some();
        same(&a, &b);

        (a, b) = (x, x);
        ok &= rope_interleaved(&f[r.clone()], &mut a[r.clone()]).is_some();
        ok &= rope_interleaved_scalar(&f[r.clone()], &mut b[r.clone()]).is_some();
        same(&a, &b);

        (a, b) = (x, x);
        let (a0, a1) = a[r.clone()].split_at_mut(n / 2);
        let (b0, b1) = b[r.clone()].split_at_mut(n / 2);
        ok &= rope_split(&f[r.clone()], a0, a1).is_some();
        ok &= rope_split_scalar(&f[r], b0, b1).is_some();
        same(&a, &b);
        t.eq(ok);
    }
}

// ---------------------------------------------------------------------------
// Host tests: the scalar references and the shape checks
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    extern crate alloc;
    use alloc::vec::Vec;

    /// Compare with libm over every `step`-th F32 from 2^-26 to 128 in
    /// magnitude, where the result varies, and every 4099th elsewhere (1 below,
    /// a limit or NaN above). Returns the largest distance in ULP.
    fn worst_exp_ulps(step: usize) -> u32 {
        let mut worst = 0;
        for sign in [0u32, 0x8000_0000] {
            let near = (0x3280_0000u32..=0x4300_0000).step_by(step);
            let far = (0u32..=0x7FFF_FFFF).step_by(4099);
            for x in near.chain(far).map(|m| f32::from_bits(sign | m)) {
                let (got, want) = (exp_scalar(x), libm::expf(x));
                if x.is_nan() {
                    assert!(got.is_nan());
                } else if x < EXP_LO {
                    assert!(got == 0.0 && want <= f32::MIN_POSITIVE, "{x}");
                } else if want.is_infinite() || got.is_infinite() {
                    assert_eq!(got, want, "{x}");
                } else {
                    worst = worst.max(got.to_bits().abs_diff(want.to_bits()));
                }
            }
        }
        worst
    }

    #[test]
    fn exp_is_close_to_libm() {
        let worst = worst_exp_ulps(37);
        assert!(worst <= 1, "worst {worst} ULP");
    }

    /// The same without gaps: `cargo test --release ... -- --ignored`.
    #[test]
    #[ignore = "every F32, about a minute; run by hand after a change to exp"]
    fn exp_is_close_to_libm_for_every_input() {
        let worst = worst_exp_ulps(1);
        std::println!("exp against libm::expf: worst {worst} ULP");
        assert!(worst <= 1, "worst {worst} ULP");
    }

    #[test]
    fn exp_at_the_limits() {
        assert_eq!(exp_scalar(0.0), 1.0);
        assert_eq!(exp_scalar(-0.0), 1.0);
        assert_eq!(exp_scalar(f32::NEG_INFINITY), 0.0);
        assert_eq!(exp_scalar(f32::INFINITY), f32::INFINITY);
        assert!(exp_scalar(f32::NAN).is_nan());
        // A payload in the low bits must not leak into the exponent.
        assert!(exp_scalar(f32::from_bits(0x7FC0_01FF)).is_nan());
        assert!(exp_scalar(EXP_HI).is_finite());
        assert_eq!(exp_scalar(f32::from_bits(EXP_HI.to_bits() + 1)), f32::INFINITY);
        assert!(exp_scalar(EXP_LO) >= f32::MIN_POSITIVE);
        assert_eq!(exp_scalar(f32::from_bits(EXP_LO.to_bits() + 1)), 0.0);
    }

    /// SiLU over every half against F64: at most one FP16 step off.
    #[test]
    fn silu_is_close_to_the_true_value() {
        for h in 0..=0xFFFFu16 {
            let x = f16_to_f32(h) as f64;
            if !x.is_finite() {
                continue;
            }
            let want = f32_to_f16((x / (1.0 + libm::exp(-x))) as f32);
            let got = silu_f16(h);
            assert!((got as i32 - want as i32).abs() <= 1, "{x}: {got:#x} {want:#x}");
        }
        assert_eq!(silu_f16(0x7C00), 0x7C00);
        let (mut g, u) = ([0x3C00u16, 0xC000, 0x4200], [0x4000u16, 0x3C00, 0xBC00]);
        silu_mul(&mut g, &u).unwrap();
        let want = [silu_f16(0x3C00) + 0x400, silu_f16(0xC000), silu_f16(0x4200) ^ 0x8000];
        assert_eq!(g, want);
    }

    #[test]
    fn softmax_is_a_distribution() {
        for n in [1usize, 3, 4, 5, 64, 321] {
            let x: Vec<f32> = (0..n).map(|i| (i * 37 % 101) as f32 * 0.3 - 9.0).collect();
            let mut got = x.clone();
            softmax(&mut got, 0.5);
            let top = x.iter().fold(f64::MIN, |m, &v| m.max(v as f64 * 0.5));
            let e: Vec<f64> = x.iter().map(|&v| libm::exp(v as f64 * 0.5 - top)).collect();
            let sum: f64 = e.iter().sum();
            for i in 0..n {
                assert!((got[i] as f64 - e[i] / sum).abs() < 1.0e-6, "{n} {i}");
            }
        }
    }

    #[test]
    fn rope_split_and_interleaved_rotate_the_same_pairs() {
        let cs: Vec<f32> =
            (0..20).flat_map(|i| [libm::cosf(i as f32), libm::sinf(i as f32)]).collect();
        let a: Vec<u16> = (0..20).map(|i| f32_to_f16(i as f32 - 6.5)).collect();
        let b: Vec<u16> = (0..20).map(|i| f32_to_f16(3.0 - 0.7 * i as f32)).collect();
        let mut pairs: Vec<u16> = a.iter().zip(&b).flat_map(|(&a, &b)| [a, b]).collect();
        let (mut a2, mut b2) = (a.clone(), b.clone());
        rope_interleaved(&cs, &mut pairs).unwrap();
        rope_split(&cs, &mut a2, &mut b2).unwrap();
        for i in 0..20 {
            assert_eq!([pairs[2 * i], pairs[2 * i + 1]], [a2[i], b2[i]]);
            let (x, y) = (f16_to_f32(a[i]), f16_to_f32(b[i]));
            assert_eq!(a2[i], f32_to_f16(x * cs[2 * i] - y * cs[2 * i + 1]));
            assert_eq!(b2[i], f32_to_f16(x * cs[2 * i + 1] + y * cs[2 * i]));
        }
    }

    #[test]
    fn shape_mismatches_are_rejected() {
        let (mut h, f) = ([0u16; 8], [0.0f32; 9]);
        assert!(silu_mul(&mut h, &[0; 7]).is_none());
        assert!(rmsnorm(&[0; 8], &[0; 7], 0.0, &mut h).is_none());
        assert!(rmsnorm(&[0; 7], &[0; 7], 0.0, &mut h).is_none());
        assert!(rmsnorm(&[], &[], 0.0, &mut []).is_none());
        assert!(add_f16_f32(&[0; 8], &f, &mut h).is_none());
        assert!(add_f16_f32(&[0; 9], &f, &mut h).is_none());
        assert!(rope_interleaved(&f, &mut h).is_none());
        assert!(rope_interleaved(&f, &mut [0; 9]).is_none());
        assert!(rope_split(&f[..8], &mut h[..4], &mut [0; 3]).is_none());
        assert!(rope_split(&f[..6], &mut h[..4], &mut [0; 4]).is_none());
    }
}
