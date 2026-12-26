//! `slm gpu actdiff <handle> [layer]` (#1431): find the first op of a layer
//! whose GPU program output differs from the CPU path's.
//!
//! On one boot, the outcheck prompt ([`OUTCHECK_PROMPT`]) runs token by token
//! through
//!
//! - the CPU path (`forward_one`), which records every intermediate of
//!   `layer` at the last prompt position ([`ActCapture`]), and
//! - for each op of `layer`, a GPU program cut after that op
//!   ([`GpuProgram::build_prefix`]), whose arena then holds the op's output at
//!   the same position ([`GpuProgram::op_output`]).
//!
//! Each op prints the largest and RMS difference, the RMS of the CPU values
//! and the cosine between the two vectors. Both sides round activations
//! differently (the CPU path quantises them to Q8_K for its matmuls, the
//! program keeps FP16), so a correct op shows a cosine near 1 and a relative
//! RMS difference of about 1e-2 or less; a wrong op shows a cosine well below.
//! Every prefix runs every prompt position, so the KV cache an attention op
//! reads was written by the program itself.

use alloc::format;
use alloc::vec::Vec;

use crate::slm::forward::{forward_one, ActCapture, ForwardScratch, ACT_NAMES, ACT_POINTS};
use crate::slm::output_check::OUTCHECK_PROMPT;
use crate::slm::registry;
use crate::slm::sampler::Sampler;
use crate::slm::session::{OpenPath, Session};

/// Context for both sides: the prompt with room to spare.
const ACTDIFF_CTX: usize = 128;

/// Difference statistics of one op.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Diff {
    pub n: usize,
    pub max_abs: f32,
    pub rms_diff: f32,
    pub rms_ref: f32,
    pub cosine: f32,
}

/// Compare `got` with `want`. `None` if the lengths differ or `want` is empty.
pub fn diff(got: &[f32], want: &[f32]) -> Option<Diff> {
    if got.len() != want.len() || want.is_empty() {
        return None;
    }
    let (mut d2, mut r2, mut g2, mut dot, mut max) = (0f64, 0f64, 0f64, 0f64, 0f32);
    for (&g, &w) in got.iter().zip(want) {
        let d = g - w;
        max = if d.abs() > max || !d.is_finite() { d.abs() } else { max };
        d2 += (d as f64) * (d as f64);
        r2 += (w as f64) * (w as f64);
        g2 += (g as f64) * (g as f64);
        dot += (g as f64) * (w as f64);
    }
    let n = want.len() as f64;
    let den = libm::sqrt(r2) * libm::sqrt(g2);
    Some(Diff {
        n: want.len(),
        max_abs: max,
        rms_diff: libm::sqrt(d2 / n) as f32,
        rms_ref: libm::sqrt(r2 / n) as f32,
        cosine: if den > 0.0 { (dot / den) as f32 } else { 0.0 },
    })
}

fn print(line: &str) {
    let mut s = alloc::string::String::from(line);
    s.push('\n');
    s.push('\0');
    crate::kernel_ffi::print(s.as_bytes());
}

/// The CPU path's intermediates of `layer` at the last of `ids`.
pub fn cpu_capture(model: u32, layer: usize, ids: &[u32]) -> Result<ActCapture, &'static str> {
    let mut s = Session::open_with(model, ACTDIFF_CTX, Sampler::Greedy, 0, OpenPath::Cpu).ok_or("session open")?;
    let mut scratch = ForwardScratch::new(&s.arch, s.max_ctx, s.vocab_size as usize, s.rope_factors.as_deref())
        .ok_or("out of memory for the CPU scratch")?;
    scratch.capture = Some(ActCapture::new(layer, ids.len() - 1));
    let model = s.model;
    for &t in ids {
        model
            .with(|slm| forward_one(&mut s, slm, t, &mut scratch))
            .flatten()
            .ok_or("CPU forward_one")?;
    }
    scratch.capture.take().ok_or("no capture")
}

/// Run the comparison and print one line per op. Returns the index (0 = the
/// embedding, 1 + k = point k of the layer) of the first op whose cosine is
/// below `cos_min`, or -1 if none.
pub fn act_diff_run(model: u32, layer: u32, cos_min: f32) -> Result<i32, &'static str> {
    use crate::slm::gpu_program::{BuildError, GpuProgram};

    let info = registry::get_info(model as usize).ok_or("model not loaded")?;
    let (head_dim, arch, layers, rope) = registry::with_loaded_slm(model as usize, |slm| {
        let a = slm.arch();
        (a.head_dim, a.architecture, a.block_count, slm.rope_table(ACTDIFF_CTX))
    })
    .ok_or("model not loaded")?;
    // The table the program gets, built as `Session::build_program` builds
    // it: pairing, base and Llama 3 frequency factors.
    let rope = rope?;
    if layer >= layers {
        return Err("layer out of range");
    }
    let ids = registry::with_loaded_slm(model as usize, |slm| slm.tokenizer().map(|tk| tk.encode(OUTCHECK_PROMPT)))
        .flatten()
        .ok_or("model has no tokenizer")?;
    if ids.is_empty() || ids.len() > ACTDIFF_CTX {
        return Err("prompt does not fit the context");
    }
    let pos = ids.len() - 1;
    let cpu = cpu_capture(model, layer as usize, &ids)?;
    print(&format!(
        "[slm] actdiff model {model} layer {layer}: {} prompt tokens, compared at position {pos}, arch {:?}",
        ids.len(),
        arch
    ));

    // Op indices in the decode plan: 0 is the embedding, each block has
    // ACT_POINTS ops (build_plan).
    let first = 1 + layer as usize * ACT_POINTS;
    let mut targets: Vec<(usize, &str, &[f32])> = Vec::new();
    if layer == 0 {
        targets.push((0, "embed", &cpu.embed));
    }
    for k in 0..ACT_POINTS {
        targets.push((first + k, ACT_NAMES[k], &cpu.rows[k]));
    }
    let mut first_bad = -1i32;
    for (op, name, want) in targets {
        let prep = registry::with_loaded_slm(model as usize, |slm| GpuProgram::prepare(slm, info.vocab_size))
            .ok_or("model not loaded")?;
        let mut prog = prep
            .and_then(|i| GpuProgram::build_prefix(i, ACTDIFF_CTX, &rope.cos_sin, op + 1))
            .map_err(|e| match e {
                BuildError::NoBackend => "no SLM-OS-built GPU channel (needs a UEFI-direct boot)",
                BuildError::Failed(w) => w,
            })?;
        for (i, &t) in ids.iter().enumerate() {
            // The prefix ends before the LM head: there are no logits to read.
            prog.run_no_logits(core::slice::from_ref(&t), i)?;
        }
        let got = prog.op_output(op, pos).ok_or("op output outside the arena")?;
        let idx = if op == 0 { 0 } else { (op - first + 1) as i32 };
        // RoPE: which pairing did the GPU apply? Rotate the CPU path's
        // pre-RoPE vector both ways with the program's own table row.
        if op == first + 4 || op == first + 5 {
            let pre = &cpu.rows[if op == first + 4 { 1 } else { 2 }];
            let hd = head_dim as usize;
            let row = &rope.cos_sin[pos * hd..(pos + 1) * hd];
            for (label, half) in [("half-split (NeoX)", true), ("interleaved", false)] {
                let r = rotate(pre, row, hd, half);
                if let Some(d) = diff(&got, &r) {
                    print(&format!(
                        "[slm] actdiff op {op:3} {name:<9} GPU vs CPU input rotated {label:<17}: rel={:.5} cos={:.6}",
                        if d.rms_ref > 0.0 { d.rms_diff / d.rms_ref } else { 0.0 },
                        d.cosine
                    ));
                }
            }
        }
        match diff(&got, want) {
            None if want.is_empty() => {
                print(&format!("[slm] actdiff op {op:3} {name:<9} n={:5} (CPU path keeps no copy)", got.len()));
            }
            None => {
                print(&format!("[slm] actdiff op {op:3} {name:<9} length GPU {} CPU {}", got.len(), want.len()));
                if first_bad < 0 {
                    first_bad = idx;
                }
            }
            Some(d) => {
                let bad = d.cosine < cos_min || !d.max_abs.is_finite();
                print(&format!(
                    "[slm] actdiff op {op:3} {name:<9} n={:5} max|d|={:.5} rms(d)={:.5} rms(cpu)={:.5} rel={:.5} cos={:.6}{}",
                    d.n,
                    d.max_abs,
                    d.rms_diff,
                    d.rms_ref,
                    if d.rms_ref > 0.0 { d.rms_diff / d.rms_ref } else { 0.0 },
                    d.cosine,
                    if bad { "  <-- DIVERGES" } else { "" }
                ));
                if bad && first_bad < 0 {
                    first_bad = idx;
                }
            }
        }
    }
    print(&format!("[slm] actdiff first diverging point: {first_bad}"));
    Ok(first_bad)
}

/// `v` (heads of `hd`) rotated by one table row (`hd` floats, cos/sin
/// pairs): pair `i` is `(i, i + hd/2)` if `half`, else `(2i, 2i + 1)`.
pub fn rotate(v: &[f32], row: &[f32], hd: usize, half: bool) -> Vec<f32> {
    let mut o = v.to_vec();
    if hd == 0 || row.len() < hd {
        return o;
    }
    for h in 0..v.len() / hd {
        let b = h * hd;
        for i in 0..hd / 2 {
            let (c, s) = (row[2 * i], row[2 * i + 1]);
            let (a, z) = if half { (b + i, b + i + hd / 2) } else { (b + 2 * i, b + 2 * i + 1) };
            o[a] = v[a] * c - v[z] * s;
            o[z] = v[a] * s + v[z] * c;
        }
    }
    o
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn diff_of_equal_vectors_is_zero() {
        let d = diff(&[1.0, -2.0, 3.0], &[1.0, -2.0, 3.0]).unwrap();
        assert_eq!(d.max_abs, 0.0);
        assert!((d.cosine - 1.0).abs() < 1e-6);
    }

    #[test]
    fn rotate_pairs_the_right_elements() {
        // One head of 4, angle pi/2 for pair 0, 0 for pair 1.
        let row = [0.0, 1.0, 1.0, 0.0];
        assert_eq!(rotate(&[1.0, 2.0, 3.0, 4.0], &row, 4, true), [-3.0, 2.0, 1.0, 4.0]);
        assert_eq!(rotate(&[1.0, 2.0, 3.0, 4.0], &row, 4, false), [-2.0, 1.0, 3.0, 4.0]);
    }

    #[test]
    fn diff_sees_a_swapped_pair() {
        // A rotation applied to the wrong pairs leaves norms alone but moves
        // components: the cosine drops.
        let d = diff(&[0.0, 1.0, 1.0, 0.0], &[1.0, 0.0, 0.0, 1.0]).unwrap();
        assert!(d.cosine.abs() < 1e-6);
        assert!(diff(&[1.0], &[1.0, 2.0]).is_none());
    }
}
