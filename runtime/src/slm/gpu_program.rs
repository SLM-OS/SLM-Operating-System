//! The whole forward pass as one GPU command stream (#475,
//! `docs/adr/0003-slm-gpu-graph.md`).
//!
//! At `slm launch` this module turns a loaded model into a [`Plan`]: every
//! launch of a forward step, which buffer it reads and writes, and where a
//! barrier is needed. `kernel/gpu/slm_prog.c` encodes the plan into QMDs,
//! cbufs and one pushbuffer. A step then only:
//!
//! 1. writes the token ids and positions into the step page, which the
//!    embedding, RoPE and attention kernels read;
//! 2. patches the cbufs that depend on the position: K and V output
//!    pointers, RoPE on K;
//! 3. submits one GPFIFO entry and waits without holding a lock;
//! 4. reads the last position's logits after one L2 evict.
//!
//! Only a prompt's last step needs its logits. The earlier ones run a second,
//! shorter pushbuffer that ends once the last layer's K and V are in the
//! cache, and read nothing back ([`GpuProgram::run_no_logits`], #1166, #1744).
//!
//! KV append is not a separate op: the K and V projections write straight
//! into the cache slot of the current position, so nothing is copied.
//!
//! `forward_one` stays the reference path. Tests run the plan through a
//! software GPU ([`soft`]) and compare with llama.cpp's logits, the same
//! comparison `slm gpu golden` runs on hardware.

use alloc::boxed::Box;
use alloc::string::String;
use alloc::vec::Vec;
use core::fmt::Write as _;

use crate::slm::gguf::{f16_to_f32, f32_to_f16, GgmlType};
use crate::inference::gpu_slm::Tier;
use crate::slm::registry::LoadedSlm;
use crate::slm::telemetry::{OpClass, PlanFacts, OP_CLASSES};

/// Keep in step with `enum slm_prog_kernel`.
#[repr(u32)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kernel {
    RmsNorm = 0,
    Rope = 1,
    SwiGlu = 2,
    Gqa = 3,
    MmQ4k = 4,
    MmQ6k = 5,
    Add = 6,
    EmbedQ4k = 7,
    EmbedQ6k = 8,
}

/// Keep in step with `struct slm_prog_op`.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ProgOp {
    pub kernel: u32,
    pub rows: u32,
    pub dim: [u32; 4],
    pub ptr: [u64; 5],
    pub scal: [u32; 2],
}

const _: () = assert!(core::mem::size_of::<ProgOp>() == 72);

#[repr(C)]
pub struct OpenArgs {
    pub weights: *const u8,
    pub weights_bytes: u64,
    pub data_bytes: u64,
    pub step_bytes: u32,
    pub max_launches: [u32; 2],
    pub flags: u32,
    pub barrier: u32,
}

#[repr(C)]
#[derive(Default)]
pub struct OpenOut {
    pub handle: i32,
    pub weights_big: u32,
    pub weights_gpu_va: u64,
    pub data_gpu_va: u64,
    pub step_gpu_va: u64,
    pub data_cpu: usize,
    pub step_cpu: usize,
    pub weights_map_us: u64,
    pub table_pages_added: u32,
    pub pad: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct RunStats {
    pub gpu_ns: u64,
    pub wait_us: u64,
    pub evict_us: u64,
}

pub const ERR_NO_BACKEND: i32 = -1;
pub const ERR_NO_KERNEL: i32 = -5;
/// `SLM_PROG_ERR_RECOVERED`: the step timed out and the channel was
/// recovered (#1171). The program is dead; a new one can be built.
pub const ERR_RECOVERED: i32 = -12;

pub const FLAG_LEAN_QMD: u32 = 1;
pub const FLAG_PROFILE: u32 = 2;
/// Run matmuls on the SIMT kernels (plan decision M6-D4's reference).
pub const FLAG_SIMT: u32 = 4;
/// The decode program waits on a semaphore nobody releases.
pub const FLAG_INJECT_HANG: u32 = 8;
/// The first decode op writes to an unmapped GPU address: an MMU fault.
pub const FLAG_INJECT_FAULT: u32 = 16;
const UNMAPPED_VA: u64 = 0x1F_0000_0000;

const MM_OUT_F16: u32 = 1;
const MM_SIMT: u32 = 1;
/// `scal[0]` of a RoPE op: interleaved pairs, kernel `slm_rope_norm`
/// (`SLM_PROG_ROPE_NORM`, #1431). Clear: half-split, kernel `slm_rope`.
pub const ROPE_NORM: u32 = 1;
/// Agreement with llama.cpp on `tiny_qwen2`: llama.cpp quantizes activations
/// to Q8_K, which the kernels don't, and that accounts for up to about 1.43.
pub const GOLDEN_LLAMA_TOLERANCE: f32 = 1.5;
/// Agreement with the CPU reference using exact dot products.
pub const GOLDEN_EXACT_TOLERANCE: f32 = 0.1;
/// The RMSNorm chain bench's epsilon, not a model's: a model's comes from
/// its GGUF (`ModelDesc::rms_eps`, #1468).
const BENCH_RMS_EPS: f32 = crate::slm::gguf::DEFAULT_RMS_NORM_EPS;
/// Keep in step with `slm_prog_encode` and `Q4K_TILE_ROWS` in the kernels.
const MM_TILE_ROWS: u64 = 15;
/// Most rows of a step whose matmuls can't all run on the pf kernels (#1744):
/// the others in `slm_prog.c` take no more.
const SHORT_STEP_ROWS: u32 = 64;

/// Rows of the next step of a prompt with `left` tokens to go (#1744): all
/// that fit, except that 65 is cut at 64, and 129 to 193 at 128. The matmul
/// kernels take x in groups of 64 or 128 rows, so a group with few rows costs
/// as much as a full one. On jetson-nano-2 no measured length of either
/// benchmark model is more than 1.7 ms from its best cut with this rule; the
/// other rules tried came to 4.5 or more (docs/evidence/ttft-1744/kernels/).
pub fn prompt_step_rows(left: usize, max_batch: usize) -> usize {
    if left > max_batch {
        return max_batch;
    }
    match left {
        65 => 64,
        129..=193 => 128,
        _ => left,
    }
}

/// Put in `logits[0]` before a step whose logits are read. A NaN no kernel
/// produces (GPU arithmetic gives the default NaN), so finding it afterwards
/// means the LM head never wrote and the rest of the buffer is an older
/// step's (#1166).
const LOGITS_UNWRITTEN: u32 = 0x7FC5_1A5E;
const ERR_NO_LOGITS: &str = "GPU step wrote no logits";

extern "C" {
    fn slm_prog_available() -> i32;
    fn slm_prog_unavailable_reason() -> *const core::ffi::c_char;
    fn slm_prog_open(a: *const OpenArgs, out: *mut OpenOut) -> i32;
    fn slm_prog_close(h: i32);
    fn slm_prog_add(h: i32, shape: u32, op: *const ProgOp) -> i32;
    fn slm_prog_barrier(h: i32, shape: u32) -> i32;
    fn slm_prog_mark(h: i32, shape: u32) -> i32;
    fn slm_prog_cut(h: i32, shape: u32) -> i32;
    fn slm_prog_finish(h: i32, shape: u32) -> i32;
    fn slm_prog_patch(h: i32, shape: u32, idx: u32, op: *const ProgOp) -> i32;
    fn slm_prog_update(h: i32, shape: u32, idx: u32, op: *const ProgOp) -> i32;
    fn slm_prog_clean(h: i32, p: *const u8, len: usize);
    fn slm_prog_invalidate(h: i32, p: *const u8, len: usize);
    fn slm_prog_run(h: i32, shape: u32, stats: *mut RunStats) -> i32;
    fn slm_prog_run_cut(h: i32, shape: u32, stats: *mut RunStats) -> i32;
    fn slm_prog_run_marked(h: i32, shape: u32, stats: *mut RunStats, ns: *mut u64, cap: u32) -> i32;
    fn slm_prog_max_batch(simt: bool) -> u32;
    fn slm_prog_profile(h: i32, shape: u32, ns: *mut u64, cap: u32) -> u32;
    fn slm_prog_sm_config(h: i32, shape: u32, idx: u32) -> u32;
}

// ---------------------------------------------------------------------------
// Model description
// ---------------------------------------------------------------------------

/// Dimensions the plan and the arena depend on.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Dims {
    pub layers: u32,
    pub hidden: u32,
    pub intermediate: u32,
    pub head_dim: u32,
    pub n_head: u32,
    pub n_head_kv: u32,
    pub vocab: u32,
}

#[derive(Clone, Copy, Debug)]
pub struct Matmul {
    pub kernel: Kernel,
    pub w_off: u64,
    /// File offset of an FP32 bias, or none.
    pub bias_off: Option<u64>,
}

#[derive(Clone, Copy, Debug)]
pub struct LayerDesc {
    pub q: Matmul,
    pub k: Matmul,
    pub v: Matmul,
    pub o: Matmul,
    pub gate: Matmul,
    pub up: Matmul,
    pub down: Matmul,
}

#[derive(Clone, Debug)]
pub struct ModelDesc {
    pub dims: Dims,
    pub layers: Vec<LayerDesc>,
    pub lm_head: Matmul,
    pub embed: Matmul,
    /// File offsets of the FP32 gammas: per layer attention, feed-forward.
    pub norms: Vec<(u64, u64)>,
    pub out_norm: u64,
    /// RoPE pairs `(2i, 2i+1)` (the `llama` architecture) rather than
    /// `(i, i + hd/2)` (qwen2): sent to `slm_prog.c` as [`ROPE_NORM`] (#1431).
    pub rope_interleaved: bool,
    /// RMSNorm epsilon (`ArchInfo::rms_norm_eps`, #1468): every RMSNorm op's
    /// `scal[0]`.
    pub rms_eps: f32,
}

/// Whether `slm_prog.c` runs GQA on the HMMA kernels: the rule of its
/// `gqa_sass`, head dim 128 (#1167) or 64 (#1488) and every query head in a
/// whole group.
pub fn gqa_on_hmma(n_head: u32, n_head_kv: u32, head_dim: u32) -> bool {
    matches!(head_dim, 64 | 128) && n_head != 0 && n_head_kv != 0 && n_head % n_head_kv == 0
}

fn mm_kernel(t: GgmlType) -> Option<Kernel> {
    match t.0 {
        x if x == GgmlType::Q4_K.0 => Some(Kernel::MmQ4k),
        x if x == GgmlType::Q6_K.0 => Some(Kernel::MmQ6k),
        _ => None,
    }
}

impl ModelDesc {
    /// Whether every matmul of a prompt step can run on the pf kernels, with
    /// the weights at address `base`: `pf_weights_ok` in `slm_prog.c`, which
    /// sees the GPU address (the same offset in its page). GGUF aligns tensors
    /// to 32 bytes unless the file says otherwise. The LM head runs one row.
    fn weights_fit_long_steps(&self, base: u64) -> bool {
        self.layers.iter().flat_map(|l| [l.q, l.k, l.v, l.o, l.gate, l.up, l.down]).all(|m| {
            let align = if m.kernel as u32 == Kernel::MmQ6k as u32 { 2 } else { 16 };
            base.wrapping_add(m.w_off) % align == 0
        })
    }

    /// Read every tensor's type and file offset. `Err` names what this
    /// program can't run; the session then stays on the CPU.
    pub fn from_slm(slm: &LoadedSlm, vocab: u32) -> Result<Self, &'static str> {
        let a = slm.arch();
        if a.block_count == 0
            || a.head_dim == 0
            || a.head_count == 0
            || a.head_count_kv == 0
            || a.head_count % a.head_count_kv != 0
            || a.head_dim % 2 != 0
        {
            return Err("unsupported model shape");
        }
        let dims = Dims {
            layers: a.block_count,
            hidden: a.embedding_length,
            intermediate: a.feed_forward_length,
            head_dim: a.head_dim,
            n_head: a.head_count,
            n_head_kv: a.head_count_kv,
            vocab,
        };
        // The Q4_K and Q6_K kernels decode whole 256-element blocks.
        if dims.hidden % 256 != 0
            || dims.intermediate % 256 != 0
            || (dims.n_head * dims.head_dim) % 256 != 0
        {
            return Err("activation sizes are not multiples of 256");
        }
        // The other kernels take whole warps of 32.
        if dims.head_dim > 256 || dims.head_dim % 32 != 0 {
            return Err("head_dim is not a multiple of 32 up to 256");
        }
        let base = slm.weight_bytes().ok_or("model has no weight bytes")?.as_ptr() as usize;
        let offset = |bytes: &[u8]| (bytes.as_ptr() as usize - base) as u64;
        // Every tensor is checked against the shape the plan gives its
        // kernel: the GPU reads `k x n` weights and `n` biases at these
        // offsets with no bounds of its own, so a malformed GGUF would read
        // past a tensor or fault the channel (#475 W4).
        let mm = |w: &str, b: Option<&str>, k: u32, n: u32| -> Result<Matmul, &'static str> {
            let (info, bytes) =
                slm.tensor_info_and_bytes(w).ok_or("a layer tensor is missing")?;
            let kernel = mm_kernel(GgmlType(info.ggml_type)).ok_or("weights are not Q4_K or Q6_K")?;
            if info.dims.len() != 2 || info.dims[0] != k as u64 || info.dims[1] != n as u64 {
                return Err("a weight tensor's dims don't match the model's shape");
            }
            let row = crate::inference::quant::quant_row_bytes(GgmlType(info.ggml_type), k as usize)
                .ok_or("a weight tensor's rows don't divide into blocks")?;
            if Some(bytes.len()) != row.checked_mul(n as usize) {
                return Err("a weight tensor's byte length doesn't match its dims");
            }
            let bias_off = match b.and_then(|name| slm.tensor_info_and_bytes(name)) {
                None => None,
                Some((bi, bb)) => {
                    if bi.ggml_type != GgmlType::F32.0 || bb.len() != n as usize * 4 {
                        return Err("a bias is not F32 of the layer's width");
                    }
                    Some(offset(bb))
                }
            };
            Ok(Matmul { kernel, w_off: offset(bytes), bias_off })
        };
        let norm = |n: &str| -> Result<u64, &'static str> {
            let (info, b) = slm.tensor_info_and_bytes(n).ok_or("a norm weight is missing")?;
            if info.ggml_type != GgmlType::F32.0 || b.len() != dims.hidden as usize * 4 {
                return Err("a norm weight has the wrong size");
            }
            Ok(offset(b))
        };
        let nqhd = dims.n_head * dims.head_dim;
        let nkvhd = dims.n_head_kv * dims.head_dim;
        let (hidden, inter, vocab) = (dims.hidden, dims.intermediate, dims.vocab);
        let mut layers = Vec::with_capacity(dims.layers as usize);
        let mut norms = Vec::with_capacity(dims.layers as usize);
        let mut nb = String::new();
        let mut nb2 = String::new();
        for l in 0..dims.layers {
            let mut with = |suffix: &str, bias: Option<&str>, k: u32, n: u32| -> Result<Matmul, &'static str> {
                nb.clear();
                let _ = write!(nb, "blk.{}.{}", l, suffix);
                match bias {
                    Some(bs) => {
                        nb2.clear();
                        let _ = write!(nb2, "blk.{}.{}", l, bs);
                        mm(&nb, Some(&nb2), k, n)
                    }
                    None => mm(&nb, None, k, n),
                }
            };
            let mut name = String::new();
            let _ = write!(name, "blk.{}.attn_norm.weight", l);
            let attn_norm = norm(&name)?;
            name.clear();
            let _ = write!(name, "blk.{}.ffn_norm.weight", l);
            let ffn_norm = norm(&name)?;
            norms.push((attn_norm, ffn_norm));
            layers.push(LayerDesc {
                q: with("attn_q.weight", Some("attn_q.bias"), hidden, nqhd)?,
                k: with("attn_k.weight", Some("attn_k.bias"), hidden, nkvhd)?,
                v: with("attn_v.weight", Some("attn_v.bias"), hidden, nkvhd)?,
                o: with("attn_output.weight", None, nqhd, hidden)?,
                gate: with("ffn_gate.weight", None, hidden, inter)?,
                up: with("ffn_up.weight", None, hidden, inter)?,
                down: with("ffn_down.weight", None, inter, hidden)?,
            });
        }
        let lm_name = if slm.tensor_info("output.weight").is_some() {
            "output.weight"
        } else {
            "token_embd.weight"
        };
        let e = mm("token_embd.weight", None, hidden, vocab)?;
        let embed = Matmul {
            kernel: if e.kernel == Kernel::MmQ4k { Kernel::EmbedQ4k } else { Kernel::EmbedQ6k },
            ..e
        };
        Ok(Self {
            dims,
            layers,
            lm_head: mm(lm_name, None, hidden, vocab)?,
            embed,
            norms,
            out_norm: norm("output_norm.weight")?,
            rope_interleaved: crate::inference::ops_transformer::RopePairing::for_arch(a.architecture)
                == crate::inference::ops_transformer::RopePairing::Interleaved,
            rms_eps: a.rms_norm_eps,
        })
    }
}

// ---------------------------------------------------------------------------
// Arena
// ---------------------------------------------------------------------------

const FP16: u64 = 2;
const FP32: u64 = 4;

fn align256(v: u64) -> u64 {
    (v + 255) & !255
}

/// Byte offsets in the data region (L2-cacheable) and the step page.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Arena {
    pub x: u64,
    pub xn: u64,
    pub q: u64,
    pub attn: u64,
    pub o: u64,
    pub gate: u64,
    pub up: u64,
    pub silu: u64,
    pub m: u64,
    pub rope: u64,
    pub kv_k: u64,
    pub kv_v: u64,
    pub logits: u64,
    pub data_bytes: u64,
    pub step_ids: u64,
    pub step_positions: u64,
    pub step_bytes: u32,
    /// Bytes of K (or V) per position per layer.
    pub kv_per_pos: u64,
    /// Bytes of K (or V) per layer.
    pub kv_per_layer: u64,
}

impl Arena {
    /// `batch` rows of activations, `max_ctx` positions of KV cache.
    pub fn compute(d: &Dims, max_ctx: u64, batch: u64) -> Option<Self> {
        if max_ctx == 0 || batch == 0 {
            return None;
        }
        let hidden = d.hidden as u64;
        let inter = d.intermediate as u64;
        let nqhd = (d.n_head as u64).checked_mul(d.head_dim as u64)?;
        let per_pos = (d.n_head_kv as u64).checked_mul(d.head_dim as u64)?.checked_mul(FP16)?;
        let per_layer = per_pos.checked_mul(max_ctx)?;
        let layers = d.layers as u64;

        let mut at = 0u64;
        let mut take = |bytes: u64| -> Option<u64> {
            let r = at;
            at = at.checked_add(align256(bytes))?;
            Some(r)
        };
        let row_hidden = batch.checked_mul(hidden)?.checked_mul(FP16)?;
        let x = take(row_hidden)?;
        let xn = take(row_hidden)?;
        let q = take(batch.checked_mul(nqhd)?.checked_mul(FP16)?)?;
        let attn = take(batch.checked_mul(nqhd)?.checked_mul(FP16)?)?;
        let o = take(row_hidden)?;
        let row_inter = batch.checked_mul(inter)?.checked_mul(FP16)?;
        let gate = take(row_inter)?;
        let up = take(row_inter)?;
        let silu = take(row_inter)?;
        let m = take(row_hidden)?;
        let rope = take(max_ctx.checked_mul(d.head_dim as u64)?.checked_mul(FP32)?)?;
        let kv_k = take(per_layer.checked_mul(layers)?)?;
        let kv_v = take(per_layer.checked_mul(layers)?)?;
        let logits = take((d.vocab as u64).checked_mul(FP32)?)?;
        let data_bytes = at;

        let step_ids = 0u64;
        let step_positions = align256(batch.checked_mul(4)?);
        let step_bytes = u32::try_from(step_positions.checked_add(align256(batch.checked_mul(4)?))?).ok()?;
        Some(Self {
            x,
            xn,
            q,
            attn,
            o,
            gate,
            up,
            silu,
            m,
            rope,
            kv_k,
            kv_v,
            logits,
            data_bytes,
            step_ids,
            step_positions,
            step_bytes,
            kv_per_pos: per_pos,
            kv_per_layer: per_layer,
        })
    }
}

// ---------------------------------------------------------------------------
// Plan
// ---------------------------------------------------------------------------

/// A pointer in a plan, resolved per step by [`PlanOp::materialize`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Ref {
    Null,
    Weights(u64),
    Data(u64),
    Step(u64),
    /// `base + pos * stride`: this step's slot in the KV cache.
    DataAtPos { off: u64, stride: u64 },
    /// `base + (rows - 1) * stride`: the last row of a batch.
    DataLastRow { off: u64, stride: u64 },
    /// The same in the step page: the last row's token position.
    StepLastRow { off: u64, stride: u64 },
}

/// Logical buffer ids for dependency tracking.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Buf {
    X,
    Xn,
    Q,
    Attn,
    O,
    Gate,
    Up,
    Silu,
    M,
    KvK(u32),
    KvV(u32),
    Logits,
}

#[derive(Clone, Copy, Debug)]
pub struct Bases {
    pub weights: u64,
    pub data: u64,
    pub step: u64,
}

#[derive(Clone, Copy, Debug)]
pub struct StepArgs {
    pub pos: u32,
    pub rows: u32,
}

#[derive(Clone, Debug)]
pub struct PlanOp {
    pub kernel: Kernel,
    /// True when the op has one row per batch row; else one row always.
    pub batched: bool,
    pub dim: [u32; 4],
    pub ptr: [Ref; 5],
    pub scal: [u32; 2],
    pub reads: Vec<Buf>,
    pub writes: Vec<Buf>,
}

impl PlanOp {
    fn resolve(r: Ref, b: &Bases, s: &StepArgs) -> u64 {
        match r {
            Ref::Null => 0,
            Ref::Weights(o) => b.weights + o,
            Ref::Data(o) => b.data + o,
            Ref::Step(o) => b.step + o,
            Ref::DataAtPos { off, stride } => b.data + off + (s.pos as u64) * stride,
            Ref::DataLastRow { off, stride } => b.data + off + (s.rows as u64 - 1) * stride,
            Ref::StepLastRow { off, stride } => b.step + off + (s.rows as u64 - 1) * stride,
        }
    }

    pub fn materialize(&self, b: &Bases, s: &StepArgs) -> ProgOp {
        ProgOp {
            kernel: self.kernel as u32,
            rows: if self.batched { s.rows } else { 1 },
            dim: self.dim,
            ptr: [
                Self::resolve(self.ptr[0], b, s),
                Self::resolve(self.ptr[1], b, s),
                Self::resolve(self.ptr[2], b, s),
                Self::resolve(self.ptr[3], b, s),
                Self::resolve(self.ptr[4], b, s),
            ],
            scal: self.scal,
        }
    }

    /// Does a step have to rewrite this op's cbuf at a fixed batch size?
    pub fn depends_on_pos(&self) -> bool {
        self.ptr.iter().any(|r| matches!(r, Ref::DataAtPos { .. }))
    }
}

/// Everything a program does, in order. `barrier_before[i]` says a barrier
/// precedes op `i`.
#[derive(Clone, Debug)]
pub struct Plan {
    pub ops: Vec<PlanOp>,
    /// Each op's class, for `slm stats`.
    pub class: Vec<OpClass>,
    pub barrier_before: Vec<bool>,
    /// Indices of ops with position-dependent cbufs.
    pub patch: Vec<u32>,
    pub batched: bool,
    /// The ops from here on only serve this step's logits: nothing in a later
    /// step reads what they write ([`after_last_cache_write`]). In a prefill
    /// plan they run on the batch's last row alone (#1744).
    pub logits_from: usize,
}

/// The number of ops up to the last one that writes the KV cache, the only
/// buffers a later step reads before writing them itself.
fn after_last_cache_write(ops: &[PlanOp]) -> usize {
    ops.iter()
        .rposition(|o| o.writes.iter().any(|b| matches!(b, Buf::KvK(_) | Buf::KvV(_))))
        .map_or(0, |i| i + 1)
}

struct PlanBuilder {
    plan: Plan,
    /// Class of the matmuls being pushed.
    mm_class: OpClass,
    written: Vec<Buf>,
    read: Vec<Buf>,
}

impl PlanBuilder {
    fn new(batched: bool) -> Self {
        Self {
            plan: Plan {
                ops: Vec::new(),
                class: Vec::new(),
                barrier_before: Vec::new(),
                patch: Vec::new(),
                batched,
                logits_from: 0,
            },
            mm_class: OpClass::MatmulAttn,
            written: Vec::new(),
            read: Vec::new(),
        }
    }

    /// Barrier when an op reads something written since the last barrier,
    /// or writes something read or written since then. No barrier between
    /// Q, K and V, which only share an input.
    fn push(&mut self, op: PlanOp) {
        let dep = op.reads.iter().any(|b| self.written.contains(b))
            || op.writes.iter().any(|b| self.written.contains(b) || self.read.contains(b));
        if dep {
            self.written.clear();
            self.read.clear();
        }
        self.plan.barrier_before.push(dep);
        self.read.extend_from_slice(&op.reads);
        self.written.extend_from_slice(&op.writes);
        if op.depends_on_pos() {
            self.plan.patch.push(self.plan.ops.len() as u32);
        }
        self.plan.class.push(match op.kernel {
            Kernel::RmsNorm => OpClass::RmsNorm,
            Kernel::Rope => OpClass::Rope,
            Kernel::SwiGlu => OpClass::SwiGlu,
            Kernel::Gqa => OpClass::Gqa,
            Kernel::MmQ4k | Kernel::MmQ6k => self.mm_class,
            Kernel::Add => OpClass::Add,
            Kernel::EmbedQ4k | Kernel::EmbedQ6k => OpClass::Embed,
        });
        self.plan.ops.push(op);
    }
}

struct PlanCtx {
    simt: u32,
}

fn mm_op(c: &PlanCtx, m: &Matmul, x: Ref, out: Ref, k: u32, n: u32, reads: Buf, writes: Buf, f16: bool, batched: bool) -> PlanOp {
    PlanOp {
        kernel: m.kernel,
        batched,
        dim: [k, n, 0, 0],
        ptr: [
            x,
            Ref::Weights(m.w_off),
            out,
            m.bias_off.map(Ref::Weights).unwrap_or(Ref::Null),
            Ref::Null,
        ],
        scal: [if f16 { MM_OUT_F16 } else { 0 }, c.simt],
        reads: alloc::vec![reads],
        writes: alloc::vec![writes],
    }
}

/// Build the launches for one program shape: `batched` covers prefill (one
/// row per token, causal through the kernels' per-row positions), otherwise
/// a single row. The ops are the same; the rows differ, and in prefill the
/// order in the last layer.
///
/// Only the last row's logits are ever read, and nothing reads the last
/// layer's output but the final norm. So a prefill plan computes that layer
/// for the last row alone, except for the K and V every later token attends
/// to. Those come first, so that a step without logits can stop after them
/// (`Plan::logits_from`, #1744).
pub fn build_plan(d: &ModelDesc, a: &Arena, batched: bool, simt: bool) -> Plan {
    let dims = &d.dims;
    let hidden = dims.hidden;
    let inter = dims.intermediate;
    let nqhd = dims.n_head * dims.head_dim;
    let nkvhd = dims.n_head_kv * dims.head_dim;
    let eps = d.rms_eps.to_bits();
    let hidden_row = hidden as u64 * FP16;
    let c = PlanCtx { simt: if simt { MM_SIMT } else { 0 } };
    let mut pb = PlanBuilder::new(batched);

    let norm = |x: Ref, gamma: u64, out: Ref, reads: Buf, writes: Buf, batched: bool| PlanOp {
        kernel: Kernel::RmsNorm,
        batched,
        dim: [hidden, 0, 0, 0],
        ptr: [x, Ref::Weights(gamma), out, Ref::Null, Ref::Null],
        scal: [eps, 0],
        reads: alloc::vec![reads],
        writes: alloc::vec![writes],
    };
    let add = |x: Ref, y: u64, other: Buf, batched: bool| PlanOp {
        kernel: Kernel::Add,
        batched,
        dim: [hidden, 0, 0, 0],
        ptr: [x, Ref::Data(y), x, Ref::Null, Ref::Null],
        scal: [0, 0],
        reads: alloc::vec![Buf::X, other],
        writes: alloc::vec![Buf::X],
    };
    let rope = |vec: Ref, heads: u32, pos: Ref, buf: Buf, batched: bool| PlanOp {
        kernel: Kernel::Rope,
        batched,
        dim: [heads, dims.head_dim, 0, 0],
        ptr: [vec, vec, Ref::Data(a.rope), pos, Ref::Null],
        scal: [if d.rope_interleaved { ROPE_NORM } else { 0 }, 0],
        reads: alloc::vec![buf],
        writes: alloc::vec![buf],
    };

    pb.push(PlanOp {
        kernel: d.embed.kernel,
        batched: true,
        dim: [hidden, 0, 0, 0],
        ptr: [Ref::Step(a.step_ids), Ref::Weights(d.embed.w_off), Ref::Data(a.x), Ref::Null, Ref::Null],
        scal: [0, 0],
        reads: Vec::new(),
        writes: alloc::vec![Buf::X],
    });
    for (i, l) in d.layers.iter().enumerate() {
        let li = i as u32;
        let kv_k = a.kv_k + i as u64 * a.kv_per_layer;
        let kv_v = a.kv_v + i as u64 * a.kv_per_layer;
        let k_at = Ref::DataAtPos { off: kv_k, stride: a.kv_per_pos };
        let v_at = Ref::DataAtPos { off: kv_v, stride: a.kv_per_pos };
        let (attn_norm, ffn_norm) = d.norms[i];
        // The last row reads x, its norm and its position where the batch has
        // them; what it computes goes to row 0 of the other buffers.
        let one_row = batched && i + 1 == d.layers.len();
        let rows = !one_row;
        let row = |off: u64| if one_row { Ref::DataLastRow { off, stride: hidden_row } } else { Ref::Data(off) };
        let all_pos = Ref::Step(a.step_positions);
        let pos = if one_row { Ref::StepLastRow { off: a.step_positions, stride: 4 } } else { all_pos };

        pb.mm_class = OpClass::MatmulAttn;
        pb.push(norm(Ref::Data(a.x), attn_norm, Ref::Data(a.xn), Buf::X, Buf::Xn, true));
        let q = mm_op(&c, &l.q, row(a.xn), Ref::Data(a.q), hidden, nqhd, Buf::Xn, Buf::Q, true, rows);
        let k = mm_op(&c, &l.k, Ref::Data(a.xn), k_at, hidden, nkvhd, Buf::Xn, Buf::KvK(li), true, true);
        let v = mm_op(&c, &l.v, Ref::Data(a.xn), v_at, hidden, nkvhd, Buf::Xn, Buf::KvV(li), true, true);
        let rope_q = rope(Ref::Data(a.q), dims.n_head, pos, Buf::Q, rows);
        let rope_k = rope(k_at, dims.n_head_kv, all_pos, Buf::KvK(li), true);
        // Q doesn't touch the cache: either order gives the same result.
        for op in if one_row { [k, v, rope_k, q, rope_q] } else { [q, k, v, rope_q, rope_k] } {
            pb.push(op);
        }
        pb.push(PlanOp {
            kernel: Kernel::Gqa,
            batched: rows,
            dim: [dims.n_head, dims.n_head_kv, dims.head_dim, 0],
            ptr: [Ref::Data(a.q), Ref::Data(kv_k), Ref::Data(kv_v), pos, Ref::Data(a.attn)],
            scal: [0, 0],
            reads: alloc::vec![Buf::Q, Buf::KvK(li), Buf::KvV(li)],
            writes: alloc::vec![Buf::Attn],
        });
        pb.push(mm_op(&c, &l.o, Ref::Data(a.attn), Ref::Data(a.o), nqhd, hidden, Buf::Attn, Buf::O, true, rows));
        pb.push(add(row(a.x), a.o, Buf::O, rows));
        pb.mm_class = OpClass::MatmulMlp;
        pb.push(norm(row(a.x), ffn_norm, Ref::Data(a.xn), Buf::X, Buf::Xn, rows));
        pb.push(mm_op(&c, &l.gate, Ref::Data(a.xn), Ref::Data(a.gate), hidden, inter, Buf::Xn, Buf::Gate, true, rows));
        pb.push(mm_op(&c, &l.up, Ref::Data(a.xn), Ref::Data(a.up), hidden, inter, Buf::Xn, Buf::Up, true, rows));
        pb.push(PlanOp {
            kernel: Kernel::SwiGlu,
            batched: rows,
            dim: [inter, 0, 0, 0],
            ptr: [Ref::Data(a.gate), Ref::Data(a.up), Ref::Data(a.silu), Ref::Null, Ref::Null],
            scal: [0, 0],
            reads: alloc::vec![Buf::Gate, Buf::Up],
            writes: alloc::vec![Buf::Silu],
        });
        pb.push(mm_op(&c, &l.down, Ref::Data(a.silu), Ref::Data(a.m), inter, hidden, Buf::Silu, Buf::M, true, rows));
        pb.push(add(row(a.x), a.m, Buf::M, rows));
    }
    pb.push(norm(
        Ref::DataLastRow { off: a.x, stride: hidden_row },
        d.out_norm,
        Ref::Data(a.xn),
        Buf::X,
        Buf::Xn,
        false,
    ));
    pb.mm_class = OpClass::LmHead;
    pb.push(mm_op(&c, &d.lm_head, Ref::Data(a.xn), Ref::Data(a.logits), hidden, dims.vocab, Buf::Xn, Buf::Logits, false, false));
    pb.plan.logits_from = after_last_cache_write(&pb.plan.ops);
    pb.plan
}

/// GPU time of a plan's launches that run the same kernel on the same kind
/// of tensor, summed over the layers.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct KernelTime {
    pub kernel: Kernel,
    /// Which weights a matmul uses; none for the other kernels.
    pub tensor: Option<&'static str>,
    /// A matmul's input and output width; 0 for the other kernels.
    pub k: u32,
    pub n: u32,
    /// The launch does the last row of a batch only.
    pub last_row: bool,
    pub launches: u32,
    pub ns: u64,
}

/// Group `ns` (launch i is op i) in the order the groups first run. Matmuls
/// are kept apart by tensor: `attn_q` and `attn_output` often have the same
/// shape, but not the same place in the graph (#1744). So are the launches of
/// a prompt step that do every row and those that do one.
fn kernel_times(plan: &Plan, ns: &[u64]) -> Vec<KernelTime> {
    let mut rows: Vec<KernelTime> = Vec::new();
    for (op, &ns) in plan.ops.iter().zip(ns) {
        let tensor = match (op.kernel, op.writes.first()) {
            (Kernel::MmQ4k | Kernel::MmQ6k, Some(out)) => match out {
                Buf::Q => Some("attn_q"),
                Buf::KvK(_) => Some("attn_k"),
                Buf::KvV(_) => Some("attn_v"),
                Buf::O => Some("attn_output"),
                Buf::Gate => Some("ffn_gate"),
                Buf::Up => Some("ffn_up"),
                Buf::M => Some("ffn_down"),
                Buf::Logits => Some("lm_head"),
                _ => Some("matmul"),
            },
            _ => None,
        };
        let (k, n) = if tensor.is_some() { (op.dim[0], op.dim[1]) } else { (0, 0) };
        let last_row = plan.batched && !op.batched;
        let new = KernelTime { kernel: op.kernel, tensor, k, n, last_row, launches: 0, ns: 0 };
        let at = rows.iter().position(|r| KernelTime { launches: 0, ns: 0, ..*r } == new);
        let at = at.unwrap_or_else(|| {
            rows.push(new);
            rows.len() - 1
        });
        rows[at].launches += 1;
        rows[at].ns += ns;
    }
    rows
}

// ---------------------------------------------------------------------------
// Options
// ---------------------------------------------------------------------------

/// `GA10B_PROG_BARRIER_WFI`.
const BARRIER_WFI: u32 = 2;

/// Barrier kinds and QMD options (`slm gpu opts` changes them to measure).
/// WAIT_FOR_IDLE with lean QMDs: the QMD already invalidates shader data, the
/// extra flush in the barrier added nothing on jetson-nano-2, and lean QMDs
/// save about 2 us per launch with identical p1 output.
static OPT_BARRIER: core::sync::atomic::AtomicU32 = core::sync::atomic::AtomicU32::new(BARRIER_WFI);
static OPT_FLAGS: core::sync::atomic::AtomicU32 = core::sync::atomic::AtomicU32::new(FLAG_LEAN_QMD);

/// `slm gpu inject`: the next launch's decode program fails on purpose.
/// 0 none, 1 a hang on a semaphore, 2 an MMU fault. One launch only: the
/// build that uses it clears it.
pub fn set_inject(kind: u32) {
    let mut f = OPT_FLAGS.load(core::sync::atomic::Ordering::Relaxed);
    f &= !(FLAG_INJECT_HANG | FLAG_INJECT_FAULT);
    f |= match kind {
        1 => FLAG_INJECT_HANG,
        2 => FLAG_INJECT_FAULT,
        _ => 0,
    };
    OPT_FLAGS.store(f, core::sync::atomic::Ordering::Relaxed);
}

/// Used by the next `slm launch`. `barrier` is an `enum ga10b_prog_barrier`.
pub fn set_options(barrier: u32, flags: u32) {
    OPT_BARRIER.store(barrier, core::sync::atomic::Ordering::Relaxed);
    OPT_FLAGS.store(flags, core::sync::atomic::Ordering::Relaxed);
}

// ---------------------------------------------------------------------------
// The program
// ---------------------------------------------------------------------------

/// Why this boot has no channel for programs, from the C side's checks.
pub fn unavailable_reason() -> &'static str {
    // SAFETY: plain FFI query; a non-null result is a static C string.
    let p = unsafe { slm_prog_unavailable_reason() };
    if p.is_null() {
        return err_message(ERR_NO_BACKEND);
    }
    // SAFETY: as above, NUL-terminated and never freed.
    unsafe { core::ffi::CStr::from_ptr(p) }.to_str().unwrap_or("no GPU channel")
}

/// Why no program exists for a session.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BuildError {
    /// This boot has no channel to run on (QEMU, Pi 5).
    NoBackend,
    /// The model or the library can't run this way.
    Failed(&'static str),
}

const SHAPE_DECODE: u32 = 0;
const SHAPE_PREFILL: u32 = 1;

/// DIAGNOSTIC ONLY (#1744): when the last prompt started, had its tokens,
/// started its first step and had its first token sampled. CPU ns.
pub static PROMPT_T: [core::sync::atomic::AtomicU64; 4] = [const { core::sync::atomic::AtomicU64::new(0) }; 4];

/// DIAGNOSTIC ONLY (#1744): one step, CPU ns at its start, after the token
/// copy and the cbuf patches, after the GPU run, and at its end.
#[derive(Clone, Copy)]
struct StepLog {
    pos: u32,
    rows: u32,
    cut: bool,
    t: [u64; 4],
    stats: RunStats,
}
const STEP_LOG_CAP: usize = 48;

pub struct GpuProgram {
    h: i32,
    arena: Arena,
    bases: Bases,
    decode: Plan,
    prefill: Option<Plan>,
    data_cpu: usize,
    step_cpu: usize,
    dims: Dims,
    /// Positions the KV cache and RoPE table hold.
    max_ctx: usize,
    pub max_batch: u32,
    prefill_rows: u32,
    /// Tokens the GPU KV cache holds, for the replay if the GPU fails.
    pub history: Vec<u32>,
    /// Rows of each successful step, in order: `history` cut the way it ran.
    /// A replay on a rebuilt program runs the same steps, so its KV cache
    /// comes out bit-identical (#1171).
    pub runs: Vec<u32>,
    /// The last failed step's return code, so the caller can tell a
    /// recovered channel (`ERR_RECOVERED`) from a dead one.
    pub last_rc: i32,
    pub steps: u64,
    pub tokens: u64,
    decode_steps: u64,
    decode_gpu_ns: u64,
    decode_wait_us: u64,
    decode_evict_us: u64,
    decode_wall_ns: u64,
    /// The last batched step, (rows, GPU ns): with logits, and without.
    prefill_last: (u32, u64),
    prefill_last_cut: (u32, u64),
    step_log: Vec<StepLog>,
    pub gpu_ns_total: u64,
    pub wait_us_total: u64,
    pub evict_us_total: u64,
    pub weights_big: bool,
    pub weights_map_us: u64,
    pub table_pages_added: u32,
    pub launches: u32,
    pub barriers: u32,
    pub data_bytes: u64,
    /// Run decode steps on the marked pushbuffer, from `slm stats --profile`.
    pub profile: bool,
    /// The last step's figures, for the caller's telemetry.
    pub last_stats: RunStats,
    pub last_marked: bool,
    pub last_class_ns: [u64; OP_CLASSES],
    /// The class each interval between marks belongs to, last one included.
    mark_class: Vec<OpClass>,
    /// Filled by a marked run. Sized at build: a step doesn't allocate.
    mark_ns: Vec<u64>,
    simt: bool,
    /// Keeps `slm unload` from freeing the weights this program maps. Dropped
    /// after `Drop::drop` has closed (unmapped) the session.
    pin: Option<crate::slm::registry::GpuPin>,
}

// SAFETY: the raw addresses are the program's own memory, used only by the
// task holding the session, and the session table hands a session to one
// task at a time.
unsafe impl Send for GpuProgram {}

fn err_message(rc: i32) -> &'static str {
    match rc {
        ERR_NO_BACKEND => "no SLM-OS-built GPU channel (needs a UEFI-direct boot)",
        -2 => "invalid GPU program",
        -3 => "out of memory for the session arena",
        -4 => "GPU mapping failed",
        ERR_NO_KERNEL => "a kernel is missing from the operator library",
        -6 => "GPU step timed out",
        -7 => "GPU submit failed",
        -8 => "GPU program failed earlier",
        -9 => "L2 evict timed out",
        -10 => "GPU step started with IRQs masked",
        -11 => "another session held the GPU program lock too long",
        ERR_RECOVERED => "GPU step timed out; channel recovered",
        _ => "GPU program error",
    }
}

/// Whether a GPU program can be built on this boot: the cold channel of a
/// UEFI-direct boot. False on QEMU and on Pi 5.
pub fn backend_available() -> bool {
    // SAFETY: plain FFI query with no arguments.
    unsafe { slm_prog_available() != 0 }
}

/// What [`GpuProgram::build_prepared`] needs from the registry, read under its
/// lock by [`GpuProgram::prepare`]. The pin keeps the weights alive once that
/// lock is dropped.
pub struct BuildInput {
    desc: ModelDesc,
    weights: *const u8,
    weights_len: usize,
    pin: Option<crate::slm::registry::GpuPin>,
}

impl GpuProgram {
    /// Read and pin the model: the part of a build that needs the registry
    /// lock (`with_loaded_slm`). Fast, and never waits for the GPU.
    pub fn prepare(slm: &LoadedSlm, vocab: u32) -> Result<BuildInput, BuildError> {
        // SAFETY: plain FFI query with no arguments.
        if unsafe { slm_prog_available() } == 0 {
            return Err(BuildError::NoBackend);
        }
        let desc = ModelDesc::from_slm(slm, vocab).map_err(BuildError::Failed)?;
        let weights = slm.weight_bytes().ok_or(BuildError::Failed("model has no weight bytes"))?;
        Ok(BuildInput {
            desc,
            weights: weights.as_ptr(),
            weights_len: weights.len(),
            pin: crate::slm::registry::pin_for_gpu(slm),
        })
    }

    /// [`Self::prepare`] then [`Self::build_prepared`] in one call. `slm`
    /// borrows the registry, so the caller holds the registry lock for the
    /// whole build; only tests do that. Production callers run `prepare`
    /// under `with_loaded_slm` and `build_prepared` after releasing it.
    pub fn build(slm: &LoadedSlm, max_ctx: usize, vocab: u32, rope_table: &[f32]) -> Result<Box<Self>, BuildError> {
        Self::build_prepared(Self::prepare(slm, vocab)?, max_ctx, rope_table)
    }

    /// Allocate the arena, map the weights, build every launch. On `Err`
    /// nothing is left behind. Call with no spinlock held: slm_prog_open may
    /// wait (yielding) for another session's step, and a wait under the
    /// registry lock could hang CPU 0 (#475 W-B).
    pub fn build_prepared(input: BuildInput, max_ctx: usize, rope_table: &[f32]) -> Result<Box<Self>, BuildError> {
        Self::build_inner(input, max_ctx, rope_table, None)
    }

    /// `slm gpu actdiff` (#1431): a decode-only program of the first
    /// `n_ops` ops of the decode plan, so the arena holds op `n_ops - 1`'s
    /// output after a step ([`Self::op_output`]). Debug only.
    pub fn build_prefix(input: BuildInput, max_ctx: usize, rope_table: &[f32], n_ops: usize) -> Result<Box<Self>, BuildError> {
        if n_ops == 0 {
            return Err(BuildError::Failed("empty prefix"));
        }
        Self::build_inner(input, max_ctx, rope_table, Some(n_ops))
    }

    /// Ops in the full decode plan.
    pub fn decode_ops(&self) -> usize {
        self.decode.ops.len()
    }

    /// Kernel of decode op `i`.
    pub fn decode_kernel(&self, i: usize) -> Option<Kernel> {
        self.decode.ops.get(i).map(|o| o.kernel)
    }

    /// The output of decode op `i` after a single-row step at `pos`, as f32:
    /// what the op wrote, read back from the arena. `None` for an op whose
    /// output is not in the data region.
    pub fn op_output(&self, i: usize, pos: usize) -> Option<Vec<f32>> {
        let op = self.decode.ops.get(i)?;
        let s = StepArgs { pos: pos as u32, rows: 1 };
        let m = op.materialize(&self.bases, &s);
        let (va, n, f32_out) = match op.kernel {
            Kernel::MmQ4k | Kernel::MmQ6k => (m.ptr[2], op.dim[1] as usize, op.scal[0] & MM_OUT_F16 == 0),
            Kernel::Rope => (m.ptr[1], op.dim[0] as usize * op.dim[1] as usize, false),
            Kernel::Gqa => (m.ptr[4], op.dim[0] as usize * op.dim[2] as usize, false),
            Kernel::RmsNorm | Kernel::Add | Kernel::SwiGlu | Kernel::EmbedQ4k | Kernel::EmbedQ6k => {
                (m.ptr[2], op.dim[0] as usize, false)
            }
        };
        let off = va.checked_sub(self.bases.data)? as usize;
        let bytes = n.checked_mul(if f32_out { 4 } else { 2 })?;
        if off.checked_add(bytes)? > self.arena.data_bytes as usize {
            return None;
        }
        let p = (self.data_cpu + off) as *const u8;
        // SAFETY: `off + bytes` is inside the data region (checked above) and
        // the step that wrote it has returned (after its L2 evict).
        unsafe {
            slm_prog_invalidate(self.h, p, bytes);
            Some(if f32_out {
                core::slice::from_raw_parts(p as *const f32, n).to_vec()
            } else {
                core::slice::from_raw_parts(p as *const u16, n).iter().map(|&h| f16_to_f32(h)).collect()
            })
        }
    }

    fn build_inner(input: BuildInput, max_ctx: usize, rope_table: &[f32], prefix: Option<usize>) -> Result<Box<Self>, BuildError> {
        let BuildInput { desc, weights, weights_len, pin } = input;
        // `slm gpu inject` arms the next launch only: take its flags, so the
        // program rebuilt after the recovery runs normally (#1171).
        let mut flags = OPT_FLAGS.fetch_and(!(FLAG_INJECT_HANG | FLAG_INJECT_FAULT),
                                            core::sync::atomic::Ordering::Relaxed);
        let simt = flags & FLAG_SIMT != 0;
        let inject_fault = flags & FLAG_INJECT_FAULT != 0;
        // 32 and 64: SLM_PROG_FLAG_SMCFG_*, diagnostic (#1744).
        flags &= FLAG_LEAN_QMD | FLAG_PROFILE | FLAG_INJECT_HANG | 32 | 64;
        // SAFETY: plain FFI query.
        let mut max_batch = unsafe { slm_prog_max_batch(simt) };
        if max_batch == 0 {
            return Err(BuildError::Failed(err_message(ERR_NO_KERNEL)));
        }
        if !desc.weights_fit_long_steps(weights as u64) {
            max_batch = max_batch.min(SHORT_STEP_ROWS);
        }
        // No step is longer than the context, and every row costs arena.
        max_batch = max_batch.min(u32::try_from(max_ctx).unwrap_or(u32::MAX));
        let arena = Arena::compute(&desc.dims, max_ctx as u64, max_batch as u64)
            .ok_or(BuildError::Failed("session arena does not fit"))?;
        // A step appends to both, at most one entry a position: reserved here,
        // since a step can't report a full heap (#1698).
        const NO_HISTORY: BuildError = BuildError::Failed("out of memory for the token history");
        let (mut history, mut runs) = (Vec::new(), Vec::new());
        history.try_reserve_exact(max_ctx).map_err(|_| NO_HISTORY)?;
        runs.try_reserve_exact(max_ctx).map_err(|_| NO_HISTORY)?;
        let mut decode = build_plan(&desc, &arena, false, simt);
        let prefill = (max_batch > 1 && prefix.is_none()).then(|| build_plan(&desc, &arena, true, simt));
        if let Some(n) = prefix {
            if n > decode.ops.len() {
                return Err(BuildError::Failed("prefix longer than the plan"));
            }
            decode.ops.truncate(n);
            decode.class.truncate(n);
            decode.barrier_before.truncate(n);
            decode.patch.retain(|&i| (i as usize) < n);
        }

        let args = OpenArgs {
            weights,
            weights_bytes: weights_len as u64,
            data_bytes: arena.data_bytes,
            step_bytes: arena.step_bytes,
            max_launches: [
                decode.ops.len() as u32,
                prefill.as_ref().map_or(0, |p| p.ops.len() as u32),
            ],
            flags,
            barrier: OPT_BARRIER.load(core::sync::atomic::Ordering::Relaxed),
        };
        let mut out = OpenOut::default();
        // SAFETY: both pointers are to live locals of the declared types.
        let rc = unsafe { slm_prog_open(&args, &mut out) };
        if rc != 0 {
            return Err(if rc == ERR_NO_BACKEND {
                BuildError::NoBackend
            } else {
                BuildError::Failed(err_message(rc))
            });
        }

        let mut p = Box::new(Self {
            h: out.handle,
            arena,
            bases: Bases { weights: out.weights_gpu_va, data: out.data_gpu_va, step: out.step_gpu_va },
            decode,
            prefill,
            data_cpu: out.data_cpu,
            step_cpu: out.step_cpu,
            dims: desc.dims,
            max_ctx,
            max_batch,
            pin: None,
            prefill_rows: 0,
            history,
            runs,
            last_rc: 0,
            steps: 0,
            tokens: 0,
            decode_steps: 0,
            decode_gpu_ns: 0,
            decode_wait_us: 0,
            decode_evict_us: 0,
            decode_wall_ns: 0,
            prefill_last: (0, 0),
            prefill_last_cut: (0, 0),
            step_log: Vec::with_capacity(STEP_LOG_CAP),
            gpu_ns_total: 0,
            wait_us_total: 0,
            evict_us_total: 0,
            weights_big: out.weights_big != 0,
            weights_map_us: out.weights_map_us,
            table_pages_added: out.table_pages_added,
            launches: 0,
            barriers: 0,
            data_bytes: arena.data_bytes,
            profile: false,
            last_stats: RunStats::default(),
            last_marked: false,
            last_class_ns: [0; OP_CLASSES],
            mark_class: Vec::new(),
            mark_ns: Vec::new(),
            simt,
        });
        // From here on, Drop closes the session.
        p.fill_constants(rope_table).map_err(BuildError::Failed)?;
        p.emit(SHAPE_DECODE).map_err(|rc| BuildError::Failed(err_message(rc)))?;
        if p.prefill.is_some() {
            p.emit(SHAPE_PREFILL).map_err(|rc| BuildError::Failed(err_message(rc)))?;
        }
        if inject_fault {
            let s = StepArgs { pos: 0, rows: 1 };
            let mut op = p.decode.ops[1].materialize(&p.bases, &s);
            op.ptr[2] = UNMAPPED_VA;
            // SAFETY: the handle is open and `op` outlives the call.
            let rc = unsafe { slm_prog_patch(p.h, SHAPE_DECODE, 1, &op) };
            if rc < 0 {
                return Err(BuildError::Failed(err_message(rc)));
            }
        }
        p.pin = pin;
        Ok(p)
    }

    pub fn dims(&self) -> Dims {
        self.dims
    }

    /// The RoPE table, then clean. The layout comes from [`Arena`].
    fn fill_constants(&mut self, rope_table: &[f32]) -> Result<(), &'static str> {
        let rope_bytes = rope_table.len() * 4;
        if (self.arena.kv_k - self.arena.rope) < rope_bytes as u64 {
            return Err("RoPE table does not fit");
        }
        // SAFETY: bounds checked above; source and destination don't overlap.
        unsafe {
            core::ptr::copy_nonoverlapping(
                rope_table.as_ptr() as *const u8,
                (self.data_cpu + self.arena.rope as usize) as *mut u8,
                rope_bytes,
            );
            slm_prog_clean(self.h, (self.data_cpu + self.arena.rope as usize) as *const u8, rope_bytes);
        }
        Ok(())
    }

    fn plan(&self, shape: u32) -> &Plan {
        if shape == SHAPE_DECODE {
            &self.decode
        } else {
            self.prefill.as_ref().unwrap_or(&self.decode)
        }
    }

    fn emit(&mut self, shape: u32) -> Result<(), i32> {
        // Pos 0, full batch: a step rewrites what changes before it runs.
        let rows = if shape == SHAPE_DECODE { 1 } else { self.max_batch };
        let s = StepArgs { pos: 0, rows };
        let bases = self.bases;
        let h = self.h;
        let plan = self.plan(shape);
        let mut barriers = 0u32;
        let mut mark_class = Vec::new();
        let mut cur = plan.class.first().copied().unwrap_or(OpClass::Embed);
        for (i, (op, &bar)) in plan.ops.iter().zip(plan.barrier_before.iter()).enumerate() {
            if shape == SHAPE_PREFILL && i == plan.logits_from {
                // From here on, only a step that reads logits runs it.
                // SAFETY: the handle is ours and open.
                let rc = unsafe { slm_prog_cut(h, shape) };
                if rc < 0 {
                    return Err(rc);
                }
            }
            if bar {
                // SAFETY: the handle is ours and open.
                let rc = unsafe { slm_prog_barrier(h, shape) };
                if rc < 0 {
                    return Err(rc);
                }
                barriers += 1;
                // Op-class boundaries with a barrier get a timestamp in the
                // marked pushbuffer. Barriers are the only places that time
                // means something: launches between them overlap.
                if shape == SHAPE_DECODE && plan.class[i] != cur {
                    // SAFETY: as above.
                    let rc = unsafe { slm_prog_mark(h, shape) };
                    if rc < 0 {
                        return Err(rc);
                    }
                    mark_class.push(cur);
                    cur = plan.class[i];
                }
            }
            let m = op.materialize(&bases, &s);
            // SAFETY: `m` outlives the call.
            let rc = unsafe { slm_prog_add(h, shape, &m) };
            if rc < 0 {
                return Err(rc);
            }
        }
        let n = plan.ops.len() as u32;
        // SAFETY: the handle is ours and open.
        let rc = unsafe { slm_prog_finish(h, shape) };
        if rc < 0 {
            return Err(rc);
        }
        if shape == SHAPE_DECODE {
            self.launches = n;
            self.barriers = barriers;
            mark_class.push(cur);
            self.mark_ns = alloc::vec![0; mark_class.len()];
            self.mark_class = mark_class;
        } else {
            self.prefill_rows = self.max_batch;
        }
        Ok(())
    }

    /// Write `tokens` and their positions into the step page.
    fn stage_tokens(&mut self, tokens: &[u32], pos: usize) -> Result<(), &'static str> {
        if tokens.is_empty() || tokens.len() > self.max_batch as usize {
            return Err("batch larger than the program");
        }
        if tokens.iter().any(|&t| t >= self.dims.vocab) {
            return Err("token id out of range");
        }
        let ids = (self.step_cpu + self.arena.step_ids as usize) as *mut u32;
        let poss = (self.step_cpu + self.arena.step_positions as usize) as *mut u32;
        for (r, &t) in tokens.iter().enumerate() {
            // SAFETY: both arrays hold max_batch u32s, aligned to 256, and only
            // this task writes them between steps.
            unsafe {
                ids.add(r).write(t);
                poss.add(r).write((pos + r) as u32);
            }
        }
        // SAFETY: the range is the step page.
        unsafe {
            slm_prog_clean(self.h, self.step_cpu as *const u8, self.arena.step_bytes as usize);
        }
        Ok(())
    }

    /// One step: `tokens` at positions `pos..`. `out` receives the last row's
    /// logits. Waits with IRQs on, so no spinlock may be held across this
    /// call.
    pub fn run(&mut self, tokens: &[u32], pos: usize, out: &mut Vec<f32>) -> Result<(), &'static str> {
        self.run_step(tokens, pos, Some(out))
    }

    /// The same step for a caller that doesn't need the logits: it fills the
    /// KV cache as [`run`](Self::run) does. A batch leaves out what follows the
    /// last cache write; a single row runs the whole decode program, and only
    /// the copy of the logits is saved.
    pub fn run_no_logits(&mut self, tokens: &[u32], pos: usize) -> Result<(), &'static str> {
        self.run_step(tokens, pos, None)
    }

    fn run_step(&mut self, tokens: &[u32], pos: usize, out: Option<&mut Vec<f32>>) -> Result<(), &'static str> {
        let t0 = crate::kernel_ffi::get_time_ns();
        // The KV cache and RoPE table hold max_ctx positions: past that the
        // GPU would write the next layer's cache (or past the arena).
        if pos.checked_add(tokens.len()).is_none_or(|end| end > self.max_ctx) {
            return Err("position past the program's context");
        }
        self.stage_tokens(tokens, pos)?;
        let rows = tokens.len() as u32;
        let shape = if rows > 1 { SHAPE_PREFILL } else { SHAPE_DECODE };
        if rows > 1 && self.prefill.is_none() {
            return Err("batched step without a prefill program");
        }
        let s = StepArgs { pos: pos as u32, rows };
        self.patch_step(shape, &s).map_err(err_message)?;

        let mut stats = RunStats::default();
        let marked = self.profile && shape == SHAPE_DECODE && !self.mark_class.is_empty();
        let cut = shape == SHAPE_PREFILL && out.is_none();
        if out.is_some() {
            self.arm_logits();
        }
        let t1 = crate::kernel_ffi::get_time_ns();
        // SAFETY: the handle is ours; stats and mark_ns outlive the call.
        let rc = unsafe {
            if cut {
                slm_prog_run_cut(self.h, shape, &mut stats)
            } else if marked {
                let cap = self.mark_ns.len() as u32;
                slm_prog_run_marked(self.h, shape, &mut stats, self.mark_ns.as_mut_ptr(), cap)
            } else {
                slm_prog_run(self.h, shape, &mut stats)
            }
        };
        if rc != 0 {
            self.last_rc = rc;
            return Err(err_message(rc));
        }
        let t2 = crate::kernel_ffi::get_time_ns();
        self.last_stats = stats;
        self.last_marked = marked;
        if marked {
            self.last_class_ns = [0; OP_CLASSES];
            for (class, ns) in self.mark_class.iter().zip(self.mark_ns.iter()) {
                self.last_class_ns[*class as usize] += *ns;
            }
        }
        if let Some(out) = out {
            self.read_logits(out)?;
        }
        if shape == SHAPE_DECODE {
            self.decode_steps += 1;
            self.decode_gpu_ns = self.decode_gpu_ns.wrapping_add(stats.gpu_ns);
            self.decode_wait_us = self.decode_wait_us.wrapping_add(stats.wait_us);
            self.decode_evict_us = self.decode_evict_us.wrapping_add(stats.evict_us);
            let t = crate::kernel_ffi::get_time_ns().wrapping_sub(t0);
            self.decode_wall_ns = self.decode_wall_ns.wrapping_add(t);
        } else if cut {
            self.prefill_last_cut = (rows, stats.gpu_ns);
        } else {
            self.prefill_last = (rows, stats.gpu_ns);
        }
        self.steps += 1;
        self.tokens += rows as u64;
        self.gpu_ns_total = self.gpu_ns_total.wrapping_add(stats.gpu_ns);
        self.wait_us_total = self.wait_us_total.wrapping_add(stats.wait_us);
        self.evict_us_total = self.evict_us_total.wrapping_add(stats.evict_us);
        self.history.extend_from_slice(tokens);
        self.runs.push(rows);
        if pos == 0 {
            self.step_log.clear();
        }
        if self.step_log.len() < STEP_LOG_CAP {
            let t = [t0, t1, t2, crate::kernel_ffi::get_time_ns()];
            self.step_log.push(StepLog { pos: pos as u32, rows, cut, t, stats });
        }
        Ok(())
    }

    /// DIAGNOSTIC ONLY (#1744): the last prompt's steps, times in ns.
    fn print_step_log(&self) {
        let p: [u64; 4] = core::array::from_fn(|i| PROMPT_T[i].load(core::sync::atomic::Ordering::Relaxed));
        let mut l = String::new();
        let _ = write!(l, "[ttft] prompt: tokens at {}, first step at {}, first token at {}\n\0",
                       p[1].wrapping_sub(p[0]), p[2].wrapping_sub(p[0]), p[3].wrapping_sub(p[0]));
        crate::kernel_ffi::print(l.as_bytes());
        for s in &self.step_log {
            l.clear();
            let _ = write!(l, "[ttft] step pos={} rows={} cut={} at={} patch={} run={} after={} gpu={} wait_us={} evict_us={}\n\0",
                           s.pos, s.rows, s.cut as u32, s.t[0].wrapping_sub(p[0]), s.t[1] - s.t[0], s.t[2] - s.t[1],
                           s.t[3] - s.t[2], s.stats.gpu_ns, s.stats.wait_us, s.stats.evict_us);
            crate::kernel_ffi::print(l.as_bytes());
        }
    }

    /// A new conversation: the KV cache's contents no longer count.
    pub fn forget_history(&mut self) {
        self.history.clear();
        self.runs.clear();
    }

    /// Whether the last failure left the channel recovered, so a rebuilt
    /// program can carry on where this one stopped.
    pub fn channel_recovered(&self) -> bool {
        self.last_rc == ERR_RECOVERED
    }

    fn patch_step(&mut self, shape: u32, s: &StepArgs) -> Result<(), i32> {
        let h = self.h;
        let bases = self.bases;
        // A new batch size changes grids, so every QMD is rewritten.
        let reshape = shape == SHAPE_PREFILL && self.prefill_rows != s.rows;
        let plan = self.plan(shape);
        if reshape {
            for (i, op) in plan.ops.iter().enumerate() {
                let m = op.materialize(&bases, s);
                // SAFETY: `m` outlives the call; idx came from this plan.
                let rc = unsafe { slm_prog_update(h, shape, i as u32, &m) };
                if rc < 0 {
                    return Err(rc);
                }
            }
        } else {
            for &i in &plan.patch {
                let m = plan.ops[i as usize].materialize(&bases, s);
                // SAFETY: as above.
                let rc = unsafe { slm_prog_patch(h, shape, i, &m) };
                if rc < 0 {
                    return Err(rc);
                }
            }
        }
        if shape == SHAPE_PREFILL {
            self.prefill_rows = s.rows;
        }
        Ok(())
    }

    /// Mark the logits unwritten, so `read_logits` can tell this step's from
    /// an older one's.
    fn arm_logits(&mut self) {
        let p = (self.data_cpu + self.arena.logits as usize) as *mut u32;
        // SAFETY: the logits buffer holds `vocab` (at least one) f32s, 256 B
        // aligned, and no step of this program is running.
        unsafe {
            p.write(LOGITS_UNWRITTEN);
            slm_prog_clean(self.h, p as *const u8, 4);
        }
    }

    /// Copy the step's logits to `out`, or empty it and fail if the LM head
    /// didn't write them.
    fn read_logits(&mut self, out: &mut Vec<f32>) -> Result<(), &'static str> {
        let n = self.dims.vocab as usize;
        let p = (self.data_cpu + self.arena.logits as usize) as *const u8;
        out.clear();
        // SAFETY: the logits buffer holds `vocab` f32s, 256 B aligned, and
        // the GPU is done with it: slm_prog_run returned after an evict.
        unsafe {
            slm_prog_invalidate(self.h, p, n * 4);
            if (p as *const u32).read() == LOGITS_UNWRITTEN {
                return Err(ERR_NO_LOGITS);
            }
            out.extend_from_slice(core::slice::from_raw_parts(p as *const f32, n));
        }
        Ok(())
    }

    /// Copy of the KV cache's FP16 rows, for tests of what a step wrote.
    #[cfg(test)]
    pub fn data_ptr(&self) -> usize {
        self.data_cpu
    }

    /// The same step on the CPU over `mem`, with this program's VAs: what the
    /// GPU should have produced.
    fn reference_step(
        &self,
        mem: &reference::Mem,
        tokens: &[u32],
        pos: usize,
        out: &mut Vec<f32>,
    ) -> Result<(), &'static str> {
        if tokens.is_empty() || tokens.len() > self.max_batch as usize {
            return Err("batch larger than the program");
        }
        let rows = tokens.len() as u32;
        let shape = if rows > 1 { SHAPE_PREFILL } else { SHAPE_DECODE };
        let s = StepArgs { pos: pos as u32, rows };
        for (r, &t) in tokens.iter().enumerate() {
            // SAFETY: the step buffer has the arena's layout.
            unsafe {
                ((mem.step + self.arena.step_ids as usize) as *mut u32).add(r).write(t);
                ((mem.step + self.arena.step_positions as usize) as *mut u32).add(r).write((pos + r) as u32);
            }
        }
        for op in &self.plan(shape).ops {
            reference::exec(mem, &op.materialize(&self.bases, &s))?;
        }
        let n = self.dims.vocab as usize;
        if (self.arena.logits as usize).saturating_add(n * 4) > mem.data_len {
            return Err("reference: logits outside the arena");
        }
        out.clear();
        // SAFETY: the data buffer has the arena's layout, checked just above.
        out.extend_from_slice(unsafe {
            core::slice::from_raw_parts((mem.data + self.arena.logits as usize) as *const f32, n)
        });
        Ok(())
    }

    /// Time per decode step, and with `slm gpu opts ... profile` what each
    /// kernel took in the last decode step and the last prompt step, to the
    /// console.
    pub fn print_profile(&self) {
        let n = self.decode_steps.max(1);
        let mut line = String::new();
        let _ = write!(
            line,
            "[slm] decode {} steps: gpu {} us, wait {} us, evict {} us, whole step {} us; last prefill {} rows gpu {} us, without logits {} rows gpu {} us\n\0",
            self.decode_steps,
            self.decode_gpu_ns / 1000 / n,
            self.decode_wait_us / n,
            self.decode_evict_us / n,
            self.decode_wall_ns / 1000 / n,
            self.prefill_last.0,
            self.prefill_last.1 / 1000,
            self.prefill_last_cut.0,
            self.prefill_last_cut.1 / 1000
        );
        crate::kernel_ffi::print(line.as_bytes());
        self.print_step_log();
        self.print_kernel_times("decode", SHAPE_DECODE, &self.decode);
        if let Some(p) = self.prefill.as_ref() {
            self.print_kernel_times("prefill", SHAPE_PREFILL, p);
        }
    }

    /// One line per group of [`kernel_times`] for the last step of `shape`.
    /// Zeros unless opened with profile.
    fn print_kernel_times(&self, step: &str, shape: u32, plan: &Plan) {
        let mut times = alloc::vec![0u64; plan.ops.len()];
        let cap = u32::try_from(times.len()).unwrap_or(u32::MAX);
        // SAFETY: the handle is open and `times` holds `cap` values. The
        // caller owns the session (it holds a lease, see
        // rust_slm_session_gpu_profile), so no step of it is running.
        unsafe { slm_prog_profile(self.h, shape, times.as_mut_ptr(), cap) };
        for t in kernel_times(plan, &times) {
            let mut l = String::new();
            let _ = write!(l, "[slm]   {step} {:?}", t.kernel);
            if let Some(name) = t.tensor {
                let _ = write!(l, " {name} K={} N={}", t.k, t.n);
            }
            if t.last_row {
                l.push_str(" last row");
            }
            let _ = write!(l, ": {} launches, {} us\n\0", t.launches, t.ns / 1000);
            crate::kernel_ffi::print(l.as_bytes());
        }
    }

    /// What a decode token runs, for `slm stats --gpu`.
    pub fn plan_facts(&self) -> PlanFacts {
        let mut f = PlanFacts {
            launches: self.launches,
            barriers: self.barriers,
            marks: self.mark_class.len().saturating_sub(1) as u32,
            arena_bytes: self.data_bytes,
            ..PlanFacts::default()
        };
        f.class_tier = [Tier::Simt as u32; OP_CLASSES];
        for (op, class) in self.decode.ops.iter().zip(self.decode.class.iter()) {
            f.class_launches[*class as usize] += 1;
            let block_bytes = match op.kernel {
                Kernel::MmQ4k => 144u64,
                Kernel::MmQ6k => 210,
                _ => continue,
            };
            let (k, n) = (op.dim[0] as u64, op.dim[1] as u64);
            let blocks = k / 256;
            f.weight_bytes += blocks * block_bytes * n;
            if self.simt {
                f.macs_simt += k * n;
            } else {
                f.class_tier[*class as usize] = Tier::Hmma as u32;
                f.macs_tc += k * n;
                // scripts/cuda/harness/slm_forward.cu: 16 mma per weight block
                // per tile, one row. A tile holds MM_TILE_ROWS weight rows.
                f.mma += n.div_ceil(MM_TILE_ROWS) * blocks * 16;
            }
        }
        let d = &self.dims;
        let (l, nq, nkv, hd) = (d.layers as u64, d.n_head as u64, d.n_head_kv as u64, d.head_dim as u64);
        f.gqa_macs_per_pos = 2 * l * nq * hd;
        f.gqa_on_hmma = gqa_on_hmma(d.n_head, d.n_head_kv, d.head_dim);
        if f.gqa_on_hmma {
            f.class_tier[OpClass::Gqa as usize] = Tier::Hmma as u32;
        }
        f.kv_bytes_per_pos = 2 * l * nkv * hd * FP16;
        f
    }

    /// Mean GPU time per step, in microseconds.
    pub fn gpu_us_per_token(&self) -> u64 {
        if self.tokens == 0 {
            0
        } else {
            self.gpu_ns_total / 1000 / self.tokens
        }
    }
}

impl Drop for GpuProgram {
    fn drop(&mut self) {
        // SAFETY: the handle came from slm_prog_open and is closed once.
        unsafe { slm_prog_close(self.h) };
    }
}

/// Round-trip FP16 sum, the semantics the ADD kernel must match.
pub fn add_f16(a: u16, b: u16) -> u16 {
    f32_to_f16(f16_to_f32(a) + f16_to_f32(b))
}

// ---------------------------------------------------------------------------
// Smoke (`slm gpu smoke`)
// ---------------------------------------------------------------------------

/// Keep in step with `SlmGpuSmokeReport` in slm_ffi.h.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct SmokeReport {
    pub launches: u32,
    /// Elements off by more than 1%, compared with the CPU's result.
    pub bad_elements: u32,
    pub gpu_ns: u64,
    pub wait_us: u64,
    pub evict_us: u64,
}

/// A chain of `n` dependent RMSNorm launches over one program: x -> y -> x.
/// Needs only a kernel that ships today, so it checks the launch, barrier,
/// semaphore and evict machinery without any model. Each launch's input is
/// the previous one's output, so a missing barrier shows up in the result.
///
/// `width` is the row length, a multiple of 32: a small one leaves mostly the
/// launch and barrier cost in the per-launch time.
pub fn smoke(n: u32, width: u32, rep: &mut SmokeReport) -> Result<(), &'static str> {
    #[allow(non_snake_case)]
    let N = width as usize;
    if n == 0 {
        return Err("no launches");
    }
    if N == 0 || N % 32 != 0 {
        return Err("width is not a multiple of 32");
    }
    let data_bytes = (2 * N * 2 + N * 4 + 4096) as u64;
    let args = OpenArgs {
        weights: core::ptr::null(),
        weights_bytes: 0,
        data_bytes,
        step_bytes: 256,
        max_launches: [n, 0],
        flags: OPT_FLAGS.load(core::sync::atomic::Ordering::Relaxed) & (FLAG_LEAN_QMD | FLAG_PROFILE),
        barrier: OPT_BARRIER.load(core::sync::atomic::Ordering::Relaxed),
    };
    let mut out = OpenOut::default();
    // SAFETY: both pointers are to live locals of the declared types.
    let rc = unsafe { slm_prog_open(&args, &mut out) };
    if rc != 0 {
        return Err(err_message(rc));
    }
    struct Close(i32);
    impl Drop for Close {
        fn drop(&mut self) {
            // SAFETY: opened above, closed once.
            unsafe { slm_prog_close(self.0) };
        }
    }
    let h = out.handle;
    let _close = Close(h);

    let mut x = alloc::vec![0u16; N];
    let mut gamma = alloc::vec![0u16; N];
    let mut gamma32 = alloc::vec![0f32; N];
    for i in 0..N {
        x[i] = f32_to_f16(((i % 97) as f32 - 48.0) / 16.0);
        // Exact in FP16, so the kernel's F32 gamma and the reference agree.
        gamma32[i] = 1.0 + (i % 5) as f32 / 8.0;
        gamma[i] = f32_to_f16(gamma32[i]);
    }
    let (a_off, b_off, g_off) = (0usize, N * 2, 2 * N * 2);
    // SAFETY: the data region holds data_bytes, more than these three rows.
    unsafe {
        core::ptr::copy_nonoverlapping(x.as_ptr() as *const u8, (out.data_cpu + a_off) as *mut u8, N * 2);
        core::ptr::copy_nonoverlapping(gamma32.as_ptr() as *const u8, (out.data_cpu + g_off) as *mut u8, N * 4);
        slm_prog_clean(h, out.data_cpu as *const u8, data_bytes as usize);
    }
    for i in 0..n {
        let (from, to) = if i % 2 == 0 { (a_off, b_off) } else { (b_off, a_off) };
        let op = ProgOp {
            kernel: Kernel::RmsNorm as u32,
            rows: 1,
            dim: [N as u32, 0, 0, 0],
            ptr: [
                out.data_gpu_va + from as u64,
                out.data_gpu_va + g_off as u64,
                out.data_gpu_va + to as u64,
                0,
                0,
            ],
            scal: [BENCH_RMS_EPS.to_bits(), 0],
        };
        if i > 0 {
            // SAFETY: the handle is open.
            let rc = unsafe { slm_prog_barrier(h, 0) };
            if rc < 0 {
                return Err(err_message(rc));
            }
        }
        // SAFETY: `op` outlives the call.
        let rc = unsafe { slm_prog_add(h, 0, &op) };
        if rc < 0 {
            return Err(err_message(rc));
        }
    }
    // SAFETY: the handle is open.
    let rc = unsafe { slm_prog_finish(h, 0) };
    if rc < 0 {
        return Err(err_message(rc));
    }
    let mut st = RunStats::default();
    // SAFETY: as above; `st` outlives the call.
    let rc = unsafe { slm_prog_run(h, 0, &mut st) };
    if rc != 0 {
        return Err(err_message(rc));
    }

    let result_off = if n % 2 == 1 { b_off } else { a_off };
    let p = (out.data_cpu + result_off) as *const u8;
    // SAFETY: the row is in the data region and the GPU has finished.
    let got = unsafe {
        slm_prog_invalidate(h, p, N * 2);
        core::slice::from_raw_parts(p as *const u16, N)
    };
    // CPU reference: the same chain.
    let mut cur = x;
    let mut next = alloc::vec![0u16; N];
    for _ in 0..n {
        crate::inference::ops_transformer::rmsnorm(&cur, &gamma, BENCH_RMS_EPS, &mut next)
            .ok_or("reference rmsnorm failed")?;
        core::mem::swap(&mut cur, &mut next);
    }
    let bad = got
        .iter()
        .zip(cur.iter())
        .filter(|(g, c)| {
            let (gv, cv) = (f16_to_f32(**g), f16_to_f32(**c));
            !((gv - cv).abs() <= 0.01 * cv.abs() + 1e-3)
        })
        .count();
    rep.launches = n;
    rep.bad_elements = bad as u32;
    rep.gpu_ns = st.gpu_ns;
    rep.wait_us = st.wait_us;
    rep.evict_us = st.evict_us;
    Ok(())
}

// ---------------------------------------------------------------------------
// Golden comparison (`slm gpu golden`)
// ---------------------------------------------------------------------------

/// Keep in step with `SlmGpuGoldenReport` in slm_ffi.h.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct GoldenReport {
    /// Steps compared.
    pub steps: u32,
    /// First step with a logit off by more than [`GOLDEN_LLAMA_TOLERANCE`], or -1.
    pub first_bad_step: i32,
    pub first_bad_index: i32,
    /// Thousandths, since kernel C has no floating point.
    pub first_bad_got_milli: i32,
    pub first_bad_want_milli: i32,
    /// Largest error over all steps, in thousandths.
    pub max_err_milli: i32,
    /// Steps where the top logit is the token llama.cpp's top logit is.
    pub argmax_matches: u32,
    /// First step over [`GOLDEN_EXACT_TOLERANCE`] from the exact reference, or -1.
    pub exact_first_bad_step: i32,
    /// Largest error against the exact reference, in thousandths.
    pub exact_max_err_milli: i32,
    pub gpu_us_per_token: u64,
}

/// Run the fixture's prompt and greedy continuation on a program and compare
/// every step's logits with llama.cpp's. With `batched`, the prompt goes in
/// as one prefill step, so only its last row has a reference.
pub fn golden_run(model: u32, rec: &[u8], batched: bool, rep: &mut GoldenReport) -> Result<(), &'static str> {
    use crate::slm::golden::Records;
    let r = Records::new(rec).ok_or("bad record file")?;
    let (ids, tokens, logits, n_vocab) = match (
        r.u32s("prompt.ids"),
        r.u32s("greedy.tokens"),
        r.f32s("greedy.logits"),
        r.u32s("greedy.n_vocab"),
    ) {
        (Ok(a), Ok(b), Ok(c), Ok(d)) if !d.is_empty() && d[0] != 0 && !a.is_empty() => {
            (a, b, c, d[0] as usize)
        }
        _ => return Err("record file is missing fields"),
    };
    let info = crate::slm::registry::get_info(model as usize).ok_or("model not loaded")?;
    if info.vocab_size as usize != n_vocab {
        return Err("record file is for another model");
    }
    let ctx = 64usize;
    let rope = crate::slm::registry::with_loaded_slm(model as usize, |slm| slm.rope_table(ctx))
        .ok_or("model not loaded")??;
    let prep = crate::slm::registry::with_loaded_slm(model as usize, |slm| {
        GpuProgram::prepare(slm, info.vocab_size)
    })
    .ok_or("model not loaded")?;
    let mut prog = prep
        .and_then(|i| GpuProgram::build_prepared(i, ctx, &rope.cos_sin))
        .map_err(|e| match e {
            BuildError::NoBackend => "no SLM-OS-built GPU channel (needs a UEFI-direct boot)",
            BuildError::Failed(w) => w,
        })?;

    // The exact CPU reference, in memory of its own with the arena's layout.
    let weights = crate::slm::registry::with_loaded_slm(model as usize, |slm| {
        slm.weight_bytes().map(|b| (b.as_ptr() as usize, b.len()))
    })
    .flatten()
    .ok_or("model has no weight bytes")?;
    let mut ref_data = alloc::vec![0u64; prog.arena.data_bytes as usize / 8 + 1];
    let mut ref_step = alloc::vec![0u64; prog.arena.step_bytes as usize / 8 + 1];
    let mem = reference::Mem {
        weights_va: prog.bases.weights,
        weights: weights.0,
        weights_len: weights.1,
        data_va: prog.bases.data,
        data: ref_data.as_mut_ptr() as usize,
        data_len: prog.arena.data_bytes as usize,
        step_va: prog.bases.step,
        step: ref_step.as_mut_ptr() as usize,
        step_len: prog.arena.step_bytes as usize,
        exact: true,
    };
    // SAFETY: the arena reserves room for the table at `rope`.
    unsafe {
        core::ptr::copy_nonoverlapping(
            rope.cos_sin.as_ptr() as *const u8,
            (mem.data + prog.arena.rope as usize) as *mut u8,
            rope.cos_sin.len() * 4,
        );
    }

    let steps = logits.len() / n_vocab;
    let mut out = Vec::new();
    let mut exact = Vec::new();
    rep.first_bad_step = -1;
    rep.first_bad_index = -1;
    rep.exact_first_bad_step = -1;
    rep.max_err_milli = 0;
    rep.exact_max_err_milli = 0;
    rep.argmax_matches = 0;
    rep.steps = 0;
    let (mut max_err, mut exact_max) = (0.0f32, 0.0f32);
    let mut step = 0usize;
    let mut compare = |step: usize, out: &[f32], exact: &[f32], rep: &mut GoldenReport| {
        let want = &logits[step * n_vocab..(step + 1) * n_vocab];
        let top = |v: &[f32]| {
            let mut b = 0usize;
            for i in 0..v.len() {
                if v[i] > v[b] {
                    b = i;
                }
            }
            b
        };
        if top(out) == top(want) {
            rep.argmax_matches += 1;
        }
        let (mut step_max, mut step_exact) = (0.0f32, 0.0f32);
        for i in 0..n_vocab {
            let e = (out[i] - want[i]).abs();
            if !(e <= step_max) {
                step_max = e;
            }
            if !(e <= GOLDEN_LLAMA_TOLERANCE) && rep.first_bad_step < 0 {
                rep.first_bad_step = step as i32;
                rep.first_bad_index = i as i32;
                rep.first_bad_got_milli = (out[i] * 1000.0) as i32;
                rep.first_bad_want_milli = (want[i] * 1000.0) as i32;
            }
            let x = (out[i] - exact[i]).abs();
            if !(x <= step_exact) {
                step_exact = x;
            }
            if !(x <= GOLDEN_EXACT_TOLERANCE) && rep.exact_first_bad_step < 0 {
                rep.exact_first_bad_step = step as i32;
            }
        }
        max_err = max_err.max(step_max);
        exact_max = exact_max.max(step_exact);
        rep.max_err_milli = (max_err * 1000.0) as i32;
        rep.exact_max_err_milli = (exact_max * 1000.0) as i32;
        rep.steps += 1;
        let mut line = String::new();
        let _ = write!(
            line,
            "[slm] golden step {step}: vs llama.cpp {} milli, vs exact {} milli\n\0",
            (step_max * 1000.0) as i32,
            (step_exact * 1000.0) as i32
        );
        crate::kernel_ffi::print(line.as_bytes());
    };
    let mut pos = 0usize;
    if batched && ids.len() >= 2 && (prog.max_batch as usize) >= ids.len() {
        // As a prompt longer than a batch: a step without logits (#1166), then
        // one with. The fixture's prompt is short, so its greedy tokens go in
        // too. First, while the KV cache is empty, so the second step has only
        // the first one's rows to attend to.
        let fed: Vec<u32> = ids.iter().chain(tokens.iter()).copied().take(steps.min(prog.max_batch as usize)).collect();
        let half = fed.len() / 2;
        if half >= 2 {
            prog.run_no_logits(&fed[..half], 0)?;
            prog.reference_step(&mem, &fed[..half], 0, &mut exact)?;
            prog.run(&fed[half..], half, &mut out)?;
            prog.reference_step(&mem, &fed[half..], half, &mut exact)?;
            compare(fed.len() - 1, &out, &exact, rep);
        }
        prog.run(&ids, 0, &mut out)?;
        prog.reference_step(&mem, &ids, 0, &mut exact)?;
        pos = ids.len();
        step = ids.len() - 1;
        compare(step, &out, &exact, rep);
        step += 1;
    }
    while step < steps {
        let t = if step < ids.len() {
            ids[step]
        } else {
            *tokens.get(step - ids.len()).ok_or("record file is short")?
        };
        let toks = [t];
        prog.run(&toks, pos, &mut out)?;
        prog.reference_step(&mem, &toks, pos, &mut exact)?;
        compare(step, &out, &exact, rep);
        pos += 1;
        step += 1;
    }
    rep.gpu_us_per_token = prog.gpu_us_per_token();
    Ok(())
}

// ---------------------------------------------------------------------------
// CPU reference of the kernels
// ---------------------------------------------------------------------------

/// What each kernel in `scripts/cuda/slm/` must compute, on the CPU, driven by
/// the same `ProgOp` the GPU gets. The software GPU in the host tests runs on
/// it, and `slm gpu opcheck` compares it with the real kernels.
pub mod reference {
    use super::*;
    use crate::inference::ops_transformer::{gqa_decode_step, matmul_quant_rows, swiglu_elementwise};
    use crate::inference::quant::dequantize_row_any;

    /// Where GPU VAs land for the CPU.
    pub struct Mem {
        pub weights_va: u64,
        pub weights: usize,
        pub weights_len: usize,
        pub data_va: u64,
        pub data: usize,
        pub data_len: usize,
        pub step_va: u64,
        pub step: usize,
        pub step_len: usize,
        /// Matmuls as exact dot products over dequantized weights, instead of
        /// the CPU path's Q8_K rounding of activations for Q4_K.
        pub exact: bool,
    }

    /// `len` bytes at `va`, all inside one region, or `Err`. Every pointer
    /// [`exec`] dereferences comes from here, so an op whose shape or
    /// pointers don't fit the regions is an error, never a stray access
    /// (this runs from `slm gpu opcheck` and `slm gpu golden`).
    fn at(s: &Mem, va: u64, len: usize) -> Result<*mut u8, &'static str> {
        let inside = |base: u64, size: usize| {
            va >= base && (va - base).checked_add(len as u64).is_some_and(|end| end <= size as u64)
        };
        if inside(s.step_va, s.step_len) {
            Ok((s.step + (va - s.step_va) as usize) as *mut u8)
        } else if inside(s.data_va, s.data_len) {
            Ok((s.data + (va - s.data_va) as usize) as *mut u8)
        } else if inside(s.weights_va, s.weights_len) {
            Ok((s.weights + (va - s.weights_va) as usize) as *mut u8)
        } else {
            Err("reference: op reaches outside the program's memory")
        }
    }

    fn bytes(n: usize, size: usize) -> Result<usize, &'static str> {
        n.checked_mul(size).ok_or("reference: op too large")
    }

    fn u16s<'a>(p: *const u8, n: usize) -> &'a [u16] {
        // SAFETY: `p` came from `at` with at least `n * 2` bytes, and the
        // regions are FP16-aligned (256 B arena offsets, 2 B element strides).
        unsafe { core::slice::from_raw_parts(p as *const u16, n) }
    }
    fn u16s_mut<'a>(p: *mut u8, n: usize) -> &'a mut [u16] {
        // SAFETY: as `u16s`; the caller holds no other slice over this range.
        unsafe { core::slice::from_raw_parts_mut(p as *mut u16, n) }
    }
    fn rd_u32(p: *const u8, i: usize) -> u32 {
        // SAFETY: `p` came from `at` with room for `i + 1` u32s.
        unsafe { core::ptr::read_unaligned((p as *const u32).add(i)) }
    }
    fn rd_f32(p: *const u8, i: usize) -> f32 {
        // SAFETY: `p` came from `at` with room for `i + 1` f32s.
        unsafe { core::ptr::read_unaligned((p as *const f32).add(i)) }
    }

    /// Run `op` on the CPU over `s`. `Err` for an op this reference can't
    /// run or whose memory doesn't fit `s`; nothing panics.
    pub fn exec(s: &Mem, op: &ProgOp) -> Result<(), &'static str> {
        let rows = op.rows as usize;
        let [a, b, c, d, e] = op.ptr;
        match op.kernel {
            x if x == Kernel::EmbedQ4k as u32 || x == Kernel::EmbedQ6k as u32 => {
                let quant = if x == Kernel::EmbedQ4k as u32 { GgmlType::Q4_K } else { GgmlType::Q6_K };
                let n = op.dim[0] as usize;
                let row_bytes = crate::inference::quant::quant_row_bytes(quant, n).ok_or("reference: bad row")?;
                let ip = at(s, a, bytes(rows, 4)?)?;
                let op_ = at(s, c, bytes(rows, bytes(n, 2)?)?)?;
                let mut f = alloc::vec![0.0f32; n + 256];
                for r in 0..rows {
                    let id = rd_u32(ip, r) as u64;
                    let tp = at(s, b.wrapping_add(id.wrapping_mul(row_bytes as u64)), row_bytes)?;
                    // SAFETY: `at` checked `row_bytes` at `tp`.
                    let w = unsafe { core::slice::from_raw_parts(tp, row_bytes) };
                    dequantize_row_any(quant, w, &mut f[..n]).ok_or("reference: dequant failed")?;
                    // SAFETY: row r is inside the `rows * n * 2` bytes checked at `op_`.
                    let o = u16s_mut(unsafe { op_.add(r * n * 2) }, n);
                    for j in 0..n {
                        o[j] = f32_to_f16(f[j]);
                    }
                }
            }
            x if x == Kernel::RmsNorm as u32 => {
                // As slm_rmsnorm: F32 gamma, F32 accumulator.
                let n = op.dim[0] as usize;
                let eps = f32::from_bits(op.scal[0]);
                let xp = at(s, a, bytes(rows, bytes(n, 2)?)?)?;
                let gp = at(s, b, bytes(n, 4)?)?;
                let op_ = at(s, c, bytes(rows, bytes(n, 2)?)?)?;
                for r in 0..rows {
                    // SAFETY: row r is inside the ranges checked above.
                    let x = u16s(unsafe { xp.add(r * n * 2) }, n).to_vec();
                    // SAFETY: as above.
                    let o = u16s_mut(unsafe { op_.add(r * n * 2) }, n);
                    let mut acc = 0.0f32;
                    for &v in &x {
                        let f = f16_to_f32(v);
                        acc += f * f;
                    }
                    let inv = 1.0 / crate::inference::mathf::sqrtf(acc / n as f32 + eps);
                    for j in 0..n {
                        o[j] = f32_to_f16(f16_to_f32(x[j]) * inv * rd_f32(gp, j));
                    }
                }
            }
            x if x == Kernel::Rope as u32 => {
                // ptr: x, out, table, pos (in place in this plan).
                let heads = op.dim[0] as usize;
                let hd = op.dim[1] as usize;
                let half = hd / 2;
                if a != b {
                    return Err("reference: RoPE runs in place in this plan");
                }
                // Pair i: (i, i + hd/2), or (2i, 2i + 1) under ROPE_NORM (#1431).
                let interleaved = match op.scal[0] {
                    0 => false,
                    ROPE_NORM => true,
                    _ => return Err("reference: unknown RoPE pairing"),
                };
                let vp = at(s, a, bytes(rows, bytes(heads, bytes(hd, 2)?)?)?)?;
                let pp = at(s, d, bytes(rows, 4)?)?;
                for r in 0..rows {
                    let pos = rd_u32(pp, r) as u64;
                    let lut = at(s, c.wrapping_add(pos.wrapping_mul(hd as u64 * 4)), bytes(hd, 4)?)?;
                    for h in 0..heads {
                        // SAFETY: row r, head h is inside the range checked at `vp`.
                        let v = u16s_mut(unsafe { vp.add((r * heads + h) * hd * 2) }, hd);
                        for i in 0..half {
                            let (cs, sn) = (rd_f32(lut, 2 * i), rd_f32(lut, 2 * i + 1));
                            let (j0, j1) = if interleaved { (2 * i, 2 * i + 1) } else { (i, i + half) };
                            let v0 = f16_to_f32(v[j0]);
                            let v1 = f16_to_f32(v[j1]);
                            v[j0] = f32_to_f16(v0 * cs - v1 * sn);
                            v[j1] = f32_to_f16(v0 * sn + v1 * cs);
                        }
                    }
                }
            }
            x if x == Kernel::SwiGlu as u32 => {
                let n = bytes(rows, op.dim[0] as usize)?;
                let (gp, up, op_) = (at(s, a, bytes(n, 2)?)?, at(s, b, bytes(n, 2)?)?, at(s, c, bytes(n, 2)?)?);
                let mut g = u16s(gp, n).to_vec();
                swiglu_elementwise(&mut g, u16s(up, n), n);
                u16s_mut(op_, n).copy_from_slice(&g);
            }
            x if x == Kernel::Gqa as u32 => {
                // Query row r sees positions 0..=pos[r].
                let (nq, nkv, hd) = (op.dim[0] as usize, op.dim[1] as usize, op.dim[2] as usize);
                let qrow = bytes(nq, bytes(hd, 2)?)?;
                let qp = at(s, a, bytes(rows, qrow)?)?;
                let pp = at(s, d, bytes(rows, 4)?)?;
                let op_ = at(s, e, bytes(rows, qrow)?)?;
                for r in 0..rows {
                    let seq = rd_u32(pp, r) as usize + 1;
                    let kv = bytes(seq, bytes(nkv, bytes(hd, 2)?)?)?;
                    let (kp, vp) = (at(s, b, kv)?, at(s, c, kv)?);
                    // SAFETY: row r is inside the ranges checked at `qp` and `op_`.
                    let q = u16s(unsafe { qp.add(r * qrow) }, nq * hd);
                    let k = u16s(kp, seq * nkv * hd);
                    let v = u16s(vp, seq * nkv * hd);
                    // SAFETY: as above.
                    let o = u16s_mut(unsafe { op_.add(r * qrow) }, nq * hd);
                    let mut scratch = alloc::vec![0.0f32; seq];
                    gqa_decode_step(q, k, v, nq, nkv, hd, seq, &mut scratch, o).ok_or("reference: gqa failed")?;
                }
            }
            x if x == Kernel::MmQ4k as u32 || x == Kernel::MmQ6k as u32 => {
                let quant = if x == Kernel::MmQ4k as u32 { GgmlType::Q4_K } else { GgmlType::Q6_K };
                let (kk, n) = (op.dim[0] as usize, op.dim[1] as usize);
                let f16_out = op.scal[0] & MM_OUT_F16 != 0;
                let row_bytes = crate::inference::quant::quant_row_bytes(quant, kk).ok_or("reference: bad row")?;
                let xp = at(s, a, bytes(rows, bytes(kk, 2)?)?)?;
                let wp = at(s, b, bytes(n, row_bytes)?)?;
                let op_ = at(s, c, bytes(rows, bytes(n, if f16_out { 2 } else { 4 })?)?)?;
                let bias = if d != 0 { Some(at(s, d, bytes(n, 4)?)? as *const u8) } else { None };
                // SAFETY: `at` checked `n * row_bytes` at `wp`.
                let w = unsafe { core::slice::from_raw_parts(wp as *const u8, n * row_bytes) };
                let q8_len = crate::inference::quant::q8_k_byte_size(kk).ok_or("reference: bad row")?;
                let mut q8 = alloc::vec![0u8; q8_len];
                let mut dq = alloc::vec![0.0f32; kk + 256];
                let mut af = alloc::vec![0.0f32; kk];
                let mut res = alloc::vec![0.0f32; n];
                for r in 0..rows {
                    // SAFETY: row r is inside the range checked at `xp`.
                    let acts = u16s(unsafe { xp.add(r * kk * 2) }, kk);
                    if s.exact {
                        for (a, &h) in af.iter_mut().zip(acts.iter()) {
                            *a = f16_to_f32(h);
                        }
                        for j in 0..n {
                            dequantize_row_any(quant, &w[j * row_bytes..(j + 1) * row_bytes], &mut dq[..kk])
                                .ok_or("reference: dequant failed")?;
                            let mut acc = 0.0f64;
                            for t in 0..kk {
                                acc += dq[t] as f64 * af[t] as f64;
                            }
                            res[j] = acc as f32;
                        }
                    } else {
                        matmul_quant_rows(quant, w, n, kk, acts, &mut q8, &mut dq, &mut af, &mut res)
                            .ok_or("reference: matmul failed")?;
                    }
                    for j in 0..n {
                        let mut v = res[j];
                        if let Some(bp) = bias {
                            v += rd_f32(bp, j);
                        }
                        // SAFETY: element (r, j) is inside the range checked at `op_`.
                        unsafe {
                            if f16_out {
                                *(op_ as *mut u16).add(r * n + j) = f32_to_f16(v);
                            } else {
                                core::ptr::write_unaligned((op_ as *mut f32).add(r * n + j), v);
                            }
                        }
                    }
                }
            }
            x if x == Kernel::Add as u32 => {
                let n = bytes(rows, op.dim[0] as usize)?;
                let (ap, bp, op_) = (at(s, a, bytes(n, 2)?)?, at(s, b, bytes(n, 2)?)?, at(s, c, bytes(n, 2)?)?);
                let aa = u16s(ap, n).to_vec();
                let bb = u16s(bp, n).to_vec();
                let o = u16s_mut(op_, n);
                for i in 0..n {
                    o[i] = add_f16(aa[i], bb[i]);
                }
            }
            _ => return Err("reference: unknown kernel"),
        }
        Ok(())
    }
}

// ---------------------------------------------------------------------------
// Kernel check against the CPU reference (`slm gpu opcheck`)
// ---------------------------------------------------------------------------

/// Deterministic FP16 activations in about +-4.
struct Lfsr(u32);
impl Lfsr {
    fn next_f16(&mut self) -> u16 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 17;
        self.0 ^= self.0 << 5;
        let v = (self.0 >> 8) as i32 % 8192;
        f32_to_f16(v as f32 / 2048.0)
    }
}

struct OpCheck {
    h: i32,
    mem: reference::Mem,
    data_cpu: usize,
    data_bytes: usize,
    step_cpu: usize,
    step_bytes: usize,
    d: u64,
    s: u64,
    bad: u32,
}

impl OpCheck {
    fn write_u16s(&self, off: usize, n: usize, seed: u32) {
        let mut r = Lfsr(seed | 1);
        let p = (self.data_cpu + off) as *mut u16;
        for i in 0..n {
            // SAFETY: callers keep off + n * 2 inside the data region.
            unsafe { p.add(i).write(r.next_f16()) };
        }
    }

    /// GPU, then reference, on identical inputs. `fill` writes the inputs.
    fn one(&mut self, name: &str, op: &ProgOp, out_off: usize, out_n: usize, f32_out: bool, fill: &dyn Fn(&Self)) {
        self.mem.exact = true;
        self.run_one(name, op, out_off, out_n, f32_out, fill, true);
    }

    /// A matmul, against both references. The exact dot product decides; the
    /// CPU path's Q8_K one is printed for information.
    fn matmul(&mut self, name: &str, op: &ProgOp, out_off: usize, out_n: usize, f32_out: bool, fill: &dyn Fn(&Self)) {
        self.mem.exact = true;
        self.run_one(name, op, out_off, out_n, f32_out, fill, true);
        if op.kernel == Kernel::MmQ4k as u32 && op.rows == 1 {
            self.mem.exact = false;
            let mut label = String::from(name);
            label.push_str(" vs q8k");
            self.run_one(&label, op, out_off, out_n, f32_out, fill, false);
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn run_one(
        &mut self,
        name: &str,
        op: &ProgOp,
        out_off: usize,
        out_n: usize,
        f32_out: bool,
        fill: &dyn Fn(&Self),
        count: bool,
    ) {
        let esz = if f32_out { 4 } else { 2 };
        // SAFETY: both regions are ours and the GPU is idle between checks.
        unsafe {
            core::ptr::write_bytes(self.data_cpu as *mut u8, 0, self.data_bytes);
        }
        fill(self);
        // SAFETY: as above. Everything the GPU reads must be in DRAM.
        unsafe {
            slm_prog_clean(self.h, self.data_cpu as *const u8, self.data_bytes);
            slm_prog_clean(self.h, self.step_cpu as *const u8, self.step_bytes);
        }
        let mut st = RunStats::default();
        // SAFETY: `op` and `st` outlive the calls; the handle is open.
        let rc = unsafe {
            let u = slm_prog_update(self.h, 0, 0, op);
            if u < 0 { u } else { slm_prog_run(self.h, 0, &mut st) }
        };
        if rc != 0 {
            self.report(name, op, [0; 3], 0, st.gpu_ns, err_message(rc));
            self.bad += 1;
            return;
        }
        let outp = (self.data_cpu + out_off) as *const u8;
        // SAFETY: the output lies in the data region and the GPU has finished.
        let gpu: Vec<u8> = unsafe {
            slm_prog_invalidate(self.h, outp, out_n * esz);
            core::slice::from_raw_parts(outp, out_n * esz).to_vec()
        };
        // The reference gets freshly written inputs: some kernels work in place.
        // SAFETY: as above.
        unsafe {
            slm_prog_invalidate(self.h, self.data_cpu as *const u8, self.data_bytes);
            core::ptr::write_bytes(self.data_cpu as *mut u8, 0, self.data_bytes);
        }
        fill(self);
        if let Err(why) = reference::exec(&self.mem, op) {
            self.report(name, op, [0; 3], 0, st.gpu_ns, why);
            self.bad += 1;
            return;
        }
        // SAFETY: as above.
        let cpu = unsafe { core::slice::from_raw_parts(outp, out_n * esz) };
        // `at`: the reference value where the largest error is, to compare that
        // error with the spacing of FP16 numbers there.
        let (mut max_err, mut sq, mut at, mut over) = (0.0f32, 0.0f32, 0.0f32, 0u32);
        for i in 0..out_n {
            let (g, c) = if f32_out {
                let j = i * 4;
                (
                    f32::from_le_bytes([gpu[j], gpu[j + 1], gpu[j + 2], gpu[j + 3]]),
                    f32::from_le_bytes([cpu[j], cpu[j + 1], cpu[j + 2], cpu[j + 3]]),
                )
            } else {
                let j = i * 2;
                (
                    f16_to_f32(u16::from_le_bytes([gpu[j], gpu[j + 1]])),
                    f16_to_f32(u16::from_le_bytes([cpu[j], cpu[j + 1]])),
                )
            };
            let e = (g - c).abs();
            if !(e <= max_err) {
                max_err = e;
                at = c;
            }
            sq += e * e;
            if !(e <= 0.002 * c.abs() + 0.03) {
                over += 1;
            }
        }
        let rms = crate::inference::mathf::sqrtf(sq / out_n as f32);
        let verdict = if over == 0 { "ok" } else { "BAD" };
        if over != 0 && count {
            self.bad += 1;
        }
        let milli = [max_err, at, rms].map(|v| (v * 1000.0) as i32);
        self.report(name, op, milli, over, st.gpu_ns, verdict);
    }

    /// `milli`: the largest error, the reference value there, the RMS error.
    fn report(&self, name: &str, op: &ProgOp, milli: [i32; 3], over: u32, gpu_ns: u64, verdict: &str) {
        let [max_m, at_m, rms_m] = milli;
        // SAFETY: plain query of the program's one launch; no step of it runs.
        let sm = unsafe { slm_prog_sm_config(self.h, 0, 0) };
        let mut line = String::new();
        let _ = write!(
            line,
            "[opcheck] {name} rows={} {verdict}: max {max_m} (at {at_m}) rms {rms_m} milli, {over} over, gpu {} us, smcfg {}/{}/{}\n\0",
            op.rows,
            gpu_ns / 1000,
            sm & 0xFF,
            (sm >> 8) & 0xFF,
            (sm >> 16) & 0xFF
        );
        crate::kernel_ffi::print(line.as_bytes());
    }
}

/// Every kernel, on the real shapes and tensors of model `model`, against the
/// CPU reference with random activations. Returns how many checks failed.
pub fn opcheck(model: u32, simt: bool) -> Result<u32, &'static str> {
    let info = crate::slm::registry::get_info(model as usize).ok_or("model not loaded")?;
    // The pin keeps `slm unload` from freeing the weights while the check
    // has them mapped and reads them on the CPU (#475 W5).
    let (weights, wlen, d, rope_base, arch, _pin) = crate::slm::registry::with_loaded_slm(model as usize, |slm| {
        let w = slm.weight_bytes().map(|b| (b.as_ptr() as usize, b.len()));
        let d = ModelDesc::from_slm(slm, info.vocab_size);
        (w, d, slm.arch().rope_freq_base, slm.arch().architecture, crate::slm::registry::pin_for_gpu(slm))
    })
    .map(|(w, d, r, a, pin)| (w.map_or(0, |x| x.0), w.map_or(0, |x| x.1), d, r, a, pin))
    .ok_or("model not loaded")?;
    let d = d?;
    let dims = d.dims;
    let (hidden, inter, nq, nkv, hd) = (
        dims.hidden as usize,
        dims.intermediate as usize,
        dims.n_head as usize,
        dims.n_head_kv as usize,
        dims.head_dim as usize,
    );
    const POSITIONS: usize = 16;
    // The longest step this library and these weights allow.
    // SAFETY: plain FFI query.
    let mut most = unsafe { slm_prog_max_batch(simt) };
    if !d.weights_fit_long_steps(weights as u64) {
        most = most.min(SHORT_STEP_ROWS);
    }
    let max_rows = most.max(1) as usize;
    let rope = crate::inference::ops_transformer::RopeTable::new(
        hd,
        POSITIONS + max_rows,
        rope_base,
        crate::inference::ops_transformer::RopePairing::for_arch(arch),
    );
    // Two activation buffers, one output, all big enough for max_rows rows of the
    // widest vector, the RoPE table and the logits.
    let row_max = hidden.max(inter).max(nq * hd);
    let a_off = 0usize;
    let b_off = align256((max_rows * row_max * 2) as u64) as usize;
    let o_off = 2 * b_off;
    let k_off = o_off + b_off.max(dims.vocab as usize * 4);
    let kv_bytes = align256(((POSITIONS + max_rows) * nkv * hd * 2) as u64) as usize;
    let v_off = k_off + kv_bytes;
    let rope_off = v_off + kv_bytes;
    let data_bytes = rope_off + rope.cos_sin.len() * 4 + 4096;
    let args = OpenArgs {
        weights: weights as *const u8,
        weights_bytes: wlen as u64,
        data_bytes: data_bytes as u64,
        step_bytes: 4096,
        max_launches: [1, 0],
        flags: OPT_FLAGS.load(core::sync::atomic::Ordering::Relaxed) & FLAG_LEAN_QMD,
        barrier: OPT_BARRIER.load(core::sync::atomic::Ordering::Relaxed),
    };
    let mut out = OpenOut::default();
    // SAFETY: both pointers are to live locals of the declared types.
    let rc = unsafe { slm_prog_open(&args, &mut out) };
    if rc != 0 {
        return Err(err_message(rc));
    }
    struct Close(i32);
    impl Drop for Close {
        fn drop(&mut self) {
            // SAFETY: opened above, closed once.
            unsafe { slm_prog_close(self.0) };
        }
    }
    let _close = Close(out.handle);
    let (da, sa, wa) = (out.data_gpu_va, out.step_gpu_va, out.weights_gpu_va);
    let mut c = OpCheck {
        h: out.handle,
        mem: reference::Mem {
            weights_va: wa,
            weights,
            weights_len: wlen,
            data_va: da,
            data: out.data_cpu,
            data_len: data_bytes,
            step_va: sa,
            step: out.step_cpu,
            step_len: 4096,
            exact: true,
        },
        data_cpu: out.data_cpu,
        data_bytes,
        step_cpu: out.step_cpu,
        step_bytes: 4096,
        d: da,
        s: sa,
        bad: 0,
    };
    // Positions and token ids, read by RoPE, GQA and the embedding.
    let (ids_off, pos_off) = (0usize, 2048usize);
    if max_rows > 512 {
        return Err("the step page is too small for the longest step");
    }
    for r in 0..max_rows {
        // SAFETY: both arrays (at most 512 x 4 B each) fit in the 4096 B step page.
        unsafe {
            ((out.step_cpu + ids_off) as *mut u32).add(r).write((17 + 13 * r as u32) % dims.vocab);
            ((out.step_cpu + pos_off) as *mut u32).add(r).write((POSITIONS + r) as u32);
        }
    }
    let (da_a, da_b, da_o) = (c.d + a_off as u64, c.d + b_off as u64, c.d + o_off as u64);
    let sa_pos = c.s + pos_off as u64;

    // A one-launch program, rewritten for each check.
    let add = ProgOp {
        kernel: Kernel::Add as u32,
        rows: 1,
        dim: [32, 0, 0, 0],
        ptr: [da_a, da_b, da_o, 0, 0],
        scal: [0, 0],
    };
    // SAFETY: the handle is open and `add` outlives the calls.
    unsafe {
        let r = slm_prog_add(c.h, 0, &add);
        if r < 0 {
            return Err(err_message(r));
        }
        let r = slm_prog_finish(c.h, 0);
        if r < 0 {
            return Err(err_message(r));
        }
    }
    let simt_flag = if simt { MM_SIMT } else { 0 };

    let l0 = d.layers[0];
    let other_down = d.layers.iter().find(|l| l.down.kernel as u32 != l0.down.kernel as u32);
    let fill_a = |n: usize| move |c: &OpCheck| c.write_u16s(a_off, n, 0x1234);

    // Each kernel and launch that `slm_prog_op_sass` and `pf_sass` choose by the
    // row count: pf8 with one full group and with three (129), pf16 with a
    // partly filled group (65) and with two full ones.
    for rows in [1usize, 2, 9, 63, 64, 65, 129, 256].into_iter().filter(|&r| r <= max_rows) {
        // Matmuls: both quant types, biased and not, FP16 and FP32 out.
        let mm = |c: &mut OpCheck, name: &str, m: &Matmul, k: usize, n: usize, f16: bool, r: usize| {
            let op = ProgOp {
                kernel: m.kernel as u32,
                rows: r as u32,
                dim: [k as u32, n as u32, 0, 0],
                ptr: [da_a, wa + m.w_off, da_o, m.bias_off.map_or(0, |b| wa + b), 0],
                scal: [if f16 { MM_OUT_F16 } else { 0 }, simt_flag],
            };
            c.matmul(name, &op, o_off, r * n, !f16, &fill_a(r * k));
        };
        mm(&mut c, "mm_q", &l0.q, hidden, nq * hd, true, rows);
        mm(&mut c, "mm_k", &l0.k, hidden, nkv * hd, true, rows);
        mm(&mut c, "mm_gate", &l0.gate, hidden, inter, true, rows);
        mm(&mut c, "mm_down", &l0.down, inter, hidden, true, rows);
        // Q4_K_M files mix types: half the ffn_down are Q6_K, half Q4_K, and
        // layer 0 has only one of them.
        if let Some(l) = other_down {
            mm(&mut c, "mm_down_alt", &l.down, inter, hidden, true, rows);
        }
        mm(&mut c, "mm_o", &l0.o, nq * hd, hidden, true, rows);

        let op = ProgOp {
            kernel: d.embed.kernel as u32,
            rows: rows as u32,
            dim: [hidden as u32, 0, 0, 0],
            ptr: [c.s + ids_off as u64, wa + d.embed.w_off, da_o, 0, 0],
            scal: [0, 0],
        };
        c.one("embed", &op, o_off, rows * hidden, false, &|_| {});

        let op = ProgOp {
            kernel: Kernel::RmsNorm as u32,
            rows: rows as u32,
            dim: [hidden as u32, 0, 0, 0],
            ptr: [da_a, wa + d.norms[0].0, da_o, 0, 0],
            scal: [d.rms_eps.to_bits(), 0],
        };
        c.one("rmsnorm", &op, o_off, rows * hidden, false, &fill_a(rows * hidden));

        let op = ProgOp {
            kernel: Kernel::Add as u32,
            rows: rows as u32,
            dim: [hidden as u32, 0, 0, 0],
            ptr: [da_a, da_b, da_o, 0, 0],
            scal: [0, 0],
        };
        c.one("add", &op, o_off, rows * hidden, false, &|c: &OpCheck| {
            c.write_u16s(a_off, rows * hidden, 0x1234);
            c.write_u16s(b_off, rows * hidden, 0x777);
        });

        let op = ProgOp {
            kernel: Kernel::SwiGlu as u32,
            rows: rows as u32,
            dim: [inter as u32, 0, 0, 0],
            ptr: [da_a, da_b, da_o, 0, 0],
            scal: [0, 0],
        };
        c.one("swiglu", &op, o_off, rows * inter, false, &|c: &OpCheck| {
            c.write_u16s(a_off, rows * inter, 0x1234);
            c.write_u16s(b_off, rows * inter, 0x777);
        });

        // RoPE at positions above 0 (position 0 is the identity), in place.
        let table = rope.cos_sin.as_ptr() as usize;
        let table_len = rope.cos_sin.len() * 4;
        let fill_rope = move |c: &OpCheck| {
            c.write_u16s(a_off, rows * nq * hd, 0x1234);
            // SAFETY: rope_off + table_len is inside the data region.
            unsafe {
                core::ptr::copy_nonoverlapping(table as *const u8, (c.data_cpu + rope_off) as *mut u8, table_len);
            }
        };
        let op = ProgOp {
            kernel: Kernel::Rope as u32,
            rows: rows as u32,
            dim: [nq as u32, hd as u32, 0, 0],
            ptr: [da_a, da_a, c.d + rope_off as u64, sa_pos, 0],
            scal: [0, 0],
        };
        c.one("rope", &op, a_off, rows * nq * hd, false, &fill_rope);
        // The interleaved kernel too, whichever the model uses (#1431).
        let op = ProgOp { scal: [ROPE_NORM, 0], ..op };
        c.one("rope_norm", &op, a_off, rows * nq * hd, false, &fill_rope);

        // Attention over POSITIONS + r positions: the mask and GQA grouping.
        let n_pos = POSITIONS + rows;
        let op = ProgOp {
            kernel: Kernel::Gqa as u32,
            rows: rows as u32,
            dim: [nq as u32, nkv as u32, hd as u32, 0],
            ptr: [da_a, c.d + k_off as u64, c.d + v_off as u64, sa_pos, da_o],
            scal: [0, 0],
        };
        c.one("gqa", &op, o_off, rows * nq * hd, false, &|c: &OpCheck| {
            c.write_u16s(a_off, rows * nq * hd, 0x1234);
            c.write_u16s(k_off, n_pos * nkv * hd, 0x5555);
            c.write_u16s(v_off, n_pos * nkv * hd, 0x2468);
        });
    }
    // The LM head: one row, FP32 logits.
    let lm = d.lm_head;
    let op = ProgOp {
        kernel: lm.kernel as u32,
        rows: 1,
        dim: [hidden as u32, dims.vocab, 0, 0],
        ptr: [da_a, wa + lm.w_off, da_o, 0, 0],
        scal: [0, simt_flag],
    };
    c.matmul("lm_head", &op, o_off, dims.vocab as usize, true, &fill_a(hidden));
    Ok(c.bad)
}

// ---------------------------------------------------------------------------
// Software GPU for host tests
// ---------------------------------------------------------------------------

#[cfg(test)]
pub mod soft {
    //! `slm_prog_*` implemented on the CPU kernels. Interprets the exact
    //! `ProgOp`s the C layer would encode, including their VAs, so a wrong
    //! pointer, stride, position or barrier-free dependency shows up as a
    //! wrong logit against llama.cpp.
    use super::*;
    use std::sync::Mutex;

    pub const W_BASE: u64 = 0x10_0000_0000;
    pub const D_BASE: u64 = 0x20_0000_0000;
    pub const S_BASE: u64 = 0x30_0000_0000;

    pub struct Soft {
        pub weights: usize,
        pub weights_len: usize,
        pub data: Vec<u8>,
        pub step: Vec<u8>,
        pub shapes: [Vec<(ProgOp, usize)>; 2],
        pub barriers: [Vec<usize>; 2],
        /// Launches before each shape's cut.
        pub cuts: [Option<usize>; 2],
        pub runs: u32,
        pub open: bool,
    }

    /// Failure injection and backend selection.
    pub struct Knobs {
        pub no_backend: bool,
        pub max_batch: u32,
        /// Fail run number N (0-based) with this rc.
        pub fail_run: Option<(u32, i32)>,
        pub closes: u32,
        /// An open ran while the registry spinlock was held (#475 W-B).
        pub opened_under_registry_lock: bool,
        /// Closes find the program lock held elsewhere (#1159): the
        /// program's weights stay mapped, in [`DEFERRED`], until
        /// [`finish_deferred_closes`] plays the lock holder's unlock.
        pub defer_close: bool,
        /// Programs opened, and the rows of every successful run in order
        /// (the first op's rows), across programs.
        pub opens: u32,
        pub run_rows: Vec<u32>,
        /// Which of those stopped at the cut (#1166).
        pub run_cut: Vec<bool>,
        /// A whole prefill run does only what comes before the cut: logits
        /// that are an older step's.
        pub whole_runs_stop_at_cut: bool,
        /// During the first run, ask this session to stop.
        pub stop_session: Option<u32>,
        /// Run every RoPE op half-split, whatever its pairing flag: the
        /// GPU program before #1431, for the fixture's fail-before test.
        pub force_rope_half_split: bool,
    }

    /// Weight ranges (address, bytes) of closed programs whose PTEs the
    /// kernel has not removed yet.
    pub static DEFERRED: Mutex<Vec<(usize, usize)>> = Mutex::new(Vec::new());

    /// The lock holder's unlock: it finishes every deferred close.
    pub fn finish_deferred_closes() {
        DEFERRED.lock().unwrap().clear();
    }

    pub static STATE: Mutex<Option<Soft>> = Mutex::new(None);
    pub static MARKED_RUNS: core::sync::atomic::AtomicU32 = core::sync::atomic::AtomicU32::new(0);
    pub static KNOBS: Mutex<Knobs> = Mutex::new(Knobs {
        no_backend: false,
        max_batch: 64,
        fail_run: None,
        closes: 0,
        opened_under_registry_lock: false,
        defer_close: false,
        opens: 0,
        run_rows: Vec::new(),
        run_cut: Vec::new(),
        whole_runs_stop_at_cut: false,
        stop_session: None,
        force_rope_half_split: false,
    });

    pub fn reset_knobs() {
        let mut k = KNOBS.lock().unwrap();
        *k = Knobs {
            no_backend: false,
            max_batch: 64,
            fail_run: None,
            closes: 0,
            opened_under_registry_lock: false,
            defer_close: false,
            opens: 0,
            run_rows: Vec::new(),
            run_cut: Vec::new(),
            whole_runs_stop_at_cut: false,
            stop_session: None,
            force_rope_half_split: false,
        };
        finish_deferred_closes();
    }

    /// The knobs, locked.
    pub fn knobs() -> std::sync::MutexGuard<'static, Knobs> {
        KNOBS.lock().unwrap()
    }

    fn mem_of(s: &mut Soft) -> reference::Mem {
        reference::Mem {
            weights_va: W_BASE,
            weights: s.weights,
            weights_len: s.weights_len,
            data_va: D_BASE,
            data: s.data.as_mut_ptr() as usize,
            data_len: s.data.len(),
            step_va: S_BASE,
            step: s.step.as_mut_ptr() as usize,
            step_len: s.step.len(),
            // What the kernels compute: no Q8_K in them.
            exact: true,
        }
    }

    fn exec(s: &mut Soft, op: &ProgOp) {
        reference::exec(&mem_of(s), op).unwrap();
    }

    #[no_mangle]
    extern "C" fn slm_prog_available() -> i32 {
        !KNOBS.lock().unwrap().no_backend as i32
    }
    #[no_mangle]
    extern "C" fn slm_prog_open(a: *const OpenArgs, out: *mut OpenOut) -> i32 {
        if crate::slm::registry::lock_held_for_tests() {
            KNOBS.lock().unwrap().opened_under_registry_lock = true;
        }
        let mut k = KNOBS.lock().unwrap();
        k.opens += 1;
        let a = unsafe { &*a };
        let mut st = STATE.lock().unwrap();
        // 8-aligned host memory stands in for PMM pages.
        let data = alloc::vec![0u8; a.data_bytes as usize];
        let step = alloc::vec![0u8; a.step_bytes as usize];
        let mut s = Soft {
            weights: a.weights as usize,
            weights_len: a.weights_bytes as usize,
            data,
            step,
            shapes: [Vec::new(), Vec::new()],
            barriers: [Vec::new(), Vec::new()],
            cuts: [None, None],
            runs: 0,
            open: true,
        };
        let o = unsafe { &mut *out };
        *o = OpenOut {
            handle: 0,
            weights_big: 1,
            weights_gpu_va: W_BASE,
            data_gpu_va: D_BASE,
            step_gpu_va: S_BASE,
            data_cpu: s.data.as_mut_ptr() as usize,
            step_cpu: s.step.as_mut_ptr() as usize,
            weights_map_us: 0,
            table_pages_added: 0,
            pad: 0,
        };
        *st = Some(s);
        0
    }
    #[no_mangle]
    extern "C" fn slm_prog_close(_h: i32) {
        let defer = {
            let mut k = KNOBS.lock().unwrap();
            k.closes += 1;
            k.defer_close
        };
        let closed = STATE.lock().unwrap().take();
        if let (true, Some(s)) = (defer, closed) {
            DEFERRED.lock().unwrap().push((s.weights, s.weights_len));
        }
    }
    /// As the kernel's: an open program, or a deferred close, mapping any
    /// byte of the range.
    #[no_mangle]
    extern "C" fn slm_prog_weights_mapped(cpu: *const u8, bytes: u64) -> i32 {
        let lo = cpu as usize;
        let hi = lo + bytes as usize;
        let hits = |w: usize, n: usize| n != 0 && w < hi && lo < w + n;
        let open = STATE.lock().unwrap().as_ref().is_some_and(|s| s.open && hits(s.weights, s.weights_len));
        let deferred = DEFERRED.lock().unwrap().iter().any(|&(w, n)| hits(w, n));
        (open || deferred) as i32
    }
    #[no_mangle]
    extern "C" fn slm_prog_add(_h: i32, shape: u32, op: *const ProgOp) -> i32 {
        let mut g = STATE.lock().unwrap();
        let s = g.as_mut().unwrap();
        let idx = s.shapes[shape as usize].len();
        let bars = s.barriers[shape as usize].len();
        s.shapes[shape as usize].push((unsafe { *op }, bars));
        idx as i32
    }
    #[no_mangle]
    extern "C" fn slm_prog_barrier(_h: i32, shape: u32) -> i32 {
        let mut g = STATE.lock().unwrap();
        let s = g.as_mut().unwrap();
        let at = s.shapes[shape as usize].len();
        s.barriers[shape as usize].push(at);
        0
    }
    #[no_mangle]
    extern "C" fn slm_prog_mark(_h: i32, _shape: u32) -> i32 {
        0
    }
    #[no_mangle]
    extern "C" fn slm_prog_cut(_h: i32, shape: u32) -> i32 {
        let mut g = STATE.lock().unwrap();
        let s = g.as_mut().unwrap();
        let at = s.shapes[shape as usize].len();
        assert!(s.cuts[shape as usize].replace(at).is_none(), "cut twice");
        0
    }
    /// One microsecond per interval, so a test can add up what reaches a class.
    #[no_mangle]
    extern "C" fn slm_prog_run_marked(h: i32, shape: u32, stats: *mut RunStats, ns: *mut u64, cap: u32) -> i32 {
        MARKED_RUNS.fetch_add(1, core::sync::atomic::Ordering::Relaxed);
        let rc = slm_prog_run(h, shape, stats);
        for i in 0..cap as usize {
            // SAFETY: the caller's array holds `cap` values.
            unsafe { *ns.add(i) = 1000 };
        }
        rc
    }
    #[no_mangle]
    extern "C" fn slm_prog_finish(_h: i32, _shape: u32) -> i32 {
        0
    }
    #[no_mangle]
    extern "C" fn slm_prog_patch(_h: i32, shape: u32, idx: u32, op: *const ProgOp) -> i32 {
        let mut g = STATE.lock().unwrap();
        g.as_mut().unwrap().shapes[shape as usize][idx as usize].0 = unsafe { *op };
        0
    }
    #[no_mangle]
    extern "C" fn slm_prog_update(h: i32, shape: u32, idx: u32, op: *const ProgOp) -> i32 {
        slm_prog_patch(h, shape, idx, op)
    }
    #[no_mangle]
    extern "C" fn slm_prog_sm_config(_h: i32, _shape: u32, _idx: u32) -> u32 {
        0
    }
    #[no_mangle]
    extern "C" fn slm_prog_clean(_h: i32, _p: *const u8, _len: usize) {}
    #[no_mangle]
    extern "C" fn slm_prog_invalidate(_h: i32, _p: *const u8, _len: usize) {}
    #[no_mangle]
    extern "C" fn slm_prog_run(_h: i32, shape: u32, _stats: *mut RunStats) -> i32 {
        run_ops(shape, false)
    }
    #[no_mangle]
    extern "C" fn slm_prog_run_cut(_h: i32, shape: u32, _stats: *mut RunStats) -> i32 {
        run_ops(shape, true)
    }

    fn run_ops(shape: u32, cut: bool) -> i32 {
        let mut g = STATE.lock().unwrap();
        let s = g.as_mut().unwrap();
        let Some(cut_at) = s.cuts[shape as usize].or((!cut).then_some(usize::MAX)) else {
            return -1; // as the kernel's: no cut in this shape
        };
        let run = s.runs;
        s.runs += 1;
        {
            let mut k = KNOBS.lock().unwrap();
            if let Some((n, rc)) = k.fail_run {
                if n == run {
                    // Once: a program rebuilt after a recovery runs (#1171).
                    k.fail_run = None;
                    return rc;
                }
            }
            k.run_rows.push(s.shapes[shape as usize].first().map_or(0, |x| x.0.rows));
            k.run_cut.push(cut);
            if let Some(sid) = k.stop_session.take() {
                crate::slm::session::request_stop(sid as usize).unwrap();
            }
        }
        let (half_split, lose_tail) = {
            let k = KNOBS.lock().unwrap();
            (k.force_rope_half_split, k.whole_runs_stop_at_cut)
        };
        let n = if cut || lose_tail { cut_at } else { usize::MAX };
        let ops: Vec<ProgOp> = s.shapes[shape as usize].iter().take(n).map(|x| x.0).collect();
        for op in &ops {
            if half_split && op.kernel == Kernel::Rope as u32 {
                exec(s, &ProgOp { scal: [0, 0], ..*op });
            } else {
                exec(s, op);
            }
        }
        0
    }
    #[no_mangle]
    extern "C" fn slm_prog_profile(_h: i32, _shape: u32, _ns: *mut u64, _cap: u32) -> u32 {
        0
    }
    #[no_mangle]
    extern "C" fn slm_prog_unavailable_reason() -> *const core::ffi::c_char {
        core::ptr::null()
    }
    #[no_mangle]
    extern "C" fn slm_prog_max_batch(_simt: bool) -> u32 {
        KNOBS.lock().unwrap().max_batch
    }
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use crate::slm::golden::Records;
    use crate::slm::registry::{self, load_slm, reset_for_tests, with_loaded_slm};
    use crate::slm::session::{self, GpuMode, ForwardPath};

    const TINY: &[u8] = include_bytes!("../../../scripts/fixtures/slm/tiny_qwen2.gguf");
    const GREEDY: &[u8] = include_bytes!("../../../scripts/fixtures/slm/tiny_qwen2_greedy.rec");

    const QWEN_1_5B: Dims = Dims {
        layers: 28,
        hidden: 1536,
        intermediate: 8960,
        head_dim: 128,
        n_head: 12,
        n_head_kv: 2,
        vocab: 151936,
    };

    fn fake_desc(d: Dims) -> ModelDesc {
        let m = Matmul { kernel: Kernel::MmQ4k, w_off: 0x1000, bias_off: None };
        let l = LayerDesc { q: m, k: m, v: m, o: m, gate: m, up: m, down: m };
        let embed = Matmul { kernel: Kernel::EmbedQ6k, ..m };
        ModelDesc {
            dims: d,
            layers: alloc::vec![l; d.layers as usize],
            lm_head: m,
            embed,
            norms: alloc::vec![(0x2000, 0x3000); d.layers as usize],
            out_norm: 0x4000,
            rope_interleaved: false,
            rms_eps: crate::slm::gguf::DEFAULT_RMS_NORM_EPS,
        }
    }

    #[test]
    fn arena_sizes_match_the_model() {
        let a = Arena::compute(&QWEN_1_5B, 4096, 1).unwrap();
        // 2 heads * 128 dims * 2 B = 512 B per position per layer, K and V.
        assert_eq!(a.kv_per_pos, 512);
        assert_eq!(a.kv_per_layer, 512 * 4096);
        assert_eq!(a.kv_v - a.kv_k, 28 * 512 * 4096);
        assert_eq!(a.logits - a.kv_v, 28 * 512 * 4096);
        assert_eq!(a.rope % 256, 0);
        // KV is about 117 MB in all, so that plus the LUT and activations
        // stays well under the board's memory, and the sum is exact.
        let kv = 2 * 28 * 512 * 4096u64;
        assert!(a.data_bytes > kv && a.data_bytes < kv + 8 * 1024 * 1024, "{}", a.data_bytes);
        assert_eq!(a.data_bytes, a.logits + align256(151936 * 4));

        // A batch only grows activations and the step page.
        let b = Arena::compute(&QWEN_1_5B, 4096, 64).unwrap();
        assert_eq!(b.step_positions, align256(64 * 4));
        assert_eq!(b.step_bytes as u64, b.step_positions + align256(64 * 4));
        assert_eq!(b.xn - b.x, 64 * 1536 * 2);
        assert_eq!(b.logits - b.kv_k, a.logits - a.kv_k);

        // What the 256-row step of #1744 costs in memory at 4096 tokens,
        // against one of 64 rows.
        let c = Arena::compute(&QWEN_1_5B, 4096, 256).unwrap();
        assert_eq!(c.step_bytes, 2048);
        let more = c.data_bytes - b.data_bytes;
        assert!(more > 12 << 20 && more < 14 << 20, "{more}");

        // Overflow and nonsense are refused rather than wrapped.
        assert!(Arena::compute(&QWEN_1_5B, 0, 1).is_none());
        assert!(Arena::compute(&QWEN_1_5B, 1, 0).is_none());
        assert!(Arena::compute(&QWEN_1_5B, u64::MAX / 2, 1).is_none());
    }

    /// #1744: the steps a prompt is cut into.
    #[test]
    fn prompts_are_cut_where_a_few_rows_would_cost_a_group() {
        let steps = |mut left: usize, max: usize| {
            let mut v = Vec::new();
            while left > 0 {
                let n = prompt_step_rows(left, max);
                assert!(n >= 1 && n <= left.min(max), "{n} of {left}, max {max}");
                v.push(n);
                left -= n;
            }
            v
        };
        for (n, want) in [
            (1, vec![1]), (64, vec![64]), (65, vec![64, 1]), (66, vec![66]), (128, vec![128]),
            (129, vec![128, 1]), (192, vec![128, 64]), (193, vec![128, 64, 1]), (194, vec![194]),
            (256, vec![256]), (257, vec![256, 1]), (321, vec![256, 64, 1]), (511, vec![256, 255]),
            (512, vec![256, 256]), (2048, vec![256; 8]),
        ] {
            assert_eq!(steps(n, 256), want, "{n} tokens");
        }
        // A program with shorter steps (older operator library, SIMT).
        assert_eq!(steps(130, 64), [64, 64, 2]);
        assert_eq!(steps(65, 64), [64, 1]);
        assert_eq!(steps(20, 8), [8, 8, 4]);
        assert_eq!(steps(3, 1), [1, 1, 1]);
    }

    /// #1744: a build with weights that the kernels of a long step can't read
    /// stays at 64 rows.
    #[test]
    fn misaligned_weights_build_a_64_row_program() {
        soft::reset_knobs();
        soft::knobs().max_batch = 256;
        let model = load_tiny();
        let vocab = registry::get_info(model as usize).unwrap().vocab_size;
        for (shift, want) in [(0, 256), (1, SHORT_STEP_ROWS)] {
            let mut input = with_loaded_slm(model as usize, |slm| GpuProgram::prepare(slm, vocab))
                .unwrap()
                .map_err(|_| ())
                .expect("prepare");
            // Moved down, so that the tensor stays inside the file.
            input.desc.layers[0].q.w_off -= shift;
            let head_dim = input.desc.dims.head_dim as usize;
            let p = GpuProgram::build_prepared(input, 256, &alloc::vec![0.0; 256 * head_dim])
                .map_err(|_| ())
                .expect("build");
            assert_eq!(p.max_batch, want, "q moved by {shift}");
        }
        soft::reset_knobs();
        reset_for_tests();
    }

    /// #1744: the decoder feeds a prompt in the steps of `prompt_step_rows`,
    /// with the answer of 64-row steps. The tiny model takes 128 tokens, too
    /// few for the cut at 128.
    #[test]
    fn a_prompt_runs_in_the_cut_steps() {
        for (tokens, steps) in [(65usize, &[64u32, 1][..]), (100, &[100])] {
            let mut answers = Vec::new();
            for max_batch in [64, 256] {
                soft::reset_knobs();
                soft::knobs().max_batch = max_batch;
                let sid = crate::rust_slm_session_open(load_tiny(), 128, 0, 0.0, 0, 0.0, 0) as u32;
                assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
                answers.push(prompt_on_session(sid, &b"!".repeat(tokens), 2));
                let snap = snapshot(sid);
                assert_eq!((snap.tokens_in as usize, snap.path), (tokens, ForwardPath::Program));
                if max_batch == 256 {
                    assert_eq!(&soft::knobs().run_rows[..steps.len()], steps, "{tokens} tokens");
                }
                assert_eq!(crate::rust_slm_session_close(sid), 0);
            }
            assert_eq!(answers[0], answers[1], "{tokens} tokens");
        }
        soft::reset_knobs();
        reset_for_tests();
    }

    /// #1744: the kernels of a long step load 16 bytes of Q4_K at a time and
    /// Q6_K in 16-bit halves; other weights keep the program at 64 rows.
    #[test]
    fn long_steps_need_aligned_weights() {
        let mut d = fake_desc(QWEN_1_5B);
        assert!(d.weights_fit_long_steps(0x4000));
        assert!(!d.weights_fit_long_steps(0x4008));
        d.lm_head.w_off += 1;
        d.embed.w_off += 1;
        assert!(d.weights_fit_long_steps(0x4000), "neither runs on a pf kernel");
        d.layers[27].down = Matmul { kernel: Kernel::MmQ6k, w_off: 0x1002, bias_off: None };
        assert!(d.weights_fit_long_steps(0x4000));
        d.layers[27].down.w_off = 0x1001;
        assert!(!d.weights_fit_long_steps(0x4000));
    }

    #[test]
    fn plan_has_expected_shape_and_barriers() {
        let d = fake_desc(QWEN_1_5B);
        let a = Arena::compute(&d.dims, 4096, 1).unwrap();
        let p = build_plan(&d, &a, false, false);
        // The embedding, 15 launches a layer, the final norm, the LM head.
        assert_eq!(p.ops.len(), 1 + 28 * 15 + 2);
        assert!(p.ops.len() <= 1000);
        assert_eq!(p.ops[0].kernel, Kernel::EmbedQ6k);
        let n_rope = p.ops.iter().filter(|o| o.kernel == Kernel::Rope).count();
        assert_eq!(n_rope, 2 * 28);
        // Exactly the ops that write the KV slot of this position.
        assert_eq!(p.patch.len(), 3 * 28);

        // Layer 0, after the embedding: norm | Q K V | RoPE RoPE | GQA | O |
        // add | norm | gate up | swiglu | down | add.
        let want = [
            true, true, false, false, true, false, true, true, true, true, true, false, true,
            true, true,
        ];
        assert_eq!(&p.barrier_before[1..16], &want);
        // The next layer's norm reads x, written by the last add.
        assert!(p.barrier_before[16]);
        // The LM head reads the final norm's output.
        assert!(p.barrier_before[p.ops.len() - 1]);
        // Only the final norm and LM head are single-row regardless of batch.
        let last = &p.ops[p.ops.len() - 1];
        assert!(!last.batched);
        assert_eq!(last.dim[1], 151936);
        assert_eq!(last.scal[0], 0, "logits stay FP32");
        // The SIMT reference only changes the matmuls' flag.
        let s = build_plan(&d, &a, false, true);
        assert_eq!(s.ops.len(), p.ops.len());
        assert_eq!(s.ops[2].scal[1], MM_SIMT);
        assert_eq!(p.ops[2].scal[1], 0);
    }

    /// #1468: every RMSNorm op (two per layer, plus the final norm), in the
    /// decode and the prefill plan, carries the model's epsilon, not a
    /// constant.
    #[test]
    fn plan_rmsnorm_uses_the_model_epsilon() {
        for eps in [1e-5f32, 1e-6] {
            let mut d = fake_desc(QWEN_1_5B);
            d.rms_eps = eps;
            let a = Arena::compute(&d.dims, 4096, 64).unwrap();
            for batched in [false, true] {
                let p = build_plan(&d, &a, batched, false);
                let norms: Vec<&PlanOp> = p.ops.iter().filter(|o| o.kernel == Kernel::RmsNorm).collect();
                assert_eq!(norms.len(), 2 * 28 + 1);
                assert!(norms.iter().all(|o| o.scal[0] == eps.to_bits()), "eps {eps}");
            }
        }
    }

    #[test]
    fn every_dependency_has_a_barrier() {
        // Independent check of the builder's rule, on the finished plan.
        let d = fake_desc(QWEN_1_5B);
        let a = Arena::compute(&d.dims, 4096, 64).unwrap();
        for batched in [false, true] {
            let p = build_plan(&d, &a, batched, false);
            let mut w: Vec<Buf> = Vec::new();
            let mut r: Vec<Buf> = Vec::new();
            for (op, &bar) in p.ops.iter().zip(p.barrier_before.iter()) {
                if bar {
                    w.clear();
                    r.clear();
                }
                for b in &op.reads {
                    assert!(!w.contains(b), "read of {b:?} races a write");
                }
                for b in &op.writes {
                    assert!(!w.contains(b) && !r.contains(b), "write of {b:?} races");
                }
                r.extend_from_slice(&op.reads);
                w.extend_from_slice(&op.writes);
            }
        }
    }

    #[test]
    fn materialize_resolves_positions_and_last_row() {
        let d = fake_desc(QWEN_1_5B);
        let a = Arena::compute(&d.dims, 4096, 64).unwrap();
        let bases = Bases { weights: 0x1000_0000, data: 0x2000_0000, step: 0x3000_0000 };
        let p = build_plan(&d, &a, false, false);
        let s = StepArgs { pos: 7, rows: 1 };
        // ops[0] is the embedding, each layer is 15 after that.
        let l1 = 1 + 15;
        // Layer 1's K projection writes position 7 of layer 1.
        let k1 = p.ops[l1 + 2].materialize(&bases, &s);
        assert_eq!(k1.ptr[2], bases.data + a.kv_k + a.kv_per_layer + 7 * a.kv_per_pos);
        assert_eq!(k1.rows, 1);
        // RoPE on K rotates that slot in place.
        let r1 = p.ops[l1 + 5].materialize(&bases, &s);
        assert_eq!(r1.ptr[0], k1.ptr[2]);
        assert_eq!(r1.ptr[1], k1.ptr[2]);
        assert_eq!(r1.ptr[3], bases.step + a.step_positions);
        // Layer 1's attention reads the cache from its base and the positions.
        let g1 = p.ops[l1 + 6].materialize(&bases, &s);
        assert_eq!(g1.kernel, Kernel::Gqa as u32);
        assert_eq!(g1.ptr[1], bases.data + a.kv_k + a.kv_per_layer);
        assert_eq!(g1.ptr[3], bases.step + a.step_positions);
        // Everything reads x; only the embedding reads the ids.
        assert_eq!(p.ops[0].materialize(&bases, &s).ptr[0], bases.step + a.step_ids);
        assert_eq!(p.ops[0].materialize(&bases, &s).ptr[2], bases.data + a.x);
        assert_eq!(p.ops[1].materialize(&bases, &s).ptr[0], bases.data + a.x);
        // Gammas come straight from the file.
        assert_eq!(p.ops[1].materialize(&bases, &s).ptr[1], bases.weights + 0x2000);

        // Prefill: rows come from the step, and the final norm takes the last
        // row of x.
        let pb = build_plan(&d, &a, true, false);
        let s = StepArgs { pos: 3, rows: 5 };
        let gb = pb.ops[7].materialize(&bases, &s);
        assert_eq!(gb.kernel, Kernel::Gqa as u32);
        assert_eq!(gb.rows, 5);
        let fin = pb.ops[pb.ops.len() - 2].materialize(&bases, &s);
        assert_eq!(fin.rows, 1);
        assert_eq!(fin.ptr[0], bases.data + a.x + 4 * 1536 * 2);
    }

    fn compare_logits_for_tests(got: &[f32], want: &[f32], step: usize) {
        assert_eq!(got.len(), want.len());
        for (i, (g, w)) in got.iter().zip(want.iter()).enumerate() {
            assert!(
                (g - w).abs() <= GOLDEN_LLAMA_TOLERANCE,
                "step {step} logit {i}: got {g} want {w}"
            );
        }
    }

    unsafe extern "C" fn collect(
        user: *mut core::ffi::c_void,
        token_id: u32,
        _bytes: *const u8,
        _len: usize,
    ) -> i32 {
        // SAFETY: `user` is the Vec passed by `prompt_on_session`.
        unsafe { (*(user as *mut Vec<u32>)).push(token_id) };
        1
    }

    fn prompt_on_session(sid: u32, text: &[u8], n: u32) -> Vec<u32> {
        let mut got: Vec<u32> = Vec::new();
        // SAFETY: text and got outlive the call.
        let rc = unsafe {
            crate::rust_slm_prompt_ex(
                sid,
                text.as_ptr(),
                text.len(),
                crate::SLM_PROMPT_RAW,
                n,
                collect,
                None,
                &mut got as *mut Vec<u32> as *mut core::ffi::c_void,
            )
        };
        assert_eq!(rc, 0);
        got
    }

    fn load_tiny() -> u32 {
        crate::slm::registry::ensure_mm_initialized_for_tests();
        reset_for_tests();
        load_slm(b"tiny-qwen2", TINY).expect("tiny loads") as u32
    }

    fn rec() -> Records<'static> {
        Records::new(GREEDY).unwrap()
    }

    fn build_tiny(model: u32, ctx: usize) -> Box<GpuProgram> {
        build_tiny_layers(model, ctx, None)
    }

    /// The tiny model's program, or that of its first `layers` layers.
    fn build_tiny_layers(model: u32, ctx: usize, layers: Option<usize>) -> Box<GpuProgram> {
        let vocab = registry::get_info(model as usize).unwrap().vocab_size;
        with_loaded_slm(model as usize, |slm| {
            let a = slm.arch();
            let t = crate::inference::ops_transformer::RopeTable::new(
                a.head_dim as usize,
                ctx,
                a.rope_freq_base,
                crate::inference::ops_transformer::RopePairing::HalfSplit,
            );
            let mut input = GpuProgram::prepare(slm, vocab)?;
            if let Some(n) = layers {
                assert!(n < input.desc.layers.len());
                input.desc.layers.truncate(n);
                input.desc.norms.truncate(n);
                input.desc.dims.layers = n as u32;
            }
            GpuProgram::build_prepared(input, ctx, &t.cos_sin)
        })
        .unwrap()
        .map_err(|_| ())
        .expect("build")
    }

    /// For the decoder's tests: `f` on the tiny model's program.
    pub(crate) fn with_tiny_program(f: impl FnOnce(&mut GpuProgram)) {
        soft::reset_knobs();
        let mut p = build_tiny(load_tiny(), 16);
        f(&mut p);
        drop(p);
        reset_for_tests();
    }

    fn step_prog(p: &mut GpuProgram, _model: u32, toks: &[u32], pos: usize, out: &mut Vec<f32>) {
        p.run(toks, pos, out).unwrap();
    }

    /// The program's dataflow against llama.cpp, one token at a time. This
    /// is what catches a wrong pointer, stride, or position in the plan.
    #[test]
    fn soft_gpu_decode_matches_llama_cpp_logits() {
        soft::reset_knobs();
        let model = load_tiny();
        let r = rec();
        let ids = r.u32s("prompt.ids").unwrap();
        let tokens = r.u32s("greedy.tokens").unwrap();
        let logits = r.f32s("greedy.logits").unwrap();
        let n_vocab = r.u32s("greedy.n_vocab").unwrap()[0] as usize;
        let mut p = build_tiny(model, 64);
        let mut out = Vec::new();
        let steps = logits.len() / n_vocab;
        let mut tok = ids[0];
        for step in 0..steps {
            step_prog(&mut p, model, &[tok], step, &mut out);
            compare_logits_for_tests(&out, &logits[step * n_vocab..(step + 1) * n_vocab], step);
            tok = if step + 1 < ids.len() { ids[step + 1] } else { tokens[step + 1 - ids.len()] };
        }
        assert_eq!(p.steps as usize, steps);
        drop(p);
        reset_for_tests();
    }

    /// Batched prefill must land on the same state as one token at a time:
    /// logits of the last row, and of the next single-token step.
    #[test]
    fn soft_gpu_batched_prefill_matches_sequential() {
        soft::reset_knobs();
        let model = load_tiny();
        let r = rec();
        let ids = r.u32s("prompt.ids").unwrap();
        let logits = r.f32s("greedy.logits").unwrap();
        let tokens = r.u32s("greedy.tokens").unwrap();
        let n_vocab = r.u32s("greedy.n_vocab").unwrap()[0] as usize;
        assert!(ids.len() >= 2, "prompt too short to batch");
        let mut p = build_tiny(model, 64);
        let mut out = Vec::new();
        step_prog(&mut p, model, &ids, 0, &mut out);
        let last = ids.len() - 1;
        compare_logits_for_tests(&out, &logits[last * n_vocab..(last + 1) * n_vocab], last);
        // Decode continues from the batch.
        step_prog(&mut p, model, &[tokens[0]], ids.len(), &mut out);
        let s = ids.len();
        compare_logits_for_tests(&out, &logits[s * n_vocab..(s + 1) * n_vocab], s);
        // A different batch size reshapes the program in place.
        drop(p);
        let mut p = build_tiny(model, 64);
        let half = ids.len() / 2;
        if half >= 2 {
            step_prog(&mut p, model, &ids[..half], 0, &mut out);
            let rest = &ids[half..];
            if rest.len() >= 2 {
                step_prog(&mut p, model, rest, half, &mut out);
                compare_logits_for_tests(&out, &logits[last * n_vocab..(last + 1) * n_vocab], last);
            }
        }
        drop(p);
        reset_for_tests();
    }

    fn open_session(model: u32) -> u32 {
        let s = crate::rust_slm_session_open(model, 64, 0, 0.0, 0, 0.0, 0);
        assert!(s >= 0);
        s as u32
    }

    fn snapshot(sid: u32) -> session::SessionSnapshot {
        session::snapshot(sid as usize).unwrap()
    }

    /// #1327: the boot suite's `slm launch` tests need a fixture small
    /// enough for the test kernel that a program can be built from. A
    /// `--gpu on` session on it lands on the program path, and its steps
    /// run on the program, not the CPU.
    #[test]
    fn program_fixture_builds_and_runs_a_program() {
        soft::reset_knobs();
        crate::slm::registry::ensure_mm_initialized_for_tests();
        reset_for_tests();
        let mut buf = alloc::vec![0u8; registry::PROGRAM_FIXTURE_MAX_BYTES];
        let n = registry::build_program_test_fixture(&mut buf).expect("fits PROGRAM_FIXTURE_MAX_BYTES");
        assert!(n <= registry::PROGRAM_FIXTURE_MAX_BYTES);
        let model = load_slm(b"prog", &buf[..n]).expect("program fixture loads") as u32;
        let info = registry::get_info(model as usize).unwrap();
        assert_eq!(info.vocab_size as usize, registry::PROGRAM_FIXTURE_VOCAB);
        let desc = with_loaded_slm(model as usize, |slm| ModelDesc::from_slm(slm, info.vocab_size)).unwrap();
        let desc = desc.expect("a program can be planned");
        assert_eq!((desc.dims.hidden, desc.dims.intermediate), (256, 256));
        assert_eq!((desc.dims.n_head, desc.dims.n_head_kv, desc.dims.head_dim), (2, 1, 128));
        assert!(gqa_on_hmma(desc.dims.n_head, desc.dims.n_head_kv, desc.dims.head_dim));
        assert_eq!(desc.layers[0].down.kernel, Kernel::MmQ6k);
        assert_eq!(desc.layers[0].q.kernel, Kernel::MmQ4k);
        assert!(build_tiny_result(model).is_ok());
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        assert_eq!(snapshot(sid).path, ForwardPath::Program);
        let got = prompt_on_session(sid, b"hi", 2);
        assert_eq!(got.len(), 2);
        let snap = snapshot(sid);
        assert_eq!(snap.path, ForwardPath::Program);
        assert!(snap.gpu_tokens >= 2);
        assert_eq!(snap.cpu_tokens, 0);
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        reset_for_tests();
    }

    /// #1362: where each way of opening a session lands. `Session::open`
    /// goes through `choose_path(Auto)` (the program when a backend exists,
    /// PerOp when none does); the golden FFI asks for PerOp; the C open FFI
    /// waits on PerOp for `slm launch`'s configure, building nothing.
    #[test]
    fn open_paths_land_where_1362_decided() {
        use crate::slm::{sampler::Sampler, session::{OpenPath, Session}};
        soft::reset_knobs();
        crate::slm::registry::ensure_mm_initialized_for_tests();
        reset_for_tests();
        let mut buf = alloc::vec![0u8; registry::PROGRAM_FIXTURE_MAX_BYTES];
        let n = registry::build_program_test_fixture(&mut buf).unwrap();
        let model = load_slm(b"prog", &buf[..n]).unwrap() as u32;
        let open = |how| Session::open_with(model, 64, Sampler::Greedy, 0, how).unwrap();

        let auto = Session::open(model, 64, Sampler::Greedy, 0).unwrap();
        assert_eq!(auto.path, ForwardPath::Program);
        assert!(auto.gpu.is_some());
        drop(auto);
        let perop = open(OpenPath::PerOp);
        assert_eq!((perop.path, perop.gpu.is_none()), (ForwardPath::PerOp, true));
        drop(perop);
        let cpu = open(OpenPath::Cpu);
        assert_eq!((cpu.path, cpu.gpu.is_none()), (ForwardPath::Cpu, true));
        drop(cpu);
        let deferred = open(OpenPath::Deferred);
        assert_eq!((deferred.path, deferred.gpu.is_none()), (ForwardPath::PerOp, true));
        drop(deferred);

        // The FFIs: C open is deferred (configure picks), golden is PerOp.
        let sid = open_session(model);
        assert_eq!(snapshot(sid).path, ForwardPath::PerOp);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        assert_eq!(snapshot(sid).path, ForwardPath::Program);
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        let g = crate::slm::golden::rust_slm_golden_open_greedy(model, 64);
        assert!(g >= 0);
        assert_eq!(snapshot(g as u32).path, ForwardPath::PerOp);
        assert_eq!(crate::rust_slm_session_close(g as u32), 0);

        // No backend (QEMU, a non-UEFI boot): Auto falls back to PerOp.
        soft::KNOBS.lock().unwrap().no_backend = true;
        let auto = Session::open(model, 64, Sampler::Greedy, 0).unwrap();
        assert_eq!((auto.path, auto.gpu.is_none()), (ForwardPath::PerOp, true));
        drop(auto);
        soft::reset_knobs();
        reset_for_tests();
    }

    /// `--gpu on` end to end through the decoder: same tokens as llama.cpp,
    /// steps counted on the program, no per-op work.
    #[test]
    fn session_gpu_on_runs_the_program() {
        soft::reset_knobs();
        let model = load_tiny();
        let r = rec();
        let want = r.u32s("greedy.tokens").unwrap();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        let snap = snapshot(sid);
        assert_eq!(snap.path, ForwardPath::Program);
        let got = prompt_on_session(sid, r.get("prompt.text").unwrap(), want.len() as u32);
        assert_eq!(got, want);
        let snap = snapshot(sid);
        assert_eq!(snap.path, ForwardPath::Program);
        assert!(snap.gpu_tokens >= want.len() as u64);
        assert_eq!(snap.cpu_tokens, 0);
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        assert_eq!(soft::KNOBS.lock().unwrap().closes, 1, "close frees the arena");
        reset_for_tests();
    }

    /// Every launch is in a class; a class boundary always has a barrier, so
    /// the marks can attribute all the time; and the plan's figures add up.
    /// Token ids for scripts/cuda/harness/near_tie.cpp (#1167, G4): the
    /// prompt as `slm prompt --raw` encodes it and two runs' replies, with the
    /// real model's tokenizer. Env: SLM_GOLDEN_MODEL (the GGUF),
    /// SLM_NEAR_TIE_PROMPT, SLM_NEAR_TIE_A, SLM_NEAR_TIE_B (text files) and
    /// SLM_NEAR_TIE_OUT. Run by scripts/cuda/harness/near-tie.sh.
    #[test]
    #[ignore = "needs the real model; run by scripts/cuda/harness/near-tie.sh"]
    fn near_tie_token_ids() {
        let var = |k: &str| std::env::var(k).unwrap_or_else(|_| panic!("{k} not set"));
        let read = |k: &str| std::fs::read_to_string(var(k)).unwrap();
        let bytes = std::fs::read(var("SLM_GOLDEN_MODEL")).unwrap();
        crate::slm::registry::ensure_mm_initialized_for_tests();
        crate::slm::registry::reset_for_tests();
        let model = crate::slm::registry::load_slm(b"real", &bytes).expect("real model loads");
        drop(bytes);
        let (prompt, a, b) = (read("SLM_NEAR_TIE_PROMPT"), read("SLM_NEAR_TIE_A"), read("SLM_NEAR_TIE_B"));
        let out = crate::slm::registry::with_loaded_slm(model, |slm| {
            let tk = slm.tokenizer().expect("tokenizer");
            let (p, ta, tb) = (tk.encode_with_specials(&prompt), tk.encode(&a), tk.encode(&b));
            // The replies must decode back to the text the runs printed.
            assert_eq!(tk.decode(&ta), a, "reply a does not round-trip");
            assert_eq!(tk.decode(&tb), b, "reply b does not round-trip");
            let d = ta.iter().zip(tb.iter()).take_while(|(x, y)| x == y).count();
            let piece = |ids: &[u32]| format!("{:?}", tk.decode(ids));
            let join = |v: &[u32]| v.iter().map(|x| x.to_string()).collect::<Vec<_>>().join(" ");
            std::println!(
                "prompt {} tokens; replies share {d} tokens, ending {}; then a {} {} / b {} {}",
                p.len(),
                piece(&ta[d.saturating_sub(4)..d]),
                ta[d],
                piece(&ta[d..d + 1]),
                tb[d],
                piece(&tb[d..d + 1])
            );
            format!("prompt {}\na {}\nb {}\n", join(&p), join(&ta), join(&tb))
        })
        .unwrap();
        std::fs::write(var("SLM_NEAR_TIE_OUT"), out).unwrap();
        crate::slm::registry::reset_for_tests();
    }

    /// The same rule as slm_prog.c's gqa_sass (kernel/tests/test_slm_prog.c
    /// test_gqa_selects_hmma), so `slm stats --gpu` counts GQA where it runs.
    #[test]
    fn gqa_on_hmma_follows_the_kernel_choice() {
        assert!(gqa_on_hmma(12, 2, 128), "Qwen2.5-1.5B");
        assert!(gqa_on_hmma(16, 1, 128));
        assert!(gqa_on_hmma(8, 8, 128));
        assert!(gqa_on_hmma(32, 8, 64), "Llama-3.2-1B (#1488)");
        assert!(gqa_on_hmma(4, 1, 64), "the Llama-shaped program fixture");
        assert!(!gqa_on_hmma(32, 5, 64), "no whole groups");
        assert!(!gqa_on_hmma(12, 2, 96));
        assert!(!gqa_on_hmma(8, 2, 32), "tiny test model: slm_gqa_w8");
        assert!(!gqa_on_hmma(12, 5, 128), "no whole groups");
        assert!(!gqa_on_hmma(12, 0, 128));
    }

    #[test]
    fn plan_facts_add_up_and_marks_cover_every_boundary() {
        soft::reset_knobs();
        let model = load_tiny();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        let f = session::with_session(sid as usize, |s| {
            let p = s.gpu.as_ref().unwrap();
            let boundaries = (1..p.decode.ops.len())
                .filter(|&i| p.decode.class[i] != p.decode.class[i - 1])
                .inspect(|&i| assert!(p.decode.barrier_before[i], "class change at {i} has no barrier"))
                .count() as u32;
            assert_eq!(p.mark_class.len() as u32, boundaries + 1);
            assert_eq!(p.mark_ns.len(), p.mark_class.len());
            p.plan_facts()
        })
        .unwrap();
        assert_eq!(f.class_launches.iter().sum::<u32>(), f.launches);
        assert!(f.marks > 0 && f.marks <= f.barriers);
        assert!(f.mma > 0 && f.macs_tc > 0 && f.weight_bytes > 0);
        assert_eq!(f.macs_simt, 0);
        // The tiny model's head dim is 32, so its GQA stays on slm_gqa_w8 and
        // only matmuls are on tensor cores.
        assert!(!f.gqa_on_hmma);
        for (i, t) in f.class_tier.iter().enumerate() {
            let mm = i == OpClass::MatmulAttn as usize || i == OpClass::MatmulMlp as usize || i == OpClass::LmHead as usize;
            assert_eq!(*t, if mm { Tier::Hmma as u32 } else { Tier::Simt as u32 }, "class {i}");
        }
        // What the same layer count looks like on the CPU path.
        let d = session::with_session(sid as usize, |s| s.gpu.as_ref().unwrap().dims()).unwrap();
        assert_eq!(f.launches, 15 * d.layers + 3);
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        reset_for_tests();
    }

    /// Off: only plain runs. On: every decode step uses marks and each class
    /// gets the intervals that belong to it. Prefill stays plain either way.
    #[test]
    fn stats_profile_chooses_the_marked_program_between_steps() {
        use core::sync::atomic::Ordering::Relaxed;
        soft::reset_knobs();
        let model = load_tiny();
        let r = rec();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        let tel = session::telemetry(sid as usize).unwrap();

        soft::MARKED_RUNS.store(0, Relaxed);
        let _ = prompt_on_session(sid, r.get("prompt.text").unwrap(), 3);
        assert_eq!(soft::MARKED_RUNS.load(Relaxed), 0, "stats disabled must not touch the marks");
        let s = tel.snapshot(0);
        assert_eq!(s.profiled_tokens, 0);
        assert!(s.gpu_prefill_steps > 0 && s.gpu_decode_steps > 0, "GPU busy has a source without --profile");
        assert_eq!(s.tc_issue_bp, crate::slm::telemetry::NA, "no matmul time measured");
        assert_ne!(s.tc_mac_share_bp, crate::slm::telemetry::NA);
        assert_eq!(s.path, session::PATH_PROGRAM);
        assert_eq!(s.ops_cpu, 0);

        assert_eq!(crate::rust_slm_session_reset(sid), 0);
        tel.set_profile(true);
        let _ = prompt_on_session(sid, r.get("prompt.text").unwrap(), 3);
        let s = tel.snapshot(crate::slm::telemetry::MMA_RATE_GPC_HZ);
        let runs = soft::MARKED_RUNS.load(Relaxed) as u64;
        assert!(runs >= 2);
        assert_eq!(s.profiled_tokens, runs);
        assert_ne!(s.tc_issue_bp, crate::slm::telemetry::NA);
        // The soft GPU reports 1 us per interval.
        let total: u64 = s.classes.iter().map(|c| c.total_ns).sum();
        let marks = session::with_session(sid as usize, |x| x.gpu.as_ref().unwrap().plan_facts().marks).unwrap();
        assert_eq!(total, runs * (marks as u64 + 1) * 1000);
        for c in [OpClass::Embed, OpClass::Gqa, OpClass::MatmulMlp, OpClass::LmHead] {
            assert!(s.classes[c as usize].last_ns > 0, "{c:?}");
        }
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        reset_for_tests();
    }

    /// A session the GPU gave up on stops claiming GPU figures.
    #[test]
    fn fallback_moves_the_telemetry_to_the_cpu_too() {
        soft::reset_knobs();
        let model = load_tiny();
        let r = rec();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        soft::KNOBS.lock().unwrap().fail_run = Some((2, -6));
        let _ = prompt_on_session(sid, r.get("prompt.text").unwrap(), 4);
        let s = session::telemetry(sid as usize).unwrap().snapshot(1);
        assert_eq!(s.path, session::PATH_CPU);
        assert_eq!((s.ops_tier1, s.ops_tier2, s.launches), (0, 0, 0));
        assert_eq!(s.tc_mac_share_bp, crate::slm::telemetry::NA);
        assert_eq!(s.tc_issue_bp, crate::slm::telemetry::NA);
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        reset_for_tests();
    }

    /// A step that fails moves the session to the CPU with the KV cache
    /// rebuilt, so the output doesn't change, and it says why once.
    #[test]
    fn step_failure_falls_back_to_cpu_with_same_output() {
        soft::reset_knobs();
        let model = load_tiny();
        let r = rec();
        let want = r.u32s("greedy.tokens").unwrap();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        // Prefill is run 0; fail two decode steps in.
        soft::KNOBS.lock().unwrap().fail_run = Some((3, -6));
        let got = prompt_on_session(sid, r.get("prompt.text").unwrap(), want.len() as u32);
        assert_eq!(got, want, "fallback changed the output");
        let snap = snapshot(sid);
        assert_eq!(snap.path, ForwardPath::Cpu);
        assert_eq!(snap.gpu_note, Some("GPU step timed out"));
        assert!(snap.gpu_tokens > 0);
        assert!(snap.cpu_tokens > 0);
        assert_eq!(soft::KNOBS.lock().unwrap().closes, 1, "the program is gone");
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        reset_for_tests();
    }

    /// What is wrong with a step of `p` that stops after `cut` ops, for the
    /// steps after it. Written from the graph's own rules, not from
    /// `after_last_cache_write`: a later step finds in memory only what an
    /// earlier one left, so whatever it reads before writing has to be
    /// complete by then.
    fn cut_problem(p: &Plan, next: &Plan, layers: u32, cut: usize) -> Option<String> {
        let (body, tail) = p.ops.split_at(cut);
        // In place counts as a read: RoPE needs the projection before it.
        let mut written: Vec<Buf> = Vec::new();
        let mut inherited: Vec<Buf> = Vec::new();
        for op in &next.ops {
            for b in op.reads.iter().filter(|b| !written.contains(b)) {
                inherited.push(*b);
            }
            // A step writes only its own slots of the cache and reads the rest.
            written.extend(op.writes.iter().filter(|b| !matches!(b, Buf::KvK(_) | Buf::KvV(_))));
        }
        for li in 0..layers {
            // Projection and RoPE for K, projection for V.
            for (b, n) in [(Buf::KvK(li), 2), (Buf::KvV(li), 1)] {
                assert!(inherited.contains(&b), "{b:?} is not read from earlier steps?");
                let got = body.iter().filter(|o| o.writes.contains(&b)).count();
                if got != n {
                    return Some(alloc::format!("{b:?}: {got} of {n} writes before the cut"));
                }
            }
        }
        if let Some(b) = tail.iter().flat_map(|o| o.writes.iter()).find(|b| inherited.contains(b)) {
            return Some(alloc::format!("{b:?} is written after the cut and read by a later step"));
        }
        // Nothing before the cut that only the logits need: walk back from
        // what is inherited.
        let mut live = inherited;
        for (i, op) in body.iter().enumerate().rev() {
            if !op.writes.iter().any(|b| live.contains(b)) {
                return Some(alloc::format!("op {i} ({:?} to {:?}) is before the cut for nothing", op.kernel, op.writes));
            }
            live.extend_from_slice(&op.reads);
        }
        None
    }

    /// #1166, #1744: a prompt step without logits stops right after the last
    /// launch whose output a later step reads. One launch earlier the cache is
    /// incomplete, one later there is a launch for nothing.
    #[test]
    fn the_cut_is_right_after_the_last_cache_write() {
        for layers in [1, 2, 16, 28] {
            let d = fake_desc(Dims { layers, ..QWEN_1_5B });
            let a = Arena::compute(&d.dims, 4096, 256).unwrap();
            let p = build_plan(&d, &a, true, false);
            let decode = build_plan(&d, &a, false, false);
            // The embedding, whole layers, then norm, K, V and RoPE on K.
            assert_eq!(p.logits_from, 1 + 15 * (layers as usize - 1) + 4);
            for next in [&p, &decode] {
                assert_eq!(cut_problem(&p, next, layers, p.logits_from), None);
                for wrong in (0..p.ops.len()).filter(|&c| c != p.logits_from) {
                    assert!(cut_problem(&p, next, layers, wrong).is_some(), "{layers} layers, cut at {wrong}");
                }
            }
        }
    }

    /// #1744: what follows the cut does the batch's last row alone, reading it
    /// where the batch has it; everything before does every row.
    #[test]
    fn the_last_layer_runs_on_the_last_row() {
        let d = fake_desc(Dims { layers: 2, ..QWEN_1_5B });
        let a = Arena::compute(&d.dims, 4096, 256).unwrap();
        let bases = Bases { weights: 0x1000_0000, data: 0x2000_0000, step: 0x3000_0000 };
        let p = build_plan(&d, &a, true, false);
        for (i, op) in p.ops.iter().enumerate() {
            assert_eq!(op.batched, i < p.logits_from, "op {i}");
        }
        let s = StepArgs { pos: 512, rows: 200 };
        let t: Vec<ProgOp> = p.ops[p.logits_from..].iter().map(|o| o.materialize(&bases, &s)).collect();
        let row = |off: u64| bases.data + off + 199 * 1536 * 2;
        let position = bases.step + a.step_positions + 199 * 4;
        assert_eq!(t[0].ptr[0], row(a.xn), "q reads the last row's norm");
        assert_eq!(t[1].ptr[3], position, "RoPE on q");
        assert_eq!((t[2].kernel, t[2].ptr[3]), (Kernel::Gqa as u32, position));
        assert_eq!((t[4].ptr[0], t[4].ptr[2]), (row(a.x), row(a.x)), "residual add");
        assert_eq!((t[5].ptr[0], t[5].ptr[2]), (row(a.x), bases.data + a.xn), "FFN norm");
        assert_eq!((t[10].ptr[0], t[10].ptr[2]), (row(a.x), row(a.x)), "residual add");
        assert_eq!(t[11].ptr[0], row(a.x), "final norm");
        assert_eq!(t.len(), 13);
        // Apart from where that row is, they are the decode step's launches.
        let decode = build_plan(&d, &a, false, false);
        let tail_kinds = |p: &Plan| {
            let mut v: Vec<_> = p.ops[1 + 15..].iter().map(|o| (o.kernel as u32, o.dim, o.scal)).collect();
            v.sort();
            v
        };
        assert_eq!(tail_kinds(&p), tail_kinds(&decode));
    }

    /// #1744: end to end, with a model of one layer too: a prompt split in
    /// any two gives the logits of the prompt as one step, bit for bit, and so
    /// does the token after it. So does one token at a time, which runs the
    /// decode plan and no last-row launch.
    #[test]
    fn split_prompts_give_the_same_logits() {
        let ids = long_ids();
        let n = ids.len() - 1;
        for layers in [None, Some(1)] {
            soft::reset_knobs();
            let model = load_tiny();
            let answer = |cuts: &[usize]| {
                let mut p = build_tiny_layers(model, 64, layers);
                let (mut out, mut next) = (Vec::new(), Vec::new());
                let mut at = 0;
                for &c in cuts {
                    p.run_no_logits(&ids[at..c], at).unwrap();
                    at = c;
                }
                p.run(&ids[at..n], at, &mut out).unwrap();
                p.run(&ids[n..], n, &mut next).unwrap();
                (out, next)
            };
            let singles: Vec<usize> = (1..n).collect();
            let want = answer(&singles);
            assert!(!want.0.is_empty() && want.0 != want.1);
            assert_eq!(answer(&[]), want, "one step, {layers:?} layers");
            for c in 1..n {
                assert_eq!(answer(&[c]), want, "{c} + {}, {layers:?} layers", n - c);
            }
        }
        reset_for_tests();
    }

    /// A batch is no longer than the context: at a small `--ctx` the arena
    /// holds no rows that no step can use (#1744).
    #[test]
    fn a_small_context_gets_a_small_batch() {
        soft::reset_knobs();
        soft::knobs().max_batch = 256;
        let model = load_tiny();
        for (ctx, want) in [(16, 16), (64, 64), (128, 128)] {
            let mut p = build_tiny(model, ctx);
            assert_eq!(p.max_batch, want, "ctx {ctx}");
            let arena = Arena::compute(&p.dims, ctx as u64, want as u64).unwrap();
            assert_eq!(p.data_bytes, arena.data_bytes);
            // A step that fills the context fits.
            let mut out = Vec::new();
            p.run(&alloc::vec![1; ctx], 0, &mut out).unwrap();
        }
        soft::reset_knobs();
        reset_for_tests();
    }

    /// #1744: `slm gpu profile` groups by kernel and tensor. Every launch is
    /// in one group, and tensors of one shape or two quant types stay apart.
    #[test]
    fn kernel_times_keeps_the_tensors_apart() {
        let mut d = fake_desc(QWEN_1_5B);
        for l in d.layers.iter_mut().take(14) {
            l.down.kernel = Kernel::MmQ6k;
        }
        let a = Arena::compute(&d.dims, 4096, 64).unwrap();
        let p = build_plan(&d, &a, true, false);
        let ns: Vec<u64> = (0..p.ops.len() as u64).map(|i| 1000 + i).collect();
        let t = kernel_times(&p, &ns);
        assert_eq!(t.iter().map(|r| r.launches as usize).sum::<usize>(), p.ops.len());
        assert_eq!(t.iter().map(|r| r.ns).sum::<u64>(), ns.iter().sum::<u64>());
        let find = |kernel, tensor, last_row| {
            *t.iter().find(|r| (r.kernel, r.tensor, r.last_row) == (kernel, tensor, last_row)).unwrap()
        };
        // The last layer's do one row, in groups of their own.
        for (last_row, layers) in [(false, 27), (true, 1)] {
            let q = find(Kernel::MmQ4k, Some("attn_q"), last_row);
            let o = find(Kernel::MmQ4k, Some("attn_output"), last_row);
            assert_eq!((q.k, q.n, q.launches), (1536, 1536, layers));
            assert_eq!((o.k, o.n, o.launches), (1536, 1536, layers));
            assert_ne!(q.ns, o.ns);
        }
        for (kernel, last_row, launches) in
            [(Kernel::MmQ6k, false, 14), (Kernel::MmQ4k, false, 13), (Kernel::MmQ4k, true, 1)]
        {
            let r = find(kernel, Some("ffn_down"), last_row);
            assert_eq!((r.k, r.n, r.launches), (8960, 1536, launches));
        }
        assert_eq!(find(Kernel::MmQ4k, Some("attn_k"), false).launches, 28);
        assert_eq!(find(Kernel::MmQ4k, Some("lm_head"), true).launches, 1);
        assert_eq!(find(Kernel::RmsNorm, None, false).launches, 55);
        assert_eq!(find(Kernel::RmsNorm, None, true).launches, 2);
        // A decode step has one row everywhere, which is not said.
        let one = kernel_times(&build_plan(&d, &a, false, false), &ns);
        assert!(one.iter().all(|r| !r.last_row));
        // A profile that holds fewer launches gives fewer, not a panic.
        assert_eq!(kernel_times(&p, &ns[..1]).len(), 1);
    }

    /// The fixture's prompt is three tokens; with its greedy reply there are
    /// enough to split.
    fn long_ids() -> Vec<u32> {
        let r = rec();
        let mut ids = r.u32s("prompt.ids").unwrap();
        ids.extend(r.u32s("greedy.tokens").unwrap());
        assert!(ids.len() >= 6);
        ids
    }

    /// A fresh session's answer to a prompt of several batches, with the
    /// prompt's token count and the path it ended on. `gpu_mode` as in
    /// `rust_slm_session_configure`: 1 the CPU, 2 the program. The two paths'
    /// answers differ on this model (they round differently, and it is
    /// nearly random), so each is compared with its own.
    fn ask(gpu_mode: u32) -> (Vec<u32>, usize, ForwardPath) {
        let model = load_tiny();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, gpu_mode, 4), 0);
        let got = prompt_on_session(sid, b"hello the hello the hello the hello", 6);
        let snap = snapshot(sid);
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        (got, snap.tokens_in as usize, snap.path)
    }

    /// #1166: a step without logits leaves the same KV cache, so the step
    /// after it gives bit for bit what it gives after a whole step. It
    /// doesn't touch the logits.
    #[test]
    fn run_no_logits_fills_the_cache_as_run_does() {
        soft::reset_knobs();
        let model = load_tiny();
        let ids = long_ids();
        let head = ids.len() - 2;
        let (mut whole, mut cut, mut scrap) = (Vec::new(), Vec::new(), Vec::new());
        let mut p = build_tiny(model, 64);
        p.run(&ids[..head], 0, &mut scrap).unwrap();
        p.run(&ids[head..], head, &mut whole).unwrap();
        drop(p);
        let mut p = build_tiny(model, 64);
        let logits = p.data_ptr() + p.arena.logits as usize;
        p.run_no_logits(&ids[..head], 0).unwrap();
        // SAFETY: inside the program's data region.
        assert_eq!(unsafe { (logits as *const u32).read() }, 0, "nothing wrote the logits");
        p.run(&ids[head..], head, &mut cut).unwrap();
        assert_eq!(whole, cut);
        assert_eq!(soft::knobs().run_cut, [false, false, true, false]);
        assert_eq!(p.history, ids, "a replay needs the rows of both");
        drop(p);
        reset_for_tests();
    }

    /// #1166: only the last batch of a prompt makes logits, every decode step
    /// does, and every way to split the prompt gives the same output as one
    /// batch.
    #[test]
    fn only_the_last_prompt_batch_makes_logits() {
        soft::reset_knobs();
        let (want, n_ids, _) = ask(2);
        assert!(n_ids >= 6 && want.len() >= 6, "{n_ids} {want:?}");
        assert!(soft::knobs().run_cut.iter().all(|&c| !c), "one batch: every step has logits");
        for max_batch in 2..n_ids as u32 {
            soft::reset_knobs();
            soft::knobs().max_batch = max_batch;
            let (got, _, path) = ask(2);
            assert_eq!(got, want, "max_batch {max_batch}");
            assert_eq!(path, ForwardPath::Program);
            let prompt_steps = n_ids.div_ceil(max_batch as usize);
            let k = soft::knobs();
            assert!(k.run_cut.len() > prompt_steps);
            for (i, &cut) in k.run_cut.iter().enumerate() {
                assert_eq!(cut, i + 1 < prompt_steps, "max_batch {max_batch} run {i}: {:?}", k.run_rows);
            }
        }
        soft::reset_knobs();
        reset_for_tests();
    }

    /// #1166: a whole step whose LM head never ran leaves an older step's
    /// logits in the arena. The step fails instead of returning them, and the
    /// session gives the right output on the CPU.
    #[test]
    fn stale_logits_are_refused() {
        soft::reset_knobs();
        let model = load_tiny();
        let r = rec();
        let ids = long_ids();
        let mut out = Vec::new();
        let mut p = build_tiny(model, 64);
        p.run(&ids[..2], 0, &mut out).unwrap();
        assert!(!out.is_empty());
        soft::knobs().whole_runs_stop_at_cut = true;
        assert_eq!(p.run(&ids[2..4], 2, &mut out), Err(ERR_NO_LOGITS));
        assert!(out.is_empty(), "no old logits to sample from");
        assert!(!p.channel_recovered());
        drop(p);

        let want = r.u32s("greedy.tokens").unwrap();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        let got = prompt_on_session(sid, r.get("prompt.text").unwrap(), want.len() as u32);
        assert_eq!(got, want);
        let snap = snapshot(sid);
        assert_eq!((snap.path, snap.gpu_note), (ForwardPath::Cpu, Some(ERR_NO_LOGITS)));
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        soft::reset_knobs();
        reset_for_tests();
    }

    /// #1166: a prompt step without logits fails. The recovered channel
    /// replays it without logits; the CPU path takes over with the same
    /// output. Either way the prompt's last step still has its logits.
    #[test]
    fn a_failed_step_without_logits_changes_nothing() {
        soft::reset_knobs();
        let (on_gpu, n_ids, _) = ask(2);
        // A fallback this early replays everything, so all of it is the CPU's.
        let (on_cpu, _, _) = ask(1);
        assert!(n_ids > 5, "runs 0 and 1 below must be steps without logits");
        for (run, rc, path, want) in [
            (0, ERR_RECOVERED, ForwardPath::Program, &on_gpu),
            (1, ERR_RECOVERED, ForwardPath::Program, &on_gpu),
            (0, -6, ForwardPath::Cpu, &on_cpu),
            (1, -6, ForwardPath::Cpu, &on_cpu),
        ] {
            soft::reset_knobs();
            {
                let mut k = soft::knobs();
                k.max_batch = 2;
                k.fail_run = Some((run, rc));
            }
            let (got, _, ended_on) = ask(2);
            assert_eq!(&got, want, "run {run} rc {rc}");
            assert_eq!(ended_on, path, "run {run} rc {rc}");
        }
        soft::reset_knobs();
        reset_for_tests();
    }

    /// #1166: a stop that arrives during a step without logits. The step fed
    /// its tokens, so they count, and the prompt ends as stopped.
    #[test]
    fn stop_during_a_step_without_logits() {
        soft::reset_knobs();
        let model = load_tiny();
        let sid = open_session(model);
        {
            let mut k = soft::knobs();
            k.max_batch = 2;
            k.stop_session = Some(sid);
        }
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        let got = prompt_on_session(sid, rec().get("prompt.text").unwrap(), 4);
        assert!(got.is_empty());
        let snap = snapshot(sid);
        assert_eq!(snap.last_stop_reason, session::StopReason::Stopped);
        assert_eq!((snap.tokens_in, snap.kv_len, snap.gpu_tokens), (2, 2, 2));
        assert_eq!(soft::knobs().run_cut, [true]);
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        soft::reset_knobs();
        reset_for_tests();
    }

    /// #1171: a step timed out and the kernel recovered the channel. The
    /// session builds its program again, replays its steps on it with the
    /// same rows in the same order, and carries on on the GPU: same output,
    /// nothing on the CPU.
    #[test]
    fn recovered_channel_resumes_on_a_rebuilt_program_with_same_output() {
        soft::reset_knobs();
        let model = load_tiny();
        let r = rec();
        let want = r.u32s("greedy.tokens").unwrap();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        // Prefill is run 0; recover two decode steps in.
        soft::KNOBS.lock().unwrap().fail_run = Some((3, ERR_RECOVERED));
        let got = prompt_on_session(sid, r.get("prompt.text").unwrap(), want.len() as u32);
        assert_eq!(got, want, "the recovery changed the output");
        let snap = snapshot(sid);
        assert_eq!(snap.path, ForwardPath::Program);
        assert_eq!(snap.cpu_tokens, 0, "nothing ran on the CPU");
        assert_eq!(snap.gpu_note, None);
        {
            let k = soft::KNOBS.lock().unwrap();
            assert_eq!((k.opens, k.closes), (2, 1), "one program rebuilt");
            // Runs 0..3 succeeded on the first program; the second ran
            // the same three again before going on.
            assert!(k.run_rows.len() > 6);
            assert_eq!(k.run_rows[3..6], k.run_rows[0..3]);
            assert!(k.run_rows[0] > 1, "the replay batched the prompt as the first run did");
        }
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        reset_for_tests();
    }

    /// A recovered channel whose rebuild fails: the CPU replay as before.
    #[test]
    fn recovered_channel_without_a_rebuild_replays_on_the_cpu() {
        soft::reset_knobs();
        let model = load_tiny();
        let r = rec();
        let want = r.u32s("greedy.tokens").unwrap();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        {
            let mut k = soft::KNOBS.lock().unwrap();
            k.fail_run = Some((3, ERR_RECOVERED));
            k.max_batch = 0; // the rebuild finds a kernel missing
        }
        let got = prompt_on_session(sid, r.get("prompt.text").unwrap(), want.len() as u32);
        assert_eq!(got, want, "the fallback changed the output");
        let snap = snapshot(sid);
        assert_eq!(snap.path, ForwardPath::Cpu);
        assert_eq!(snap.gpu_note, Some("GPU step timed out; channel recovered"));
        assert!(snap.cpu_tokens > 0);
        assert_eq!(soft::KNOBS.lock().unwrap().opens, 1);
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        reset_for_tests();
    }

    /// `slm gpu inject` arms one launch: the build that uses it clears it,
    /// or the program rebuilt after the recovery would hang again.
    #[test]
    fn inject_arms_one_launch_only() {
        soft::reset_knobs();
        let model = load_tiny();
        set_inject(1);
        assert_ne!(OPT_FLAGS.load(core::sync::atomic::Ordering::Relaxed) & FLAG_INJECT_HANG, 0);
        let p = build_tiny_result(model).unwrap();
        assert_eq!(
            OPT_FLAGS.load(core::sync::atomic::Ordering::Relaxed) & (FLAG_INJECT_HANG | FLAG_INJECT_FAULT),
            0
        );
        drop(p);
        set_inject(0);
        reset_for_tests();
    }

    #[test]
    fn launch_modes_choose_paths() {
        soft::reset_knobs();
        let model = load_tiny();
        // Missing kernel: auto stays on the CPU and says so; on fails.
        soft::KNOBS.lock().unwrap().max_batch = 0;
        let a = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(a, 0, 4), 0);
        assert_eq!(snapshot(a).path, ForwardPath::Cpu);
        assert_eq!(snapshot(a).gpu_note, Some("a kernel is missing from the operator library"));
        assert_eq!(crate::rust_slm_session_configure(a, 2, 4), crate::SLM_ERR_GPU_PROGRAM);
        assert_eq!(crate::rust_slm_session_close(a), 0);

        // No channel at all (QEMU): auto keeps the per-op tier
        // table; on fails; cpu is cpu.
        soft::reset_knobs();
        soft::KNOBS.lock().unwrap().no_backend = true;
        let b = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(b, 0, 4), 0);
        assert_eq!(snapshot(b).path, ForwardPath::PerOp);
        assert_eq!(crate::rust_slm_session_configure(b, 2, 4), crate::SLM_ERR_GPU_PROGRAM);
        assert_eq!(crate::rust_slm_session_configure(b, 1, 4), 0);
        assert_eq!(snapshot(b).path, ForwardPath::Cpu);
        assert_eq!(snapshot(b).gpu_mode, GpuMode::Cpu);
        assert_eq!(crate::rust_slm_session_close(b), 0);

        // Program available: auto uses it, and cpu after that drops it.
        soft::reset_knobs();
        let c = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(c, 0, 4), 0);
        assert_eq!(snapshot(c).path, ForwardPath::Program);
        assert_eq!(crate::rust_slm_session_configure(c, 1, 4), 0);
        assert_eq!(snapshot(c).path, ForwardPath::Cpu);
        assert_eq!(soft::KNOBS.lock().unwrap().closes, 1);
        assert_eq!(crate::rust_slm_session_close(c), 0);
        reset_for_tests();
    }

    /// The software GPU is the reference, so every check agrees with itself;
    /// this pins that the harness covers all kernels and reports failure.
    #[test]
    fn opcheck_runs_on_the_soft_gpu() {
        soft::reset_knobs();
        let model = load_tiny();
        assert_eq!(opcheck(model, false), Ok(0));
        soft::KNOBS.lock().unwrap().fail_run = Some((2, -6));
        assert_eq!(opcheck(model, false), Ok(1));
        soft::reset_knobs();
        reset_for_tests();
    }

    /// The smoke chain against its own CPU reference, and a run that fails.
    #[test]
    fn smoke_chain_agrees_with_the_cpu() {
        soft::reset_knobs();
        let mut rep = SmokeReport::default();
        smoke(7, 1536, &mut rep).unwrap();
        assert_eq!(rep.launches, 7);
        assert_eq!(rep.bad_elements, 0);
        assert_eq!(smoke(0, 1536, &mut rep), Err("no launches"));
        assert_eq!(smoke(1, 33, &mut rep), Err("width is not a multiple of 32"));
        soft::KNOBS.lock().unwrap().fail_run = Some((0, -6));
        assert_eq!(smoke(3, 1536, &mut rep), Err("GPU step timed out"));
        soft::reset_knobs();
    }

    /// The harness the board runs agrees that a correct program is correct,
    /// batched or not, and points at the first wrong logit when it isn't.
    #[test]
    fn golden_harness_passes_and_catches_a_wrong_program() {
        soft::reset_knobs();
        let model = load_tiny();
        let mut rep = GoldenReport::default();
        golden_run(model, GREEDY, false, &mut rep).unwrap();
        assert_eq!(rep.first_bad_step, -1, "{rep:?}");
        assert!(rep.steps > 4);
        assert_eq!(rep.argmax_matches, rep.steps);
        // A plan that's wrong misses by far more than the tolerance.
        assert!(rep.max_err_milli > 0 && rep.max_err_milli < 1500, "max_err {}", rep.max_err_milli);
        assert_eq!(rep.exact_first_bad_step, -1, "{rep:?}");
        assert!(rep.exact_max_err_milli < 100, "{rep:?}");
        let mut rep = GoldenReport::default();
        soft::knobs().run_cut.clear();
        golden_run(model, GREEDY, true, &mut rep).unwrap();
        assert_eq!(rep.first_bad_step, -1, "{rep:?}");
        // The batched run also covers a step without logits (#1166).
        assert_eq!(soft::knobs().run_cut[..3], [true, false, false]);

        // Failing the first step is reported as an error, not a pass.
        soft::KNOBS.lock().unwrap().fail_run = Some((0, -6));
        let mut rep = GoldenReport::default();
        assert_eq!(golden_run(model, GREEDY, false, &mut rep), Err("GPU step timed out"));
        soft::reset_knobs();
        reset_for_tests();
    }

    const LOGIT_CPU: f32 = crate::slm::golden::LOGIT_TOLERANCE;

    /// The program rounds the attention output to FP16 before the residual
    /// and uses FP32 gammas, where `forward_one` has them the other way
    /// round, so the two aren't bit-identical.
    /// A wrong plan still can't hide inside the 1.0 tolerance against
    /// llama.cpp: the program must be about as close to llama.cpp as
    /// `forward_one` is, and close to `forward_one` in absolute terms.
    #[test]
    fn soft_gpu_tracks_forward_one_tightly() {
        use crate::slm::forward::{forward_one, ForwardScratch};
        use crate::slm::sampler::Sampler;
        use crate::slm::session::Session;
        soft::reset_knobs();
        let model = load_tiny();
        let r = rec();
        let ids = r.u32s("prompt.ids").unwrap();
        let tokens = r.u32s("greedy.tokens").unwrap();
        let logits = r.f32s("greedy.logits").unwrap();
        let n_vocab = r.u32s("greedy.n_vocab").unwrap()[0] as usize;
        let mut cpu = Session::open_with(model, 64, Sampler::Greedy, 0, session::OpenPath::Cpu).unwrap();
        assert_eq!(cpu.path, ForwardPath::Cpu);
        let mut sc =
            ForwardScratch::new(&cpu.arch, cpu.max_ctx, cpu.vocab_size as usize, cpu.rope_factors.as_deref()).unwrap();
        let mut p = build_tiny(model, 64);
        let mut out = Vec::new();
        let (mut d_cpu, mut d_prog, mut d_both) = (0.0f32, 0.0f32, 0.0f32);
        for step in 0..logits.len() / n_vocab {
            let t = if step < ids.len() { ids[step] } else { tokens[step - ids.len()] };
            with_loaded_slm(model as usize, |slm| forward_one(&mut cpu, slm, t, &mut sc)).unwrap().unwrap();
            step_prog(&mut p, model, &[t], step, &mut out);
            let want = &logits[step * n_vocab..(step + 1) * n_vocab];
            for i in 0..n_vocab {
                d_cpu = d_cpu.max((sc.logits[i] - want[i]).abs());
                d_prog = d_prog.max((out[i] - want[i]).abs());
                d_both = d_both.max((out[i] - sc.logits[i]).abs());
            }
        }
        std::eprintln!("max |cpu-llama|={d_cpu} |prog-llama|={d_prog} |prog-cpu|={d_both}");
        std::eprintln!("(forward_one rounds through Q8_K, the kernels don't)");
        assert!(d_cpu <= LOGIT_CPU, "forward_one {d_cpu}");
        assert!(d_prog < GOLDEN_LLAMA_TOLERANCE, "program {d_prog}");
        assert!(d_both < 2.0, "program and forward_one differ by {d_both}");
        drop(p);
        reset_for_tests();
    }

    /// Reset starts a new conversation on the same program: positions go
    /// back to 0 and the history empties.
    #[test]
    fn reset_restarts_the_program_at_position_zero() {
        soft::reset_knobs();
        let model = load_tiny();
        let r = rec();
        let want = r.u32s("greedy.tokens").unwrap();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        let first = prompt_on_session(sid, r.get("prompt.text").unwrap(), want.len() as u32);
        assert_eq!(crate::rust_slm_session_reset(sid), 0);
        let again = prompt_on_session(sid, r.get("prompt.text").unwrap(), want.len() as u32);
        assert_eq!(first, again);
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        reset_for_tests();
    }
    /// #475 W5: `slm unload` freed the weights an idle session's GPU program
    /// still had mapped. The program pins its model until it is dropped.
    #[test]
    fn unload_refused_while_an_idle_session_holds_a_program() {
        soft::reset_knobs();
        let model = load_tiny();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        assert_eq!(snapshot(sid).path, ForwardPath::Program);
        assert!(registry::gpu_pinned(model as usize));
        assert_eq!(crate::rust_slm_unload(model), crate::SLM_ERR_BUSY);
        assert!(registry::get_info(model as usize).is_some(), "still loaded");
        // Back on the CPU, the program and its pin are gone.
        assert_eq!(crate::rust_slm_session_configure(sid, 1, 4), 0);
        assert!(!registry::gpu_pinned(model as usize));
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        assert_eq!(crate::rust_slm_unload(model), 0);
        reset_for_tests();
    }

    /// #1159: a close that can't take the GPU program lock in time (another
    /// session's step timeout holds it through its dump, or an
    /// operator-library VM writer does) is finished by the holder later.
    /// The program and its pin are gone at once, its PTEs only then, so
    /// unload must wait for the kernel, not only for the pin.
    #[test]
    fn unload_refused_until_a_deferred_close_finishes() {
        soft::reset_knobs();
        let model = load_tiny();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        assert_eq!(snapshot(sid).path, ForwardPath::Program);
        soft::KNOBS.lock().unwrap().defer_close = true;
        // Back on the CPU: the program is dropped, its close deferred.
        assert_eq!(crate::rust_slm_session_configure(sid, 1, 4), 0);
        assert!(!registry::gpu_pinned(model as usize), "the pin went with the program");
        assert_eq!(soft::DEFERRED.lock().unwrap().len(), 1);
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        let frees = crate::test_ffi_stubs::free_page_calls();
        assert_eq!(crate::rust_slm_unload(model), crate::SLM_ERR_BUSY);
        assert!(registry::get_info(model as usize).is_some(), "still loaded");
        assert_eq!(crate::test_ffi_stubs::free_page_calls(), frees, "pages freed under a mapping");
        // The holder's unlock removes the PTEs; unload then goes through.
        soft::finish_deferred_closes();
        assert_eq!(crate::rust_slm_unload(model), 0);
        reset_for_tests();
    }

    fn build_tiny_result(model: u32) -> Result<Box<GpuProgram>, &'static str> {
        let vocab = registry::get_info(model as usize).unwrap().vocab_size;
        with_loaded_slm(model as usize, |slm| {
            let a = slm.arch();
            let t = crate::inference::ops_transformer::RopeTable::new(
                a.head_dim as usize,
                16,
                a.rope_freq_base,
                crate::inference::ops_transformer::RopePairing::HalfSplit,
            );
            GpuProgram::build(slm, 16, vocab, &t.cos_sin)
        })
        .unwrap()
        .map_err(|e| match e {
            BuildError::NoBackend => "no backend",
            BuildError::Failed(w) => w,
        })
    }

    /// #475 W4: the program read GGUF tensors at the plan's shapes without
    /// checking them. A tensor whose dims, type or length disagree with the
    /// model's shape now fails the build, and the session stays on the CPU
    /// with the reason.
    #[test]
    fn malformed_tensors_fail_the_build() {
        soft::reset_knobs();
        let model = load_tiny();
        assert!(build_tiny_result(model).is_ok());
        let set = |name: &str, f: &dyn Fn(&mut crate::slm::registry::OwnedTensorInfo)| {
            registry::with_loaded_slm_mut(model as usize, |slm| {
                f(registry::LoadedSlm::tensor_info_mut_for_tests(slm, name).unwrap())
            })
            .unwrap();
        };
        // Same byte count, transposed: only the dims check catches it.
        set("blk.0.attn_q.weight", &|t| t.dims.swap(0, 1));
        let q_square = registry::with_loaded_slm(model as usize, |slm| {
            let d = &slm.tensor_info("blk.0.attn_q.weight").unwrap().dims;
            d[0] == d[1]
        })
        .unwrap();
        if !q_square {
            assert_eq!(
                build_tiny_result(model).err(),
                Some("a weight tensor's dims don't match the model's shape")
            );
        }
        set("blk.0.attn_q.weight", &|t| t.dims.swap(0, 1));
        // One row short of the layer's width.
        set("blk.1.ffn_down.weight", &|t| t.dims[1] -= 1);
        assert_eq!(
            build_tiny_result(model).err(),
            Some("a weight tensor's dims don't match the model's shape")
        );
        set("blk.1.ffn_down.weight", &|t| t.dims[1] += 1);
        // A bias of the right count but the wrong type.
        set("blk.0.attn_k.bias", &|t| t.ggml_type = GgmlType::F16.0);
        assert_eq!(build_tiny_result(model).err(), Some("a bias is not F32 of the layer's width"));
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 0, 4), 0);
        assert_eq!(snapshot(sid).path, ForwardPath::Cpu);
        assert_eq!(snapshot(sid).gpu_note, Some("a bias is not F32 of the layer's width"));
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        set("blk.0.attn_k.bias", &|t| t.ggml_type = GgmlType::F32.0);
        assert!(build_tiny_result(model).is_ok());
        reset_for_tests();
    }

    /// Review suggestion: `run` didn't check positions against the context
    /// the arena was built for, so a step past it wrote the next layer's KV.
    #[test]
    fn run_refuses_positions_past_the_context() {
        soft::reset_knobs();
        let model = load_tiny();
        let r = rec();
        let ids = r.u32s("prompt.ids").unwrap();
        let mut p = build_tiny(model, 8);
        let mut out = Vec::new();
        assert!(p.run(&[ids[0]], 7, &mut out).is_ok());
        assert_eq!(p.run(&[ids[0]], 8, &mut out), Err("position past the program's context"));
        if ids.len() >= 2 {
            assert_eq!(p.run(&ids[..2], 7, &mut out), Err("position past the program's context"));
        }
        assert_eq!(p.run(&[ids[0]], usize::MAX, &mut out), Err("position past the program's context"));
        drop(p);
        reset_for_tests();
    }

    /// #475 W12: the CPU reference runs from `slm gpu opcheck` and `slm gpu
    /// golden`. An op it can't run, or one reaching outside the program's
    /// memory, panicked the kernel; it is now an error.
    #[test]
    fn reference_rejects_bad_ops_without_panicking() {
        let mut data = alloc::vec![0u8; 4096];
        let mut step = alloc::vec![0u8; 256];
        let mem = reference::Mem {
            weights_va: 0x1000_0000,
            weights: 0,
            weights_len: 0,
            data_va: 0x2000_0000,
            data: data.as_mut_ptr() as usize,
            data_len: data.len(),
            step_va: 0x3000_0000,
            step: step.as_mut_ptr() as usize,
            step_len: step.len(),
            exact: true,
        };
        let add = |n: u32, c: u64| ProgOp {
            kernel: Kernel::Add as u32,
            rows: 1,
            dim: [n, 0, 0, 0],
            ptr: [0x2000_0000, 0x2000_0400, c, 0, 0],
            scal: [0, 0],
        };
        assert_eq!(reference::exec(&mem, &add(256, 0x2000_0800)), Ok(()));
        // Output runs off the end of the data region.
        assert!(reference::exec(&mem, &add(256, 0x2000_0F00)).is_err());
        // A pointer into nothing.
        assert!(reference::exec(&mem, &add(256, 0x9000_0000)).is_err());
        // Wrapping sizes.
        assert!(reference::exec(&mem, &add(u32::MAX, 0x2000_0800)).is_err());
        let mut bad = add(16, 0x2000_0800);
        bad.kernel = 99;
        assert_eq!(reference::exec(&mem, &bad), Err("reference: unknown kernel"));
    }

    /// #475: the q8_1 emulation went into the production b1/b8/bs matmuls as
    /// a runtime flag SLM-OS never sets, and decode fell from 49.5 to 47.8
    /// tok/s (19.37 against 20.08 ms of GPU per step on jetson-nano-2). The
    /// library is built without it now. These budgets are the sizes of that
    /// build with CUDA 12.0; a kernel that grows past one needs its decode
    /// measured again before the budget moves. b1s (#1488) came later, at
    /// its first size.
    #[test]
    fn production_matmuls_stay_inside_their_code_budget() {
        const MANIFEST: &str = include_str!("../../../scripts/cuda/slm/MANIFEST.json");
        let code_bytes = |name: &str| -> u64 {
            let key = alloc::format!("\"name\": \"{name}\"");
            let at = MANIFEST.find(&key).unwrap_or_else(|| panic!("{name} missing"));
            let rest = &MANIFEST[at..];
            let c = rest.find("\"code_bytes\": ").unwrap() + "\"code_bytes\": ".len();
            rest[c..].split(|ch: char| !ch.is_ascii_digit()).next().unwrap().parse().unwrap()
        };
        for (name, budget) in [
            ("slm_mm_q4k_hmma_b1", 11904),
            ("slm_mm_q6k_hmma_b1", 15232),
            ("slm_mm_q6k_hmma_b1s", 9728),
            ("slm_mm_q4k_hmma_b8", 6912),
            ("slm_mm_q6k_hmma_b8", 10112),
            ("slm_mm_q4k_hmma_bs", 16000),
            // Prefill only (#1166): decode never runs them.
            ("slm_mm_q4k_hmma_ahead", 16000),
            ("slm_mm_q6k_hmma_bs16", 28032),
            // Steps of up to 256 rows (#1744).
            ("slm_mm_q4k_hmma_pf8", 21120),
            ("slm_mm_q4k_hmma_pf16", 34432),
            ("slm_mm_q6k_hmma_pf8", 23808),
            ("slm_mm_q6k_hmma_pf16", 39424),
        ] {
            let got = code_bytes(name);
            assert!(got <= budget, "{name}: {got} bytes of SASS, budget {budget}");
        }
    }

    /// #475 W-B: `slm launch` built the program inside `with_loaded_slm`, so
    /// slm_prog_open's wait for another session's step ran under the registry
    /// spinlock, which every other task spins on. The build now reads and pins
    /// the model under the lock and opens the program after dropping it.
    #[test]
    fn program_open_never_runs_under_the_registry_lock() {
        soft::reset_knobs();
        let model = load_tiny();
        let sid = open_session(model);
        assert_eq!(crate::rust_slm_session_configure(sid, 2, 4), 0);
        assert_eq!(snapshot(sid).path, ForwardPath::Program);
        assert!(!soft::KNOBS.lock().unwrap().opened_under_registry_lock);
        assert!(registry::gpu_pinned(model as usize), "pinned before the lock was dropped");
        assert_eq!(crate::rust_slm_session_close(sid), 0);
        let mut rep = GoldenReport::default();
        assert_eq!(golden_run(model, GREEDY, false, &mut rep), Ok(()));
        assert!(!soft::KNOBS.lock().unwrap().opened_under_registry_lock);
        reset_for_tests();
    }
}
