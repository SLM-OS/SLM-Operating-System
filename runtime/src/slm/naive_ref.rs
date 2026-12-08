//! Naive FP32 reference forward of a Qwen2 or Llama GGUF (#1336, #1431).
//!
//! The independent reference `slm::fixture_check` holds the GPU program to.
//! It is written straight from the formats' definitions, in plain loops,
//! and reads nothing the GPU program or the CPU path computes:
//!
//! - its own GGUF reader (header, metadata, tensor table) over the raw
//!   file bytes, not `slm::gguf`;
//! - its own Q4_K, Q6_K and F16 decoding, from ggml's reference
//!   `dequantize_row_q4_K` / `dequantize_row_q6_K` (`ggml-quants.c`), not
//!   `inference::quant`;
//! - its own RMSNorm, RoPE (angles computed per position in f64, not
//!   `RopeTable`), attention, SwiGLU and LM head, not
//!   `inference::ops_transformer`, `slm::forward` or the GPU program's plan,
//!   arena layout, kernels or `GpuProgram::reference_step`.
//!
//! Every value is FP32 (transcendentals in f64). No activation is rounded
//! to FP16 or Q8_K, so it differs from the CPU path by the CPU path's own
//! rounding (bounded by `GOLDEN_LLAMA_TOLERANCE`, checked on the host by
//! `fixture_check`'s tests) and from a correct GPU program by its FP16
//! intermediates (`GOLDEN_EXACT_TOLERANCE`).
//!
//! It is slow on purpose: every weight row is decoded each time it is used.
//! For the program fixture (hidden 256, vocab 256, one block) a step is
//! about 0.5 M multiply-adds.
//!
//! Only `libm` and `alloc` are shared with the rest of the runtime.
//!
//! The two architectures differ here in what llama.cpp's
//! `llama_model_rope_type` and loader say (#1431):
//!
//! - `qwen2`: RoPE pairs dimension `i` with `i + head_dim/2` (NeoX); Q, K and
//!   V carry biases.
//! - `llama`: RoPE pairs `2i` with `2i + 1` (ggml's "normal" mode; the
//!   converter permuted Q and K for it); no biases; Llama 3 files may carry
//!   `rope_freqs.weight`, one factor per pair that divides its angle
//!   (`rope_scaling.type = llama3`); the head size may come from
//!   `llama.attention.key_length`.

use alloc::vec;
use alloc::vec::Vec;

/// Why the reference could not run.
pub type Error = &'static str;

// ---------------------------------------------------------------------------
// GGUF reader (format: ggml docs/gguf.md, version 3).
// ---------------------------------------------------------------------------

const MAGIC: u32 = 0x4655_4747; // "GGUF"
const T_F32: u32 = 0;
const T_Q4_K: u32 = 12;
const T_Q6_K: u32 = 14;
const Q4_K_BYTES: usize = 144;
const Q6_K_BYTES: usize = 210;
const QK_K: usize = 256;

struct Rd<'a> {
    b: &'a [u8],
    at: usize,
}

impl<'a> Rd<'a> {
    fn take(&mut self, n: usize) -> Result<&'a [u8], Error> {
        let end = self.at.checked_add(n).ok_or("gguf: overflow")?;
        let s = self.b.get(self.at..end).ok_or("gguf: truncated")?;
        self.at = end;
        Ok(s)
    }
    fn u32(&mut self) -> Result<u32, Error> {
        let s = self.take(4)?;
        Ok(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
    }
    fn u64(&mut self) -> Result<u64, Error> {
        let s = self.take(8)?;
        let mut a = [0u8; 8];
        a.copy_from_slice(s);
        Ok(u64::from_le_bytes(a))
    }
    fn str(&mut self) -> Result<&'a [u8], Error> {
        let n = self.u64()? as usize;
        self.take(n)
    }
    /// Skip one metadata value of type `ty`; return it as a scalar when it
    /// is a u32 or f32 (the only kinds read here).
    fn value(&mut self, ty: u32) -> Result<Scalar, Error> {
        Ok(match ty {
            0 | 1 | 7 => {
                self.take(1)?;
                Scalar::None
            }
            2 | 3 => {
                self.take(2)?;
                Scalar::None
            }
            4 | 5 => Scalar::U32(self.u32()?),
            6 => Scalar::F32(f32::from_bits(self.u32()?)),
            8 => {
                self.str()?;
                Scalar::None
            }
            9 => {
                let et = self.u32()?;
                let n = self.u64()?;
                for _ in 0..n {
                    self.value(et)?;
                }
                Scalar::None
            }
            10 | 11 | 12 => {
                self.take(8)?;
                Scalar::None
            }
            _ => return Err("gguf: unknown metadata type"),
        })
    }
}

#[derive(Clone, Copy)]
enum Scalar {
    None,
    U32(u32),
    F32(f32),
}

struct Tensor<'a> {
    name: &'a [u8],
    ty: u32,
    dims: Vec<u64>,
    data: &'a [u8],
}

/// The architectures the reference runs.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Arch {
    Qwen2,
    Llama,
}

/// The shape a forward needs, from the GGUF's `qwen2.*` or `llama.*`
/// metadata.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Shape {
    pub arch: Arch,
    pub layers: usize,
    pub hidden: usize,
    pub heads: usize,
    pub kv_heads: usize,
    /// Per-head size: `<arch>.attention.key_length`, else hidden / heads.
    pub head_dim: usize,
    pub ffn: usize,
    pub vocab: usize,
    pub rope_base: f32,
    pub eps: f32,
}

/// A parsed model: its shape and tensors, borrowing the file bytes.
pub struct Model<'a> {
    pub shape: Shape,
    tensors: Vec<Tensor<'a>>,
}

impl<'a> Model<'a> {
    /// Parse a GGUF v3 file of architecture `qwen2` or `llama`.
    pub fn parse(b: &'a [u8]) -> Result<Self, Error> {
        let mut r = Rd { b, at: 0 };
        if r.u32()? != MAGIC {
            return Err("gguf: bad magic");
        }
        if r.u32()? != 3 {
            return Err("gguf: not version 3");
        }
        let n_tensors = r.u64()? as usize;
        let n_kv = r.u64()? as usize;
        let mut align = 32usize;
        let (mut layers, mut hidden, mut heads, mut kv_heads, mut ffn) = (0u32, 0u32, 0u32, 0u32, 0u32);
        let (mut key_length, mut rope_dims) = (0u32, 0u32);
        let mut rope_base = 10_000.0f32;
        // The RMSNorm epsilon when the key is absent (llama.cpp's Qwen2
        // default; Llama files always carry it).
        let mut eps = 1.0e-6f32;
        let mut arch = None;
        // Keys are `<arch>.<field>`; the architecture key may come after
        // them, so keep the arch-specific scalars and resolve them below.
        let mut scalars: Vec<(&[u8], Scalar)> = Vec::new();
        for _ in 0..n_kv {
            let key = r.str()?;
            let ty = r.u32()?;
            if key == b"general.architecture" && ty == 8 {
                arch = match r.str()? {
                    b"qwen2" => Some(Arch::Qwen2),
                    b"llama" => Some(Arch::Llama),
                    _ => return Err("gguf: neither qwen2 nor llama"),
                };
                continue;
            }
            let v = r.value(ty)?;
            if key == b"general.alignment" {
                if let Scalar::U32(x) = v {
                    align = x as usize;
                }
                continue;
            }
            scalars.push((key, v));
        }
        let arch = arch.ok_or("gguf: no general.architecture")?;
        let prefix: &[u8] = match arch {
            Arch::Qwen2 => b"qwen2.",
            Arch::Llama => b"llama.",
        };
        for (key, v) in scalars {
            let Some(field) = key.strip_prefix(prefix) else { continue };
            match (field, v) {
                (b"block_count", Scalar::U32(x)) => layers = x,
                (b"embedding_length", Scalar::U32(x)) => hidden = x,
                (b"attention.head_count", Scalar::U32(x)) => heads = x,
                (b"attention.head_count_kv", Scalar::U32(x)) => kv_heads = x,
                (b"attention.key_length", Scalar::U32(x)) => key_length = x,
                (b"rope.dimension_count", Scalar::U32(x)) => rope_dims = x,
                (b"feed_forward_length", Scalar::U32(x)) => ffn = x,
                (b"rope.freq_base", Scalar::F32(x)) => rope_base = x,
                (b"attention.layer_norm_rms_epsilon", Scalar::F32(x)) => eps = x,
                _ => {}
            }
        }
        struct Info<'a> {
            name: &'a [u8],
            ty: u32,
            dims: Vec<u64>,
            off: u64,
        }
        let mut infos = Vec::with_capacity(n_tensors);
        for _ in 0..n_tensors {
            let name = r.str()?;
            let nd = r.u32()? as usize;
            if nd > 4 {
                return Err("gguf: too many dims");
            }
            let mut dims = Vec::with_capacity(nd);
            for _ in 0..nd {
                dims.push(r.u64()?);
            }
            let ty = r.u32()?;
            let off = r.u64()?;
            infos.push(Info { name, ty, dims, off });
        }
        if align == 0 {
            return Err("gguf: zero alignment");
        }
        let start = r.at.div_ceil(align) * align;
        let mut tensors = Vec::with_capacity(n_tensors);
        for i in infos {
            let elems: u64 = i.dims.iter().product();
            let elems = elems as usize;
            let len = match i.ty {
                T_F32 => elems * 4,
                T_Q4_K => elems / QK_K * Q4_K_BYTES,
                T_Q6_K => elems / QK_K * Q6_K_BYTES,
                _ => return Err("gguf: tensor type not supported by the naive reference"),
            };
            if i.ty != T_F32 && elems % QK_K != 0 {
                return Err("gguf: quantized row not whole blocks");
            }
            let s = start.checked_add(i.off as usize).ok_or("gguf: overflow")?;
            let data = b.get(s..s + len).ok_or("gguf: tensor out of file")?;
            tensors.push(Tensor { name: i.name, ty: i.ty, dims: i.dims, data });
        }
        let vocab = tensors
            .iter()
            .find(|t| t.name == b"token_embd.weight")
            .and_then(|t| t.dims.get(1).copied())
            .ok_or("gguf: no token_embd.weight")? as usize;
        if heads == 0 || kv_heads == 0 || heads % kv_heads != 0 {
            return Err("gguf: bad head counts");
        }
        let head_dim = if key_length != 0 {
            key_length
        } else if hidden % heads == 0 {
            hidden / heads
        } else {
            return Err("gguf: bad head counts");
        };
        if head_dim == 0 || head_dim % 2 != 0 {
            return Err("gguf: head size not even");
        }
        // Every dimension of a head rotates, as in both architectures here.
        if rope_dims != 0 && rope_dims != head_dim {
            return Err("gguf: partial rotary not supported by the naive reference");
        }
        let shape = Shape {
            arch,
            layers: layers as usize,
            hidden: hidden as usize,
            heads: heads as usize,
            kv_heads: kv_heads as usize,
            head_dim: head_dim as usize,
            ffn: ffn as usize,
            vocab,
            rope_base,
            eps,
        };
        Ok(Model { shape, tensors })
    }

    fn tensor(&self, name: &[u8]) -> Result<&Tensor<'a>, Error> {
        self.tensors.iter().find(|t| t.name == name).ok_or("naive: tensor missing")
    }

    fn layer_tensor(&self, l: usize, suffix: &str) -> Result<&Tensor<'a>, Error> {
        let mut n: Vec<u8> = Vec::with_capacity(32);
        n.extend_from_slice(b"blk.");
        let mut digits = [0u8; 20];
        let mut k = digits.len();
        let mut v = l;
        loop {
            k -= 1;
            digits[k] = b'0' + (v % 10) as u8;
            v /= 10;
            if v == 0 {
                break;
            }
        }
        n.extend_from_slice(&digits[k..]);
        n.push(b'.');
        n.extend_from_slice(suffix.as_bytes());
        self.tensor(&n)
    }
}

// ---------------------------------------------------------------------------
// Decoding (ggml-quants.c reference dequantizers, written out again).
// ---------------------------------------------------------------------------

/// IEEE 754 half to single.
fn half(h: u16) -> f32 {
    let sign = if h & 0x8000 != 0 { -1.0f32 } else { 1.0 };
    let e = ((h >> 10) & 0x1f) as i32;
    let m = (h & 0x3ff) as f32;
    if e == 0 {
        sign * m * (1.0 / 16_777_216.0) // m * 2^-24
    } else if e == 31 {
        if m == 0.0 { sign * f32::INFINITY } else { f32::NAN }
    } else {
        sign * (1.0 + m / 1024.0) * pow2(e - 15)
    }
}

fn pow2(e: i32) -> f32 {
    let mut r = 1.0f32;
    if e >= 0 {
        for _ in 0..e {
            r *= 2.0;
        }
    } else {
        for _ in 0..-e {
            r *= 0.5;
        }
    }
    r
}

fn le16(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}

/// One Q4_K super-block (144 bytes) into 256 values.
fn q4k_block(b: &[u8], y: &mut [f32]) {
    let d = half(le16(b, 0));
    let dmin = half(le16(b, 2));
    let sc = &b[4..16];
    let q = &b[16..144];
    // get_scale_min_k4: 6-bit scale and min of sub-block j (0..8).
    let scale_min = |j: usize| -> (f32, f32) {
        if j < 4 {
            ((sc[j] & 63) as f32, (sc[j + 4] & 63) as f32)
        } else {
            (
                ((sc[j + 4] & 0x0f) | ((sc[j - 4] >> 6) << 4)) as f32,
                ((sc[j + 4] >> 4) | ((sc[j] >> 6) << 4)) as f32,
            )
        }
    };
    for g in 0..4 {
        let (s1, m1) = scale_min(2 * g);
        let (s2, m2) = scale_min(2 * g + 1);
        let qs = &q[32 * g..32 * g + 32];
        for l in 0..32 {
            y[64 * g + l] = d * s1 * (qs[l] & 0x0f) as f32 - dmin * m1;
            y[64 * g + 32 + l] = d * s2 * (qs[l] >> 4) as f32 - dmin * m2;
        }
    }
}

/// One Q6_K super-block (210 bytes: ql[128], qh[64], scales[16], d) into
/// 256 values.
fn q6k_block(b: &[u8], y: &mut [f32]) {
    let d = half(le16(b, 208));
    for half_ in 0..2 {
        let ql = &b[64 * half_..64 * half_ + 64];
        let qh = &b[128 + 32 * half_..128 + 32 * half_ + 32];
        let sc = &b[192 + 8 * half_..192 + 8 * half_ + 8];
        let out = &mut y[128 * half_..128 * half_ + 128];
        for l in 0..32 {
            let is = l / 16;
            let q1 = ((ql[l] & 0x0f) | ((qh[l] & 3) << 4)) as i32 - 32;
            let q2 = ((ql[l + 32] & 0x0f) | (((qh[l] >> 2) & 3) << 4)) as i32 - 32;
            let q3 = ((ql[l] >> 4) | (((qh[l] >> 4) & 3) << 4)) as i32 - 32;
            let q4 = ((ql[l + 32] >> 4) | (((qh[l] >> 6) & 3) << 4)) as i32 - 32;
            out[l] = d * (sc[is] as i8) as f32 * q1 as f32;
            out[l + 32] = d * (sc[is + 2] as i8) as f32 * q2 as f32;
            out[l + 64] = d * (sc[is + 4] as i8) as f32 * q3 as f32;
            out[l + 96] = d * (sc[is + 6] as i8) as f32 * q4 as f32;
        }
    }
}

/// Row `r` of a 2-D tensor with `k` columns, decoded into `out` (len `k`).
fn row(t: &Tensor<'_>, r: usize, out: &mut [f32]) -> Result<(), Error> {
    let k = out.len();
    if t.dims.first().copied() != Some(k as u64) {
        return Err("naive: row width mismatch");
    }
    if t.dims.get(1).copied().unwrap_or(1) <= r as u64 {
        return Err("naive: row out of range");
    }
    match t.ty {
        T_F32 => {
            for (i, o) in out.iter_mut().enumerate() {
                let at = (r * k + i) * 4;
                *o = f32::from_le_bytes([t.data[at], t.data[at + 1], t.data[at + 2], t.data[at + 3]]);
            }
        }
        T_Q4_K | T_Q6_K => {
            let bb = if t.ty == T_Q4_K { Q4_K_BYTES } else { Q6_K_BYTES };
            let row_bytes = k / QK_K * bb;
            let rb = &t.data[r * row_bytes..(r + 1) * row_bytes];
            for blk in 0..k / QK_K {
                let src = &rb[blk * bb..(blk + 1) * bb];
                let dst = &mut out[blk * QK_K..(blk + 1) * QK_K];
                if t.ty == T_Q4_K { q4k_block(src, dst) } else { q6k_block(src, dst) }
            }
        }
        _ => return Err("naive: tensor type"),
    }
    Ok(())
}

/// A 1-D F32 tensor of length `n`.
fn vector(t: &Tensor<'_>, n: usize) -> Result<Vec<f32>, Error> {
    if t.ty != T_F32 || t.dims.as_slice() != [n as u64] {
        return Err("naive: vector shape");
    }
    let mut v = vec![0.0f32; n];
    row(&Tensor { name: t.name, ty: t.ty, dims: vec![n as u64], data: t.data }, 0, &mut v)?;
    Ok(v)
}

/// `y = W x` for `W` with GGUF dims `[x.len(), y.len()]`: output `i` is row
/// `i` of `W` dotted with `x`, accumulated in f64.
fn matvec(w: &Tensor<'_>, x: &[f32], y: &mut [f32]) -> Result<(), Error> {
    if w.dims.as_slice() != [x.len() as u64, y.len() as u64] {
        return Err("naive: matrix shape");
    }
    let mut r = vec![0.0f32; x.len()];
    for (i, yi) in y.iter_mut().enumerate() {
        row(w, i, &mut r)?;
        let mut acc = 0.0f64;
        for (a, b) in r.iter().zip(x) {
            acc += *a as f64 * *b as f64;
        }
        *yi = acc as f32;
    }
    Ok(())
}

fn rmsnorm(x: &[f32], w: &[f32], eps: f32, out: &mut [f32]) {
    let mut ss = 0.0f64;
    for v in x {
        ss += *v as f64 * *v as f64;
    }
    let inv = 1.0 / libm::sqrt(ss / x.len() as f64 + eps as f64);
    for i in 0..x.len() {
        out[i] = (x[i] as f64 * inv) as f32 * w[i];
    }
}

/// RoPE of one head. Pair `i` is rotated by
/// `pos * base^(-2i/head_dim) / factor[i]` (no factors: 1). Qwen2 (GPT-NeoX
/// style) pairs dimension `i` with `i + head_dim/2`; Llama pairs `2i` with
/// `2i + 1`.
fn rope(v: &mut [f32], pos: usize, base: f32, arch: Arch, factors: Option<&[f32]>) {
    let hd = v.len();
    let half_ = hd / 2;
    for i in 0..half_ {
        let mut theta = pos as f64 * libm::pow(base as f64, -2.0 * i as f64 / hd as f64);
        if let Some(f) = factors {
            theta /= f[i] as f64;
        }
        let (s, c) = (libm::sin(theta), libm::cos(theta));
        let (ia, ib) = match arch {
            Arch::Qwen2 => (i, i + half_),
            Arch::Llama => (2 * i, 2 * i + 1),
        };
        let (a, b) = (v[ia] as f64, v[ib] as f64);
        v[ia] = (a * c - b * s) as f32;
        v[ib] = (a * s + b * c) as f32;
    }
}

// ---------------------------------------------------------------------------
// Forward.
// ---------------------------------------------------------------------------

/// Greedy decode: feed `prompt` from position 0, then pick `picks.len()`
/// tokens, each fed back. `first` gets the logits after the prompt (the
/// first pick's). `gaps` gets each pick's top-2 logit gap.
pub fn greedy(
    gguf: &[u8],
    prompt: &[u32],
    picks: &mut [u32],
    gaps: &mut [f32],
    first: &mut Vec<f32>,
) -> Result<(), Error> {
    let m = Model::parse(gguf)?;
    let s = m.shape;
    let hd = s.head_dim;
    let q_dim = hd * s.heads;
    let kv_dim = hd * s.kv_heads;
    // Llama 3's per-pair frequency factors, if the file has them.
    let factors = match m.tensor(b"rope_freqs.weight") {
        Ok(t) => {
            if t.ty != T_F32 || t.dims.len() != 1 || t.dims[0] as usize != hd / 2 {
                return Err("naive: rope_freqs is not F32 of head_dim / 2");
            }
            Some(vector(t, hd / 2)?)
        }
        Err(_) => None,
    };
    let group = s.heads / s.kv_heads;
    let n_pos = prompt.len() + picks.len();
    let mut kc = vec![vec![0.0f32; n_pos * kv_dim]; s.layers];
    let mut vc = vec![vec![0.0f32; n_pos * kv_dim]; s.layers];
    let embd = m.tensor(b"token_embd.weight")?;
    // Tied LM head unless the file has its own.
    let head = m.tensor(b"output.weight").unwrap_or(embd);
    let out_norm = vector(m.tensor(b"output_norm.weight")?, s.hidden)?;

    let mut logits = vec![0.0f32; s.vocab];
    let mut x = vec![0.0f32; s.hidden];
    let mut xn = vec![0.0f32; s.hidden];
    let mut q = vec![0.0f32; q_dim];
    let mut k = vec![0.0f32; kv_dim];
    let mut v = vec![0.0f32; kv_dim];
    let mut att = vec![0.0f32; q_dim];
    let mut o = vec![0.0f32; s.hidden];
    let mut g = vec![0.0f32; s.ffn];
    let mut u = vec![0.0f32; s.ffn];
    let mut dn = vec![0.0f32; s.hidden];
    let mut score = vec![0.0f64; n_pos];

    let mut step = |tok: u32, pos: usize, logits: &mut [f32]| -> Result<(), Error> {
        if tok as usize >= s.vocab {
            return Err("naive: token out of vocab");
        }
        row(embd, tok as usize, &mut x)?;
        for l in 0..s.layers {
            rmsnorm(&x, &vector(m.layer_tensor(l, "attn_norm.weight")?, s.hidden)?, s.eps, &mut xn);
            for (w, b, y) in [
                ("attn_q.weight", "attn_q.bias", &mut q),
                ("attn_k.weight", "attn_k.bias", &mut k),
                ("attn_v.weight", "attn_v.bias", &mut v),
            ] {
                matvec(m.layer_tensor(l, w)?, &xn, y)?;
                if let Ok(bt) = m.layer_tensor(l, b) {
                    let bias = vector(bt, y.len())?;
                    for (yi, bi) in y.iter_mut().zip(&bias) {
                        *yi += *bi;
                    }
                }
            }
            for h in 0..s.heads {
                rope(&mut q[h * hd..(h + 1) * hd], pos, s.rope_base, s.arch, factors.as_deref());
            }
            for h in 0..s.kv_heads {
                rope(&mut k[h * hd..(h + 1) * hd], pos, s.rope_base, s.arch, factors.as_deref());
            }
            kc[l][pos * kv_dim..(pos + 1) * kv_dim].copy_from_slice(&k);
            vc[l][pos * kv_dim..(pos + 1) * kv_dim].copy_from_slice(&v);
            let scale = 1.0 / libm::sqrt(hd as f64);
            for h in 0..s.heads {
                let kvh = h / group;
                let qh = &q[h * hd..(h + 1) * hd];
                let mut mx = f64::NEG_INFINITY;
                for j in 0..=pos {
                    let kj = &kc[l][j * kv_dim + kvh * hd..j * kv_dim + (kvh + 1) * hd];
                    let mut d = 0.0f64;
                    for e in 0..hd {
                        d += qh[e] as f64 * kj[e] as f64;
                    }
                    score[j] = d * scale;
                    mx = mx.max(score[j]);
                }
                let mut sum = 0.0f64;
                for sj in score.iter_mut().take(pos + 1) {
                    *sj = libm::exp(*sj - mx);
                    sum += *sj;
                }
                for e in 0..hd {
                    let mut acc = 0.0f64;
                    for j in 0..=pos {
                        acc += score[j] * vc[l][j * kv_dim + kvh * hd + e] as f64;
                    }
                    att[h * hd + e] = (acc / sum) as f32;
                }
            }
            matvec(m.layer_tensor(l, "attn_output.weight")?, &att, &mut o)?;
            for i in 0..s.hidden {
                x[i] += o[i];
            }
            rmsnorm(&x, &vector(m.layer_tensor(l, "ffn_norm.weight")?, s.hidden)?, s.eps, &mut xn);
            matvec(m.layer_tensor(l, "ffn_gate.weight")?, &xn, &mut g)?;
            matvec(m.layer_tensor(l, "ffn_up.weight")?, &xn, &mut u)?;
            for i in 0..s.ffn {
                let gi = g[i] as f64;
                g[i] = (gi / (1.0 + libm::exp(-gi)) * u[i] as f64) as f32;
            }
            matvec(m.layer_tensor(l, "ffn_down.weight")?, &g, &mut dn)?;
            for i in 0..s.hidden {
                x[i] += dn[i];
            }
        }
        rmsnorm(&x, &out_norm, s.eps, &mut xn);
        matvec(head, &xn, logits)
    };

    for (pos, &t) in prompt.iter().enumerate() {
        step(t, pos, &mut logits)?;
    }
    for i in 0..picks.len() {
        let (best, gap) = top2(&logits);
        if i == 0 {
            first.clear();
            first.extend_from_slice(&logits);
        }
        picks[i] = best;
        gaps[i] = gap;
        if i + 1 < picks.len() {
            step(best, prompt.len() + i, &mut logits)?;
        }
    }
    Ok(())
}

/// Index of the largest logit (lowest index on a tie) and its lead over
/// the runner-up.
fn top2(l: &[f32]) -> (u32, f32) {
    let mut b = 0usize;
    for i in 1..l.len() {
        if l[i] > l[b] {
            b = i;
        }
    }
    let mut second = f32::NEG_INFINITY;
    for (i, &x) in l.iter().enumerate() {
        if i != b && x > second {
            second = x;
        }
    }
    (b as u32, l[b] - second)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn half_decodes_known_values() {
        assert_eq!(half(0x3c00), 1.0);
        assert_eq!(half(0xc000), -2.0);
        assert_eq!(half(0x3800), 0.5);
        assert_eq!(half(0x0001), 1.0 / 16_777_216.0);
        assert_eq!(half(0x7bff), 65504.0);
        assert_eq!(half(0x0000), 0.0);
    }

    /// One Q4_K block by hand: d = 1, dmin = 0.5, sub-block 0 scale 2 min 4,
    /// sub-block 1 scale 3 min 6, nibbles 5 (low) and 7 (high).
    #[test]
    fn q4k_block_by_hand() {
        let mut b = [0u8; Q4_K_BYTES];
        b[0..2].copy_from_slice(&0x3c00u16.to_le_bytes());
        b[2..4].copy_from_slice(&0x3800u16.to_le_bytes());
        b[4] = 2; // scale j=0
        b[5] = 3; // scale j=1
        b[8] = 4; // min j=0
        b[9] = 6; // min j=1
        for q in &mut b[16..48] {
            *q = 0x75;
        }
        let mut y = [0.0f32; QK_K];
        q4k_block(&b, &mut y);
        assert_eq!(y[0], 2.0 * 5.0 - 0.5 * 4.0);
        assert_eq!(y[32], 3.0 * 7.0 - 0.5 * 6.0);
        // Sub-blocks 2.. have scale 0, min 0.
        assert_eq!(y[64], 0.0);
    }

    /// The upper sub-blocks' 6-bit scales: low nibble from scales[j+4],
    /// top two bits from scales[j-4].
    #[test]
    fn q4k_upper_scale_packing() {
        let mut b = [0u8; Q4_K_BYTES];
        b[0..2].copy_from_slice(&0x3c00u16.to_le_bytes());
        // j = 4: scale = (sc[8] & 15) | (sc[0] >> 6) << 4 = 1 | 1<<4 = 17.
        b[4] = 0x40;
        b[4 + 8] = 0x01;
        for q in &mut b[16 + 64..16 + 96] {
            *q = 0x01;
        }
        let mut y = [0.0f32; QK_K];
        q4k_block(&b, &mut y);
        assert_eq!(y[128], 17.0);
    }

    /// One Q6_K block by hand: d = 1, scale[0] = -2, q = 1 (stored 33).
    #[test]
    fn q6k_block_by_hand() {
        let mut b = [0u8; Q6_K_BYTES];
        b[208..210].copy_from_slice(&0x3c00u16.to_le_bytes());
        b[192] = (-2i8) as u8;
        b[0] = 0x01; // low 4 bits of q[0] = 1
        b[128] = 0x02; // qh bits 0-1 of q[0] = 2 -> q = 1 | 2<<4 = 33
        let mut y = [0.0f32; QK_K];
        q6k_block(&b, &mut y);
        assert_eq!(y[0], -2.0 * (33 - 32) as f32);
    }

    #[test]
    fn rope_rotates_pairs_half_apart() {
        let mut v = [1.0f32, 0.0, 0.0, 0.0];
        rope(&mut v, 0, 10_000.0, Arch::Qwen2, None);
        assert_eq!(v, [1.0, 0.0, 0.0, 0.0]);
        let mut v = [1.0f32, 0.0, 0.0, 0.0];
        rope(&mut v, 1, 10_000.0, Arch::Qwen2, None);
        // Dimension 0 pairs with 2, angle 1 rad.
        assert!((v[0] - libm::cos(1.0) as f32).abs() < 1e-6);
        assert!((v[2] - libm::sin(1.0) as f32).abs() < 1e-6);
        assert_eq!(v[1], 0.0);
    }

    /// Llama: dimension 0 pairs with 1 (#1431), and a frequency factor
    /// divides the angle: pair 1 of head size 4 at position 100, base 10000,
    /// has angle 100 * 10000^(-1/2) = 1, which a factor of 4 makes 0.25.
    #[test]
    fn rope_llama_pairs_adjacent_and_divides_by_the_factor() {
        let mut v = [1.0f32, 0.0, 0.0, 0.0];
        rope(&mut v, 1, 10_000.0, Arch::Llama, None);
        assert!((v[0] - libm::cos(1.0) as f32).abs() < 1e-6);
        assert!((v[1] - libm::sin(1.0) as f32).abs() < 1e-6);
        assert_eq!(v[2], 0.0);
        let mut v = [0.0f32, 0.0, 1.0, 0.0];
        rope(&mut v, 100, 10_000.0, Arch::Llama, Some(&[1.0, 4.0]));
        assert!((v[2] - libm::cos(0.25) as f32).abs() < 1e-6);
        assert!((v[3] - libm::sin(0.25) as f32).abs() < 1e-6);
    }

    #[test]
    fn top2_lowest_index_on_tie() {
        assert_eq!(top2(&[1.0, 3.0, 3.0, 0.0]), (1, 0.0));
        assert_eq!(top2(&[0.0, 2.5, 1.0]), (1, 1.5));
    }
}
