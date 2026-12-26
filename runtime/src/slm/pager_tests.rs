//! Tests of the weight pager. The fixtures are smaller than one 2 MB block, so
//! the size of a file block is a parameter here ([`BLOCK`]); a pool block is
//! 2 MB as always and only partly used.

extern crate std;

use alloc::string::String;
use alloc::vec;
use alloc::vec::Vec;
use core::sync::atomic::{AtomicBool, AtomicI64, AtomicUsize, Ordering};
use std::cell::RefCell;

use super::*;
use crate::inference::quant::quant_row_bytes;
use crate::mm::eviction::registry::{hold_lock_for_kill_test, make_policy_by_name};
use crate::slm::access_trace::{self as trace, AccessRecord, KIND_WEIGHT};
use crate::slm::decoder::tests::TEST_WALL_CLOCK_STEP_NS;
use crate::slm::forward::{forward_one, ForwardScratch};
use crate::slm::registry::{
    build_llama_program_test_fixture, build_program_test_fixture, load_slm, unload_slm, with_loaded_slm,
    with_loaded_slm_mut, PROGRAM_FIXTURE_MAX_BYTES,
};
use crate::slm::sampler::Sampler;
use crate::slm::session::{self, OpenPath, Session};
use crate::test_ffi_stubs::fake_task;

pub(super) static BLOCK: AtomicUsize = AtomicUsize::new(BLOCK_SIZE);

const TINY: &[u8] = include_bytes!("../../../scripts/fixtures/slm/tiny_qwen2.gguf");
const TOKENS: [u32; 4] = [1, 40, 77, 3];

// ---- the SD card -----------------------------------------------------------

std::thread_local! {
    /// The file mapped for each slot. Reads are on the test's own thread.
    static SD_FILES: RefCell<Vec<Vec<u8>>> = const { RefCell::new(Vec::new()) };
}
/// Reads that succeed before one fails; negative for no failure.
static SD_GOOD_READS: AtomicI64 = AtomicI64::new(-1);
static SD_BAD_BYTE: AtomicBool = AtomicBool::new(false);

#[no_mangle]
unsafe extern "C" fn slm_pager_sd_read(slot: u32, offset: u64, dst: *mut u8, len: u32) -> i32 {
    if SD_GOOD_READS.load(Ordering::Relaxed) >= 0 && SD_GOOD_READS.fetch_sub(1, Ordering::Relaxed) == 0 {
        return -1;
    }
    // SAFETY: the pager's `dst` has `len` bytes.
    let to = unsafe { core::slice::from_raw_parts_mut(dst, len as usize) };
    SD_FILES.with_borrow(|files| {
        to.copy_from_slice(&files[slot as usize][offset as usize..offset as usize + len as usize]);
    });
    if SD_BAD_BYTE.load(Ordering::Relaxed) {
        to[len as usize / 2] ^= 1;
    }
    0
}

// ---- set-up ----------------------------------------------------------------

/// Models in the registry, and everything put back at the end.
struct Lab;

impl Lab {
    fn new(models: &[Vec<u8>]) -> Self {
        Self::restore();
        registry::ensure_mm_initialized_for_tests();
        for m in models {
            load_slm(b"m", m).expect("load");
        }
        SD_FILES.set(models.to_vec());
        Lab
    }

    fn restore() {
        // Blocks a test allocated itself would keep `off` from resizing.
        model_mem::free_all_blocks_for_tests();
        let _ = off();
        session::reset_for_tests();
        registry::reset_for_tests();
        trace::clear();
        eviction::reset_to_default();
        BLOCK.store(BLOCK_SIZE, Ordering::Relaxed);
        SD_GOOD_READS.store(-1, Ordering::Relaxed);
        SD_BAD_BYTE.store(false, Ordering::Relaxed);
        TEST_WALL_CLOCK_STEP_NS.store(0, Ordering::Relaxed);
    }

    /// A pool of `pool` blocks for file blocks of `block` bytes.
    fn on(&self, pool: usize, block: usize) {
        let _ = off();
        BLOCK.store(block, Ordering::Relaxed);
        on(pool * 2, None, false).expect("on");
        assert_eq!(stats().pool_blocks, pool as u64);
    }

    fn on_sd(&self, pool: usize, block: usize) {
        let _ = off();
        BLOCK.store(block, Ordering::Relaxed);
        on(pool * 2, Some(registry::with_slots(|_, s| *s)), false).expect("on");
    }
}

impl Drop for Lab {
    fn drop(&mut self) {
        Self::restore();
    }
}

fn policy(name: &str) {
    eviction::set_eviction_policy_for_pool(PoolType::Weight, make_policy_by_name(name).unwrap());
}

fn qwen() -> Vec<u8> {
    fixture(build_program_test_fixture)
}

fn llama() -> Vec<u8> {
    fixture(build_llama_program_test_fixture)
}

fn fixture(build: fn(&mut [u8]) -> Option<usize>) -> Vec<u8> {
    let mut buf = vec![0u8; PROGRAM_FIXTURE_MAX_BYTES];
    let n = build(&mut buf).unwrap();
    buf.truncate(n);
    buf
}

/// `tiny` with Q8_0 V and Q5_0 output projections, the mix SmolLM2 has: the new
/// tensors are appended to the file, and `retype` points the table at them.
fn mixed() -> (Vec<u8>, Vec<(String, GgmlType, usize)>) {
    let mut file = TINY.to_vec();
    let mut moved = Vec::new();
    let _lab = Lab::new(&[TINY.to_vec()]);
    with_loaded_slm(0, |slm| {
        for t in slm.tensors() {
            let (quant, elem_bytes) = if t.name.ends_with("attn_v.weight") {
                (GgmlType::Q8_0, 32)
            } else if t.name.ends_with("attn_output.weight") {
                (GgmlType::Q5_0, 20)
            } else {
                continue;
            };
            moved.push((t.name.clone(), quant, file.len() - slm.tensor_data_start()));
            let blocks = (t.dims.iter().product::<u64>() / 32) as usize;
            for i in 0..blocks {
                file.extend_from_slice(&crate::slm::gguf::f32_to_f16(0.004).to_le_bytes());
                file.extend((0..elem_bytes).map(|j| (i * 31 + j * 57) as u8));
            }
        }
    });
    assert!(moved.len() >= 2);
    (file, moved)
}

fn retype(slot: usize, moved: &[(String, GgmlType, usize)]) {
    with_loaded_slm_mut(slot, |slm| {
        for (name, quant, offset) in moved {
            let t = LoadedSlm::tensor_info_mut_for_tests(slm, name).unwrap();
            t.ggml_type = quant.0;
            t.offset = *offset as u64;
        }
    });
}

/// One conversation with a model.
struct Chat {
    session: Session,
    scratch: ForwardScratch,
}

impl Chat {
    fn new(slot: usize, threads: u32) -> Self {
        let mut session = Session::open_with(slot as u32, 32, Sampler::Greedy, 0, OpenPath::PerOp).unwrap();
        session.threads = threads;
        let scratch = ForwardScratch::new(
            &session.arch,
            session.max_ctx,
            session.vocab_size as usize,
            session.rope_factors.as_deref(),
        )
        .unwrap();
        Self { session, scratch }
    }

    /// The logits after `token`, as bits.
    fn step(&mut self, token: u32) -> Option<Vec<u32>> {
        let model = self.session.model;
        model.with(|slm| forward_one(&mut self.session, slm, token, &mut self.scratch)).unwrap()?;
        let n = self.session.vocab_size as usize;
        Some(self.scratch.logits[..n].iter().map(|l| l.to_bits()).collect())
    }
}

fn logits(slot: usize, threads: u32) -> Vec<Vec<u32>> {
    let mut chat = Chat::new(slot, threads);
    TOKENS.iter().map(|&t| chat.step(t).expect("forward pass")).collect()
}

/// Run `f` on a forward step's pager state for model `slot`.
fn in_step<R>(slot: usize, f: impl FnOnce(&mut Step) -> R) -> R {
    with_loaded_slm(slot, |slm| f(&mut Step::begin(slm).unwrap().expect("pager on"))).unwrap()
}

fn read_block(slot: usize, block: usize) -> Option<()> {
    in_step(slot, |s| s.block(block).map(|_| ()))
}

// ---- same output -----------------------------------------------------------

#[test]
fn paged_logits_have_the_same_bits() {
    let (mix, moved) = mixed();
    let mut types = Vec::new();
    for (name, file) in [("tiny", TINY.to_vec()), ("qwen", qwen()), ("llama", llama()), ("mixed", mix)] {
        let size = file.len();
        let lab = Lab::new(&[file]);
        if name == "mixed" {
            retype(0, &moved);
        }
        with_loaded_slm(0, |s| types.extend(s.tensors().iter().map(|t| t.ggml_type)));
        let resident = logits(0, 1);
        assert!(resident[0] != resident[1] && resident[0].iter().any(|&b| b != resident[0][0]), "{name}: degenerate");
        // 100 bytes: every row of every tensor spans blocks, some more than two.
        for (block, pool) in
            [(100, 2), (4096, 2), (4096, 5), (50_001, 2), (65_536, 3), (65_536, 64), (BLOCK_SIZE, 2)]
        {
            // Spawning the threads of each small op is most of the test's time.
            let threads: &[u32] = if block == 50_001 { &[1, 3] } else { &[1] };
            for &threads in threads {
                lab.on(pool, block);
                let ((paged, split), what) = (
                    crate::inference::par::with_small_chunks_for_test(|| logits(0, threads)),
                    std::format!("{name}, blocks of {block}, pool of {pool}, {threads} threads"),
                );
                assert!(paged == resident, "{what}: other logits");
                assert_eq!(split > 0, threads > 1, "{what}: split {split} ops");
                let s = stats();
                assert_eq!((s.errors, s.verify_fail), (0, 0), "{what}");
                assert_eq!(s.accesses, s.hits + s.faults);
                assert_eq!(s.straddle_rows > 0, block < BLOCK_SIZE, "{what}: {} straddling rows", s.straddle_rows);
                assert_eq!(s.evictions > 0, size.div_ceil(block) > pool, "{what}: {} evictions", s.evictions);
                assert_eq!(s.faults - s.evictions, s.resident, "{what}");
            }
        }
    }
    for t in [GgmlType::Q4_K, GgmlType::Q6_K, GgmlType::Q8_0, GgmlType::Q5_0, GgmlType::F32] {
        assert!(types.contains(&t.0), "no {t:?} tensor was tested");
    }
}

/// Off again, the forward pass reads the loaded model and the pool has its old
/// size.
#[test]
fn off_goes_back_to_the_loaded_model() {
    let lab = Lab::new(&[TINY.to_vec()]);
    let before = (model_mem::weight_pool_stats().total_blocks, model_mem::workspace_pool_stats().total_blocks);
    let resident = logits(0, 1);
    lab.on(2, 65_536);
    logits(0, 1);
    let counted = stats();
    off().unwrap();
    assert!(logits(0, 1) == resident);
    let s = stats();
    assert_eq!((s.on, s.resident, s.accesses), (0, 0, counted.accesses), "counters stay, nothing is added");
    assert_eq!(
        (model_mem::weight_pool_stats().total_blocks, model_mem::workspace_pool_stats().total_blocks),
        before
    );
    assert_eq!(off(), Err("not on"));
    assert_eq!(reset(), Err("not on"));
}

// ---- the trace and the offline replay --------------------------------------

fn recorded(f: impl FnOnce()) -> Vec<AccessRecord> {
    assert!(trace::arm(200_000));
    f();
    trace::stop();
    let (n, dropped) = trace::counts();
    assert_eq!(dropped, 0);
    let mut recs = vec![AccessRecord::default(); n];
    assert_eq!(trace::copy_out(0, &mut recs), n);
    trace::clear();
    recs
}

/// The weight accesses of a trace: blocks of each record in file order, runs
/// in one block as one, KV records ignored. As in slm-trace-to-evt.py.
fn weight_accesses(recs: &[AccessRecord], block: u64) -> Vec<(u8, u64)> {
    let mut out = Vec::new();
    for r in recs.iter().filter(|r| r.kind == KIND_WEIGHT) {
        for b in r.offset / block..=(r.offset + u64::from(r.len) - 1) / block {
            if out.last() != Some(&(r.model, b)) {
                out.push((r.model, b));
            }
        }
    }
    out
}

/// What `policy` does with the accesses in a pool of `size` slots: hits,
/// faults, evictions. Written from the policies' descriptions, not their code.
fn replay(accesses: &[(u8, u64)], size: usize, policy: &str) -> (u64, u64, u64) {
    struct Slot {
        key: (u8, u64),
        last: usize,
        count: u32,
    }
    let mut pool: Vec<Slot> = Vec::new();
    let (mut hits, mut faults, mut evictions) = (0, 0, 0);
    for (now, &key) in accesses.iter().enumerate() {
        if let Some(s) = pool.iter_mut().find(|s| s.key == key) {
            s.last = now;
            s.count += 1;
            hits += 1;
            continue;
        }
        faults += 1;
        let new = Slot { key, last: now, count: 1 };
        if pool.len() < size {
            pool.push(new);
            continue;
        }
        evictions += 1;
        let victim = match policy {
            "lru" => (0..size).min_by_key(|&i| pool[i].last),
            "lfu" => (0..size).min_by_key(|&i| (pool[i].count, pool[i].last)),
            _ => Some(0),
        };
        pool[victim.unwrap()] = new;
    }
    (hits, faults, evictions)
}

#[test]
fn faults_equal_an_offline_replay_of_the_trace() {
    let lab = Lab::new(&[qwen(), TINY.to_vec(), llama()]);
    // Time passes between any two accesses, as on a board.
    TEST_WALL_CLOCK_STEP_NS.store(1000, Ordering::Relaxed);
    const BLOCK: usize = 16 * 1024;
    let mut faults = Vec::new();
    for pool in [7, 30, 60] {
        for name in ["lru", "lfu", "first_candidate"] {
            policy(name);
            lab.on(pool, BLOCK);
            let mut chats: Vec<Chat> = (0..3).map(|m| Chat::new(m, 1)).collect();
            let recs = recorded(|| {
                for turn in [0, 1, 0, 2, 1, 1, 0, 2] {
                    for t in TOKENS {
                        chats[turn].step(t).unwrap();
                    }
                }
            });
            let s = stats();
            let accesses = weight_accesses(&recs, BLOCK as u64);
            assert_eq!(s.accesses, accesses.len() as u64, "{name}, pool of {pool}");
            let want = replay(&accesses, pool, name);
            assert_eq!((s.hits, s.faults, s.evictions), want, "{name}, pool of {pool}");
            assert!(s.evictions > 0 && s.hits > 0, "{name}, pool of {pool}: nothing to compare");
            assert!(s.decide_ns > 0 && s.fill_ns > 0 && s.fill_p50_ns > 0);
            faults.push(s.faults);
        }
    }
    // The comparison can tell the policies apart.
    assert!(faults[3] != faults[4] && faults[4] != faults[5] && faults[3] != faults[5], "{faults:?}");
}

/// Records name their model, KV records too, and the embedding is one row.
#[test]
fn the_trace_names_the_model_and_one_embedding_row() {
    let lab = Lab::new(&[TINY.to_vec(), qwen()]);
    let run = || {
        recorded(|| {
            for slot in [1, 0] {
                Chat::new(slot, 1).step(77).unwrap();
            }
        })
    };
    let resident = run();
    lab.on(4, 65_536);
    let paged = run();
    assert_eq!(resident.len(), paged.len());
    let switch = paged.iter().position(|r| r.model == 0).unwrap();
    for (i, (r, p)) in resident.iter().zip(&paged).enumerate() {
        assert_eq!(p.model, u8::from(i < switch), "record {i}");
        if i == 0 || i == switch {
            let (start, len, row) = with_loaded_slm(usize::from(p.model), |s| {
                let (start, len, quant) = s.tensor_range("token_embd.weight").unwrap();
                (start, len, quant_row_bytes(quant, s.arch().embedding_length as usize).unwrap())
            })
            .unwrap();
            assert_eq!((r.offset, r.len), (start as u64, len as u32));
            assert_eq!((p.offset, p.len), ((start + 77 * row) as u64, row as u32));
        } else {
            assert_eq!(r, p, "record {i}");
        }
    }
    assert!(paged.iter().any(|r| r.kind != KIND_WEIGHT && r.model == 1));
}

/// Recording that starts in the middle of a pass names that pass's model.
#[test]
fn a_trace_started_mid_pass_names_the_model() {
    let _lab = Lab::new(&[TINY.to_vec(), qwen()]);
    for slot in [1, 0] {
        Chat::new(slot, 1).step(77).unwrap(); // not recorded
        let recs = recorded(|| trace::record_weight("rest of the pass", 0, 1));
        assert_eq!(recs.iter().map(|r| usize::from(r.model)).collect::<Vec<_>>(), [slot]);
    }
}

// ---- pins, unload, reuse ---------------------------------------------------

#[test]
fn a_block_being_read_is_not_evicted() {
    let lab = Lab::new(&[TINY.to_vec()]);
    policy("first_candidate");
    lab.on(2, 65_536);
    in_step(0, |s| {
        let held = s.block(0).unwrap(); // slot 0, first_candidate's victim
        for _ in 0..5 {
            model_mem::alloc_weights(BLOCK_SIZE).expect("the other slot");
        }
        // SAFETY: `s` holds the block.
        assert!(unsafe { core::slice::from_raw_parts(held, 65_536) } == &TINY[..65_536]);
        assert_eq!(s.block(0), Some(held));
        // With the other slot pinned too, nothing can go.
        let other = BlockPin::new(model_mem::alloc_weights(BLOCK_SIZE).unwrap()).unwrap();
        assert!(model_mem::alloc_weights(BLOCK_SIZE).is_err());
        drop(other);
    });
}

/// Every block pinned by someone else: the forward pass ends with no logits,
/// and works again later.
#[test]
fn an_all_pinned_pool_fails_the_step() {
    let lab = Lab::new(&[TINY.to_vec()]);
    let resident = logits(0, 1);
    lab.on(2, 65_536);
    let pins: Vec<BlockPin> =
        (0..2).map(|_| BlockPin::new(model_mem::alloc_weights(BLOCK_SIZE).unwrap()).unwrap()).collect();
    let mut chat = Chat::new(0, 1);
    assert_eq!(chat.step(TOKENS[0]), None);
    assert_eq!((stats().errors, stats().faults), (1, 1));
    drop(pins);
    for (t, want) in TOKENS.iter().zip(&resident) {
        assert!(chat.step(*t).as_ref() == Some(want));
    }
}

#[test]
fn unload_drops_the_models_blocks() {
    let lab = Lab::new(&[TINY.to_vec(), qwen()]);
    lab.on(40, 65_536);
    logits(0, 1);
    let first = stats().resident;
    logits(1, 1);
    let both = stats().resident;
    assert!(first > 0 && both > first);
    unload_slm(0).unwrap();
    assert_eq!(stats().resident, both - first);
    // The other model's blocks are still good; a new model in the slot starts
    // with none.
    let faults = stats().faults;
    logits(1, 1);
    assert_eq!(stats().faults, faults);
    assert_eq!(load_slm(b"new", &llama()).unwrap(), 0);
    let paged = logits(0, 1);
    assert!(stats().faults > faults);
    off().unwrap();
    assert!(paged == logits(0, 1));
}

/// #1524: with an 8-bit generation, the handle of the block that was there
/// first validated again after 256 reuses of the slot. The pager sees that the
/// block is gone, by the handle and by the fill's serial number.
#[test]
fn a_block_is_not_found_again_after_256_reuses_of_its_slot() {
    let lab = Lab::new(&[TINY.to_vec()]);
    policy("first_candidate");
    lab.on(2, 65_536);
    read_block(0, 0).unwrap(); // slot 0
    read_block(0, 1).unwrap(); // slot 1, stays
    let first = unsafe { state() }.models[0].blocks[0].handle.unwrap();
    for i in 0..256 {
        read_block(0, 2 + i % 2).unwrap(); // slot 0 each time
    }
    assert!(model_mem::get_ptr(first).is_none(), "the old handle validates again");
    let faults = stats().faults;
    assert_eq!(faults, 258);
    in_step(0, |s| {
        let p = s.block(0).unwrap();
        // SAFETY: `s` holds the block.
        assert!(unsafe { core::slice::from_raw_parts(p, 65_536) } == &TINY[..65_536], "wrong bytes");
    });
    assert_eq!(stats().faults, faults + 1);
}

// ---- the SD card -----------------------------------------------------------

#[test]
fn an_sd_error_fails_the_step_and_leaves_no_block() {
    let lab = Lab::new(&[TINY.to_vec()]);
    let resident = logits(0, 1);
    lab.on_sd(3, 65_536);
    assert!(logits(0, 1) == resident);
    assert_eq!(stats().from_sd, 1);

    for bad_byte in [false, true] {
        lab.on_sd(3, 65_536);
        let mut chat = Chat::new(0, 1);
        assert!(chat.step(TOKENS[0]).as_ref() == Some(&resident[0]));
        // The next pass fails at its third block.
        if bad_byte {
            unsafe { state() }.verify_all = true;
            SD_BAD_BYTE.store(true, Ordering::Relaxed);
        } else {
            SD_GOOD_READS.store(2, Ordering::Relaxed);
        }
        let at = chat.session.kv.len;
        assert_eq!(chat.step(TOKENS[1]), None);
        assert_eq!(chat.session.kv.len, at, "the failed token is not in the cache");
        assert_eq!(stats().errors, 1);
        assert_eq!(stats().verify_fail, u64::from(bad_byte));
        // The block that failed is not resident, so nothing reads it.
        let st = unsafe { state() };
        let mapped = st.models[0].blocks.iter().filter(|e| paged::pin(e.handle.unwrap_or(ModelHandle::null()), e.serial, false).is_ok());
        assert_eq!(mapped.count() as u64, stats().resident);
        assert_eq!(stats().resident, 2);

        SD_BAD_BYTE.store(false, Ordering::Relaxed);
        SD_GOOD_READS.store(-1, Ordering::Relaxed);
        for i in 1..TOKENS.len() {
            assert!(chat.step(TOKENS[i]).as_ref() == Some(&resident[i]), "token {i} after the error");
        }
    }
}

/// One SD read of a prompt fails and the later ones work, for each read in
/// turn. The prompt ends there: no token comes from a context with a hole, and
/// the cache holds what was fed, once.
#[test]
fn a_passing_sd_error_ends_the_prompt() {
    use crate::slm::decoder::{run_prompt, DecodeConfig, PromptMode};
    use crate::slm::session::StopReason;
    std::thread_local!(static SEEN: RefCell<Vec<u32>> = const { RefCell::new(Vec::new()) });
    let cfg = DecodeConfig { max_new_tokens: 4, mode: PromptMode::Raw, ..DecodeConfig::default() };
    let prompt = |good_reads: i64| {
        SEEN.take();
        SD_GOOD_READS.store(good_reads, Ordering::Relaxed);
        let mut s = Session::open_with(0, 32, Sampler::Greedy, 0, OpenPath::PerOp).unwrap();
        let end = run_prompt(&mut s, "The cat, and then: x = 42;", &cfg, |id, _| {
            SEEN.with_borrow_mut(|v| v.push(id));
            true
        })
        .unwrap();
        SD_GOOD_READS.store(-1, Ordering::Relaxed);
        (SEEN.take(), end, s.kv.len, s.pending_token)
    };

    let lab = Lab::new(&[TINY.to_vec()]);
    let (good, end, ..) = prompt(-1);
    assert!(good.len() == 4 && end.prefill_tokens > 3, "{good:?} {end:?}");
    lab.on_sd(2, 65_536);
    assert_eq!(prompt(-1).0, good);
    let reads = stats().faults as i64;
    let (mut in_prefill, mut in_decode) = (0, 0);
    for n in 0..reads {
        reset().unwrap();
        let (seen, end, fed, pending) = prompt(n);
        assert_eq!(end.stop_reason, StopReason::NoLogits, "read {n}");
        assert_eq!(stats().errors, 1, "read {n}: went on after the error");
        assert_eq!(seen, good[..seen.len()], "read {n}");
        if seen.is_empty() {
            in_prefill += 1;
            assert_eq!(fed, end.prefill_tokens as usize, "read {n}");
        } else {
            in_decode += 1;
            assert_eq!(fed, end.prefill_tokens as usize + seen.len() - 1, "read {n}");
            assert_eq!(pending, seen.last().copied(), "read {n}");
        }
    }
    assert!(in_prefill > 10 && in_decode > 10, "{in_prefill} {in_decode}");
}

/// A session whose GPU program failed goes on on the CPU, with a scratch made
/// at that moment (#1744). The pager is refused before that and allowed after
/// it. The next prompt then gives the tokens it gives without the pager, and a
/// read that fails ends it.
#[test]
fn a_session_that_left_the_gpu_can_page() {
    use crate::slm::decoder::{run_prompt, DecodeConfig, PromptMode};
    use crate::slm::gpu_program::soft;
    use crate::slm::session::{ForwardPath, GpuMode, StopReason};
    std::thread_local!(static SEEN: RefCell<Vec<u32>> = const { RefCell::new(Vec::new()) });
    let cfg = DecodeConfig { max_new_tokens: 4, mode: PromptMode::Raw, ..DecodeConfig::default() };
    let prompt = |sid: usize| {
        SEEN.take();
        let mut s = session::checkout(sid).ok().unwrap();
        let end = run_prompt(&mut s, "hello", &cfg, |id, _| {
            SEEN.with_borrow_mut(|v| v.push(id));
            true
        })
        .unwrap();
        (SEEN.take(), end, s.kv.len)
    };
    let lab = Lab::new(&[qwen()]);
    let left_the_gpu = || {
        soft::reset_knobs();
        let mut s = Session::open_with(0, 64, Sampler::Greedy, 0, OpenPath::Deferred).unwrap();
        s.choose_path(GpuMode::On).unwrap();
        let sid = session::insert(s).unwrap();
        assert!(on(8, None, false).is_err(), "the session is on the GPU");
        // The prompt is one run, so this one is in the decode.
        soft::knobs().fail_run = Some((2, -1));
        let (seen, ..) = prompt(sid);
        assert_eq!(seen.len(), 4);
        assert_eq!(session::snapshot(sid).unwrap().path, ForwardPath::Cpu);
        sid
    };

    let resident = prompt(left_the_gpu());
    assert!(!resident.0.is_empty());

    let sid = left_the_gpu();
    lab.on(2, 65_536);
    let paged = prompt(sid);
    assert!(stats().faults > 0, "the prompt paged");
    assert_eq!((paged.0, paged.2), (resident.0, resident.2));
    off().unwrap();

    // What the cache holds then: `a_passing_sd_error_ends_the_prompt`.
    let sid = left_the_gpu();
    lab.on_sd(2, 65_536);
    SD_GOOD_READS.store(1, Ordering::Relaxed);
    let (seen, end, _) = prompt(sid);
    assert_eq!((seen.len(), end.stop_reason), (0, StopReason::NoLogits));
    assert_eq!(stats().errors, 1, "went on after the error");
    soft::reset_knobs();
}

/// The first fill of each block is compared, later ones only with verify-all.
#[test]
fn verify_counts() {
    let lab = Lab::new(&[TINY.to_vec()]);
    lab.on_sd(2, 65_536);
    logits(0, 1);
    let s = stats();
    assert!(s.faults > s.verified && s.verified as usize <= TINY.len().div_ceil(65_536));
    // Whole blocks, except the last one of the file.
    let missing = 65_536 - TINY.len() as u64 % 65_536;
    assert_eq!((s.faults * 65_536 - s.fill_bytes) % missing, 0);
    off().unwrap();
    BLOCK.store(65_536, Ordering::Relaxed);
    on(4, None, true).unwrap();
    logits(0, 1);
    assert_eq!(stats().verified, stats().faults);
}

#[test]
fn a_model_loaded_later_has_no_sd_file() {
    let lab = Lab::new(&[TINY.to_vec()]);
    lab.on_sd(3, 65_536);
    load_slm(b"late", &qwen()).unwrap();
    assert_eq!(Chat::new(1, 1).step(1), None);
    assert!(Chat::new(0, 1).step(1).is_some());
    // From RAM it just works.
    lab.on(3, 65_536);
    assert!(Chat::new(1, 1).step(1).is_some());
    // A mapping made for another load of the slot is refused.
    off().unwrap();
    assert!(on(8, Some([1, 1, 1, 1]), false).is_err());
    assert!(!active());
}

// ---- on, reset and what is refused -----------------------------------------

#[test]
fn reset_starts_cold() {
    let lab = Lab::new(&[TINY.to_vec()]);
    lab.on(5, 65_536);
    logits(0, 1);
    let s = stats();
    reset().unwrap();
    let zero = PagerStats { on: 1, pool_blocks: 5, ..PagerStats::default() };
    assert_eq!(std::format!("{:?}", stats()), std::format!("{zero:?}"));
    logits(0, 1);
    let again = stats();
    assert_eq!((again.hits, again.faults, again.verified), (s.hits, s.faults, s.verified));
}

#[test]
fn what_would_mix_with_the_pager_is_refused() {
    let lab = Lab::new(&[qwen()]);
    for mb in [0, 2, 5] {
        assert!(on(mb, None, false).is_err());
    }
    // A pool larger than any can be leaves the old one, without giving its
    // pages back in between.
    let before = model_mem::weight_pool_stats().total_blocks;
    let freed = crate::test_ffi_stubs::free_page_calls();
    assert_eq!(on(4096, None, false), Err("no pool can be that large"));
    assert_eq!(model_mem::weight_pool_stats().total_blocks, before);
    assert_eq!(crate::test_ffi_stubs::free_page_calls(), freed);

    lab.on(2, 65_536);
    assert_eq!(on(8, None, false), Err("already on"));
    assert_eq!(crate::rust_model_mem_reinit(64, 8), -1);
    let mut out = core::mem::MaybeUninit::uninit();
    // SAFETY: valid pointers.
    assert_eq!(unsafe { crate::rust_eviction_e2e_trace(0, 16, 8, 2, 0, core::ptr::null(), out.as_mut_ptr()) }, -5);
    assert_eq!(crate::rust_eviction_e2e_check(), -5);
    // SAFETY: as above.
    assert_eq!(unsafe { crate::rust_model_load(b"m\0".as_ptr(), b"onnx".as_ptr(), 4) }, -1);
    assert_eq!(stats().pool_blocks, 2, "the pool is still the pager's");

    // No GPU program, and a running prompt keeps the pager as it is.
    let sid = session::insert(Session::open_with(0, 32, Sampler::Greedy, 0, OpenPath::PerOp).unwrap()).unwrap();
    session::with_session(sid, |s| {
        assert!(s.choose_path(session::GpuMode::On).is_err());
        assert!(s.choose_path(session::GpuMode::Auto).is_ok());
        assert_eq!(s.path, session::ForwardPath::Cpu);
    });
    let lease = session::checkout(sid).ok().unwrap();
    assert_eq!(off(), Err("a prompt is running"));
    assert_eq!(reset(), Err("a prompt is running"));
    drop(lease);

    // #1868: neither `off` nor `on` takes a block away from another holder,
    // and paging goes on after the refusal.
    let other = model_mem::alloc_weights(BLOCK_SIZE).unwrap();
    assert_eq!(off(), Err(POOLS_IN_USE));
    assert!(active() && model_mem::get_ptr(other).is_some());
    model_mem::free(other).unwrap();
    logits(0, 1);
    assert_eq!(off(), Ok(()));
    let other = model_mem::alloc_weights(BLOCK_SIZE).unwrap();
    assert_eq!(on(4, None, false), Err(POOLS_IN_USE));
    assert!(!active() && model_mem::get_ptr(other).is_some());
    assert_eq!(model_mem::weight_pool_stats().total_blocks, before);
    model_mem::free(other).unwrap();
}

// ---- a killed prompt -------------------------------------------------------

/// A task killed while it reads a block and while the policy decides leaves a
/// pin and two locks. The next prompt gets them back.
#[test]
fn a_killed_prompt_leaves_nothing_pinned() {
    let lab = Lab::new(&[TINY.to_vec()]);
    let resident = logits(0, 1);
    policy("lfu");
    lab.on(2, 65_536);
    let me = fake_task::token();
    fake_task::become_task(0x1534_0001);
    let mut step = Step::begin(registry::hold_lock_for_kill_test(0)).unwrap().unwrap();
    step.block(0).unwrap();
    hold_lock_for_kill_test();
    core::mem::forget(step);
    fake_task::become_task(me);
    fake_task::kill(0x1534_0001);

    assert!(logits(0, 1) == resident);
    assert_eq!(eviction::get_eviction_policy_name(), "LFU");
    // With the pin still there, the pool would have one block for everything
    // and block 0 could never go.
    let pins: Vec<BlockPin> =
        (0..2).map(|_| BlockPin::new(model_mem::alloc_weights(BLOCK_SIZE).unwrap()).unwrap()).collect();
    assert_eq!(pins.len(), 2);
}

// ---- percentiles -----------------------------------------------------------

#[test]
fn fill_time_buckets_are_within_a_32nd() {
    for ns in (0..5000).chain([1 << 20, 123_456_789, 250_000_000, u64::MAX]) {
        let mid = bucket_ns(bucket(ns));
        assert!(mid.abs_diff(ns) <= ns / 32 + 1, "{ns} -> {mid}");
    }
}
