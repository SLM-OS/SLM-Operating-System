//! Out of memory on the way from `slm launch` to the first token (#1698):
//! every allocation whose size follows the context, the vocabulary or the
//! model's dimensions fails in turn, and each time the caller gets an error,
//! nothing leaks, and the next session works. An allocation that can't
//! report failure aborts the whole test binary, as it halts the kernel.

extern crate std;

use alloc::vec::Vec;
use core::ops::RangeInclusive;

use super::gpu_program::soft;
use super::registry::{self, ensure_mm_initialized_for_tests, load_slm};
use super::sampler::tests::counting::{live_bytes, with_heap_full};
use super::session::{self, ForwardPath, StopReason};
use super::telemetry::Telemetry;

/// K and V are then 96 KiB each and the RoPE table 192 KiB, sizes nothing
/// else on the path has.
const CTX: usize = 384;
const HEAD_DIM: usize = 128;
const GREEDY: u32 = 0;
const TOP_K_TOP_P: u32 = 4;
const GPU_AUTO: u32 = 0;
const GPU_CPU: u32 = 1;
const GPU_ON: u32 = 2;

fn load() -> u32 {
    soft::reset_knobs();
    ensure_mm_initialized_for_tests();
    session::reset_for_tests();
    registry::reset_for_tests();
    let mut buf = alloc::vec![0u8; registry::PROGRAM_FIXTURE_MAX_BYTES];
    let n = registry::build_program_test_fixture(&mut buf).unwrap();
    load_slm(b"oom", &buf[..n]).unwrap() as u32
}

fn unload() {
    session::reset_for_tests();
    registry::reset_for_tests();
    soft::reset_knobs();
}

/// Heap bytes this thread holds, without the test double that logs every
/// clock boost.
fn held() -> isize {
    crate::test_ffi_stubs::fake_boost::clear();
    live_bytes()
}

fn open(model: u32, sampler: u32) -> i32 {
    crate::rust_slm_session_open(model, CTX as u32, sampler, 0.7, 40, 0.9, 7)
}

struct Got {
    n: usize,
    ids: [u32; 16],
}

unsafe extern "C" fn collect(user: *mut core::ffi::c_void, id: u32, _b: *const u8, _n: usize) -> i32 {
    // SAFETY: `user` is the `Got` of `prompt`, which outlives the call.
    let got = unsafe { &mut *user.cast::<Got>() };
    got.ids[got.n] = id;
    got.n += 1;
    1
}

/// `slm prompt --raw --max 4 <text>`: the return code and the tokens.
fn prompt_with(sid: i32, text: &[u8]) -> (i32, Got) {
    let mut got = Got { n: 0, ids: [0; 16] };
    // SAFETY: text and got outlive the call.
    let rc = unsafe {
        crate::rust_slm_prompt_ex(
            sid as u32,
            text.as_ptr(),
            text.len(),
            crate::SLM_PROMPT_RAW,
            4,
            collect,
            None,
            core::ptr::from_mut(&mut got).cast(),
        )
    };
    (rc, got)
}

fn prompt(sid: i32) -> (i32, Got) {
    prompt_with(sid, b"hello")
}

fn tokens(sid: i32) -> Vec<u32> {
    let (rc, got) = prompt(sid);
    assert_eq!(rc, 0);
    got.ids[..got.n].to_vec()
}

fn close(sid: i32) {
    assert_eq!(crate::rust_slm_session_close(sid as u32), 0);
}

/// A session's K or V, in bytes.
fn kv_bytes(model: u32) -> usize {
    let i = registry::get_info(model as usize).unwrap();
    assert_eq!(i.head_dim as usize, HEAD_DIM);
    i.block_count as usize * CTX * i.head_count_kv as usize * HEAD_DIM * 2
}

/// The issue: the cache doesn't fit, `rust_slm_session_open` says -1, and
/// the session table is as it was. Also with K allocated and V failing.
#[test]
fn open_without_room_for_the_kv_cache_is_an_error() {
    let model = load();
    let kv = kv_bytes(model);
    for nth in 0..2 {
        let live = held();
        let (failed, sid) = with_heap_full(kv..=kv, nth, || open(model, GREEDY));
        assert_eq!((failed > 0, sid), (true, -1), "allocation {nth}");
        assert_eq!(session::count(), 0);
        assert_eq!(held(), live, "leaked after allocation {nth}");
        // A session that fits opens and works.
        let sid = open(model, GREEDY);
        assert_eq!(sid, 0, "the slot is free");
        assert_eq!(tokens(sid).len(), 4);
        close(sid);
    }
    unload();
}

/// Open, `--gpu cpu` and the first prompt, with the heap full from the nth
/// allocation in `sizes` on, for every n. Returns how many there were.
fn fail_each_allocation(sizes: RangeInclusive<usize>) -> usize {
    let model = load();
    let sid = open(model, TOP_K_TOP_P);
    assert_eq!(crate::rust_slm_session_configure(sid as u32, GPU_CPU, 1), 0);
    let want = tokens(sid);
    close(sid);
    let mut nth = 0;
    loop {
        let live = held();
        let (failed, (sid, rc, got)) = with_heap_full(sizes.clone(), nth, || {
            let sid = open(model, TOP_K_TOP_P);
            if sid < 0 {
                return (sid, 0, Got { n: 0, ids: [0; 16] });
            }
            assert_eq!(crate::rust_slm_session_configure(sid as u32, GPU_CPU, 1), 0);
            let (rc, got) = prompt(sid);
            (sid, rc, got)
        });
        if failed == 0 {
            assert_eq!((rc, &got.ids[..got.n]), (0, &want[..]));
            close(sid);
            break;
        }
        assert_eq!(got.n, 0, "allocation {nth}: no token from a prompt without memory");
        if sid >= 0 {
            assert_eq!(rc, -1, "allocation {nth}");
            let s = session::snapshot(sid as usize).unwrap();
            assert_eq!((s.busy, s.kv_len, s.state), (false, 0, session::SessionState::Open));
            // The same session runs once there is memory.
            assert_eq!(tokens(sid), want, "allocation {nth}");
            close(sid);
        }
        assert_eq!(session::count(), 0);
        assert_eq!(held(), live, "leaked after allocation {nth}");
        nth += 1;
    }
    unload();
    nth
}

/// 256 bytes is the fixture's K or V row in FP16, the smallest buffer sized
/// by the model. The telemetry block (fixed size) is the one exception.
#[test]
fn every_sized_allocation_up_to_the_first_token_can_fail() {
    let telemetry = core::mem::size_of::<Telemetry>() + 2 * core::mem::size_of::<usize>();
    let small = fail_each_allocation(256..=telemetry - 1);
    let large = fail_each_allocation(telemetry + 1..=usize::MAX);
    // K, V, the RoPE table and the attention scratch; then the rows, the
    // two logit buffers and the sampler's four.
    assert!(large >= 4, "{large} large allocations");
    assert!(small >= 18, "{small} small allocations");
}

/// No memory for the RoPE table a GPU program is built from: `auto` runs on
/// the CPU, `on` is refused, and neither goes on with an empty table.
#[test]
fn program_without_room_for_its_rope_table() {
    let model = load();
    let rope = CTX * HEAD_DIM * 4;
    let sid = open(model, GREEDY);
    let conf = |mode| crate::rust_slm_session_configure(sid as u32, mode, 1);
    let (failed, rc) = with_heap_full(rope..=rope, 0, || conf(GPU_ON));
    assert_eq!((failed > 0, rc), (true, crate::SLM_ERR_GPU_PROGRAM));
    let (failed, rc) = with_heap_full(rope..=rope, 0, || conf(GPU_AUTO));
    assert_eq!((failed > 0, rc), (true, 0));
    let s = session::snapshot(sid as usize).unwrap();
    assert_eq!((s.path, s.gpu_note), (ForwardPath::Cpu, Some("out of memory for the RoPE table")));
    assert_eq!(conf(GPU_ON), 0);
    assert_eq!(session::snapshot(sid as usize).unwrap().path, ForwardPath::Program);
    close(sid);
    unload();
}

/// Without a GPU the note says that, whatever the heap holds.
#[test]
fn no_gpu_is_the_reason_before_no_memory() {
    let model = load();
    soft::knobs().no_backend = true;
    let sid = open(model, GREEDY);
    let rope = CTX * HEAD_DIM * 4;
    let (failed, rc) =
        with_heap_full(rope..=rope, 0, || crate::rust_slm_session_configure(sid as u32, GPU_AUTO, 1));
    assert_eq!((failed, rc), (0, 0), "no table for a GPU that isn't there");
    let s = session::snapshot(sid as usize).unwrap();
    assert_eq!(s.path, ForwardPath::PerOp);
    assert_eq!(s.gpu_note, Some(super::gpu_program::unavailable_reason()));
    close(sid);
    unload();
}

/// A program's record of the tokens it was fed is allocated at build, and
/// failing that there is no program: no step makes it longer.
#[test]
fn program_reserves_its_history() {
    let model = load();
    let bytes = CTX * 4;
    for nth in 0..2 {
        let sid = open(model, GREEDY);
        let live = held();
        let (failed, rc) =
            with_heap_full(bytes..=bytes, nth, || crate::rust_slm_session_configure(sid as u32, GPU_ON, 1));
        assert_eq!((failed, rc), (1, crate::SLM_ERR_GPU_PROGRAM), "allocation {nth}");
        let note = session::snapshot(sid as usize).unwrap().gpu_note;
        assert_eq!(note, Some("out of memory for the token history"));
        assert_eq!(held(), live, "leaked after allocation {nth}");
        close(sid);
    }
    // One token a step, so `runs` gets as many entries as `history`.
    soft::knobs().max_batch = 1;
    let sid = open(model, GREEDY);
    assert_eq!(crate::rust_slm_session_configure(sid as u32, GPU_ON, 1), 0);
    let record = || {
        session::with_session(sid as usize, |s| {
            let p = s.gpu.as_ref().unwrap();
            (p.history.capacity(), p.runs.capacity(), p.history.len(), p.runs.len())
        })
        .unwrap()
    };
    assert_eq!(record(), (CTX, CTX, 0, 0));
    assert_eq!(prompt_with(sid, &[b'x'; CTX - 8]).0, 0);
    let (history, runs, tokens, steps) = record();
    assert_eq!((history, runs), (CTX, CTX));
    assert!(tokens >= CTX - 8 && steps == tokens, "{tokens} tokens, {steps} steps");
    close(sid);
    unload();
}

/// `--gpu cpu` on a session that runs a program needs the CPU's cache back.
/// Without room for it the session keeps the program.
#[test]
fn leaving_the_program_without_room_for_the_kv_cache() {
    let model = load();
    let kv = kv_bytes(model);
    let sid = open(model, GREEDY);
    assert_eq!(crate::rust_slm_session_configure(sid as u32, GPU_ON, 1), 0);
    for nth in 0..2 {
        let live = held();
        let (failed, rc) =
            with_heap_full(kv..=kv, nth, || crate::rust_slm_session_configure(sid as u32, GPU_CPU, 1));
        assert_eq!((failed > 0, rc), (true, -1), "allocation {nth}");
        assert_eq!(held(), live);
        assert_eq!(session::snapshot(sid as usize).unwrap().path, ForwardPath::Program);
    }
    assert_eq!(tokens(sid).len(), 4);
    close(sid);
    unload();
}

/// A GPU step fails and the CPU's cache doesn't fit: in the prefill and in
/// the decode the prompt ends without logits, the conversation is gone, and
/// the next prompt starts a new one on the CPU.
#[test]
fn gpu_failure_without_room_for_the_kv_cache_ends_the_prompt() {
    let model = load();
    let kv = kv_bytes(model);
    let sid = open(model, GREEDY);
    assert_eq!(crate::rust_slm_session_configure(sid as u32, GPU_CPU, 1), 0);
    let want = tokens(sid);
    close(sid);
    // "hello" is five tokens: runs 0 to 2 are the prefill, 3 on the decode.
    for (run, nth) in [(1, 0), (1, 1), (4, 0), (4, 1)] {
        soft::reset_knobs();
        soft::knobs().max_batch = 2;
        let sid = open(model, GREEDY);
        assert_eq!(crate::rust_slm_session_configure(sid as u32, GPU_ON, 1), 0);
        soft::knobs().fail_run = Some((run, -1));
        let (failed, (rc, _)) = with_heap_full(kv..=kv, nth, || prompt(sid));
        assert_eq!((failed > 0, rc), (true, 0), "run {run}, allocation {nth}");
        let s = session::snapshot(sid as usize).unwrap();
        assert_eq!((s.path, s.last_stop_reason), (ForwardPath::Cpu, StopReason::NoLogits));
        assert_eq!((s.kv_len, s.cpu_tokens), (0, 0), "nothing ran without a cache");
        let pending = session::with_session(sid as usize, |s| s.pending_token).unwrap();
        assert_eq!(pending, None, "no reply to go on from");
        // Still no room: an error, and the session stays.
        let (failed, (rc, _)) = with_heap_full(kv..=kv, 0, || prompt(sid));
        assert_eq!((failed > 0, rc), (true, -1));
        assert_eq!(tokens(sid), want, "run {run}: a new conversation");
        close(sid);
    }
    unload();
}

/// #1744: the tokenizer's lookup tables don't fit: the load says there is no
/// memory, not that the file is bad, and the next load works. The size is the
/// token index of the fixture's 256 tokens, 8 bytes each.
#[test]
fn a_model_whose_tokenizer_tables_dont_fit_is_refused() {
    load();
    registry::reset_for_tests();
    let mut buf = alloc::vec![0u8; registry::PROGRAM_FIXTURE_MAX_BYTES];
    let n = registry::build_program_test_fixture(&mut buf).unwrap();
    let live = held();
    let (failed, got) = with_heap_full(2048..=2048, 0, || load_slm(b"oom", &buf[..n]));
    assert!(failed > 0, "no table of that size");
    assert_eq!(got.err(), Some(crate::loader::error::LoadError::AllocFailed));
    assert_eq!(held(), live, "leaked");
    load_slm(b"oom", &buf[..n]).unwrap();
    unload();
}

/// The two buffers of the CPU path's scratch whose sizes nothing else on a GPU
/// session's way through a prompt has: the attention's, made among the
/// first, and the RoPE table, the last.
const SCRATCH_SIZES: [usize; 2] = [CTX * crate::inference::kv_attn::HEADS * 4, CTX * HEAD_DIM * 4];

/// #1744: a prompt on the GPU program doesn't make the CPU path's scratch,
/// which took 7 ms before the first step on a Jetson (Qwen2.5-1.5B).
#[test]
fn a_gpu_prompt_makes_no_cpu_scratch() {
    let model = load();
    let sid = open(model, GREEDY);
    assert_eq!(crate::rust_slm_session_configure(sid as u32, GPU_ON, 1), 0);
    let want = tokens(sid);
    assert_eq!(want.len(), 4);
    for size in SCRATCH_SIZES {
        assert_eq!(crate::rust_slm_session_reset(sid as u32), 0);
        let (failed, (rc, got)) = with_heap_full(size..=size, 0, || prompt(sid));
        assert_eq!((failed, rc), (0, 0), "{size} bytes were asked for");
        assert_eq!(&got.ids[..got.n], want);
    }
    assert_eq!(session::snapshot(sid as usize).unwrap().path, ForwardPath::Program);
    close(sid);
    // The CPU path does make them: the sizes above are the right ones.
    for size in SCRATCH_SIZES {
        let sid = open(model, GREEDY);
        assert_eq!(crate::rust_slm_session_configure(sid as u32, GPU_CPU, 1), 0);
        let (failed, (rc, _)) = with_heap_full(size..=size, 0, || prompt(sid));
        assert_eq!((failed > 0, rc), (true, -1), "{size} bytes");
        close(sid);
    }
    unload();
}

/// A GPU step fails, at the first step, midway in the prompt or in the
/// decode, and the CPU's scratch, made only then, doesn't fit: the prompt
/// ends without logits as it does without room for the KV cache, nothing
/// leaks, and the next prompt starts a new conversation. With room, the
/// CPU goes on and the tokens are its own.
#[test]
fn gpu_failure_without_room_for_the_scratch_ends_the_prompt() {
    let model = load();
    let sid = open(model, GREEDY);
    assert_eq!(crate::rust_slm_session_configure(sid as u32, GPU_CPU, 1), 0);
    let want = tokens(sid);
    let prompt_len = session::snapshot(sid as usize).unwrap().tokens_in;
    close(sid);
    for run in [0, 1, 4] {
        // The prompt goes in steps of two; run 4 is in the decode.
        let fed = (2 * run).min(prompt_len);
        assert_eq!(fed < prompt_len, run < 4, "{prompt_len} tokens");
        let on_gpu = || {
            soft::reset_knobs();
            soft::knobs().max_batch = 2;
            let sid = open(model, GREEDY);
            assert_eq!(crate::rust_slm_session_configure(sid as u32, GPU_ON, 1), 0);
            soft::knobs().fail_run = Some((run, -1));
            sid
        };
        let sid = on_gpu();
        let got = tokens(sid);
        assert_eq!(got.len(), want.len(), "run {run}");
        if run == 0 {
            assert_eq!(got, want, "every token is the CPU's");
        }
        assert_eq!(session::snapshot(sid as usize).unwrap().path, ForwardPath::Cpu);
        close(sid);
        for size in SCRATCH_SIZES {
            let live = held();
            let sid = on_gpu();
            let (failed, (rc, _)) = with_heap_full(size..=size, 0, || prompt(sid));
            assert_eq!((failed > 0, rc), (true, 0), "run {run}, {size} bytes");
            let s = session::snapshot(sid as usize).unwrap();
            assert_eq!((s.path, s.last_stop_reason), (ForwardPath::Cpu, StopReason::NoLogits));
            assert_eq!((s.busy, s.kv_len, s.cpu_tokens), (false, 0, 0), "nothing ran");
            assert_eq!(s.tokens_in, fed, "run {run}: the prompt ends at the failed step");
            let pending = session::with_session(sid as usize, |s| s.pending_token).unwrap();
            assert_eq!(pending, None, "no reply to go on from");
            // Still no room: an error, and the session stays.
            let (failed, (rc, _)) = with_heap_full(size..=size, 0, || prompt(sid));
            assert_eq!((failed > 0, rc), (true, -1));
            assert_eq!(tokens(sid), want, "run {run}: a new conversation");
            close(sid);
            assert_eq!(held(), live, "leaked: run {run}, {size} bytes");
        }
    }
    unload();
}

/// The scratch for more lanes doesn't fit: the attention runs on one lane
/// with the scratch it has, and the tokens are the same.
#[test]
fn no_room_for_the_lanes_scratch_gives_the_same_tokens() {
    let model = load();
    let lanes = 4usize;
    let whole = CTX * crate::inference::kv_attn::HEADS * lanes * 4;
    // Past a quarter of the context, what one lane's scratch gives each of
    // the four.
    let text = [b'x'; CTX / 2];
    let run = |full: bool| {
        let sid = open(model, GREEDY);
        assert_eq!(crate::rust_slm_session_configure(sid as u32, GPU_CPU, lanes as u32), 0);
        let sizes = if full { whole..=usize::MAX } else { usize::MAX..=usize::MAX };
        // The cache and the RoPE table are larger than the scratch.
        let (failed, (rc, got)) = with_heap_full(sizes, usize::from(full), || prompt_with(sid, &text));
        close(sid);
        assert_eq!((failed, rc), (usize::from(full), 0), "asked once a prompt");
        got.ids[..got.n].to_vec()
    };
    assert_eq!(run(true), run(false));
    unload();
}
