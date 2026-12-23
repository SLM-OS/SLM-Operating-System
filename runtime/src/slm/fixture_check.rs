//! Reference-output check of the GPU program on the program fixture
//! (#1336).
//!
//! `build_program_test_fixture` (#1327) is the smallest model a GPU program
//! can be built from. Its weights are seeded and non-zero, so a program that
//! computes the wrong numbers gives different logits. On one boot this runs
//! a fixed prompt and [`FIXTURE_STEPS`] greedy steps four ways:
//!
//! - **CPU path** (`OpenPath::Cpu`). Its picks must equal
//!   [`FIXTURE_CPU_TOKENS`] (pinned on the host, provenance in this
//!   module's tests). Precondition: its top-2 logit gap is at least
//!   [`FIXTURE_MIN_GAP`] at every checked step. Otherwise the fixture is
//!   degenerate (a pick could flip on rounding alone) and the check fails
//!   with `FIXTURE_FAIL_DEGENERATE`; it never passes.
//! - **Naive reference** ([`crate::slm::naive_ref`]): a straight-line FP32
//!   forward over the loaded model's GGUF bytes, with its own GGUF reader,
//!   dequantizers, RoPE and attention. It uses nothing of the GPU
//!   program's plan, arena layout or kernels, nor the CPU path's ops. Its
//!   first-step logits must be within [`FIXTURE_NAIVE_CPU_BOUND`] of the
//!   CPU path's, and its picks must equal the CPU path's.
//! - **GPU program** (`slm launch --gpu on`'s build), only on a boot with a
//!   program backend (Jetson UEFI-direct; elsewhere the arm reports
//!   `NoBackend`, the no-channel state). [`compare_program`]: first-step
//!   logits within [`FIXTURE_LOGIT_TOLERANCE`] of the naive reference, and
//!   the same picks as the naive reference at every step. Second check: the
//!   same picks as the CPU path.
//! - **Per-op path** (`OpenPath::PerOp`): first-step logits within
//!   [`FIXTURE_LOGIT_TOLERANCE`] of the CPU path, and the same picks. On a
//!   UEFI-direct boot RMSNorm and GQA attention run on the operator library
//!   through the v7 inline dispatcher. Elsewhere it is the CPU path and must
//!   match exactly.
//!
//! Tolerances, both existing constants fixed before any fixture logit was
//! measured:
//!
//! - [`FIXTURE_LOGIT_TOLERANCE`] = `GOLDEN_EXACT_TOLERANCE` (0.1), the bound
//!   `slm golden` holds the GPU program to against an exact FP32 reference.
//!   The program keeps activations in FP16; the naive reference keeps them
//!   in FP32.
//! - [`FIXTURE_NAIVE_CPU_BOUND`] = `GOLDEN_LLAMA_TOLERANCE` (1.5). The CPU
//!   path, like llama.cpp, rounds activations to Q8_K before every
//!   quantized matmul. On the tiny golden model that rounding accounts for
//!   up to about 1.43, which is what the constant bounds. The value on this
//!   fixture is printed by `fixture_naive_reference_matches_cpu_path`.
//!
//! [`FIXTURE_MIN_GAP`] (0.2, twice the tolerance): with every program logit
//! within 0.1 of the naive reference, a pick can only differ from the naive
//! one where the top-2 gap is under 0.2. The floor therefore makes a
//! differing pick a real failure, not a near-tie.
//!
//! Seed. `PROGRAM_FIXTURE_SEED` is 0x133a. Of the 16 seeds from 0x1336
//! (`fixture_seed_survey`, ignored test), it has the widest CPU top-2 gap
//! (min 1.287) and 7 distinct tokens in its 8 picks.
//!
//! Two fixtures ([`Fixture`]). [`Fixture::Qwen2`] is the qwen2-shaped one
//! above. [`Fixture::Llama`] (#1431) is `build_llama_program_test_fixture`:
//! architecture `llama` (interleaved RoPE pairs), head dim 64, GQA ratio 4,
//! no Q/K/V biases, tied Q6_K head and Llama 3's `rope_freqs`. Same arms,
//! tolerances, gap floor and comparator; its own pinned CPU tokens
//! ([`LLAMA_FIXTURE_CPU_TOKENS`]). Before the #1431 fix the GPU program
//! rotated every head half-split whatever the architecture; on this fixture
//! that moves the first-step logits far outside the tolerance
//! (`llama_fixture_catches_half_split_rope`).
//!
//! The Llama fixture also sets Llama's RMSNorm epsilon, 1e-5 (#1468), and
//! its embedding is small (mean square about 2.5e-5), so the epsilon moves
//! layer 0's attention norm. The CPU path and the program read the epsilon
//! from the file; with them back on the old hard-coded 1e-6 the program's
//! first-step logits are 3.25 from the naive reference and the CPU path is
//! 3.54 from it, failing both bounds (`llama_fixture_catches_hard_coded_eps`).
//!
//! `LLAMA_PROGRAM_FIXTURE_SEED` (0x143a) was picked by
//! `llama_fixture_seed_survey` over the 16 seeds from 0x1431: the widest CPU
//! top-2 gap with picks that are not one repeated token, among the seeds
//! whose soft program also passes `slm outcheck` identical
//! (`outcheck_llama_fixture_passes_and_catches_half_split` runs the same
//! fixture on a longer prompt). Min gap 1.271, 8 distinct tokens in 8
//! picks. The widest overall, 0x1433 (1.434), fails that outcheck at a CPU
//! margin of 0.34: the CPU path's Q8_K activation rounding, which the
//! fixture bounds at 1.5, flips a pick there. Before #1468 the seed was
//! 0x143c, chosen for the larger embedding.

use alloc::format;
use alloc::string::String;
use alloc::vec::Vec;

use crate::slm::backend_stats::{self, HybridOp, Outcome};
use crate::slm::gpu_program::{GOLDEN_EXACT_TOLERANCE, GOLDEN_LLAMA_TOLERANCE};
use crate::slm::output_check::{greedy_program, greedy_session, ProgramError};
use crate::slm::session::OpenPath;

/// Greedy steps compared on each arm.
pub const FIXTURE_STEPS: usize = 8;
/// The prompt, as token ids: the fixture's ids below 128 are the ASCII
/// bytes, so this is "Hi!".
pub const FIXTURE_PROMPT: [u32; 3] = [b'H' as u32, b'i' as u32, b'!' as u32];
/// Max-abs first-step logit bound: GPU program vs the naive reference, and
/// per-op vs the CPU path (module docs).
pub const FIXTURE_LOGIT_TOLERANCE: f32 = GOLDEN_EXACT_TOLERANCE;
/// Max-abs first-step logit bound, naive reference vs the CPU path: the CPU
/// path's Q8_K activation rounding (module docs).
pub const FIXTURE_NAIVE_CPU_BOUND: f32 = GOLDEN_LLAMA_TOLERANCE;
/// Smallest CPU top-2 gap allowed at a checked step (module docs).
pub const FIXTURE_MIN_GAP: f32 = 2.0 * FIXTURE_LOGIT_TOLERANCE;
/// The CPU path's picks for [`FIXTURE_PROMPT`] on the fixture built with
/// `PROGRAM_FIXTURE_SEED`. Generated by `fixture_cpu_reference_is_pinned`
/// (`make runtime-test`, x86-64 host, scalar kernels), which prints them;
/// the kernel suite checks the ARM64 NEON CPU path against the same values.
pub const FIXTURE_CPU_TOKENS: [u32; FIXTURE_STEPS] = [80, 80, 214, 67, 37, 0, 86, 224];
/// The same for [`Fixture::Llama`] (`LLAMA_PROGRAM_FIXTURE_SEED`), generated
/// by `llama_fixture_cpu_reference_is_pinned`.
pub const LLAMA_FIXTURE_CPU_TOKENS: [u32; FIXTURE_STEPS] = [113, 75, 181, 120, 27, 167, 119, 238];

/// Which program fixture `model` is: chooses the pinned CPU tokens.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Fixture {
    /// `build_program_test_fixture` (#1336).
    Qwen2,
    /// `build_llama_program_test_fixture` (#1431).
    Llama,
}

impl Fixture {
    /// `SLM_FIXTURE_QWEN2` (0) or `SLM_FIXTURE_LLAMA` (1) from C.
    pub fn from_u32(v: u32) -> Option<Self> {
        match v {
            0 => Some(Fixture::Qwen2),
            1 => Some(Fixture::Llama),
            _ => None,
        }
    }

    /// The CPU path's pinned picks on this fixture.
    pub fn cpu_tokens(self) -> &'static [u32; FIXTURE_STEPS] {
        match self {
            Fixture::Qwen2 => &FIXTURE_CPU_TOKENS,
            Fixture::Llama => &LLAMA_FIXTURE_CPU_TOKENS,
        }
    }

    fn name(self) -> &'static str {
        match self {
            Fixture::Qwen2 => "qwen2",
            Fixture::Llama => "llama",
        }
    }
}
/// Context for every arm: prompt plus steps, with room to spare.
const FIXTURE_CTX: usize = 32;

/// `program_rc` values.
pub const FIXTURE_PROG_RAN: i32 = 0;
pub const FIXTURE_PROG_NO_BACKEND: i32 = 1;
pub const FIXTURE_PROG_FAILED: i32 = 2;

/// Failure bits in [`FixtureCheckReport::failures`].
pub const FIXTURE_FAIL_CPU_REFERENCE: u32 = 1 << 0;
/// A CPU top-2 gap under [`FIXTURE_MIN_GAP`]: the fixture is degenerate.
pub const FIXTURE_FAIL_DEGENERATE: u32 = 1 << 1;
/// GPU program first-step logits over the tolerance from the naive reference.
pub const FIXTURE_FAIL_PROG_LOGITS: u32 = 1 << 2;
/// GPU program picks differ from the naive reference's.
pub const FIXTURE_FAIL_PROG_TOKENS: u32 = 1 << 3;
pub const FIXTURE_FAIL_PEROP_LOGITS: u32 = 1 << 4;
pub const FIXTURE_FAIL_PEROP_TOKENS: u32 = 1 << 5;
/// GPU program picks differ from the CPU path's.
pub const FIXTURE_FAIL_PROG_CPU_TOKENS: u32 = 1 << 6;
/// Naive reference vs CPU path: logits over [`FIXTURE_NAIVE_CPU_BOUND`] or
/// different picks.
pub const FIXTURE_FAIL_NAIVE_VS_CPU: u32 = 1 << 7;
/// The naive reference could not run.
pub const FIXTURE_FAIL_NAIVE_RUN: u32 = 1 << 8;

/// Mirrored by `SlmFixtureCheckReport` in kernel/include/slm_ffi.h.
#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct FixtureCheckReport {
    /// `FIXTURE_FAIL_*` bits for the arms that ran.
    pub failures: u32,
    /// `FIXTURE_PROG_*`.
    pub program_rc: i32,
    pub tolerance_milli: i32,
    pub min_gap_milli: i32,
    /// Smallest CPU top-2 gap over the checked steps, thousandths.
    pub cpu_min_gap_milli: i32,
    /// GPU program vs the naive reference: max-abs first-step logit
    /// difference in millionths (i32::MAX for a non-finite logit, -1 when
    /// the arm did not run), and its vocab index.
    pub program_max_abs_micro: i32,
    pub program_max_abs_at: u32,
    /// Naive reference vs the CPU path, millionths (-1: did not run), and
    /// its bound in thousandths.
    pub naive_cpu_max_abs_micro: i32,
    pub naive_cpu_bound_milli: i32,
    /// Per-op path vs the CPU path, millionths, and its vocab index.
    pub perop_max_abs_micro: i32,
    pub perop_max_abs_at: u32,
    /// The per-op arm's own RMSNorm and GQA calls, and how many ran on the
    /// GPU (`slm::backend_stats`, reset just before that arm; the CPU arm's
    /// calls are recorded as `path` and are not in these).
    pub perop_rmsnorm_gpu: u32,
    pub perop_rmsnorm_calls: u32,
    pub perop_gqa_gpu: u32,
    pub perop_gqa_calls: u32,
    pub cpu: [u32; FIXTURE_STEPS],
    pub naive: [u32; FIXTURE_STEPS],
    pub program: [u32; FIXTURE_STEPS],
    pub perop: [u32; FIXTURE_STEPS],
    pub cpu_gap_milli: [i32; FIXTURE_STEPS],
}

// The C mirror in kernel/include/slm_ffi.h static-asserts the same size.
const _: () = assert!(core::mem::size_of::<FixtureCheckReport>() == 220);

/// Max-abs difference of two rows and where it is. A non-finite value on
/// either side counts as infinite, and so do rows of different lengths.
pub fn max_abs_diff(a: &[f32], b: &[f32]) -> (f32, usize) {
    if a.len() != b.len() {
        return (f32::INFINITY, a.len().min(b.len()));
    }
    let mut worst = (0.0f32, 0usize);
    for (i, (x, y)) in a.iter().zip(b).enumerate() {
        let d = if x.is_finite() && y.is_finite() { (x - y).abs() } else { f32::INFINITY };
        if d > worst.0 {
            worst = (d, i);
        }
    }
    worst
}

/// The fixture is degenerate when any checked CPU top-2 gap is under
/// [`FIXTURE_MIN_GAP`] (or is not a number).
pub fn fixture_degenerate(gaps: &[f32]) -> bool {
    gaps.iter().any(|g| !(*g >= FIXTURE_MIN_GAP))
}

/// The GPU program's verdict. `FIXTURE_FAIL_PROG_LOGITS` when its
/// first-step logits are more than [`FIXTURE_LOGIT_TOLERANCE`] from the
/// naive reference's (or either row is empty or of another length);
/// `FIXTURE_FAIL_PROG_TOKENS` when any pick differs from the naive
/// reference's; `FIXTURE_FAIL_PROG_CPU_TOKENS` when any differs from the
/// CPU path's. Also returns the max-abs difference and its index.
pub fn compare_program(
    prog_first: &[f32],
    naive_first: &[f32],
    prog: &[u32],
    naive: &[u32],
    cpu: &[u32],
) -> (u32, f32, usize) {
    let mut f = 0u32;
    let (d, at) = max_abs_diff(prog_first, naive_first);
    if prog_first.is_empty() || !(d <= FIXTURE_LOGIT_TOLERANCE) {
        f |= FIXTURE_FAIL_PROG_LOGITS;
    }
    if prog != naive {
        f |= FIXTURE_FAIL_PROG_TOKENS;
    }
    if prog != cpu {
        f |= FIXTURE_FAIL_PROG_CPU_TOKENS;
    }
    (f, d, at)
}

fn scaled(x: f32, by: f32) -> i32 {
    if x.is_finite() && (x * by) < i32::MAX as f32 { (x * by) as i32 } else { i32::MAX }
}

fn list<T: core::fmt::Display>(v: &[T]) -> String {
    let v: Vec<String> = v.iter().map(|t| format!("{t}")).collect();
    v.join(" ")
}

/// Run the four arms on `model`, the program fixture `fixture`. `Err` only
/// when the CPU or per-op arm could not run at all. A GPU program that
/// could not be built or run is reported in `program_rc`; a naive reference
/// that could not run, as `FIXTURE_FAIL_NAIVE_RUN`.
pub fn fixture_check_run(model: u32, fixture: Fixture, rep: &mut FixtureCheckReport) -> Result<(), &'static str> {
    let expected = fixture.cpu_tokens();
    *rep = FixtureCheckReport {
        tolerance_milli: scaled(FIXTURE_LOGIT_TOLERANCE, 1000.0),
        min_gap_milli: scaled(FIXTURE_MIN_GAP, 1000.0),
        naive_cpu_bound_milli: scaled(FIXTURE_NAIVE_CPU_BOUND, 1000.0),
        program_max_abs_micro: -1,
        naive_cpu_max_abs_micro: -1,
        perop_max_abs_micro: -1,
        ..Default::default()
    };

    // CPU path, and the gap precondition.
    let mut gaps = [0.0f32; FIXTURE_STEPS];
    let mut cpu_first = Vec::new();
    greedy_session(model, FIXTURE_CTX, OpenPath::Cpu, &FIXTURE_PROMPT, &mut rep.cpu, &mut gaps, Some(&mut cpu_first))?;
    let mut min_gap = f32::INFINITY;
    for i in 0..FIXTURE_STEPS {
        rep.cpu_gap_milli[i] = scaled(gaps[i], 1000.0);
        min_gap = min_gap.min(gaps[i]);
    }
    rep.cpu_min_gap_milli = scaled(min_gap, 1000.0);
    if rep.cpu != *expected {
        rep.failures |= FIXTURE_FAIL_CPU_REFERENCE;
    }
    if fixture_degenerate(&gaps) {
        rep.failures |= FIXTURE_FAIL_DEGENERATE;
    }

    // Naive reference, over a copy of the loaded model's GGUF bytes (the
    // registry keeps the whole file), taken under the registry lock and
    // run without it.
    let mut naive_first = Vec::new();
    let mut naive_gaps = [0.0f32; FIXTURE_STEPS];
    let gguf = crate::slm::registry::with_loaded_slm(model as usize, |slm| slm.weight_bytes().map(|b| b.to_vec())).flatten();
    let naive = match gguf {
        Some(bytes) => crate::slm::naive_ref::greedy(&bytes, &FIXTURE_PROMPT, &mut rep.naive, &mut naive_gaps, &mut naive_first),
        None => Err("model has no bytes"),
    };
    match naive {
        Ok(()) => {
            let (d, _) = max_abs_diff(&naive_first, &cpu_first);
            rep.naive_cpu_max_abs_micro = scaled(d, 1.0e6);
            if !(d <= FIXTURE_NAIVE_CPU_BOUND) || rep.naive != rep.cpu {
                rep.failures |= FIXTURE_FAIL_NAIVE_VS_CPU;
            }
        }
        Err(why) => {
            rep.failures |= FIXTURE_FAIL_NAIVE_RUN;
            crate::kernel_ffi::print(format!("[fixture-check] naive reference: {why}\n\0").as_bytes());
        }
    }

    // GPU program, against the naive reference (and the CPU path's picks).
    let mut first = Vec::new();
    match greedy_program(model, FIXTURE_CTX, &FIXTURE_PROMPT, &mut rep.program, Some(&mut first)) {
        Ok(_) => {
            rep.program_rc = FIXTURE_PROG_RAN;
            let (f, d, at) = compare_program(&first, &naive_first, &rep.program, &rep.naive, &rep.cpu);
            rep.failures |= f;
            rep.program_max_abs_micro = scaled(d, 1.0e6);
            rep.program_max_abs_at = at as u32;
        }
        Err(ProgramError::NoBackend) => rep.program_rc = FIXTURE_PROG_NO_BACKEND,
        Err(ProgramError::Failed(why)) => {
            rep.program_rc = FIXTURE_PROG_FAILED;
            crate::kernel_ffi::print(format!("[fixture-check] GPU program: {why}\n\0").as_bytes());
        }
    }

    // Per-op path, against the CPU path.
    let mut perop_gaps = [0.0f32; FIXTURE_STEPS];
    backend_stats::reset();
    greedy_session(model, FIXTURE_CTX, OpenPath::PerOp, &FIXTURE_PROMPT, &mut rep.perop, &mut perop_gaps, Some(&mut first))?;
    let calls = |op| Outcome::ALL.iter().map(|&o| backend_stats::count(op, o)).sum::<u64>() as u32;
    rep.perop_rmsnorm_gpu = backend_stats::count(HybridOp::RmsNorm, Outcome::Gpu) as u32;
    rep.perop_rmsnorm_calls = calls(HybridOp::RmsNorm);
    rep.perop_gqa_gpu = backend_stats::count(HybridOp::GqaAttn, Outcome::Gpu) as u32;
    rep.perop_gqa_calls = calls(HybridOp::GqaAttn);
    let (d, at) = max_abs_diff(&first, &cpu_first);
    rep.perop_max_abs_micro = scaled(d, 1.0e6);
    rep.perop_max_abs_at = at as u32;
    if !(d <= FIXTURE_LOGIT_TOLERANCE) {
        rep.failures |= FIXTURE_FAIL_PEROP_LOGITS;
    }
    if rep.perop != rep.cpu {
        rep.failures |= FIXTURE_FAIL_PEROP_TOKENS;
    }

    // After every arm, so nothing prints while a GPU step runs.
    let degenerate = if rep.failures & FIXTURE_FAIL_DEGENERATE != 0 {
        "[fixture-check] FAIL: fixture degenerate (a CPU top-2 gap is under the floor)\n"
    } else {
        ""
    };
    let line = format!(
        "{degenerate}[fixture-check] {} cpu [{}] gaps [{}] milli (floor {}); reference [{}]\n\
         [fixture-check] naive [{}] vs cpu {} micro (bound {} milli)\n\
         [fixture-check] program rc {} [{}] vs naive {} micro at {} (tol {} milli)\n\
         [fixture-check] per-op [{}] max|dlogit| {} micro at {}; failures 0x{:x}\n\0",
        fixture.name(), list(&rep.cpu), list(&rep.cpu_gap_milli), rep.min_gap_milli, list(expected),
        list(&rep.naive), rep.naive_cpu_max_abs_micro, rep.naive_cpu_bound_milli,
        rep.program_rc, list(&rep.program), rep.program_max_abs_micro, rep.program_max_abs_at, rep.tolerance_milli,
        list(&rep.perop), rep.perop_max_abs_micro, rep.perop_max_abs_at, rep.failures,
    );
    crate::kernel_ffi::print(line.as_bytes());
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::slm::gpu_program::soft;
    use crate::slm::registry::{self, ensure_mm_initialized_for_tests, load_slm, reset_for_tests};

    fn fixture_bytes() -> Vec<u8> {
        let mut buf = alloc::vec![0u8; registry::PROGRAM_FIXTURE_MAX_BYTES];
        let n = registry::build_program_test_fixture(&mut buf).unwrap();
        buf.truncate(n);
        buf
    }

    fn load(bytes: &[u8]) -> u32 {
        ensure_mm_initialized_for_tests();
        reset_for_tests();
        load_slm(b"prog", bytes).unwrap() as u32
    }

    fn naive_of(bytes: &[u8]) -> ([u32; FIXTURE_STEPS], [f32; FIXTURE_STEPS], Vec<f32>) {
        let mut picks = [0u32; FIXTURE_STEPS];
        let mut gaps = [0.0f32; FIXTURE_STEPS];
        let mut first = Vec::new();
        crate::slm::naive_ref::greedy(bytes, &FIXTURE_PROMPT, &mut picks, &mut gaps, &mut first).unwrap();
        (picks, gaps, first)
    }

    /// Provenance of [`FIXTURE_CPU_TOKENS`]: the CPU path on the host
    /// (x86-64, scalar kernels). Prints what it computed, so a seed change
    /// shows the new constant. Also: the fixture is not degenerate and the
    /// picks are not all one token.
    #[test]
    fn fixture_cpu_reference_is_pinned() {
        soft::reset_knobs();
        let model = load(&fixture_bytes());
        let mut picks = [0u32; FIXTURE_STEPS];
        let mut gaps = [0.0f32; FIXTURE_STEPS];
        let mut first = Vec::new();
        greedy_session(model, FIXTURE_CTX, OpenPath::Cpu, &FIXTURE_PROMPT, &mut picks, &mut gaps, Some(&mut first)).unwrap();
        let max_logit = first.iter().fold(0.0f32, |m, x| m.max(x.abs()));
        std::println!("fixture CPU picks {picks:?} gaps {gaps:?} max|logit| {max_logit}");
        assert_eq!(picks, FIXTURE_CPU_TOKENS, "regenerate FIXTURE_CPU_TOKENS");
        assert!(!fixture_degenerate(&gaps), "gaps {gaps:?}");
        assert!(picks.iter().any(|&p| p != picks[0]), "a degenerate fixture repeats one token");
        assert!(first.iter().any(|&x| x != 0.0));
        reset_for_tests();
    }

    /// The naive reference against the CPU path on the host: same 8 picks,
    /// first-step logits within the Q8_K bound (`GOLDEN_LLAMA_TOLERANCE`).
    /// Prints the measured difference and the naive reference's gaps.
    #[test]
    fn fixture_naive_reference_matches_cpu_path() {
        soft::reset_knobs();
        let bytes = fixture_bytes();
        let model = load(&bytes);
        let mut picks = [0u32; FIXTURE_STEPS];
        let mut gaps = [0.0f32; FIXTURE_STEPS];
        let mut cpu_first = Vec::new();
        greedy_session(model, FIXTURE_CTX, OpenPath::Cpu, &FIXTURE_PROMPT, &mut picks, &mut gaps, Some(&mut cpu_first)).unwrap();
        let (naive, naive_gaps, naive_first) = naive_of(&bytes);
        let (d, at) = max_abs_diff(&naive_first, &cpu_first);
        std::println!("naive picks {naive:?} gaps {naive_gaps:?}; naive vs cpu max-abs {d} at {at} (bound {FIXTURE_NAIVE_CPU_BOUND})");
        assert_eq!(naive, picks);
        assert_eq!(naive, FIXTURE_CPU_TOKENS);
        assert!(d <= FIXTURE_NAIVE_CPU_BOUND, "naive vs cpu {d}");
        // Not trivially equal: the CPU path rounds activations, this does not.
        assert!(d > 0.0);
        reset_for_tests();
    }

    /// The whole check on the host. The soft backend runs the program's ops
    /// on CPU kernels with FP16 arena storage, so this measures how far a
    /// correct program's FP16 intermediates move the logits from the naive
    /// FP32 reference. Printed, and held to the same tolerance the kernel
    /// suite uses.
    #[test]
    fn fixture_check_passes_on_the_soft_program() {
        soft::reset_knobs();
        let model = load(&fixture_bytes());
        let mut r = FixtureCheckReport::default();
        fixture_check_run(model, Fixture::Qwen2, &mut r).unwrap();
        std::println!(
            "soft program vs naive {} micro at {}, naive vs cpu {} micro, per-op {} micro, cpu gaps {:?} milli",
            r.program_max_abs_micro, r.program_max_abs_at, r.naive_cpu_max_abs_micro, r.perop_max_abs_micro, r.cpu_gap_milli
        );
        assert_eq!(r.program_rc, FIXTURE_PROG_RAN);
        assert_eq!(r.failures, 0, "failures 0x{:x}", r.failures);
        assert_eq!(r.naive, FIXTURE_CPU_TOKENS);
        assert_eq!(r.program, FIXTURE_CPU_TOKENS);
        // Host per-op runs on the CPU kernels: exactly the CPU path.
        assert_eq!(r.perop_max_abs_micro, 0);
        // The per-op counts are the per-op arm's own: 3 prompt + 7 decode
        // forwards, 3 RMSNorms (attn, ffn, output) and 1 GQA each. None on
        // the GPU here, and the CPU arm's calls are not in them.
        assert_eq!((r.perop_rmsnorm_calls, r.perop_gqa_calls), (30, 10));
        assert_eq!((r.perop_rmsnorm_gpu, r.perop_gqa_gpu), (0, 0));
        reset_for_tests();
    }

    /// The check can fail: a corrupted weight (one Q4_K block's scale per
    /// embedding row) moves the CPU reference off the pinned tokens.
    #[test]
    fn fixture_check_fails_on_a_corrupted_weight() {
        soft::reset_knobs();
        let mut buf = fixture_bytes();
        let at = {
            let g = crate::slm::gguf::Gguf::parse(&buf).unwrap();
            let t = g.tensor("token_embd.weight").unwrap();
            g.tensor_data_start() + t.offset as usize
        };
        // Every row's first block: d from 2^-9 to 1.0.
        let row = crate::inference::quant::quant_row_bytes(crate::slm::gguf::GgmlType::Q4_K, 256).unwrap();
        for r in 0..registry::PROGRAM_FIXTURE_VOCAB {
            buf[at + r * row..at + r * row + 2].copy_from_slice(&crate::slm::gguf::f32_to_f16(1.0).to_le_bytes());
        }
        let model = load(&buf);
        let mut r = FixtureCheckReport::default();
        fixture_check_run(model, Fixture::Qwen2, &mut r).unwrap();
        assert_ne!(r.failures & FIXTURE_FAIL_CPU_REFERENCE, 0);
        reset_for_tests();
    }

    /// A degenerate fixture fails as such: with every weight zeroed every
    /// logit is equal, every gap is 0, and the check reports
    /// `FIXTURE_FAIL_DEGENERATE` instead of passing on agreeing picks.
    #[test]
    fn fixture_check_fails_degenerate_on_a_zero_model() {
        soft::reset_knobs();
        let mut buf = fixture_bytes();
        let start = crate::slm::gguf::Gguf::parse(&buf).unwrap().tensor_data_start();
        for b in &mut buf[start..] {
            *b = 0;
        }
        let model = load(&buf);
        let mut r = FixtureCheckReport::default();
        fixture_check_run(model, Fixture::Qwen2, &mut r).unwrap();
        assert_ne!(r.failures & FIXTURE_FAIL_DEGENERATE, 0, "failures 0x{:x}", r.failures);
        assert_eq!(r.cpu_min_gap_milli, 0);
        reset_for_tests();
    }

    /// Comparator self-test, logits: the fixture's own naive first-step
    /// logits as the program's, with one logit off by 0.2 (and, separately,
    /// every logit off by 0.2), must fail; unchanged, must pass.
    #[test]
    fn comparator_fails_on_logits_off_by_0_2() {
        let (naive, _, first) = naive_of(&fixture_bytes());
        let (f, d, _) = compare_program(&first, &first, &naive, &naive, &naive);
        assert_eq!((f, d), (0, 0.0));
        let mut one = first.clone();
        one[17] += 0.2;
        let (f, d, at) = compare_program(&one, &first, &naive, &naive, &naive);
        assert_eq!(f, FIXTURE_FAIL_PROG_LOGITS, "d {d}");
        assert_eq!(at, 17);
        let all: Vec<f32> = first.iter().map(|x| x - 0.2).collect();
        let (f, _, _) = compare_program(&all, &first, &naive, &naive, &naive);
        assert_eq!(f, FIXTURE_FAIL_PROG_LOGITS);
        // Within the tolerance passes.
        let mut near = first.clone();
        near[17] += 0.09;
        assert_eq!(compare_program(&near, &first, &naive, &naive, &naive).0, 0);
        // A missing or short row fails.
        assert_eq!(compare_program(&[], &first, &naive, &naive, &naive).0, FIXTURE_FAIL_PROG_LOGITS);
        assert_eq!(compare_program(&first[1..], &first, &naive, &naive, &naive).0, FIXTURE_FAIL_PROG_LOGITS);
    }

    /// Comparator self-test, tokens: a sequence that differs from the
    /// reference only at step 5 must fail, against the naive reference and
    /// against the CPU path.
    #[test]
    fn comparator_fails_on_tokens_differing_at_step_5() {
        let (naive, _, first) = naive_of(&fixture_bytes());
        let mut prog = naive;
        prog[5] = (prog[5] + 1) % registry::PROGRAM_FIXTURE_VOCAB as u32;
        let (f, _, _) = compare_program(&first, &first, &prog, &naive, &naive);
        assert_eq!(f, FIXTURE_FAIL_PROG_TOKENS | FIXTURE_FAIL_PROG_CPU_TOKENS);
        // Differing from the CPU path alone is caught by the second check.
        let (f, _, _) = compare_program(&first, &first, &naive, &naive, &prog);
        assert_eq!(f, FIXTURE_FAIL_PROG_CPU_TOKENS);
    }

    #[test]
    fn degenerate_gap_floor_is_inclusive() {
        assert!(!fixture_degenerate(&[1.0, 0.2, 3.0]));
        assert!(fixture_degenerate(&[1.0, 0.19, 3.0]));
        assert!(fixture_degenerate(&[1.0, f32::NAN]));
        assert!(!fixture_degenerate(&[]));
    }

    /// How `PROGRAM_FIXTURE_SEED` was picked: for each of 16 seeds from
    /// 0x1336, the CPU picks and min top-2 gap. Run by hand:
    /// `cargo test ... fixture_seed_survey -- --ignored --nocapture`.
    #[test]
    #[ignore]
    fn fixture_seed_survey() {
        for seed in 0x1336u64..0x1336 + 16 {
            soft::reset_knobs();
            ensure_mm_initialized_for_tests();
            reset_for_tests();
            let mut buf = alloc::vec![0u8; registry::PROGRAM_FIXTURE_MAX_BYTES];
            let n = registry::build_program_test_fixture_seeded(seed, &mut buf).unwrap();
            let model = load_slm(b"prog", &buf[..n]).unwrap() as u32;
            let mut r = FixtureCheckReport::default();
            fixture_check_run(model, Fixture::Qwen2, &mut r).unwrap();
            std::println!("seed {seed:#x}: cpu {:?} min gap {} milli", r.cpu, r.cpu_min_gap_milli);
        }
        reset_for_tests();
    }

    fn llama_bytes() -> Vec<u8> {
        let mut buf = alloc::vec![0u8; registry::PROGRAM_FIXTURE_MAX_BYTES];
        let n = registry::build_llama_program_test_fixture(&mut buf).unwrap();
        buf.truncate(n);
        buf
    }

    /// The Llama fixture is what #1431 needs: `llama` arch, head dim 64,
    /// GQA ratio 4, no biases, tied Q6_K head, rope_freqs; and the GPU
    /// program builds from it (on the soft backend here).
    #[test]
    fn llama_fixture_has_the_llama_properties() {
        soft::reset_knobs();
        let bytes = llama_bytes();
        assert!(bytes.len() <= registry::PROGRAM_FIXTURE_MAX_BYTES);
        let g = crate::slm::gguf::Gguf::parse(&bytes).unwrap();
        let a = g.validate_for_inference().unwrap();
        assert_eq!(a.architecture, crate::slm::gguf::ArchKind::Llama);
        assert_eq!((a.head_dim, a.head_count, a.head_count_kv), (64, 4, 1));
        // On a board its attention runs on the head dim 64 HMMA pair (#1488),
        // so the fixture check there covers those kernels.
        assert!(crate::slm::gpu_program::gqa_on_hmma(a.head_count, a.head_count_kv, a.head_dim));
        assert!(g.tensor("blk.0.attn_q.bias").is_none());
        assert!(g.tensor("output.weight").is_none());
        assert_eq!(g.tensor("token_embd.weight").unwrap().ggml_type, crate::slm::gguf::GgmlType::Q6_K);
        let f = g.tensor(registry::ROPE_FREQS_TENSOR).unwrap();
        assert_eq!(f.dims, alloc::vec![32u64]);
        let model = load(&bytes);
        let factors = registry::with_loaded_slm(model as usize, |slm| slm.rope_freq_factors()).unwrap().unwrap().unwrap();
        assert_eq!(factors.len(), 32);
        assert!(factors.iter().all(|&x| (0.1..1.0).contains(&x)));
        reset_for_tests();
    }

    /// Provenance of [`LLAMA_FIXTURE_CPU_TOKENS`], as
    /// `fixture_cpu_reference_is_pinned` for the qwen2 fixture.
    #[test]
    fn llama_fixture_cpu_reference_is_pinned() {
        soft::reset_knobs();
        let model = load(&llama_bytes());
        let mut picks = [0u32; FIXTURE_STEPS];
        let mut gaps = [0.0f32; FIXTURE_STEPS];
        let mut first = Vec::new();
        greedy_session(model, FIXTURE_CTX, OpenPath::Cpu, &FIXTURE_PROMPT, &mut picks, &mut gaps, Some(&mut first)).unwrap();
        let max_logit = first.iter().fold(0.0f32, |m, x| m.max(x.abs()));
        std::println!("llama fixture CPU picks {picks:?} gaps {gaps:?} max|logit| {max_logit}");
        assert_eq!(picks, LLAMA_FIXTURE_CPU_TOKENS, "regenerate LLAMA_FIXTURE_CPU_TOKENS");
        assert!(!fixture_degenerate(&gaps), "gaps {gaps:?}");
        assert!(picks.iter().any(|&p| p != picks[0]), "a degenerate fixture repeats one token");
        reset_for_tests();
    }

    /// The whole check on the Llama fixture, on the soft program.
    #[test]
    fn llama_fixture_check_passes_on_the_soft_program() {
        soft::reset_knobs();
        let model = load(&llama_bytes());
        let mut r = FixtureCheckReport::default();
        fixture_check_run(model, Fixture::Llama, &mut r).unwrap();
        std::println!(
            "llama: soft program vs naive {} micro at {}, naive vs cpu {} micro, per-op {} micro, cpu gaps {:?} milli",
            r.program_max_abs_micro, r.program_max_abs_at, r.naive_cpu_max_abs_micro, r.perop_max_abs_micro, r.cpu_gap_milli
        );
        assert_eq!(r.program_rc, FIXTURE_PROG_RAN);
        assert_eq!(r.failures, 0, "failures 0x{:x}", r.failures);
        assert_eq!(r.naive, LLAMA_FIXTURE_CPU_TOKENS);
        assert_eq!(r.program, LLAMA_FIXTURE_CPU_TOKENS);
        reset_for_tests();
    }

    /// The fixture catches #1431: a GPU program that rotates the Llama
    /// fixture's heads half-split (what the program did before the fix, for
    /// every architecture) fails the check. Here the plan's RoPE flag is
    /// cleared on the soft backend, which then runs `slm_rope`'s pairing.
    #[test]
    fn llama_fixture_catches_half_split_rope() {
        soft::reset_knobs();
        soft::knobs().force_rope_half_split = true;
        let model = load(&llama_bytes());
        let mut r = FixtureCheckReport::default();
        fixture_check_run(model, Fixture::Llama, &mut r).unwrap();
        soft::reset_knobs();
        std::println!("llama, half-split RoPE: program vs naive {} micro, failures 0x{:x}", r.program_max_abs_micro, r.failures);
        assert_eq!(r.program_rc, FIXTURE_PROG_RAN);
        assert_ne!(r.failures & FIXTURE_FAIL_PROG_LOGITS, 0, "failures 0x{:x}", r.failures);
        // The CPU and naive arms are unaffected.
        assert_eq!(r.failures & (FIXTURE_FAIL_CPU_REFERENCE | FIXTURE_FAIL_NAIVE_VS_CPU | FIXTURE_FAIL_DEGENERATE), 0);
        reset_for_tests();
    }

    /// The fixture catches #1468: with the CPU path and the program back on
    /// the hard-coded 1e-6 (`TEST_IGNORE_FILE_RMS_EPS`, the behaviour before
    /// the fix) and the naive reference reading the fixture's 1e-5, the
    /// program's first-step logits leave the 0.1 tolerance and the CPU path
    /// leaves the naive reference's Q8_K bound. With the file's value both
    /// pass (`llama_fixture_check_passes_on_the_soft_program`).
    #[test]
    fn llama_fixture_catches_hard_coded_eps() {
        use core::sync::atomic::Ordering;
        soft::reset_knobs();
        let bytes = llama_bytes();
        // The naive reference reads Llama's value from the fixture.
        assert_eq!(crate::slm::naive_ref::Model::parse(&bytes).unwrap().shape.eps, 1e-5);
        crate::slm::gguf::TEST_IGNORE_FILE_RMS_EPS.store(true, Ordering::Relaxed);
        let model = load(&bytes);
        let eps = registry::with_loaded_slm(model as usize, |slm| slm.arch().rms_norm_eps).unwrap();
        let mut r = FixtureCheckReport::default();
        let rc = fixture_check_run(model, Fixture::Llama, &mut r);
        crate::slm::gguf::TEST_IGNORE_FILE_RMS_EPS.store(false, Ordering::Relaxed);
        rc.unwrap();
        std::println!(
            "llama, eps hard-coded 1e-6: program vs naive {} micro, naive vs cpu {} micro, failures 0x{:x}",
            r.program_max_abs_micro, r.naive_cpu_max_abs_micro, r.failures
        );
        assert_eq!(eps, 1e-6);
        assert_eq!(r.program_rc, FIXTURE_PROG_RAN);
        assert_ne!(r.failures & FIXTURE_FAIL_PROG_LOGITS, 0, "failures 0x{:x}", r.failures);
        assert_ne!(r.failures & FIXTURE_FAIL_NAIVE_VS_CPU, 0, "failures 0x{:x}", r.failures);
        // Far outside, not at the edge.
        assert!(r.program_max_abs_micro > 10 * (FIXTURE_LOGIT_TOLERANCE * 1e6) as i32);
        reset_for_tests();
    }

    /// The fixture catches a path that ignores `rope_freqs`: the naive
    /// reference run over the fixture with the tensor renamed (so it is not
    /// found) differs from the real one by far more than the tolerance.
    #[test]
    fn llama_fixture_catches_ignored_rope_freqs() {
        let bytes = llama_bytes();
        let (_, _, with) = naive_of(&bytes);
        let mut renamed = bytes.clone();
        let at = renamed.windows(17).position(|w| w == b"rope_freqs.weight").unwrap();
        renamed[at] = b'x';
        let (_, _, without) = naive_of(&renamed);
        let (d, _) = max_abs_diff(&with, &without);
        std::println!("llama fixture: naive with vs without rope_freqs max-abs {d}");
        assert!(d > 10.0 * FIXTURE_LOGIT_TOLERANCE, "{d}");
    }

    /// The seed survey for `LLAMA_PROGRAM_FIXTURE_SEED`. Run by hand:
    /// `cargo test ... llama_fixture_seed_survey -- --ignored --nocapture`.
    #[test]
    #[ignore]
    fn llama_fixture_seed_survey() {
        for seed in 0x1431u64..0x1431 + 16 {
            soft::reset_knobs();
            ensure_mm_initialized_for_tests();
            reset_for_tests();
            let mut buf = alloc::vec![0u8; registry::PROGRAM_FIXTURE_MAX_BYTES];
            let n = registry::build_llama_program_test_fixture_seeded(seed, &mut buf).unwrap();
            let model = load_slm(b"prog", &buf[..n]).unwrap() as u32;
            let mut r = FixtureCheckReport::default();
            fixture_check_run(model, Fixture::Llama, &mut r).unwrap();
            let distinct = {
                let mut v = r.cpu.to_vec();
                v.sort_unstable();
                v.dedup();
                v.len()
            };
            std::println!("seed {seed:#x}: cpu {:?} min gap {} milli, {distinct} distinct", r.cpu, r.cpu_min_gap_milli);
        }
        reset_for_tests();
    }

    #[test]
    fn fixture_selector_from_c() {
        assert_eq!(Fixture::from_u32(0), Some(Fixture::Qwen2));
        assert_eq!(Fixture::from_u32(1), Some(Fixture::Llama));
        assert_eq!(Fixture::from_u32(2), None);
        assert_ne!(Fixture::Qwen2.cpu_tokens(), Fixture::Llama.cpu_tokens());
    }

    #[test]
    fn max_abs_diff_reports_worst_and_non_finite() {
        assert_eq!(max_abs_diff(&[0.0, 1.0, 2.0], &[0.0, 1.5, 1.9]), (0.5, 1));
        assert_eq!(max_abs_diff(&[0.0, f32::NAN], &[0.0, 0.0]).0, f32::INFINITY);
        assert_eq!(max_abs_diff(&[0.0], &[0.0, 0.0]).0, f32::INFINITY);
    }

    #[test]
    fn tolerances_are_the_golden_constants() {
        assert_eq!(FIXTURE_LOGIT_TOLERANCE, 0.1);
        assert_eq!(FIXTURE_MIN_GAP, 0.2);
        assert_eq!(FIXTURE_NAIVE_CPU_BOUND, 1.5);
    }
}

/// Run the fixture check from C on `model`, the program fixture `fixture`
/// ([`Fixture::from_u32`]). 0 when it ran (the verdict is in `out`), -1 on
/// a bad argument, -2 when the CPU or per-op arm could not run.
///
/// # Safety
/// `out` must point to a writable [`FixtureCheckReport`].
#[no_mangle]
pub unsafe extern "C" fn rust_slm_fixture_check(model: u32, fixture: u32, out: *mut FixtureCheckReport) -> i32 {
    let Some(fixture) = Fixture::from_u32(fixture) else { return -1 };
    if out.is_null() {
        return -1;
    }
    // SAFETY: the caller's contract.
    let rep = unsafe { &mut *out };
    match fixture_check_run(model, fixture, rep) {
        Ok(()) => 0,
        Err(why) => {
            crate::kernel_ffi::print(format!("[fixture-check] {why}\n\0").as_bytes());
            -2
        }
    }
}
