//! `slm outcheck <handle>`: greedy decode of a fixed prompt on the GPU
//! program and on the CPU path, on the same boot, compared token by token.
//!
//! Phase 2 of the kexec sunset (#1252) measured the GPU program's speed
//! only. This checks its output: [`OUTCHECK_STEPS`] greedy tokens of
//! [`OUTCHECK_PROMPT`] on a GPU program built as `slm launch --gpu on`
//! builds it, and on a `--gpu cpu` session (every op on the CPU, no
//! operator library). Each side runs free: it feeds back its own picks.
//!
//! Verdict:
//! - identical tokens: PASS;
//! - first difference at step k, with the CPU's top-2 logit margin at step
//!   k under [`OUTCHECK_NEAR_TIE`]: PASS (near-tie), k and the margin
//!   reported;
//! - otherwise FAIL, a GPU-program correctness defect.
//!
//! Why [`OUTCHECK_NEAR_TIE`] = 0.2: the GPU program computes in FP16 and
//! is held, by `slm golden`, to every logit within
//! [`GOLDEN_EXACT_TOLERANCE`] (0.1) of an exact FP32 CPU reference. Two
//! logits that are each off by up to 0.1, in opposite directions, can
//! swap order when the reference puts them less than 0.2 apart. A swap
//! across a wider CPU gap would mean some logit is off by more than the
//! golden tolerance, which is a defect, not FP16 rounding.

use alloc::format;
use alloc::vec::Vec;

use crate::slm::forward::{forward_one, ForwardScratch};
use crate::slm::gpu_program::GOLDEN_EXACT_TOLERANCE;
use crate::slm::session::{OpenPath, Session};
use crate::slm::{registry, sampler::Sampler};

/// Tokens decoded on each side.
pub const OUTCHECK_STEPS: usize = 16;
/// The fixed prompt, tokenized with the model's own tokenizer, no chat
/// template (the check compares two backends, not chat quality).
pub const OUTCHECK_PROMPT: &str = "The capital of France is Paris. The capital of Germany is";
/// CPU top-2 margin under which a first difference counts as an FP16 vs
/// FP32 near-tie: twice the per-logit golden tolerance (module docs).
pub const OUTCHECK_NEAR_TIE: f32 = 2.0 * GOLDEN_EXACT_TOLERANCE;
/// Context for both sides: prompt plus steps, with room to spare.
const OUTCHECK_CTX: usize = 128;

static BATCHED: core::sync::atomic::AtomicBool = core::sync::atomic::AtomicBool::new(false);

/// Verdict codes in [`OutputCheckReport::verdict`].
pub const OUTCHECK_PASS_IDENTICAL: u32 = 0;
pub const OUTCHECK_PASS_NEAR_TIE: u32 = 1;
pub const OUTCHECK_FAIL: u32 = 2;

/// Mirrored by `SlmOutputCheckReport` in kernel/src/slm_shell.c.
#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct OutputCheckReport {
    pub prompt_tokens: u32,
    pub steps: u32,
    pub verdict: u32,
    /// First step where the picks differ, -1 when none do.
    pub first_diff: i32,
    /// CPU top-2 margin at `first_diff`, thousandths (0 when none).
    pub margin_milli: i32,
    pub threshold_milli: i32,
    pub gpu_us_per_token: u64,
    pub gpu: [u32; OUTCHECK_STEPS],
    pub cpu: [u32; OUTCHECK_STEPS],
    /// CPU top-2 margin at every step, thousandths.
    pub cpu_margin_milli: [i32; OUTCHECK_STEPS],
}

/// Index of the largest logit and its margin over the second largest.
/// NaN never wins (the comparisons are false), so a NaN row picks 0.
pub fn top2(row: &[f32]) -> (u32, f32) {
    let (mut best, mut second) = (0usize, f32::NEG_INFINITY);
    for i in 1..row.len() {
        if row[i] > row[best] {
            second = row[best];
            best = i;
        } else if row[i] > second {
            second = row[i];
        }
    }
    (best as u32, row.get(best).copied().unwrap_or(0.0) - second)
}

/// The verdict for two pick sequences and the CPU's margins.
pub fn judge(gpu: &[u32], cpu: &[u32], cpu_margin: &[f32]) -> (u32, i32, f32) {
    match gpu.iter().zip(cpu).position(|(g, c)| g != c) {
        None => (OUTCHECK_PASS_IDENTICAL, -1, 0.0),
        Some(k) => {
            let m = cpu_margin[k];
            let v = if m < OUTCHECK_NEAR_TIE { OUTCHECK_PASS_NEAR_TIE } else { OUTCHECK_FAIL };
            (v, k as i32, m)
        }
    }
}

fn milli(x: f32) -> i32 {
    if x.is_finite() { (x * 1000.0) as i32 } else { i32::MAX }
}

fn run_cpu(model: u32, ids: &[u32], picks: &mut [u32], margins: &mut [f32], first: &mut Vec<f32>) -> Result<(), &'static str> {
    greedy_session(model, OUTCHECK_CTX, OpenPath::Cpu, ids, picks, margins, Some(first))
}

/// Greedy decode on a session of `model` opened on `how`: feed `ids`, then
/// pick `picks.len()` tokens, each fed back. `margins` gets the top-2 margin
/// of every pick; `first`, if given, the logits of the first pick (the step
/// after the prompt). Shared with `slm::fixture_check` (#1336).
pub(crate) fn greedy_session(
    model: u32,
    ctx: usize,
    how: OpenPath,
    ids: &[u32],
    picks: &mut [u32],
    margins: &mut [f32],
    mut first: Option<&mut Vec<f32>>,
) -> Result<(), &'static str> {
    let mut s = Session::open_with(model, ctx, Sampler::Greedy, 0, how).ok_or("session open")?;
    let vocab = s.vocab_size as usize;
    let mut scratch = ForwardScratch::new(&s.arch, s.max_ctx, vocab, s.rope_factors.as_deref())
        .ok_or("out of memory for the CPU scratch")?;
    let step = |s: &mut Session, t: u32, scratch: &mut ForwardScratch| -> Result<(), &'static str> {
        registry::with_loaded_slm(model as usize, |slm| forward_one(s, slm, t, scratch))
            .flatten()
            .ok_or("CPU forward_one")
    };
    for &t in ids {
        step(&mut s, t, &mut scratch)?;
    }
    for i in 0..picks.len() {
        let (pick, margin) = top2(&scratch.logits[..vocab]);
        if i == 0 {
            if let Some(f) = first.as_deref_mut() {
                f.clear();
                f.extend_from_slice(&scratch.logits[..vocab]);
            }
        }
        picks[i] = pick;
        margins[i] = margin;
        if i + 1 < picks.len() {
            step(&mut s, pick, &mut scratch)?;
        }
    }
    Ok(())
}

fn run_gpu(model: u32, ids: &[u32], picks: &mut [u32], first: &mut Vec<f32>) -> Result<u64, &'static str> {
    greedy_program(model, OUTCHECK_CTX, ids, picks, Some(first)).map_err(|e| match e {
        ProgramError::NoBackend => "no SLM-OS-built GPU channel (needs a UEFI-direct boot)",
        ProgramError::Failed(w) => w,
    })
}

/// Why [`greedy_program`] did not decode.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum ProgramError {
    /// No GPU program backend on this boot (`BuildError::NoBackend`).
    NoBackend,
    /// The build or a run failed.
    Failed(&'static str),
}

/// [`greedy_session`] on a GPU program built as `slm launch --gpu on`
/// builds it. Returns the program's GPU microseconds per token.
pub(crate) fn greedy_program(
    model: u32,
    ctx: usize,
    ids: &[u32],
    picks: &mut [u32],
    mut first: Option<&mut Vec<f32>>,
) -> Result<u64, ProgramError> {
    use crate::slm::gpu_program::{BuildError, GpuProgram};
    use ProgramError::Failed;

    let info = registry::get_info(model as usize).ok_or(Failed("model not loaded"))?;
    // The model's table: pairing, base and Llama 3 frequency factors (#1431).
    let rope = registry::with_loaded_slm(model as usize, |slm| slm.rope_table(ctx))
        .ok_or(Failed("model not loaded"))?
        .map_err(Failed)?;
    // Read and pin under the registry lock, build without it, as
    // `Session::choose_path` does for `slm launch --gpu on`.
    let prep = registry::with_loaded_slm(model as usize, |slm| GpuProgram::prepare(slm, info.vocab_size))
        .ok_or(Failed("model not loaded"))?;
    let mut prog = prep
        .and_then(|i| GpuProgram::build_prepared(i, ctx, &rope.cos_sin))
        .map_err(|e| match e {
            BuildError::NoBackend => ProgramError::NoBackend,
            BuildError::Failed(w) => Failed(w),
        })?;
    let mut out = Vec::new();
    let mut i = 0;
    while i < ids.len() {
        let n = if BATCHED.load(core::sync::atomic::Ordering::Relaxed) {
            crate::slm::gpu_program::prompt_step_rows(ids.len() - i, prog.max_batch as usize)
        } else {
            1
        };
        prog.run(&ids[i..i + n], i, &mut out).map_err(Failed)?;
        i += n;
    }
    for i in 0..picks.len() {
        if out.len() != info.vocab_size as usize {
            return Err(Failed("the program returned a short row"));
        }
        if i == 0 {
            if let Some(f) = first.as_deref_mut() {
                f.clear();
                f.extend_from_slice(&out);
            }
        }
        picks[i] = top2(&out).0;
        if i + 1 < picks.len() {
            prog.run(core::slice::from_ref(&picks[i]), ids.len() + i, &mut out).map_err(Failed)?;
        }
    }
    Ok(prog.gpu_us_per_token())
}

fn print_tokens(model: u32, label: &str, picks: &[u32]) {
    let mut text = Vec::new();
    let _ = registry::with_loaded_slm(model as usize, |slm| {
        if let Some(tk) = slm.tokenizer() {
            for &t in picks {
                tk.decode_token_bytes(t, &mut text);
            }
        }
    });
    let shown: Vec<u8> = text.iter().map(|&b| if (0x20..0x7f).contains(&b) { b } else { b'.' }).collect();
    let ids: Vec<alloc::string::String> = picks.iter().map(|t| format!("{t}")).collect();
    let line = format!(
        "[slm] outcheck {label}: [{}] \"{}\"\n\0",
        ids.join(" "),
        core::str::from_utf8(&shown).unwrap_or("?"),
    );
    crate::kernel_ffi::print(line.as_bytes());
}

pub fn output_check_run(model: u32, rep: &mut OutputCheckReport) -> Result<(), &'static str> {
    *rep = OutputCheckReport { first_diff: -1, threshold_milli: milli(OUTCHECK_NEAR_TIE), ..Default::default() };
    let ids = registry::with_loaded_slm(model as usize, |slm| {
        // DIAGNOSTIC ONLY, not for main (#1744): the benchmark prompt p1.
        let text = if slm.arch().embedding_length == 1536 {
            include_str!("../../../scripts/bench/prompts/p1.txt")
        } else {
            include_str!("../../../scripts/bench/prompts/llama32/p1.txt")
        };
        slm.tokenizer().map(|tk| tk.encode_with_specials(text))
    })
        .flatten()
        .ok_or("model has no tokenizer")?;
    if ids.is_empty() || ids.len() + OUTCHECK_STEPS > OUTCHECK_CTX {
        return Err("prompt does not fit the context");
    }
    rep.prompt_tokens = ids.len() as u32;
    let mut margins = [0.0f32; OUTCHECK_STEPS];
    let (mut gpu_first, mut cpu_first) = (Vec::new(), Vec::new());
    rep.gpu_us_per_token = run_gpu(model, &ids, &mut rep.gpu, &mut gpu_first)?;
    run_cpu(model, &ids, &mut rep.cpu, &mut margins, &mut cpu_first)?;
    // DIAGNOSTIC ONLY: the prompt in batches, as a session runs it.
    let mut batch_picks = [0u32; 2];
    let mut batch_first = Vec::new();
    BATCHED.store(true, core::sync::atomic::Ordering::Relaxed);
    let r = run_gpu(model, &ids, &mut batch_picks, &mut batch_first);
    BATCHED.store(false, core::sync::atomic::Ordering::Relaxed);
    r?;
    let (g, c) = (top2(&batch_first).0 as usize, top2(&cpu_first).0 as usize);
    for (name, row) in [("gpu batch", &batch_first), ("gpu single", &gpu_first), ("cpu", &cpu_first)] {
        let (pick, margin) = top2(row);
        let line = format!(
            "[p1] {name}: pick {pick} margin {margin:.5}; logit[{g}]={:.5} logit[{c}]={:.5} gap {:.5}\n\0",
            row[g], row[c], row[g] - row[c]
        );
        crate::kernel_ffi::print(line.as_bytes());
    }
    for (name, row) in [("gpu batch", &batch_first), ("gpu single", &gpu_first)] {
        if let Some(d) = crate::slm::act_diff::diff(row, &cpu_first) {
            let line = format!("[p1] {name} vs cpu: max|d|={:.4} rms(d)={:.4} cos={:.6}\n\0", d.max_abs, d.rms_diff, d.cosine);
            crate::kernel_ffi::print(line.as_bytes());
        }
    }
    for i in 0..OUTCHECK_STEPS {
        rep.cpu_margin_milli[i] = milli(margins[i]);
    }
    rep.steps = OUTCHECK_STEPS as u32;
    let (v, k, m) = judge(&rep.gpu, &rep.cpu, &margins);
    rep.verdict = v;
    rep.first_diff = k;
    rep.margin_milli = if k >= 0 { milli(m) } else { 0 };
    print_tokens(model, "GPU program", &rep.gpu);
    print_tokens(model, "CPU path   ", &rep.cpu);
    let ms: Vec<alloc::string::String> = rep.cpu_margin_milli.iter().map(|m| format!("{m}")).collect();
    let line = format!("[slm] outcheck CPU top-2 margins (milli): {}\n\0", ms.join(" "));
    crate::kernel_ffi::print(line.as_bytes());
    // The first pick's logits, GPU program against the CPU path (#1431):
    // printed only, the verdict stays on the picks.
    let line = match crate::slm::act_diff::diff(&gpu_first, &cpu_first) {
        Some(d) => {
            let (_, at) = crate::slm::fixture_check::max_abs_diff(&gpu_first, &cpu_first);
            format!(
                "[slm] outcheck first-step logits GPU vs CPU: max|d|={:.4} at {} rms(d)={:.4} rms(cpu)={:.4} cos={:.6} (n={})\n\0",
                d.max_abs, at, d.rms_diff, d.rms_ref, d.cosine, d.n
            )
        }
        None => format!("[slm] outcheck first-step logits: lengths GPU {} CPU {}\n\0", gpu_first.len(), cpu_first.len()),
    };
    crate::kernel_ffi::print(line.as_bytes());
    Ok(())
}

/// Run the output check from C (`slm outcheck`). Returns 0 when it ran
/// (the verdict is in `out`), -1 on a bad argument, -2 when it could not
/// run, with the reason on the console.
///
/// # Safety
/// `out` must point to a writable [`OutputCheckReport`].
#[no_mangle]
pub unsafe extern "C" fn rust_slm_output_check(model: u32, out: *mut OutputCheckReport) -> i32 {
    if out.is_null() {
        return -1;
    }
    // SAFETY: the caller's contract.
    let rep = unsafe { &mut *out };
    match output_check_run(model, rep) {
        Ok(()) => 0,
        Err(why) => {
            let line = format!("[slm] outcheck: {why}\n\0");
            crate::kernel_ffi::print(line.as_bytes());
            -2
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// `slm outcheck` on the Llama-shaped fixture (#1431), soft program: the
    /// program and the CPU path agree on all 16 picks. With the RoPE forced
    /// half-split (the program before the fix) they do not.
    #[test]
    fn outcheck_llama_fixture_passes_and_catches_half_split() {
        use crate::slm::gpu_program::soft;
        use crate::slm::registry::{self, ensure_mm_initialized_for_tests, load_slm, reset_for_tests};
        let mut buf = alloc::vec![0u8; registry::PROGRAM_FIXTURE_MAX_BYTES];
        let n = registry::build_llama_program_test_fixture(&mut buf).unwrap();
        for (half_split, want) in [(false, OUTCHECK_PASS_IDENTICAL), (true, OUTCHECK_FAIL)] {
            soft::reset_knobs();
            soft::knobs().force_rope_half_split = half_split;
            ensure_mm_initialized_for_tests();
            reset_for_tests();
            let model = load_slm(b"prog", &buf[..n]).unwrap() as u32;
            let mut r = OutputCheckReport::default();
            output_check_run(model, &mut r).unwrap();
            assert_eq!(r.verdict, want, "half_split {half_split}: gpu {:?} cpu {:?}", r.gpu, r.cpu);
        }
        soft::reset_knobs();
        reset_for_tests();
    }

    #[test]
    fn top2_picks_largest_and_margin() {
        assert_eq!(top2(&[0.0, 3.0, 2.5, -1.0]), (1, 0.5));
        assert_eq!(top2(&[4.0, 1.0, 1.0]), (0, 3.0));
        let (p, m) = top2(&[1.0, 1.0]);
        assert_eq!((p, m), (0, 0.0)); // a tie keeps the first index
    }

    #[test]
    fn identical_sequences_pass() {
        let a = [1u32, 2, 3];
        assert_eq!(judge(&a, &a, &[5.0, 5.0, 5.0]).0, OUTCHECK_PASS_IDENTICAL);
        assert_eq!(judge(&a, &a, &[5.0, 5.0, 5.0]).1, -1);
    }

    #[test]
    fn near_tie_divergence_passes_with_k_and_margin() {
        let (v, k, m) = judge(&[1, 2, 9], &[1, 2, 3], &[5.0, 5.0, 0.15]);
        assert_eq!((v, k), (OUTCHECK_PASS_NEAR_TIE, 2));
        assert_eq!(m, 0.15);
    }

    #[test]
    fn wide_margin_divergence_fails() {
        let (v, k, _) = judge(&[7, 2, 3], &[1, 2, 3], &[0.2, 0.0, 0.0]);
        assert_eq!((v, k), (OUTCHECK_FAIL, 0)); // 0.2 is not under the threshold
    }

    #[test]
    fn threshold_is_twice_the_golden_tolerance() {
        assert_eq!(OUTCHECK_NEAR_TIE, 0.2);
    }
}
