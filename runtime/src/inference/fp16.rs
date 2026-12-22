//! Bulk FP16 kernels for the SLM decoder: widening, narrowing, and the two
//! loops of attention over the KV cache for one row (#1544). Heads that share
//! a KV head go through [`crate::inference::kv_attn`], three at a time.
//!
//! Each kernel has a scalar reference (`*_scalar`) that defines the result and
//! runs on every other architecture, and on aarch64 a NEON loop that matches it
//! bit for bit. `fp16_neon_self_test` compares them at boot under `make test`.
//!
//! # Why the NEON loops are inline asm
//!
//! `aarch64-unknown-none` builds with `+strict-align`, so `vld1q_*` / `vst1q_*`
//! compile to one load or store per byte, through the stack, and
//! `opt-level = "z"` moves pieces of the loop into outlined functions. An asm
//! block is immune to both. `make check-neon-kernels` disassembles the built
//! kernel and fails on either. See runtime/CLAUDE.md "SIMD".
//!
//! # Conversion parity
//!
//! `FCVTL` / `FCVTN` between half and single precision are baseline ARMv8.0
//! (FEAT_FP16 is not needed). They give the same bits as
//! [`f16_to_f32`] / [`f32_to_f16`] for every input that is not a NaN, as long
//! as FPCR has AHP, RMode and DN clear: subnormal halves are exact, rounding is
//! to nearest even, overflow gives infinity. FPCR.FZ would only flush F32
//! subnormals, which are zero in FP16 anyway. A NaN stays a NaN but a
//! signalling one comes back quiet. SLM-OS never sets FPCR: a new task starts
//! with 0, and the context switch and the trap frame both save it with q0-q31.
//! The self-test fails if one of those bits is set.

#![cfg(feature = "slm")]

use crate::slm::gguf::{f16_to_f32, f32_to_f16};

/// Elements the self-test's stack buffers hold at a time.
#[cfg(target_arch = "aarch64")]
const CHUNK: usize = 64;

// ---------------------------------------------------------------------------
// Conversions
// ---------------------------------------------------------------------------

/// `dst[i] = src[i]` widened to F32. `None` unless the lengths match.
pub fn widen(src: &[u16], dst: &mut [f32]) -> Option<()> {
    if src.len() != dst.len() {
        return None;
    }
    #[cfg(not(target_arch = "aarch64"))]
    let done = 0;
    #[cfg(target_arch = "aarch64")]
    let done = {
        let groups = src.len() / 8;
        if groups > 0 {
            // SAFETY: both slices hold at least `groups * 8` elements.
            unsafe { neon_f16_widen(src.as_ptr(), dst.as_mut_ptr(), groups) };
        }
        groups * 8
    };
    widen_scalar(&src[done..], &mut dst[done..])
}

/// Scalar reference for [`widen`].
pub fn widen_scalar(src: &[u16], dst: &mut [f32]) -> Option<()> {
    if src.len() != dst.len() {
        return None;
    }
    for (d, &s) in dst.iter_mut().zip(src) {
        *d = f16_to_f32(s);
    }
    Some(())
}

/// `dst[i] = src[i]` rounded to FP16. `None` unless the lengths match.
pub fn narrow(src: &[f32], dst: &mut [u16]) -> Option<()> {
    if src.len() != dst.len() {
        return None;
    }
    #[cfg(not(target_arch = "aarch64"))]
    let done = 0;
    #[cfg(target_arch = "aarch64")]
    let done = {
        let groups = src.len() / 8;
        if groups > 0 {
            // SAFETY: both slices hold at least `groups * 8` elements.
            unsafe { neon_f16_narrow(src.as_ptr() as *const u8, dst.as_mut_ptr(), groups) };
        }
        groups * 8
    };
    narrow_scalar(&src[done..], &mut dst[done..])
}

/// Scalar reference for [`narrow`].
pub fn narrow_scalar(src: &[f32], dst: &mut [u16]) -> Option<()> {
    if src.len() != dst.len() {
        return None;
    }
    for (d, &s) in dst.iter_mut().zip(src) {
        *d = f32_to_f16(s);
    }
    Some(())
}

/// [`narrow`] from little-endian F32 bytes at any alignment, as a GGUF stores
/// its norm weights. `None` unless `src` holds exactly `dst.len()` floats.
pub fn narrow_le_bytes(src: &[u8], dst: &mut [u16]) -> Option<()> {
    if src.len() != dst.len().checked_mul(4)? {
        return None;
    }
    #[cfg(not(target_arch = "aarch64"))]
    let done = 0;
    #[cfg(target_arch = "aarch64")]
    let done = {
        let groups = dst.len() / 8;
        if groups > 0 {
            // SAFETY: `src` holds `groups * 32` bytes and `dst` `groups * 8`
            // elements; the kernel reads `src` as bytes, so any alignment.
            unsafe { neon_f16_narrow(src.as_ptr(), dst.as_mut_ptr(), groups) };
        }
        groups * 8
    };
    for (d, c) in dst[done..].iter_mut().zip(src[done * 4..].chunks_exact(4)) {
        *d = f32_to_f16(f32::from_le_bytes([c[0], c[1], c[2], c[3]]));
    }
    Some(())
}

// ---------------------------------------------------------------------------
// Attention loops
// ---------------------------------------------------------------------------

/// `sum q[i] * k[i]` with `k` in FP16. `None` unless the lengths match.
///
/// Eight running sums, element `i` going to sum `i % 8`; the sums are then
/// added as `(s0+s4) + (s1+s5) + ...` pairwise. Products are rounded before
/// the addition (no fused multiply-add), so the result is the same on every
/// architecture.
#[cfg(target_arch = "aarch64")]
pub fn dot_f32_f16(q: &[f32], k: &[u16]) -> Option<f32> {
    if q.len() != k.len() {
        return None;
    }
    let mut lanes = [0.0f32; 8];
    let groups = q.len() / 8;
    if groups > 0 {
        // SAFETY: both slices hold at least `groups * 8` elements, and `lanes`
        // is the 32 bytes the kernel writes.
        unsafe { neon_f16_dot(q.as_ptr(), k.as_ptr(), lanes.as_mut_ptr(), groups) };
    }
    Some(dot_lanes(&q[groups * 8..], &k[groups * 8..], lanes))
}

#[cfg(not(target_arch = "aarch64"))]
pub use self::dot_f32_f16_scalar as dot_f32_f16;

/// Scalar reference for [`dot_f32_f16`].
pub fn dot_f32_f16_scalar(q: &[f32], k: &[u16]) -> Option<f32> {
    if q.len() != k.len() {
        return None;
    }
    Some(dot_lanes(q, k, [0.0; 8]))
}

/// Finish a dot product from its running sums. `q` and `k` start at an element
/// index that is a multiple of 8.
#[inline]
fn dot_lanes(q: &[f32], k: &[u16], mut s: [f32; 8]) -> f32 {
    for (i, (&a, &b)) in q.iter().zip(k).enumerate() {
        s[i % 8] += a * f16_to_f32(b);
    }
    reduce_lanes(s)
}

/// Add up eight running sums in the order the kernels do.
#[inline]
pub(crate) fn reduce_lanes(s: [f32; 8]) -> f32 {
    ((s[0] + s[4]) + (s[1] + s[5])) + ((s[2] + s[6]) + (s[3] + s[7]))
}

/// `acc[i] += w * v[i]` with `v` in FP16, product rounded before the addition.
/// `None` unless the lengths match.
pub fn axpy_f16(w: f32, v: &[u16], acc: &mut [f32]) -> Option<()> {
    if v.len() != acc.len() {
        return None;
    }
    #[cfg(not(target_arch = "aarch64"))]
    let done = 0;
    #[cfg(target_arch = "aarch64")]
    let done = {
        let groups = v.len() / 8;
        if groups > 0 {
            // SAFETY: both slices hold at least `groups * 8` elements.
            unsafe { neon_f16_axpy(w, v.as_ptr(), acc.as_mut_ptr(), groups) };
        }
        groups * 8
    };
    axpy_f16_scalar(w, &v[done..], &mut acc[done..])
}

/// Scalar reference for [`axpy_f16`].
pub fn axpy_f16_scalar(w: f32, v: &[u16], acc: &mut [f32]) -> Option<()> {
    if v.len() != acc.len() {
        return None;
    }
    for (a, &b) in acc.iter_mut().zip(v) {
        *a += w * f16_to_f32(b);
    }
    Some(())
}

// ---------------------------------------------------------------------------
// NEON
// ---------------------------------------------------------------------------

/// Widen `groups * 8` halves.
///
/// # Safety
/// `src` must be readable and `dst` writable for `groups * 8` elements, with
/// `groups > 0`.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_f16_widen(src: *const u16, dst: *mut f32, groups: usize) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "2:",
            "ld1 {{v0.8h}}, [{s}], #16",
            "subs {n}, {n}, #1",
            "fcvtl v1.4s, v0.4h",
            "fcvtl2 v2.4s, v0.8h",
            "st1 {{v1.4s, v2.4s}}, [{d}], #32",
            "b.ne 2b",
            s = inout(reg) src => _,
            d = inout(reg) dst => _,
            n = inout(reg) groups => _,
            out("v0") _, out("v1") _, out("v2") _,
            options(nostack),
        );
    }
}

/// Narrow `groups * 8` little-endian floats, read as bytes.
///
/// # Safety
/// `src` must be readable for `groups * 32` bytes and `dst` writable for
/// `groups * 8` elements, with `groups > 0`.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_f16_narrow(src: *const u8, dst: *mut u16, groups: usize) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "2:",
            "ld1 {{v0.16b, v1.16b}}, [{s}], #32",
            "subs {n}, {n}, #1",
            "fcvtn v2.4h, v0.4s",
            "fcvtn2 v2.8h, v1.4s",
            "st1 {{v2.8h}}, [{d}], #16",
            "b.ne 2b",
            s = inout(reg) src => _,
            d = inout(reg) dst => _,
            n = inout(reg) groups => _,
            out("v0") _, out("v1") _, out("v2") _,
            options(nostack),
        );
    }
}

/// The eight running sums of [`dot_f32_f16`] over `groups * 8` elements.
///
/// # Safety
/// `q` and `k` must be readable for `groups * 8` elements and `lanes` writable
/// for 8, with `groups > 0`.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_f16_dot(q: *const f32, k: *const u16, lanes: *mut f32, groups: usize) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "movi v6.4s, #0",
            "movi v7.4s, #0",
            "2:",
            "ld1 {{v0.8h}}, [{k}], #16",
            "ld1 {{v1.4s, v2.4s}}, [{q}], #32",
            "subs {n}, {n}, #1",
            "fcvtl v3.4s, v0.4h",
            "fcvtl2 v4.4s, v0.8h",
            "fmul v3.4s, v1.4s, v3.4s",
            "fmul v4.4s, v2.4s, v4.4s",
            "fadd v6.4s, v6.4s, v3.4s",
            "fadd v7.4s, v7.4s, v4.4s",
            "b.ne 2b",
            "st1 {{v6.4s, v7.4s}}, [{l}]",
            q = inout(reg) q => _,
            k = inout(reg) k => _,
            n = inout(reg) groups => _,
            l = in(reg) lanes,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _,
            out("v4") _, out("v6") _, out("v7") _,
            options(nostack),
        );
    }
}

/// [`axpy_f16`] over `groups * 8` elements.
///
/// # Safety
/// `v` must be readable and `acc` writable for `groups * 8` elements, with
/// `groups > 0`.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_f16_axpy(w: f32, v: *const u16, acc: *mut f32, groups: usize) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "2:",
            "ld1 {{v0.8h}}, [{v}], #16",
            "ld1 {{v1.4s, v2.4s}}, [{a}]",
            "subs {n}, {n}, #1",
            "fcvtl v3.4s, v0.4h",
            "fcvtl2 v4.4s, v0.8h",
            "fmul v3.4s, v3.4s, v5.s[0]",
            "fmul v4.4s, v4.4s, v5.s[0]",
            "fadd v1.4s, v1.4s, v3.4s",
            "fadd v2.4s, v2.4s, v4.4s",
            "st1 {{v1.4s, v2.4s}}, [{a}], #32",
            "b.ne 2b",
            v = inout(reg) v => _,
            a = inout(reg) acc => _,
            n = inout(reg) groups => _,
            in("v5") w,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _, out("v4") _,
            options(nostack),
        );
    }
}

// ---------------------------------------------------------------------------
// Boot-time self-test (aarch64: NEON against the scalar references)
// ---------------------------------------------------------------------------

/// Result of a NEON-against-scalar comparison. `compared` lets the caller fail
/// a test that silently did nothing.
#[cfg(target_arch = "aarch64")]
#[derive(Debug, Clone, Copy, Default)]
pub struct SelfTest {
    pub compared: u32,
    pub mismatches: u32,
}

#[cfg(target_arch = "aarch64")]
impl SelfTest {
    /// Same bits, or NaN on both sides (NaN payload and sign are not specified).
    pub(crate) fn f32(&mut self, got: f32, want: f32) {
        self.compared += 1;
        if got.to_bits() != want.to_bits() && !(got.is_nan() && want.is_nan()) {
            self.mismatches += 1;
        }
    }

    /// As [`Self::f32`] for FP16 bit patterns.
    pub(crate) fn f16(&mut self, got: u16, want: u16) {
        let nan = |h: u16| h & 0x7FFF > 0x7C00;
        self.compared += 1;
        if got != want && !(nan(got) && nan(want)) {
            self.mismatches += 1;
        }
    }

    pub(crate) fn eq(&mut self, same: bool) {
        self.compared += 1;
        if !same {
            self.mismatches += 1;
        }
    }
}

/// Deterministic generator for the kernel tests (Numerical Recipes LCG).
#[cfg(any(test, target_arch = "aarch64"))]
pub(crate) struct Lcg(pub u64);

#[cfg(any(test, target_arch = "aarch64"))]
impl Lcg {
    pub(crate) fn next(&mut self) -> u32 {
        self.0 = self.0.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        (self.0 >> 32) as u32
    }
}

/// FP16 NEON kernels against their scalar references: all 65,536 halves one
/// way, a sweep of F32 patterns with every rounding case the other way, and the
/// attention loops over edge values, lengths and offsets.
#[cfg(target_arch = "aarch64")]
pub fn fp16_neon_self_test() -> SelfTest {
    let mut t = SelfTest::default();
    fpcr_check(&mut t);
    widen_check(&mut t);
    narrow_check(&mut t);
    attention_check(&mut t);
    t
}

/// FPCR.AHP, DN and RMode change what FCVTL/FCVTN return: all must be clear.
#[cfg(target_arch = "aarch64")]
fn fpcr_check(t: &mut SelfTest) {
    let fpcr: u64;
    // SAFETY: reading FPCR has no side effect.
    unsafe { core::arch::asm!("mrs {}, fpcr", out(reg) fpcr, options(nomem, nostack, preserves_flags)) };
    t.eq(fpcr & ((1 << 26) | (1 << 25) | (3 << 22)) == 0);
}

#[cfg(target_arch = "aarch64")]
fn widen_check(t: &mut SelfTest) {
    let (mut h, mut got, mut want) = ([0u16; CHUNK], [0f32; CHUNK], [0f32; CHUNK]);
    for base in (0..=0xFFFFu32).step_by(CHUNK) {
        for (i, v) in h.iter_mut().enumerate() {
            *v = (base + i as u32) as u16;
        }
        let ok = widen(&h, &mut got).is_some() && widen_scalar(&h, &mut want).is_some();
        t.eq(ok);
        for i in 0..CHUNK {
            t.f32(got[i], want[i]);
        }
    }
}

/// Every sign and exponent, with the mantissas that decide rounding: exact,
/// just below, at and just above a tie, for even and odd results, at the
/// normal cut (bit 12) and at each subnormal cut above it.
#[cfg(target_arch = "aarch64")]
fn narrow_check(t: &mut SelfTest) {
    let mut rng = Lcg(0x1544_F16);
    let (mut f, mut got, mut want) = ([0f32; CHUNK], [0u16; CHUNK], [0u16; CHUNK]);
    let mut bytes = [0u8; CHUNK * 4 + 3];
    for se in 0..512u32 {
        for cut in 12..24u32 {
            for (i, v) in f.iter_mut().enumerate() {
                let tie = 1u32 << cut;
                let m = match i % 8 {
                    0 => tie,
                    1 => tie - 1,
                    2 => tie + 1,
                    3 => tie | (tie << 1),
                    4 => (tie | (tie << 1)) - 1,
                    5 => 0x7F_FFFF,
                    6 => tie | (rng.next() << (cut + 1).min(31)),
                    _ => rng.next(),
                };
                *v = f32::from_bits((se << 23) | (m & 0x7F_FFFF));
            }
            // The byte-slice variant runs on the same values at offset 1 to 3.
            let off = 1 + (cut as usize % 3);
            for (i, v) in f.iter().enumerate() {
                bytes[off + i * 4..off + i * 4 + 4].copy_from_slice(&v.to_le_bytes());
            }
            let ok = narrow(&f, &mut got).is_some() && narrow_scalar(&f, &mut want).is_some();
            t.eq(ok);
            for i in 0..CHUNK {
                t.f16(got[i], want[i]);
            }
            got = [0; CHUNK];
            t.eq(narrow_le_bytes(&bytes[off..off + CHUNK * 4], &mut got).is_some());
            for i in 0..CHUNK {
                t.f16(got[i], want[i]);
            }
        }
    }
}

#[cfg(target_arch = "aarch64")]
fn attention_check(t: &mut SelfTest) {
    const EDGE: [u16; 12] = [
        0x0000, 0x8000, 0x0001, 0x83FF, 0x0400, 0x3C00, 0xBC00, 0x7BFF, 0xFBFF, 0x7C00, 0xFC00, 0x7E01,
    ];
    const N: usize = 136;
    let mut rng = Lcg(0x1544_A77);
    let (mut q, mut k) = ([0f32; N], [0u16; N]);
    for round in 0..200usize {
        for i in 0..N {
            let r = rng.next();
            // Mostly finite values of ordinary size. Every fourth round adds
            // edge values, infinities and NaN only in the last 20 rounds.
            let edges = if round >= 180 { EDGE.len() } else { 9 };
            k[i] = if round % 4 == 0 && r % 5 == 0 {
                EDGE[(r >> 8) as usize % edges]
            } else {
                (r as u16 & 0x83FF) | (((10 + (r >> 20) % 8) as u16) << 10)
            };
            q[i] = (rng.next() as i32) as f32 / (1u32 << 29) as f32;
        }
        let n = [1usize, 7, 8, 9, 15, 16, 31, 64, 128, 72][round % 10];
        let off = round % 8;
        let (qs, ks) = (&q[off..off + n], &k[off..off + n]);
        match (dot_f32_f16(qs, ks), dot_f32_f16_scalar(qs, ks)) {
            (Some(a), Some(b)) => t.f32(a, b),
            _ => t.eq(false),
        }
        // A running sum, as attention builds it, guarding the neighbours.
        let (mut a, mut b) = ([1.5f32; N], [1.5f32; N]);
        for step in 0..3 {
            let w = [0.25f32, 1.0e-30, -3.0][step];
            t.eq(axpy_f16(w, ks, &mut a[off..off + n]).is_some());
            t.eq(axpy_f16_scalar(w, ks, &mut b[off..off + n]).is_some());
        }
        for i in 0..N {
            t.f32(a[i], b[i]);
        }
    }
    t.eq(dot_f32_f16(&q[..8], &k[..9]).is_none());
    t.eq(axpy_f16(1.0, &k[..8], &mut q[..9]).is_none());
    t.eq(widen(&k[..8], &mut q[..7]).is_none());
    t.eq(narrow(&q[..8], &mut k[..7]).is_none());
    t.eq(narrow_le_bytes(&[0u8; 33], &mut k[..8]).is_none());
}

// ---------------------------------------------------------------------------
// Host tests: the scalar references and the shape checks
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    extern crate alloc;
    use alloc::vec::Vec;

    #[test]
    fn bulk_conversions_match_the_element_functions() {
        let h: Vec<u16> = (0..=0xFFFFu16).collect();
        let mut f = alloc::vec![0.0f32; h.len()];
        widen(&h, &mut f).unwrap();
        let mut back = alloc::vec![0u16; h.len()];
        narrow(&f, &mut back).unwrap();
        let bytes: Vec<u8> = f.iter().flat_map(|v| v.to_le_bytes()).collect();
        let mut from_bytes = alloc::vec![0u16; h.len()];
        narrow_le_bytes(&bytes, &mut from_bytes).unwrap();
        for i in 0..h.len() {
            assert_eq!(f[i].to_bits(), f16_to_f32(h[i]).to_bits());
            assert_eq!(back[i], h[i]);
            assert_eq!(from_bytes[i], h[i]);
        }
    }

    /// Lengths around the group of 8, against an exact F64 sum. The values are
    /// small integers, so every order of addition is exact.
    #[test]
    fn dot_and_axpy_cover_every_element() {
        for n in 0..40usize {
            let q: Vec<f32> = (0..n).map(|i| (i as f32) - 7.0).collect();
            let k: Vec<u16> = (0..n).map(|i| f32_to_f16((3 * i) as f32 + 1.0)).collect();
            let want: f32 = (0..n).map(|i| (i as f32 - 7.0) * (3 * i + 1) as f32).sum();
            assert_eq!(dot_f32_f16(&q, &k).unwrap(), want, "n={n}");
            let mut acc = q.clone();
            axpy_f16(2.0, &k, &mut acc).unwrap();
            for i in 0..n {
                assert_eq!(acc[i], q[i] + 2.0 * (3 * i + 1) as f32);
            }
        }
    }

    #[test]
    fn shape_mismatches_are_rejected() {
        let (q, k) = ([0.0f32; 9], [0u16; 8]);
        assert!(dot_f32_f16(&q, &k).is_none());
        assert!(dot_f32_f16_scalar(&q, &k).is_none());
        assert!(axpy_f16(1.0, &k, &mut [0.0; 9]).is_none());
        assert!(widen(&k, &mut [0.0; 9]).is_none());
        assert!(narrow(&q, &mut [0; 8]).is_none());
        assert!(narrow_le_bytes(&[0; 31], &mut [0; 8]).is_none());
    }
}
