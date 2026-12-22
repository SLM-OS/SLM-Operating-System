//! The two loops of attention over the FP16 KV cache, for several query heads
//! at once (#1633).
//!
//! In grouped-query attention `n_head_q / n_head_kv` query heads read the same
//! keys and values. Taking three of them together loads and widens each cached
//! row once instead of three times. The result is defined by the one-head,
//! one-row functions of [`crate::inference::fp16`] (`*_scalar` here calls their
//! scalar references), and the NEON kernels give the same bits:
//! `kv_attn_neon_self_test` compares them at boot.

#![cfg(feature = "slm")]

use crate::inference::fp16::{
    axpy_f16, axpy_f16_scalar, dot_f32_f16, dot_f32_f16_scalar, narrow, widen,
};

/// Longest row these functions take. Callers slice longer heads.
pub const MAX_ROW: usize = 256;

/// Query heads the NEON kernels take together.
pub const HEADS: usize = 3;

/// Equally spaced rows of `n` halves in a slice.
#[derive(Clone, Copy)]
pub struct Rows<'a> {
    data: &'a [u16],
    stride: usize,
    n: usize,
}

impl<'a> Rows<'a> {
    /// `count` rows of `n` elements, row `i` starting at `data[i * stride]`.
    /// `None` if they don't fit or `n` is 0 or above [`MAX_ROW`].
    pub fn new(data: &'a [u16], count: usize, stride: usize, n: usize) -> Option<Self> {
        let end = count.checked_sub(1)?.checked_mul(stride)?.checked_add(n)?;
        (n > 0 && n <= MAX_ROW && end <= data.len()).then_some(Self { data, stride, n })
    }

    fn row(&self, i: usize) -> Option<&'a [u16]> {
        self.data.get(i.checked_mul(self.stride)?..)?.get(..self.n)
    }
}

type Dot = fn(&[f32], &[u16]) -> Option<f32>;
type Axpy = fn(f32, &[u16], &mut [f32]) -> Option<()>;

/// `logits[h * seq + t] += q[h] . k[t]` for `heads` rows of `q` and `seq` rows
/// of `k`, with `seq = logits.len() / heads`. Each product is that of
/// [`dot_f32_f16`]. `None` on a shape mismatch.
pub fn add_dots(q: Rows, k: Rows, heads: usize, logits: &mut [f32]) -> Option<()> {
    #[cfg(target_arch = "aarch64")]
    if heads == HEADS && q.n % 8 == 0 {
        let seq = check(q.n == k.n, heads, logits.len())?;
        // The last row of each bounds all of them.
        k.row(seq - 1)?;
        let mut wide = [0.0f32; HEADS * MAX_ROW];
        for (h, w) in wide.chunks_exact_mut(MAX_ROW).enumerate() {
            widen(q.row(h)?, &mut w[..q.n])?;
        }
        // SAFETY: `wide` holds three rows MAX_ROW apart, widened from FP16;
        // `k` holds `seq` rows of `n` elements (checked above) and `logits`
        // three times `seq` elements. `n / 8` and `seq` are not 0.
        unsafe {
            neon_kv_dot3(wide.as_ptr(), k.data.as_ptr(), k.stride * 2, q.n / 8,
                         logits.as_mut_ptr(), seq);
        }
        return Some(());
    }
    dots_by_row(q, k, heads, logits, dot_f32_f16)
}

/// Scalar reference for [`add_dots`].
pub fn add_dots_scalar(q: Rows, k: Rows, heads: usize, logits: &mut [f32]) -> Option<()> {
    dots_by_row(q, k, heads, logits, dot_f32_f16_scalar)
}

fn dots_by_row(q: Rows, k: Rows, heads: usize, logits: &mut [f32], dot: Dot) -> Option<()> {
    let seq = check(q.n == k.n, heads, logits.len())?;
    let mut wide = [0.0f32; MAX_ROW];
    for (h, logits) in logits.chunks_exact_mut(seq).enumerate() {
        let wide = &mut wide[..q.n];
        widen(q.row(h)?, wide)?;
        for (t, l) in logits.iter_mut().enumerate() {
            *l += dot(wide, k.row(t)?)?;
        }
    }
    Some(())
}

/// `out[h * out_stride + i] = sum over t of weights[h * seq + t] * v[t][i]` for
/// `heads` heads, with `seq = weights.len() / heads`; the terms are added in
/// the order of `t` as by [`axpy_f16`] and the sum is rounded to FP16. `None`
/// on a shape mismatch.
pub fn weighted_sums(
    weights: &[f32],
    v: Rows,
    heads: usize,
    out: &mut [u16],
    out_stride: usize,
) -> Option<()> {
    #[cfg(target_arch = "aarch64")]
    if heads == HEADS && v.n % 8 == 0 {
        let seq = check(true, heads, weights.len())?;
        v.row(seq - 1)?;
        let mut sums = [0.0f32; HEADS * MAX_ROW];
        let fours = seq / 4;
        if fours > 0 {
            // SAFETY: `weights` holds three times `seq` elements, `v` `seq`
            // rows of `n` (checked above), and `sums` three rows MAX_ROW apart.
            // `n / 8` and `fours` are not 0.
            unsafe {
                neon_kv_sum3(weights.as_ptr(), seq, v.data.as_ptr(), v.stride * 2, v.n / 8,
                             sums.as_mut_ptr(), fours);
            }
        }
        for (h, s) in sums.chunks_exact_mut(MAX_ROW).enumerate() {
            let s = &mut s[..v.n];
            for t in fours * 4..seq {
                axpy_f16(weights[h * seq + t], v.row(t)?, s)?;
            }
            narrow(s, out.get_mut(h.checked_mul(out_stride)?..)?.get_mut(..v.n)?)?;
        }
        return Some(());
    }
    sums_by_row(weights, v, heads, out, out_stride, axpy_f16)
}

/// Scalar reference for [`weighted_sums`].
pub fn weighted_sums_scalar(
    weights: &[f32],
    v: Rows,
    heads: usize,
    out: &mut [u16],
    out_stride: usize,
) -> Option<()> {
    sums_by_row(weights, v, heads, out, out_stride, axpy_f16_scalar)
}

fn sums_by_row(
    weights: &[f32],
    v: Rows,
    heads: usize,
    out: &mut [u16],
    out_stride: usize,
    axpy: Axpy,
) -> Option<()> {
    let seq = check(true, heads, weights.len())?;
    let mut sums = [0.0f32; MAX_ROW];
    for (h, weights) in weights.chunks_exact(seq).enumerate() {
        let sums = &mut sums[..v.n];
        sums.fill(0.0);
        for (t, &w) in weights.iter().enumerate() {
            axpy(w, v.row(t)?, sums)?;
        }
        narrow(sums, out.get_mut(h.checked_mul(out_stride)?..)?.get_mut(..v.n)?)?;
    }
    Some(())
}

/// `total / heads` if it is a whole number above 0 and `ok`.
fn check(ok: bool, heads: usize, total: usize) -> Option<usize> {
    (ok && heads > 0 && total > 0 && total % heads == 0).then(|| total / heads)
}

// ---------------------------------------------------------------------------
// NEON
// ---------------------------------------------------------------------------

/// [`add_dots`] for three heads.
///
/// `fmla` gives the bits of a multiplication and an addition here: both factors
/// come from FP16, so their product has at most 22 significant bits and an
/// exponent F32 holds, and is exact.
///
/// # Safety
/// `q` must be readable for three rows of `groups * 8` elements, [`MAX_ROW`]
/// apart, all of them FP16 values; `k` for `seq` rows of `groups * 8` elements
/// `stride` bytes apart; `logits` readable and writable for `3 * seq`.
/// `groups` and `seq` must not be 0.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_kv_dot3(
    q: *const f32,
    k: *const u16,
    stride: usize,
    groups: usize,
    logits: *mut f32,
    seq: usize,
) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "2:",
            "mov {kp}, {k}",
            "mov {q0}, {q}",
            "add {q1}, {q}, #{row}",
            "add {q2}, {q1}, #{row}",
            "mov {i}, {n}",
            "movi v16.4s, #0",
            "movi v17.4s, #0",
            "movi v18.4s, #0",
            "movi v19.4s, #0",
            "movi v20.4s, #0",
            "movi v21.4s, #0",
            "3:",
            "ld1 {{v0.8h}}, [{kp}], #16",
            "ld1 {{v1.4s, v2.4s}}, [{q0}], #32",
            "ld1 {{v3.4s, v4.4s}}, [{q1}], #32",
            "ld1 {{v5.4s, v6.4s}}, [{q2}], #32",
            "subs {i}, {i}, #1",
            "fcvtl v7.4s, v0.4h",
            "fcvtl2 v22.4s, v0.8h",
            "fmla v16.4s, v1.4s, v7.4s",
            "fmla v17.4s, v2.4s, v22.4s",
            "fmla v18.4s, v3.4s, v7.4s",
            "fmla v19.4s, v4.4s, v22.4s",
            "fmla v20.4s, v5.4s, v7.4s",
            "fmla v21.4s, v6.4s, v22.4s",
            "b.ne 3b",
            // ((s0+s4) + (s1+s5)) + ((s2+s6) + (s3+s7)) for each head.
            "fadd v16.4s, v16.4s, v17.4s",
            "fadd v18.4s, v18.4s, v19.4s",
            "fadd v20.4s, v20.4s, v21.4s",
            "faddp v16.4s, v16.4s, v18.4s",
            "faddp v20.4s, v20.4s, v20.4s",
            "faddp v16.4s, v16.4s, v20.4s",
            // v16 = [head 0, head 1, head 2, head 2].
            "ldr s0, [{l0}]",
            "ldr s1, [{l1}]",
            "ldr s2, [{l2}]",
            "mov v0.s[1], v1.s[0]",
            "mov v0.s[2], v2.s[0]",
            "fadd v0.4s, v0.4s, v16.4s",
            "st1 {{v0.s}}[0], [{l0}], #4",
            "st1 {{v0.s}}[1], [{l1}], #4",
            "st1 {{v0.s}}[2], [{l2}], #4",
            "add {k}, {k}, {stride}",
            "subs {t}, {t}, #1",
            "b.ne 2b",
            row = const MAX_ROW * 4,
            q = in(reg) q,
            k = inout(reg) k => _,
            stride = in(reg) stride,
            n = in(reg) groups,
            t = inout(reg) seq => _,
            l0 = inout(reg) logits => _,
            l1 = inout(reg) logits.add(seq) => _,
            l2 = inout(reg) logits.add(2 * seq) => _,
            kp = out(reg) _,
            q0 = out(reg) _,
            q1 = out(reg) _,
            q2 = out(reg) _,
            i = out(reg) _,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _,
            out("v4") _, out("v5") _, out("v6") _, out("v7") _,
            out("v16") _, out("v17") _, out("v18") _, out("v19") _,
            out("v20") _, out("v21") _, out("v22") _,
            options(nostack),
        );
    }
}

/// Add eight elements of the row at `$p`, times lane `$t` of the three weight
/// vectors v24-v26, to the sums in v16-v21.
#[cfg(target_arch = "aarch64")]
macro_rules! sum3_row {
    ($p:literal, $t:literal) => {
        concat!(
            "ld1 {{v0.8h}}, [", $p, "], #16\n",
            "fcvtl v1.4s, v0.4h\n",
            "fcvtl2 v2.4s, v0.8h\n",
            "fmul v3.4s, v1.4s, v24.s[", $t, "]\n",
            "fmul v4.4s, v2.4s, v24.s[", $t, "]\n",
            "fmul v5.4s, v1.4s, v25.s[", $t, "]\n",
            "fmul v6.4s, v2.4s, v25.s[", $t, "]\n",
            "fmul v7.4s, v1.4s, v26.s[", $t, "]\n",
            "fmul v22.4s, v2.4s, v26.s[", $t, "]\n",
            "fadd v16.4s, v16.4s, v3.4s\n",
            "fadd v17.4s, v17.4s, v4.4s\n",
            "fadd v18.4s, v18.4s, v5.4s\n",
            "fadd v19.4s, v19.4s, v6.4s\n",
            "fadd v20.4s, v20.4s, v7.4s\n",
            "fadd v21.4s, v21.4s, v22.4s\n",
        )
    };
}

/// The sums of [`weighted_sums`] for three heads over the first `fours * 4`
/// rows, four rows at a time so that the sums are loaded and stored once per
/// four.
///
/// # Safety
/// `w` must be readable for `3 * seq` elements with `seq >= fours * 4`; `v` for
/// `fours * 4` rows of `groups * 8` elements `stride` bytes apart; `sums`
/// readable and writable for three rows of `groups * 8`, [`MAX_ROW`] apart.
/// `groups` and `fours` must not be 0.
#[cfg(target_arch = "aarch64")]
#[inline(never)]
unsafe fn neon_kv_sum3(
    w: *const f32,
    seq: usize,
    v: *const u16,
    stride: usize,
    groups: usize,
    sums: *mut f32,
    fours: usize,
) {
    // SAFETY: the caller's contract bounds every access.
    unsafe {
        core::arch::asm!(
            "2:",
            "ld1 {{v24.4s}}, [{w0}], #16",
            "ld1 {{v25.4s}}, [{w1}], #16",
            "ld1 {{v26.4s}}, [{w2}], #16",
            "mov {r0}, {v}",
            "add {r1}, {r0}, {stride}",
            "add {r2}, {r1}, {stride}",
            "add {r3}, {r2}, {stride}",
            "add {v}, {r3}, {stride}",
            "mov {a0}, {sums}",
            "add {a1}, {sums}, #{row}",
            "add {a2}, {a1}, #{row}",
            "mov {i}, {n}",
            "3:",
            "ld1 {{v16.4s, v17.4s}}, [{a0}]",
            "ld1 {{v18.4s, v19.4s}}, [{a1}]",
            "ld1 {{v20.4s, v21.4s}}, [{a2}]",
            sum3_row!("{r0}", "0"),
            sum3_row!("{r1}", "1"),
            sum3_row!("{r2}", "2"),
            sum3_row!("{r3}", "3"),
            "subs {i}, {i}, #1",
            "st1 {{v16.4s, v17.4s}}, [{a0}], #32",
            "st1 {{v18.4s, v19.4s}}, [{a1}], #32",
            "st1 {{v20.4s, v21.4s}}, [{a2}], #32",
            "b.ne 3b",
            "subs {t}, {t}, #1",
            "b.ne 2b",
            row = const MAX_ROW * 4,
            w0 = inout(reg) w => _,
            w1 = inout(reg) w.add(seq) => _,
            w2 = inout(reg) w.add(2 * seq) => _,
            v = inout(reg) v => _,
            stride = in(reg) stride,
            n = in(reg) groups,
            sums = in(reg) sums,
            t = inout(reg) fours => _,
            r0 = out(reg) _,
            r1 = out(reg) _,
            r2 = out(reg) _,
            r3 = out(reg) _,
            a0 = out(reg) _,
            a1 = out(reg) _,
            a2 = out(reg) _,
            i = out(reg) _,
            out("v0") _, out("v1") _, out("v2") _, out("v3") _,
            out("v4") _, out("v5") _, out("v6") _, out("v7") _,
            out("v16") _, out("v17") _, out("v18") _, out("v19") _,
            out("v20") _, out("v21") _, out("v22") _,
            out("v24") _, out("v25") _, out("v26") _,
            options(nostack),
        );
    }
}

// ---------------------------------------------------------------------------
// Boot-time self-test (aarch64: NEON against the scalar references)
// ---------------------------------------------------------------------------

/// Three heads against the scalar references: row lengths of 8 to 128 and one
/// the kernels leave to the row functions, 1 to 14 positions, a stride above
/// the row length, ordinary and edge values.
#[cfg(target_arch = "aarch64")]
pub fn kv_attn_neon_self_test() -> crate::inference::fp16::SelfTest {
    use crate::inference::fp16::Lcg;
    const EDGE: [u16; 10] =
        [0, 0x8000, 0x0001, 0x83FF, 0x0400, 0x7BFF, 0xFBFF, 0x7C00, 0xFC00, 0x7E01];
    const SEQ: usize = 14;
    const STRIDE: usize = 136;
    let mut t = crate::inference::fp16::SelfTest::default();
    let mut rng = Lcg(0x1633_A77);
    let mut data = alloc::vec![0u16; SEQ * STRIDE + 8];
    let mut q = [0u16; HEADS * STRIDE];
    for round in 0..140usize {
        // Every fourth round has edge values, infinities and NaN in the last 20.
        let edges = if round >= 120 { EDGE.len() } else { 7 };
        for h in data.iter_mut().chain(q.iter_mut()) {
            let r = rng.next();
            *h = if round % 4 == 0 && r % 7 == 0 {
                EDGE[(r >> 8) as usize % edges]
            } else {
                (r as u16 & 0x83FF) | ((9 + (r >> 20) % 9) as u16) << 10
            };
        }
        let n = [8usize, 16, 64, 128, 20][round % 5];
        let seq = 1 + round % SEQ;
        let rows = Rows::new(&data[round % 8..], seq, STRIDE, n);
        let heads = Rows::new(&q, HEADS, STRIDE, n);
        let (Some(rows), Some(heads)) = (rows, heads) else {
            t.eq(false);
            continue;
        };
        // One element more than the kernel may write.
        let (mut a, mut b) = ([0.75f32; HEADS * SEQ + 1], [0.75f32; HEADS * SEQ + 1]);
        t.eq(add_dots(heads, rows, HEADS, &mut a[..HEADS * seq]).is_some());
        t.eq(add_dots_scalar(heads, rows, HEADS, &mut b[..HEADS * seq]).is_some());
        for i in 0..a.len() {
            t.f32(a[i], b[i]);
        }
        let mut w = [0f32; HEADS * SEQ];
        for w in w.iter_mut() {
            *w = rng.next() as i32 as f32 / (1u32 << 30) as f32;
        }
        let w = &w[..HEADS * seq];
        let (mut a, mut b) = ([7u16; HEADS * STRIDE], [7u16; HEADS * STRIDE]);
        t.eq(weighted_sums(w, rows, HEADS, &mut a, STRIDE).is_some());
        t.eq(weighted_sums_scalar(w, rows, HEADS, &mut b, STRIDE).is_some());
        for i in 0..a.len() {
            t.f16(a[i], b[i]);
        }
    }
    // Rounding to FP16 hides a last-bit error of the F32 sums. Two equal rows
    // with opposite weights show it: the reference cancels to 0 exactly, while
    // a kernel that fuses a multiplication with its addition leaves the
    // rounding error of one product. The pairs start at an even position in
    // one round and at an odd one in the next, so that every row of the
    // kernel's four is the second of a pair once.
    for round in 0..8usize {
        for h in data.iter_mut() {
            let r = rng.next();
            *h = (r as u16 & 0x83FF) | ((15 + (r >> 20) % 4) as u16) << 10;
        }
        let mut w = [0f32; HEADS * SEQ];
        for t0 in (round % 2..SEQ - 1).step_by(2) {
            data.copy_within(t0 * STRIDE..(t0 + 1) * STRIDE, (t0 + 1) * STRIDE);
            for h in 0..HEADS {
                let x = rng.next() as i32 as f32 / (1u32 << 24) as f32;
                (w[h * SEQ + t0], w[h * SEQ + t0 + 1]) = (x, -x);
            }
        }
        let (mut a, mut b) = ([7u16; HEADS * STRIDE], [7u16; HEADS * STRIDE]);
        let rows = |out: &mut [u16], f: SumsFn| {
            f(&w, Rows::new(&data, SEQ, STRIDE, 128)?, HEADS, out, STRIDE)
        };
        t.eq(rows(&mut a, weighted_sums).is_some());
        t.eq(rows(&mut b, weighted_sums_scalar).is_some());
        for i in 0..a.len() {
            t.f16(a[i], b[i]);
        }
    }
    t
}

#[cfg(target_arch = "aarch64")]
type SumsFn = fn(&[f32], Rows, usize, &mut [u16], usize) -> Option<()>;

// ---------------------------------------------------------------------------
// Host tests: the row functions and the shape checks
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    use crate::slm::gguf::{f16_to_f32, f32_to_f16};
    extern crate alloc;
    use alloc::vec::Vec;

    /// Small integers, so that every sum is exact in any order.
    #[test]
    fn several_heads_match_plain_sums() {
        let (heads, seq, n, stride) = (3usize, 6usize, 16usize, 20usize);
        let half = |i: usize| f32_to_f16((i * 7 % 23) as f32 - 11.0);
        let q: Vec<u16> = (0..heads * stride).map(half).collect();
        let kv: Vec<u16> = (0..seq * stride).map(|i| half(i + 5)).collect();
        let (qr, kr) = (
            Rows::new(&q, heads, stride, n).unwrap(),
            Rows::new(&kv, seq, stride, n).unwrap(),
        );
        let mut logits = alloc::vec![1.0f32; heads * seq];
        add_dots(qr, kr, heads, &mut logits).unwrap();
        let mut out = alloc::vec![9u16; heads * stride];
        weighted_sums(&logits, kr, heads, &mut out, stride).unwrap();
        for h in 0..heads {
            for t in 0..seq {
                let want: f32 = (0..n)
                    .map(|i| f16_to_f32(q[h * stride + i]) * f16_to_f32(kv[t * stride + i]))
                    .sum();
                assert_eq!(logits[h * seq + t], 1.0 + want);
            }
            for i in 0..stride {
                let want: f32 =
                    (0..seq).map(|t| logits[h * seq + t] * f16_to_f32(kv[t * stride + i])).sum();
                let want = if i < n { f32_to_f16(want) } else { 9 };
                assert_eq!(out[h * stride + i], want, "{h} {i}");
            }
        }
    }

    #[test]
    fn shape_mismatches_are_rejected() {
        let d = [0u16; 64];
        assert!(Rows::new(&d, 4, 16, 16).is_some());
        assert!(Rows::new(&d, 4, 16, 17).is_none());
        assert!(Rows::new(&d, 5, 16, 8).is_none());
        assert!(Rows::new(&d, 0, 16, 8).is_none());
        assert!(Rows::new(&d, 1, 16, 0).is_none());
        assert!(Rows::new(&d, usize::MAX, usize::MAX, 8).is_none());
        assert!(Rows::new(&[0; 300], 1, 300, 257).is_none());

        let (q, k) = (Rows::new(&d, 3, 16, 8).unwrap(), Rows::new(&d, 4, 16, 8).unwrap());
        assert!(add_dots(q, k, 3, &mut [0.0; 12]).is_some());
        assert!(add_dots(q, k, 3, &mut [0.0; 15]).is_none());
        assert!(add_dots(q, k, 3, &mut [0.0; 11]).is_none());
        assert!(add_dots(q, k, 0, &mut [0.0; 12]).is_none());
        assert!(add_dots(q, Rows::new(&d, 4, 16, 16).unwrap(), 3, &mut [0.0; 12]).is_none());
        assert!(weighted_sums(&[0.0; 12], k, 3, &mut [0; 24], 8).is_some());
        assert!(weighted_sums(&[0.0; 15], k, 3, &mut [0; 24], 8).is_none());
        assert!(weighted_sums(&[0.0; 12], k, 3, &mut [0; 23], 8).is_none());
        assert!(weighted_sums(&[], k, 3, &mut [0; 24], 8).is_none());
    }
}
