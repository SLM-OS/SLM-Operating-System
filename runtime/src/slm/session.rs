//! Per-session state for the SLM decoder.
//!
//! M5.2 of the SLM integration plan (see
//! `docs/archive/plans/slm-integration-plan.md` §M5 and
//! `docs/design/slm-integration.md`). A `Session` ties together a loaded
//! GGUF model (looked up in [`crate::slm::registry`]), an FP16 KV cache
//! ([`crate::slm::kv_cache::KvCache`]), and a sampler
//! ([`crate::slm::sampler`]). The session is the unit of conversation
//! state — `prompt()` calls drive the decoder loop, `reset()` clears the
//! KV cache for a fresh conversation, `request_stop()` cooperatively
//! cancels an in-flight prompt, and `close()` releases the slot.
//!
//! A 4-slot fixed table mirrors the registry's pattern from M1.4: bounded
//! to keep the `no_std` runtime predictable, and protected by a
//! `RtLock` (`SESSION_LOCK`) for cross-FFI access from the M7 shell. The guard is only
//! ever held for table bookkeeping: a prompt takes the session out of
//! its slot with [`checkout`], so a decode that runs for minutes doesn't
//! keep `slm stop` or `slm stats` spinning on the lock.
//!
//! `no_std` + `alloc` only.

#![allow(clippy::module_name_repetitions)]

use alloc::boxed::Box;
use alloc::sync::Arc;
use alloc::vec::Vec;
use core::ops::{Deref, DerefMut};
use core::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use crate::kernel_ffi::BoostUse;
use crate::sync::RtLock;

use crate::inference::ops_transformer::{RopePairing, RopeTable};
use crate::slm::{
    gguf::ArchInfo,
    gpu_program::{BuildError, GpuProgram},
    kv_cache::KvCache,
    registry::{self, ModelRef},
    sampler::{Sampler, SamplerState},
    telemetry::Telemetry,
};

// ---------------------------------------------------------------------------
// Public types
// ---------------------------------------------------------------------------

/// Maximum number of concurrent open sessions. Same envelope as the
/// model registry — a session needs a non-trivial KV-cache allocation
/// (≈100 MiB for Qwen2.5-1.5B at 4096 context) so the cap stays small.
pub const SLM_MAX_SESSIONS: usize = 4;

/// Why there is no RoPE table; the `gpu_note` of a session whose GPU
/// program could not be built for it.
pub const NO_ROPE_MEMORY: &str = "out of memory for the RoPE table";

/// Lifecycle state of a [`Session`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SessionState {
    /// Created via [`Session::open`] or freshly [`Session::reset`]'d;
    /// ready for the next prompt.
    Open,
    /// Inside a `prompt()` call. The decoder loop polls
    /// [`Session::stop_flag`] at every yield boundary.
    Decoding,
    /// The stop flag was honoured mid-decode. The stop lands between
    /// forward steps, so every committed KV position is complete and the
    /// next prompt continues the conversation; [`Session::reset`] is
    /// only needed to start a fresh one.
    Stopped,
    /// Slot released; subsequent operations return errors.
    Closed,
    /// The task that held the session was killed without its cleanup
    /// (#1641). Only a [`SessionSnapshot`] has this state: the session
    /// itself is lost, and its slot waits to be closed.
    NeedsReload,
}

/// Where a session's forward steps run. Chosen at `slm launch`
/// ([`Session::choose_path`]) from [`GpuMode`] and what the boot offers.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ForwardPath {
    /// [`GpuProgram`]: the whole step as one GPU command stream.
    Program,
    /// `forward_one`, each op going to the GPU if the tier table says so:
    /// on a UEFI-direct boot RMSNorm and GQA attention go through the
    /// cold-channel operator library. Sessions land here only when asked
    /// for it ([`OpenPath::PerOp`], the golden tests) or when the boot has
    /// no GPU program backend ([`BuildError::NoBackend`]); which backend
    /// each op ran is in `slm::backend_stats` (#1349).
    PerOp,
    /// `forward_one` on this CPU, every op.
    Cpu,
}

impl ForwardPath {
    /// What a prompt on this path raises the clocks as (#1544, #39). On
    /// [`ForwardPath::Program`] the CPU mostly waits for the GPU; a program
    /// that fails mid-prompt finishes on the CPU as the GPU prompt it began
    /// as.
    pub fn boost_use(self) -> BoostUse {
        match self {
            ForwardPath::Program => BoostUse::PromptGpu,
            ForwardPath::PerOp | ForwardPath::Cpu => BoostUse::PromptCpu,
        }
    }
}

/// `SLM_PATH_*`, the FFI form of [`ForwardPath`].
pub const PATH_PROGRAM: u32 = 0;
pub const PATH_PER_OP: u32 = 1;
pub const PATH_CPU: u32 = 2;

impl ForwardPath {
    pub fn code(self) -> u32 {
        match self {
            ForwardPath::Program => PATH_PROGRAM,
            ForwardPath::PerOp => PATH_PER_OP,
            ForwardPath::Cpu => PATH_CPU,
        }
    }
}

/// What `slm launch --gpu` asked for.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum GpuMode {
    /// Use whatever the tier table says, falling back per op to the CPU.
    Auto = 0,
    /// Never dispatch to the GPU for this session.
    Cpu = 1,
    /// Like `Auto`, but `slm launch` refuses when no op has a GPU tier.
    On = 2,
}

impl GpuMode {
    pub fn from_u32(v: u32) -> Option<Self> {
        match v {
            0 => Some(GpuMode::Auto),
            1 => Some(GpuMode::Cpu),
            2 => Some(GpuMode::On),
            _ => None,
        }
    }
}

/// The path a new session starts on (#1362). [`Session::open`] is
/// [`OpenPath::Auto`]; the others are for callers that need one path.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OpenPath {
    /// [`Session::choose_path`] with [`GpuMode::Auto`]: the GPU program
    /// when the boot has a backend for it, [`ForwardPath::PerOp`] when it
    /// has none, [`ForwardPath::Cpu`] when the build fails.
    Auto,
    /// [`ForwardPath::PerOp`], no program built: the golden tests, which
    /// check the per-op path against llama.cpp.
    PerOp,
    /// [`ForwardPath::Cpu`] ([`GpuMode::Cpu`]): the CPU reference of
    /// `slm outcheck` and the program tests.
    Cpu,
    /// No path chosen yet: the session waits on `PerOp` for a
    /// [`Session::choose_path`] before its first prompt. Only for
    /// `rust_slm_session_open`, whose production callers (`slm launch`,
    /// slm-runner) call `rust_slm_session_configure` straight after, so a
    /// `--gpu cpu` launch never builds a program it would drop.
    Deferred,
}

/// `--threads` when the operator didn't give one: `SLM_DEFAULT_THREADS` in
/// `kernel/include/config.h`, per platform.
pub fn default_threads() -> u32 {
    // SAFETY: returns a constant.
    unsafe { crate::kernel_ffi::slm_default_threads() }
}
/// Upper bound on `--threads`. Jetson Orin Nano has six cores.
pub const MAX_THREADS: u32 = 64;

/// Why the last prompt stopped generating. Values are FFI: they mirror
/// `SLM_STOP_*` in `kernel/include/slm_ffi.h`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u32)]
pub enum StopReason {
    /// No prompt has run yet.
    None = 0,
    /// The model sampled an end-of-generation token.
    Eos = 1,
    /// Hit the per-prompt `--max` cap.
    MaxTokens = 2,
    /// `slm stop` or Ctrl-C.
    Stopped = 3,
    /// The token callback asked to stop.
    Callback = 4,
    /// The KV cache has no room left: either the prompt didn't fit
    /// (nothing ran) or generation filled it.
    ContextFull = 5,
    /// The forward pass produced no logits (e.g. a model without the
    /// per-layer weights, or a shape error).
    NoLogits = 6,
    /// Nothing to do: the prompt text was empty.
    EmptyPrompt = 7,
}

/// Per-session decoder state.
///
/// All fields are `pub` to keep the decoder loop in `decoder.rs`
/// straightforward — `Session` is an implementation-detail aggregate
/// rather than an encapsulated type. The 4-slot table below is the
/// real ownership boundary; FFI callers never see the struct directly.
pub struct Session {
    /// The load of the model this session was opened on. Everything cached
    /// below comes from it, so the session reaches weights and tokenizer
    /// only through [`ModelRef::with`], which refuses any other model in the
    /// slot (#1159). An idle session without a GPU program doesn't keep the
    /// model loaded.
    pub model: ModelRef,
    /// Cached architecture metadata — copied from the registry on
    /// [`Session::open`] so the decoder doesn't have to re-acquire the
    /// registry lock per token.
    pub arch: ArchInfo,
    /// Vocab size from the registry (cached for the same reason).
    pub vocab_size: u32,
    /// The model's RoPE frequency factors (Llama 3's `rope_freqs.weight`),
    /// cached at open like `arch`; every RoPE table this session builds
    /// passes them (#1431). `None` for models without them.
    pub rope_factors: Option<Vec<f32>>,
    /// Caller-supplied context ceiling (capped at `arch.context_length`).
    pub max_ctx: usize,
    /// Per-session KV cache.
    pub kv: KvCache,
    /// Sampler configuration (immutable for the session's life).
    pub sampler_cfg: Sampler,
    /// Sampler PRNG state (mutated on every token).
    pub sampler_state: SamplerState,
    /// Lifecycle state — see [`SessionState`].
    pub state: SessionState,
    /// Cooperative-cancel flag. The decoder loop checks it between
    /// forward steps. It's shared with the slot table so `rust_slm_stop`
    /// can set it while this session is checked out for a prompt.
    pub stop_flag: Arc<AtomicBool>,
    /// What `slm stats` reads, shared with the slot table for the same reason.
    pub telemetry: Arc<Telemetry>,
    /// What `--gpu` asked for. See [`GpuMode`].
    pub gpu_mode: GpuMode,
    /// Where forward steps run now.
    pub path: ForwardPath,
    /// The program behind [`ForwardPath::Program`].
    pub gpu: Option<Box<GpuProgram>>,
    /// Why the session isn't (or stopped being) on the program.
    pub gpu_note: Option<&'static str>,
    /// Tokens the program has run for this session, kept after a fallback.
    pub gpu_tokens: u64,
    /// Tokens `forward_one` has run.
    pub cpu_tokens: u64,
    /// GPU time over [`Self::gpu_tokens`], for `slm gpu`.
    pub gpu_us_per_token: u64,
    /// What `--threads` asked for: the CPUs `forward_one` asks for each step
    /// ([`crate::inference::par`]). The GPU program does not use it.
    pub threads: u32,
    /// Why the last prompt stopped.
    pub last_stop_reason: StopReason,
    /// The last sampled token when a prompt ended without feeding it to
    /// the model and it wasn't an end-of-generation token. The next chat
    /// turn feeds it so the KV cache holds the reply as displayed.
    pub pending_token: Option<u32>,
    /// Number of prompts processed since the last [`Session::reset`]
    /// or open.
    pub prompts_completed: u32,
    /// Cumulative input tokens (prefill) across all prompts.
    pub tokens_in: u32,
    /// Cumulative output tokens (decoded) across all prompts.
    pub tokens_out: u32,
    /// Last prompt's time-to-first-token in nanoseconds.
    pub last_ttft_ns: u64,
    /// Last prompt's total decode duration in nanoseconds.
    pub last_decode_ns: u64,
    /// Set by [`insert`], unique across every session ever opened, so a
    /// holder of a session id can tell its session from a later one that
    /// got the same slot. 0 until inserted.
    pub open_seq: u64,
}

impl Session {
    /// Open a new session over `model_handle` on [`OpenPath::Auto`]: the
    /// path `slm launch` picks by default (#1362).
    ///
    /// Returns `None` if:
    /// - `model_handle` doesn't index a loaded model
    /// - `max_ctx` is 0 or KV-cache allocation fails (dimension overflow
    ///   or a full heap, per [`KvCache::new`])
    pub fn open(
        model_handle: u32,
        max_ctx: usize,
        sampler_cfg: Sampler,
        seed: u64,
    ) -> Option<Self> {
        Self::open_with(model_handle, max_ctx, sampler_cfg, seed, OpenPath::Auto)
    }

    /// [`Self::open`] on the path `how` asks for. `None` as for `open`, or
    /// when `how` is `Auto` and the model went away before the build.
    pub fn open_with(
        model_handle: u32,
        max_ctx: usize,
        sampler_cfg: Sampler,
        seed: u64,
        how: OpenPath,
    ) -> Option<Self> {
        let mut s = Self::open_unconfigured(model_handle, max_ctx, sampler_cfg, seed)?;
        match how {
            OpenPath::PerOp | OpenPath::Deferred => {}
            // Neither returns Err except for a model that is no longer
            // loaded (Auto never refuses; Cpu never builds).
            OpenPath::Auto => s.choose_path(GpuMode::Auto).ok()?,
            OpenPath::Cpu => s.choose_path(GpuMode::Cpu).ok()?,
        }
        Some(s)
    }

    /// The session before any path is chosen: on `PerOp`, no program.
    fn open_unconfigured(
        model_handle: u32,
        max_ctx: usize,
        sampler_cfg: Sampler,
        seed: u64,
    ) -> Option<Self> {
        let model = ModelRef::of(model_handle)?;
        let (info, rope_factors) =
            model.with(|slm| (registry::slm_info_to_c(slm), slm.rope_freq_factors()))?;
        // Checked at load; Err only if the weights went away.
        let rope_factors = rope_factors.ok()?;
        // Cap context at the model's trained limit. A caller-supplied
        // ceiling above `context_length` would just waste memory and
        // produce garbage past the trained range.
        let trained = info.context_length as usize;
        if max_ctx == 0 || trained == 0 {
            return None;
        }
        let max_ctx = if max_ctx > trained { trained } else { max_ctx };

        let kv = KvCache::new(
            info.block_count as usize,
            max_ctx,
            info.head_count_kv as usize,
            info.head_dim as usize,
        )?;

        // Reconstruct an `ArchInfo` from the C-layout snapshot. The
        // registry stores the original `ArchInfo`, but `slm_info_to_c`
        // returns a flattened `SlmModelInfoC` — we only need the few
        // fields the decoder reads.
        let arch = ArchInfo {
            architecture: arch_kind_from_bytes(&info.architecture),
            block_count: info.block_count,
            embedding_length: info.embedding_length,
            head_count: info.head_count,
            head_count_kv: info.head_count_kv,
            head_dim: info.head_dim,
            feed_forward_length: info.feed_forward_length,
            context_length: info.context_length,
            rope_freq_base: info.rope_freq_base,
            rms_norm_eps: info.rms_norm_eps,
            rms_norm_eps_from_file: info.rms_norm_eps_from_file != 0,
        };

        Some(Self {
            model,
            arch,
            vocab_size: info.vocab_size,
            rope_factors,
            max_ctx,
            kv,
            sampler_cfg,
            sampler_state: SamplerState::new(seed),
            state: SessionState::Open,
            stop_flag: Arc::new(AtomicBool::new(false)),
            telemetry: {
                let t = Telemetry::new(info.block_count, max_ctx as u32);
                t.set_path(PATH_PER_OP);
                Arc::new(t)
            },
            gpu_mode: GpuMode::Auto,
            path: ForwardPath::PerOp,
            gpu: None,
            gpu_note: None,
            gpu_tokens: 0,
            cpu_tokens: 0,
            gpu_us_per_token: 0,
            threads: default_threads(),
            last_stop_reason: StopReason::None,
            pending_token: None,
            prompts_completed: 0,
            tokens_in: 0,
            tokens_out: 0,
            last_ttft_ns: 0,
            last_decode_ns: 0,
            open_seq: 0,
        })
    }

    /// Reset KV cache and counters for a fresh conversation, keeping
    /// the loaded model and sampler config. Transitions any state
    /// other than [`SessionState::Closed`] back to [`SessionState::Open`].
    ///
    /// Runs under the session table lock with IRQs masked (`slm reset`,
    /// #1104), so it must not allocate or free: field stores,
    /// `KvCache::clear` (sets `len`) and `Vec<u32>::clear`.
    pub fn reset(&mut self) {
        self.kv.clear();
        if let Some(p) = self.gpu.as_mut() {
            p.forget_history();
        }
        self.stop_flag.store(false, Ordering::Release);
        self.pending_token = None;
        self.last_stop_reason = StopReason::None;
        self.prompts_completed = 0;
        self.tokens_in = 0;
        self.tokens_out = 0;
        self.last_ttft_ns = 0;
        self.last_decode_ns = 0;
        self.telemetry.reset();
        if self.state != SessionState::Closed {
            self.state = SessionState::Open;
        }
    }

    /// Apply `--gpu`: build the program if the mode wants one. `Err` is for
    /// `--gpu on` with no program, or `--gpu cpu` with no memory for the
    /// cache a program had replaced, and leaves the session as it was.
    pub fn choose_path(&mut self, mode: GpuMode) -> Result<(), &'static str> {
        let r = self.choose_path_inner(mode);
        self.telemetry.set_path(self.path.code());
        let facts = self.gpu.as_ref().map(|p| p.plan_facts());
        self.telemetry.set_plan(facts.as_ref(), self.arch.block_count);
        r
    }

    fn choose_path_inner(&mut self, mode: GpuMode) -> Result<(), &'static str> {
        if mode == GpuMode::Cpu {
            // Program's KV cache goes with it, so a session with history
            // starts over: `slm launch` configures before any prompt.
            // Without memory for the CPU's cache it keeps the program.
            if self.gpu.is_some() {
                self.kv.ensure_storage().ok_or("out of memory for the KV cache")?;
                self.gpu = None;
                self.kv.clear();
            }
            self.gpu_note = None;
            self.gpu_mode = mode;
            self.path = ForwardPath::Cpu;
            return Ok(());
        }
        // A program in place stays: the kernel is the same either way.
        if self.gpu.is_some() {
            self.gpu_mode = mode;
            return Ok(());
        }
        #[cfg(feature = "weight_pager")]
        if crate::slm::pager::active() {
            const WHY: &str = "the weight pager is on, and pages for the CPU only";
            self.gpu_note = Some(WHY);
            if mode == GpuMode::On {
                return Err(WHY);
            }
            self.gpu_mode = mode;
            self.path = ForwardPath::Cpu;
            return Ok(());
        }
        // The program starts with an empty cache; a session with history
        // keeps what it has.
        if self.kv.len != 0 {
            const WHY: &str = "session already holds positions";
            self.gpu_note = Some(WHY);
            if mode == GpuMode::On {
                return Err(WHY);
            }
            self.gpu_mode = mode;
            self.path = ForwardPath::Cpu;
            return Ok(());
        }
        match self.build_program() {
            Some(Ok(p)) => {
                self.kv.release_storage();
                self.gpu = Some(p);
                self.gpu_note = None;
                self.path = ForwardPath::Program;
                self.gpu_mode = mode;
                Ok(())
            }
            Some(Err(e)) => {
                let (why, path) = match e {
                    BuildError::NoBackend => {
                        (crate::slm::gpu_program::unavailable_reason(), ForwardPath::PerOp)
                    }
                    BuildError::Failed(w) => (w, ForwardPath::Cpu),
                };
                if mode == GpuMode::On {
                    self.gpu_note = Some(why);
                    return Err(why);
                }
                self.gpu_note = Some(why);
                self.gpu_mode = mode;
                self.path = path;
                Ok(())
            }
            None => Err("model not loaded"),
        }
    }

    /// A new GPU program for this session's model and context, empty: what
    /// `--gpu auto|on` builds, and what the decoder builds again after the
    /// channel recovered from a step timeout (#1171). `None` when the model
    /// is no longer loaded. Takes no lock but the registry's, briefly.
    pub fn build_program(&self) -> Option<Result<Box<GpuProgram>, BuildError>> {
        let vocab = self.vocab_size;
        let ctx = self.max_ctx;
        let head_dim = self.arch.head_dim as usize;
        // Read and pin the model under the registry lock, build without it:
        // the build may wait for another session's GPU step (#475 W-B). First,
        // since it also says whether there is a GPU to build a table for.
        let prep = self.model.with(|slm| GpuProgram::prepare(slm, vocab))?;
        Some(prep.and_then(|input| {
            let rope = RopeTable::with_factors(
                head_dim,
                ctx,
                self.arch.rope_freq_base,
                RopePairing::for_arch(self.arch.architecture),
                self.rope_factors.as_deref(),
            )
            .ok_or(BuildError::Failed(NO_ROPE_MEMORY))?;
            GpuProgram::build_prepared(input, ctx, &rope.cos_sin)
        }))
    }

    /// Request cooperative cancellation. The decoder loop notices before
    /// its next forward step and transitions to
    /// [`SessionState::Stopped`].
    pub fn request_stop(&self) {
        self.stop_flag.store(true, Ordering::Release);
    }

    /// Whether [`Self::request_stop`] has fired and not been honoured.
    pub fn stop_requested(&self) -> bool {
        self.stop_flag.load(Ordering::Acquire)
    }

    fn snapshot(&self) -> SessionSnapshot {
        SessionSnapshot {
            model: self.model,
            gpu_mode: self.gpu_mode,
            path: self.path,
            gpu_note: self.gpu_note,
            gpu_tokens: self.gpu_tokens,
            cpu_tokens: self.cpu_tokens,
            gpu_us_per_token: self.gpu_us_per_token,
            launches: self.gpu.as_ref().map_or(0, |p| p.launches),
            barriers: self.gpu.as_ref().map_or(0, |p| p.barriers),
            arena_bytes: self.gpu.as_ref().map_or(0, |p| p.data_bytes),
            max_batch: self.gpu.as_ref().map_or(0, |p| p.max_batch),
            weights_big: self.gpu.as_ref().is_some_and(|p| p.weights_big),
            threads: self.threads,
            max_ctx: self.max_ctx,
            kv_len: self.kv.len,
            state: self.state,
            busy: false,
            prompts_completed: self.prompts_completed,
            tokens_in: self.tokens_in,
            tokens_out: self.tokens_out,
            last_ttft_ns: self.last_ttft_ns,
            last_decode_ns: self.last_decode_ns,
            last_stop_reason: self.last_stop_reason,
            open_seq: self.open_seq,
        }
    }

    /// Mark the session closed. The slot table will free the slot
    /// shortly afterward; calling `close` directly on the struct is
    /// the FFI-safe way to record intent.
    pub fn close(&mut self) {
        self.state = SessionState::Closed;
    }
}

/// Resolve the raw architecture bytes back to an [`ArchKind`]. The
/// registry stores `b"qwen2"` / `b"llama"` null-padded; we just match
/// the prefix.
fn arch_kind_from_bytes(bytes: &[u8]) -> crate::slm::gguf::ArchKind {
    use crate::slm::gguf::ArchKind;
    if bytes.starts_with(b"qwen2") {
        ArchKind::Qwen2
    } else {
        // Default to LLaMA for any other tag — `validate_for_inference`
        // already rejected unknown architectures at load time, so the
        // only string the registry can hold besides "qwen2" is "llama".
        ArchKind::Llama
    }
}

// ---------------------------------------------------------------------------
// Session table — 4-slot fixed array protected by a spinlock.
//
// The FFI layer takes a `session_id` (= slot index). The lock covers
// table bookkeeping only and is never held across a decode: `checkout`
// moves the session out of its slot and leaves a `Leased` record behind
// so the other verbs can still answer while a prompt runs. The table is
// private; only the public functions below cross the module boundary.
// ---------------------------------------------------------------------------

/// Copy of a session's externally visible state.
#[derive(Debug, Clone, Copy)]
pub struct SessionSnapshot {
    pub model: ModelRef,
    pub gpu_mode: GpuMode,
    pub path: ForwardPath,
    pub gpu_note: Option<&'static str>,
    pub gpu_tokens: u64,
    pub cpu_tokens: u64,
    pub gpu_us_per_token: u64,
    pub launches: u32,
    pub barriers: u32,
    pub arena_bytes: u64,
    pub max_batch: u32,
    pub weights_big: bool,
    pub threads: u32,
    pub max_ctx: usize,
    pub kv_len: usize,
    pub state: SessionState,
    /// A prompt is in flight. The counters are then as of its start.
    pub busy: bool,
    pub prompts_completed: u32,
    pub tokens_in: u32,
    pub tokens_out: u32,
    pub last_ttft_ns: u64,
    pub last_decode_ns: u64,
    pub last_stop_reason: StopReason,
    pub open_seq: u64,
}

/// Why a slot operation couldn't run.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SlotError {
    /// Out of range, or nothing is open there.
    Empty,
    /// A prompt holds the session.
    Busy,
    /// The session was lost with a killed task (#1641): close the slot
    /// ([`discard_lost_seq`]) and open a new one.
    NeedsReload,
}

/// Slot record for a session that's out on a [`SessionLease`].
struct Leased {
    /// The task that has it (`kill_defer_task_token`), for
    /// [`recover_killed`].
    holder: u64,
    stop: Arc<AtomicBool>,
    telemetry: Arc<Telemetry>,
    snapshot: SessionSnapshot,
}

enum Slot {
    Empty,
    Ready(Session),
    Leased(Leased),
    /// The lease's holder was killed and never gave the session back. The
    /// record stays, so the slot still answers for the session it was.
    Lost(Leased),
}

const EMPTY_SLOT: Slot = Slot::Empty;

/// Whether `slot` holds the session opened as `seq`, or any session for
/// `seq == 0`. The slm-runner passes the [`Session::open_seq`] it saw at
/// open, so a session a shell closed and reopened in the same slot is not
/// taken for its own. Checked under the table lock together with the use,
/// which closes the window #475 W8's check-then-use left (#1171).
fn slot_is(slot: &Slot, seq: u64) -> bool {
    seq == 0
        || match slot {
            Slot::Ready(s) => s.open_seq == seq,
            Slot::Leased(l) | Slot::Lost(l) => l.snapshot.open_seq == seq,
            Slot::Empty => false,
        }
}

/// IRQ-saving, `RtLock::lock_irqsave` (#1104): `rust_slm_session_busy`
/// and `rust_slm_stop` must work with IRQs masked (the #1093 rule that
/// `test_runner_parks_without_a_lock` pins), so a holder must not be
/// preemptible. Every section only moves sessions in or out of their
/// slots, copies a snapshot, bumps an `Arc` count or runs a
/// [`Session::reset`] (stores and `Vec<u32>::clear`): nothing is freed or
/// allocated under it (displaced values are dropped after the guard).
static SESSION_LOCK: RtLock = RtLock::new("slm::session");
/// Next [`Session::open_seq`]. Starts at 1: 0 means "no session".
static NEXT_OPEN_SEQ: AtomicU64 = AtomicU64::new(1);
static mut SESSIONS: [Slot; SLM_MAX_SESSIONS] = [EMPTY_SLOT; SLM_MAX_SESSIONS];

/// Insert a freshly-opened session into the first free slot.
///
/// Returns the slot index or `None` if every slot is occupied. The
/// caller usually calls [`Session::open`] first and hands the result
/// here.
pub fn insert(mut session: Session) -> Option<usize> {
    // On a full table `session` is dropped on return, after the guard:
    // parameters drop after the function's locals.
    let _g = SESSION_LOCK.lock_irqsave();
    // SAFETY: lock held — exclusive access to SESSIONS.
    let slots = unsafe { &mut *core::ptr::addr_of_mut!(SESSIONS) };
    for (i, slot) in slots.iter_mut().enumerate() {
        if matches!(slot, Slot::Empty) {
            session.open_seq = NEXT_OPEN_SEQ.fetch_add(1, Ordering::Relaxed);
            *slot = Slot::Ready(session);
            return Some(i);
        }
    }
    None
}

/// Free the slot at `index` and return the session, so the caller can
/// run any extra teardown.
pub fn remove(index: usize) -> Result<Session, SlotError> {
    remove_seq(index, 0)
}

/// [`remove`], only if the slot holds the session opened as `seq` (0: any).
pub fn remove_seq(index: usize, seq: u64) -> Result<Session, SlotError> {
    if index >= SLM_MAX_SESSIONS {
        return Err(SlotError::Empty);
    }
    let _g = SESSION_LOCK.lock_irqsave();
    // SAFETY: lock held.
    let slots = unsafe { &mut *core::ptr::addr_of_mut!(SESSIONS) };
    if !slot_is(&slots[index], seq) {
        return Err(SlotError::Empty);
    }
    match core::mem::replace(&mut slots[index], Slot::Empty) {
        Slot::Ready(session) => Ok(session),
        Slot::Empty => Err(SlotError::Empty),
        leased @ Slot::Leased(_) => {
            slots[index] = leased;
            Err(SlotError::Busy)
        }
        lost @ Slot::Lost(_) => {
            slots[index] = lost;
            Err(SlotError::NeedsReload)
        }
    }
}

/// Free the slot at `index` if its session was lost with a killed task and
/// is the one opened as `seq` (0: any). Returns whether it did.
pub fn discard_lost_seq(index: usize, seq: u64) -> bool {
    if index >= SLM_MAX_SESSIONS {
        return false;
    }
    let lost = {
        let _g = SESSION_LOCK.lock_irqsave();
        // SAFETY: lock held.
        let slots = unsafe { &mut *core::ptr::addr_of_mut!(SESSIONS) };
        if !matches!(slots[index], Slot::Lost(_)) || !slot_is(&slots[index], seq) {
            return false;
        }
        core::mem::replace(&mut slots[index], Slot::Empty)
    };
    drop(lost); // its Arc clones, released outside the lock
    true
}

/// Mark every session whose holder was killed as lost (#1641). The session
/// was on that task's stack, in an unknown state: it can't be put back, and
/// its memory (KV cache, GPU program) is not freed. Returns the slots marked,
/// one bit each. Takes the table lock only.
pub fn recover_killed() -> u32 {
    let mut marked = 0u32;
    let _g = SESSION_LOCK.lock_irqsave();
    // SAFETY: lock held.
    let slots = unsafe { &mut *core::ptr::addr_of_mut!(SESSIONS) };
    for (i, slot) in slots.iter_mut().enumerate() {
        if !matches!(slot, Slot::Leased(l) if crate::kernel_ffi::task_gone(l.holder)) {
            continue;
        }
        if let Slot::Leased(mut l) = core::mem::replace(slot, Slot::Empty) {
            l.snapshot.busy = false;
            l.snapshot.state = SessionState::NeedsReload;
            // `slm stats` must not show a prompt running for ever.
            l.telemetry.prompt_lost(StopReason::Stopped as u32, l.snapshot.kv_len);
            *slot = Slot::Lost(l);
            marked |= 1 << i;
        }
    }
    marked
}

/// Run a closure against the session at `index` while the table lock
/// is held, with IRQs masked: the closure must be short, must not
/// allocate or free, and must not re-enter the table ([`Session::reset`]
/// qualifies: it only stores and clears `Vec<u32>`s).
/// Fails with [`SlotError::Busy`] while a prompt holds the session.
pub fn try_with_session<R, F>(index: usize, f: F) -> Result<R, SlotError>
where
    F: FnOnce(&mut Session) -> R,
{
    try_with_session_seq(index, 0, f)
}

/// [`try_with_session`], only on the session opened as `seq` (0: any).
pub fn try_with_session_seq<R, F>(index: usize, seq: u64, f: F) -> Result<R, SlotError>
where
    F: FnOnce(&mut Session) -> R,
{
    if index >= SLM_MAX_SESSIONS {
        return Err(SlotError::Empty);
    }
    let _g = SESSION_LOCK.lock_irqsave();
    // SAFETY: lock held — exclusive access to SESSIONS for the
    // duration of `f`.
    let slots = unsafe { &mut *core::ptr::addr_of_mut!(SESSIONS) };
    if !slot_is(&slots[index], seq) {
        return Err(SlotError::Empty);
    }
    match &mut slots[index] {
        Slot::Ready(session) => Ok(f(session)),
        Slot::Empty => Err(SlotError::Empty),
        Slot::Leased(_) => Err(SlotError::Busy),
        Slot::Lost(_) => Err(SlotError::NeedsReload),
    }
}

/// [`try_with_session`] for callers that don't care why it failed.
pub fn with_session<R, F>(index: usize, f: F) -> Option<R>
where
    F: FnOnce(&mut Session) -> R,
{
    try_with_session(index, f).ok()
}

/// Exclusive hold on a session for the length of one prompt, or of another
/// verb that needs the session to itself for long (configure, the GPU
/// profile). Dropping the lease puts the session back in its slot and clears
/// the stop flag, both in one locked section: a stop finds the slot `Leased`
/// and is over with this lease, or finds it `Ready` and sets nothing (#1864).
///
/// Only a prompt polls the flag. A stop during a configure (which may build a
/// GPU program for seconds) has no prompt to end: the build runs on, and the
/// stop does not carry over to the first prompt after it.
pub struct SessionLease {
    index: usize,
    session: Option<Session>,
}

impl Deref for SessionLease {
    type Target = Session;

    fn deref(&self) -> &Session {
        // `session` is only None inside `drop`.
        self.session.as_ref().unwrap_or_else(|| unreachable!())
    }
}

impl DerefMut for SessionLease {
    fn deref_mut(&mut self) -> &mut Session {
        self.session.as_mut().unwrap_or_else(|| unreachable!())
    }
}

impl Drop for SessionLease {
    fn drop(&mut self) {
        if let Some(session) = self.session.take() {
            let leased = {
                let _g = SESSION_LOCK.lock_irqsave();
                // Not before the lock: `request_stop_seq` could set it again
                // while the slot still reads `Leased`, and the next prompt
                // would end at its first step (#1864).
                session.stop_flag.store(false, Ordering::Release);
                // SAFETY: lock held.
                let slots = unsafe { &mut *core::ptr::addr_of_mut!(SESSIONS) };
                core::mem::replace(&mut slots[self.index], Slot::Ready(session))
            };
            drop(leased); // its Arc clones, released outside the lock
        }
    }
}

/// Take the session at `index` out of the table for a prompt.
pub fn checkout(index: usize) -> Result<SessionLease, SlotError> {
    checkout_seq(index, 0)
}

/// [`checkout`], only the session opened as `seq` (0: any).
pub fn checkout_seq(index: usize, seq: u64) -> Result<SessionLease, SlotError> {
    if index >= SLM_MAX_SESSIONS {
        return Err(SlotError::Empty);
    }
    let _g = SESSION_LOCK.lock_irqsave();
    // SAFETY: lock held.
    let slots = unsafe { &mut *core::ptr::addr_of_mut!(SESSIONS) };
    if !slot_is(&slots[index], seq) {
        return Err(SlotError::Empty);
    }
    match core::mem::replace(&mut slots[index], Slot::Empty) {
        Slot::Ready(session) => {
            let mut snapshot = session.snapshot();
            snapshot.busy = true;
            snapshot.state = SessionState::Decoding;
            slots[index] = Slot::Leased(Leased {
                holder: crate::kernel_ffi::task_token(),
                stop: session.stop_flag.clone(),
                telemetry: session.telemetry.clone(),
                snapshot,
            });
            Ok(SessionLease { index, session: Some(session) })
        }
        Slot::Empty => Err(SlotError::Empty),
        leased @ Slot::Leased(_) => {
            slots[index] = leased;
            Err(SlotError::Busy)
        }
        lost @ Slot::Lost(_) => {
            slots[index] = lost;
            Err(SlotError::NeedsReload)
        }
    }
}

/// Ask the prompt running on `index` to stop. Returns whether the session
/// was checked out; stopping an idle one changes nothing, and a stop ends
/// with the lease it found, so a stale stop can't cancel the next prompt.
pub fn request_stop(index: usize) -> Result<bool, SlotError> {
    request_stop_seq(index, 0)
}

/// [`request_stop`], only to the session opened as `seq` (0: any).
pub fn request_stop_seq(index: usize, seq: u64) -> Result<bool, SlotError> {
    if index >= SLM_MAX_SESSIONS {
        return Err(SlotError::Empty);
    }
    let _g = SESSION_LOCK.lock_irqsave();
    // SAFETY: lock held; the flag itself is atomic and the decoder
    // reads it without this lock.
    let slots = unsafe { &*core::ptr::addr_of!(SESSIONS) };
    if !slot_is(&slots[index], seq) {
        return Err(SlotError::Empty);
    }
    match &slots[index] {
        Slot::Leased(leased) => {
            leased.stop.store(true, Ordering::Release);
            Ok(true)
        }
        Slot::Ready(_) | Slot::Lost(_) => Ok(false),
        Slot::Empty => Err(SlotError::Empty),
    }
}

/// Copy out a session's state. Works while a prompt runs: the counters
/// are then the ones from the prompt's start and `busy` is set.
pub fn snapshot(index: usize) -> Option<SessionSnapshot> {
    if index >= SLM_MAX_SESSIONS {
        return None;
    }
    let _g = SESSION_LOCK.lock_irqsave();
    // SAFETY: lock held.
    let slots = unsafe { &*core::ptr::addr_of!(SESSIONS) };
    match &slots[index] {
        Slot::Ready(session) => Some(session.snapshot()),
        Slot::Leased(leased) | Slot::Lost(leased) => Some(leased.snapshot),
        Slot::Empty => None,
    }
}

/// A session's telemetry block, running or not. Takes the table lock only for
/// the copy, and the decode doesn't take that lock between prompts' ends, so
/// reading can't hold a forward step up.
pub fn telemetry(index: usize) -> Option<Arc<Telemetry>> {
    if index >= SLM_MAX_SESSIONS {
        return None;
    }
    let _g = SESSION_LOCK.lock_irqsave();
    // SAFETY: lock held.
    let slots = unsafe { &*core::ptr::addr_of!(SESSIONS) };
    match &slots[index] {
        Slot::Ready(session) => Some(session.telemetry.clone()),
        Slot::Leased(leased) | Slot::Lost(leased) => Some(leased.telemetry.clone()),
        Slot::Empty => None,
    }
}

/// The [`Session::open_seq`] of the session at `index`, running or not,
/// or 0 if nothing is open there.
pub fn open_seq(index: usize) -> u64 {
    snapshot(index).map_or(0, |s| s.open_seq)
}

/// `open_seq` for C: the slm-runner checks the session it opened is still
/// the one in its slot before using it or closing it (#475 W8). Takes only
/// the session table lock, never the registry lock.
#[no_mangle]
pub extern "C" fn rust_slm_session_open_seq(session_id: u32) -> u64 {
    open_seq(session_id as usize)
}

/// Whether a session on registry slot `index` is checked out. By slot, not by
/// load: a checked-out session whose model is already gone reports the slot's
/// new model busy for the moment it takes to be refused. `unload_slm` calls
/// this under the registry lock, so nothing here may take that lock.
pub fn model_busy(index: u32) -> bool {
    let _g = SESSION_LOCK.lock_irqsave();
    // SAFETY: lock held.
    let slots = unsafe { &*core::ptr::addr_of!(SESSIONS) };
    slots.iter().any(|slot| {
        matches!(slot, Slot::Leased(leased) if leased.snapshot.model.index() == index)
    })
}

/// Number of currently-open sessions, including any running a prompt.
pub fn count() -> usize {
    let _g = SESSION_LOCK.lock_irqsave();
    // SAFETY: lock held.
    let slots = unsafe { &*core::ptr::addr_of!(SESSIONS) };
    slots.iter().filter(|s| !matches!(s, Slot::Empty)).count()
}

/// Test-only: empty the slot of a prompt whose task was killed. The session
/// itself was on that task's stack and is lost.
#[cfg(feature = "boot_test_hooks")]
pub fn abandon_lease_for_test(index: usize) {
    let leased = {
        let _g = SESSION_LOCK.lock_irqsave();
        // SAFETY: lock held.
        let slots = unsafe { &mut *core::ptr::addr_of_mut!(SESSIONS) };
        match &slots[index] {
            Slot::Leased(_) | Slot::Lost(_) => core::mem::replace(&mut slots[index], Slot::Empty),
            _ => Slot::Empty,
        }
    };
    drop(leased);
}

#[cfg(test)]
pub(crate) fn reset_for_tests() {
    let old: [Slot; SLM_MAX_SESSIONS] = {
        let _g = SESSION_LOCK.lock_irqsave();
        // SAFETY: lock held; cfg(test) only.
        let slots = unsafe { &mut *core::ptr::addr_of_mut!(SESSIONS) };
        core::mem::replace(slots, [EMPTY_SLOT; SLM_MAX_SESSIONS])
    };
    drop(old); // sessions freed outside the lock
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    use crate::loader::error::LoadError;
    use crate::slm::registry::{
        build_qwen_test_fixture, ensure_mm_initialized_for_tests, load_slm,
        reset_for_tests as reset_registry, SLM_MAX_SLOTS,
    };
    use alloc::vec;

    /// Same TestSerial pattern as registry — `cargo test` runs in
    /// parallel, and both the SLM registry and session table are
    /// process-global statics that share state across tests in this
    /// file. Hold this guard for the full test body.
    static TEST_SERIAL: AtomicBool = AtomicBool::new(false);

    struct TestSerialGuard;

    impl TestSerialGuard {
        fn new() -> Self {
            while TEST_SERIAL
                .compare_exchange_weak(false, true, Ordering::Acquire, Ordering::Relaxed)
                .is_err()
            {
                core::hint::spin_loop();
            }
            TestSerialGuard
        }
    }

    impl Drop for TestSerialGuard {
        fn drop(&mut self) {
            TEST_SERIAL.store(false, Ordering::Release);
        }
    }

    fn load_test_model() -> u32 {
        ensure_mm_initialized_for_tests();
        let mut buf = vec![0u8; 8192];
        let n = build_qwen_test_fixture(64, &mut buf).expect("fixture fits");
        buf.truncate(n);
        let idx = load_slm(b"qwen-test", &buf).expect("load_slm");
        idx as u32
    }

    fn make_session() -> Session {
        let handle = load_test_model();
        Session::open(handle, 32, Sampler::Greedy, 0xCAFE).expect("open")
    }

    #[test]
    fn open_returns_session_for_loaded_model() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let s = make_session();
        assert_eq!(s.state, SessionState::Open);
        assert_eq!(s.max_ctx, 32);
        assert_eq!(s.arch.block_count, 28);
        assert_eq!(s.arch.head_count_kv, 2);
        assert_eq!(s.arch.head_dim, 128);
        assert_eq!(s.vocab_size, 64);
        assert_eq!(s.kv.n_layers, 28);
        assert_eq!(s.kv.max_ctx, 32);
        assert_eq!(s.tokens_in, 0);
        assert_eq!(s.tokens_out, 0);
    }

    #[test]
    fn open_returns_none_for_invalid_handle() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        // No model loaded — handle 0 is empty.
        assert!(Session::open(0, 32, Sampler::Greedy, 1).is_none());
    }

    #[test]
    fn open_caps_max_ctx_at_trained_length() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let handle = load_test_model();
        // Qwen fixture context_length = 32_768. Asking for more
        // should clamp to that value.
        let s = Session::open(handle, 100_000, Sampler::Greedy, 1).expect("open");
        assert_eq!(s.max_ctx, 32_768);
    }

    #[test]
    fn reset_clears_kv_and_counters() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let mut s = make_session();
        // Synthesize some progress.
        s.prompts_completed = 3;
        s.tokens_in = 17;
        s.tokens_out = 42;
        s.last_ttft_ns = 1_000_000;
        s.state = SessionState::Stopped;
        s.pending_token = Some(7);
        s.request_stop();
        let zero_kv = vec![0u16; (s.arch.head_count_kv * s.arch.head_dim) as usize];
        s.kv.append(0, &zero_kv, &zero_kv).expect("append");
        s.kv.commit_position().expect("commit");
        assert_eq!(s.kv.len, 1);

        s.reset();
        assert_eq!(s.kv.len, 0);
        assert_eq!(s.prompts_completed, 0);
        assert_eq!(s.tokens_in, 0);
        assert_eq!(s.tokens_out, 0);
        assert_eq!(s.last_ttft_ns, 0);
        assert_eq!(s.state, SessionState::Open);
        assert_eq!(s.pending_token, None);
        assert!(!s.stop_requested());
    }

    #[test]
    fn close_marks_unusable() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let mut s = make_session();
        s.close();
        assert_eq!(s.state, SessionState::Closed);
        // Reset on a closed session should not revive it.
        s.reset();
        assert_eq!(s.state, SessionState::Closed);
    }

    #[test]
    fn request_stop_sets_flag() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let s = make_session();
        assert!(!s.stop_requested());
        s.request_stop();
        assert!(s.stop_requested());
    }

    /// #475 W8: a session that reuses a closed one's slot is told apart by
    /// its open sequence, leased or not.
    #[test]
    fn open_seq_tells_a_reused_slot_apart() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let idx = insert(make_session()).expect("insert");
        let first = rust_slm_session_open_seq(idx as u32);
        assert_ne!(first, 0);
        {
            let _lease = checkout(idx).expect("checkout");
            assert_eq!(open_seq(idx), first, "a running prompt keeps its number");
        }
        remove(idx).expect("remove");
        assert_eq!(open_seq(idx), 0, "an empty slot has none");
        let again = insert(make_session()).expect("insert again");
        assert_eq!(again, idx, "same slot");
        assert_ne!(open_seq(idx), first, "a different session");
        assert_eq!(rust_slm_session_open_seq(99), 0);
    }

    /// #1171 (the race #475 W8 left): the slm-runner checked a session's
    /// open sequence, then used it in a second call, so a shell could close
    /// it and open another in the same slot in between. The `_seq` calls
    /// check and act under one lock: a stale sequence touches nothing.
    #[test]
    fn seq_checked_calls_leave_a_reused_slot_alone() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let idx = insert(make_session()).expect("insert");
        let stale = open_seq(idx);
        remove(idx).expect("remove");
        let again = insert(make_session()).expect("insert again");
        assert_eq!(again, idx, "same slot");
        let now = open_seq(idx);
        assert_ne!(now, stale);

        assert!(matches!(checkout_seq(idx, stale), Err(SlotError::Empty)));
        assert!(matches!(try_with_session_seq(idx, stale, |_| ()), Err(SlotError::Empty)));
        assert!(matches!(request_stop_seq(idx, stale), Err(SlotError::Empty)));
        assert!(matches!(remove_seq(idx, stale), Err(SlotError::Empty)));
        assert_eq!(open_seq(idx), now, "still open");
        {
            let _lease = checkout_seq(idx, now).expect("its own number");
            assert!(matches!(request_stop_seq(idx, stale), Err(SlotError::Empty)));
            assert_eq!(request_stop_seq(idx, now).ok(), Some(true));
        }
        assert!(try_with_session_seq(idx, now, |_| ()).is_ok());
        assert!(try_with_session_seq(idx, 0, |_| ()).is_ok(), "0 means any");
        remove_seq(idx, now).expect("remove its own");
        assert_eq!(open_seq(idx), 0);
    }

    /// #1641: a lease whose holder was killed becomes a slot that refuses
    /// every use with `NeedsReload` until it is closed; a live holder's
    /// lease is left alone.
    #[test]
    fn a_killed_holders_session_needs_a_reload() {
        use crate::test_ffi_stubs::fake_task;
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let idx = insert(make_session()).expect("insert");
        let seq = open_seq(idx);
        fake_task::become_task(0x1641_0011);
        let lease = checkout(idx).expect("checkout");
        assert_eq!(recover_killed(), 0, "the holder lives");
        assert!(matches!(checkout(idx), Err(SlotError::Busy)));
        assert!(!discard_lost_seq(idx, 0), "a running prompt's slot stays");

        core::mem::forget(lease); // a killed task drops nothing
        fake_task::become_task(0x1641_0012);
        fake_task::kill(0x1641_0011);
        assert_eq!(recover_killed(), 1 << idx);
        assert_eq!(recover_killed(), 0, "once");
        let snap = snapshot(idx).expect("the slot still answers");
        assert_eq!((snap.busy, snap.state), (false, SessionState::NeedsReload));
        assert!(matches!(checkout(idx), Err(SlotError::NeedsReload)));
        assert!(matches!(remove(idx), Err(SlotError::NeedsReload)));
        assert_eq!(try_with_session(idx, |s| s.reset()), Err(SlotError::NeedsReload));
        assert!(!model_busy(snap.model.index()), "no prompt uses the model");
        assert_eq!(open_seq(idx), seq);
        assert_eq!(count(), 1);

        assert!(!discard_lost_seq(idx, seq + 1), "another session's number");
        assert!(discard_lost_seq(idx, seq));
        assert_eq!(count(), 0);
        assert_eq!(insert(make_session()), Some(idx), "the slot is free again");
        remove(idx).expect("remove");
    }

    /// The lock must be free while a prompt holds the session, or `slm
    /// stop` spins for the whole decode (the bug this table layout
    /// fixes). A second thread stands in for a second shell session.
    #[test]
    fn stop_reaches_a_checked_out_session_from_another_thread() {
        extern crate std;
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let idx = insert(make_session()).expect("insert");

        let lease = checkout(idx).expect("checkout");
        assert!(!lease.stop_requested());

        let other = std::thread::spawn(move || {
            let was_running = request_stop(idx).expect("stop");
            let snap = snapshot(idx).expect("snapshot");
            (was_running, snap.busy, snap.state)
        });
        // Join with the lease still out: this deadlocks if anything in
        // the stop path needs the session back.
        let (was_running, busy, state) = other.join().expect("join");
        assert!(was_running);
        assert!(busy);
        assert_eq!(state, SessionState::Decoding);
        assert!(lease.stop_requested(), "decoder sees the flag without the lock");

        drop(lease);
        let snap = snapshot(idx).expect("snapshot");
        assert!(!snap.busy);
        assert_eq!(request_stop(idx), Ok(false), "nothing is running now");
        assert!(
            !with_session(idx, |s| s.stop_requested()).expect("slot"),
            "a stale stop must not cancel the next prompt",
        );
    }

    /// #1864: a lease that ends cleared the stop flag before it took the
    /// table lock, so a stop in between, which still sees the slot leased,
    /// was left set for the next prompt. A second thread holds the lock and
    /// stops the session there, as `request_stop_seq` does under it.
    #[test]
    fn a_stop_as_the_lease_ends_is_gone_with_it() {
        extern crate std;
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let idx = insert(make_session()).expect("insert");
        let lease = checkout(idx).expect("checkout");

        let (locked, wait_locked) = std::sync::mpsc::channel();
        let (dropping, wait_dropping) = std::sync::mpsc::channel();
        let stopper = std::thread::spawn(move || {
            let _g = SESSION_LOCK.lock_irqsave();
            locked.send(()).expect("send");
            // The drop below is at the lock: whatever it does before the
            // lock is done, and it can't go on while the lock is held here.
            wait_dropping.recv().expect("recv");
            // SAFETY: lock held.
            let slots = unsafe { &*core::ptr::addr_of!(SESSIONS) };
            match &slots[idx] {
                Slot::Leased(l) => l.stop.store(true, Ordering::Release),
                _ => panic!("the lease ended without the lock"),
            }
        });
        wait_locked.recv().expect("recv");
        crate::sync::irq_sim_for_tests::report_next_save(dropping);
        drop(lease);
        stopper.join().expect("join");
        assert_eq!(
            with_session(idx, |s| s.stop_requested()),
            Some(false),
            "the stop was for the prompt that ended",
        );
        remove(idx).expect("remove");
    }

    /// #1865: a session checked out while an unload waits for the registry
    /// lock keeps its model. A check made before that wait misses it.
    #[test]
    fn an_unload_sees_a_checkout_made_while_it_waits() {
        extern crate std;
        use crate::sync::irq_sim_for_tests as sim;
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let idx = insert(make_session()).expect("insert");
        let model = snapshot(idx).expect("snapshot").model;
        let slot = model.index() as usize;
        // The closure runs under the registry lock.
        let (unload, lease) = registry::with_loaded_slm(slot, |_| {
            let (tx, waits) = std::sync::mpsc::channel();
            let unload = std::thread::spawn(move || {
                sim::report_waits(tx);
                registry::unload_slm(slot)
            });
            waits.recv().expect("the unload waits for the lock");
            (unload, checkout(idx).expect("checkout"))
        })
        .expect("loaded");
        assert!(matches!(unload.join().expect("join"), Err(LoadError::InUse)));
        assert!(model.is_loaded());
        drop(lease);
        assert!(registry::unload_slm(slot).is_ok(), "the prompt is over");
        remove(idx).expect("remove");
        reset_registry();
    }

    /// #1159: a session is bound to one load of its model. After an unload
    /// and another load into the same slot it is refused by name, and never
    /// runs on the new model.
    #[test]
    fn a_session_does_not_outlive_its_model() {
        unsafe extern "C" fn token(
            _user: *mut core::ffi::c_void,
            _id: u32,
            _bytes: *const u8,
            _len: usize,
        ) -> i32 {
            1
        }
        fn prompt(id: usize) -> i32 {
            // SAFETY: the text outlives the call; `token` ignores `user`.
            unsafe { crate::rust_slm_prompt(id as u32, b"hi".as_ptr(), 2, 1, token, core::ptr::null_mut()) }
        }
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let model = load_test_model();
        let idx = insert(Session::open_with(model, 32, Sampler::Greedy, 1, OpenPath::Cpu).expect("open"))
            .expect("insert");
        assert_eq!(prompt(idx), 0, "its own model");
        let was = snapshot(idx).expect("snapshot").model;
        assert!(was.is_loaded());

        assert_eq!(crate::rust_slm_unload(model), 0, "an idle session doesn't keep the model");
        assert!(!was.is_loaded());
        assert_eq!(prompt(idx), crate::SLM_ERR_STALE_MODEL, "the slot is empty");

        assert_eq!(load_test_model(), model, "the same slot");
        assert!(!was.is_loaded());
        assert_eq!(was.with(|_| ()), None);
        assert_eq!(prompt(idx), crate::SLM_ERR_STALE_MODEL, "the slot holds another load");
        for mode in [GpuMode::Auto, GpuMode::Cpu, GpuMode::On] {
            assert_eq!(
                crate::rust_slm_session_configure(idx as u32, mode as u32, 1),
                crate::SLM_ERR_STALE_MODEL,
                "{mode:?}",
            );
        }
        let snap = snapshot(idx).expect("snapshot");
        assert!(!snap.busy);
        assert_eq!(snap.prompts_completed, 1, "the refused prompts did not run");

        // The decoder itself, without the check before it.
        let cfg = crate::slm::decoder::DecodeConfig::default();
        let mut lease = checkout(idx).expect("checkout");
        assert!(crate::slm::decoder::run_prompt(&mut lease, "hi", &cfg, |_, _| true).is_none());
        assert!(lease.build_program().is_none());
        drop(lease);

        remove(idx).expect("close");
        let new = Session::open_with(model, 32, Sampler::Greedy, 1, OpenPath::Cpu).expect("open");
        let idx = insert(new).expect("insert");
        assert_eq!(prompt(idx), 0, "a session on the new model");
        remove(idx).expect("remove");
        reset_registry();
    }

    /// Through the FFI the shell uses: the prompt registers before its first
    /// step, so it may fail afterwards, as it does here without weights.
    #[test]
    fn a_prompt_raises_the_clocks_for_the_path_it_runs_on() {
        use crate::test_ffi_stubs::fake_boost;
        unsafe extern "C" fn stop(
            _user: *mut core::ffi::c_void,
            _id: u32,
            _bytes: *const u8,
            _len: usize,
        ) -> i32 {
            0
        }
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let idx = insert(make_session()).expect("insert");
        for (path, want) in [
            (ForwardPath::Cpu, BoostUse::PromptCpu),
            (ForwardPath::PerOp, BoostUse::PromptCpu),
            (ForwardPath::Program, BoostUse::PromptGpu),
        ] {
            with_session(idx, |s| s.path = path).expect("slot");
            fake_boost::clear();
            // SAFETY: the text outlives the call; `stop` ignores `user`.
            let _ = unsafe {
                crate::rust_slm_prompt_ex(
                    idx as u32,
                    b"hi".as_ptr(),
                    2,
                    crate::SLM_PROMPT_RAW,
                    1,
                    stop,
                    None,
                    core::ptr::null_mut(),
                )
            };
            assert_eq!(fake_boost::uses(), [want as u32], "{path:?}");
        }
        remove(idx).expect("remove");
    }

    /// Each way to load a model and each half of a launch, whether it
    /// succeeds or not.
    #[test]
    fn a_load_and_a_launch_raise_the_clocks() {
        use crate::test_ffi_stubs::fake_boost;
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let model = load_test_model();
        let mut buf = vec![0u8; 8192];
        let n = build_qwen_test_fixture(64, &mut buf).expect("fixture fits");
        let mut junk = vec![0u8; 4096];
        let name = b"m\0".as_ptr();
        let check = |what: &str, ok: bool, f: &mut dyn FnMut() -> i32| {
            fake_boost::clear();
            assert_eq!(f() >= 0, ok, "{what}");
            assert_eq!(fake_boost::uses(), [BoostUse::Load as u32], "{what}");
        };
        // SAFETY: the buffers outlive the calls; a load that fails leaves
        // the pages with the caller.
        unsafe {
            check("load", true, &mut || crate::rust_slm_load(name, buf.as_ptr(), n));
            check("failed load", false, &mut || crate::rust_slm_load(name, junk.as_ptr(), 4096));
            check("take pages", false, &mut || {
                crate::rust_slm_load_take_pages(name, junk.as_mut_ptr(), 1, 4096)
            });
            check("borrow pages", false, &mut || {
                crate::rust_slm_load_borrow_pages(name, buf.as_ptr(), 1, 16)
            });
            check("onnx", false, &mut || crate::rust_model_load(name, buf.as_ptr(), 16));
        }
        let mut session = -1;
        check("open", true, &mut || {
            session = crate::rust_slm_session_open(model, 32, 0, 0.0, 0, 0.0, 1);
            session
        });
        check("configure", true, &mut || {
            crate::rust_slm_session_configure(session as u32, GpuMode::Cpu as u32, 1)
        });
        remove(session as usize).expect("remove");
        reset_registry();
    }

    #[test]
    fn busy_session_refuses_structural_verbs() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let idx = insert(make_session()).expect("insert");
        let model = snapshot(idx).expect("snapshot").model.index();

        assert!(!model_busy(model));
        let lease = checkout(idx).expect("checkout");
        assert!(model_busy(model));
        // The registry's own check, not only the one before it (#1865).
        assert!(matches!(registry::unload_slm(model as usize), Err(LoadError::InUse)));
        assert!(lease.model.is_loaded());
        assert_eq!(count(), 1, "a running session still counts");
        assert!(matches!(remove(idx), Err(SlotError::Busy)));
        assert!(matches!(checkout(idx), Err(SlotError::Busy)));
        assert_eq!(try_with_session(idx, |s| s.reset()), Err(SlotError::Busy));
        drop(lease);
        assert!(!model_busy(model));
        assert_eq!(try_with_session(idx, |s| s.reset()), Ok(()));
        assert!(remove(idx).is_ok());
        assert!(matches!(remove(idx), Err(SlotError::Empty)));
        assert!(matches!(checkout(idx), Err(SlotError::Empty)));
        assert_eq!(request_stop(idx), Err(SlotError::Empty));
        assert_eq!(request_stop(SLM_MAX_SESSIONS), Err(SlotError::Empty));
    }

    /// #1104: `slm reset` (the FFI) keeps its pre-migration behaviour under
    /// the now IRQ-saving table lock: busy while a prompt runs, counters
    /// cleared and the slot idle afterwards, the lock released.
    #[test]
    fn ffi_reset_under_the_table_lock() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let idx = insert(make_session()).expect("insert");
        with_session(idx, |s| s.prompts_completed = 3).expect("slot");

        let lease = checkout(idx).expect("checkout");
        assert!(crate::rust_slm_session_reset(idx as u32) != 0, "busy while leased");
        drop(lease);

        assert_eq!(crate::rust_slm_session_reset(idx as u32), 0);
        assert!(!SESSION_LOCK.is_locked());
        let snap = snapshot(idx).expect("snapshot");
        assert!(!snap.busy, "the slot is back to idle after the reset");
        assert_eq!(with_session(idx, |s| s.prompts_completed), Some(0));
        assert_eq!(crate::rust_slm_session_reset(SLM_MAX_SESSIONS as u32), -1);
    }

    #[test]
    fn session_table_overflow_returns_error() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let handle = load_test_model();
        for i in 0..SLM_MAX_SESSIONS {
            let s = Session::open(handle, 32, Sampler::Greedy, i as u64 + 1)
                .expect("open");
            let idx = insert(s).expect("insert");
            assert_eq!(idx, i);
        }
        // Slot table is full — next insert must fail.
        let s = Session::open(handle, 32, Sampler::Greedy, 99).expect("open");
        assert!(insert(s).is_none());

        // Sanity: SLM_MAX_SLOTS is the registry-side cap, distinct
        // from the session cap. Session table has its own ceiling.
        assert_eq!(count(), SLM_MAX_SESSIONS);
        let _ = SLM_MAX_SLOTS; // suppress unused
    }

    #[test]
    fn with_session_returns_none_for_empty_slot() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        // No sessions yet.
        assert!(with_session(0, |_| ()).is_none());
        // Out-of-range too.
        assert!(with_session(SLM_MAX_SESSIONS + 5, |_| ()).is_none());
    }

    #[test]
    fn remove_takes_slot_back() {
        let _serial = TestSerialGuard::new();
        reset_registry();
        reset_for_tests();
        let s = make_session();
        let idx = insert(s).expect("insert");
        let taken = remove(idx);
        assert!(taken.is_ok());
        assert!(remove(idx).is_err(), "slot already empty");
    }
}
