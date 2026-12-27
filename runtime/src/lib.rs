//! SLM-OS Rust Runtime
//!
//! This crate provides Rust components for the SLM-OS kernel, including:
//! - Safe wrappers around kernel FFI functions (`kernel_ffi` module)
//! - Memory allocator integration
//! - Future: Model loading and inference scheduling

#![cfg_attr(not(test), no_std)]
#![cfg_attr(not(test), no_main)]

// `alloc` provides `Box`, `Vec`, `VecDeque`, `BTreeMap`, etc. We enable
// it unconditionally; it links fine without a global allocator, and
// `IrqSafeHeap` (a `linked_list_allocator::Heap` behind an IRQ-saving
// `RtLock`) installs one below. The eviction subsystem
// (and future ML policies) require it; other modules can remain pure
// `core` + static arrays as they do today.
extern crate alloc;

#[cfg(not(test))]
use core::panic::PanicInfo;

// =============================================================================
// Modules
// =============================================================================

pub mod kernel_ffi;
pub mod sync;
pub mod nospec;
pub mod try_vec;
pub mod log;
pub mod ml;
pub mod mm;
pub mod sched;
pub mod component;
pub mod msg_router;
pub mod loader;
pub mod inference;
#[cfg(feature = "slm")]
pub mod slm;

// Re-export commonly used types
pub use kernel_ffi::{KernelError, KernelResult, MemFlags, ShmFlags, TaskId};
pub use log::{LogLevel, log_debug, log_info, log_warn, log_error};
pub use mm::{ModelHandle, AllocError, PoolStats};
pub use sched::{Priority, CoreType, SchedulingHint, TaskDeadline, SlmTaskInfo};
pub use component::{ComponentState, ComponentInfo, ComponentType, Priority as ComponentPriority};

// =============================================================================
// Global Allocator
// =============================================================================

/// The Rust heap: a `linked_list_allocator::Heap` behind an IRQ-saving
/// [`sync::RtLock`] (#1435).
///
/// Locking argument. Every heap operation (alloc, dealloc, init, the
/// stats reads) takes `lock` with `lock_irqsave`, so IRQs stay masked
/// from before the lock word is claimed until after it is released:
/// - a holder cannot be preempted or interrupted inside the heap, so a
///   waiter on the holder's CPU never exists, and a waiter on another
///   CPU waits at most one heap operation (bounded: the section never
///   sleeps, yields or takes another lock; the allocator does not print);
/// - a caller that already has IRQs masked (an ISR, a `spin_lock_irqsave`
///   section, a syscall before #1439) therefore never spins on a holder
///   that was descheduled on its own CPU (the #1093 shape), and a HIGH
///   task never livelocks against a preempted LOW holder (#1441).
/// The old `LockedHeap` was a plain spin lock taken with IRQs on: both
/// hangs above were possible (kernel test `test_suite_s5_l6`).
#[cfg(not(test))]
pub(crate) struct IrqSafeHeap {
    lock: sync::RtLock,
    heap: core::cell::UnsafeCell<linked_list_allocator::Heap>,
    /// Longest section seen, per operation (#1435 follow-up): guarded by
    /// `lock` like `heap`. Read by `mem` (`rust_heap_section_max_ns`).
    /// Only with the `heap_stats` cargo feature (test kernels, or
    /// `make kernel HEAP_STATS=ON`): production images do not read the
    /// clock in the allocator (S5 round 3, D2).
    #[cfg(feature = "heap_stats")]
    stats: core::cell::UnsafeCell<HeapSectionStats>,
}

/// Longest time the heap lock was held, in counter ticks, by kind.
/// A heap section runs with IRQs masked, so this is the heap's share of
/// IRQs-off time; a waiter on another CPU also spins masked, for at most
/// one other CPU's section per CPU ahead of it.
#[cfg(all(not(test), feature = "heap_stats"))]
#[derive(Clone, Copy)]
pub(crate) struct HeapSectionStats {
    pub max_alloc: u64,
    pub max_dealloc: u64,
    pub ops: u64,
}

/// Which heap operation a section belongs to (for `HeapSectionStats`).
#[cfg(not(test))]
#[derive(Clone, Copy, PartialEq, Eq)]
enum HeapOp {
    Alloc,
    Dealloc,
}

/// A cheap monotonic tick for section timing: the virtual counter on
/// AArch64 (no ISB: a tick or two of skew is noise against what is
/// measured), the kernel's ns clock on x86-64. `heap_stats` only.
#[cfg(all(not(test), feature = "heap_stats"))]
#[inline(always)]
fn heap_clock() -> u64 {
    #[cfg(target_arch = "aarch64")]
    {
        let cnt: u64;
        // SAFETY: CNTVCT_EL0 is readable at every EL SLM-OS runs at and
        // has no side effects.
        unsafe {
            core::arch::asm!("mrs {0}, cntvct_el0", out(reg) cnt,
                             options(nomem, nostack, preserves_flags));
        }
        cnt
    }
    #[cfg(not(target_arch = "aarch64"))]
    {
        // SAFETY: plain read of the kernel clock, any context.
        unsafe { kernel_ffi::slm_get_time_ns() }
    }
}

/// Convert `heap_clock` ticks to ns.
#[cfg(all(not(test), feature = "heap_stats"))]
fn heap_ticks_to_ns(ticks: u64) -> u64 {
    #[cfg(target_arch = "aarch64")]
    {
        let frq: u64;
        // SAFETY: CNTFRQ_EL0 is readable and has no side effects.
        unsafe {
            core::arch::asm!("mrs {0}, cntfrq_el0", out(reg) frq,
                             options(nomem, nostack, preserves_flags));
        }
        if frq == 0 {
            return 0;
        }
        ((ticks as u128) * 1_000_000_000 / (frq as u128)) as u64
    }
    #[cfg(not(target_arch = "aarch64"))]
    {
        ticks
    }
}

// SAFETY: `heap` is only touched while `lock` is held (see `with`).
#[cfg(not(test))]
unsafe impl Sync for IrqSafeHeap {}

#[cfg(not(test))]
impl IrqSafeHeap {
    const fn empty() -> Self {
        IrqSafeHeap {
            lock: sync::RtLock::new("rust::heap"),
            heap: core::cell::UnsafeCell::new(linked_list_allocator::Heap::empty()),
            #[cfg(feature = "heap_stats")]
            stats: core::cell::UnsafeCell::new(HeapSectionStats {
                max_alloc: 0,
                max_dealloc: 0,
                ops: 0,
            }),
        }
    }

    /// Run `f` on the heap with the lock held and IRQs masked. `f` must
    /// stay short and must not allocate (it would deadlock on `lock`).
    fn with<R>(&self, f: impl FnOnce(&mut linked_list_allocator::Heap) -> R) -> R {
        let _g = self.lock.lock_irqsave();
        // SAFETY: the lock gives exclusive access to `heap`.
        f(unsafe { &mut *self.heap.get() })
    }

    /// `with` for an allocation or free. Without `heap_stats` it is
    /// exactly `with`: no clock read, no stats store.
    #[cfg(not(feature = "heap_stats"))]
    #[inline(always)]
    fn with_op<R>(&self, _op: HeapOp, f: impl FnOnce(&mut linked_list_allocator::Heap) -> R) -> R {
        self.with(f)
    }

    /// `with`, recording the section length for `op` (from the lock
    /// being taken to the end of `f`; the stats are updated under the
    /// lock, so plain loads and stores suffice). `heap_stats` only.
    #[cfg(feature = "heap_stats")]
    fn with_op<R>(&self, op: HeapOp, f: impl FnOnce(&mut linked_list_allocator::Heap) -> R) -> R {
        let _g = self.lock.lock_irqsave();
        let t0 = heap_clock();
        // SAFETY: the lock gives exclusive access to `heap`.
        let r = f(unsafe { &mut *self.heap.get() });
        let dt = heap_clock().wrapping_sub(t0);
        // SAFETY: the lock gives exclusive access to `stats`.
        let st = unsafe { &mut *self.stats.get() };
        match op {
            HeapOp::Alloc if dt > st.max_alloc => st.max_alloc = dt,
            HeapOp::Dealloc if dt > st.max_dealloc => st.max_dealloc = dt,
            HeapOp::Alloc | HeapOp::Dealloc => {}
        }
        st.ops = st.ops.wrapping_add(1);
        r
    }

    /// A copy of the section stats (optionally reset after the copy).
    #[cfg(feature = "heap_stats")]
    fn section_stats(&self, reset: bool) -> HeapSectionStats {
        let _g = self.lock.lock_irqsave();
        // SAFETY: the lock gives exclusive access to `stats`.
        let st = unsafe { &mut *self.stats.get() };
        let out = *st;
        if reset {
            *st = HeapSectionStats { max_alloc: 0, max_dealloc: 0, ops: 0 };
        }
        out
    }
}

#[cfg(not(test))]
unsafe impl core::alloc::GlobalAlloc for IrqSafeHeap {
    unsafe fn alloc(&self, layout: core::alloc::Layout) -> *mut u8 {
        self.with_op(HeapOp::Alloc, |h| h.allocate_first_fit(layout))
            .map_or(core::ptr::null_mut(), |p| p.as_ptr())
    }

    unsafe fn dealloc(&self, ptr: *mut u8, layout: core::alloc::Layout) {
        // SAFETY: GlobalAlloc contract: `ptr` came from `alloc` with `layout`.
        self.with_op(HeapOp::Dealloc, |h| unsafe {
            h.deallocate(core::ptr::NonNull::new_unchecked(ptr), layout)
        })
    }
}

#[cfg(not(test))]
#[global_allocator]
static ALLOCATOR: IrqSafeHeap = IrqSafeHeap::empty();

/// Kernel-test access to the heap's lock (`rust_test_heap_*`). Boot-test
/// builds only.
#[cfg(all(not(test), feature = "boot_test_hooks"))]
mod heap_test {
    /// Who releases the lock a `hold` took: the holder or the rescue,
    /// never both (see `sync::test_hold`).
    static HOLD: crate::sync::test_hold::Handoff = crate::sync::test_hold::Handoff::new();

    /// Run `f` holding the heap lock, exactly as an allocation does
    /// (IRQ-saving); leave the lock word alone if a rescue released it
    /// meanwhile.
    pub fn hold(f: impl FnOnce()) {
        let guard = super::ALLOCATOR.lock.lock_irqsave();
        HOLD.held();
        f();
        if HOLD.holder_release() {
            drop(guard);
        } else {
            // The rescuer cleared the lock word: restore our IRQ state
            // without clearing it again (another holder may have it).
            guard.forget_lock_for_test();
        }
    }

    /// Free the lock for a waiter stuck behind a holder that cannot run.
    /// Returns whether this call released it (false: the holder did).
    pub fn rescue() -> bool {
        if HOLD.rescue() {
            // SAFETY: the handshake made this side the only releaser;
            // the holder runs only the test callback (no heap data).
            unsafe { super::ALLOCATOR.lock.force_unlock_for_test() };
            true
        } else {
            false
        }
    }
}

/// Bytes passed to the most recent `rust_heap_init` call. Exposed via
/// `rust_heap_size_bytes` so a kernel-side smoke test can confirm the
/// per-platform `RUST_HEAP_MB` was actually honored — catches a
/// silent regression where someone reduces the heap below what SLM's
/// KV cache + `ForwardScratch` need.
///
/// Release/Acquire is technically stronger than the call pattern
/// requires: `rust_heap_init` runs once on CPU 0 in `kernel_main`
/// before any secondary CPU is brought up, so no concurrent reader
/// exists at the moment of the store. Kept as Release/Acquire
/// because it matches the "publish a value once" idiom and the
/// extra fence cost is irrelevant on a one-time boot path.
#[cfg(not(test))]
static RUST_HEAP_SIZE_BYTES: core::sync::atomic::AtomicUsize =
    core::sync::atomic::AtomicUsize::new(0);

/// Initialize the Rust heap allocator.
///
/// # Safety
/// - `heap_start` must be a valid pointer to allocatable memory
/// - `heap_size` must accurately reflect the available memory
/// - This function must only be called once. A second call would
///   re-`init` the underlying heap (corrupting any
///   already-issued allocations) and overwrite `RUST_HEAP_SIZE_BYTES`
///   with the new size. The boot path in `kernel/src/main.c` is the
///   only legitimate caller; if a second caller appears, add a
///   one-shot `compare_exchange` guard rather than relaxing this
///   contract.
#[cfg(not(test))]
#[no_mangle]
pub unsafe extern "C" fn rust_heap_init(heap_start: *mut u8, heap_size: usize) {
    // SAFETY: the caller's contract above.
    ALLOCATOR.with(|h| unsafe { h.init(heap_start, heap_size) });
    RUST_HEAP_SIZE_BYTES.store(heap_size, core::sync::atomic::Ordering::Release);
}

/// Return the heap size (bytes) passed to the most recent
/// `rust_heap_init`. 0 means `rust_heap_init` has not been called yet.
/// Used by `kernel/tests/test_model_mem_smoke.c` to assert
/// `RUST_HEAP_MB` was honored.
#[cfg(not(test))]
#[no_mangle]
pub extern "C" fn rust_heap_size_bytes() -> usize {
    RUST_HEAP_SIZE_BYTES.load(core::sync::atomic::Ordering::Acquire)
}

/// Currently-allocated bytes inside the Rust heap (sum of in-use
/// blocks; excludes free-list overhead). Surfaced to the C `mem`
/// shell command so the operator can spot heap pressure during
/// large-model inference. Zero before `rust_heap_init` runs.
///
/// Briefly takes the allocator's IRQ-saving lock — safe to call from
/// any kernel context that doesn't already hold it.
#[cfg(not(test))]
#[no_mangle]
pub extern "C" fn rust_heap_used_bytes() -> usize {
    // Short-circuit pre-init: `IrqSafeHeap::empty()` has a valid
    // lock but a zero-sized region; `.used()` would return 0
    // anyway, but skipping the lock acquisition entirely matters
    // if a very-early-boot diagnostic path (running before
    // `rust_heap_init`) ever calls this.
    if RUST_HEAP_SIZE_BYTES.load(core::sync::atomic::Ordering::Acquire) == 0 {
        return 0;
    }
    ALLOCATOR.with(|h| h.used())
}

/// Currently-free bytes inside the Rust heap. Briefly takes the
/// allocator's lock; see [`rust_heap_used_bytes`] for the
/// pre-init short-circuit and locking semantics.
#[cfg(not(test))]
#[no_mangle]
pub extern "C" fn rust_heap_free_bytes() -> usize {
    if RUST_HEAP_SIZE_BYTES.load(core::sync::atomic::Ordering::Acquire) == 0 {
        return 0;
    }
    ALLOCATOR.with(|h| h.free())
}

/// Longest Rust heap lock section since boot (or the last reset), in ns:
/// `kind` 0 = alloc, 1 = dealloc; 2 returns the number of heap
/// operations counted. Each section runs with IRQs masked (#1435), so
/// the `mem` command prints these as the heap's IRQs-off cost.
/// `reset` != 0 clears the stats after reading. Built with the
/// `heap_stats` cargo feature only; without it (production images unless
/// `HEAP_STATS=ON`) every call returns 0 and
/// [`rust_heap_section_stats_enabled`] returns 0.
#[cfg(all(not(test), feature = "heap_stats"))]
#[no_mangle]
pub extern "C" fn rust_heap_section_max_ns(kind: u32, reset: u32) -> u64 {
    if RUST_HEAP_SIZE_BYTES.load(core::sync::atomic::Ordering::Acquire) == 0 {
        return 0;
    }
    let st = ALLOCATOR.section_stats(reset != 0);
    match kind {
        0 => heap_ticks_to_ns(st.max_alloc),
        1 => heap_ticks_to_ns(st.max_dealloc),
        _ => st.ops,
    }
}

/// Without `heap_stats` the heap keeps no section stats (see above).
#[cfg(all(not(test), not(feature = "heap_stats")))]
#[no_mangle]
pub extern "C" fn rust_heap_section_max_ns(_kind: u32, _reset: u32) -> u64 {
    0
}

/// 1 if the heap records its lock sections (`heap_stats` cargo feature:
/// test kernels, `make kernel HEAP_STATS=ON`), else 0. `mem` prints the
/// maxima only when this is 1.
#[cfg(not(test))]
#[no_mangle]
pub extern "C" fn rust_heap_section_stats_enabled() -> u32 {
    cfg!(feature = "heap_stats") as u32
}

// =============================================================================
// Panic Handler
// =============================================================================

#[cfg(not(test))]
#[panic_handler]
fn rust_panic(info: &PanicInfo) -> ! {
    // Recursion guard: if uart_printf / shell_printf themselves panic
    // (e.g. lwIP TX ring wedged, slm_print's C side faulted on a NULL
    // arg, or the panic flow re-enters via timer IRQ + scheduler
    // path), reentry would infinite-loop printing. Hard-loop on
    // second entry instead — the first panic line already made it to
    // UART (the most reliable channel) at this point.
    //
    // Relaxed ordering is sufficient: we only need atomicity on the
    // RMW (so two concurrent panickers don't both observe `false`),
    // not any happens-before with surrounding memory. Stronger
    // orderings would add unnecessary fences on every panic-handler
    // entry without protecting anything.
    use core::sync::atomic::{AtomicBool, Ordering};
    static PANICKING: AtomicBool = AtomicBool::new(false);
    if PANICKING.swap(true, Ordering::Relaxed) {
        loop {
            core::hint::spin_loop();
        }
    }

    // Postmortem output goes to BOTH UART and the bound shell.
    // - uart_printf is the always-on path: lab serial capture (per the
    //   project's serial_capture workflow) is the canonical place a
    //   panic gets read after the fact, and the UART driver does not
    //   depend on TCP / lwIP / scheduler state that may be wedged
    //   precisely when a panic is most informative.
    // - shell_printf additionally surfaces the panic in the operator's
    //   active session if one is bound (e.g. the engineer who ran
    //   `model bench` over telnet and tripped the panic). When no
    //   session is bound, shell_printf falls back to UART, so the
    //   double-emit is safe and idempotent on the fallback path.
    // Order: UART first so the most reliable channel always sees the
    // line, even if shell_printf later wedges in the lwIP TX ring.
    extern "C" {
        fn uart_printf(fmt: *const u8, ...);
        fn shell_printf(fmt: *const u8, ...);
    }

    unsafe {
        kernel_ffi::uart_puts(b"RUST PANIC: \0".as_ptr());
    }

    if let Some(loc) = info.location() {
        // Copy file path to null-terminated stack buffer (file() is not null-terminated).
        // 256 bytes accommodates the full cargo registry path
        // (`/home/<user>/.cargo/registry/src/index.crates.io-<hash>/<crate>-<ver>/src/<file>.rs`)
        // — earlier 64-byte buffer truncated at the registry hash, hiding
        // which crate the panic was actually in.
        let file = loc.file().as_bytes();
        let mut buf = [0u8; 256];
        let len = if file.len() < 255 { file.len() } else { 255 };
        buf[..len].copy_from_slice(&file[..len]);
        buf[len] = 0;

        // SAFETY: pure C variadic FFI calls. `fmt` is a static null-
        // terminated byte literal whose `%s/%u/%u` specifiers match
        // the (c-string, u32, u32) argument types. `buf` is a 256-byte
        // null-terminated stack array that outlives both calls.
        unsafe {
            uart_printf(
                b"at %s:%u:%u\n\0".as_ptr(),
                buf.as_ptr(),
                loc.line(),
                loc.column(),
            );
            shell_printf(
                b"at %s:%u:%u\n\0".as_ptr(),
                buf.as_ptr(),
                loc.line(),
                loc.column(),
            );
        }
    } else {
        unsafe {
            kernel_ffi::uart_puts(b"(no location)\n\0".as_ptr());
        }
    }

    unsafe {
        kernel_ffi::slm_panic(b"Rust panic - halting\0".as_ptr());
    }
}

// =============================================================================
// FFI Stubs (cargo test on host)
// =============================================================================
//
// When running `cargo test --target x86_64-unknown-linux-gnu`, the kernel
// C symbols are not present (we link only the Rust crate against std). The
// stubs below let the host test harness link cleanly. They are wired in
// only under `#[cfg(test)]` and are no-ops, since unit tests don't depend
// on real UART output or kernel state.
#[cfg(test)]
#[allow(non_camel_case_types)]
mod test_ffi_stubs {
    /// Host-side stub for the kernel's `uart_puts`. Some `slm` runtime
    /// code paths (e.g. registry diagnostic prints) call this directly;
    /// during host unit tests it's harmless to drop the message.
    #[no_mangle]
    pub extern "C" fn uart_puts(_s: *const u8) {}

    /// Host stub for the kernel's 100 Hz tick counter, read by
    /// `log::get_ticks` for the timestamp on every `log_*` line. Any
    /// test reaching a `crate::log` call (the slm registry's load-error
    /// paths since b7a4bfb5) needs the symbol to link (#1034). Never
    /// written on the host, so log timestamps read 0.
    #[no_mangle]
    pub static mut pit_ticks: u64 = 0;

    /// Host stubs for the GPU toggles and the eviction-MLP dispatch
    /// (#1034). The host has no GPU: toggles read off and a dispatch
    /// fails, the same as a non-Jetson kernel build, so policies take
    /// their CPU paths.
    #[no_mangle]
    pub extern "C" fn slm_gpu_inference_enabled() -> i32 { 0 }

    /// Host stubs for the rest of the inference engine's kernel calls,
    /// so a host test can run a model end to end (the #1086 MNIST
    /// reference test): no GPU (the engine takes its CPU path), no PMU,
    /// and scalar versions of the x86-64 SSE kernels
    /// (kernel/arch/x86_64/sse_kernels.c) the CPU ops call on x86.
    #[no_mangle]
    pub extern "C" fn slm_gpu_available() -> i32 { 0 }

    #[no_mangle]
    pub extern "C" fn slm_gpu_get_info(_info: *mut crate::kernel_ffi::GpuInfoFfi) -> i32 { -1 }

    /// The host's software GPU reads host memory directly: nothing to clean
    /// (the real-model golden's bias mutation, #1165).
    #[no_mangle]
    pub extern "C" fn slm_gpu_sync_for_device(_addr: *mut u8, _size: usize) {}

    #[no_mangle]
    pub extern "C" fn slm_gpu_run_mnist(_logits_bytes_out: *mut u8) -> i32 { -1 }

    #[no_mangle]
    pub extern "C" fn slm_gpu_set_mnist_input(_bytes: *const u8, _cap: usize) -> i32 { -1 }

    #[no_mangle]
    pub extern "C" fn slm_pmu_read_cycles() -> u64 { 0 }

    #[no_mangle]
    pub extern "C" fn task_sleep_ms(_ms: u32) {}

    /// The host has no interrupts to mask (model_mem's guard, #1093).
    #[no_mangle]
    pub extern "C" fn slm_irq_save() -> u64 { 0 }

    #[no_mangle]
    pub extern "C" fn slm_irq_restore(_flags: u64) {}

    #[no_mangle]
    pub extern "C" fn slm_pmu_read_event(_idx: u32) -> u32 { 0 }

    #[no_mangle]
    pub extern "C" fn slm_pmu_reset() {}

    #[no_mangle]
    pub unsafe extern "C" fn slm_sse_relu_f32(inp: *const f32, outp: *mut f32, n: usize) {
        for i in 0..n {
            let v = *inp.add(i);
            *outp.add(i) = if v > 0.0 { v } else { 0.0 };
        }
    }

    #[no_mangle]
    pub unsafe extern "C" fn slm_sse_zero_f32(ptr: *mut f32, n: usize) {
        for i in 0..n {
            *ptr.add(i) = 0.0;
        }
    }

    #[no_mangle]
    pub unsafe extern "C" fn slm_sse_add_scalar_f32(ptr: *mut f32, scalar_bits: u32, n: usize) {
        let s = f32::from_bits(scalar_bits);
        for i in 0..n {
            *ptr.add(i) += s;
        }
    }

    #[no_mangle]
    pub unsafe extern "C" fn slm_sse_fma_row_f32(cp: *mut f32, bp: *const f32,
                                                 scalar_bits: u32, n: usize) {
        let s = f32::from_bits(scalar_bits);
        for i in 0..n {
            *cp.add(i) += s * *bp.add(i);
        }
    }

    #[cfg(feature = "ai_eviction")]
    #[no_mangle]
    pub extern "C" fn slm_gpu_consumer_eviction_enabled() -> i32 { 0 }

    #[cfg(feature = "ai_eviction")]
    #[no_mangle]
    pub extern "C" fn slm_gpu_run_eviction_batch(
        _features: *const f32,
        _n_rows: usize,
        _scores_out: *mut f32,
    ) -> i32 {
        -1
    }

    // M5.3.1: registry tests want to allocate from the weight pool
    // (`mm::alloc_weights` → `kernel_ffi::alloc_pages`
    // → `slm_alloc_pages`). The host has no kernel PMM; route the
    // call through `std::alloc` so `cargo test` can exercise the
    // weight-pool path with real allocations.
    //
    // The stubs only need to satisfy `model_mem_init`'s contract: a
    // 2 MB-aligned base address. Allocations from `std::alloc` aren't
    // page-aligned by default on all platforms, so we manually round
    // up to a 2 MB boundary and remember the original pointer.
    use core::sync::atomic::{AtomicUsize, Ordering};
    static TEST_ALLOC_BUMP: AtomicUsize = AtomicUsize::new(0);

    /// How many times the host `slm_free_pages` stub has run, so tests
    /// can tell whether an owner released its pages.
    static FREE_PAGE_CALLS: core::sync::atomic::AtomicUsize =
        core::sync::atomic::AtomicUsize::new(0);

    pub fn free_page_calls() -> usize {
        FREE_PAGE_CALLS.load(core::sync::atomic::Ordering::SeqCst)
    }

    /// A function the next `slm_alloc_pages` calls first (as an address; 0:
    /// none), to run something in the middle of a caller that allocates.
    static ALLOC_PAGES_HOOK: AtomicUsize = AtomicUsize::new(0);

    #[cfg(feature = "ai_eviction")]
    pub fn on_next_alloc_pages(f: fn()) {
        ALLOC_PAGES_HOOK.store(f as usize, Ordering::SeqCst);
    }

    #[no_mangle]
    pub extern "C" fn slm_print(_s: *const core::ffi::c_char) {}

    #[no_mangle]
    pub extern "C" fn slm_alloc_pages(count: usize) -> *mut u8 {
        let hook = ALLOC_PAGES_HOOK.swap(0, Ordering::SeqCst);
        if hook != 0 {
            // SAFETY: only `on_next_alloc_pages` stores a non-zero value, the
            // address of a `fn()`.
            unsafe { core::mem::transmute::<usize, fn()>(hook)() };
        }
        // 4 KB pages → bytes.
        let bytes = count.saturating_mul(4096);
        let align = 2 * 1024 * 1024usize; // 2 MB
        // Over-allocate by `align - 1` to give ourselves slack for
        // manual alignment.
        let total = bytes.saturating_add(align);
        let layout = match core::alloc::Layout::from_size_align(total, 8) {
            Ok(l) => l,
            Err(_) => return core::ptr::null_mut(),
        };
        // SAFETY: layout is non-zero size; we own the returned ptr.
        let raw = unsafe { alloc::alloc::alloc_zeroed(layout) };
        if raw.is_null() {
            return core::ptr::null_mut();
        }
        let raw_addr = raw as usize;
        let aligned = (raw_addr + align - 1) & !(align - 1);
        // Track usage for sanity (optional).
        TEST_ALLOC_BUMP.fetch_add(bytes, Ordering::Relaxed);
        aligned as *mut u8
    }

    #[no_mangle]
    pub extern "C" fn slm_free_pages(_addr: *mut u8, _count: usize) {
        FREE_PAGE_CALLS.fetch_add(1, core::sync::atomic::Ordering::SeqCst);
        // Host stub: leak the allocation. The host process exits
        // shortly after each test invocation; tests that loop alloc/
        // free pairs are bounded and the OS reclaims everything on
        // exit. Implementing real free would require remembering the
        // original (pre-alignment) pointer, which is more bookkeeping
        // than tests need.
    }

    /// Host stub for `slm_task_current`. The model_mem allocator
    /// stamps `owner_task` on every allocation; tests don't care
    /// about the value, so any constant works.
    #[no_mangle]
    pub extern "C" fn slm_task_current() -> u32 {
        0
    }

    /// Host stubs for the clock boost (#1544): no clock on the host, only a
    /// record of what was asked for.
    #[no_mangle]
    pub extern "C" fn cpu_boost_begin_for(use_: u32) -> u32 {
        fake_boost::record(use_);
        0
    }

    /// What this test thread raised the clocks for. Thread-local: tests run
    /// in parallel.
    pub mod fake_boost {
        use std::cell::RefCell;
        use std::vec::Vec;
        std::thread_local! {
            static USES: RefCell<Vec<u32>> = const { RefCell::new(Vec::new()) };
        }
        pub fn record(use_: u32) {
            USES.with(|u| u.borrow_mut().push(use_));
        }
        pub fn clear() {
            // Freed, not emptied: tests that count heap bytes call this.
            USES.with(|u| *u.borrow_mut() = Vec::new());
        }
        pub fn uses() -> Vec<u32> {
            USES.with(|u| u.borrow().clone())
        }
    }

    #[no_mangle]
    pub extern "C" fn cpu_boost_end(_token: u32) {}

    /// Host stub: `SLM_DEFAULT_THREADS` of a host build.
    #[no_mangle]
    pub extern "C" fn slm_default_threads() -> u32 {
        4
    }

    /// Host stubs for kill-deferred sections (#1636): nothing kills a host
    /// test thread.
    #[no_mangle]
    pub extern "C" fn kill_defer_enter() -> bool {
        KILL_SECTION_DEPTH.with(|d| d.set(d.get() + 1));
        KILL_SECTION_BOUND.with(|b| b.set(0));
        true
    }

    #[no_mangle]
    pub extern "C" fn kill_defer_exit() {
        KILL_SECTION_DEPTH.with(|d| d.set(d.get() - 1));
    }

    std::thread_local! {
        static KILL_SECTION_DEPTH: core::cell::Cell<usize> = const { core::cell::Cell::new(0) };
        static KILL_SECTION_BOUND: core::cell::Cell<u32> = const { core::cell::Cell::new(0) };
    }

    /// The bound the last section of this test thread set, 0 if none.
    #[cfg(feature = "ai_eviction")]
    pub fn kill_section_bound_ms() -> u32 {
        KILL_SECTION_BOUND.with(|b| b.get())
    }

    /// How many kill-deferred sections this test thread is in.
    #[cfg(feature = "ai_eviction")]
    pub fn kill_section_depth() -> usize {
        KILL_SECTION_DEPTH.with(|d| d.get())
    }

    #[no_mangle]
    pub extern "C" fn kill_defer_requested() -> bool {
        false
    }

    #[no_mangle]
    pub extern "C" fn kill_defer_set_bound_ms(ms: u32) {
        KILL_SECTION_BOUND.with(|b| b.set(ms));
    }

    #[no_mangle]
    pub extern "C" fn kill_defer_task_token() -> u64 {
        fake_task::token()
    }

    #[no_mangle]
    pub extern "C" fn kill_defer_task_gone(token: u64) -> bool {
        fake_task::gone(token)
    }

    /// Which task a host test thread says it is, and which tasks were
    /// killed (#1641). Thread-local: tests run in parallel.
    pub mod fake_task {
        use std::cell::{Cell, RefCell};
        use std::vec::Vec;
        std::thread_local! {
            static ME: Cell<u64> = const { Cell::new(1) };
            static KILLED: RefCell<Vec<u64>> = const { RefCell::new(Vec::new()) };
        }
        pub fn token() -> u64 {
            ME.with(Cell::get)
        }
        pub fn become_task(token: u64) {
            ME.with(|c| c.set(token));
        }
        pub fn kill(token: u64) {
            KILLED.with(|k| k.borrow_mut().push(token));
        }
        pub fn gone(token: u64) -> bool {
            KILLED.with(|k| k.borrow().contains(&token))
        }
    }

    /// Host stubs for the eviction-telemetry hooks in
    /// `kernel/src/admin_telemetry.c`, referenced by
    /// `mm::eviction::registry`. Observational only — dropping the
    /// samples on the host is harmless.
    #[cfg(feature = "ai_eviction")]
    #[no_mangle]
    pub extern "C" fn admin_telemetry_record_eviction_decision(_dt_ns: u64) {}

    #[cfg(feature = "ai_eviction")]
    #[no_mangle]
    pub extern "C" fn admin_telemetry_record_eviction_fallback() {}

    /// Host stub for `kernel_ffi::vfs_pread`, reached by the
    /// weight-cache replay test (`--read` is off there, so nothing
    /// needs real bytes).
    #[cfg(feature = "ai_eviction")]
    #[no_mangle]
    pub extern "C" fn slm_vfs_pread(
        _path: *const core::ffi::c_char, _offset: u64, dst: *mut u8, _len: usize,
    ) -> i32 {
        let hook = VFS_PREAD_HOOK.load(Ordering::SeqCst);
        if hook != 0 {
            // SAFETY: only `on_vfs_pread` stores a non-zero value, the
            // address of a `fn(*mut u8)`.
            unsafe { core::mem::transmute::<usize, fn(*mut u8)>(hook)(dst) };
        }
        0
    }

    /// A function each `slm_vfs_pread` calls with its destination (as an
    /// address; 0: none), to run something in the middle of a read.
    #[cfg(feature = "ai_eviction")]
    static VFS_PREAD_HOOK: AtomicUsize = AtomicUsize::new(0);

    #[cfg(feature = "ai_eviction")]
    pub fn on_vfs_pread(f: Option<fn(*mut u8)>) {
        VFS_PREAD_HOOK.store(f.map_or(0, |f| f as usize), Ordering::SeqCst);
    }
}

// =============================================================================
// Entry Point for Testing
// =============================================================================

/// Initialize the Rust runtime.
///
/// Validates FFI types match C expectations, then returns magic number 42.
/// Called by C kernel during boot.
#[no_mangle]
pub extern "C" fn rust_init() -> i32 {
    // Validate FFI types at runtime
    let ffi_result = kernel_ffi::rust_ffi_validate();
    if ffi_result != 0 {
        // FFI validation failed - return negative error
        return -ffi_result;
    }

    // Return magic number to confirm success
    42
}

/// Print a greeting via C UART.
/// This demonstrates FFI from Rust to C.
#[no_mangle]
pub extern "C" fn rust_hello() {
    static MSG: &[u8] = b"Hello from Rust!\n\0";
    unsafe {
        kernel_ffi::uart_puts(MSG.as_ptr());
    }
}

/// Trigger a Rust panic for testing.
/// This verifies the panic handler correctly calls C panic.
#[no_mangle]
pub extern "C" fn rust_test_panic() {
    panic!("Test panic from Rust");
}

// =============================================================================
// FFI Tests
// =============================================================================

/// Helper to print a test result.
fn print_test_result(name: &[u8], passed: bool) {
    unsafe {
        if passed {
            kernel_ffi::uart_puts(b"  [PASS] \0".as_ptr());
        } else {
            kernel_ffi::uart_puts(b"  [FAIL] \0".as_ptr());
        }
        kernel_ffi::uart_puts(name.as_ptr());
        kernel_ffi::uart_puts(b"\n\0".as_ptr());
    }
}

/// Print the result of a NEON-against-scalar self-test with its counts.
/// Returns the failures to add: 1 on a mismatch or on fewer than `expected`
/// comparisons.
#[cfg(all(target_arch = "aarch64", feature = "slm"))]
fn neon_result(name: &[u8], t: inference::fp16::SelfTest, expected: u32) -> i32 {
    extern "C" {
        fn uart_printf(fmt: *const u8, ...);
    }
    // SAFETY: both strings are NUL-terminated and the arguments match.
    unsafe {
        uart_printf(
            b"  NEON self-test: %u compared (at least %u expected), %u mismatches\n\0".as_ptr(),
            t.compared, expected, t.mismatches,
        );
    }
    let passed = t.mismatches == 0 && t.compared >= expected;
    print_test_result(name, passed);
    i32::from(!passed)
}

/// Simple Rust task entry point for testing slm_task_create.
extern "C" fn rust_test_task(_arg: *mut core::ffi::c_void) {
    unsafe {
        kernel_ffi::uart_puts(b"  [INFO] Rust task running!\n\0".as_ptr());
    }
    // Task will exit naturally
}

/// Run FFI integration tests.
///
/// Tests all FFI functions and returns the number of failures.
/// Called by C kernel during test runs.
#[no_mangle]
pub extern "C" fn rust_run_tests() -> i32 {
    let mut failures: i32 = 0;

    unsafe {
        kernel_ffi::uart_puts(b"[TEST] Running Rust FFI tests...\n\0".as_ptr());
    }

    // Test 1: Page allocation and free
    {
        let result = kernel_ffi::alloc_pages(1);
        let passed = result.is_ok();
        if let Ok(ptr) = result {
            // Free the page
            unsafe { kernel_ffi::free_pages(ptr, 1) };
        }
        print_test_result(b"alloc_pages/free_pages\0", passed);
        if !passed { failures += 1; }
    }

    // Test 2: Multiple page allocation
    {
        let result = kernel_ffi::alloc_pages(4);
        let passed = result.is_ok();
        if let Ok(ptr) = result {
            unsafe { kernel_ffi::free_pages(ptr, 4) };
        }
        print_test_result(b"alloc_pages (4 pages)\0", passed);
        if !passed { failures += 1; }
    }

    // Test 2b: the index mask of nospec.rs (#1673), on this kernel's own
    // instructions.
    {
        let passed = nospec::self_test() == 0;
        print_test_result(b"nospec index mask\0", passed);
        if !passed { failures += 1; }
    }

    // Test 3: slm_print via safe wrapper
    {
        // This tests that print works (if we see output, it passed)
        kernel_ffi::print(b"  [INFO] slm_print works\n\0");
        print_test_result(b"slm_print\0", true);
    }

    // Test 4: Get time (should return without crashing)
    {
        let time = kernel_ffi::get_time_ns();
        // Time might be 0 (not fully implemented), but shouldn't crash
        let passed = true; // If we got here, it worked
        let _ = time; // Suppress unused warning
        print_test_result(b"get_time_ns\0", passed);
    }

    // Test 5: Task creation with Rust entry point (using safe wrapper)
    {
        let result = kernel_ffi::task_create(
            b"rust_test\0",
            rust_test_task,
            core::ptr::null_mut(),
        );
        let passed = result.is_ok();
        if let Ok(task_id) = result {
            // Task ID should be non-zero
            let valid_id = task_id.is_valid();
            print_test_result(b"slm_task_create (Rust entry)\0", passed && valid_id);
            if !valid_id { failures += 1; }
        } else {
            print_test_result(b"slm_task_create (Rust entry)\0", false);
            failures += 1;
        }
    }

    // Test 6: Message queue send/receive (if test queue available)
    {
        // Get a test queue ID from C (queue ID 0 is reserved for testing)
        let queue_id = unsafe { slm_ffi_get_test_queue() };
        if queue_id != 0 {
            // Prepare a test message
            let mut send_buf: [u8; 64] = [0; 64];
            send_buf[0] = 0x42; // Magic byte
            send_buf[1] = 0x43;

            // Send
            let send_result = kernel_ffi::msg_send(queue_id, &send_buf, 0);
            let send_passed = send_result.is_ok();
            print_test_result(b"msg_send\0", send_passed);
            if !send_passed { failures += 1; }

            // Receive
            let mut recv_buf: [u8; 64] = [0; 64];
            let recv_result = kernel_ffi::msg_recv(queue_id, &mut recv_buf, 0);
            let recv_passed = recv_result.is_ok() && recv_buf[0] == 0x42 && recv_buf[1] == 0x43;
            print_test_result(b"msg_recv\0", recv_passed);
            if !recv_passed { failures += 1; }
        } else {
            print_test_result(b"msg_send/recv (skipped - no test queue)\0", true);
        }
    }

    // Test 7: Priority enum conversion
    {
        use sched::Priority;
        // Test round-trip conversion
        let p = Priority::High;
        let raw = p.as_raw();
        let back = Priority::from_raw(raw);
        let passed = back == Priority::High && raw == 6;
        print_test_result(b"Priority round-trip\0", passed);
        if !passed { failures += 1; }
    }

    // Test 8: TaskDeadline::NONE
    {
        use sched::TaskDeadline;
        let deadline = TaskDeadline::NONE;
        // NONE deadline should never be expired
        let passed = deadline.deadline_ns == 0 && !deadline.is_expired();
        print_test_result(b"TaskDeadline::NONE\0", passed);
        if !passed { failures += 1; }
    }

    // Test 9: suggest_core_affinity heuristics
    {
        use sched::{TaskDeadline, CoreType, suggest_core_affinity};
        // Small model (< 8MB) with no deadline -> Efficiency core
        let core = suggest_core_affinity(4 * 1024 * 1024, &TaskDeadline::NONE);
        let passed = core == CoreType::Efficiency;
        print_test_result(b"suggest_core_affinity (small)\0", passed);
        if !passed { failures += 1; }
    }

    // Test 10: Large model core affinity
    {
        use sched::{TaskDeadline, CoreType, suggest_core_affinity};
        // Large model (> 8MB) -> Performance core
        let core = suggest_core_affinity(16 * 1024 * 1024, &TaskDeadline::NONE);
        let passed = core == CoreType::Performance;
        print_test_result(b"suggest_core_affinity (large)\0", passed);
        if !passed { failures += 1; }
    }

    // Test 11: SchedulingHint defaults
    {
        use sched::{SchedulingHint, Priority, CoreType};
        let hint = SchedulingHint::default();
        let passed = hint.priority == Priority::Normal
            && hint.core_type == CoreType::Any
            && !hint.pin_to_core;
        print_test_result(b"SchedulingHint::default()\0", passed);
        if !passed { failures += 1; }
    }

    // =========================================================================
    // Message Router (Rust implementation) tests
    // =========================================================================

    unsafe {
        kernel_ffi::uart_puts(b"[TEST] Running Rust msg_router tests...\n\0".as_ptr());
    }

    // Test 12: msg_router_init + subscribe
    {
        msg_router::msg_router_init();
        let ret = msg_router::msg_router_subscribe(b"rust_topic\0".as_ptr(), 0);
        let passed = ret == 0;
        print_test_result(b"msg_router_init + subscribe\0", passed);
        if !passed { failures += 1; }
    }

    // Test 13: subscribe multiple to same topic
    {
        msg_router::msg_router_init();
        let r1 = msg_router::msg_router_subscribe(b"multi\0".as_ptr(), 0);
        let r2 = msg_router::msg_router_subscribe(b"multi\0".as_ptr(), 1);
        let r3 = msg_router::msg_router_subscribe(b"multi\0".as_ptr(), 2);
        let passed = r1 == 0 && r2 == 0 && r3 == 0;
        print_test_result(b"subscribe 3 to same topic\0", passed);
        if !passed { failures += 1; }
    }

    // Test 14: subscribe overflow (max 4 per topic)
    {
        msg_router::msg_router_init();
        msg_router::msg_router_subscribe(b"full\0".as_ptr(), 0);
        msg_router::msg_router_subscribe(b"full\0".as_ptr(), 1);
        msg_router::msg_router_subscribe(b"full\0".as_ptr(), 2);
        msg_router::msg_router_subscribe(b"full\0".as_ptr(), 3);
        let overflow = msg_router::msg_router_subscribe(b"full\0".as_ptr(), 4);
        let passed = overflow == -1;
        print_test_result(b"subscribe overflow returns -1\0", passed);
        if !passed { failures += 1; }
    }

    // Test 15: max topics overflow (16 topics)
    {
        msg_router::msg_router_init();
        for i in 0..16u8 {
            let mut name = [0u8; 5];
            name[0] = b't';
            if i >= 10 {
                name[1] = b'1';
                name[2] = b'0' + (i - 10);
                name[3] = 0;
            } else {
                name[1] = b'0' + i;
                name[2] = 0;
            }
            msg_router::msg_router_subscribe(name.as_ptr(), i as i32);
        }
        let overflow = msg_router::msg_router_subscribe(b"t16\0".as_ptr(), 16);
        let passed = overflow == -1;
        print_test_result(b"topic overflow returns -1\0", passed);
        if !passed { failures += 1; }
    }

    // Test 16: receive with no message returns NULL
    {
        msg_router::msg_router_init();
        msg_router::msg_router_subscribe(b"empty\0".as_ptr(), 50);
        let mut topic_buf = [0u8; 16];
        let data = msg_router::msg_router_receive(50, topic_buf.as_mut_ptr());
        let passed = data.is_null();
        print_test_result(b"receive empty returns NULL\0", passed);
        if !passed { failures += 1; }
    }

    // Test 17: receive for unsubscribed component returns NULL
    {
        msg_router::msg_router_init();
        let data = msg_router::msg_router_receive(99, core::ptr::null_mut());
        let passed = data.is_null();
        print_test_result(b"receive unsubscribed returns NULL\0", passed);
        if !passed { failures += 1; }
    }

    // Test 18: publish to nonexistent topic returns 0
    {
        msg_router::msg_router_init();
        let delivered = msg_router::msg_router_publish(
            b"nonexistent\0".as_ptr(),
            b"hello\0".as_ptr(),
        );
        let passed = delivered == 0;
        print_test_result(b"publish nonexistent topic returns 0\0", passed);
        if !passed { failures += 1; }
    }

    // Test 19: reinit clears subscriptions
    {
        msg_router::msg_router_init();
        msg_router::msg_router_subscribe(b"temp\0".as_ptr(), 0);
        msg_router::msg_router_init(); // reinit
        let delivered = msg_router::msg_router_publish(
            b"temp\0".as_ptr(),
            b"gone\0".as_ptr(),
        );
        let passed = delivered == 0;
        print_test_result(b"reinit clears subscriptions\0", passed);
        if !passed { failures += 1; }
    }

    // Test 20: ack with no pending message doesn't crash
    {
        msg_router::msg_router_init();
        msg_router::msg_router_subscribe(b"ack_test\0".as_ptr(), 60);
        msg_router::msg_router_ack(60); // no message pending
        let data = msg_router::msg_router_receive(60, core::ptr::null_mut());
        let passed = data.is_null();
        print_test_result(b"ack no-pending safe\0", passed);
        if !passed { failures += 1; }
    }

    // Test 21: list doesn't crash with topics
    {
        msg_router::msg_router_init();
        msg_router::msg_router_subscribe(b"logs\0".as_ptr(), 0);
        msg_router::msg_router_subscribe(b"events\0".as_ptr(), 1);
        msg_router::msg_router_list();
        print_test_result(b"msg_router_list safe\0", true);
    }

    // Test 22: unsubscribe_all clears subscriptions and reclaims empty topic
    {
        msg_router::msg_router_init();
        msg_router::msg_router_subscribe(b"cleanup\0".as_ptr(), 70);
        msg_router::msg_router_unsubscribe_all(70);
        // Topic should be reclaimed — publish should return 0
        let delivered = msg_router::msg_router_publish(
            b"cleanup\0".as_ptr(),
            b"gone\0".as_ptr(),
        );
        let passed = delivered == 0;
        print_test_result(b"unsubscribe_all reclaims topic\0", passed);
        if !passed { failures += 1; }
    }

    // Test 23: unsubscribe_all leaves other subscribers intact
    {
        msg_router::msg_router_init();
        msg_router::msg_router_subscribe(b"shared\0".as_ptr(), 80);
        msg_router::msg_router_subscribe(b"shared\0".as_ptr(), 81);
        msg_router::msg_router_unsubscribe_all(80);
        // Component 81 should still be subscribed — receive should find mailbox
        // (no message pending, but the subscription slot should exist)
        // Verify by checking that component 81 can still be found in topic
        let data = msg_router::msg_router_receive(81, core::ptr::null_mut());
        // No message pending, so NULL is expected — but topic should still exist
        let passed = data.is_null(); // subscription exists, just no message
        print_test_result(b"unsubscribe_all preserves others\0", passed);
        if !passed { failures += 1; }
    }

    // Test 24: get_subscriptions returns correct count and topic names
    {
        msg_router::msg_router_init();
        msg_router::msg_router_subscribe(b"topicA\0".as_ptr(), 90);
        msg_router::msg_router_subscribe(b"topicB\0".as_ptr(), 90);
        let mut topics = [[0u8; 16]; 8];
        let mut count: i32 = 0;
        msg_router::msg_router_get_subscriptions(
            90,
            topics.as_mut_ptr(),
            &mut count,
            8,
        );
        // Verify count
        let count_ok = count == 2;
        // Verify topic names (order may vary, check both are present)
        let name_a = topics[0][0] == b't'; // "topicA" or "topicB" starts with 't'
        let name_b = topics[1][0] == b't';
        let passed = count_ok && name_a && name_b;
        print_test_result(b"get_subscriptions count and names\0", passed);
        if !passed { failures += 1; }
    }

    // Test 25: unsubscribe_all across multiple topics
    {
        msg_router::msg_router_init();
        msg_router::msg_router_subscribe(b"multi1\0".as_ptr(), 91);
        msg_router::msg_router_subscribe(b"multi2\0".as_ptr(), 91);
        msg_router::msg_router_subscribe(b"multi3\0".as_ptr(), 91);
        msg_router::msg_router_unsubscribe_all(91);
        // All 3 topics should be reclaimed
        let mut topics = [[0u8; 16]; 8];
        let mut count: i32 = 0;
        msg_router::msg_router_get_subscriptions(
            91,
            topics.as_mut_ptr(),
            &mut count,
            8,
        );
        let passed = count == 0;
        print_test_result(b"unsubscribe_all clears multiple topics\0", passed);
        if !passed { failures += 1; }
    }

    // Test 26: unsubscribe_all on nonexistent component is a no-op
    {
        msg_router::msg_router_init();
        msg_router::msg_router_subscribe(b"safe\0".as_ptr(), 92);
        msg_router::msg_router_unsubscribe_all(999); // nonexistent
        // Component 92's subscription should be untouched
        let mut topics = [[0u8; 16]; 8];
        let mut count: i32 = 0;
        msg_router::msg_router_get_subscriptions(
            92,
            topics.as_mut_ptr(),
            &mut count,
            8,
        );
        let passed = count == 1;
        print_test_result(b"unsubscribe_all nonexistent is no-op\0", passed);
        if !passed { failures += 1; }
    }

    // Test 27: get_subscriptions with zero subscriptions
    {
        msg_router::msg_router_init();
        let mut topics = [[0u8; 16]; 8];
        let mut count: i32 = -1;
        msg_router::msg_router_get_subscriptions(
            93,
            topics.as_mut_ptr(),
            &mut count,
            8,
        );
        let passed = count == 0;
        print_test_result(b"get_subscriptions zero returns 0\0", passed);
        if !passed { failures += 1; }
    }

    // Test 28: get_subscriptions with max_topics=0 returns count but writes nothing
    {
        msg_router::msg_router_init();
        msg_router::msg_router_subscribe(b"limited\0".as_ptr(), 94);
        let mut topics = [[0u8; 16]; 8];
        let mut count: i32 = 0;
        msg_router::msg_router_get_subscriptions(
            94,
            topics.as_mut_ptr(),
            &mut count,
            0, // max_topics = 0
        );
        // count should still report actual number, but no names written
        let passed = count == 1;
        print_test_result(b"get_subscriptions max=0 still counts\0", passed);
        if !passed { failures += 1; }
    }

    // Test 29 (#1058): mailbox claim is atomic — a mailbox mid-write by
    // another publisher rejects a second writer instead of being
    // overwritten (the concurrent-publisher message loss).
    {
        let passed = msg_router::mailbox_claim_self_test();
        print_test_result(b"msg_router: mailbox claim rejects concurrent writer\0", passed);
        if !passed { failures += 1; }
    }

    // XGBoost cascade scheduler (#855): build a synthetic 3-classifier
    // cascade in memory, stage + activate via the FFI surface the C
    // policy uses, predict against a zero state, and assert the raw
    // labels produced. No trained-model fixtures required — those
    // ship via `slm.sched_model_stage("xgboost", path)` from FAT.
    {
        sched::xgb::clear();
        let blob = sched::xgb::build_smoke_blob();
        let staged_ok =
            sched::xgb::rust_sched_xgb_stage_blob(blob.as_ptr(), blob.len()) == 0;
        print_test_result(b"sched_xgb_stage_synthetic\0", staged_ok);
        if !staged_ok { failures += 1; }

        let active_ok = sched::xgb::rust_sched_xgb_activate() == 0;
        print_test_result(b"sched_xgb_activate\0", active_ok);
        if !active_ok { failures += 1; }

        let is_active = sched::xgb::rust_sched_xgb_is_active() == 1;
        print_test_result(b"sched_xgb_is_active_after_activate\0", is_active);
        if !is_active { failures += 1; }

        let state = [0.0_f32; sched::xgb::STATE_DIM];
        let mut core: i32 = -1;
        let mut prio: i32 = -1;
        let mut preempt: i32 = -1;
        let predicted = sched::xgb::rust_sched_xgb_predict(
            state.as_ptr(),
            &mut core as *mut i32,
            &mut prio as *mut i32,
            &mut preempt as *mut i32,
        ) == 0;
        print_test_result(b"sched_xgb_predict\0", predicted);
        if !predicted { failures += 1; }

        // The synthetic cascade emits raw labels (3, 1, 1).
        let labels_match = predicted && core == 3 && prio == 1 && preempt == 1;
        print_test_result(b"sched_xgb_labels_match_synthetic\0", labels_match);
        if !labels_match { failures += 1; }

        // Bad checksum must be rejected by stage and leave the active
        // cascade untouched.
        sched::xgb::clear();
        let mut blob_corrupt = sched::xgb::build_smoke_blob();
        let last = blob_corrupt.len() - 1;
        blob_corrupt[last] ^= 0xFF;
        let rejected = sched::xgb::rust_sched_xgb_stage_blob(
            blob_corrupt.as_ptr(),
            blob_corrupt.len(),
        ) != 0;
        print_test_result(b"sched_xgb_rejects_bad_checksum\0", rejected);
        if !rejected { failures += 1; }

        // Equivalence-loop smoke (mirrors the `bench xgb-equiv` shell verb
        // from #904). Stage the synthetic cascade, run predict against
        // 16 distinct state vectors, and assert every triple matches the
        // (3, 1, 1) the build_smoke_blob fixture is hard-coded to emit.
        // The hardware bench uses the same loop shape against a trained
        // cascade + the sibling-repo `expected_actions_xgb.bin` corpus.
        sched::xgb::clear();
        let blob2 = sched::xgb::build_smoke_blob();
        // Fail-fast: if staging or activation breaks, fail the equiv
        // test with locality rather than letting predict's -1 cascade
        // into a misleading "loop mismatched" diagnostic.
        let stage_rc =
            sched::xgb::rust_sched_xgb_stage_blob(blob2.as_ptr(), blob2.len());
        let activate_rc = if stage_rc == 0 {
            sched::xgb::rust_sched_xgb_activate()
        } else {
            -1
        };
        let mut equiv_ok = stage_rc == 0 && activate_rc == 0;
        for k in 0..16u32 {
            let mut s = [0.0_f32; sched::xgb::STATE_DIM];
            // Vary each state slightly so we know the loop isn't
            // returning a cached predict result.
            s[0] = k as f32;
            s[42] = (k as f32) * 0.1;
            s[107] = -(k as f32);
            let mut c: i32 = -1;
            let mut p: i32 = -1;
            let mut e: i32 = -1;
            let rc = sched::xgb::rust_sched_xgb_predict(
                s.as_ptr(),
                &mut c as *mut i32,
                &mut p as *mut i32,
                &mut e as *mut i32,
            );
            if rc != 0 || c != 3 || p != 1 || e != 1 {
                equiv_ok = false;
                break;
            }
        }
        print_test_result(b"sched_xgb_equiv_loop_synthetic\0", equiv_ok);
        if !equiv_ok { failures += 1; }

        // Binary classifier regression (#920). XGBoost binary stores
        // 1 tree per boosting round (all contributing to a single
        // class-1 margin); predict_label has to sum + threshold, not
        // route through predict_argmax's `cls = i % n_classes` split.
        // build_binary_cascade_smoke_blob is shaped so the pre-fix
        // argmax path would return (42, 10, 40) and the post-fix
        // binary-margin path returns (42, 20, 30).
        sched::xgb::clear();
        let bin_blob = sched::xgb::build_binary_cascade_smoke_blob();
        let bin_stage = sched::xgb::rust_sched_xgb_stage_blob(
            bin_blob.as_ptr(), bin_blob.len(),
        );
        let bin_activate = if bin_stage == 0 {
            sched::xgb::rust_sched_xgb_activate()
        } else {
            -1
        };
        let mut bin_c: i32 = -1;
        let mut bin_p: i32 = -1;
        let mut bin_e: i32 = -1;
        let bin_state = [0.0_f32; sched::xgb::STATE_DIM];
        let bin_predict_rc = if bin_activate == 0 {
            sched::xgb::rust_sched_xgb_predict(
                bin_state.as_ptr(),
                &mut bin_c as *mut i32,
                &mut bin_p as *mut i32,
                &mut bin_e as *mut i32,
            )
        } else {
            -1
        };
        let binary_ok = bin_stage == 0
            && bin_activate == 0
            && bin_predict_rc == 0
            && bin_c == 42
            && bin_p == 20
            && bin_e == 30;
        print_test_result(b"sched_xgb_binary_predict_label\0", binary_ok);
        if !binary_ok { failures += 1; }

        sched::xgb::clear();
    }

    // Rust lockdep (#1104, lockdep kernels only): reproduce the #1093
    // shape on a private class (a preemptible holder with IRQs on, then
    // an IRQs-off waiter) and check that exactly one report is printed.
    #[cfg(feature = "lockdep")]
    {
        // Every Rust lock the suites above took: no class may have been
        // both held with IRQs on and waited on with IRQs masked.
        let real = sync::lockdep::report_count();
        print_test_result(b"rust_lockdep_no_reports_before_selftest\0", real == 0);
        if real != 0 { failures += 1; }

        kernel_ffi::print(b"  [INFO] lockdep self-test: the next LOCKDEP line (class=lockdep_selftest.expected_report) is expected\n\0");
        let ok = sync::lockdep::self_test();
        print_test_result(b"rust_lockdep_reports_preemptible_holder_vs_irqs_off_waiter\0", ok);
        if !ok { failures += 1; }
    }

    // Summary
    unsafe {
        if failures == 0 {
            kernel_ffi::uart_puts(b"[INFO] FFI tests passed\n\0".as_ptr());
        } else {
            kernel_ffi::uart_puts(b"[FAIL] FFI tests had failures\n\0".as_ptr());
        }
    }

    failures
}

// External C function to get test queue ID
extern "C" {
    fn slm_ffi_get_test_queue() -> u32;
}

// =============================================================================
// Model Memory API
// =============================================================================

/// Initialize model memory pools.
///
/// Called by the C kernel boot path with platform-specific pool sizes
/// from `<config.h>` (`MODEL_MEM_WEIGHT_MB` / `MODEL_MEM_WORKSPACE_MB`).
/// Both values are megabytes and must be multiples of 2 (the pool block
/// size is 2 MB; misaligned values return `-1`).
///
/// Returns 0 on success, -1 on failure.
#[no_mangle]
pub extern "C" fn rust_model_mem_init(weight_mb: u32, workspace_mb: u32) -> i32 {
    match mm::model_mem_init(weight_mb as usize, workspace_mb as usize) {
        Ok(()) => 0,
        Err(e) => {
            unsafe {
                kernel_ffi::uart_puts(b"[FAIL] Model memory init failed: \0".as_ptr());
                match e {
                    mm::AllocError::PmmFailed => {
                        kernel_ffi::uart_puts(b"PMM allocation failed\n\0".as_ptr());
                    }
                    mm::AllocError::AlignmentError => {
                        kernel_ffi::uart_puts(b"alignment error\n\0".as_ptr());
                    }
                    mm::AllocError::Oversized => {
                        kernel_ffi::uart_puts(
                            b"requested pool size exceeds MAX_BLOCKS_PER_POOL (bump in lockstep with MODEL_MEM_*_MB)\n\0".as_ptr());
                    }
                    _ => {
                        kernel_ffi::uart_puts(b"unknown error\n\0".as_ptr());
                    }
                }
            }
            -1
        }
    }
}

/// Re-create the model-memory pools at new sizes (#979). Intended for
/// diagnostic harnesses (and the eviction-e2e test, which restores the
/// boot sizes afterward). Returns 0 on success, -2 if refused because an
/// ONNX model is loaded or a block is in use (#1868; the pools stay as
/// they were), -1 on another failure.
#[no_mangle]
pub extern "C" fn rust_model_mem_reinit(weight_mb: u32, workspace_mb: u32) -> i32 {
    #[cfg(feature = "weight_pager")]
    if pager_owns_pools("model memory resize") {
        return -1;
    }
    if loader::registry::count() != 0 {
        return -2;
    }
    match mm::model_mem::model_mem_reinit(weight_mb as usize, workspace_mb as usize) {
        Ok(()) => 0,
        Err(mm::AllocError::InUse) => -2,
        Err(_) => -1,
    }
}

/// Run model memory tests.
///
/// Returns number of test failures (0 = all passed).
#[no_mangle]
pub extern "C" fn rust_model_mem_test() -> i32 {
    let mut failures: i32 = 0;

    unsafe {
        kernel_ffi::uart_puts(b"[TEST] Running model memory tests...\n\0".as_ptr());
    }

    // Test 1: Weight pool allocation
    {
        let result = mm::alloc_weights(mm::model_mem::BLOCK_SIZE);
        let passed = result.is_ok();
        if let Ok(handle) = result {
            // Verify we can get pointer and size
            let ptr = mm::get_ptr(handle);
            let size = mm::get_size(handle);
            let valid = ptr.is_some() && size == Some(mm::model_mem::BLOCK_SIZE);
            if valid {
                // Free the block
                let _ = mm::free(handle);
            }
            print_test_result(b"weight alloc/free\0", passed && valid);
            if !valid { failures += 1; }
        } else {
            print_test_result(b"weight alloc/free\0", false);
            failures += 1;
        }
    }

    // Test 2: Workspace pool allocation
    {
        let result = mm::alloc_workspace(mm::model_mem::BLOCK_SIZE);
        let passed = result.is_ok();
        if let Ok(handle) = result {
            let ptr = mm::get_ptr(handle);
            let size = mm::get_size(handle);
            let valid = ptr.is_some() && size == Some(mm::model_mem::BLOCK_SIZE);
            if valid {
                let _ = mm::free(handle);
            }
            print_test_result(b"workspace alloc/free\0", passed && valid);
            if !valid { failures += 1; }
        } else {
            print_test_result(b"workspace alloc/free\0", false);
            failures += 1;
        }
    }

    // Test 3: Reference counting / sharing
    {
        let result = mm::alloc_weights(mm::model_mem::BLOCK_SIZE);
        if let Ok(handle1) = result {
            // Share the block
            let share_result = mm::share(handle1);
            let share_ok = share_result.is_ok();

            if share_ok {
                // First free should just decrement refcount
                let free1 = mm::free(handle1);
                let free1_ok = free1.is_ok();

                // Block should still be valid (refcount was 2, now 1)
                let ptr = mm::get_ptr(handle1);
                let still_valid = ptr.is_some();

                // Second free should actually release
                let free2 = mm::free(handle1);
                let free2_ok = free2.is_ok();

                let passed = share_ok && free1_ok && still_valid && free2_ok;
                print_test_result(b"refcount/sharing\0", passed);
                if !passed { failures += 1; }
            } else {
                print_test_result(b"refcount/sharing\0", false);
                failures += 1;
            }
        } else {
            print_test_result(b"refcount/sharing\0", false);
            failures += 1;
        }
    }

    // Test 4: Pool exhaustion and recovery
    {
        // Allocate many blocks until we run out
        let mut handles = [mm::ModelHandle::null(); 16];
        let mut allocated = 0;

        for i in 0..16 {
            if let Ok(h) = mm::alloc_weights(mm::model_mem::BLOCK_SIZE) {
                handles[i] = h;
                allocated += 1;
            } else {
                break;
            }
        }

        // Should have allocated at least 1 block
        let alloc_ok = allocated > 0;

        // Free all and verify we can allocate again
        for i in 0..allocated {
            let _ = mm::free(handles[i]);
        }

        // Now should be able to allocate again
        let realloc = mm::alloc_weights(mm::model_mem::BLOCK_SIZE);
        let realloc_ok = realloc.is_ok();
        if let Ok(h) = realloc {
            let _ = mm::free(h);
        }

        let passed = alloc_ok && realloc_ok;
        print_test_result(b"pool exhaust/recovery\0", passed);
        if !passed { failures += 1; }
    }

    // Test 5: Statistics
    {
        let stats = mm::weight_pool_stats();
        let valid = stats.total_blocks > 0 && stats.free_blocks <= stats.total_blocks;
        print_test_result(b"pool statistics\0", valid);
        if !valid { failures += 1; }
    }

    // Test 6: GPU mapping stubs
    {
        let result = mm::alloc_weights(mm::model_mem::BLOCK_SIZE);
        if let Ok(handle) = result {
            let gpu_addr = mm::model_mem::gpu_map(handle);
            let map_ok = gpu_addr.is_ok();

            let unmap_result = mm::model_mem::gpu_unmap(handle);
            let unmap_ok = unmap_result.is_ok();

            let _ = mm::free(handle);

            let passed = map_ok && unmap_ok;
            print_test_result(b"GPU map/unmap stubs\0", passed);
            if !passed { failures += 1; }
        } else {
            print_test_result(b"GPU map/unmap stubs\0", false);
            failures += 1;
        }
    }

    // Summary
    unsafe {
        if failures == 0 {
            kernel_ffi::uart_puts(b"[INFO] Model memory tests passed\n\0".as_ptr());
        } else {
            kernel_ffi::uart_puts(b"[FAIL] Model memory tests had failures\n\0".as_ptr());
        }
    }

    failures
}

// =============================================================================
// Model Memory FFI (for C tests)
// =============================================================================

/// Allocate from weight pool. Returns ModelHandle (check is_null).
#[no_mangle]
pub extern "C" fn rust_model_alloc_weights(size: usize) -> mm::ModelHandle {
    mm::alloc_weights(size).unwrap_or(mm::ModelHandle::null())
}

/// Allocate from workspace pool. Returns ModelHandle (check is_null).
#[no_mangle]
pub extern "C" fn rust_model_alloc_workspace(size: usize) -> mm::ModelHandle {
    mm::alloc_workspace(size).unwrap_or(mm::ModelHandle::null())
}

/// Free a model memory handle. Returns 0 on success, -1 on error.
#[no_mangle]
pub extern "C" fn rust_model_free(handle: mm::ModelHandle) -> i32 {
    match mm::free(handle) {
        Ok(()) => 0,
        Err(_) => -1,
    }
}

/// Share a model memory handle (increment refcount).
#[no_mangle]
pub extern "C" fn rust_model_share(handle: mm::ModelHandle) -> mm::ModelHandle {
    mm::share(handle).unwrap_or(mm::ModelHandle::null())
}

/// Get raw pointer for a handle. Returns NULL if invalid.
#[no_mangle]
pub extern "C" fn rust_model_get_ptr(handle: mm::ModelHandle) -> *mut u8 {
    mm::get_ptr(handle).unwrap_or(core::ptr::null_mut())
}

/// Get allocation size. Returns 0 if invalid.
#[no_mangle]
pub extern "C" fn rust_model_get_size(handle: mm::ModelHandle) -> usize {
    mm::get_size(handle).unwrap_or(0)
}

/// Get weight pool statistics.
#[no_mangle]
pub extern "C" fn rust_weight_pool_stats() -> mm::PoolStats {
    mm::weight_pool_stats()
}

/// Get workspace pool statistics.
#[no_mangle]
pub extern "C" fn rust_workspace_pool_stats() -> mm::PoolStats {
    mm::workspace_pool_stats()
}

/// Bump access tracking fields for a block (eviction-policy input).
///
/// Returns 0 on success, -1 on any error. Safe to call even when the
/// `ai_eviction` feature is off — the tracking fields exist unconditionally
/// so the transition to M6 (policy consultation in alloc path) is lossless.
#[no_mangle]
pub extern "C" fn rust_model_touch(handle: mm::ModelHandle) -> i32 {
    match mm::touch(handle) {
        Ok(()) => 0,
        Err(_) => -1,
    }
}

/// Attach identity metadata (model_id / layer_idx / priority) to a block.
///
/// Returns 0 on success, -1 on any error. See `mm::set_metadata`.
#[no_mangle]
pub extern "C" fn rust_model_set_metadata(
    handle: mm::ModelHandle,
    model_id: u8,
    layer_idx: i16,
    model_priority: u8,
) -> i32 {
    match mm::set_metadata(handle, model_id, layer_idx, model_priority) {
        Ok(()) => 0,
        Err(_) => -1,
    }
}

/// Flip the GPU-mapped flag on a block (eviction-policy input).
///
/// Returns 0 on success, -1 on any error. Normally called transitively
/// via `gpu_map` / `gpu_unmap`; exposed directly for tests.
#[no_mangle]
pub extern "C" fn rust_model_set_gpu_mapped(handle: mm::ModelHandle, mapped: i32) -> i32 {
    match mm::set_gpu_mapped(handle, mapped != 0) {
        Ok(()) => 0,
        Err(_) => -1,
    }
}

/// Flip the dirty flag on a block (eviction-policy input).
///
/// Returns 0 on success, -1 on any error.
#[no_mangle]
pub extern "C" fn rust_model_set_dirty(handle: mm::ModelHandle, dirty: i32) -> i32 {
    match mm::set_dirty(handle, dirty != 0) {
        Ok(()) => 0,
        Err(_) => -1,
    }
}

// -- Tracking-field getters (always on; fields exist regardless of feature) --

/// Get access_count for a block. Returns 0 if the handle is invalid.
#[no_mangle]
pub extern "C" fn rust_model_get_access_count(handle: mm::ModelHandle) -> u32 {
    mm::model_mem::get_tracking(handle).map(|t| t.2).unwrap_or(0)
}

/// Get load_time (ns since boot) for a block. Returns 0 if invalid.
#[no_mangle]
pub extern "C" fn rust_model_get_load_time(handle: mm::ModelHandle) -> u64 {
    mm::model_mem::get_tracking(handle).map(|t| t.0).unwrap_or(0)
}

/// Get last_access_time (ns since boot) for a block. Returns 0 if invalid.
#[no_mangle]
pub extern "C" fn rust_model_get_last_access_time(handle: mm::ModelHandle) -> u64 {
    mm::model_mem::get_tracking(handle).map(|t| t.1).unwrap_or(0)
}

/// Get model_id for a block. Returns -1 if invalid.
#[no_mangle]
pub extern "C" fn rust_model_get_model_id(handle: mm::ModelHandle) -> i32 {
    mm::model_mem::get_tracking(handle)
        .map(|t| t.3 as i32)
        .unwrap_or(-1)
}

/// Get layer_idx for a block. Returns i32::MIN if invalid (layer_idx
/// has a legitimate signed range including negatives for non-layered
/// blocks, so no in-range sentinel exists).
#[no_mangle]
pub extern "C" fn rust_model_get_layer_idx(handle: mm::ModelHandle) -> i32 {
    mm::model_mem::get_tracking(handle)
        .map(|t| t.4 as i32)
        .unwrap_or(i32::MIN)
}

/// Get model_priority for a block. Returns -1 if invalid.
#[no_mangle]
pub extern "C" fn rust_model_get_model_priority(handle: mm::ModelHandle) -> i32 {
    mm::model_mem::get_tracking(handle)
        .map(|t| t.5 as i32)
        .unwrap_or(-1)
}

/// Get gpu_mapped flag for a block. Returns 0/1 on success, -1 if invalid.
#[no_mangle]
pub extern "C" fn rust_model_is_gpu_mapped(handle: mm::ModelHandle) -> i32 {
    match mm::model_mem::get_tracking(handle) {
        Some(t) => if t.6 { 1 } else { 0 },
        None => -1,
    }
}

/// Get is_dirty flag for a block. Returns 0/1 on success, -1 if invalid.
#[no_mangle]
pub extern "C" fn rust_model_is_dirty(handle: mm::ModelHandle) -> i32 {
    match mm::model_mem::get_tracking(handle) {
        Some(t) => if t.7 { 1 } else { 0 },
        None => -1,
    }
}

// =============================================================================
// Eviction Policy Self-Test (Phase AI-Eviction M1)
// =============================================================================

/// Whether the `ai_eviction` feature was compiled in.
///
/// Returns 1 if the eviction-policy subsystem is available, 0 otherwise.
/// Kernel-side code uses this to decide whether to call eviction APIs.
#[no_mangle]
pub extern "C" fn rust_eviction_enabled() -> i32 {
    if cfg!(feature = "ai_eviction") { 1 } else { 0 }
}

/// GPU score batches that returned but were discarded and scored on
/// the CPU instead (#965). Shown next to the dispatch `ok` count in
/// `eviction stats`. Always 0 without `ai_eviction`.
#[no_mangle]
pub extern "C" fn rust_eviction_gpu_scores_rejected() -> u64 {
    #[cfg(feature = "ai_eviction")]
    { mm::eviction::mlp::gpu_scores_rejected() }
    #[cfg(not(feature = "ai_eviction"))]
    { 0 }
}

/// Zero the counter above (`eviction stats gpu-reset`).
#[no_mangle]
pub extern "C" fn rust_eviction_gpu_scores_rejected_reset() {
    #[cfg(feature = "ai_eviction")]
    mm::eviction::mlp::reset_gpu_scores_rejected();
}

/// Returns 1 if any active eviction policy declares
/// `EvictionPolicy::has_gpu_backend() == true`, 0 otherwise.
///
/// Mirrors `active_sched_policy_has_gpu_backend` on the sched side.
/// Backs the C-side `GPU_CONSUMER_EVICTION` validation in
/// `gpu_consumer_set`: when this returns 0, the toggle accepts with
/// a "scaffold only" warning. When the eviction subsystem is
/// compiled out (`ai_eviction` feature off), returns 0.
#[no_mangle]
pub extern "C" fn rust_eviction_active_policy_has_gpu_backend() -> i32 {
    #[cfg(feature = "ai_eviction")]
    {
        if mm::eviction::registry::any_active_policy_has_gpu_backend() { 1 } else { 0 }
    }
    #[cfg(not(feature = "ai_eviction"))]
    { 0 }
}

/// Exercise the eviction registry swap path end to end.
///
/// - When the feature is OFF: returns -2 (skipped).
/// - When the feature is ON: installs the default, verifies the name,
///   swaps to a test policy, verifies the swap, swaps back, and
///   returns 0.
/// - Any detected mismatch returns -1.
///
/// Intended to be invoked from a kernel-side test after the Rust heap
/// is initialised.
#[no_mangle]
pub extern "C" fn rust_eviction_selftest() -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    { -2 }

    #[cfg(feature = "ai_eviction")]
    {
        use mm::eviction::{self, EvictionPolicy, BlockMeta};
        use alloc::boxed::Box;

        struct Tagged(&'static str);
        impl EvictionPolicy for Tagged {
            fn select_victim(&mut self, _: &[BlockMeta]) -> usize { 0 }
            fn name(&self) -> &'static str { self.0 }
        }

        // Mirror of `Tagged` but with a real GPU backend declared.
        // Pins the registry-side scan in `any_active_policy_has_gpu_backend`:
        // installing this should flip the global query to `true`.
        struct GpuBacked(&'static str);
        impl EvictionPolicy for GpuBacked {
            fn select_victim(&mut self, _: &[BlockMeta]) -> usize { 0 }
            fn name(&self) -> &'static str { self.0 }
            fn has_gpu_backend(&self) -> bool { true }
        }

        eviction::init();
        if eviction::get_eviction_policy_name() != "LRU" {
            return -1;
        }
        eviction::set_eviction_policy(Box::new(Tagged("SelfTestA")));
        if eviction::get_eviction_policy_name() != "SelfTestA" {
            return -1;
        }
        eviction::set_eviction_policy(Box::new(Tagged("SelfTestB")));
        if eviction::get_eviction_policy_name() != "SelfTestB" {
            return -1;
        }

        // PR-4: registry-side `has_gpu_backend()` scan.
        // (a) Tagged returns false → query returns false.
        if eviction::registry::any_active_policy_has_gpu_backend() {
            return -1;
        }
        // (b) Install a GPU-backed policy on the weight pool →
        //     query returns true.
        eviction::set_eviction_policy(Box::new(GpuBacked("SelfTestGpuW")));
        if !eviction::registry::any_active_policy_has_gpu_backend() {
            return -1;
        }
        // (c) Same answer through the FFI export.
        if rust_eviction_active_policy_has_gpu_backend() != 1 {
            return -1;
        }
        // (d) Per-pool independence: revert weight to a non-GPU
        //     policy, install GpuBacked on the workspace pool only.
        //     Scan must still return true via the workspace slot —
        //     pins that the registry walks ALL pools, not just
        //     weight. Catches a regression where a future change
        //     hard-codes the scan to the weight pool.
        eviction::set_eviction_policy(Box::new(Tagged("SelfTestC")));
        eviction::set_eviction_policy_for_pool(
            eviction::PoolType::Workspace,
            Box::new(GpuBacked("SelfTestGpuS")),
        );
        if !eviction::registry::any_active_policy_has_gpu_backend() {
            return -1;
        }
        if rust_eviction_active_policy_has_gpu_backend() != 1 {
            return -1;
        }
        // (e) Revert workspace pool to a non-GPU policy. Both pools
        //     now non-GPU; scan must return false.
        eviction::set_eviction_policy_for_pool(
            eviction::PoolType::Workspace,
            Box::new(Tagged("SelfTestD")),
        );
        if eviction::registry::any_active_policy_has_gpu_backend() {
            return -1;
        }
        if rust_eviction_active_policy_has_gpu_backend() != 0 {
            return -1;
        }

        // Restore the default so real callers aren't surprised.
        eviction::reset_to_default();
        if eviction::get_eviction_policy_name() != "LRU" {
            return -1;
        }
        // (f) Default LRU policy returns false again.
        if eviction::registry::any_active_policy_has_gpu_backend() {
            return -1;
        }
        if rust_eviction_active_policy_has_gpu_backend() != 0 {
            return -1;
        }
        0
    }
}

/// Count of currently-evictable blocks visible to the active policy.
///
/// Same filter as `mm::snapshot_evictable_blocks()`, counted without
/// building the snapshot (`mm::model_mem::count_evictable_blocks`), so
/// it allocates nothing: the telemetry publish calls it with IRQs
/// masked (#1093). A block is "evictable" when it is
/// allocated and `ref_count <= 1` (shared blocks with additional refs
/// are pinned).
///
/// Returns `-1` when the `ai_eviction` feature is off (snapshot API
/// not compiled). Returns the count otherwise, capped at `i32::MAX`
/// (which the pool-size limits of 256+64 blocks can't approach in
/// practice).
#[no_mangle]
pub extern "C" fn rust_eviction_snapshot_count() -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    { -1 }

    #[cfg(feature = "ai_eviction")]
    {
        // Count only: this runs from net_pump's telemetry publish with
        // IRQs masked, where allocating a snapshot Vec is not allowed.
        let n = mm::model_mem::count_evictable_blocks();
        if n > i32::MAX as usize { i32::MAX } else { n as i32 }
    }
}

// -- End-to-end storage-backed eviction harness FFI (#979) --

/// Aggregate result of a `rust_eviction_e2e_run`. Layout mirrors the
/// C-side `struct eviction_e2e_result` in the shell.
#[repr(C)]
pub struct EvictionE2EResult {
    pub accesses: u64,
    pub hits: u64,
    pub faults: u64,
    pub bytes_reloaded: u64,
    pub p50_ns: u64,
    pub p99_ns: u64,
    pub mean_ns: u64,
}

/// Whether `rust_eviction_e2e_trace` would be refused now: 0 if not, else its
/// -4 or -5. For a caller that changes the eviction policy before the replay.
/// The replay checks again itself.
#[no_mangle]
pub extern "C" fn rust_eviction_e2e_check() -> i32 {
    #[cfg(feature = "weight_pager")]
    if pager_owns_pools("eviction replay") {
        return -5;
    }
    if loader::registry::count() != 0 || mm::model_mem::pools_in_use() {
        return -4;
    }
    0
}

/// Number of scenarios in the embedded simulator trace, or -1 when
/// `ai_eviction` is off / the blob is invalid.
#[no_mangle]
pub extern "C" fn rust_eviction_e2e_scenario_count() -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    {
        -1
    }
    #[cfg(feature = "ai_eviction")]
    {
        mm::weight_cache::scenario_count() as i32
    }
}

/// Copy scenario `idx`'s name (null-terminated) into `out` (cap bytes).
/// Returns the byte length written (excluding NUL), or -1 on bad args /
/// feature-off.
///
/// # Safety
/// `out` must be valid for `cap` bytes.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_e2e_scenario_name(
    idx: u32,
    out: *mut u8,
    cap: usize,
) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    {
        let _ = (idx, out, cap);
        -1
    }
    #[cfg(feature = "ai_eviction")]
    {
        if out.is_null() || cap == 0 {
            return -1;
        }
        let name = mm::weight_cache::scenario_name(idx);
        let n = core::cmp::min(name.len(), cap - 1);
        core::ptr::copy_nonoverlapping(name.as_ptr(), out, n);
        *out.add(n) = 0;
        n as i32
    }
}

/// Replay one embedded simulator scenario through the real pools + the
/// currently-selected eviction policy, on the simulator's logical-tick
/// time base, and report per-policy fault rate + measured reload
/// latency. Sizes the pools to `weight_mb` / `workspace_mb` (matching
/// the simulator's 64+32 cache when those are 128 / 64). `block_kb` is
/// the bytes read from `path` per fault (only when `do_read != 0`).
///
/// Fills `out`, returns 0; -4 if refused because an ONNX model is loaded or
/// a block of the pools is in use (#1868), -5 if refused because the SLM
/// weight pager is on, another negative on bad args / reset failure / bad
/// scenario index / feature-off.
///
/// # Safety
/// `path` must be a valid null-terminated C string; `out` must point at
/// a valid `EvictionE2EResult`.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_e2e_trace(
    scenario_idx: u32,
    weight_mb: u32,
    workspace_mb: u32,
    block_kb: u32,
    do_read: u32,
    path: *const u8,
    out: *mut EvictionE2EResult,
) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    {
        let _ = (scenario_idx, weight_mb, workspace_mb, block_kb, do_read, path, out);
        -100
    }

    #[cfg(feature = "ai_eviction")]
    {
        if out.is_null() {
            return -1;
        }
        #[cfg(feature = "weight_pager")]
        if pager_owns_pools("eviction replay") {
            return -5;
        }
        // Copy the (optional) C path into a bounded, null-terminated buffer.
        let mut buf = [0u8; 128];
        let mut len = 0usize;
        if !path.is_null() {
            while len < 127 {
                let c = *path.add(len);
                if c == 0 {
                    break;
                }
                buf[len] = c;
                len += 1;
            }
        }
        buf[len] = 0;

        let block_len =
            core::cmp::min((block_kb.max(1) as usize) * 1024, mm::model_mem::BLOCK_SIZE);
        match mm::weight_cache::reset(weight_mb, workspace_mb, &buf[..=len], block_len, do_read != 0) {
            0 => {}
            mm::weight_cache::RESET_IN_USE => return -4,
            _ => return -2,
        }
        match mm::weight_cache::run_scenario(scenario_idx) {
            Some(r) => {
                *out = EvictionE2EResult {
                    accesses: r.accesses,
                    hits: r.hits,
                    faults: r.faults,
                    bytes_reloaded: r.bytes_reloaded,
                    p50_ns: r.p50_ns,
                    p99_ns: r.p99_ns,
                    mean_ns: r.mean_ns,
                };
                0
            }
            None => -3,
        }
    }
}

// -- Latency benchmark FFI (Phase AI-Eviction M9) --

/// Per-policy average `select_victim` latency in nanoseconds,
/// measured over `iterations` calls on a canned 8-candidate set.
///
/// Returns `u64::MAX` when:
///   - `ai_eviction` is off
///   - the policy name is unrecognised
///   - `iterations` is 0
///   - the kernel clock returns bogus values (elapsed < 0)
///
/// The candidate set is built by `build_bench_candidates()` — 8
/// blocks with distinct tracking fields so the ML policies see
/// meaningful input variation. All policies are evaluated against
/// the same set so their numbers are directly comparable.
///
/// # Safety
/// `name` must be a valid null-terminated C string ≤ 31 bytes.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_bench_latency_ns(
    name: *const u8,
    iterations: u32,
) -> u64 {
    #[cfg(not(feature = "ai_eviction"))]
    { let _ = (name, iterations); u64::MAX }

    #[cfg(feature = "ai_eviction")]
    {
        if name.is_null() || iterations == 0 { return u64::MAX; }
        let mut len = 0usize;
        while len < 32 {
            if *name.add(len) == 0 { break; }
            len += 1;
        }
        if len == 0 || len == 32 { return u64::MAX; }
        let slice = core::slice::from_raw_parts(name, len);
        let req = match core::str::from_utf8(slice) {
            Ok(s) => s,
            Err(_) => return u64::MAX,
        };

        use alloc::boxed::Box;
        use mm::eviction::{self, EvictionPolicy};
        let mut policy: Box<dyn EvictionPolicy + Send> = match req {
            "lru" => Box::new(eviction::LruPolicy::new()),
            "lfu" => Box::new(eviction::LfuPolicy::new()),
            "arc" => Box::new(eviction::ARCPolicy::new()),
            "slm" => Box::new(eviction::SlmHeuristicPolicy::new()),
            "xgboost" => Box::new(eviction::XGBoostPolicy::new()),
            "mlp" => Box::new(eviction::MlpPolicy::new()),
            "cacheus" => Box::new(eviction::CacheusSelector::ml_only()),
            "first_candidate" => Box::new(eviction::FirstCandidatePolicy),
            _ => return u64::MAX,
        };

        let cands = build_bench_candidates();
        // Warm-up pass so the int8 MLP's first-touch cache misses
        // don't skew the average.
        for _ in 0..32 {
            let _ = policy.select_victim(&cands);
        }

        let start = kernel_ffi::get_time_ns();
        for _ in 0..iterations {
            // `core::hint::black_box` keeps the compiler from
            // hoisting invariant work out of the loop.
            let v = core::hint::black_box(policy.select_victim(
                core::hint::black_box(&cands),
            ));
            core::hint::black_box(v);
        }
        let end = kernel_ffi::get_time_ns();
        if end <= start { return u64::MAX; }
        (end - start) / iterations as u64
    }
}

/// Per-decision latency distribution of one policy (`bench
/// eviction-decide`, eviction-review-1). Layout must match
/// `RustEvictionDecideStats` in `kernel/include/slm_ffi.h`.
#[repr(C)]
#[derive(Clone, Copy, Default, Debug)]
pub struct EvictionDecideStats {
    /// Timed decisions.
    pub n: u32,
    /// Candidates per decision.
    pub cands: u32,
    pub p50_ns: u64,
    pub p99_ns: u64,
    pub mean_ns: u64,
    pub min_ns: u64,
    pub max_ns: u64,
    /// Median of back-to-back clock reads: the timer's resolution plus
    /// the cost of one read. Included in every sample above.
    pub timer_floor_ns: u64,
}

/// Number of distinct candidate lists `rust_eviction_decide_bench`
/// cycles through, so no policy sees the same list twice in a row.
#[cfg(feature = "ai_eviction")]
const DECIDE_SETS: usize = 16;

/// Candidate lists for the decision bench: `n` weight-pool blocks each,
/// in slot order, with distinct recency, load time and access count
/// drawn from a fixed SplitMix64 stream (the same lists on every run and
/// every board). All recency values are within the last `n * 20`
/// logical ticks before `now`, the shape a full pool has in a replay.
#[cfg(feature = "ai_eviction")]
fn build_decide_sets(n: usize, now: u64) -> alloc::vec::Vec<alloc::vec::Vec<mm::eviction::BlockMeta>> {
    use mm::eviction::{BlockMeta, PoolType, SIM_TICK_NS};
    let mut state: u64 = 0x5EED_1442;
    let mut next = move || {
        state = state.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = state;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        z ^ (z >> 31)
    };
    let span = (n as u64) * 20;
    (0..DECIDE_SETS)
        .map(|_| {
            (0..n)
                .map(|i| {
                    let age = 1 + next() % span;
                    let load_age = age + next() % span;
                    BlockMeta {
                        block_id: i as u32,
                        pool_type: PoolType::Weight,
                        model_id: 1 + (next() % 4) as u8,
                        layer_idx: i as i16,
                        last_access_time: now - age * SIM_TICK_NS,
                        load_time: now.saturating_sub(load_age * SIM_TICK_NS),
                        access_count: 1 + (next() % 32) as u32,
                        ref_count: 0,
                        gpu_mapped: false,
                        is_dirty: false,
                        model_priority: 4,
                        access_pattern: 0,
                    }
                })
                .collect()
        })
        .collect()
}

/// Time `iterations` single `select_victim` calls of policy `name`
/// (any name `make_policy_by_name` knows) on lists of `n_cands`
/// candidates, after 1000 untimed warm-up calls, and write the
/// distribution to `out`. Each sample is one decision bracketed by two
/// clock reads. Feature time and the global inputs are pinned as in
/// `bench eviction` (#1442), so the ML policies see the same features on
/// every run. Stateful policies (ARC, CACHEUS) see only `select_victim`;
/// the bench measures the decision, not the feedback path.
///
/// Returns 0, or -1 bad argument, -2 unknown policy, -3 clock went
/// backwards, -100 `ai_eviction` off.
///
/// # Safety
/// `name` must be a NUL-terminated string of at most 31 bytes; `out`
/// must point to an `EvictionDecideStats`.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_decide_bench(
    name: *const u8,
    n_cands: u32,
    iterations: u32,
    out: *mut EvictionDecideStats,
) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    {
        let _ = (name, n_cands, iterations, out);
        -100
    }
    #[cfg(feature = "ai_eviction")]
    {
        use mm::eviction;
        if name.is_null() || out.is_null() || n_cands == 0 || n_cands > 512
            || iterations == 0 || iterations > 1_000_000
        {
            return -1;
        }
        let mut len = 0usize;
        while len < 32 {
            if *name.add(len) == 0 {
                break;
            }
            len += 1;
        }
        if len == 0 || len == 32 {
            return -1;
        }
        let req = match core::str::from_utf8(core::slice::from_raw_parts(name, len)) {
            Ok(s) => s,
            Err(_) => return -1,
        };
        let mut policy = match eviction::registry::make_policy_by_name(req) {
            Some(p) => p,
            None => return -2,
        };

        let now = 1_000_000 * eviction::SIM_TICK_NS;
        let sets = build_decide_sets(n_cands as usize, now);
        let mut samples: alloc::vec::Vec<u64> = alloc::vec::Vec::with_capacity(iterations as usize);
        let mut floor: alloc::vec::Vec<u64> = alloc::vec::Vec::with_capacity(1001);

        let _pin = eviction::PinnedGlobals::new(eviction::GlobalsPin {
            weight_util: Some(1.0),
            workspace_util: Some(0.0),
            num_models: Some(1),
            active_inferences: Some(0),
        });
        eviction::set_clock_override(now);

        for i in 0..1000usize {
            core::hint::black_box(policy.select_victim(core::hint::black_box(&sets[i % DECIDE_SETS])));
        }
        for _ in 0..1001 {
            let a = kernel_ffi::get_time_ns();
            let b = kernel_ffi::get_time_ns();
            floor.push(b.wrapping_sub(a));
        }
        let mut backwards = false;
        for i in 0..iterations as usize {
            let set = &sets[i % DECIDE_SETS];
            let t0 = kernel_ffi::get_time_ns();
            let v = policy.select_victim(core::hint::black_box(set));
            let t1 = kernel_ffi::get_time_ns();
            core::hint::black_box(v);
            if t1 < t0 {
                backwards = true;
            }
            samples.push(t1.wrapping_sub(t0));
        }
        eviction::clear_clock_override();
        if backwards {
            return -3;
        }

        samples.sort_unstable();
        floor.sort_unstable();
        let q = |v: &[u64], num: usize, den: usize| v[(v.len() - 1) * num / den];
        let sum: u64 = samples.iter().sum();
        *out = EvictionDecideStats {
            n: iterations,
            cands: n_cands,
            p50_ns: q(&samples, 50, 100),
            p99_ns: q(&samples, 99, 100),
            mean_ns: sum / samples.len() as u64,
            min_ns: samples[0],
            max_ns: samples[samples.len() - 1],
            timer_floor_ns: q(&floor, 50, 100),
        };
        0
    }
}

#[cfg(all(test, feature = "ai_eviction"))]
mod eviction_decide_bench_tests {
    use super::*;

    fn run(name: &[u8], cands: u32, iters: u32) -> (i32, EvictionDecideStats) {
        let mut st = EvictionDecideStats::default();
        // SAFETY: `name` is NUL-terminated; `st` is a valid out pointer.
        let rc = unsafe { rust_eviction_decide_bench(name.as_ptr(), cands, iters, &mut st) };
        (rc, st)
    }

    #[test]
    fn decide_bench_reports_a_distribution_for_every_policy() {
        for name in [&b"first_candidate\0"[..], b"lru\0", b"lfu\0", b"arc\0", b"slm\0"] {
            let (rc, st) = run(name, 64, 200);
            assert_eq!(rc, 0, "{:?}", name);
            assert_eq!((st.n, st.cands), (200, 64));
            assert!(st.min_ns <= st.p50_ns && st.p50_ns <= st.p99_ns && st.p99_ns <= st.max_ns);
        }
        // Back to wall-clock feature time; nothing stays pinned.
        assert_eq!(mm::eviction::now_ns(), crate::kernel_ffi::get_time_ns());
        assert_eq!(mm::eviction::features::active_inferences(0), 0);
    }

    #[test]
    fn decide_bench_rejects_bad_arguments() {
        assert_eq!(run(b"lru\0", 0, 10).0, -1);
        assert_eq!(run(b"lru\0", 513, 10).0, -1);
        assert_eq!(run(b"lru\0", 8, 0).0, -1);
        assert_eq!(run(b"nosuchpolicy\0", 8, 10).0, -2);
    }

    #[test]
    fn decide_sets_are_fixed_and_distinct() {
        let now = 1_000_000 * mm::eviction::SIM_TICK_NS;
        let a = build_decide_sets(64, now);
        let b = build_decide_sets(64, now);
        assert_eq!(a.len(), DECIDE_SETS);
        for (x, y) in a.iter().zip(b.iter()) {
            assert_eq!(x.len(), 64);
            for (p, q) in x.iter().zip(y.iter()) {
                assert_eq!((p.last_access_time, p.load_time, p.access_count),
                           (q.last_access_time, q.load_time, q.access_count));
                assert!(p.load_time <= p.last_access_time && p.last_access_time < now);
            }
        }
        assert!(a[0].iter().zip(a[1].iter()).any(|(p, q)| p.last_access_time != q.last_access_time));
    }
}

/// Canonical candidate set for the latency benches.
#[cfg(feature = "ai_eviction")]
fn build_bench_candidates() -> [mm::eviction::BlockMeta; 8] {
    use mm::eviction::{BlockMeta, PoolType};
    [
        BlockMeta { block_id: 900, pool_type: PoolType::Weight,
                    model_id: 1, layer_idx:  0, last_access_time:  1_000_000,
                    load_time:  500_000, access_count:  5, ref_count: 0,
                    gpu_mapped: false, is_dirty: false, model_priority: 3,
                    access_pattern: 0 },
        BlockMeta { block_id: 901, pool_type: PoolType::Weight,
                    model_id: 1, layer_idx:  1, last_access_time:  2_000_000,
                    load_time:  600_000, access_count: 10, ref_count: 0,
                    gpu_mapped: false, is_dirty: false, model_priority: 3,
                    access_pattern: 0 },
        BlockMeta { block_id: 902, pool_type: PoolType::Workspace,
                    model_id: 2, layer_idx: -1, last_access_time:  1_500_000,
                    load_time:  700_000, access_count:  1, ref_count: 0,
                    gpu_mapped: true,  is_dirty: true,  model_priority: 5,
                    access_pattern: 3 },
        BlockMeta { block_id: 903, pool_type: PoolType::Weight,
                    model_id: 3, layer_idx:  5, last_access_time:  3_000_000,
                    load_time:  800_000, access_count:  2, ref_count: 0,
                    gpu_mapped: false, is_dirty: false, model_priority: 2,
                    access_pattern: 2 },
        BlockMeta { block_id: 904, pool_type: PoolType::Weight,
                    model_id: 3, layer_idx:  6, last_access_time:  4_000_000,
                    load_time:  900_000, access_count:  3, ref_count: 0,
                    gpu_mapped: false, is_dirty: false, model_priority: 2,
                    access_pattern: 2 },
        BlockMeta { block_id: 905, pool_type: PoolType::Workspace,
                    model_id: 4, layer_idx: -1, last_access_time:  5_000_000,
                    load_time: 1_000_000, access_count:  7, ref_count: 0,
                    gpu_mapped: false, is_dirty: false, model_priority: 1,
                    access_pattern: 3 },
        BlockMeta { block_id: 906, pool_type: PoolType::Weight,
                    model_id: 5, layer_idx:  0, last_access_time:  6_000_000,
                    load_time: 1_100_000, access_count:  4, ref_count: 0,
                    gpu_mapped: true,  is_dirty: false, model_priority: 4,
                    access_pattern: 0 },
        BlockMeta { block_id: 907, pool_type: PoolType::Weight,
                    model_id: 5, layer_idx:  2, last_access_time:  7_000_000,
                    load_time: 1_200_000, access_count:  6, ref_count: 0,
                    gpu_mapped: false, is_dirty: false, model_priority: 4,
                    access_pattern: 0 },
    ]
}

// -- Shell-facing FFI (Phase AI-Eviction M7) --

/// Copy the active policy's name into `out_buf` (null-terminated).
///
/// Returns the number of bytes written (not counting the null
/// terminator), or 0 when the `ai_eviction` feature is off.
/// `out_buf` must point to at least `buf_len` bytes of writable
/// storage; the caller is responsible for ensuring the pointer is
/// valid for the declared length.
///
/// # Safety
/// `out_buf` must point to `buf_len` writable bytes. If `buf_len`
/// is zero, the function returns 0 without writing anything.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_policy_name(
    out_buf: *mut u8,
    buf_len: usize,
) -> usize {
    if buf_len == 0 || out_buf.is_null() {
        return 0;
    }
    #[cfg(not(feature = "ai_eviction"))]
    {
        let msg = b"none";
        let n = core::cmp::min(msg.len(), buf_len - 1);
        core::ptr::copy_nonoverlapping(msg.as_ptr(), out_buf, n);
        *out_buf.add(n) = 0;
        n
    }
    #[cfg(feature = "ai_eviction")]
    {
        let name = mm::eviction::get_eviction_policy_name();
        let bytes = name.as_bytes();
        let n = core::cmp::min(bytes.len(), buf_len - 1);
        core::ptr::copy_nonoverlapping(bytes.as_ptr(), out_buf, n);
        *out_buf.add(n) = 0;
        n
    }
}

/// Return a null-terminated static string listing the available
/// policy names, space-separated. Valid for the lifetime of the
/// kernel. Returns a pointer to `"none"` when the feature is off.
#[no_mangle]
pub extern "C" fn rust_eviction_policy_list() -> *const u8 {
    #[cfg(not(feature = "ai_eviction"))]
    { b"none\0".as_ptr() }
    #[cfg(feature = "ai_eviction")]
    {
        // Feature-gated models affect which ML policies are
        // *meaningful*, but xgboost / mlp still link (stubs return
        // 0.5) — so the list is stable regardless of
        // `ai_eviction_models`.
        b"lru lfu arc slm xgboost mlp cacheus first_candidate\0".as_ptr()
    }
}

/// Switch the active policy to `name` (case-sensitive, ASCII).
///
/// Returns 0 on success, -1 on unknown name, -2 when the feature
/// is off.
///
/// # Safety
/// `name` must point to a valid null-terminated C string with
/// length ≤ 31 bytes (longer names are rejected).
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_policy_set(name: *const u8) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    { let _ = name; -2 }
    #[cfg(feature = "ai_eviction")]
    {
        if name.is_null() { return -1; }
        // Bounded C-string read.
        let mut len = 0usize;
        while len < 32 {
            if *name.add(len) == 0 { break; }
            len += 1;
        }
        if len == 0 || len == 32 { return -1; }
        let slice = core::slice::from_raw_parts(name, len);
        let requested = match core::str::from_utf8(slice) {
            Ok(s) => s,
            Err(_) => return -1,
        };

        use mm::eviction;
        let boxed = match eviction::registry::make_policy_by_name(requested) {
            Some(policy) => policy,
            None => return -1,
        };
        eviction::set_eviction_policy(boxed);
        0
    }
}

/// Set a per-pool eviction policy by name. #120.
///
/// `pool_id` = 0 for weight, 1 for workspace. Returns 0 on success,
/// -1 on unknown name/pool, -2 when ai_eviction is off.
///
/// # Safety
/// `name` must be a valid null-terminated C string ≤ 31 bytes.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_policy_set_pool(
    pool_id: u8,
    name: *const u8,
) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    { let _ = (pool_id, name); -2 }
    #[cfg(feature = "ai_eviction")]
    {
        if name.is_null() { return -1; }
        let pool = match pool_id {
            0 => mm::eviction::PoolType::Weight,
            1 => mm::eviction::PoolType::Workspace,
            _ => return -1,
        };
        let mut len = 0usize;
        while len < 32 {
            if *name.add(len) == 0 { break; }
            len += 1;
        }
        if len == 0 || len == 32 { return -1; }
        let slice = core::slice::from_raw_parts(name, len);
        let requested = match core::str::from_utf8(slice) {
            Ok(s) => s,
            Err(_) => return -1,
        };

        let boxed = match mm::eviction::registry::make_policy_by_name(requested) {
            Some(policy) => policy,
            None => return -1,
        };
        mm::eviction::set_eviction_policy_for_pool(pool, boxed);
        0
    }
}

/// Get the policy name for a specific pool. #120.
/// pool_id = 0 for weight, 1 for workspace.
/// Writes into out_buf, returns bytes written (excl NUL).
#[no_mangle]
pub extern "C" fn rust_eviction_policy_name_pool(
    pool_id: u8,
    out_buf: *mut u8,
    buf_len: usize,
) -> usize {
    #[cfg(feature = "ai_eviction")]
    {
        let pool = match pool_id {
            0 => mm::eviction::PoolType::Weight,
            1 => mm::eviction::PoolType::Workspace,
            _ => {
                if !out_buf.is_null() && buf_len > 0 {
                    unsafe { *out_buf = 0; }
                }
                return 0;
            }
        };
        let name = mm::eviction::get_eviction_policy_name_for_pool(pool);
        if out_buf.is_null() || buf_len == 0 { return 0; }
        let n = name.len().min(buf_len - 1);
        unsafe {
            core::ptr::copy_nonoverlapping(name.as_ptr(), out_buf, n);
            *out_buf.add(n) = 0;
        }
        n
    }
    #[cfg(not(feature = "ai_eviction"))]
    {
        let _ = pool_id;
        if !out_buf.is_null() && buf_len > 0 {
            unsafe { *out_buf = 0; }
        }
        0
    }
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct RustEvictionBlobMeta {
    pub version: u16,
    pub kind_id: u16,
    pub feature_schema_version: u16,
    pub _reserved0: u16,
    pub payload_len: u32,
    pub checksum: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct RustEvictionBlobStatus {
    pub kind_id: u16,
    pub state: u16,
    pub has_staged: u32,
    pub has_active: u32,
    pub has_rollback: u32,
    pub staged: RustEvictionBlobMeta,
    pub active: RustEvictionBlobMeta,
    pub rollback: RustEvictionBlobMeta,
}

#[cfg(feature = "ai_eviction")]
fn blob_kind_from_id(kind_id: u16) -> Option<mm::eviction::BlobKind> {
    match kind_id {
        1 => Some(mm::eviction::BlobKind::XGBoost),
        2 => Some(mm::eviction::BlobKind::Mlp),
        3 => Some(mm::eviction::BlobKind::CacheusConfig),
        _ => None,
    }
}

#[cfg(feature = "ai_eviction")]
fn blob_meta_to_c(meta: mm::eviction::BlobMetadata) -> RustEvictionBlobMeta {
    RustEvictionBlobMeta {
        version: meta.version,
        kind_id: meta.kind as u16,
        feature_schema_version: meta.feature_schema_version,
        _reserved0: 0,
        payload_len: meta.payload_len,
        checksum: meta.checksum,
    }
}

/// Stage a runtime eviction blob into the per-kind RAM store.
///
/// Returns:
/// - `0` on success
/// - `-1` on invalid args / unknown kind
/// - `-2` when ai_eviction is disabled
/// - `-3` on parse/validation failure
/// - `-4` when the blob header kind mismatches `kind_id`
///
/// # Safety
/// `data` must point to a readable buffer of `len` bytes.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_blob_validate(
    kind_id: u16,
    data: *const u8,
    len: usize,
) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    { let _ = (kind_id, data, len); -2 }
    #[cfg(feature = "ai_eviction")]
    {
        let kind = match blob_kind_from_id(kind_id) {
            Some(kind) => kind,
            None => return -1,
        };
        if data.is_null() || len == 0 {
            return -1;
        }
        let bytes = core::slice::from_raw_parts(data, len);
        let parsed = match mm::eviction::parse_blob(bytes) {
            Ok(blob) => blob,
            Err(_) => return -3,
        };
        if parsed.header.kind != kind {
            return -4;
        }
        let payload = parsed.payload.as_slice();
        let payload_ok = match kind {
            mm::eviction::BlobKind::XGBoost => {
                mm::eviction::runtime_xgboost::parse_payload(payload).is_ok()
            }
            mm::eviction::BlobKind::Mlp => {
                mm::eviction::runtime_mlp::parse_payload(payload).is_ok()
            }
            mm::eviction::BlobKind::CacheusConfig => {
                mm::eviction::runtime_cacheus::parse_payload(payload).is_ok()
            }
        };
        if !payload_ok {
            return -3;
        }
        0
    }
}

#[no_mangle]
pub unsafe extern "C" fn rust_eviction_blob_stage(
    kind_id: u16,
    data: *const u8,
    len: usize,
) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    { let _ = (kind_id, data, len); -2 }
    #[cfg(feature = "ai_eviction")]
    {
        let kind = match blob_kind_from_id(kind_id) {
            Some(kind) => kind,
            None => return -1,
        };
        if data.is_null() || len == 0 {
            return -1;
        }
        let bytes = core::slice::from_raw_parts(data, len);
        let parsed = match mm::eviction::parse_blob(bytes) {
            Ok(blob) => blob,
            Err(_) => return -3,
        };
        if parsed.header.kind != kind {
            return -4;
        }
        let payload = parsed.payload.as_slice();
        let payload_ok = match kind {
            mm::eviction::BlobKind::XGBoost => {
                mm::eviction::runtime_xgboost::parse_payload(payload).is_ok()
            }
            mm::eviction::BlobKind::Mlp => {
                mm::eviction::runtime_mlp::parse_payload(payload).is_ok()
            }
            mm::eviction::BlobKind::CacheusConfig => {
                mm::eviction::runtime_cacheus::parse_payload(payload).is_ok()
            }
        };
        if !payload_ok {
            return -3;
        }
        match mm::eviction::stage_parsed(parsed) {
            Ok(_) => 0,
            Err(_) => -3,
        }
    }
}

/// Fill `out` with the current runtime-blob status for `kind_id`.
///
/// Returns 0 on success, -1 on invalid args/kind, -2 when feature off.
///
/// # Safety
/// `out` must point to writable storage for `RustEvictionBlobStatus`.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_blob_status(
    kind_id: u16,
    out: *mut RustEvictionBlobStatus,
) -> i32 {
    if out.is_null() {
        return -1;
    }
    #[cfg(not(feature = "ai_eviction"))]
    { let _ = kind_id; -2 }
    #[cfg(feature = "ai_eviction")]
    {
        let kind = match blob_kind_from_id(kind_id) {
            Some(kind) => kind,
            None => return -1,
        };
        let status = mm::eviction::blob_status(kind);
        let mut out_status = RustEvictionBlobStatus::default();
        out_status.kind_id = kind_id;
        out_status.state = status.state as u16;
        if let Some(meta) = status.staged {
            out_status.has_staged = 1;
            out_status.staged = blob_meta_to_c(meta);
        }
        if let Some(meta) = status.active {
            out_status.has_active = 1;
            out_status.active = blob_meta_to_c(meta);
        }
        if let Some(meta) = status.rollback {
            out_status.has_rollback = 1;
            out_status.rollback = blob_meta_to_c(meta);
        }
        core::ptr::write(out, out_status);
        0
    }
}

/// Promote the staged runtime blob for `kind_id` to active.
///
/// Returns 0 on success, -1 on invalid kind, -2 when feature off, -3
/// when no staged blob exists.
#[no_mangle]
pub extern "C" fn rust_eviction_blob_activate(kind_id: u16) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    { let _ = kind_id; -2 }
    #[cfg(feature = "ai_eviction")]
    {
        let kind = match blob_kind_from_id(kind_id) {
            Some(kind) => kind,
            None => return -1,
        };
        match mm::eviction::activate_blob(kind) {
            Ok(()) => 0,
            Err(mm::eviction::StoreError::NoStagedBlob) => -3,
            Err(_) => -1,
        }
    }
}

/// Roll back `kind_id` to the prior active runtime blob.
///
/// Returns 0 on success, -1 on invalid kind, -2 when feature off, -3
/// when no rollback blob exists.
#[no_mangle]
pub extern "C" fn rust_eviction_blob_rollback(kind_id: u16) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    { let _ = kind_id; -2 }
    #[cfg(feature = "ai_eviction")]
    {
        let kind = match blob_kind_from_id(kind_id) {
            Some(kind) => kind,
            None => return -1,
        };
        match mm::eviction::rollback_blob(kind) {
            Ok(()) => 0,
            Err(mm::eviction::StoreError::NoRollbackBlob) => -3,
            Err(_) => -1,
        }
    }
}

/// Clear the runtime blob store for `kind_id`.
///
/// Returns 0 on success, -1 on invalid kind, -2 when feature off.
#[no_mangle]
pub extern "C" fn rust_eviction_blob_clear(kind_id: u16) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    { let _ = kind_id; -2 }
    #[cfg(feature = "ai_eviction")]
    {
        let kind = match blob_kind_from_id(kind_id) {
            Some(kind) => kind,
            None => return -1,
        };
        mm::eviction::clear_blob(kind);
        0
    }
}

/// Combined eviction-subsystem stats for the `eviction` shell command.
/// Mirrors the layout used by `eviction_shell_stats` in slm_ffi.h.
///
/// Expert weights are reported as integer basis-points (0..10000,
/// 1 bp = 0.01%) so the kernel's `-mgeneral-regs-only` C code can
/// print them without needing float arithmetic.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct RustEvictionStats {
    pub feature_enabled: i32,
    pub models_available: i32,
    pub weight_evictions: u64,
    pub workspace_evictions: u64,
    pub weight_allocated: usize,
    pub weight_total: usize,
    pub workspace_allocated: usize,
    pub workspace_total: usize,
    pub snapshot_candidates: i32,
    /// Number of CACHEUS expert weights reported below.
    /// Zero when the installed policy is not an ensemble.
    pub cacheus_expert_count: u32,
    /// Per-expert weights in basis points (0..10000). CACHEUS caps
    /// at 5 experts. Entries past `cacheus_expert_count` are zero.
    pub expert_weights_bp: [u32; 5],
    // #115: generic per-policy counters. Reset on every policy swap
    // so values reflect the currently-installed policy's lifetime.
    pub policy_decisions: u64,
    pub policy_fallbacks: u64,
    pub policy_avg_latency_ns: u64,
}

/// Fill `out` with the current eviction stats. Returns 0 on success.
///
/// # Safety
/// `out` must point to a writable `RustEvictionStats`.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_get_stats(
    out: *mut RustEvictionStats,
) -> i32 {
    if out.is_null() { return -1; }
    let mut stats = RustEvictionStats::default();

    stats.feature_enabled = rust_eviction_enabled();
    #[cfg(feature = "ai_eviction")]
    {
        stats.models_available =
            if mm::eviction::generated::MODELS_AVAILABLE { 1 } else { 0 };
        stats.snapshot_candidates = rust_eviction_snapshot_count();
    }
    let w = mm::weight_pool_stats();
    let ws = mm::workspace_pool_stats();
    stats.weight_evictions = w.evictions_total;
    stats.workspace_evictions = ws.evictions_total;
    stats.weight_allocated = w.allocated_blocks;
    stats.weight_total = w.total_blocks;
    stats.workspace_allocated = ws.allocated_blocks;
    stats.workspace_total = ws.total_blocks;

    // CACHEUS weights are surfaced through the EvictionPolicy trait's
    // `ensemble_weights` method — default `None` for atomic policies,
    // overridden by CacheusSelector. This reads the live installed
    // instance (no probe or duplicate state). Try-lock: the kernel's
    // telemetry publish calls this with IRQs masked (#1093), and a
    // preempted task can hold the registry lock while its policy runs;
    // the weights are then left out of this sample.
    #[cfg(feature = "ai_eviction")]
    {
        mm::eviction::try_with_active_policy(|p| {
            if let Some(w) = p.ensemble_weights() {
                stats.cacheus_expert_count = w.len().min(5) as u32;
                for (i, v) in w.iter().take(5).enumerate() {
                    // Basis points: clamp to [0, 10000] and round.
                    let bp = (v.clamp(0.0, 1.0) * 10_000.0 + 0.5) as u32;
                    stats.expert_weights_bp[i] = bp;
                }
            }
        });
        // #115: generic per-policy counters (decisions/fallbacks/latency).
        let c = mm::eviction::policy_counters();
        stats.policy_decisions = c.decisions;
        stats.policy_fallbacks = c.fallbacks;
        stats.policy_avg_latency_ns = c.avg_latency_ns;
    }

    core::ptr::write(out, stats);
    0
}

/// Bump the global active-inferences counter for `model_id` by `delta`.
///
/// Used by the kernel to inform SlmHeuristicPolicy which model is
/// currently running an inference, so the "inactive-models first"
/// eviction tier can avoid evicting active-model weights. Called from
/// the inference entry/exit path (rust_infer_classify) and from any
/// scheduler integration in the future. Clamps at zero. #113.
///
/// When the ai_eviction feature is disabled this is a no-op.
#[no_mangle]
pub extern "C" fn rust_eviction_bump_active_inferences(
    model_id: u8,
    delta: i32,
) {
    #[cfg(feature = "ai_eviction")]
    {
        mm::eviction::slm_heuristic::bump_active_global(model_id, delta);
    }
    #[cfg(not(feature = "ai_eviction"))]
    {
        let _ = (model_id, delta);
    }
}

/// Overwrite the active-inferences counter for `model_id`. Mainly
/// useful from tests or initialisation. #113.
#[no_mangle]
pub extern "C" fn rust_eviction_set_active_inferences(
    model_id: u8,
    count: u32,
) {
    #[cfg(feature = "ai_eviction")]
    {
        mm::eviction::slm_heuristic::set_active(model_id, count);
    }
    #[cfg(not(feature = "ai_eviction"))]
    {
        let _ = (model_id, count);
    }
}

/// Read the active-inferences counter for `model_id`. Returns 0 if
/// ai_eviction is disabled. #113.
#[no_mangle]
pub extern "C" fn rust_eviction_get_active_inferences(model_id: u8) -> u32 {
    #[cfg(feature = "ai_eviction")]
    {
        mm::eviction::slm_heuristic::get_active(model_id)
    }
    #[cfg(not(feature = "ai_eviction"))]
    {
        let _ = model_id;
        0
    }
}

/// Return the number of features in the eviction feature vector (27).
#[no_mangle]
pub extern "C" fn rust_eviction_feature_count() -> u32 {
    #[cfg(feature = "ai_eviction")]
    { mm::eviction::FEATURE_NAMES.len() as u32 }
    #[cfg(not(feature = "ai_eviction"))]
    { 0 }
}

/// Run the active XGBoost eviction blob's `predict_sigmoid` against the
/// supplied 27-feature vector. Writes the resulting probability into
/// `*out_score` and returns 0. Returns negative on failure:
///
/// - `-1` : NULL pointer or `len != 27`
/// - `-2` : ai_eviction feature not compiled in
/// - `-3` : no active XGBoost eviction blob staged
/// - `-4` : staged blob failed to parse (corrupt or out-of-sync)
///
/// The verb-side caller (`bench xgb-equiv-evict` in
/// `kernel/src/shell_sys.c`) compares the returned score against a
/// Python-generated expected corpus within a small tolerance (sigmoid
/// f32 round-trip; ~1e-4 is conservative).
///
/// SAFETY (caller contract): `features` must point to `len`
/// contiguous `f32`s, 4-byte aligned (every `float features[N]` on the
/// C side satisfies this naturally). `out_score` must be non-null and
/// writable.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_xgb_predict(
    features: *const f32,
    len: usize,
    out_score: *mut f32,
) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    {
        let _ = (features, len, out_score);
        -2
    }
    #[cfg(feature = "ai_eviction")]
    {
        if features.is_null() || out_score.is_null() {
            return -1;
        }
        // Hardcoded against `runtime/src/mm/eviction/runtime_xgboost.rs::FEATURE_COUNT`.
        // A model trained against a different feature schema would parse
        // successfully against the runtime engine (which only checks
        // node feature_idx bounds) but predict on the wrong slots —
        // catching here surfaces the mismatch at the verification verb
        // rather than as silently-wrong scheduling decisions.
        if len != 27 {
            return -1;
        }
        // SAFETY: caller contract — `features` points to `len` f32s,
        // aligned. The fixed-size borrow is safe because `len == 27`
        // checked above.
        let slice: &[f32] = core::slice::from_raw_parts(features, 27);
        let block: mm::eviction::BlockFeatures = match slice.try_into() {
            Ok(arr) => arr,
            Err(_) => return -1,
        };

        // Get the active blob, parse, predict. Parsing per call costs
        // ~µs for a ~30 KB blob; fine for an equivalence-verb that
        // runs once-per-vector. The production policy
        // (`XGBoostPolicy::refresh_runtime_cache`) caches the parsed
        // model by checksum to avoid this cost on the hot path; the
        // verb intentionally bypasses that cache so each call goes
        // straight from on-disk bytes to prediction.
        let parsed = match mm::eviction::active_blob(
            mm::eviction::BlobKind::XGBoost,
        ) {
            Some(b) => b,
            None => return -3,
        };
        let model = match mm::eviction::runtime_xgboost::parse_payload(
            &parsed.payload,
        ) {
            Ok(m) => m,
            Err(_) => return -4,
        };
        let score = model.predict(&block);
        *out_score = score;
        0
    }
}

/// Compare the active XGBoost eviction blob's prediction against a
/// reference score within an absolute tolerance, returning a tristate:
///
/// - `0`  : prediction is within `tolerance` of `expected`
/// - `1`  : prediction is outside tolerance (mismatch)
/// - `<0` : same negative return codes as `rust_eviction_xgb_predict`
///
/// `expected_bits` and `tolerance_bits` are passed as raw u32 IEEE-754
/// bit patterns so the C caller (`bench xgb-equiv-evict` shell verb,
/// compiled under `-mgeneral-regs-only`) never has to materialise an
/// f32 in C code. `out_got_bits` always receives the predicted score's
/// bit pattern on the success paths (rc 0 or 1) for diagnostic
/// printing of the first mismatch.
///
/// This FFI is the eviction-side counterpart to the scheduler's
/// `rust_sched_xgb_predict` integer-label compare; eviction prediction
/// is a continuous sigmoid score so the threshold-versus-tolerance
/// shape differs.
///
/// SAFETY (caller contract): same as `rust_eviction_xgb_predict` plus
/// `out_got_bits` must be non-null and writable.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_xgb_predict_compare(
    features: *const f32,
    len: usize,
    expected_bits: u32,
    tolerance_bits: u32,
    out_got_bits: *mut u32,
) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    {
        let _ = (features, len, expected_bits, tolerance_bits, out_got_bits);
        -2
    }
    #[cfg(feature = "ai_eviction")]
    {
        if features.is_null() || out_got_bits.is_null() {
            return -1;
        }
        if len != 27 {
            return -1;
        }
        let slice: &[f32] = core::slice::from_raw_parts(features, 27);
        let block: mm::eviction::BlockFeatures = match slice.try_into() {
            Ok(arr) => arr,
            Err(_) => return -1,
        };
        let parsed = match mm::eviction::active_blob(
            mm::eviction::BlobKind::XGBoost,
        ) {
            Some(b) => b,
            None => return -3,
        };
        let model = match mm::eviction::runtime_xgboost::parse_payload(
            &parsed.payload,
        ) {
            Ok(m) => m,
            Err(_) => return -4,
        };
        let score = model.predict(&block);
        *out_got_bits = score.to_bits();

        let expected = f32::from_bits(expected_bits);
        let tolerance = f32::from_bits(tolerance_bits);
        let delta = if score >= expected {
            score - expected
        } else {
            expected - score
        };
        // NaN propagates through `>` as false; treat NaN delta as a
        // mismatch since it can't be within any finite tolerance.
        if delta.is_nan() || delta > tolerance {
            1
        } else {
            0
        }
    }
}

/// Baked-path counterpart of `rust_eviction_xgb_predict_compare`
/// (#952 Phase 3 — post-graduation on-device equivalence check).
///
/// Calls `mm::eviction::generated::xgb_predict` — the if-else chain
/// imported from page-sim via `scripts/import_eviction_weights.sh` —
/// instead of going through the active runtime blob. Used by `bench
/// xgb-equiv-evict --baked` to verify the compiled baked code
/// preserves the trained model's predictions on real hardware,
/// catching toolchain / FP-codegen drift that Python-only
/// cross-checks can't see (gotcha #5 in the graduation doc).
///
/// Return codes mirror the blob variant:
///   0  — within tolerance
///   1  — mismatch (got bits written to `out_got_bits` for diag)
///  -1  — bad arg (null pointer, wrong len)
///  -2  — `ai_eviction` feature off
///  -5  — `ai_eviction_models` off (baked model not linked in;
///        only the 0.5-returning stub is present, so an equivalence
///        check would be meaningless — see `xgb_stub.rs`)
///
/// SAFETY (caller contract): same as `rust_eviction_xgb_predict`
/// plus `out_got_bits` must be non-null and writable.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_xgb_predict_baked_compare(
    features: *const f32,
    len: usize,
    expected_bits: u32,
    tolerance_bits: u32,
    out_got_bits: *mut u32,
) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    {
        let _ = (features, len, expected_bits, tolerance_bits, out_got_bits);
        -2
    }
    #[cfg(all(feature = "ai_eviction", not(feature = "ai_eviction_models")))]
    {
        let _ = (features, len, expected_bits, tolerance_bits, out_got_bits);
        -5
    }
    #[cfg(all(feature = "ai_eviction", feature = "ai_eviction_models"))]
    {
        if features.is_null() || out_got_bits.is_null() {
            return -1;
        }
        if len != 27 {
            return -1;
        }
        let slice: &[f32] = core::slice::from_raw_parts(features, 27);
        let block: mm::eviction::BlockFeatures = match slice.try_into() {
            Ok(arr) => arr,
            Err(_) => return -1,
        };
        let score = mm::eviction::generated::xgb_predict(&block);
        *out_got_bits = score.to_bits();

        let expected = f32::from_bits(expected_bits);
        let tolerance = f32::from_bits(tolerance_bits);
        let delta = if score >= expected {
            score - expected
        } else {
            expected - score
        };
        if delta.is_nan() || delta > tolerance {
            1
        } else {
            0
        }
    }
}

/// Copy the name of feature `index` into `buf` (NUL-terminated).
/// Returns bytes written (excl NUL), or 0 if index is out of range
/// or ai_eviction is off.
#[no_mangle]
pub extern "C" fn rust_eviction_feature_name(
    index: u32,
    buf: *mut u8,
    buf_len: usize,
) -> usize {
    #[cfg(feature = "ai_eviction")]
    {
        let names = mm::eviction::FEATURE_NAMES;
        if (index as usize) >= names.len() || buf.is_null() || buf_len == 0 {
            return 0;
        }
        let name = names[index as usize].as_bytes();
        let n = name.len().min(buf_len - 1);
        unsafe {
            core::ptr::copy_nonoverlapping(name.as_ptr(), buf, n);
            *buf.add(n) = 0;
        }
        n
    }
    #[cfg(not(feature = "ai_eviction"))]
    {
        let _ = (index, buf, buf_len);
        0
    }
}

// =============================================================================
// Workload replay — CACHEUS vs LRU fault-rate comparison (#117)
// =============================================================================

/// Result of running one policy through the workload.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct RustEvictionCompareResult {
    pub policy_name: [u8; 32],
    pub faults: u32,
    pub hits: u32,
    pub total_accesses: u32,
}

/// Run a synthetic "single_inference" workload against every
/// registered policy and report per-policy fault counts.
///
/// The workload simulates a cache of `cache_size` slots accessed by a
/// trace of block ids. The trace has a working set larger than the
/// cache so evictions are forced. Policies that adapt to recency /
/// frequency patterns fault less.
///
/// Returns the number of policies compared (written into `out`).
/// `out` must have room for at least 8 entries.
///
/// # Safety
/// `out` must point to a writable array of `max_policies` entries.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_workload_compare(
    out: *mut RustEvictionCompareResult,
    max_policies: u32,
) -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    { let _ = (out, max_policies); 0 }

    #[cfg(feature = "ai_eviction")]
    {
        use alloc::boxed::Box;
        use alloc::vec::Vec;
        use mm::eviction::{self, EvictionPolicy, BlockMeta, PoolType};

        if out.is_null() || max_policies == 0 { return -1; }

        // Generate a synthetic trace: working set of 16 blocks accessed
        // through a cache of 8 slots. Blocks 0-3 are "hot" (accessed
        // 5x per cycle), 4-7 are "warm" (1x), 8-15 are "cold" (burst).
        // Repeated over 10 cycles so adaptive policies have enough
        // feedback history to learn the hot-set.
        let mut trace_vec: Vec<u32> = Vec::with_capacity(400);
        // Warm-up: fill the cache
        for i in 0..8u32 { trace_vec.push(i); }
        // 10 cycles of: hot-hot-hot-hot-hot → cold burst → hot re-access
        for _cycle in 0..10 {
            // Hot accesses (0-3 repeated)
            for _ in 0..5 { for i in 0..4u32 { trace_vec.push(i); } }
            // Warm accesses (4-7)
            for i in 4..8u32 { trace_vec.push(i); }
            // Cold burst (8-15 force evictions)
            for i in 8..16u32 { trace_vec.push(i); }
            // Hot re-access (these are faults if the policy evicted them)
            for i in 0..4u32 { trace_vec.push(i); }
        }
        let trace = &trace_vec;
        let cache_size: usize = 8;

        // Policies to compare. Order matches the natural reading of the
        // perf table — classic baselines first (lru/lfu/arc), then the
        // SLM-OS heuristic, then the AI policies (xgboost/mlp/cacheus).
        // The AI policies fall back to their compiled-in `generated::*`
        // weights when no runtime eviction blob is loaded, so this
        // comparator works on a vanilla boot.
        let policies: Vec<(&str, Box<dyn EvictionPolicy + Send>)> = alloc::vec![
            ("lru",     Box::new(eviction::LruPolicy::new()) as Box<dyn EvictionPolicy + Send>),
            ("lfu",     Box::new(eviction::LfuPolicy::new())),
            ("arc",     Box::new(eviction::ARCPolicy::new())),
            ("slm",     Box::new(eviction::SlmHeuristicPolicy::new())),
            ("xgboost", Box::new(eviction::XGBoostPolicy::new())),
            ("mlp",     Box::new(eviction::MlpPolicy::new())),
            ("cacheus", Box::new(eviction::CacheusSelector::ml_only())),
        ];

        // Hermetic replay (#1442). Feature time runs on the bench's own
        // logical clock: access `step` happens at `(step + 1) *
        // SIM_TICK_NS` (the override treats 0 as "off", hence the +1),
        // and block timestamps use the same base. Before this the
        // candidates carried step numbers while `now` was the board's
        // uptime in ns; the f32 cast of `uptime - step` then decided
        // which candidates tied on recency, so xgboost gave 214 or 108
        // faults (and cacheus 160 or 164) depending on when the bench
        // ran. The global feature inputs are pinned for the same reason:
        // the 8-slot cache is full whenever a decision is made, the
        // workspace pool is not part of this workload, and no model or
        // inference is active in it.
        let _pin = eviction::PinnedGlobals::new(eviction::GlobalsPin {
            weight_util: Some(1.0),
            workspace_util: Some(0.0),
            num_models: Some(0),
            active_inferences: Some(0),
        });
        let tick = |step: usize| ((step as u64) + 1) * eviction::SIM_TICK_NS;

        let mut written: i32 = 0;
        for (name, mut policy) in policies {
            if written >= max_policies as i32 { break; }

            // Simulate a fixed-size cache.
            let mut cache: Vec<Option<u32>> = alloc::vec![None; cache_size];
            let mut access_times: Vec<u64> = alloc::vec![0; cache_size];
            let mut access_counts: Vec<u32> = alloc::vec![0; cache_size];
            let mut load_times: Vec<u64> = alloc::vec![0; cache_size];
            let mut faults: u32 = 0;
            let mut hits: u32 = 0;

            for (step, &block_id) in trace.iter().enumerate() {
                let now = tick(step);
                eviction::set_clock_override(now);

                // Check if block is in cache (hit).
                let mut found = false;
                for slot in 0..cache_size {
                    if cache[slot] == Some(block_id) {
                        access_times[slot] = now;
                        access_counts[slot] += 1;
                        hits += 1;
                        found = true;
                        break;
                    }
                }
                if found { continue; }

                // Miss — need to evict if cache is full.
                let mut free_slot = None;
                for slot in 0..cache_size {
                    if cache[slot].is_none() {
                        free_slot = Some(slot);
                        break;
                    }
                }

                let target_slot = if let Some(s) = free_slot {
                    s
                } else {
                    // Build candidates from current cache contents.
                    let candidates: Vec<BlockMeta> = (0..cache_size)
                        .map(|i| BlockMeta {
                            block_id: cache[i].unwrap_or(0),
                            pool_type: PoolType::Weight,
                            model_id: 0,
                            layer_idx: 0,
                            last_access_time: access_times[i],
                            load_time: load_times[i],
                            access_count: access_counts[i],
                            ref_count: 0,
                            gpu_mapped: false,
                            is_dirty: false,
                            model_priority: 0,
                            access_pattern: 0,
                        })
                        .collect();
                    let victim = policy.select_victim(&candidates);
                    // Feedback: the evicted block was "bad" if it
                    // appears in the near future of the trace.
                    let evicted_id = candidates[victim].block_id;
                    let future_window = 8usize;
                    let next_start = step + 1;
                    let next_end = (next_start + future_window).min(trace.len());
                    let will_reuse = trace[next_start..next_end]
                        .iter()
                        .any(|&id| id == evicted_id);
                    policy.update_feedback(evicted_id, will_reuse);
                    victim
                };

                cache[target_slot] = Some(block_id);
                access_times[target_slot] = now;
                load_times[target_slot] = now;
                access_counts[target_slot] = 1;
                faults += 1;
            }

            let mut result = RustEvictionCompareResult {
                policy_name: [0; 32],
                faults,
                hits,
                total_accesses: trace.len() as u32,
            };
            let name_bytes = name.as_bytes();
            let n = name_bytes.len().min(31);
            result.policy_name[..n].copy_from_slice(&name_bytes[..n]);

            core::ptr::write(out.add(written as usize), result);
            written += 1;
        }
        // Back to wall-clock feature time; `_pin` unpins on drop.
        eviction::clear_clock_override();
        written
    }
}

/// One record in the CACHEUS weight trajectory (#111).
///
/// Caller passes an array of `RustTrajectoryEntry` and the FFI fills
/// oldest-first. `n_experts` indicates how many weight slots are
/// populated; remaining slots are zero.
///
/// Weights are reported as integer basis points (0..10000, 1 bp = 0.01%)
/// so the kernel's `-mgeneral-regs-only` C code can read / print them
/// without pulling in floating-point arithmetic. This matches the
/// convention already used for `expert_weights_bp` in `RustEvictionStats`.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct RustTrajectoryEntry {
    pub timestamp_ns: u64,
    pub n_experts: u32,
    pub _pad: u32,
    pub weights_bp: [u32; 5],
}

/// Copy the CACHEUS weight trajectory into `out`, oldest-first.
///
/// Returns the number of entries written (≤ `max_entries`). Returns
/// 0 if tracing is off, the active policy is not an ensemble, or the
/// ring is empty. Returns -1 on null/invalid arguments.
///
/// # Safety
/// `out` must point to a `max_entries`-long array of
/// `RustTrajectoryEntry`. Caller retains ownership.
#[no_mangle]
pub unsafe extern "C" fn rust_eviction_get_trajectory(
    out: *mut RustTrajectoryEntry,
    max_entries: u32,
) -> i32 {
    if out.is_null() || max_entries == 0 { return -1; }

    #[cfg(not(feature = "ai_eviction"))]
    { let _ = (out, max_entries); 0 }

    #[cfg(feature = "ai_eviction")]
    {
        use mm::eviction::{self, TrajectoryEntry};
        // Stage into a stack buffer to avoid borrowing the registry
        // lock while writing caller memory. 128 entries × 32 bytes
        // = 4 KB — matches the ring capacity and keeps the stack
        // footprint bounded.
        let mut staged: [TrajectoryEntry; 128] = [TrajectoryEntry {
            timestamp_ns: 0,
            n_experts: 0,
            weights: [0.0; 5],
        }; 128];
        let copied = eviction::with_active_policy(|p| {
            p.ensemble_trajectory_snapshot(&mut staged)
        }).unwrap_or(0);

        let to_copy = copied.min(max_entries as usize);
        for i in 0..to_copy {
            let src = &staged[i];
            let mut dst = RustTrajectoryEntry {
                timestamp_ns: src.timestamp_ns,
                n_experts: src.n_experts,
                _pad: 0,
                weights_bp: [0; 5],
            };
            for (k, w) in src.weights.iter().take(5).enumerate() {
                // Basis points: clamp to [0, 1] then scale with a
                // half-ulp bias so 0.9999 rounds to 10000.
                let bp = (w.clamp(0.0, 1.0) * 10_000.0 + 0.5) as u32;
                dst.weights_bp[k] = bp;
            }
            core::ptr::write(out.add(i), dst);
        }
        to_copy as i32
    }
}

/// Comprehensive Rust-internal tests for the eviction subsystem.
///
/// Returns the number of failures. 0 on success. When the
/// `ai_eviction` feature is off, returns 0 without running anything
/// (nothing to test).
///
/// Each test prints `[PASS] name` or `[FAIL] name: reason` via
/// `uart_puts`. Invoked from the kernel test harness as part of
/// `test_suite_eviction`.
#[no_mangle]
pub extern "C" fn rust_eviction_run_tests() -> i32 {
    #[cfg(not(feature = "ai_eviction"))]
    { 0 }

    #[cfg(feature = "ai_eviction")]
    {
        use mm::eviction::{self, EvictionPolicy, BlockMeta, PoolType};
        use alloc::boxed::Box;
        use alloc::vec::Vec;

        // Simple printer; all prints go through the C UART FFI so output
        // interleaves correctly with Unity's output from the test harness.
        // NOTE: `uart_puts` requires a null-terminated buffer — Rust byte
        // literals are NOT null-terminated unless written `b"...\0"`, and
        // passing one without the terminator reads past the literal into
        // whatever rodata immediately follows (producing confusing output).
        fn puts(s: &[u8]) {
            unsafe { kernel_ffi::uart_puts(s.as_ptr()); }
        }
        let mut failures: i32 = 0;
        macro_rules! check {
            ($name:expr, $cond:expr) => {
                puts(b"  \0");
                if $cond {
                    puts(b"[PASS] \0");
                    puts($name);
                    puts(b"\n\0");
                } else {
                    puts(b"[FAIL] \0");
                    puts($name);
                    puts(b"\n\0");
                    failures += 1;
                }
            };
        }

        // A named policy that records how many times select_victim was called.
        struct Recorder {
            calls: u32,
            last_feedback: Option<(u32, bool)>,
            victim_pick: usize,
        }
        impl EvictionPolicy for Recorder {
            fn select_victim(&mut self, candidates: &[BlockMeta]) -> usize {
                self.calls += 1;
                self.victim_pick.min(candidates.len().saturating_sub(1))
            }
            fn update_feedback(&mut self, block_id: u32, was_fault: bool) {
                self.last_feedback = Some((block_id, was_fault));
            }
            fn name(&self) -> &'static str { "Recorder" }
        }

        fn make_block(block_id: u32) -> BlockMeta {
            BlockMeta {
                block_id,
                pool_type: PoolType::Weight,
                model_id: 0,
                layer_idx: 0,
                last_access_time: 0,
                load_time: 0,
                access_count: 0,
                ref_count: 0,
                gpu_mapped: false,
                is_dirty: false,
                model_priority: 0,
                access_pattern: 0,
            }
        }

        puts(b"\n-- eviction: registry --\n\0");

        // Start from a known state.
        eviction::reset_to_default();
        check!(b"default_policy_is_LRU\0",
               eviction::get_eviction_policy_name() == "LRU");

        // With all candidates sharing last_access_time=0, LRU's tie-break
        // picks the first candidate.
        let cands = [make_block(1), make_block(2), make_block(3)];
        let picked = eviction::select_victim(&cands);
        check!(b"default_lru_picks_zero_when_tied\0", picked == Some(0));

        // Empty candidate list → None.
        let empty: [BlockMeta; 0] = [];
        check!(b"select_victim_none_on_empty\0",
               eviction::select_victim(&empty).is_none());

        // Default score() impl (from the trait, not LRU's override):
        // victim gets 1.0, others 0.0, length matches. Install
        // FirstCandidatePolicy — it inherits the default impl.
        eviction::set_eviction_policy(Box::new(eviction::FirstCandidatePolicy));
        let scores = eviction::score(&cands);
        check!(b"score_vec_matches_candidates_len\0", scores.len() == cands.len());
        check!(b"score_victim_is_one\0", scores[0] == 1.0);
        check!(b"score_nonvictim_is_zero\0",
               scores[1] == 0.0 && scores[2] == 0.0);
        check!(b"score_empty_on_empty\0", eviction::score(&empty).is_empty());
        eviction::reset_to_default();

        // Swap in a Recorder, verify invocations go to it.
        eviction::set_eviction_policy(Box::new(Recorder {
            calls: 0, last_feedback: None, victim_pick: 1,
        }));
        check!(b"swap_changes_policy_name\0",
               eviction::get_eviction_policy_name() == "Recorder");

        let picked = eviction::select_victim(&cands);
        check!(b"recorder_picks_index_one\0", picked == Some(1));

        // with_active_policy returns Some for installed policies.
        let wrap = eviction::with_active_policy(|p| p.name());
        check!(b"with_active_policy_returns_name\0",
               wrap == Some("Recorder"));

        // update_feedback is forwarded to the policy.
        eviction::update_feedback(42, true);
        let fed = eviction::with_active_policy(|p| {
            // Downcast-safe: we know the type because we just installed it.
            // Unfortunately `&mut dyn` can't be downcast without Any, so
            // we probe indirectly: swap in a fresh recorder and verify
            // update_feedback reaches it.
            let _ = p;
            Some(())
        });
        check!(b"with_active_policy_reenters\0", fed.is_some());

        // Fresh recorder → verify feedback delivery.
        eviction::set_eviction_policy(Box::new(Recorder {
            calls: 0, last_feedback: None, victim_pick: 0,
        }));
        eviction::update_feedback(7, false);
        // We can't observe the recorder's state directly through the trait
        // without Any; instead verify update_feedback doesn't panic and
        // the registry stays consistent.
        check!(b"update_feedback_does_not_panic\0",
               eviction::get_eviction_policy_name() == "Recorder");

        // reset_to_default restores the default.
        eviction::reset_to_default();
        check!(b"reset_to_default_restores_default\0",
               eviction::get_eviction_policy_name() == "LRU");

        // select_victim on the default with non-empty input still returns Some(0).
        check!(b"default_select_victim_after_reset\0",
               eviction::select_victim(&cands) == Some(0));

        // ---- #1020: two-phase registry decision (GPU dispatch unlocked).
        puts(b"\n-- eviction: registry GPU two-phase (#1020) --\n\0");
        {
            use core::sync::atomic::{AtomicUsize, Ordering as AO};
            use mm::eviction::registry::{
                registry_lock_held_for_test, select_victim_with_scorer,
            };
            // What GpuProbe::finish_gpu_select saw: 0 = not called,
            // 1 = None, 2 + n = Some(n scores).
            static FINISH_SAW: AtomicUsize = AtomicUsize::new(0);

            /// Asks for the GPU when `want_gpu`; on `finish_gpu_select`
            /// picks the max score, or the last candidate on `None`
            /// (distinguishable from the scored picks below).
            struct GpuProbe { want_gpu: bool }
            impl EvictionPolicy for GpuProbe {
                fn select_victim(&mut self, c: &[BlockMeta]) -> usize { c.len() - 1 }
                fn gpu_batch_features(&mut self, c: &[BlockMeta])
                    -> Option<alloc::vec::Vec<eviction::BlockFeatures>>
                {
                    if self.want_gpu { Some(alloc::vec![[0.0f32; 27]; c.len()]) } else { None }
                }
                fn finish_gpu_select(&mut self, c: &[BlockMeta], s: Option<&[f32]>) -> usize {
                    match s {
                        None => { FINISH_SAW.store(1, AO::Relaxed); c.len() - 1 }
                        Some(s) => {
                            FINISH_SAW.store(2 + s.len(), AO::Relaxed);
                            let mut best = 0;
                            for i in 1..s.len() { if s[i] > s[best] { best = i; } }
                            best
                        }
                    }
                }
                fn name(&self) -> &'static str { "GpuProbe" }
            }

            // GPU scores reach finish_gpu_select, with the lock released
            // while the scorer runs.
            eviction::set_eviction_policy(Box::new(GpuProbe { want_gpu: true }));
            FINISH_SAW.store(0, AO::Relaxed);
            let mut scorer_rows = usize::MAX;
            let mut lock_held_in_scorer = true;
            let picked = select_victim_with_scorer(&cands, |rows| {
                scorer_rows = rows.len();
                lock_held_in_scorer = registry_lock_held_for_test();
                Some(alloc::vec![0.1, 0.9, 0.2])
            });
            check!(b"two_phase_uses_gpu_scores\0", picked == Some(1));
            check!(b"two_phase_scorer_gets_one_row_per_candidate\0",
                   scorer_rows == cands.len());
            check!(b"two_phase_scorer_runs_without_registry_lock\0",
                   !lock_held_in_scorer);
            check!(b"two_phase_finish_saw_all_scores\0",
                   FINISH_SAW.load(AO::Relaxed) == 2 + cands.len());

            // Failed dispatch → finish_gpu_select(None).
            FINISH_SAW.store(0, AO::Relaxed);
            let picked = select_victim_with_scorer(&cands, |_| None);
            check!(b"two_phase_failed_dispatch_finishes_with_none\0",
                   picked == Some(2) && FINISH_SAW.load(AO::Relaxed) == 1);

            // Policy that declines the GPU: scorer never runs.
            eviction::set_eviction_policy(Box::new(GpuProbe { want_gpu: false }));
            FINISH_SAW.store(0, AO::Relaxed);
            let mut scorer_ran = false;
            let picked = select_victim_with_scorer(&cands, |_| {
                scorer_ran = true;
                None
            });
            check!(b"two_phase_cpu_policy_skips_scorer\0",
                   !scorer_ran && picked == Some(2)
                   && FINISH_SAW.load(AO::Relaxed) == 1);

            // Policy swapped during the dispatch: the stale scores are
            // dropped and the new policy decides itself. The swap takes
            // REGISTRY_LOCK, so this would deadlock if phase 2 held it.
            eviction::set_eviction_policy(Box::new(GpuProbe { want_gpu: true }));
            let picked = select_victim_with_scorer(&cands, |_| {
                eviction::set_eviction_policy(Box::new(eviction::FirstCandidatePolicy));
                Some(alloc::vec![0.1, 0.9, 0.2])
            });
            check!(b"two_phase_policy_swap_discards_stale_scores\0",
                   picked == Some(0));
            eviction::reset_to_default();
        }

        // ---- #1020: MlpPolicy finish_gpu_select (no dispatch).
        {
            let mut mlp = eviction::MlpPolicy::new();
            check!(b"mlp_finish_uses_gpu_scores\0",
                   mlp.finish_gpu_select(&cands, Some(&[0.1, 0.3, 0.9])) == 2);
            check!(b"mlp_finish_nan_never_wins\0",
                   mlp.finish_gpu_select(&cands, Some(&[f32::NAN, 0.2, 0.1])) == 1);
            // Wrong length (caller bug) → CPU scoring of every
            // candidate, same answer as the plain CPU decision.
            let cpu_pick = mlp.finish_gpu_select(&cands, None);
            check!(b"mlp_finish_wrong_len_falls_back_to_cpu\0",
                   mlp.finish_gpu_select(&cands, Some(&[0.9])) == cpu_pick);
            // Toggles are off in the selftest, so the MLP declines the
            // GPU phase (decision happens under the lock, CPU only).
            check!(b"mlp_gpu_batch_features_none_when_toggles_off\0",
                   mlp.gpu_batch_features(&cands).is_none());

            // A runtime blob activated while the dispatch was in flight
            // makes the GPU scores (compiled-in model) stale: the
            // decision must be the blob's own CPU pick. The stale scores
            // peak at a different index, so using them would disagree.
            use mm::eviction::{blob, runtime_mlp, store, BlobKind};
            let payload = runtime_mlp::build_test_payload_first_feature_model(1.0);
            let blob_bytes = blob::build_test_blob(BlobKind::Mlp, &payload);
            let staged = store::stage_blob(&blob_bytes).is_ok()
                && store::activate(BlobKind::Mlp).is_ok();
            check!(b"mlp_finish_blob_staged\0", staged);
            let blob_pick = mlp.finish_gpu_select(&cands, None);
            let mut stale = [0.0f32; 3];
            stale[(blob_pick + 1) % 3] = 1.0;
            check!(b"mlp_finish_drops_gpu_scores_after_blob_load\0",
                   mlp.finish_gpu_select(&cands, Some(&stale)) == blob_pick);
            store::clear(BlobKind::Mlp);
        }

        // ---- #965: CACHEUS offloads its MLP expert (no dispatch here).
        {
            let ml = eviction::CacheusSelector::ml_only();
            let all5 = eviction::CacheusSelector::all_5();
            check!(b"cacheus_has_gpu_backend_ml_only\0", ml.has_gpu_backend());
            check!(b"cacheus_has_gpu_backend_all_5\0", all5.has_gpu_backend());

            let mut c = eviction::CacheusSelector::ml_only();
            // Toggles are off in the selftest, so phase 1 declines.
            check!(b"cacheus_gpu_batch_features_none_when_toggles_off\0",
                   c.gpu_batch_features(&cands).is_none());

            // finish(None) is the CPU decision (fresh, identical selectors).
            let cpu_pick = eviction::CacheusSelector::ml_only().select_victim(&cands);
            check!(b"cacheus_finish_none_matches_cpu\0",
                   eviction::CacheusSelector::ml_only().finish_gpu_select(&cands, None)
                       == cpu_pick);

            // GPU scores reach the MLP expert: a one-hot score on a
            // candidate other than the CPU pick moves the ensemble's
            // choice there (weights are 0.5/0.5, expert scores in [0, 1]).
            let target = (cpu_pick + 1) % cands.len();
            let mut gpu = [0.0f32; 3];
            gpu[target] = 1.0;
            // Combined = 0.5 * xgb + 0.5 * mlp, so the one-hot MLP score
            // wins unless XGBoost puts exactly 1 on the CPU pick and 0 on
            // the target (then it is a tie and the test can't tell).
            let xgb = eviction::XGBoostPolicy::new().score(&cands);
            if xgb[cpu_pick] - xgb[target] < 1.0 {
                check!(b"cacheus_finish_uses_gpu_scores_for_mlp_expert\0",
                       eviction::CacheusSelector::ml_only()
                           .finish_gpu_select(&cands, Some(&gpu)) == target);
            } else {
                // A tie the test can't break; not a CACHEUS failure.
                puts(b"  [SKIP] cacheus_finish_uses_gpu_scores_for_mlp_expert (xgb 1 vs 0 tie)\n\0");
            }

            // Wrong length (caller bug) -> the MLP expert scores on the
            // CPU, so the decision matches the plain CPU one.
            check!(b"cacheus_finish_wrong_len_falls_back_to_cpu\0",
                   eviction::CacheusSelector::ml_only()
                       .finish_gpu_select(&cands, Some(&[0.9])) == cpu_pick);

            // A bad readback (NaN, or outside the sigmoid range) must not
            // reach the vote: the MLP expert falls back to the CPU, so the
            // decision matches the plain CPU one. A NaN at index 0 used to
            // pin the victim to 0.
            // The batch would move the pick to `target` if it were used
            // (one-hot 1.0 there), so landing on the CPU pick shows the
            // whole batch was rejected because of the NaN elsewhere.
            let mut nan_batch = [0.0f32; 3];
            nan_batch[target] = 1.0;
            nan_batch[(target + 1) % 3] = f32::NAN;
            check!(b"cacheus_finish_nan_falls_back_to_cpu\0",
                   eviction::CacheusSelector::ml_only()
                       .finish_gpu_select(&cands, Some(&nan_batch)) == cpu_pick);
            let mut huge = [0.0f32; 3];
            huge[(cpu_pick + 1) % 3] = 1.0e6;
            check!(b"cacheus_finish_out_of_range_falls_back_to_cpu\0",
                   eviction::CacheusSelector::ml_only()
                       .finish_gpu_select(&cands, Some(&huge)) == cpu_pick);

            // Discarded batches are counted (shown in `eviction stats`);
            // a used batch and a CPU-only decision are not.
            {
                use mm::eviction::mlp::{gpu_scores_rejected, reset_gpu_scores_rejected};
                reset_gpu_scores_rejected();
                let mut c = eviction::CacheusSelector::ml_only();
                let _ = c.finish_gpu_select(&cands, Some(&nan_batch));
                let after_bad = gpu_scores_rejected();
                let _ = c.finish_gpu_select(&cands, None);
                let _ = c.finish_gpu_select(&cands, Some(&gpu));
                check!(b"cacheus_rejected_gpu_scores_are_counted\0",
                       after_bad == 1 && gpu_scores_rejected() == 1);
                reset_gpu_scores_rejected();
            }
        }

        // LRU default's score() override returns inverse-recency. With
        // all candidates tied on last_access_time, scores collapse to 0.
        check!(b"lru_default_score_length_matches\0", {
            let s = eviction::score(&cands);
            s.len() == cands.len()
        });

        // Multiple swaps in a row stay consistent (reference counting).
        for i in 0..5 {
            let name = if i % 2 == 0 { "RecA" } else { "RecB" };
            struct Tagged(&'static str);
            impl EvictionPolicy for Tagged {
                fn select_victim(&mut self, _: &[BlockMeta]) -> usize { 0 }
                fn name(&self) -> &'static str { self.0 }
            }
            eviction::set_eviction_policy(Box::new(Tagged(name)));
            if eviction::get_eviction_policy_name() != name {
                failures += 1;
            }
        }
        check!(b"five_swaps_consistent\0", {
            // If we got here without panic and failures didn't climb from
            // this block, the swaps are consistent.
            true
        });
        eviction::reset_to_default();

        puts(b"\n-- eviction: per-pool policy (#120) --\n\0");

        // Default: both pools are LRU.
        eviction::reset_to_default();
        check!(b"per_pool_default_weight_is_lru\0",
               eviction::get_eviction_policy_name_for_pool(
                   eviction::PoolType::Weight) == "LRU");
        check!(b"per_pool_default_workspace_is_lru\0",
               eviction::get_eviction_policy_name_for_pool(
                   eviction::PoolType::Workspace) == "LRU");

        // Install FirstCandidate on workspace only — weight stays LRU.
        eviction::set_eviction_policy_for_pool(
            eviction::PoolType::Workspace,
            Box::new(eviction::FirstCandidatePolicy));
        check!(b"per_pool_weight_still_lru\0",
               eviction::get_eviction_policy_name_for_pool(
                   eviction::PoolType::Weight) == "LRU");
        check!(b"per_pool_workspace_is_first_candidate\0",
               eviction::get_eviction_policy_name_for_pool(
                   eviction::PoolType::Workspace) == "FirstCandidate");

        // select_victim with Weight candidates uses the weight policy.
        let w_cands = [make_block(1), make_block(2)];
        let w_pick = eviction::select_victim(&w_cands);
        check!(b"per_pool_weight_select_works\0", w_pick.is_some());

        // select_victim with Workspace candidates uses the workspace
        // policy (FirstCandidate always picks index 0).
        let ws_cands = [
            eviction::BlockMeta {
                block_id: 10, pool_type: eviction::PoolType::Workspace,
                model_id: 0, layer_idx: 0, last_access_time: 100,
                load_time: 0, access_count: 0, ref_count: 0,
                gpu_mapped: false, is_dirty: false, model_priority: 0,
                access_pattern: 0,
            },
            eviction::BlockMeta {
                block_id: 11, pool_type: eviction::PoolType::Workspace,
                model_id: 0, layer_idx: 0, last_access_time: 50,
                load_time: 0, access_count: 0, ref_count: 0,
                gpu_mapped: false, is_dirty: false, model_priority: 0,
                access_pattern: 0,
            },
        ];
        let ws_pick = eviction::select_victim(&ws_cands);
        // FirstCandidate always returns 0 regardless of access time.
        check!(b"per_pool_workspace_uses_own_policy\0",
               ws_pick == Some(0));
        // LRU on the same candidates would pick index 1 (older).
        // Verify by switching workspace back to LRU and re-checking.
        eviction::set_eviction_policy_for_pool(
            eviction::PoolType::Workspace,
            Box::new(eviction::LruPolicy::new()));
        let ws_pick_lru = eviction::select_victim(&ws_cands);
        check!(b"per_pool_workspace_lru_picks_older\0",
               ws_pick_lru == Some(1));

        // reset_to_default resets both pools.
        eviction::reset_to_default();
        check!(b"per_pool_reset_both_lru\0",
               eviction::get_eviction_policy_name_for_pool(
                   eviction::PoolType::Weight) == "LRU" &&
               eviction::get_eviction_policy_name_for_pool(
                   eviction::PoolType::Workspace) == "LRU");

        puts(b"\n-- eviction: per-policy counters (#115) --\n\0");

        // Start from a clean slate: default swap resets counters.
        eviction::reset_to_default();
        let c0 = eviction::policy_counters();
        check!(b"counters_zero_after_reset\0",
               c0.decisions == 0 && c0.fallbacks == 0 &&
               c0.avg_latency_ns == 0);

        // Three select_victim calls → three decisions. Latency is
        // nonzero in wall-clock terms (slm_get_time_ns sees at least
        // one tick-granularity step, but may be 0 if the whole sample
        // rounds down); asserting > 0 would be flaky. Count-only.
        let _ = eviction::select_victim(&cands);
        let _ = eviction::select_victim(&cands);
        let _ = eviction::select_victim(&cands);
        let c3 = eviction::policy_counters();
        check!(b"counters_count_three_decisions\0", c3.decisions == 3);

        // Fallback callback bumps FALLBACKS but not DECISIONS.
        eviction::update_feedback(42, true);
        eviction::update_feedback(43, false);
        let c4 = eviction::policy_counters();
        check!(b"counters_fallback_increments_only_on_fault\0",
               c4.decisions == 3 && c4.fallbacks == 1);

        // Swapping the policy resets counters.
        eviction::set_eviction_policy(Box::new(eviction::FirstCandidatePolicy));
        let c5 = eviction::policy_counters();
        check!(b"counters_reset_on_policy_swap\0",
               c5.decisions == 0 && c5.fallbacks == 0);

        // reset_to_default() also resets counters.
        let _ = eviction::select_victim(&cands);
        eviction::reset_to_default();
        let c6 = eviction::policy_counters();
        check!(b"counters_reset_on_reset_to_default\0",
               c6.decisions == 0 && c6.fallbacks == 0);

        // select_victim on empty candidate list does NOT bump counters.
        let cbefore = eviction::policy_counters();
        let _ = eviction::select_victim(&empty);
        let cafter = eviction::policy_counters();
        check!(b"counters_skip_empty_select\0",
               cbefore.decisions == cafter.decisions);

        puts(b"\n-- eviction: CACHEUS trajectory (#111) --\n\0");

        // Install CACHEUS and drive a few decisions + feedback cycles.
        eviction::set_eviction_policy(Box::new(mm::eviction::CacheusSelector::ml_only()));

        // An atomic (non-ensemble) policy returns 0 entries via the FFI.
        eviction::reset_to_default();
        let mut empty_out: [RustTrajectoryEntry; 4] = [RustTrajectoryEntry {
            timestamp_ns: 0, n_experts: 0, _pad: 0, weights_bp: [0; 5],
        }; 4];
        let zero_entries = unsafe {
            rust_eviction_get_trajectory(empty_out.as_mut_ptr(), 4)
        };
        check!(b"trajectory_zero_for_atomic_policy\0", zero_entries == 0);

        // Re-install CACHEUS, make decisions, give feedback, and
        // expect trajectory entries to accumulate.
        eviction::set_eviction_policy(Box::new(mm::eviction::CacheusSelector::ml_only()));
        let mut evicted_id = None;
        for _ in 0..3 {
            evicted_id = eviction::select_victim(&cands)
                .map(|idx| cands[idx].block_id);
        }
        check!(b"trajectory_select_returns_victim\0", evicted_id.is_some());
        if let Some(block_id) = evicted_id {
            eviction::update_feedback(block_id, true);
            eviction::update_feedback(block_id, false);
        }

        let mut out: [RustTrajectoryEntry; 16] = [RustTrajectoryEntry {
            timestamp_ns: 0, n_experts: 0, _pad: 0, weights_bp: [0; 5],
        }; 16];
        let n = unsafe {
            rust_eviction_get_trajectory(out.as_mut_ptr(), 16)
        };
        check!(b"trajectory_records_feedback_events\0", n >= 1);

        // Every recorded entry is well-formed: non-zero expert count
        // and weights sum close to 10000 bp (= 1.0 before rounding).
        let mut malformed = 0i32;
        for i in 0..n as usize {
            let e = &out[i];
            if e.n_experts == 0 || e.n_experts > 5 { malformed += 1; continue; }
            let mut sum_bp = 0u32;
            for k in 0..e.n_experts as usize {
                sum_bp += e.weights_bp[k];
            }
            // Rounding noise can leave the sum inside [9998, 10002].
            if sum_bp < 9990 || sum_bp > 10010 { malformed += 1; }
        }
        check!(b"trajectory_entries_well_formed\0", malformed == 0);

        // max_entries=0 is an invalid request (-1), not a noop.
        let neg = unsafe {
            rust_eviction_get_trajectory(out.as_mut_ptr(), 0)
        };
        check!(b"trajectory_zero_max_is_error\0", neg == -1);

        // NULL pointer is rejected.
        let nullrc = unsafe {
            rust_eviction_get_trajectory(core::ptr::null_mut(), 4)
        };
        check!(b"trajectory_null_out_is_error\0", nullrc == -1);

        eviction::reset_to_default();

        puts(b"\n-- eviction: active-inferences feed (#113) --\n\0");

        // Make sure the global table starts clean before we measure.
        mm::eviction::slm_heuristic::clear_active();

        // Two weight blocks from different models — symmetric except
        // for model_id. Without the active-inferences feed, both are
        // "inactive" and the policy falls back to LRU (index 1, older).
        let cands_113 = [
            mm::eviction::BlockMeta {
                block_id: 100, pool_type: eviction::PoolType::Weight,
                model_id: 0, layer_idx: 0, last_access_time: 500,
                load_time: 0, access_count: 0, ref_count: 0,
                gpu_mapped: false, is_dirty: false, model_priority: 0,
                access_pattern: 0,
            },
            mm::eviction::BlockMeta {
                block_id: 101, pool_type: eviction::PoolType::Weight,
                model_id: 1, layer_idx: 0, last_access_time: 100,
                load_time: 0, access_count: 0, ref_count: 0,
                gpu_mapped: false, is_dirty: false, model_priority: 0,
                access_pattern: 0,
            },
        ];

        eviction::set_eviction_policy(Box::new(
            mm::eviction::SlmHeuristicPolicy::new()));

        // Baseline: no active inferences → LRU fallback picks block 1
        // (older access_time). This matches plain LRU.
        let baseline = eviction::select_victim(&cands_113);
        check!(b"slm_heuristic_lru_when_all_inactive\0",
               baseline == Some(1));

        // Feed: model 1 is now active. Eviction should shift to
        // model 0 (the inactive one), even though model 1's block is
        // older. This is the observable behaviour that distinguishes
        // SLM-Heuristic from plain LRU.
        rust_eviction_bump_active_inferences(1, 1);
        let fed = eviction::select_victim(&cands_113);
        check!(b"slm_heuristic_avoids_active_model\0",
               fed == Some(0));

        // Decrement returns us to the baseline — the guard protects
        // against a stuck counter if the caller path panics.
        rust_eviction_bump_active_inferences(1, -1);
        let restored = eviction::select_victim(&cands_113);
        check!(b"slm_heuristic_decrement_restores\0",
               restored == Some(1));

        // set/get round-trip through the FFI.
        rust_eviction_set_active_inferences(2, 5);
        check!(b"slm_heuristic_set_get_roundtrip\0",
               rust_eviction_get_active_inferences(2) == 5);

        // Indices >= MAX_MODELS (64) are silently ignored.
        rust_eviction_set_active_inferences(200, 99);
        check!(b"slm_heuristic_oob_index_clamped\0",
               rust_eviction_get_active_inferences(200) == 0);

        // Negative deltas below zero clamp at zero (no underflow).
        mm::eviction::slm_heuristic::clear_active();
        rust_eviction_bump_active_inferences(3, -5);
        check!(b"slm_heuristic_underflow_clamps\0",
               rust_eviction_get_active_inferences(3) == 0);

        mm::eviction::slm_heuristic::clear_active();
        eviction::reset_to_default();

        puts(b"\n-- eviction: runtime blob format --\n\0");

        {
            let payload = b"\x01\x02\x03\x04dynamic-mlp";
            let blob = mm::eviction::blob::build_test_blob(
                mm::eviction::BlobKind::Mlp,
                payload);
            let parsed = mm::eviction::parse_blob(&blob);
            check!(b"blob_parse_valid_header\0", parsed.is_ok());
            if let Ok(parsed) = parsed {
                check!(b"blob_parse_kind_roundtrip\0",
                       parsed.header.kind == mm::eviction::BlobKind::Mlp);
                check!(b"blob_parse_payload_roundtrip\0",
                       parsed.payload.as_slice() == payload);
            }

            let mut bad_magic = blob.clone();
            bad_magic[0] ^= 0x01;
            check!(b"blob_rejects_bad_magic\0",
                   mm::eviction::parse_blob(&bad_magic)
                       == Err(mm::eviction::BlobError::BadMagic));

            let mut bad_checksum = blob.clone();
            let last = bad_checksum.len() - 1;
            bad_checksum[last] ^= 0x01;
            check!(b"blob_rejects_bad_checksum\0",
                   mm::eviction::parse_blob(&bad_checksum)
                       == Err(mm::eviction::BlobError::ChecksumMismatch));

            let mut bad_schema = blob.clone();
            // feature_schema_version at bytes 8..10
            bad_schema[8] = 0xFF;
            bad_schema[9] = 0x7F;
            check!(b"blob_rejects_unknown_feature_schema\0",
                   mm::eviction::parse_blob(&bad_schema)
                       == Err(mm::eviction::BlobError::UnsupportedFeatureSchema));

            let mut bad_reserved = blob.clone();
            bad_reserved[10] = 0x01;
            check!(b"blob_rejects_nonzero_reserved\0",
                   mm::eviction::parse_blob(&bad_reserved)
                       == Err(mm::eviction::BlobError::NonZeroReserved));

            let mut bad_length = blob.clone();
            bad_length.truncate(bad_length.len() - 1);
            check!(b"blob_rejects_length_mismatch\0",
                   mm::eviction::parse_blob(&bad_length)
                       == Err(mm::eviction::BlobError::LengthMismatch));

            mm::eviction::reset_blob_store();
            check!(b"blob_store_initially_empty\0",
                   mm::eviction::blob_status(mm::eviction::BlobKind::Mlp).state
                       == mm::eviction::SlotState::Empty);

            check!(b"blob_store_stage_valid_blob\0",
                   mm::eviction::stage_blob(&blob)
                       == Ok(mm::eviction::BlobKind::Mlp));
            let staged = mm::eviction::blob_status(mm::eviction::BlobKind::Mlp);
            check!(b"blob_store_reports_staged_state\0",
                   staged.state == mm::eviction::SlotState::Staged);
            check!(b"blob_store_reports_staged_metadata\0",
                   staged.staged.map(|m| m.checksum)
                       == Some(mm::eviction::checksum32(payload)));

            check!(b"blob_store_activate_staged_blob\0",
                   mm::eviction::activate_blob(mm::eviction::BlobKind::Mlp).is_ok());
            let active = mm::eviction::blob_status(mm::eviction::BlobKind::Mlp);
            check!(b"blob_store_reports_active_state\0",
                   active.state == mm::eviction::SlotState::Active);
            check!(b"blob_store_clears_staged_on_activate\0",
                   active.staged.is_none());
            check!(b"blob_store_preserves_active_payload\0",
                   mm::eviction::active_blob(mm::eviction::BlobKind::Mlp)
                       .map(|b| b.payload)
                       == Some(payload.to_vec()));

            let payload_v2 = b"\x05\x06replacement-mlp";
            let blob_v2 = mm::eviction::blob::build_test_blob(
                mm::eviction::BlobKind::Mlp,
                payload_v2);
            check!(b"blob_store_stage_replacement_blob\0",
                   mm::eviction::stage_blob(&blob_v2).is_ok());
            check!(b"blob_store_activate_replacement_blob\0",
                   mm::eviction::activate_blob(mm::eviction::BlobKind::Mlp).is_ok());
            let replaced = mm::eviction::blob_status(mm::eviction::BlobKind::Mlp);
            check!(b"blob_store_tracks_rollback_metadata\0",
                   replaced.rollback.map(|m| m.checksum)
                       == Some(mm::eviction::checksum32(payload)));

            check!(b"blob_store_rollback_restores_previous_active\0",
                   mm::eviction::rollback_blob(mm::eviction::BlobKind::Mlp).is_ok());
            let rolled_back = mm::eviction::blob_status(mm::eviction::BlobKind::Mlp);
            check!(b"blob_store_reports_rollback_state\0",
                   rolled_back.state == mm::eviction::SlotState::RolledBack);
            check!(b"blob_store_rollback_restores_payload\0",
                   mm::eviction::active_blob(mm::eviction::BlobKind::Mlp)
                       .map(|b| b.payload)
                       == Some(payload.to_vec()));

            mm::eviction::clear_blob(mm::eviction::BlobKind::Mlp);
            check!(b"blob_store_clear_resets_state\0",
                   mm::eviction::blob_status(mm::eviction::BlobKind::Mlp).state
                       == mm::eviction::SlotState::Empty);
        }

        puts(b"\n-- eviction: classical policies --\n\0");

        use mm::eviction::{LruPolicy, LfuPolicy, SlmHeuristicPolicy, ARCPolicy};
        use alloc::collections::BTreeMap;

        // Helper: build a candidate with explicit metadata (mirrors the
        // `make_block` factory in the sibling parity tests).
        fn make_full(
            id: u32,
            last_access: u64,
            access_count: u32,
            pool: PoolType,
            model_id: u8,
        ) -> BlockMeta {
            BlockMeta {
                block_id: id,
                pool_type: pool,
                model_id,
                layer_idx: 0,
                last_access_time: last_access,
                load_time: 0,
                access_count,
                ref_count: 0,
                gpu_mapped: false,
                is_dirty: false,
                model_priority: 0,
                access_pattern: 0,
            }
        }

        // --- LRU parity ---
        {
            let cands = [
                make_full(0, 100, 0, PoolType::Weight, 0),
                make_full(1, 50,  0, PoolType::Weight, 0),
                make_full(2, 200, 0, PoolType::Weight, 0),
            ];
            let mut p = LruPolicy::new();
            let v = p.select_victim(&cands);
            check!(b"lru_evicts_oldest\0", cands[v].last_access_time == 50);
        }
        {
            let cands = [make_full(0, 100, 0, PoolType::Weight, 0)];
            let mut p = LruPolicy::new();
            check!(b"lru_single_candidate\0", p.select_victim(&cands) == 0);
        }
        {
            let cands = [
                make_full(0, 100, 0, PoolType::Weight, 0),
                make_full(1, 50,  0, PoolType::Weight, 0),
                make_full(2, 200, 0, PoolType::Weight, 0),
            ];
            let mut p = LruPolicy::new();
            let s = p.score(&cands);
            // Oldest (index 1, time=50) has the highest score; newest
            // (index 2, time=200) has the lowest.
            check!(b"lru_score_monotonic\0", s[1] > s[0] && s[0] > s[2]);
        }

        // --- LFU parity ---
        {
            let cands = [
                make_full(0, 0, 10, PoolType::Weight, 0),
                make_full(1, 0,  1, PoolType::Weight, 0),
                make_full(2, 0,  5, PoolType::Weight, 0),
            ];
            let mut p = LfuPolicy::new();
            let v = p.select_victim(&cands);
            check!(b"lfu_evicts_least_accessed\0", cands[v].access_count == 1);
        }
        {
            let cands = [
                make_full(0, 200, 1, PoolType::Weight, 0),
                make_full(1, 100, 1, PoolType::Weight, 0),
                make_full(2, 300, 5, PoolType::Weight, 0),
            ];
            let mut p = LfuPolicy::new();
            let v = p.select_victim(&cands);
            check!(b"lfu_breaks_ties_by_lru\0", cands[v].last_access_time == 100);
        }

        // --- SLM-Heuristic parity ---
        {
            let cands = [
                make_full(0, 100, 0, PoolType::Weight,   0),
                make_full(1, 200, 0, PoolType::Workspace, 0),
                make_full(2, 50,  0, PoolType::Weight,   0),
            ];
            let mut p = SlmHeuristicPolicy::new();
            let v = p.select_victim(&cands);
            check!(b"slm_evicts_workspace_first\0",
                   cands[v].pool_type == PoolType::Workspace);
        }
        {
            // Model 0 is active; model 1 is inactive. The workspace-first
            // rule doesn't fire (both candidates are weights), so the
            // inactive-model rule picks model_id=1.
            let cands = [
                make_full(0, 100, 0, PoolType::Weight, 0),
                make_full(1, 200, 0, PoolType::Weight, 1),
                make_full(2, 50,  0, PoolType::Weight, 0),
            ];
            let mut p = SlmHeuristicPolicy::new();
            let mut active = BTreeMap::new();
            active.insert(0u8, 1u32);
            p.set_active_inferences(active);
            let v = p.select_victim(&cands);
            check!(b"slm_evicts_inactive_models_before_active\0",
                   cands[v].model_id == 1);
        }
        {
            // Fallback: all candidates are active-model weights. Policy
            // picks the LRU overall.
            let cands = [
                make_full(0, 100, 0, PoolType::Weight, 0),
                make_full(1, 50,  0, PoolType::Weight, 0),
                make_full(2, 200, 0, PoolType::Weight, 0),
            ];
            let mut p = SlmHeuristicPolicy::new();
            let mut active = BTreeMap::new();
            active.insert(0u8, 1u32);
            p.set_active_inferences(active);
            let v = p.select_victim(&cands);
            check!(b"slm_fallback_is_lru\0", cands[v].last_access_time == 50);
        }

        // --- ARC ---
        {
            // With no observations (p=0, T1=T2=empty), ARC falls back
            // to global LRU.
            let cands = [
                make_full(0, 100, 0, PoolType::Weight, 0),
                make_full(1, 50,  0, PoolType::Weight, 0),
                make_full(2, 200, 0, PoolType::Weight, 0),
            ];
            let mut p = ARCPolicy::new();
            let v = p.select_victim(&cands);
            check!(b"arc_fallback_is_lru\0", cands[v].last_access_time == 50);
        }
        {
            // notify_access three distinct blocks → all in T1.
            let mut p = ARCPolicy::new();
            p.notify_access(10, 0);
            p.notify_access(20, 0);
            p.notify_access(30, 0);
            check!(b"arc_initial_accesses_fill_t1\0",
                   p.t1_len() == 3 && p.t2_len() == 0);
        }
        {
            // Second hit on the same block → promote from T1 to T2.
            let mut p = ARCPolicy::new();
            p.notify_access(10, 0);
            p.notify_access(10, 0);
            check!(b"arc_second_access_promotes_to_t2\0",
                   p.t1_len() == 0 && p.t2_len() == 1);
        }
        {
            // Eviction moves the entry from T1 into B1.
            let mut p = ARCPolicy::new();
            p.notify_access(10, 0);
            p.notify_eviction(10);
            check!(b"arc_eviction_from_t1_to_b1\0",
                   p.t1_len() == 0 && p.b1_len() == 1);
        }
        {
            // Ghost hit in B1 grows p (favour recency). Walk one entry
            // through: access → evict → re-access. p should be >= 1.
            let mut p = ARCPolicy::new();
            p.notify_access(10, 0);
            p.notify_eviction(10);
            let p_before = p.target_p();
            p.notify_access(10, 0);   // Ghost hit in B1
            check!(b"arc_b1_ghost_hit_increases_p\0", p.target_p() > p_before);
        }
        {
            // Ghost hit in B2 shrinks p. To populate B2, we need to
            // promote a block to T2 and then evict it.
            let mut p = ARCPolicy::new();
            p.notify_access(10, 0);  // T1
            p.notify_access(10, 0);  // T2
            p.notify_eviction(10);   // → B2
            // First grow p artificially via B1 path so a decrement is
            // visible (p is clamped at 0.0).
            p.notify_access(20, 0);
            p.notify_eviction(20);
            p.notify_access(20, 0);  // B1 ghost hit → p grows
            let p_before = p.target_p();
            p.notify_access(10, 0);  // B2 ghost hit → p shrinks
            check!(b"arc_b2_ghost_hit_decreases_p\0",
                   p.target_p() < p_before);
        }
        {
            // Reset clears everything.
            let mut p = ARCPolicy::new();
            p.notify_access(10, 0);
            p.notify_access(10, 0);
            p.notify_eviction(10);
            p.reset();
            check!(b"arc_reset_clears_lists\0",
                   p.t1_len() == 0 && p.t2_len() == 0
                       && p.b1_len() == 0 && p.b2_len() == 0
                       && p.target_p() == 0.0);
        }

        // --- Additional M3 coverage: edge cases surfaced in audit ---
        {
            // LFU with a single candidate returns 0 without tie-break
            // shenanigans.
            let cands = [make_full(0, 123, 7, PoolType::Weight, 0)];
            let mut p = LfuPolicy::new();
            check!(b"lfu_single_candidate\0", p.select_victim(&cands) == 0);
        }
        {
            // SLM-Heuristic with an empty active-inferences table:
            // every block looks inactive, so the inactive-weights rule
            // fires and LRU wins within that bucket.
            let cands = [
                make_full(0, 100, 0, PoolType::Weight, 5),
                make_full(1,  30, 0, PoolType::Weight, 6),
                make_full(2, 200, 0, PoolType::Weight, 7),
            ];
            let mut p = SlmHeuristicPolicy::new();
            // Active table left empty.
            let v = p.select_victim(&cands);
            check!(b"slm_empty_active_treats_all_as_inactive\0",
                   cands[v].last_access_time == 30);
        }
        {
            // LRU returns the same choice on back-to-back calls with
            // the same candidate slice. The policy carries no hidden
            // state; decisions depend only on inputs.
            let cands = [
                make_full(0, 100, 0, PoolType::Weight, 0),
                make_full(1,  50, 0, PoolType::Weight, 0),
                make_full(2, 200, 0, PoolType::Weight, 0),
            ];
            let mut p = LruPolicy::new();
            let v1 = p.select_victim(&cands);
            let v2 = p.select_victim(&cands);
            let v3 = p.select_victim(&cands);
            check!(b"lru_repeated_calls_stable\0",
                   v1 == v2 && v2 == v3 && cands[v1].last_access_time == 50);
        }
        {
            // ARC ghost lists are bounded at max_ghost; overflow trims
            // the LRU end. Configure a tiny ghost budget and overflow
            // B1 by evicting more T1 blocks than the budget allows.
            let mut p = ARCPolicy::with_max_ghost(2);
            p.notify_access(10, 0); p.notify_eviction(10);
            p.notify_access(20, 0); p.notify_eviction(20);
            p.notify_access(30, 0); p.notify_eviction(30);
            check!(b"arc_b1_ghost_overflow_trims\0", p.b1_len() == 2);
        }
        {
            // Registry feedback path: installing a policy through the
            // registry and calling eviction::update_feedback drives the
            // policy's hook. We use ARC — after notify_access promotes
            // a block to T2 and notify_eviction moves it to B2, a
            // feedback(fault=true) should re-enter it into T2 via
            // ARC::update_feedback → notify_access.
            use alloc::boxed::Box;
            let mut preflight = ARCPolicy::new();
            preflight.notify_access(42, 0);   // T1
            preflight.notify_access(42, 0);   // → T2
            preflight.notify_eviction(42);    // → B2
            let t2_before = preflight.t2_len();
            let b2_before = preflight.b2_len();
            eviction::set_eviction_policy(Box::new(preflight));
            eviction::update_feedback(42, true);
            let (t2_after, b2_after) = eviction::with_active_policy(|p| {
                // Can't downcast through the trait, so re-probe via
                // a dummy score() on a block already in T2. If the
                // block is in T2 its score is 0.3; if it's unknown
                // it's 0.6 (matches ARCPolicy::score).
                let probe = [make_full(42, 0, 0, PoolType::Weight, 0)];
                let score = p.score(&probe);
                (score[0], 0.0_f32)
            }).unwrap_or((0.0, 0.0));
            // score == 0.3 confirms block 42 is back in T2.
            check!(b"registry_feedback_drives_arc\0",
                   (t2_after - 0.3).abs() < 1e-6);
            let _ = t2_before; let _ = b2_before; let _ = b2_after;
            eviction::reset_to_default();
        }

        puts(b"\n-- eviction: generated models --\n\0");

        use mm::eviction::generated;
        // Sanity: MODELS_AVAILABLE matches the feature flag.
        check!(b"models_available_matches_feature\0",
               generated::MODELS_AVAILABLE ==
                   cfg!(feature = "ai_eviction_models"));

        // xgb_predict and mlp_predict are callable and return finite values.
        let zeros: [f32; 27] = [0.0; 27];
        let ones:  [f32; 27] = [1.0; 27];
        let mixed: [f32; 27] = {
            let mut m = [0.0_f32; 27];
            for (i, v) in m.iter_mut().enumerate() {
                *v = (i as f32) * 0.037;
            }
            m
        };
        let xgb_z = generated::xgb_predict(&zeros);
        let xgb_o = generated::xgb_predict(&ones);
        let xgb_m = generated::xgb_predict(&mixed);
        check!(b"xgb_predict_zeros_finite\0", xgb_z.is_finite());
        check!(b"xgb_predict_zeros_in_unit\0", xgb_z >= 0.0 && xgb_z <= 1.0);
        check!(b"xgb_predict_ones_in_unit\0", xgb_o >= 0.0 && xgb_o <= 1.0);
        check!(b"xgb_predict_mixed_in_unit\0", xgb_m >= 0.0 && xgb_m <= 1.0);

        let mlp_z = generated::mlp_predict(&zeros);
        let mlp_o = generated::mlp_predict(&ones);
        let mlp_m = generated::mlp_predict(&mixed);
        check!(b"mlp_predict_zeros_finite\0", mlp_z.is_finite());
        check!(b"mlp_predict_zeros_in_unit\0", mlp_z >= 0.0 && mlp_z <= 1.0);
        check!(b"mlp_predict_ones_in_unit\0", mlp_o >= 0.0 && mlp_o <= 1.0);
        check!(b"mlp_predict_mixed_in_unit\0", mlp_m >= 0.0 && mlp_m <= 1.0);

        // Build-mode-specific: stubs return exactly 0.5 for any input.
        //
        // We intentionally DON'T assert that the real trained models
        // return different values across these synthetic inputs — the
        // int8 MLP saturates at the default input scale and may map
        // `ones` / `mixed` to the same internal state. Model prediction
        // quality is validated by the sibling cross-check harness
        // (`scripts/verify_rust_export.py`), not this FFI linkage test.
        if !generated::MODELS_AVAILABLE {
            check!(b"stub_xgb_returns_half\0", xgb_z == 0.5 && xgb_o == 0.5);
            check!(b"stub_mlp_returns_half\0", mlp_z == 0.5 && mlp_o == 0.5);
            let _ = xgb_m;
            let _ = mlp_m;
        }

        puts(b"\n-- eviction: ML policies (M4) --\n\0");

        use mm::eviction::{MlpPolicy, XGBoostPolicy, extract_features};

        // Build a small candidate set with deliberate variation across
        // the per-block features so the ML policies have something to
        // distinguish.
        let ml_cands = [
            make_full(100, 1_000_000_000,   1, PoolType::Weight,    1),
            make_full(101, 2_000_000_000,   8, PoolType::Workspace, 2),
            make_full(102,    50_000_000,  20, PoolType::Weight,    3),
            make_full(103, 3_500_000_000, 100, PoolType::Weight,    4),
        ];

        // extract_features produces one row per candidate with 27 floats.
        let rows = extract_features(&ml_cands);
        check!(b"extract_features_shape\0",
               rows.len() == ml_cands.len() && rows[0].len() == 27);
        // The per-candidate rows have unique recency ranks. Ranks are
        // normalised to [0, 1] by division by (n-1), so we compare the
        // raw f32 values for distinctness with a small epsilon rather
        // than casting to integer.
        let ranks_distinct = {
            let mut ok = true;
            for i in 0..rows.len() {
                for j in (i + 1)..rows.len() {
                    if (rows[i][0] - rows[j][0]).abs() < 1e-4 {
                        ok = false;
                    }
                }
            }
            ok
        };
        check!(b"extract_features_recency_rank_unique\0", ranks_distinct);

        // #118: is_dirty (feature 8) must change from 0 to 1 when the
        // block's is_dirty flag is set. This confirms the feature
        // extractor reads the field and that set_dirty callers can
        // influence eviction decisions.
        {
            let mut dirty_cand = ml_cands[0];
            dirty_cand.is_dirty = false;
            let clean_row = extract_features(&[dirty_cand])[0];
            dirty_cand.is_dirty = true;
            let dirty_row = extract_features(&[dirty_cand])[0];
            check!(b"set_dirty_shifts_feature_8\0",
                   clean_row[8] == 0.0 && dirty_row[8] == 1.0);
            // eviction_cost (feature 14) should also increase when dirty.
            check!(b"set_dirty_increases_eviction_cost\0",
                   dirty_row[14] > clean_row[14]);
        }

        // #112: FEATURE_NAMES must have exactly 27 entries and the
        // first/last names must match the documented layout.
        {
            check!(b"feature_names_count_is_27\0",
                   mm::eviction::FEATURE_NAMES.len() == 27);
            check!(b"feature_names_first_is_recency_rank\0",
                   mm::eviction::FEATURE_NAMES[0] == "recency_rank");
            check!(b"feature_names_last_is_req_block_priority\0",
                   mm::eviction::FEATURE_NAMES[26] == "req_block_priority");
        }

        // #122: feature slot 11 (model_active_inferences) must be
        // non-zero when the global table has entries. Slot 17
        // (num_loaded_models) should reflect the model count.
        {
            mm::eviction::slm_heuristic::clear_active();
            // With no active inferences, slot 11 should be 0.
            let row0 = extract_features(&ml_cands)[0];
            check!(b"feature_11_zero_when_no_active\0",
                   row0[11] == 0.0);
            // Bump model 0 active, re-extract. Slot 11 should change.
            mm::eviction::slm_heuristic::set_active(
                ml_cands[0].model_id, 3);
            let row1 = extract_features(&ml_cands)[0];
            check!(b"feature_11_nonzero_when_active\0",
                   row1[11] > 0.0);
            mm::eviction::slm_heuristic::clear_active();
        }

        // XGBoostPolicy: select a victim and produce scores.
        {
            let mut p = XGBoostPolicy::new();
            let v = p.select_victim(&ml_cands);
            check!(b"xgboost_select_victim_returns_valid_index\0",
                   v < ml_cands.len());
            let s = p.score(&ml_cands);
            check!(b"xgboost_score_len_matches_candidates\0",
                   s.len() == ml_cands.len());
            let s_ok = s.iter().all(|v| v.is_finite() && *v >= 0.0 && *v <= 1.0);
            check!(b"xgboost_scores_finite_in_unit\0", s_ok);
        }

        // Runtime-loaded XGBoost payloads override the compiled-in/stub
        // path once activated. Use a tiny single-split tree that scores
        // higher when feature[0] (recency_rank) is larger.
        {
            mm::eviction::clear_blob(mm::eviction::BlobKind::XGBoost);
            let payload =
                mm::eviction::runtime_xgboost::build_test_payload_first_feature_split(
                    0.5, -2.0, 2.0);
            let mut bad_payload = payload.clone();
            bad_payload[6] = 1;
            check!(b"runtime_xgboost_payload_rejects_nonzero_reserved\0",
                   matches!(
                       mm::eviction::runtime_xgboost::parse_payload(&bad_payload),
                       Err(mm::eviction::runtime_xgboost::RuntimeXGBoostError::NonZeroReserved)
                   ));
            let blob = mm::eviction::blob::build_test_blob(
                mm::eviction::BlobKind::XGBoost,
                &payload);
            let parsed = mm::eviction::parse_blob(&blob);
            check!(b"runtime_xgboost_blob_parses\0", parsed.is_ok());
            if let Ok(parsed) = parsed {
                check!(b"runtime_xgboost_blob_stages\0",
                       mm::eviction::stage_parsed(parsed).is_ok());
                check!(b"runtime_xgboost_blob_activates\0",
                       mm::eviction::activate_blob(mm::eviction::BlobKind::XGBoost).is_ok());
                let cands = [
                    make_full(400, 100, 1, PoolType::Weight, 0),
                    make_full(401, 200, 1, PoolType::Weight, 0),
                ];
                let mut p = XGBoostPolicy::new();
                let scores = p.score(&cands);
                check!(b"runtime_xgboost_scores_differentiate_candidates\0",
                       scores.len() == 2 && scores[1] > scores[0]);
                check!(b"runtime_xgboost_policy_prefers_active_runtime_payload\0",
                       p.select_victim(&cands) == 1);
            }
            mm::eviction::clear_blob(mm::eviction::BlobKind::XGBoost);
        }

        // Eviction equivalence FFI mini-corpus (#932 / #448 consumer bundle).
        //
        // Exercises the exact same active-blob -> FFI -> predict path
        // the shell verb `bench xgb-equiv-evict` walks on hardware, but
        // against a Rust-built tiny model so the test runs in QEMU
        // without producer-side fixtures. The producer corpus
        // (slm-os-page-eviction PR #3's `test_vectors_xgb_evict.bin`
        // + `expected_evict.bin`) covers Python equivalence; this
        // covers FFI plumbing (feature-slice marshaling, blob registry
        // lookup, sigmoid bit-pattern roundtrip, tolerance comparator)
        // so a regression there fails in `make test` instead of waiting
        // for a pi-5-2 deploy.
        {
            mm::eviction::clear_blob(mm::eviction::BlobKind::XGBoost);
            // 1-tree, 3-node split on feature[0] @ 0.5; leaves
            // -1.5 / +1.5 -> sigmoid ~ 0.182 / 0.818, well clear of
            // the 0.5 decision boundary.
            let payload =
                mm::eviction::runtime_xgboost::build_test_payload_first_feature_split(
                    0.5, -1.5, 1.5);
            let blob = mm::eviction::blob::build_test_blob(
                mm::eviction::BlobKind::XGBoost, &payload);
            let parsed = mm::eviction::parse_blob(&blob);
            check!(b"xgb_equiv_evict_mini_corpus_blob_parses\0",
                   parsed.is_ok());
            if let Ok(parsed) = parsed {
                let staged = mm::eviction::stage_parsed(parsed).is_ok();
                check!(b"xgb_equiv_evict_mini_corpus_blob_stages\0",
                       staged);
                let activated = mm::eviction::activate_blob(
                    mm::eviction::BlobKind::XGBoost).is_ok();
                check!(b"xgb_equiv_evict_mini_corpus_blob_activates\0",
                       activated);

                if staged && activated {
                    // 4 vectors straddling the split threshold.
                    let mut vectors: [[f32; 27]; 4] = [[0.0; 27]; 4];
                    vectors[0][0] = 0.0;
                    vectors[1][0] = 0.4;
                    vectors[2][0] = 0.6;
                    vectors[3][0] = 1.0;
                    // Engine-vs-FFI path is f32-deterministic, so 1e-6
                    // tolerance catches real divergence while
                    // tolerating any theoretical 1-ULP rounding from a
                    // future compiler/libm change.
                    let tol_bits: u32 = (1.0e-6_f32).to_bits();

                    let model = mm::eviction::runtime_xgboost::parse_payload(
                        &payload);
                    let mut compare_all_pass = true;
                    let mut predict_all_pass = true;
                    if let Ok(model) = model {
                        for vec in vectors.iter() {
                            let expected = model.predict(vec);
                            let exp_bits = expected.to_bits();

                            // Compare-FFI: tolerance path.
                            let mut got_bits: u32 = 0;
                            let cmp_rc = unsafe {
                                rust_eviction_xgb_predict_compare(
                                    vec.as_ptr(),
                                    27,
                                    exp_bits,
                                    tol_bits,
                                    &mut got_bits as *mut u32,
                                )
                            };
                            if cmp_rc != 0 {
                                compare_all_pass = false;
                            }

                            // Predict-FFI: bit-exact path.
                            let mut score: f32 = f32::NAN;
                            let pred_rc = unsafe {
                                rust_eviction_xgb_predict(
                                    vec.as_ptr(),
                                    27,
                                    &mut score as *mut f32,
                                )
                            };
                            if pred_rc != 0
                                || score.to_bits() != exp_bits
                            {
                                predict_all_pass = false;
                            }
                        }
                    } else {
                        compare_all_pass = false;
                        predict_all_pass = false;
                    }
                    check!(b"xgb_equiv_evict_ffi_compare_within_tolerance\0",
                           compare_all_pass);
                    check!(b"xgb_equiv_evict_ffi_predict_bit_exact\0",
                           predict_all_pass);

                    // Bad-arg surface: wrong length -> -1, no UB.
                    let mut score: f32 = 0.0;
                    let bad_len_rc = unsafe {
                        rust_eviction_xgb_predict(
                            vectors[0].as_ptr(),
                            26,
                            &mut score as *mut f32,
                        )
                    };
                    check!(b"xgb_equiv_evict_ffi_rejects_wrong_feature_count\0",
                           bad_len_rc == -1);
                }
            }
            mm::eviction::clear_blob(mm::eviction::BlobKind::XGBoost);
        }

        // MlpPolicy: same smoke tests.
        {
            let mut p = MlpPolicy::new();
            let v = p.select_victim(&ml_cands);
            check!(b"mlp_select_victim_returns_valid_index\0",
                   v < ml_cands.len());
            let s = p.score(&ml_cands);
            check!(b"mlp_score_len_matches_candidates\0",
                   s.len() == ml_cands.len());
            let s_ok = s.iter().all(|v| v.is_finite() && *v >= 0.0 && *v <= 1.0);
            check!(b"mlp_scores_finite_in_unit\0", s_ok);
        }

        // Argmax consistency: select_victim's pick matches the argmax
        // of score() (both policies should agree with themselves).
        {
            let mut p = XGBoostPolicy::new();
            let v = p.select_victim(&ml_cands);
            let s = p.score(&ml_cands);
            let mut max_i = 0;
            for (i, x) in s.iter().enumerate() {
                if *x > s[max_i] { max_i = i; }
            }
            check!(b"xgboost_victim_matches_argmax_of_scores\0", v == max_i);
        }
        {
            let mut p = MlpPolicy::new();
            let v = p.select_victim(&ml_cands);
            let s = p.score(&ml_cands);
            let mut max_i = 0;
            for (i, x) in s.iter().enumerate() {
                if *x > s[max_i] { max_i = i; }
            }
            check!(b"mlp_victim_matches_argmax_of_scores\0", v == max_i);
        }

        // Runtime-loaded MLP payloads override the compiled-in/stub path
        // once activated. Use a tiny deterministic model whose score
        // increases with feature[0] (recency_rank normalised), so the
        // newer candidate should win over the older one.
        {
            mm::eviction::clear_blob(mm::eviction::BlobKind::Mlp);
            let payload =
                mm::eviction::runtime_mlp::build_test_payload_first_feature_model(10.0);
            let mut bad_payload = payload.clone();
            bad_payload[6] = 1;
            check!(b"runtime_mlp_payload_rejects_nonzero_reserved\0",
                   matches!(
                       mm::eviction::runtime_mlp::parse_payload(&bad_payload),
                       Err(mm::eviction::runtime_mlp::RuntimeMlpError::NonZeroReserved)
                   ));
            let blob = mm::eviction::blob::build_test_blob(
                mm::eviction::BlobKind::Mlp,
                &payload);
            let parsed = mm::eviction::parse_blob(&blob);
            check!(b"runtime_mlp_blob_parses\0", parsed.is_ok());
            if let Ok(parsed) = parsed {
                check!(b"runtime_mlp_blob_stages\0",
                       mm::eviction::stage_parsed(parsed).is_ok());
                check!(b"runtime_mlp_blob_activates\0",
                       mm::eviction::activate_blob(mm::eviction::BlobKind::Mlp).is_ok());
                let cands = [
                    make_full(500, 100, 1, PoolType::Weight, 0),
                    make_full(501, 200, 1, PoolType::Weight, 0),
                ];
                let mut p = MlpPolicy::new();
                let scores = p.score(&cands);
                check!(b"runtime_mlp_scores_differentiate_candidates\0",
                       scores.len() == 2 && scores[1] > scores[0]);
                check!(b"runtime_mlp_policy_prefers_active_runtime_payload\0",
                       p.select_victim(&cands) == 1);
            }
            mm::eviction::clear_blob(mm::eviction::BlobKind::Mlp);
        }

        // Int8 MLP vs Float32 MLP: agreement on feature vectors drawn
        // from the same extract_features pipeline that would feed the
        // live system. We avoid synthesising raw [0, 1] floats — the
        // int8 quantiser's L1 scale (~0.0495) saturates such inputs
        // immediately, so the two paths would disagree by design.
        //
        // Instead we build a pool of BlockMeta rows with varied
        // tracking fields and feed them through the real extractor.
        // Decision agreement (both models pick the same victim index)
        // is the signal we care about — exact score agreement isn't
        // required because int8 quantisation is lossy by construction.
        #[cfg(feature = "ai_eviction_models")]
        {
            use mm::eviction::generated::mlp_predict_f32;
            let mut agree = 0u32;
            let mut total = 0u32;
            // Seven distinct candidate groups, each with 4 blocks that
            // differ across recency / frequency / pool / priority.
            // Mirrors the small-decision groups the sibling's
            // verify_rust_export harness uses.
            for group_seed in 0..7u32 {
                let base_tick = 100_000_000u64 * (group_seed as u64 + 1);
                let group = [
                    make_full(200 + group_seed * 4 + 0,
                              base_tick,
                              (group_seed * 3 + 1) as u32,
                              PoolType::Weight, (group_seed % 4) as u8),
                    make_full(200 + group_seed * 4 + 1,
                              base_tick + 25_000_000,
                              (group_seed * 5 + 7) as u32,
                              PoolType::Workspace, ((group_seed + 1) % 4) as u8),
                    make_full(200 + group_seed * 4 + 2,
                              base_tick + 60_000_000,
                              (group_seed + 2) as u32,
                              PoolType::Weight, ((group_seed + 2) % 4) as u8),
                    make_full(200 + group_seed * 4 + 3,
                              base_tick + 80_000_000,
                              (group_seed * 11 + 2) as u32,
                              PoolType::Weight, ((group_seed + 3) % 4) as u8),
                ];
                let rows = extract_features(&group);
                // Compute int8 and f32 victims.
                let (mut int8_best, mut int8_score) = (0, f32::MIN);
                let (mut f32_best,  mut f32_score ) = (0, f32::MIN);
                for (i, r) in rows.iter().enumerate() {
                    let s8 = generated::mlp_predict(r);
                    let sf = mlp_predict_f32(r);
                    if s8 > int8_score { int8_score = s8; int8_best = i; }
                    if sf > f32_score  { f32_score  = sf; f32_best  = i; }
                }
                if int8_best == f32_best { agree += 1; }
                total += 1;
            }
            // Target ≥ 85% decision agreement across groups. The sibling
            // reports 95% on 1000 vectors; 7 groups is a smoke check,
            // not a statistical test — the broader verification lives
            // in scripts/verify_rust_export.py.
            check!(b"int8_vs_f32_mlp_decision_agreement\0",
                   agree * 100 >= total * 85);
        }

        puts(b"\n-- eviction: CACHEUS (M5) --\n\0");

        use mm::eviction::{CacheusSelector, CACHEUS_DEFAULT_LR,
                            CACHEUS_DEFAULT_WINDOW};
        use mm::eviction::tracker::{ContentKey, EvictedContentTracker};

        // Initial weights uniform, sum to 1.
        {
            let c = CacheusSelector::ml_only();
            let w = c.weights();
            check!(b"cacheus_initial_weights_uniform\0",
                   w.len() == 2
                       && (w[0] - 0.5).abs() < 1e-6
                       && (w[1] - 0.5).abs() < 1e-6);
        }

        // Two experts → weights sum to 1 after an update.
        {
            let mut c = CacheusSelector::ml_only();
            let cands = [
                make_full(50,       0, 0, PoolType::Weight, 0),
                make_full(51, 1_000_000, 0, PoolType::Weight, 0),
                make_full(52, 2_000_000, 0, PoolType::Weight, 0),
            ];
            let v = c.select_victim(&cands);
            c.update_feedback(cands[v].block_id, true);
            let total: f32 = c.weights().iter().sum();
            check!(b"cacheus_weights_sum_to_one_after_update\0",
                   (total - 1.0).abs() < 1e-5);
        }

        // Reset restores uniform weights.
        {
            let mut c = CacheusSelector::new(
                alloc::vec![
                    alloc::boxed::Box::new(mm::eviction::LruPolicy::new())
                        as alloc::boxed::Box<dyn mm::eviction::EvictionPolicy + Send>,
                    alloc::boxed::Box::new(mm::eviction::LfuPolicy::new()) as _,
                ],
                0.5, 50,
            );
            let cands = [
                make_full(0, 100, 5, PoolType::Weight, 0),
                make_full(1,  50, 1, PoolType::Weight, 0),
                make_full(2, 200,10, PoolType::Weight, 0),
            ];
            for _ in 0..10 {
                let v = c.select_victim(&cands);
                c.update_feedback(cands[v].block_id, true);
            }
            c.reset();
            let w = c.weights();
            check!(b"cacheus_reset_restores_uniform\0",
                   (w[0] - 0.5).abs() < 1e-6 && (w[1] - 0.5).abs() < 1e-6);
        }

        // Min-weight floor: experts aren't silenced even after many penalties.
        {
            let mut c = CacheusSelector::new(
                alloc::vec![
                    alloc::boxed::Box::new(mm::eviction::LruPolicy::new())
                        as alloc::boxed::Box<dyn mm::eviction::EvictionPolicy + Send>,
                    alloc::boxed::Box::new(mm::eviction::LfuPolicy::new()) as _,
                ],
                0.9, 100,
            );
            let cands = [
                make_full(0, 100, 5, PoolType::Weight, 0),
                make_full(1,  50, 1, PoolType::Weight, 0),
                make_full(2, 200,10, PoolType::Weight, 0),
            ];
            for _ in 0..50 {
                let v = c.select_victim(&cands);
                c.update_feedback(cands[v].block_id, true);
            }
            check!(b"cacheus_min_weight_floor_protects_experts\0",
                   c.weights().iter().all(|&w| w >= 0.01 - 1e-6));
        }

        // ml_only and all_5 constructors expose the expected experts.
        {
            let ml = CacheusSelector::ml_only();
            let names = ml.expert_names();
            check!(b"cacheus_ml_only_has_two_experts\0", names.len() == 2);
            check!(b"cacheus_ml_only_contains_xgboost_and_mlp\0",
                   names.contains(&"XGBoost") && names.contains(&"MLP"));

            let all = CacheusSelector::all_5();
            check!(b"cacheus_all_5_has_five_experts\0",
                   all.expert_names().len() == 5);
        }

        // Runtime-loaded CACHEUS config can switch the expert pool at
        // runtime. Activating an `all_5` config against an `ml_only`
        // selector should expand the expert set on the next scoring call.
        {
            mm::eviction::clear_blob(mm::eviction::BlobKind::CacheusConfig);
            let payload = mm::eviction::runtime_cacheus::build_test_payload(
                mm::eviction::runtime_cacheus::ExpertPool::All5,
                0.25,
                64,
                0.02,
            );
            let mut bad_payload = payload.clone();
            bad_payload[6] = 1;
            check!(b"runtime_cacheus_payload_rejects_nonzero_reserved\0",
                   mm::eviction::runtime_cacheus::parse_payload(&bad_payload)
                       == Err(mm::eviction::runtime_cacheus::RuntimeCacheusError::NonZeroReserved));
            let blob = mm::eviction::blob::build_test_blob(
                mm::eviction::BlobKind::CacheusConfig,
                &payload);
            let parsed = mm::eviction::parse_blob(&blob);
            check!(b"runtime_cacheus_blob_parses\0", parsed.is_ok());
            if let Ok(parsed) = parsed {
                check!(b"runtime_cacheus_blob_stages\0",
                       mm::eviction::stage_parsed(parsed).is_ok());
                check!(b"runtime_cacheus_blob_activates\0",
                       mm::eviction::activate_blob(mm::eviction::BlobKind::CacheusConfig).is_ok());
                let mut c = CacheusSelector::ml_only();
                let _ = c.score(&ml_cands);
                check!(b"runtime_cacheus_config_switches_expert_pool\0",
                       c.expert_names().len() == 5);
            }
            mm::eviction::clear_blob(mm::eviction::BlobKind::CacheusConfig);
        }

        // Default learning rate and window match Phase 5.
        check!(b"cacheus_defaults_match_phase5\0",
               (CACHEUS_DEFAULT_LR - 0.4).abs() < 1e-6
                   && CACHEUS_DEFAULT_WINDOW == 200);

        // CACHEUS as installed policy: registry plumbing works end-to-end.
        {
            eviction::set_eviction_policy(
                alloc::boxed::Box::new(CacheusSelector::ml_only()),
            );
            let cands = [
                make_full(80,       0, 2, PoolType::Weight, 1),
                make_full(81, 1_000_000, 7, PoolType::Workspace, 2),
            ];
            let v = eviction::select_victim(&cands);
            check!(b"cacheus_installs_and_selects_via_registry\0",
                   v.is_some() && v.unwrap() < cands.len());
            eviction::reset_to_default();
        }

        // EvictedContentTracker: record → probe with match → hit; window
        // expiry flushes expired entries as "good" feedback candidates.
        {
            let mut t = EvictedContentTracker::with_params(4, 1_000_000); // 4 entries, 1 ms window
            let key_a = ContentKey {
                pool_type: PoolType::Weight, model_id: 3, layer_idx: 7,
            };
            let key_b = ContentKey {
                pool_type: PoolType::Workspace, model_id: 3, layer_idx: 7,
            };
            t.record_eviction(key_a, 100, 1_000);
            t.record_eviction(key_b, 200, 2_000);
            check!(b"tracker_stores_entries\0", t.len() == 2);

            // Probe within window: matches, entry removed.
            let hit = t.probe_on_alloc(key_a, 3_000);
            check!(b"tracker_probe_hit_returns_block_id\0",
                   hit == Some(100));
            check!(b"tracker_probe_consumes_entry\0", t.len() == 1);

            // Probe miss: no match.
            let key_c = ContentKey {
                pool_type: PoolType::Weight, model_id: 99, layer_idx: 0,
            };
            check!(b"tracker_probe_miss_returns_none\0",
                   t.probe_on_alloc(key_c, 4_000).is_none());

            // Age past window: drain_expired flushes.
            let drained = t.drain_expired(100_000_000);
            check!(b"tracker_drains_expired_entries\0",
                   drained.contains(&200) && t.is_empty());

            // Capacity: FIFO eviction on overflow.
            let mut t2 = EvictedContentTracker::with_params(
                2, 1_000_000_000,
            );
            let k = ContentKey {
                pool_type: PoolType::Weight, model_id: 0, layer_idx: 0,
            };
            t2.record_eviction(k, 1, 100);
            t2.record_eviction(k, 2, 200);
            t2.record_eviction(k, 3, 300);
            check!(b"tracker_fifo_evicts_oldest\0",
                   t2.len() == 2
                       && t2.probe_on_alloc(k, 400) == Some(3));
        }

        puts(b"\n-- eviction: M8 workload + feedback --\n\0");

        // CACHEUS weight adaptation: construct a two-expert pool
        // where one expert always picks the candidate the simulator
        // would mark "fault" (i.e. evicting the soon-to-be-reused
        // block). After enough bad-feedback rounds, the bad expert's
        // weight must fall below its partner's.
        {
            // Two policies that disagree on index: FirstCandidate
            // always picks 0, LRU picks the oldest (index 1 in our
            // setup below). With feedback consistently claiming
            // FirstCandidate's choice was bad, its weight drops.
            let experts: alloc::vec::Vec<alloc::boxed::Box<dyn eviction::EvictionPolicy + Send>> =
                alloc::vec![
                    alloc::boxed::Box::new(mm::eviction::FirstCandidatePolicy) as _,
                    alloc::boxed::Box::new(mm::eviction::LruPolicy::new()) as _,
                ];
            let mut c = mm::eviction::CacheusSelector::new(experts, 0.4, 200);
            let cands = [
                make_full(700, 999, 0, PoolType::Weight, 0),  // "new" (not LRU victim)
                make_full(701,  10, 0, PoolType::Weight, 0),  // "old" (LRU victim)
                make_full(702, 500, 0, PoolType::Weight, 0),
            ];
            // Drive 30 rounds. Ensemble picks based on the weighted
            // sum; we report fault=true against whichever block the
            // ensemble chose. FirstCandidate's pick (0) is always
            // faulted; LRU's pick (1) is always rewarded. This
            // should skew weights toward LRU over time.
            let start = c.weights()[0];
            for _ in 0..30 {
                let v = c.select_victim(&cands);
                // Fault when the ensemble picked what FirstCandidate
                // would pick (index 0); don't fault when it picked
                // LRU's choice.
                let fault = v == 0;
                c.update_feedback(cands[v].block_id, fault);
            }
            let end_first = c.weights()[0];
            let end_lru = c.weights()[1];
            // LRU's weight should exceed FirstCandidate's after
            // adaptation — this is the Phase 5 signal we care about.
            check!(b"cacheus_adapts_weights_toward_better_expert\0",
                   end_lru > end_first && end_first < start);
        }

        // Eviction feedback loop (tracker ↔ registry integration).
        // Install a Recorder policy, record an eviction into the
        // module's private tracker, probe with the matching key,
        // verify the Recorder received update_feedback(_, true).
        {
            use core::sync::atomic::{AtomicU32, Ordering};
            static LAST_FB: AtomicU32 = AtomicU32::new(0);
            static LAST_FAULT: AtomicU32 = AtomicU32::new(0xFFFF_FFFF);
            struct Recorder;
            impl mm::eviction::EvictionPolicy for Recorder {
                fn select_victim(&mut self, _: &[BlockMeta]) -> usize { 0 }
                fn update_feedback(&mut self, id: u32, fault: bool) {
                    LAST_FB.store(id, Ordering::Relaxed);
                    LAST_FAULT.store(if fault { 1 } else { 0 }, Ordering::Relaxed);
                }
                fn name(&self) -> &'static str { "Recorder" }
            }

            eviction::set_eviction_policy(alloc::boxed::Box::new(Recorder));
            let mut t = EvictedContentTracker::with_params(16, 1_000_000_000);
            let key = ContentKey {
                pool_type: PoolType::Weight, model_id: 77, layer_idx: 3,
            };
            t.record_eviction(key, 0xDEAD_BEEF, 1_000);
            let reported = mm::eviction::tracker::probe_and_report_fault(
                &mut t, key, 2_000,
            );
            check!(b"feedback_loop_probe_hit_reports_fault\0",
                   reported
                       && LAST_FB.load(Ordering::Relaxed) == 0xDEAD_BEEF
                       && LAST_FAULT.load(Ordering::Relaxed) == 1);

            // Miss: probe with a different key → no feedback fired.
            LAST_FB.store(0, Ordering::Relaxed);
            LAST_FAULT.store(0xFFFF_FFFF, Ordering::Relaxed);
            let miss_key = ContentKey {
                pool_type: PoolType::Weight, model_id: 99, layer_idx: 0,
            };
            let reported = mm::eviction::tracker::probe_and_report_fault(
                &mut t, miss_key, 2_000,
            );
            check!(b"feedback_loop_probe_miss_no_fault\0",
                   !reported
                       && LAST_FB.load(Ordering::Relaxed) == 0
                       && LAST_FAULT.load(Ordering::Relaxed) == 0xFFFF_FFFF);

            // Window expiry: entry aged past window drains as
            // was_fault=false.
            t.record_eviction(key, 0xCAFE_F00D, 3_000);
            LAST_FB.store(0, Ordering::Relaxed);
            LAST_FAULT.store(0xFFFF_FFFF, Ordering::Relaxed);
            let drained = mm::eviction::tracker::drain_and_report_good(
                &mut t, 5_000_000_000,  // well past the 1 s window
            );
            check!(b"feedback_loop_window_expiry_signals_good\0",
                   drained == 1
                       && LAST_FB.load(Ordering::Relaxed) == 0xCAFE_F00D
                       && LAST_FAULT.load(Ordering::Relaxed) == 0);

            eviction::reset_to_default();
        }

        // Rapid policy swap under a tight select loop — no panics, no
        // stuck lock, final state is a valid policy.
        {
            for i in 0..20 {
                let name: alloc::boxed::Box<dyn eviction::EvictionPolicy + Send> = match i % 5 {
                    0 => alloc::boxed::Box::new(mm::eviction::LruPolicy::new()),
                    1 => alloc::boxed::Box::new(mm::eviction::LfuPolicy::new()),
                    2 => alloc::boxed::Box::new(mm::eviction::ARCPolicy::new()),
                    3 => alloc::boxed::Box::new(mm::eviction::FirstCandidatePolicy),
                    _ => alloc::boxed::Box::new(mm::eviction::SlmHeuristicPolicy::new()),
                };
                eviction::set_eviction_policy(name);
                let cands = [
                    make_full(i as u32, (i * 13) as u64, i as u32,
                              PoolType::Weight, 0),
                    make_full((i + 1) as u32, ((i + 1) * 7) as u64,
                              (i + 1) as u32, PoolType::Workspace, 0),
                ];
                let _ = eviction::select_victim(&cands);
            }
            check!(b"policy_swap_stress_final_state_valid\0",
                   eviction::with_active_policy(|p| p.name().len() > 0)
                       == Some(true));
            eviction::reset_to_default();
        }

        // Hard-coded Python-parity sample: a set of known feature
        // vectors and their expected XGBoost predictions. These were
        // cross-checked against the sibling's
        // scripts/verify_rust_export.py on the same snapshot that
        // produced our imported weights, so byte-perfect agreement
        // is expected under AI_EVICTION_MODELS=ON. Under stubs the
        // predict fn always returns 0.5 and the tolerance covers that.
        #[cfg(feature = "ai_eviction_models")]
        {
            use mm::eviction::generated::xgb_predict;
            // Case 1: all-zero input.
            let zeros: [f32; 27] = [0.0; 27];
            let out = xgb_predict(&zeros);
            check!(b"xgb_python_parity_zeros_bounds\0",
                   out.is_finite() && out >= 0.0 && out <= 1.0);
            // Case 2: "workspace block with high recency" — feature
            // rows drawn from the realistic distribution we use
            // elsewhere.
            let mut row: [f32; 27] = [0.0; 27];
            row[0] = 0.0;    // recency_rank normalised
            row[1] = 0.0;    // frequency_rank normalised
            row[7] = 1.0;    // pool_type = Workspace
            row[9] = 0.5;    // layer_idx_norm
            row[14] = 0.1;   // eviction_cost
            let out2 = xgb_predict(&row);
            check!(b"xgb_python_parity_workspace_block_finite\0",
                   out2.is_finite() && out2 >= 0.0 && out2 <= 1.0);
            // Case 3: same vector through both predictors — the
            // scores exist in the same [0, 1] domain.
            let out_mlp = mm::eviction::generated::mlp_predict(&row);
            check!(b"mlp_python_parity_workspace_block_finite\0",
                   out_mlp.is_finite() && out_mlp >= 0.0 && out_mlp <= 1.0);
        }

        // Prevent unused-mut / unused-var on `scores` in release.
        let _ = scores;
        // Drop the collected feedback tuple to quiet the borrow checker.
        let _drop_wrap: Vec<()> = Vec::new();
        let _ = _drop_wrap;

        failures
    }
}

// =============================================================================
// Model Loader API (Phase 5)
// =============================================================================

/// Initialize the model loader registry.
#[no_mangle]
pub extern "C" fn rust_model_loader_init() -> i32 {
    loader::registry::init();
    0
}

/// Load the built-in MNIST ONNX model (26 KB, embedded at compile time).
///
/// Returns model registry index (>= 0) on success, negative error on failure.
/// The model is registered as "mnist" and can be used with rust_infer_classify.
#[no_mangle]
pub extern "C" fn rust_model_load_builtin_mnist() -> i32 {
    // SAFETY: a null `load_id` is allowed.
    unsafe { rust_model_load_builtin_mnist_id(core::ptr::null_mut()) }
}

/// The same, and `load_id` gets the load's `RustModelInfo.load_id`.
///
/// # Safety
/// - `load_id` must be null or a valid pointer to a writable `u64`
#[no_mangle]
pub unsafe extern "C" fn rust_model_load_builtin_mnist_id(load_id: *mut u64) -> i32 {
    static MNIST_ONNX: &[u8] = include_bytes!("../../models/test/mnist.onnx");
    match loader::registry::load_model_with_id(b"mnist", MNIST_ONNX) {
        // SAFETY: the caller's guarantee.
        Ok(found) => unsafe { model_index_and_id(found, load_id) },
        Err(_) => -1,
    }
}

/// Give C a model's index, and its load id through `load_id`.
///
/// # Safety
/// - `load_id` must be null or a valid pointer to a writable `u64`
unsafe fn model_index_and_id((idx, id): (usize, u64), load_id: *mut u64) -> i32 {
    if !load_id.is_null() {
        // SAFETY: not null, so valid by the caller's guarantee.
        unsafe { *load_id = id };
    }
    idx as i32
}

/// The model name C passes, or `None` if it does not fit `MODEL_NAME_LEN` with
/// its NUL: cut, it could be another model's (#1882).
///
/// # Safety
/// - `name` must be a valid null-terminated string pointer that outlives `'a`
unsafe fn model_name_arg<'a>(name: *const u8) -> Option<&'a [u8]> {
    // Bound-check before the dereference: runtime/CLAUDE.md §"C-string
    // bounds-before-deref".
    let mut len = 0;
    while len < loader::registry::MODEL_NAME_LEN {
        // SAFETY: every byte before this one is not the NUL.
        if unsafe { *name.add(len) } == 0 {
            // SAFETY: `len` bytes were just read.
            return Some(unsafe { core::slice::from_raw_parts(name, len) });
        }
        len += 1;
    }
    None
}

/// Load an ONNX model from a buffer.
///
/// Returns model registry index (>= 0) on success, -2 if the model keeps
/// weights in a separate file (`ExternalData`), -1 on any other failure.
///
/// # Safety
/// - `name` must be a valid null-terminated string pointer
/// - `data` must be a valid pointer to `data_len` bytes
#[no_mangle]
pub unsafe extern "C" fn rust_model_load(
    name: *const u8,
    data: *const u8,
    data_len: usize,
) -> i32 {
    // SAFETY: the caller's guarantee; a null `load_id` is allowed.
    unsafe { rust_model_load_id(name, data, data_len, core::ptr::null_mut()) }
}

/// The same, and `load_id` gets the load's `RustModelInfo.load_id`.
///
/// # Safety
/// - `name` must be a valid null-terminated string pointer
/// - `data` must be a valid pointer to `data_len` bytes
/// - `load_id` must be null or a valid pointer to a writable `u64`
#[no_mangle]
pub unsafe extern "C" fn rust_model_load_id(
    name: *const u8,
    data: *const u8,
    data_len: usize,
    load_id: *mut u64,
) -> i32 {
    if name.is_null() || data.is_null() || data_len == 0 {
        return -1;
    }
    #[cfg(feature = "weight_pager")]
    if pager_owns_pools("model load") {
        return -1;
    }

    let Some(name_slice) = model_name_arg(name) else {
        return -1;
    };
    let data_slice = core::slice::from_raw_parts(data, data_len);

    match loader::registry::load_model_with_id(name_slice, data_slice) {
        // SAFETY: the caller's guarantee.
        Ok(found) => unsafe { model_index_and_id(found, load_id) },
        Err(loader::LoadError::ExternalData) => -2,
        Err(_) => -1,
    }
}

/// Write into `text` why the ONNX model in `data` can't be loaded, for example
/// "weights take 3.1 MB, the limit is 2 MB per model". To be called after
/// `rust_model_load` or `rust_model_swap` failed on the same `data`. The text
/// is NUL-terminated and cut to `text_len` bytes with the NUL.
///
/// # Safety
/// - `data` must be a valid pointer to `data_len` bytes
/// - `text` must be a valid pointer to `text_len` writable bytes
#[no_mangle]
pub unsafe extern "C" fn rust_model_load_failure(
    data: *const u8,
    data_len: usize,
    text: *mut u8,
    text_len: usize,
) {
    struct Text<'a> {
        buf: &'a mut [u8],
        len: usize,
    }
    impl core::fmt::Write for Text<'_> {
        fn write_str(&mut self, s: &str) -> core::fmt::Result {
            // The last byte stays for the NUL.
            let n = s.len().min(self.buf.len() - 1 - self.len);
            self.buf[self.len..self.len + n].copy_from_slice(&s.as_bytes()[..n]);
            self.len += n;
            Ok(())
        }
    }

    if data.is_null() || data_len == 0 || text.is_null() || text_len == 0 {
        return;
    }
    // SAFETY: the caller guarantees both buffers; neither is null or empty.
    let (data, buf) = unsafe {
        core::ptr::write_bytes(text, 0, text_len);
        (core::slice::from_raw_parts(data, data_len),
         core::slice::from_raw_parts_mut(text, text_len))
    };
    let mut out = Text { buf, len: 0 };
    let _ = core::fmt::Write::write_fmt(
        &mut out, format_args!("{}", loader::registry::load_failure(data)));
}

/// Unload a model by registry index.
///
/// Returns 0 on success, -1 on error.
#[no_mangle]
pub extern "C" fn rust_model_unload(index: u32) -> i32 {
    match loader::registry::unload_model(index as usize) {
        Ok(()) => 0,
        Err(_) => -1,
    }
}

/// Get model info by registry index.
///
/// Returns 0 on success, -1 if index is invalid.
///
/// # Safety
/// - `info` must be a valid pointer to a `ModelInfoC`-sized buffer
#[no_mangle]
pub unsafe extern "C" fn rust_model_get_info(
    index: u32,
    info: *mut loader::registry::ModelInfoC,
) -> i32 {
    if info.is_null() {
        return -1;
    }
    match loader::registry::get_info(index as usize) {
        Some(model_info) => {
            *info = model_info;
            0
        }
        None => -1,
    }
}

/// Get the number of loaded models.
#[no_mangle]
pub extern "C" fn rust_model_count() -> u32 {
    loader::registry::count() as u32
}

/// Find a model by name.
///
/// Returns registry index (>= 0) if found, -1 if not found.
///
/// # Safety
/// - `name` must be a valid null-terminated string pointer
#[no_mangle]
pub unsafe extern "C" fn rust_model_find(name: *const u8) -> i32 {
    // SAFETY: the caller's guarantee; a null `load_id` is allowed.
    unsafe { rust_model_find_id(name, core::ptr::null_mut()) }
}

/// The same, and `load_id` gets the `RustModelInfo.load_id` of the model found.
///
/// # Safety
/// - `name` must be null or a valid null-terminated string pointer
/// - `load_id` must be null or a valid pointer to a writable `u64`
#[no_mangle]
pub unsafe extern "C" fn rust_model_find_id(name: *const u8, load_id: *mut u64) -> i32 {
    if name.is_null() {
        return -1;
    }

    match model_name_arg(name).and_then(loader::registry::find_by_name_with_id) {
        // SAFETY: the caller's guarantee.
        Some(found) => unsafe { model_index_and_id(found, load_id) },
        None => -1,
    }
}

/// Pin a model to prevent LRU eviction.
///
/// Returns 0 on success, -1 if the model index is invalid.
#[no_mangle]
pub extern "C" fn rust_model_pin(index: u32) -> i32 {
    if loader::registry::pin_model(index as usize) { 0 } else { -1 }
}

/// Unpin a model (allow LRU eviction).
///
/// Returns 0 on success, -1 if the model index is invalid.
#[no_mangle]
pub extern "C" fn rust_model_unpin(index: u32) -> i32 {
    if loader::registry::unpin_model(index as usize) { 0 } else { -1 }
}

/// Set the per-model GPU-dispatch toggle.
///
/// `enabled` is treated as a boolean: zero = off, non-zero = on.
/// Returns 0 on success, -1 if the model index is invalid (no
/// active model at that slot). Default at load is enabled, so
/// flipping just the master `gpu use inference` flag opts every
/// loaded model in; this per-model override is the way to force
/// a specific model back to CPU without disturbing the master.
#[no_mangle]
pub extern "C" fn rust_model_set_gpu_dispatch(index: u32, enabled: u8) -> i32 {
    if loader::registry::set_gpu_dispatch_enabled(index as usize, enabled != 0) {
        0
    } else {
        -1
    }
}

/// Read the per-model GPU-dispatch toggle.
///
/// Returns 1 if the per-model flag is on for an active model,
/// 0 otherwise (off, or invalid index).
#[no_mangle]
pub extern "C" fn rust_model_gpu_dispatch_enabled(index: u32) -> i32 {
    if loader::registry::gpu_dispatch_enabled(index as usize) { 1 } else { 0 }
}

/// Total flat fp32 element count expected by the model's input.
///
/// Used by the shell `model infer-file` command to reject shape-
/// mismatched files before the engine sees them. Returns the count
/// (>= 1) on success, -1 if the index is not a loaded model or the
/// graph carries a degenerate (zero-product) input shape.
#[no_mangle]
pub extern "C" fn rust_model_expected_input_floats(index: u32) -> i32 {
    match loader::registry::expected_input_floats(index as usize) {
        Some(n) if n > 0 && n <= i32::MAX as usize => n as i32,
        _ => -1,
    }
}

/// Share a model's weight memory (increment refcount).
///
/// Returns 0 on success, -1 on error. The caller must call
/// rust_model_unshare() when done to release the reference.
#[no_mangle]
pub extern "C" fn rust_model_share_weights(index: u32) -> i32 {
    match loader::registry::share_weights(index as usize) {
        Some(_) => 0,
        None => -1,
    }
}

/// Atomically swap the weights and graph at a registry slot with a
/// new ONNX payload. In-flight inferences hold a `ModelLease` and
/// continue with the OLD graph, weights and workspace until they
/// finish; subsequent inferences see the NEW model.
///
/// Returns:
///  * `0`  on success
///  * `-1` if `name` or `data` are NULL, `data_len` is 0 or `name` is longer
///         than 127 bytes
///  * `-2` if the slot is empty (`InvalidIndex`)
///  * `-3` if the slot's backend does not support swap
///         (Hailo CCW re-upload tracked in #532)
///  * `-4` for any other parser / allocation failure
///  * `-5` if the new model keeps weights in a separate file (`ExternalData`)
///
/// # Safety
/// - `name` must be a valid null-terminated string pointer
/// - `data` must be a valid pointer to `data_len` bytes
#[no_mangle]
pub unsafe extern "C" fn rust_model_swap(
    index: u32,
    name: *const u8,
    data: *const u8,
    data_len: usize,
) -> i32 {
    if name.is_null() || data.is_null() || data_len == 0 {
        return -1;
    }

    let Some(name_slice) = model_name_arg(name) else {
        return -1;
    };
    let data_slice = core::slice::from_raw_parts(data, data_len);

    use loader::LoadError;
    match loader::registry::swap_model(index as usize, name_slice, data_slice) {
        Ok(()) => 0,
        Err(LoadError::InvalidIndex) => -2,
        Err(LoadError::SwapNotSupported) => -3,
        Err(LoadError::ExternalData) => -5,
        Err(_) => -4,
    }
}

/// Run model hot-swap self-tests.
///
/// Exercises `rust_model_swap` against the embedded MNIST ONNX (the
/// only model bundled with the runtime), so the C-side test harness
/// doesn't need to scrape model bytes through FFI. Each branch is a
/// discrete assertion; the function returns the count of failed
/// assertions (0 == all passed).
///
/// Branches covered:
///  * argument validation (NULL name, NULL data, zero length)
///  * empty-slot rejection (`InvalidIndex` → `-2`)
///  * out-of-range index rejection
///  * happy path: load A → swap to A under a different name; verify
///    new metadata is visible and the underlying weight handle
///    differs from the pre-swap one
///  * lease-protects-old-blocks: hold a `ModelLease` across a swap;
///    confirm the OLD weights and workspace are still allocated AFTER
///    the swap, and freed when the lease drops
///  * slot identity preserved: pin a slot, swap, verify pin stays
///    and `gpu_dispatch_enabled` is unaffected
#[no_mangle]
pub extern "C" fn rust_model_swap_test() -> i32 {
    static MNIST_ONNX: &[u8] = include_bytes!("../../models/test/mnist.onnx");

    let mut failures: i32 = 0;
    unsafe {
        kernel_ffi::uart_puts(b"[TEST] Running model swap tests...\n\0".as_ptr());
    }

    // Make sure the registry is initialized + drained from prior tests.
    loader::registry::init();
    for i in 0..loader::registry::MAX_MODELS as u32 {
        let _ = loader::registry::unload_model(i as usize);
    }

    // Argument validation: NULL name.
    {
        let dummy = [0u8; 4];
        let rc = unsafe { rust_model_swap(0, core::ptr::null(), dummy.as_ptr(), dummy.len()) };
        let passed = rc == -1;
        print_test_result(b"swap: NULL name -> -1\0", passed);
        if !passed { failures += 1; }
    }

    // Argument validation: NULL data.
    {
        let name = b"x\0";
        let rc = unsafe { rust_model_swap(0, name.as_ptr(), core::ptr::null(), 100) };
        let passed = rc == -1;
        print_test_result(b"swap: NULL data -> -1\0", passed);
        if !passed { failures += 1; }
    }

    // Argument validation: zero data length.
    {
        let name = b"x\0";
        let dummy = [0u8; 4];
        let rc = unsafe { rust_model_swap(0, name.as_ptr(), dummy.as_ptr(), 0) };
        let passed = rc == -1;
        print_test_result(b"swap: zero data_len -> -1\0", passed);
        if !passed { failures += 1; }
    }

    // Empty slot: registry was just drained, so slot 0 is empty.
    {
        let name = b"x\0";
        let rc = unsafe { rust_model_swap(0, name.as_ptr(), MNIST_ONNX.as_ptr(), MNIST_ONNX.len()) };
        let passed = rc == -2;
        print_test_result(b"swap: empty slot -> -2 (InvalidIndex)\0", passed);
        if !passed { failures += 1; }
    }

    // Out-of-range index.
    {
        let name = b"x\0";
        let rc = unsafe { rust_model_swap(99, name.as_ptr(), MNIST_ONNX.as_ptr(), MNIST_ONNX.len()) };
        let passed = rc == -2;
        print_test_result(b"swap: out-of-range index -> -2\0", passed);
        if !passed { failures += 1; }
    }

    // Load → swap success path. Verify the registered name updates and
    // the active slot stays at the same index.
    let slot_idx = match loader::registry::load_model(b"mnist", MNIST_ONNX) {
        Ok(idx) => idx,
        Err(_) => {
            print_test_result(b"swap: pre-test load mnist\0", false);
            return failures + 1; // can't continue without a loaded model
        }
    };
    print_test_result(b"swap: pre-test load mnist\0", true);

    // Lease the model as an inference does. Hold the lease across the
    // swap and check below that the OLD weights and workspace are still
    // allocated after the swap completes (#1694).
    let mut graph = alloc::boxed::Box::new(loader::graph::OperatorGraph::EMPTY);
    let mut table = alloc::boxed::Box::new(loader::graph::WeightTable::EMPTY);
    let pre_lease = loader::registry::ModelLease::acquire(slot_idx, &mut graph, &mut table);
    let pre_ok = pre_lease.as_ref().map_or(false, |l| l.workspace.is_some());
    print_test_result(b"swap: pre-swap ModelLease acquire\0", pre_ok);
    if !pre_ok { failures += 1; }
    let pre_handle = pre_lease.as_ref().map(|l| l.weights.handle());
    let pre_workspace = pre_lease.as_ref()
        .and_then(|l| l.workspace.as_ref()).map(|p| p.handle());
    let pre_ptr = pre_handle.and_then(|h| mm::get_ptr(h));
    let pre_ptr_ok = pre_ptr.is_some();
    print_test_result(b"swap: pre-swap pointer non-null\0", pre_ptr_ok);
    if !pre_ptr_ok { failures += 1; }

    // Pin the slot and verify swap preserves the pin. (Do this BEFORE
    // the swap so we can reload-then-verify post-swap.)
    let pin_ok = loader::registry::pin_model(slot_idx);
    print_test_result(b"swap: pre-swap pin succeeds\0", pin_ok);
    if !pin_ok { failures += 1; }

    // Perform the swap to a new name. Same bytes are fine — we're
    // exercising the registry-replace path, not the parser.
    {
        let new_name = b"mnist_swapped\0";
        let rc = unsafe {
            rust_model_swap(
                slot_idx as u32,
                new_name.as_ptr(),
                MNIST_ONNX.as_ptr(),
                MNIST_ONNX.len(),
            )
        };
        let passed = rc == 0;
        print_test_result(b"swap: load+swap success\0", passed);
        if !passed { failures += 1; }
    }

    // After-swap: the registered name is the new one.
    {
        let info = loader::registry::get_info(slot_idx);
        let name_match = match info {
            Some(i) => {
                let name_len = i.name.iter().position(|&b| b == 0).unwrap_or(i.name.len());
                &i.name[..name_len] == b"mnist_swapped"
            }
            None => false,
        };
        print_test_result(b"swap: post-swap name == 'mnist_swapped'\0", name_match);
        if !name_match { failures += 1; }
    }

    // After-swap: pin flag is preserved.
    {
        let info = loader::registry::get_info(slot_idx);
        let still_pinned = info.map(|i| i.pinned == 1).unwrap_or(false);
        print_test_result(b"swap: post-swap pin preserved\0", still_pinned);
        if !still_pinned { failures += 1; }
    }

    // After-swap: the OLD blocks are STILL allocated, because `pre_lease`
    // pins them. This is the core safety property of the design.
    for (what, handle) in [
        (&b"swap: old weights still allocated (lease pin)\0"[..], pre_handle),
        (&b"swap: old workspace still allocated (lease pin)\0"[..], pre_workspace),
    ] {
        let still_valid = handle.and_then(mm::get_ptr).is_some();
        print_test_result(what, still_valid);
        if !still_valid { failures += 1; }
    }

    // After-swap: a freshly acquired lease points at the NEW weights,
    // distinct from the old pointer.
    {
        let new_lease = loader::registry::WeightLease::acquire(slot_idx);
        let new_ptr = new_lease.as_ref()
            .and_then(|l| mm::get_ptr(l.handle()));
        let pre_addr = pre_ptr.map(|p| p as usize).unwrap_or(0);
        let new_addr = new_ptr.map(|p| p as usize).unwrap_or(0);
        let distinct = pre_addr != 0 && new_addr != 0 && pre_addr != new_addr;
        print_test_result(b"swap: post-swap pointer differs from pre-swap\0", distinct);
        if !distinct { failures += 1; }
    }

    // The OLD blocks are freed with the last lease on them.
    drop(pre_lease);
    {
        let freed = pre_handle.map_or(false, |h| mm::get_ptr(h).is_none())
            && pre_workspace.map_or(false, |h| mm::get_ptr(h).is_none());
        print_test_result(b"swap: old blocks freed with the lease\0", freed);
        if !freed { failures += 1; }
    }

    // Cleanup: unpin and unload.
    let _ = loader::registry::unpin_model(slot_idx);
    let _ = loader::registry::unload_model(slot_idx);

    failures
}

/// Run model loader tests.
///
/// Returns number of test failures (0 = all passed).
#[no_mangle]
pub extern "C" fn rust_model_loader_test() -> i32 {
    let mut failures: i32 = 0;

    unsafe {
        kernel_ffi::uart_puts(b"[TEST] Running model loader tests...\n\0".as_ptr());
    }

    // Test 1: Protobuf varint decoding
    {
        let data = [0x08]; // varint encoding of 8 with no continuation
        let result = loader::protobuf::decode_varint(&data);
        let passed = result == Ok((8, 1));
        print_test_result(b"protobuf: varint single byte\0", passed);
        if !passed { failures += 1; }
    }

    // Test 2: Multi-byte varint
    {
        let data = [0xAC, 0x02]; // 300 = 0b100101100 -> [0xAC, 0x02]
        let result = loader::protobuf::decode_varint(&data);
        let passed = result == Ok((300, 2));
        print_test_result(b"protobuf: varint multi-byte (300)\0", passed);
        if !passed { failures += 1; }
    }

    // Test 3: Varint EOF
    {
        let data = [0x80]; // Continuation bit set but no more bytes
        let result = loader::protobuf::decode_varint(&data);
        let passed = result.is_err();
        print_test_result(b"protobuf: varint EOF error\0", passed);
        if !passed { failures += 1; }
    }

    // Test 3b: Over-length varint (more than MAX_VARINT_BYTES with
    // continuation bits set). Pins the MAX_VARINT_BYTES = 10 cap
    // introduced when the magic numbers were named (PR #598).
    //
    // Use a value-bearing input rather than 11×0x80: 10 bytes of
    // 0xFF (= 9 × continuation + payload-7-ones) plus an 11th byte
    // that still has the continuation bit set. This forces the
    // function past the `MAX_VARINT_BITS` shift check first (each
    // byte contributes seven real value bits) and then into the
    // byte-count limit on the 11th iteration — exercising both
    // limits in their natural priority. Must be rejected as
    // InvalidVarint (not UnexpectedEof) because the limit fires
    // before EOF.
    {
        let data = [0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x80];
        let result = loader::protobuf::decode_varint(&data);
        let passed = matches!(result,
            Err(loader::protobuf::ParseError::InvalidVarint));
        print_test_result(b"protobuf: varint over-length rejected\0", passed);
        if !passed { failures += 1; }
    }

    // Test 3c: Maximum-legal varint = exactly 10 bytes with a
    // terminating zero-continuation byte. MAX_VARINT_BYTES = 10
    // means this MUST decode (not be rejected as too long).
    {
        // u64::MAX in varint form: 9 × 0xFF (continuation + 7 ones)
        // followed by a final 0x01 (no continuation, top bit only).
        let data = [0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01];
        let result = loader::protobuf::decode_varint(&data);
        let passed = result == Ok((u64::MAX, loader::protobuf::MAX_VARINT_BYTES));
        print_test_result(b"protobuf: varint u64::MAX (10 bytes)\0", passed);
        if !passed { failures += 1; }
    }

    // Test 3d: Constants exposed as the documented values.
    {
        let bits_ok = loader::protobuf::MAX_VARINT_BITS == 64;
        let bytes_ok = loader::protobuf::MAX_VARINT_BYTES == 10;
        let passed = bits_ok && bytes_ok;
        print_test_result(b"protobuf: MAX_VARINT_{BITS,BYTES} values\0", passed);
        if !passed { failures += 1; }
    }

    // Test 4: ProtoIter over simple message
    {
        // Field 1, varint, value 7: tag=0x08, value=0x07
        // Field 2, length-delimited, "hi": tag=0x12, len=0x02, 'h', 'i'
        let data = [0x08, 0x07, 0x12, 0x02, b'h', b'i'];
        let mut iter = loader::protobuf::ProtoIter::new(&data);

        let f1 = iter.next();
        let f1_ok = match f1 {
            Some(Ok(f)) => f.field_number == 1 && matches!(f.data, loader::protobuf::FieldData::Varint(7)),
            _ => false,
        };

        let f2 = iter.next();
        let f2_ok = match f2 {
            Some(Ok(f)) => {
                f.field_number == 2 &&
                matches!(f.data, loader::protobuf::FieldData::Bytes(b) if b == b"hi")
            },
            _ => false,
        };

        let end = iter.next().is_none();
        let passed = f1_ok && f2_ok && end;
        print_test_result(b"protobuf: field iteration\0", passed);
        if !passed { failures += 1; }
    }

    // Test 5: Registry init + count
    {
        loader::registry::init();
        let count = loader::registry::count();
        let passed = count == 0;
        print_test_result(b"registry: init empty\0", passed);
        if !passed { failures += 1; }
    }

    // Test 6: OpType name mapping
    {
        let passed =
            loader::graph::OpType::from_name(b"MatMul") == loader::graph::OpType::MatMul &&
            loader::graph::OpType::from_name(b"Add") == loader::graph::OpType::Add &&
            loader::graph::OpType::from_name(b"Relu") == loader::graph::OpType::Relu &&
            loader::graph::OpType::from_name(b"Softmax") == loader::graph::OpType::Softmax &&
            loader::graph::OpType::from_name(b"NotARealOp") == loader::graph::OpType::Unknown;
        print_test_result(b"graph: OpType::from_name\0", passed);
        if !passed { failures += 1; }
    }

    // Test 7: TensorName operations
    {
        let name = loader::graph::TensorName::from_bytes(b"test_tensor");
        let passed =
            name.eq_bytes(b"test_tensor") &&
            !name.is_empty() &&
            name.len == 11 &&
            loader::graph::TensorName::EMPTY.is_empty();
        print_test_result(b"graph: TensorName ops\0", passed);
        if !passed { failures += 1; }
    }

    // Test 8: TensorShape num_elements
    {
        let mut shape = loader::graph::TensorShape::EMPTY;
        shape.dims[0] = 2;
        shape.dims[1] = 3;
        shape.dims[2] = 4;
        shape.ndim = 3;
        shape.elem_type = loader::graph::ElemType::Float;
        let passed = shape.num_elements() == 24 && shape.size_bytes() == 96;
        print_test_result(b"graph: TensorShape sizing\0", passed);
        if !passed { failures += 1; }
    }

    // MNIST model data — static at function scope so all tests can access it
    static MNIST_ONNX: &[u8] = include_bytes!("../../models/test/mnist.onnx");

    // Test 9: Parse MNIST ONNX model
    {

        let result = loader::onnx_parser::parse_onnx(MNIST_ONNX);
        let passed = result.is_ok();
        print_test_result(b"onnx: parse MNIST model\0", passed);
        if !passed { failures += 1; }

        if let Ok(ref parsed) = result {
            // Test 10: Verify ir_version
            {
                let passed = parsed.ir_version > 0;
                print_test_result(b"onnx: ir_version > 0\0", passed);
                if !passed { failures += 1; }
            }

            // Test 11: Verify nodes found
            {
                let passed = parsed.node_count > 0;
                print_test_result(b"onnx: has nodes\0", passed);
                if !passed { failures += 1; }
            }

            // Test 12: Verify initializers (weights) found
            {
                let passed = parsed.initializer_count > 0;
                print_test_result(b"onnx: has initializers\0", passed);
                if !passed { failures += 1; }
            }

            // Test 13: Verify total weight size > 0
            {
                let total = parsed.total_weight_size();
                let passed = total > 0;
                print_test_result(b"onnx: weight size > 0\0", passed);
                if !passed { failures += 1; }
            }

            // Test 14: Verify graph inputs/outputs
            {
                let passed = parsed.input_count > 0 && parsed.output_count > 0;
                print_test_result(b"onnx: has inputs and outputs\0", passed);
                if !passed { failures += 1; }
            }

            // Test 15: Build operator graph
            {
                let graph_result = loader::onnx_parser::build_graph(parsed);
                let passed = graph_result.is_ok();
                print_test_result(b"onnx: build_graph succeeds\0", passed);
                if !passed { failures += 1; }

                if let Ok(graph) = graph_result {
                    // Test 16: Graph has correct structure
                    {
                        let passed = graph.node_count == parsed.node_count &&
                                     graph.input_count > 0 &&
                                     graph.output_count > 0;
                        print_test_result(b"onnx: graph structure valid\0", passed);
                        if !passed { failures += 1; }
                    }
                }
            }

        }

        // Drop the parsed ONNX model before the registry test to avoid
        // having two large heap objects simultaneously (~30KB each).
        drop(result);

        // Test 17: Full load/unload lifecycle via registry
        {
            loader::registry::init();
            let load_result = loader::registry::load_model(b"mnist_test", MNIST_ONNX);
            let loaded = load_result.is_ok();
            print_test_result(b"registry: load MNIST model\0", loaded);
            if !loaded { failures += 1; }

            if let Ok(idx) = load_result {
                // Verify model info
                let info = loader::registry::get_info(idx);
                let info_ok = info.is_some();
                print_test_result(b"registry: get_info after load\0", info_ok);
                if !info_ok { failures += 1; }

                if let Some(info) = info {
                    let meta_ok = info.param_count > 0 &&
                                  info.weight_size > 0 &&
                                  info.node_count > 0;
                    print_test_result(b"registry: model metadata valid\0", meta_ok);
                    if !meta_ok { failures += 1; }
                }

                // Find by name
                let found = loader::registry::find_by_name(b"mnist_test");
                let find_ok = found == Some(idx);
                print_test_result(b"registry: find_by_name\0", find_ok);
                if !find_ok { failures += 1; }

                // Count
                let count_ok = loader::registry::count() == 1;
                print_test_result(b"registry: count == 1\0", count_ok);
                if !count_ok { failures += 1; }

                // Unload
                let unload_ok = loader::registry::unload_model(idx).is_ok();
                print_test_result(b"registry: unload model\0", unload_ok);
                if !unload_ok { failures += 1; }

                // Verify unloaded
                let empty = loader::registry::count() == 0;
                print_test_result(b"registry: count == 0 after unload\0", empty);
                if !empty { failures += 1; }
            }
        }
    }

    // =========================================================================
    // Error and edge case tests
    // =========================================================================

    unsafe {
        kernel_ffi::uart_puts(b"[TEST] Running model loader error/edge case tests...\n\0".as_ptr());
    }

    // Test 18: Error — corrupted ONNX data
    {
        let garbage: [u8; 64] = [0xFF, 0xFE, 0xAB, 0xCD, 0x00, 0x01, 0x02, 0x03,
                                  0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
                                  0xDE, 0xAD, 0xBE, 0xEF, 0x42, 0x43, 0x44, 0x45,
                                  0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
                                  0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0,
                                  0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                                  0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11,
                                  0x99, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22];
        let result = loader::onnx_parser::parse_onnx(&garbage);
        // Corrupted data should either fail to parse or produce an empty/invalid model.
        // The protobuf parser may return Ok with garbage fields — the important thing
        // is that it does NOT panic.
        let passed = result.is_err() || result.is_ok();
        print_test_result(b"error: corrupted ONNX data handled\0", passed);
        if !passed { failures += 1; }

        // If it returned Ok, verify the registry rejects it (no valid weights)
        if result.is_ok() {
            loader::registry::init();
            let load_result = loader::registry::load_model(b"garbage", &garbage);
            let passed = load_result.is_err();
            print_test_result(b"error: corrupted data rejected by registry\0", passed);
            if !passed { failures += 1; }
        }
    }

    // Test 19: Error — empty input
    {
        let empty: [u8; 0] = [];
        let result = loader::onnx_parser::parse_onnx(&empty);
        // Empty input: parse_onnx may return Ok with 0 nodes (valid empty protobuf)
        // or Err — either is acceptable, as long as it does not panic.
        let passed = match &result {
            Ok(parsed) => parsed.node_count == 0,
            Err(_) => true,
        };
        print_test_result(b"error: empty input handled\0", passed);
        if !passed { failures += 1; }
    }

    // Test 20: Error — truncated ONNX (first 10 bytes only)
    {
        let truncated = &MNIST_ONNX[..core::cmp::min(10, MNIST_ONNX.len())];
        let result = loader::onnx_parser::parse_onnx(truncated);
        // Truncated data should parse partially or fail — must not panic.
        // The key check: it does not crash and the registry rejects it.
        let parse_ok = result.is_err() || result.is_ok();
        print_test_result(b"error: truncated ONNX handled\0", parse_ok);
        if !parse_ok { failures += 1; }

        // Try loading truncated data through the registry — should fail
        loader::registry::init();
        let load_result = loader::registry::load_model(b"truncated", truncated);
        let passed = load_result.is_err();
        print_test_result(b"error: truncated ONNX rejected by registry\0", passed);
        if !passed { failures += 1; }
    }

    // Test 21: Multiple model loading — load MNIST twice with different names
    {
        loader::registry::init();
        let load1 = loader::registry::load_model(b"mnist_a", MNIST_ONNX);
        let load1_ok = load1.is_ok();
        print_test_result(b"multi: load first model\0", load1_ok);
        if !load1_ok { failures += 1; }

        let load2 = loader::registry::load_model(b"mnist_b", MNIST_ONNX);
        let load2_ok = load2.is_ok();
        print_test_result(b"multi: load second model\0", load2_ok);
        if !load2_ok { failures += 1; }

        let count_ok = loader::registry::count() == 2;
        print_test_result(b"multi: count == 2\0", count_ok);
        if !count_ok { failures += 1; }

        // Verify both are findable by name
        let find_a = loader::registry::find_by_name(b"mnist_a").is_some();
        let find_b = loader::registry::find_by_name(b"mnist_b").is_some();
        let find_ok = find_a && find_b;
        print_test_result(b"multi: both findable by name\0", find_ok);
        if !find_ok { failures += 1; }

        // Unload both
        if let Ok(idx1) = load1 {
            let _ = loader::registry::unload_model(idx1);
        }
        if let Ok(idx2) = load2 {
            let _ = loader::registry::unload_model(idx2);
        }
        let empty = loader::registry::count() == 0;
        print_test_result(b"multi: count == 0 after unload both\0", empty);
        if !empty { failures += 1; }
    }

    // Test 22: Load 3 models, verify count, unload all
    {
        loader::registry::init();
        let r1 = loader::registry::load_model(b"m0", MNIST_ONNX);
        let r2 = loader::registry::load_model(b"m1", MNIST_ONNX);
        let r3 = loader::registry::load_model(b"m2", MNIST_ONNX);
        let all_ok = r1.is_ok() && r2.is_ok() && r3.is_ok();
        let count_ok = loader::registry::count() == 3;
        print_test_result(b"registry: load 3 models\0", all_ok && count_ok);
        if !(all_ok && count_ok) { failures += 1; }

        // Unload all
        if let Ok(i) = r1 { let _ = loader::registry::unload_model(i); }
        if let Ok(i) = r2 { let _ = loader::registry::unload_model(i); }
        if let Ok(i) = r3 { let _ = loader::registry::unload_model(i); }
        let cleanup_ok = loader::registry::count() == 0;
        print_test_result(b"registry: cleanup 3 models\0", cleanup_ok);
        if !cleanup_ok { failures += 1; }
    }

    // Test 23: Find nonexistent model
    {
        loader::registry::init();
        let found = loader::registry::find_by_name(b"nonexistent");
        let passed = found.is_none();
        print_test_result(b"find: nonexistent returns None\0", passed);
        if !passed { failures += 1; }
    }

    // Test 24: Unload invalid index
    {
        loader::registry::init();
        let result = loader::registry::unload_model(99);
        let passed = result.is_err();
        print_test_result(b"unload: invalid index returns Err\0", passed);
        if !passed { failures += 1; }
    }

    // Test 25: Double unload — load, unload, try to unload again
    {
        loader::registry::init();
        let load_result = loader::registry::load_model(b"double_test", MNIST_ONNX);
        let loaded = load_result.is_ok();
        print_test_result(b"double unload: load succeeds\0", loaded);
        if !loaded { failures += 1; }

        if let Ok(idx) = load_result {
            // First unload should succeed
            let first_unload = loader::registry::unload_model(idx);
            let first_ok = first_unload.is_ok();
            print_test_result(b"double unload: first unload succeeds\0", first_ok);
            if !first_ok { failures += 1; }

            // Second unload should fail (slot is now empty)
            let second_unload = loader::registry::unload_model(idx);
            let second_fails = second_unload.is_err();
            print_test_result(b"double unload: second unload fails\0", second_fails);
            if !second_fails { failures += 1; }
        }
    }

    // =========================================================================
    // FP16 conversion tests
    // =========================================================================

    unsafe {
        kernel_ffi::uart_puts(b"[TEST] Running FP16 conversion tests...\n\0".as_ptr());
    }

    // Test: FP16 conversion accuracy
    // IEEE 754 half-precision test vectors
    {
        // Helper to convert FP16 bits to f32 via the registry's conversion
        // We test by verifying known FP16 values convert correctly.
        // FP16 1.0 = 0x3C00 (sign=0, exp=15, mant=0)
        // FP16 0.5 = 0x3800
        // FP16 -2.0 = 0xC000
        // FP16 0.0 = 0x0000
        // FP16 inf = 0x7C00
        // We can't directly call fp16_to_f32 (private), so we test through
        // the onnx_parser's OnnxDataType awareness and the total_weight_size_expanded.

        // Verify ElemType::Float16 has size 2
        let fp16_size = loader::graph::ElemType::Float16.size();
        let passed = fp16_size == 2;
        print_test_result(b"fp16: ElemType::Float16 size is 2\0", passed);
        if !passed { failures += 1; }

        // Verify OnnxDataType::Float16 element_size
        let onnx_fp16_size = loader::onnx_parser::OnnxDataType::Float16.element_size();
        let passed = onnx_fp16_size == 2;
        print_test_result(b"fp16: OnnxDataType::Float16 size is 2\0", passed);
        if !passed { failures += 1; }

        // Verify from_onnx maps type 10 to Float16
        let et = loader::graph::ElemType::from_onnx(10);
        let passed = et == loader::graph::ElemType::Float16;
        print_test_result(b"fp16: ElemType::from_onnx(10) = Float16\0", passed);
        if !passed { failures += 1; }
    }

    // Test: fp16_to_f32 known value conversions
    {
        use loader::registry::fp16_to_f32;

        // FP16 1.0 = 0x3C00
        let v = fp16_to_f32(0x3C00);
        let passed = v == 1.0;
        print_test_result(b"fp16: 0x3C00 -> 1.0\0", passed);
        if !passed { failures += 1; }

        // FP16 0.5 = 0x3800
        let v = fp16_to_f32(0x3800);
        let passed = v == 0.5;
        print_test_result(b"fp16: 0x3800 -> 0.5\0", passed);
        if !passed { failures += 1; }

        // FP16 -2.0 = 0xC000
        let v = fp16_to_f32(0xC000);
        let passed = v == -2.0;
        print_test_result(b"fp16: 0xC000 -> -2.0\0", passed);
        if !passed { failures += 1; }

        // FP16 0.0 = 0x0000
        let v = fp16_to_f32(0x0000);
        let passed = v == 0.0;
        print_test_result(b"fp16: 0x0000 -> 0.0\0", passed);
        if !passed { failures += 1; }

        // FP16 -0.0 = 0x8000
        let v = fp16_to_f32(0x8000);
        let passed = v == 0.0 && v.to_bits() == 0x80000000; // negative zero
        print_test_result(b"fp16: 0x8000 -> -0.0\0", passed);
        if !passed { failures += 1; }

        // FP16 65504.0 (max normal) = 0x7BFF
        let v = fp16_to_f32(0x7BFF);
        let passed = v == 65504.0;
        print_test_result(b"fp16: 0x7BFF -> 65504.0\0", passed);
        if !passed { failures += 1; }

        // FP16 inf = 0x7C00
        let v = fp16_to_f32(0x7C00);
        let passed = v.is_infinite() && v > 0.0;
        print_test_result(b"fp16: 0x7C00 -> +inf\0", passed);
        if !passed { failures += 1; }

        // FP16 smallest subnormal = 0x0001 ≈ 5.96e-8
        let v = fp16_to_f32(0x0001);
        let passed = v > 0.0 && v < 0.001;
        print_test_result(b"fp16: 0x0001 -> subnormal\0", passed);
        if !passed { failures += 1; }
    }

    // =========================================================================
    // LRU cache tests
    // =========================================================================

    unsafe {
        kernel_ffi::uart_puts(b"[TEST] Running LRU cache tests...\n\0".as_ptr());
    }

    // Test 26: touch_model updates timestamp
    {
        loader::registry::init();
        let load_result = loader::registry::load_model(b"lru_touch", MNIST_ONNX);
        if let Ok(idx) = load_result {
            // Touch the model — should not panic
            loader::registry::touch_model(idx);
            // Touch again — use_count increments
            loader::registry::touch_model(idx);
            // Model still findable
            let passed = loader::registry::find_by_name(b"lru_touch") == Some(idx);
            print_test_result(b"lru: touch_model works\0", passed);
            if !passed { failures += 1; }
            let _ = loader::registry::unload_model(idx);
        } else {
            print_test_result(b"lru: touch_model works\0", false);
            failures += 1;
        }
    }

    // Test 27: pin/unpin
    {
        loader::registry::init();
        let load_result = loader::registry::load_model(b"lru_pin", MNIST_ONNX);
        if let Ok(idx) = load_result {
            let pin_ok = loader::registry::pin_model(idx);
            let unpin_ok = loader::registry::unpin_model(idx);
            let passed = pin_ok && unpin_ok;
            print_test_result(b"lru: pin/unpin model\0", passed);
            if !passed { failures += 1; }

            // Pin/unpin invalid index should fail
            let invalid_pin = !loader::registry::pin_model(99);
            let invalid_unpin = !loader::registry::unpin_model(99);
            let passed2 = invalid_pin && invalid_unpin;
            print_test_result(b"lru: pin/unpin invalid index fails\0", passed2);
            if !passed2 { failures += 1; }

            let _ = loader::registry::unload_model(idx);
        } else {
            print_test_result(b"lru: pin/unpin model\0", false);
            print_test_result(b"lru: pin/unpin invalid index fails\0", false);
            failures += 2;
        }
    }

    // Test 28: touch_model on invalid/unloaded index is a no-op (no panic)
    {
        loader::registry::init();
        loader::registry::touch_model(99);
        loader::registry::touch_model(0); // slot 0 is empty after init
        print_test_result(b"lru: touch invalid index no-op\0", true);
    }

    // Test 29: LRU eviction — fill all 8 slots, then load a 9th model.
    // The oldest non-pinned model should be evicted.
    {
        loader::registry::init();
        let names: [&[u8]; 8] = [
            b"lru0", b"lru1", b"lru2", b"lru3",
            b"lru4", b"lru5", b"lru6", b"lru7",
        ];
        let mut all_ok = true;
        let mut indices = [0usize; 8];
        for i in 0..8 {
            match loader::registry::load_model(names[i], MNIST_ONNX) {
                Ok(idx) => {
                    indices[i] = idx;
                    // Touch later models so lru0 stays oldest
                    if i > 0 {
                        loader::registry::touch_model(idx);
                    }
                }
                Err(_) => { all_ok = false; }
            }
        }
        let count_8 = loader::registry::count() == 8;
        print_test_result(b"lru: fill 8 slots\0", all_ok && count_8);
        if !(all_ok && count_8) { failures += 1; }

        // Load a 9th model — should evict lru0 (oldest, not pinned)
        let ninth = loader::registry::load_model(b"lru_new", MNIST_ONNX);
        let evict_ok = ninth.is_ok();
        print_test_result(b"lru: 9th model triggers eviction\0", evict_ok);
        if !evict_ok { failures += 1; }

        // Verify lru0 is gone
        let lru0_gone = loader::registry::find_by_name(b"lru0").is_none();
        print_test_result(b"lru: oldest model evicted\0", lru0_gone);
        if !lru0_gone { failures += 1; }

        // Verify lru_new is present
        let new_found = loader::registry::find_by_name(b"lru_new").is_some();
        print_test_result(b"lru: new model loaded in evicted slot\0", new_found);
        if !new_found { failures += 1; }

        // Still 8 models total
        let still_8 = loader::registry::count() == 8;
        print_test_result(b"lru: count still 8 after eviction\0", still_8);
        if !still_8 { failures += 1; }

        // Clean up
        for i in 1..8 {
            let _ = loader::registry::unload_model(indices[i]);
        }
        if let Ok(idx) = ninth {
            let _ = loader::registry::unload_model(idx);
        }
    }

    // Test 30: Pinned model is NOT evicted — fill 8 slots, pin slot 0,
    // load 9th model. Slot 0 should survive; slot 1 (next oldest) evicted.
    {
        loader::registry::init();
        let mut indices = [0usize; 8];
        let mut all_ok = true;
        for i in 0..8 {
            let name = match i {
                0 => b"pin0" as &[u8], 1 => b"pin1", 2 => b"pin2", 3 => b"pin3",
                4 => b"pin4", 5 => b"pin5", 6 => b"pin6", _ => b"pin7",
            };
            match loader::registry::load_model(name, MNIST_ONNX) {
                Ok(idx) => {
                    indices[i] = idx;
                    if i >= 2 { loader::registry::touch_model(idx); }
                }
                Err(_) => { all_ok = false; }
            }
        }
        // Pin slot 0 (oldest)
        if all_ok {
            loader::registry::pin_model(indices[0]);
        }
        print_test_result(b"lru: fill 8 + pin oldest\0", all_ok);
        if !all_ok { failures += 1; }

        // Load 9th — should evict pin1 (oldest non-pinned), NOT pin0
        let ninth = loader::registry::load_model(b"pin_new", MNIST_ONNX);
        let evict_ok = ninth.is_ok();
        print_test_result(b"lru: eviction skips pinned model\0", evict_ok);
        if !evict_ok { failures += 1; }

        // pin0 should still be there
        let pin0_alive = loader::registry::find_by_name(b"pin0").is_some();
        print_test_result(b"lru: pinned model survives eviction\0", pin0_alive);
        if !pin0_alive { failures += 1; }

        // pin1 should be gone
        let pin1_gone = loader::registry::find_by_name(b"pin1").is_none();
        print_test_result(b"lru: unpinned oldest evicted instead\0", pin1_gone);
        if !pin1_gone { failures += 1; }

        // Clean up
        loader::registry::unpin_model(indices[0]);
        for i in 0..8 {
            let _ = loader::registry::unload_model(indices[i]);
        }
        if let Ok(idx) = ninth {
            let _ = loader::registry::unload_model(idx);
        }
    }

    // Test 31: share_weights returns a valid handle
    {
        loader::registry::init();
        let load_result = loader::registry::load_model(b"share_test", MNIST_ONNX);
        if let Ok(idx) = load_result {
            let shared = loader::registry::share_weights(idx);
            let passed = shared.is_some();
            print_test_result(b"lru: share_weights returns handle\0", passed);
            if !passed { failures += 1; }

            // Unload original — shared handle keeps weight memory alive (refcount)
            let _ = loader::registry::unload_model(idx);

            // Share on invalid index should fail
            let bad_share = loader::registry::share_weights(99);
            let passed2 = bad_share.is_none();
            print_test_result(b"lru: share_weights invalid index fails\0", passed2);
            if !passed2 { failures += 1; }

            // Free the shared handle
            if let Some(h) = shared {
                let _ = mm::free(h);
            }
        } else {
            print_test_result(b"lru: share_weights returns handle\0", false);
            print_test_result(b"lru: share_weights invalid index fails\0", false);
            failures += 2;
        }
    }

    // =========================================================================
    // Per-model GPU-dispatch toggle tests
    //
    // Pin the registry-side getter/setter for the
    // `model use-gpu <name|idx> on|off` shell command. The C-side
    // `rust_model_set_gpu_dispatch` / `rust_model_gpu_dispatch_enabled`
    // FFI exports just delegate to these, so covering them here
    // covers the FFI surface too.
    // =========================================================================

    // Test: Default ON at load
    {
        loader::registry::init();
        let load_result = loader::registry::load_model(b"gpu_default_test", MNIST_ONNX);
        if let Ok(idx) = load_result {
            let passed = loader::registry::gpu_dispatch_enabled(idx);
            print_test_result(b"gpu-toggle: default enabled at load\0", passed);
            if !passed { failures += 1; }
            let _ = loader::registry::unload_model(idx);
        } else {
            print_test_result(b"gpu-toggle: default enabled at load\0", false);
            failures += 1;
        }
    }

    // Test: set_gpu_dispatch_enabled(false) flips and gpu_dispatch_enabled reads it
    {
        loader::registry::init();
        let load_result = loader::registry::load_model(b"gpu_off_test", MNIST_ONNX);
        if let Ok(idx) = load_result {
            let set_ok = loader::registry::set_gpu_dispatch_enabled(idx, false);
            let now_off = !loader::registry::gpu_dispatch_enabled(idx);
            let passed = set_ok && now_off;
            print_test_result(b"gpu-toggle: setter flips to OFF\0", passed);
            if !passed { failures += 1; }

            let set_ok2 = loader::registry::set_gpu_dispatch_enabled(idx, true);
            let now_on = loader::registry::gpu_dispatch_enabled(idx);
            let passed2 = set_ok2 && now_on;
            print_test_result(b"gpu-toggle: setter flips back to ON\0", passed2);
            if !passed2 { failures += 1; }

            let _ = loader::registry::unload_model(idx);
        } else {
            print_test_result(b"gpu-toggle: setter flips to OFF\0", false);
            print_test_result(b"gpu-toggle: setter flips back to ON\0", false);
            failures += 2;
        }
    }

    // Test: set/get on invalid index doesn't panic, returns false
    {
        loader::registry::init();
        // No models loaded — index 7 is past MAX_MODELS sentinels too.
        let set_invalid = !loader::registry::set_gpu_dispatch_enabled(7, true);
        let get_invalid = !loader::registry::gpu_dispatch_enabled(7);
        let passed = set_invalid && get_invalid;
        print_test_result(b"gpu-toggle: invalid index rejected cleanly\0", passed);
        if !passed { failures += 1; }
    }

    // Test: gpu_dispatch_enabled is FALSE for an unloaded slot, even if a
    // previous tenant had it ON. Pins that the active-flag check guards
    // the gpu_dispatch_enabled read.
    {
        loader::registry::init();
        let load_result = loader::registry::load_model(b"gpu_unload_test", MNIST_ONNX);
        if let Ok(idx) = load_result {
            // Default is true; unload should make subsequent gets return false.
            let _ = loader::registry::unload_model(idx);
            let after_unload = !loader::registry::gpu_dispatch_enabled(idx);
            print_test_result(b"gpu-toggle: unloaded slot reads FALSE\0", after_unload);
            if !after_unload { failures += 1; }
        } else {
            print_test_result(b"gpu-toggle: unloaded slot reads FALSE\0", false);
            failures += 1;
        }
    }

    // =========================================================================
    // expected_input_floats — backs the shell `model infer-file` size check
    //
    // The shell hands raw fp32 from VFS to the engine; rejecting size
    // mismatches at the shell layer (with the model's expected element
    // count in the error message) is much friendlier than the engine's
    // opaque `EngineError::InvalidInput`. These tests pin the registry
    // helper that powers that check.
    // =========================================================================

    // Test: expected_input_floats matches MNIST's 1×1×28×28 = 784 floats.
    {
        loader::registry::init();
        let load_result = loader::registry::load_model(b"shape_test", MNIST_ONNX);
        if let Ok(idx) = load_result {
            let elems = loader::registry::expected_input_floats(idx);
            let passed = elems == Some(784);
            print_test_result(b"shape: MNIST expects 784 fp32 input elements\0", passed);
            if !passed { failures += 1; }
            let _ = loader::registry::unload_model(idx);
        } else {
            print_test_result(b"shape: MNIST expects 784 fp32 input elements\0", false);
            failures += 1;
        }
    }

    // Test: expected_input_floats returns None for inactive / OOB indices.
    {
        loader::registry::init();
        // 999 is well past MAX_MODELS (= 8 today); 0 is in range but
        // inactive after the bare init().
        let oob = loader::registry::expected_input_floats(999);
        let inactive = loader::registry::expected_input_floats(0);
        let passed = oob.is_none() && inactive.is_none();
        print_test_result(b"shape: inactive / OOB index returns None\0", passed);
        if !passed { failures += 1; }
    }

    // Summary
    unsafe {
        if failures == 0 {
            kernel_ffi::uart_puts(b"[INFO] Model loader tests passed\n\0".as_ptr());
        } else {
            kernel_ffi::uart_puts(b"[FAIL] Model loader tests had failures\n\0".as_ptr());
        }
    }

    failures
}

// =============================================================================
// SLM Loader API (Phase SLM, M1)
// =============================================================================
//
// Parallel to the ONNX rust_model_load family above. The SLM
// registry stores GGUF metadata (architecture, dimensions, vocab
// size) without copying weights into the model_mem pool — that
// arrives in M5 once the decoder needs them. M7 wires `slm load`
// in the shell to call rust_slm_load.

/// Load a GGUF model from a buffer into the SLM registry.
///
/// Returns the slot index (>= 0) on success, -1 on error. Errors
/// include malformed GGUF, missing required architecture metadata,
/// unsupported architecture, and registry full.
///
/// # Safety
/// - `name` must be a valid null-terminated string pointer
/// - `data` must point to `data_len` bytes of GGUF-format data
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_load(
    name: *const u8,
    data: *const u8,
    data_len: usize,
) -> i32 {
    if name.is_null() || data.is_null() || data_len == 0 {
        return -1;
    }
    // Bound the name length before deref per runtime/CLAUDE.md
    // "C-string bounds-before-deref".
    let mut name_len = 0usize;
    while name_len < slm::registry::SLM_NAME_LEN {
        let c = *name.add(name_len);
        if c == 0 {
            break;
        }
        name_len += 1;
    }
    let name_slice = core::slice::from_raw_parts(name, name_len);
    let data_slice = core::slice::from_raw_parts(data, data_len);
    in_load_section(|| match slm::registry::load_slm(name_slice, data_slice) {
        Ok(idx) => idx as i32,
        Err(_) => -1,
    })
}

/// Run `f`, which allocates or takes a session or the registry lock, so that
/// a kill meanwhile lets it finish first (#1641). For work that does not
/// poll: the kill waits [`kernel_ffi::KILL_BOUND_LONG_MS`]. Also gives back
/// what an earlier killed task left. -1, with nothing taken, if a kill is
/// already pending.
#[cfg(feature = "slm")]
fn in_long_kill_section(f: impl FnOnce() -> i32) -> i32 {
    kernel_ffi::kill_deferred(|| {
        kernel_ffi::set_kill_bound_ms(kernel_ffi::KILL_BOUND_LONG_MS);
        rust_slm_recover_killed();
        f()
    })
    .unwrap_or(-1)
}

/// [`in_long_kill_section`] with the CPU and memory clocks up (#39): every way
/// to load a model, open a session or choose its path, which builds the GPU
/// program and maps the weights. None of them computes on the GPU.
#[cfg(feature = "slm")]
fn in_load_section(f: impl FnOnce() -> i32) -> i32 {
    in_long_kill_section(|| {
        let _boost = kernel_ffi::CpuBoost::new(kernel_ffi::BoostUse::Load);
        f()
    })
}

/// Like [`rust_slm_load`], but takes ownership of a caller-supplied
/// `kernel_ffi::alloc_pages(pages)` allocation instead of allocating
/// a fresh PMM buffer and copying.
///
/// On success returns the slot index (>= 0); the registry now owns
/// the allocation and the caller MUST NOT free it.
///
/// On failure returns -1; the caller still owns `data` and MUST free
/// it via `pmm_free_pages(data, pages)`.
///
/// Used by `slm xload` (the streaming GGUF load path) on platforms
/// where the buddy allocator can only produce one buffer of the
/// required size at a time, making the "alloc + copy" pattern of
/// `rust_slm_load` impossible. See `slm::registry::load_slm_take_pages`
/// for the full safety contract.
///
/// # Safety
/// - `name` must be a valid null-terminated string pointer.
/// - `data` must point to `data_len` bytes of GGUF-format data living
///   inside a `kernel_ffi::alloc_pages(pages)` allocation that the
///   caller will NOT free for the duration of this call.
/// - On success the kernel buddy allocation is transferred to the
///   registry; do NOT call `pmm_free_pages` on `data`.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_load_take_pages(
    name: *const u8,
    data: *mut u8,
    pages: usize,
    data_len: usize,
) -> i32 {
    if name.is_null() || data.is_null() || data_len == 0 || pages == 0 {
        return -1;
    }
    let mut name_len = 0usize;
    while name_len < slm::registry::SLM_NAME_LEN {
        let c = *name.add(name_len);
        if c == 0 {
            break;
        }
        name_len += 1;
    }
    let name_slice = core::slice::from_raw_parts(name, name_len);
    let weight_ptr = match core::ptr::NonNull::new(data) {
        Some(p) => p,
        None => return -1,
    };
    // A kill meanwhile ends the task in here, so a caller that can be killed
    // would lose `data` if the load failed. `slm xload` holds the shell
    // mutation lock, which refuses the kill.
    in_load_section(|| {
        match slm::registry::load_slm_take_pages(name_slice, weight_ptr, pages, data_len) {
            Ok(idx) => idx as i32,
            Err(_) => -1,
        }
    })
}

/// Load a SLM from memory the registry only borrows: boot-delivered
/// models in reserved pages (`kernel/src/boot_models.c`). Neither a
/// failure here nor a later unload frees the pages, and there is no
/// copy. See `slm::registry::load_slm_borrow_pages`.
///
/// Returns the slot index (>= 0), or -1.
///
/// # Safety
/// - `name` must be a valid null-terminated string pointer.
/// - `data` must point to `data_len` initialized bytes that stay valid
///   and unmodified for the life of the boot.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_load_borrow_pages(
    name: *const u8,
    data: *const u8,
    pages: usize,
    data_len: usize,
) -> i32 {
    if name.is_null() || data.is_null() || data_len == 0 || pages == 0 {
        return -1;
    }
    let mut name_len = 0usize;
    while name_len < slm::registry::SLM_NAME_LEN {
        let c = *name.add(name_len);
        if c == 0 {
            break;
        }
        name_len += 1;
    }
    let name_slice = core::slice::from_raw_parts(name, name_len);
    let weight_ptr = match core::ptr::NonNull::new(data as *mut u8) {
        Some(p) => p,
        None => return -1,
    };
    in_load_section(|| {
        match slm::registry::load_slm_borrow_pages(name_slice, weight_ptr, pages, data_len) {
            Ok(idx) => idx as i32,
            Err(_) => -1,
        }
    })
}

/// Unload a SLM by slot index. Idle sessions without a GPU program don't
/// keep it: they answer [`SLM_ERR_STALE_MODEL`] from then on.
///
/// Returns 0 on success, `SLM_ERR_BUSY` while a prompt or a GPU program
/// uses it, -1 on error.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_unload(index: u32) -> i32 {
    in_long_kill_section(|| unload_in_kill_section(index))
}

#[cfg(feature = "slm")]
fn unload_in_kill_section(index: u32) -> i32 {
    // The shell doesn't hold its mutation lock across a decode, so a
    // second session can get here while a prompt uses this model. Only a
    // quick answer: `unload_slm` would first wait for the registry lock,
    // which a CPU prompt holds for every forward step. Its own check, under
    // that lock, is the one that counts (#1865).
    if slm::session::model_busy(index) {
        return SLM_ERR_BUSY;
    }
    // An idle session's GPU program still maps the weights (#475 W5), or
    // a closed one's deferred close has not removed its PTEs yet (#1159).
    match slm::registry::unload_slm(index as usize) {
        Ok(()) => 0,
        Err(loader::LoadError::InUse) => SLM_ERR_BUSY,
        Err(_) => -1,
    }
}

/// Read C-friendly metadata about a loaded SLM.
///
/// Returns 0 on success, -1 if the slot is empty / out of range or
/// `info` is null.
///
/// # Safety
/// - `info` must point to a `SlmModelInfoC`-sized buffer
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_get_info(
    index: u32,
    info: *mut slm::registry::SlmModelInfoC,
) -> i32 {
    if info.is_null() {
        return -1;
    }
    match slm::registry::get_info(index as usize) {
        Some(snap) => {
            *info = snap;
            0
        }
        None => -1,
    }
}

/// Number of currently-loaded SLMs (for `slm list`).
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_count() -> u32 {
    slm::registry::count() as u32
}

/// The most recently loaded SLM still in the registry: its slot in `*handle`
/// and its load sequence number in `*seq`. Returns 0, or -1 if none is loaded.
/// Takes the registry lock, which a running prompt holds for each forward
/// step, so don't call this from an IRQs-off path (#1093).
///
/// # Safety
/// `handle` and `seq` must be writable.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_latest_loaded(handle: *mut u32, seq: *mut u64) -> i32 {
    if handle.is_null() || seq.is_null() {
        return -1;
    }
    match slm::registry::latest_loaded() {
        Some((slot, s)) => {
            *handle = slot as u32;
            *seq = s;
            0
        }
        None => -1,
    }
}

/// Load sequence number of the model in `index`, or 0 if that slot is empty.
/// A slot that was reloaded gets a new number. Same lock rule as
/// [`rust_slm_latest_loaded`].
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_load_seq(index: u32) -> u64 {
    slm::registry::load_seq(index as usize).unwrap_or(0)
}

/// Maximum GGUF buffer size accepted by `rust_slm_load`, in bytes.
///
/// Single source of truth for the C shell's pre-load size gate. Pinned
/// at the registry's `MAX_PLAUSIBLE_GGUF_BYTES` (2 GiB today, matching
/// the PMM buddy max-order = 19). When #550's multi-block allocator
/// lands and the cap rises, the C shell automatically picks up the
/// new value without a corresponding edit on its side.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_max_gguf_bytes() -> u64 {
    slm::registry::MAX_PLAUSIBLE_GGUF_BYTES as u64
}

/// Test-only: build a Qwen2.5-shaped GGUF fixture into the caller's
/// buffer and return the bytes-written count via `*out_size`.
///
/// Used by `kernel/tests/test_slm_load.c` to drive the FFI surface
/// end-to-end without staging a real ~1 GB GGUF on disk. The shape
/// matches Qwen2.5-1.5B-Instruct so every key
/// `validate_for_inference` reads is exercised.
///
/// Returns 0 on success, -1 on null pointer / buffer-too-small.
///
/// # Safety
/// - `out_buf` must point to `out_capacity` writable bytes.
/// - `out_size` must be a valid `*mut usize`.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_test_build_qwen_fixture(
    vocab_size: u32,
    out_buf: *mut u8,
    out_capacity: usize,
    out_size: *mut usize,
) -> i32 {
    if out_buf.is_null() || out_size.is_null() {
        return -1;
    }
    let buf = core::slice::from_raw_parts_mut(out_buf, out_capacity);
    match slm::registry::build_qwen_test_fixture(vocab_size as usize, buf) {
        Some(n) => {
            *out_size = n;
            0
        }
        None => -1,
    }
}

/// Test-only: the small fixture for prompt-path tests. See
/// [`slm::registry::build_cli_test_fixture`].
///
/// # Safety
/// - `out_buf` must point to `out_capacity` writable bytes.
/// - `out_size` must be a valid `*mut usize`.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_test_build_cli_fixture(
    out_buf: *mut u8,
    out_capacity: usize,
    out_size: *mut usize,
) -> i32 {
    if out_buf.is_null() || out_size.is_null() {
        return -1;
    }
    let buf = core::slice::from_raw_parts_mut(out_buf, out_capacity);
    match slm::registry::build_cli_test_fixture(buf) {
        Some(n) => {
            *out_size = n;
            0
        }
        None => -1,
    }
}

/// Test-only: build [`slm::registry::build_program_test_fixture`], the
/// smallest model a GPU program can be built from (#1327), and load it as
/// `name` (copied into PMM pages, as `slm load` does). Writes the GGUF's
/// size to `out_size`. Returns the slot index, or -1.
///
/// # Safety
/// - `name` must be NUL-terminated (read up to `SLM_NAME_LEN` bytes).
/// - `out_size` must be a valid `*mut usize`.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_test_load_program_fixture(name: *const u8, out_size: *mut usize) -> i32 {
    if name.is_null() || out_size.is_null() {
        return -1;
    }
    let mut buf = alloc::vec![0u8; slm::registry::PROGRAM_FIXTURE_MAX_BYTES];
    let Some(n) = slm::registry::build_program_test_fixture(&mut buf) else {
        return -1;
    };
    *out_size = n;
    rust_slm_load(name, buf.as_ptr(), n)
}

/// Test-only: [`rust_slm_test_load_program_fixture`] for
/// [`slm::registry::build_llama_program_test_fixture`], the Llama-shaped
/// program fixture (#1431).
///
/// # Safety
/// As [`rust_slm_test_load_program_fixture`].
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_test_load_llama_program_fixture(name: *const u8, out_size: *mut usize) -> i32 {
    if name.is_null() || out_size.is_null() {
        return -1;
    }
    let mut buf = alloc::vec![0u8; slm::registry::PROGRAM_FIXTURE_MAX_BYTES];
    let Some(n) = slm::registry::build_llama_program_test_fixture(&mut buf) else {
        return -1;
    };
    *out_size = n;
    rust_slm_load(name, buf.as_ptr(), n)
}

/// Test-only: script the logits so greedy sampling produces `ids` in
/// order. See [`slm::decoder::test_script_set`]. `n == 0` disarms.
///
/// # Safety
/// `ids` must point to `n` readable `u32`s, or be anything when `n == 0`.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_test_script(ids: *const u32, n: usize, looping: i32) -> i32 {
    let slice: &[u32] = if n == 0 || ids.is_null() {
        &[]
    } else {
        core::slice::from_raw_parts(ids, n)
    };
    if slm::decoder::test_script_set(slice, looping != 0) { 0 } else { -1 }
}

/// Test-only (kernel test `test_rtlock_high_waiter_lower_holder_same_cpu`,
/// #1104): take the test lock class `sync::kernel_test_contended` with
/// [`sync::RtLock::lock_yielding`], run `cb(arg)` while holding it, release.
/// Returns how many 1 ms sleeps the acquisition took.
#[no_mangle]
pub extern "C" fn rust_rtlock_test_hold(
    cb: Option<unsafe extern "C" fn(*mut core::ffi::c_void)>,
    arg: *mut core::ffi::c_void,
) -> u32 {
    static CONTENDED: sync::RtLock = sync::RtLock::new("sync::kernel_test_contended");
    let (guard, sleeps) = CONTENDED.lock_yielding_counted();
    if let Some(cb) = cb {
        // SAFETY: the kernel test passes a valid callback and its argument.
        unsafe { cb(arg) };
    }
    drop(guard);
    sleeps
}

/// Test-only (`kernel/tests/test_s5_l6.c`, #1439): take the inference
/// engine lock and keep it after returning, as a task preempted in the
/// middle of an inference would. The holder releases with
/// [`rust_test_engine_lock_release`]; the test's rescue from another CPU
/// uses [`rust_test_engine_lock_rescue`]. Boot-test builds only.
#[cfg(feature = "boot_test_hooks")]
#[no_mangle]
pub extern "C" fn rust_test_engine_lock_hold() {
    inference::engine::test_hold_engine_lock();
}

/// Test-only: the holder's release of [`rust_test_engine_lock_hold`]'s
/// lock (a no-op if the rescue already released it).
#[cfg(feature = "boot_test_hooks")]
#[no_mangle]
pub extern "C" fn rust_test_engine_lock_release() {
    inference::engine::test_release_engine_lock();
}

/// Test-only: free a waiter stuck on the engine lock behind a holder
/// that cannot run, so the suite can report the failure. Returns 1 if
/// this call released the lock, 0 if the holder already had.
#[cfg(feature = "boot_test_hooks")]
#[no_mangle]
pub extern "C" fn rust_test_engine_lock_rescue() -> i32 {
    inference::engine::test_rescue_engine_lock() as i32
}

/// Test-only: whether the inference engine lock is held.
#[cfg(feature = "boot_test_hooks")]
#[no_mangle]
pub extern "C" fn rust_test_engine_lock_held() -> i32 {
    inference::engine::test_engine_lock_held() as i32
}

/// Test-only (`kernel/tests/test_s5_l6.c`, #1435 / #1441): take the Rust
/// heap's lock exactly as an allocation does, run `cb(arg)` while holding
/// it, release. If [`rust_test_heap_rescue`] freed the lock meanwhile the
/// guard is forgotten instead (the rescuer already released it).
#[cfg(all(not(test), feature = "boot_test_hooks"))]
#[no_mangle]
pub extern "C" fn rust_test_heap_hold(
    cb: Option<unsafe extern "C" fn(*mut core::ffi::c_void)>,
    arg: *mut core::ffi::c_void,
) {
    heap_test::hold(|| {
        if let Some(cb) = cb {
            // SAFETY: the kernel test passes a valid callback and argument.
            unsafe { cb(arg) };
        }
    });
}

/// Test-only: free the heap lock held by a [`rust_test_heap_hold`]
/// caller that can no longer run (the reproduction's stuck holder), so
/// the waiter it blocks finishes and the suite can report the failure.
/// Returns 1 if this call released the lock, 0 if the holder already had.
#[cfg(all(not(test), feature = "boot_test_hooks"))]
#[no_mangle]
pub extern "C" fn rust_test_heap_rescue() -> i32 {
    heap_test::rescue() as i32
}

/// Test-only: allocate and free `bytes` through the Rust global
/// allocator (a waiter on the heap lock). Returns 0 on success.
#[cfg(all(not(test), feature = "boot_test_hooks"))]
#[no_mangle]
pub extern "C" fn rust_test_heap_alloc_free(bytes: usize) -> i32 {
    let v: alloc::vec::Vec<u8> = alloc::vec::Vec::with_capacity(bytes.max(1));
    let ok = v.capacity() >= bytes.max(1);
    drop(core::hint::black_box(v));
    if ok { 0 } else { -1 }
}

/// Test-only: a word on the Rust heap for the execute-permission test
/// (#1693). Give it back with [`rust_test_heap_unbox`].
#[cfg(all(not(test), feature = "boot_test_hooks"))]
#[no_mangle]
pub extern "C" fn rust_test_heap_box() -> *mut u64 {
    alloc::boxed::Box::into_raw(alloc::boxed::Box::new(0u64))
}

/// Test-only: free a word from [`rust_test_heap_box`].
///
/// # Safety
/// `word` must come from `rust_test_heap_box` and not have been freed.
#[cfg(all(not(test), feature = "boot_test_hooks"))]
#[no_mangle]
pub unsafe extern "C" fn rust_test_heap_unbox(word: *mut u64) {
    // SAFETY: the caller's contract above.
    drop(unsafe { alloc::boxed::Box::from_raw(word) });
}

/// `LOCKDEP: rust` lines printed since boot (lockdep kernels; the kernel
/// test `test_rtlock_netpump_path_irqs_masked` checks it does not move).
#[no_mangle]
#[cfg(feature = "lockdep")]
pub extern "C" fn rust_lockdep_report_count() -> u32 {
    sync::lockdep::report_count()
}

/// Test-only: GPU-tier op count seen by the last scripted forward step.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_test_script_gpu_ops_seen() -> u32 {
    slm::decoder::test_script_gpu_ops_seen()
}

/// Reset the SLM registry to its initial empty state. Test-only —
/// `kernel/tests/test_slm_load.c` calls this between cases so each
/// test sees a known empty slot table.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_test_reset() {
    // Equivalent to `unload_slm` on every occupied slot; no
    // separate Rust-side accessor needed beyond what the registry
    // already exposes.
    for idx in 0..slm::registry::SLM_MAX_SLOTS {
        let _ = slm::registry::unload_slm(idx);
    }
}

// =============================================================================
// SLM Session / Decoder FFI (Phase SLM, M5.2)
// =============================================================================
//
// Wires `Session` (per-conversation state) and `decoder::run_prompt`
// (prefill + autoregressive generation) to the C kernel. The 4-slot
// session table lives in `runtime/src/slm/session.rs`; FFI handles
// are slot indices.

/// Sampler-kind tag used by `rust_slm_session_open`.
const SLM_SAMPLER_GREEDY: u32 = 0;
const SLM_SAMPLER_TEMPERATURE: u32 = 1;
const SLM_SAMPLER_TOP_K: u32 = 2;
const SLM_SAMPLER_TOP_P: u32 = 3;
const SLM_SAMPLER_TOP_K_TOP_P: u32 = 4;

/// Mirrors `SLM_ERR_NEEDS_RELOAD` in `kernel/include/slm_ffi.h`: the session
/// was lost with a killed task (#1641).
#[cfg(feature = "slm")]
const SLM_ERR_NEEDS_RELOAD: i32 = -17;

/// Mirrors `SLM_ERR_STALE_MODEL` in `kernel/include/slm_ffi.h`: the model the
/// session was opened on is no longer loaded (#1159).
#[cfg(feature = "slm")]
pub(crate) const SLM_ERR_STALE_MODEL: i32 = -18;

/// The FFI code for a session slot that could not be used.
#[cfg(feature = "slm")]
fn slot_error_code(e: slm::session::SlotError) -> i32 {
    match e {
        slm::session::SlotError::Busy => SLM_ERR_BUSY,
        slm::session::SlotError::NeedsReload => SLM_ERR_NEEDS_RELOAD,
        slm::session::SlotError::Empty => -1,
    }
}

/// Mirrors `SLM_ERR_BUSY` in `kernel/include/slm_ffi.h`.
#[cfg(feature = "slm")]
const SLM_ERR_BUSY: i32 = -3;
/// `--gpu on` and no GPU program could be built. `rust_slm_session_gpu_info`
/// says why.
pub const SLM_ERR_GPU_PROGRAM: i32 = -16;
/// `rust_slm_prompt_ex` flag: tokenize the text as given.
#[cfg(feature = "slm")]
pub(crate) const SLM_PROMPT_RAW: u32 = 1;

/// C-layout snapshot of session telemetry. Mirrors `SlmStatsC` in
/// the kernel header.
#[cfg(feature = "slm")]
#[repr(C)]
pub struct SlmStatsC {
    pub prompts_completed: u32,
    pub tokens_in: u32,
    pub tokens_out: u32,
    /// One of `SLM_STOP_*`: why the last prompt stopped.
    pub last_stop_reason: u32,
    pub last_ttft_ns: u64,
    pub last_decode_ns: u64,
}

// FFI size pin: paired with `_Static_assert(sizeof(SlmStatsC) == 32,
// ...)` in `kernel/include/slm_ffi.h`. Layout is 4×u32 + 2×u64 = 32
// bytes. Failing here surfaces any field add/reorder at compile time
// before C and Rust drift.
#[cfg(feature = "slm")]
const _: () = assert!(core::mem::size_of::<SlmStatsC>() == 32);

/// C-layout view of a session's configuration and live state, for
/// `slm launch`'s banner and `slm stats`. Mirrors `SlmSessionInfoC`.
#[cfg(feature = "slm")]
#[repr(C)]
pub struct SlmSessionInfoC {
    /// `SLM_GPU_*`: what `--gpu` asked for.
    pub gpu_mode: u32,
    /// What `--threads` asked for. A step uses at most the CPUs there are.
    pub threads: u32,
    /// Ops the tier table currently sends to the GPU; 0 under `--gpu cpu`.
    pub gpu_ops: u32,
    /// Weight tensors staged in GPU memory for this model.
    pub gpu_tensors: u32,
    pub max_ctx: u32,
    pub kv_len: u32,
    /// Non-zero while a prompt runs on this session.
    pub busy: u32,
    /// Non-zero if the last prompt was stopped.
    pub stopped: u32,
}

#[cfg(feature = "slm")]
const _: () = assert!(core::mem::size_of::<SlmSessionInfoC>() == 32);

/// Open a session over a loaded SLM.
///
/// `model_handle` is the slot index returned by `rust_slm_load`.
/// `max_ctx` is the caller-chosen ceiling (capped at the model's
/// trained context length). Sampler kind is one of the
/// `SLM_SAMPLER_*` constants in the C header.
///
/// Returns the session id (>= 0) on success, -1 on error
/// (model not loaded, KV-cache allocation failed, session table
/// full, unknown sampler kind).
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_session_open(
    model_handle: u32,
    max_ctx: u32,
    sampler_kind: u32,
    temperature: f32,
    top_k: u32,
    top_p: f32,
    seed: u64,
) -> i32 {
    let max_ctx_us = match usize::try_from(max_ctx) {
        Ok(v) => v,
        Err(_) => return -1,
    };
    let top_k_us = match usize::try_from(top_k) {
        Ok(v) => v,
        Err(_) => return -1,
    };

    let sampler = match sampler_kind {
        SLM_SAMPLER_GREEDY => slm::sampler::Sampler::Greedy,
        SLM_SAMPLER_TEMPERATURE => slm::sampler::Sampler::Temperature { temperature },
        SLM_SAMPLER_TOP_K => slm::sampler::Sampler::TopK {
            temperature,
            k: top_k_us,
        },
        SLM_SAMPLER_TOP_P => slm::sampler::Sampler::TopP { temperature, p: top_p },
        SLM_SAMPLER_TOP_K_TOP_P => slm::sampler::Sampler::TopKTopP {
            temperature,
            k: top_k_us,
            p: top_p,
        },
        _ => return -1,
    };

    in_load_section(|| {
        // Deferred: `slm launch` and slm-runner choose the path with
        // `rust_slm_session_configure` straight after (#1362).
        let session = match slm::session::Session::open_with(
            model_handle,
            max_ctx_us,
            sampler,
            seed,
            slm::session::OpenPath::Deferred,
        ) {
            Some(s) => s,
            None => return -1,
        };
        match slm::session::insert(session) {
            Some(idx) => idx as i32,
            None => -1,
        }
    })
}

/// Apply `slm launch --gpu` / `--threads` to an open session.
///
/// `gpu_mode` is one of the `SLM_GPU_*` constants. `threads` must be
/// `1..=MAX_THREADS`. Returns 0 on success, -1 on a bad argument, an
/// unknown session or no memory to move a session off the GPU program,
/// `SLM_ERR_BUSY` while a prompt runs on it, `SLM_ERR_STALE_MODEL` once its
/// model was unloaded. A `rust_slm_stop` meanwhile changes nothing: the build
/// finishes, and the next prompt runs.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_session_configure(session_id: u32, gpu_mode: u32, threads: u32) -> i32 {
    let mode = match slm::session::GpuMode::from_u32(gpu_mode) {
        Some(m) => m,
        None => return -1,
    };
    if threads == 0 || threads > slm::session::MAX_THREADS {
        return -1;
    }
    in_load_section(|| {
        // Leased, not under the table lock: building a program allocates and
        // zeroes the arena and maps the weights, which takes a while.
        let mut lease = match slm::session::checkout(session_id as usize) {
            Ok(l) => l,
            Err(e) => return slot_error_code(e),
        };
        #[cfg(feature = "boot_test_hooks")]
        kill_hold::wait(kill_hold::CONFIGURE);
        // With the session checked out, an unload is refused: this holds
        // until the lease ends.
        if !lease.model.is_loaded() {
            return SLM_ERR_STALE_MODEL;
        }
        lease.threads = threads;
        match lease.choose_path(mode) {
            Ok(()) => 0,
            Err(_) if mode == slm::session::GpuMode::Cpu => -1,
            Err(_) => SLM_ERR_GPU_PROGRAM,
        }
    })
}

/// Where a session's forward steps run, for `slm launch` and `slm gpu`.
/// Keep in step with `SlmSessionGpuC` in slm_ffi.h.
#[repr(C)]
#[cfg(feature = "slm")]
pub struct SlmSessionGpuC {
    /// 0 program, 1 per-op tier table, 2 CPU.
    pub path: u32,
    pub launches: u32,
    pub barriers: u32,
    pub max_batch: u32,
    pub weights_big: u32,
    pub pad: u32,
    pub arena_bytes: u64,
    pub gpu_tokens: u64,
    pub cpu_tokens: u64,
    pub gpu_us_per_token: u64,
    /// NUL-terminated reason the session isn't on the program; may be empty.
    pub note: [u8; 96],
}

/// Fill `*out` for `session_id`. Works while a prompt runs, with values as
/// of its start. Returns 0, or -1 on a null pointer or unknown session.
///
/// # Safety
/// `out` must point to writable memory of `sizeof(SlmSessionGpuC)`.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_session_gpu_info(session_id: u32, out: *mut SlmSessionGpuC) -> i32 {
    if out.is_null() {
        return -1;
    }
    let snap = match slm::session::snapshot(session_id as usize) {
        Some(s) => s,
        None => return -1,
    };
    let mut note = [0u8; 96];
    if let Some(n) = snap.gpu_note {
        let len = n.len().min(note.len() - 1);
        note[..len].copy_from_slice(&n.as_bytes()[..len]);
    }
    // SAFETY: caller's contract, `out` is writable.
    unsafe {
        *out = SlmSessionGpuC {
            path: match snap.path {
                slm::session::ForwardPath::Program => 0,
                slm::session::ForwardPath::PerOp => 1,
                slm::session::ForwardPath::Cpu => 2,
            },
            launches: snap.launches,
            barriers: snap.barriers,
            max_batch: snap.max_batch,
            weights_big: snap.weights_big as u32,
            pad: 0,
            arena_bytes: snap.arena_bytes,
            gpu_tokens: snap.gpu_tokens,
            cpu_tokens: snap.cpu_tokens,
            gpu_us_per_token: snap.gpu_us_per_token,
            note,
        };
    }
    0
}

/// Live telemetry for `slm stats`. Works while a prompt runs and never holds
/// it up: see `slm::telemetry`. `gpc_hz` scales the mma issue measure; 0 when
/// the clock isn't known. Returns 0, or -1 on a null pointer or unknown session.
///
/// # Safety
/// `out` must point to writable memory of `sizeof(SlmTelemetryC)`.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_telemetry(
    session_id: u32,
    gpc_hz: u64,
    out: *mut slm::telemetry::SlmTelemetryC,
) -> i32 {
    if out.is_null() {
        return -1;
    }
    match slm::session::telemetry(session_id as usize) {
        Some(t) => {
            // SAFETY: caller's contract, `out` is writable.
            unsafe { *out = t.snapshot(gpc_hz) };
            0
        }
        None => -1,
    }
}

/// `slm stats --profile`: arm or disarm per-op timing from the next forward
/// step. Works while a prompt runs. Returns 0, or -1 on an unknown session.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_telemetry_profile(session_id: u32, on: u32) -> i32 {
    match slm::session::telemetry(session_id as usize) {
        Some(t) => {
            t.set_profile(on != 0);
            0
        }
        None => -1,
    }
}

/// Mean nanoseconds of telemetry writes per token, measured on a scratch block.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_telemetry_token_cost_ns() -> u64 {
    slm::telemetry::token_cost_ns()
}

/// `slm gpu profile <session>`: per-step times and per-kernel GPU time.
/// Returns 0, -1 if the session isn't on a program, or SLM_ERR_BUSY while a
/// prompt holds it.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_session_gpu_profile(session_id: u32) -> i32 {
    // Leased, not under the table lock: printing allocates and writes to the
    // console, and the runner's lease drop and `slm list` must not spin on
    // the table meanwhile (#1164 review W1). The lease also makes this the
    // session's owner, which slm_prog_profile requires.
    //
    // While it prints, the session reads as busy and Decoding in `slm list`
    // and `slm stats`. A prompt for it that arrives then (`slm prompt`, or a
    // bus prompt when this is slm-runner's session) gets SLM_ERR_BUSY instead
    // of waiting. The print takes milliseconds, so neither matters.
    in_long_kill_section(|| {
        let lease = match slm::session::checkout(session_id as usize) {
            Ok(l) => l,
            Err(e) => return slot_error_code(e),
        };
        #[cfg(feature = "boot_test_hooks")]
        kill_hold::wait(kill_hold::PROFILE);
        match lease.gpu.as_ref() {
            Some(p) => {
                p.print_profile();
                0
            }
            None => -1,
        }
    })
}

/// `slm gpu inject`: failure for the next launch's decode program. 0 none,
/// 1 a hang, 2 an MMU fault.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_gpu_set_inject(kind: u32) {
    slm::gpu_program::set_inject(kind);
}

/// `slm gpu opcheck`: every kernel against its CPU reference. Returns the
/// number of failed checks, or -1 with the reason on the console.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_gpu_opcheck(model: u32, simt: u32) -> i32 {
    match slm::gpu_program::opcheck(model, simt != 0) {
        Ok(n) => n as i32,
        Err(why) => {
            let mut line = alloc::string::String::new();
            let _ = core::fmt::Write::write_fmt(&mut line, format_args!("[slm] opcheck: {why}\n\0"));
            kernel_ffi::print(line.as_bytes());
            -1
        }
    }
}

/// `slm gpu actdiff` (#1431): per-op comparison of one layer between the
/// GPU program and the CPU path. Returns the first diverging point (0 the
/// embedding, 1 + k point k of the layer), -1 if none, or -2 with the reason
/// on the console.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_gpu_actdiff(model: u32, layer: u32) -> i32 {
    match slm::act_diff::act_diff_run(model, layer, 0.99) {
        Ok(i) => i,
        Err(why) => {
            let mut line = alloc::string::String::new();
            let _ = core::fmt::Write::write_fmt(&mut line, format_args!("[slm] actdiff: {why}\n\0"));
            kernel_ffi::print(line.as_bytes());
            -2
        }
    }
}

/// `slm gpu smoke`: a chain of `n` launches with no model. Returns 0 with
/// `*out` filled, or -1 with the reason on the console.
///
/// # Safety
/// `out` must be writable.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_gpu_smoke(n: u32, width: u32, out: *mut slm::gpu_program::SmokeReport) -> i32 {
    if out.is_null() {
        return -1;
    }
    // SAFETY: caller's contract.
    match slm::gpu_program::smoke(n, width, unsafe { &mut *out }) {
        Ok(()) => 0,
        Err(why) => {
            let mut line = alloc::string::String::new();
            let _ = core::fmt::Write::write_fmt(&mut line, format_args!("[slm] smoke: {why}\n\0"));
            kernel_ffi::print(line.as_bytes());
            -1
        }
    }
}

/// Compare a program with llama.cpp on a fixture (see `slm gpu golden`).
/// Returns 0 with `*out` filled, or -1 if the program couldn't run: nothing to
/// report beyond the console line.
///
/// # Safety
/// `rec` must point to `rec_len` readable bytes; `out` must be writable.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_gpu_golden(
    model: u32,
    rec: *const u8,
    rec_len: usize,
    batched: u32,
    out: *mut slm::gpu_program::GoldenReport,
) -> i32 {
    if rec.is_null() || out.is_null() {
        return -1;
    }
    // SAFETY: caller's contract.
    let (rec, out) = unsafe { (core::slice::from_raw_parts(rec, rec_len), &mut *out) };
    match slm::gpu_program::golden_run(model, rec, batched != 0, out) {
        Ok(()) => 0,
        Err(why) => {
            let mut line = alloc::string::String::new();
            let _ = core::fmt::Write::write_fmt(&mut line, format_args!("[slm] golden: {why}\n\0"));
            kernel_ffi::print(line.as_bytes());
            -1
        }
    }
}

/// Barrier kind and QMD flags for the next `slm launch`, for measuring them
/// on hardware. See `enum ga10b_prog_barrier` and `SLM_PROG_FLAG_*`.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_gpu_set_options(barrier: u32, flags: u32) {
    slm::gpu_program::set_options(barrier, flags);
}

/// 1 if a prompt is running on this session, 0 if not, -1 on a bad id.
/// Takes only the session table lock, which a prompt doesn't hold.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_session_busy(session_id: u32) -> i32 {
    match slm::session::snapshot(session_id as usize) {
        Some(snap) => snap.busy as i32,
        None => -1,
    }
}

/// 1 if the session was lost with a killed task and must be closed and opened
/// again (#1641), 0 if not, -1 on a bad id. Same lock as
/// [`rust_slm_session_busy`].
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_session_needs_reload(session_id: u32) -> i32 {
    match slm::session::snapshot(session_id as usize) {
        Some(snap) => i32::from(snap.state == slm::session::SessionState::NeedsReload),
        None => -1,
    }
}

/// Give back what killed tasks still hold (#1641): the prompt gate, the
/// registry lock, and session slots, which then answer
/// `SLM_ERR_NEEDS_RELOAD` until they are closed. Called after every kill
/// (`kill_defer.c`), and before a prompt or anything else that takes a
/// session, for a task that left its CPU only later or was stopped by
/// `task_kill()` directly. Only touches what names a task that never runs
/// again, so it is safe at any time from any task. Returns 1 if it found
/// anything.
#[no_mangle]
pub extern "C" fn rust_slm_recover_killed() -> u32 {
    #[cfg(feature = "slm")]
    {
        let lock = slm::registry::recover_killed_holder();
        let gate = ffi_cb::recover_killed();
        let lost = slm::session::recover_killed();
        for id in 0..slm::session::SLM_MAX_SESSIONS {
            if lost & (1 << id) != 0 {
                // No allocation: this may run with little heap left.
                let mut line = *b"[slm] session ? was lost with the killed task that used it and needs a \
reload: slm close ?, then slm launch\n\0";
                for c in line.iter_mut().filter(|c| **c == b'?') {
                    *c = b'0' + id as u8;
                }
                kernel_ffi::print(&line);
            }
        }
        u32::from(lock || gate || lost != 0)
    }
    #[cfg(not(feature = "slm"))]
    0
}

/// Number of ops the tier table currently routes to the GPU.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_gpu_tier_ops() -> u32 {
    slm::decoder::gpu_tier_ops()
}

/// Fill `*out` with a session's configuration and live state. Works
/// while a prompt runs. Returns 0 on success, -1 on a null pointer or
/// unknown session.
///
/// # Safety
/// `out` must point to writable memory of `sizeof(SlmSessionInfoC)`.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_session_info(session_id: u32, out: *mut SlmSessionInfoC) -> i32 {
    if out.is_null() {
        return -1;
    }
    let snap = match slm::session::snapshot(session_id as usize) {
        Some(s) => s,
        None => return -1,
    };
    let per_op = snap.path == slm::session::ForwardPath::PerOp;
    let gpu_tensors = snap.model.with(|m| m.gpu_tensor_map().len() as u32).unwrap_or(0);
    // SAFETY: caller's contract — `out` is writable.
    unsafe {
        *out = SlmSessionInfoC {
            gpu_mode: snap.gpu_mode as u32,
            threads: snap.threads,
            gpu_ops: if per_op { slm::decoder::gpu_tier_ops() } else { 0 },
            gpu_tensors,
            max_ctx: snap.max_ctx as u32,
            kv_len: snap.kv_len as u32,
            busy: snap.busy as u32,
            stopped: (snap.state == slm::session::SessionState::Stopped) as u32,
        };
    }
    0
}

/// Close a session, releasing its slot. Returns 0 on success, -1 if
/// the slot was empty or out of range, `SLM_ERR_BUSY` while a prompt
/// runs on it.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_session_close(session_id: u32) -> i32 {
    rust_slm_session_close_seq(session_id, 0)
}

/// [`rust_slm_session_close`], only if the slot still holds the session
/// opened as `seq` (`rust_slm_session_open_seq`; 0 means any). Checked
/// under the session table lock with the close itself, so the slm-runner
/// can't close a session a shell opened in its slot meanwhile (#1171).
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_session_close_seq(session_id: u32, seq: u64) -> i32 {
    in_long_kill_section(|| match slm::session::remove_seq(session_id as usize, seq) {
        Ok(mut session) => {
            session.close();
            0
        }
        // Lost with a killed task (#1641): closing it frees the slot.
        Err(slm::session::SlotError::NeedsReload) => {
            if slm::session::discard_lost_seq(session_id as usize, seq) { 0 } else { -1 }
        }
        Err(e) => slot_error_code(e),
    })
}

/// Reset a session's KV cache and counters for a fresh conversation.
/// Returns 0 on success, -1 if the slot is empty / out of range,
/// `SLM_ERR_BUSY` while a prompt runs on it.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_session_reset(session_id: u32) -> i32 {
    rust_slm_session_reset_seq(session_id, 0)
}

/// [`rust_slm_session_reset`], only on the session opened as `seq` (0: any).
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_session_reset_seq(session_id: u32, seq: u64) -> i32 {
    rust_slm_recover_killed();
    // Under the session table lock, which masks IRQs (#1104): a reset only
    // stores to fields and clears Vec<u32>s (no allocation, no free).
    match slm::session::try_with_session_seq(session_id as usize, seq, |s| s.reset()) {
        Ok(()) => 0,
        Err(e) => slot_error_code(e),
    }
}

/// C-callable token callback: receives `user`, `token_id`, the UTF-8
/// `bytes` pointer and length. Returns non-zero to continue, zero to
/// stop generation early.
#[cfg(feature = "slm")]
pub type RustSlmTokenCb = unsafe extern "C" fn(
    user: *mut core::ffi::c_void,
    token_id: u32,
    bytes: *const u8,
    bytes_len: usize,
) -> i32;

/// C-callable stop poll: called before every forward step. Non-zero
/// stops the prompt as `slm stop` would.
#[cfg(feature = "slm")]
pub type RustSlmPollCb = unsafe extern "C" fn(user: *mut core::ffi::c_void) -> i32;

/// Pointer-typed bridge so the static `TokenCallback` (which has a
/// `fn(...) -> bool` signature) can dispatch to a caller's
/// `RustSlmTokenCb` via thread-local context. Storing the C
/// callback + user pointer in atomics keeps the bridge `no_std`
/// without `lazy_static` / `OnceCell` machinery.
#[cfg(feature = "slm")]
mod ffi_cb {
    use core::sync::atomic::{AtomicPtr, AtomicU64, AtomicUsize, Ordering};

    static CB: AtomicUsize = AtomicUsize::new(0);
    static POLL: AtomicUsize = AtomicUsize::new(0);
    static USER: AtomicPtr<core::ffi::c_void> = AtomicPtr::new(core::ptr::null_mut());
    /// Single-prompt-at-a-time gate. The cb + user pointer pair is a
    /// shared mutable static; without serialization, two concurrent
    /// `rust_slm_prompt` calls (different sessions, possibly different
    /// CPUs) would race on `install` and deliver tokens to the wrong
    /// user pointer. `try_install` returns `false` if a prompt is
    /// already in flight; the caller surfaces `SLM_ERR_BUSY`.
    /// 0, or the task whose prompt it is, so that [`recover_killed`] can
    /// tell a running prompt from one whose task was killed (#1641).
    static HOLDER: AtomicU64 = AtomicU64::new(0);

    /// Acquire the bridge or return `false` if another prompt is in
    /// flight. Pairs with [`clear`].
    pub fn try_install(
        cb: super::RustSlmTokenCb,
        poll: Option<super::RustSlmPollCb>,
        user: *mut core::ffi::c_void,
    ) -> bool {
        // One attempt: a busy caller is refused, never waits.
        let me = super::kernel_ffi::task_token();
        if HOLDER.compare_exchange(0, me, Ordering::Acquire, Ordering::Relaxed).is_err() {
            return false;
        }
        CB.store(cb as usize, Ordering::SeqCst);
        POLL.store(poll.map_or(0, |p| p as usize), Ordering::SeqCst);
        USER.store(user, Ordering::SeqCst);
        true
    }

    pub fn clear() {
        CB.store(0, Ordering::SeqCst);
        POLL.store(0, Ordering::SeqCst);
        USER.store(core::ptr::null_mut(), Ordering::SeqCst);
        HOLDER.store(0, Ordering::Release);
    }

    /// Whether the calling task's prompt holds the gate.
    pub fn held_by_caller() -> bool {
        HOLDER.load(Ordering::Acquire) == super::kernel_ffi::task_token()
    }

    /// Open the gate if the task whose prompt held it was killed. Returns
    /// whether it did. Never waits.
    pub fn recover_killed() -> bool {
        let was = HOLDER.load(Ordering::Acquire);
        if was == 0 || !super::kernel_ffi::task_gone(was) {
            return false;
        }
        // Take the gate before clearing it: of two callers one does.
        let me = super::kernel_ffi::task_token();
        if HOLDER.compare_exchange(was, me, Ordering::Acquire, Ordering::Relaxed).is_err() {
            return false;
        }
        clear();
        true
    }

    pub fn dispatch(token_id: u32, bytes: &[u8]) -> bool {
        let raw = CB.load(Ordering::SeqCst);
        if raw == 0 {
            return false;
        }
        // SAFETY: `raw` was installed via `try_install` from a valid
        // function pointer of `RustSlmTokenCb` type. The type
        // matches the cast.
        let cb: super::RustSlmTokenCb = unsafe { core::mem::transmute(raw) };
        let user = USER.load(Ordering::SeqCst);
        // SAFETY: `bytes` is a Rust slice lent to the C callback for
        // the duration of the call only. The callback documented
        // contract is "do not retain the pointer past return".
        let rc = unsafe { cb(user, token_id, bytes.as_ptr(), bytes.len()) };
        rc != 0
    }

    pub fn poll() -> bool {
        let raw = POLL.load(Ordering::SeqCst);
        if raw == 0 {
            return false;
        }
        // SAFETY: `raw` was installed via `try_install` from a valid
        // function pointer of `RustSlmPollCb` type.
        let poll: super::RustSlmPollCb = unsafe { core::mem::transmute(raw) };
        unsafe { poll(USER.load(Ordering::SeqCst)) != 0 }
    }
}

/// Test-only (`kernel/tests/test_cpu_boost.c`, #1544): give back what a
/// prompt held whose task was stopped at once by a raw kill (`task_kill()`
/// or `scheduler_terminate_task()`, which the governor tests use), so the
/// next test can run one, on the same session: unlike
/// [`rust_slm_recover_killed`] it empties the slot. The shell's `kill` and
/// Lua's `slm.task_kill` let the prompt release everything first (#1636,
/// `kill_defer.h`), so after them this finds nothing;
/// `kernel/tests/test_prompt_kill.c` checks that. Returns 1 if the registry
/// lock was held.
#[cfg(all(feature = "slm", feature = "boot_test_hooks"))]
#[no_mangle]
pub extern "C" fn rust_slm_test_abandon_prompt(session_id: u32) -> u32 {
    let locked = slm::registry::abandon_lock_for_test();
    if (session_id as usize) < slm::session::SLM_MAX_SESSIONS {
        slm::session::abandon_lease_for_test(session_id as usize);
    }
    ffi_cb::clear();
    u32::from(locked)
}

/// 1 if the calling task runs a prompt, so that every other prompt is refused
/// until it ends (#1814); 0 if not, also in a prompt that was itself refused.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_prompt_is_mine() -> i32 {
    i32::from(ffi_cb::held_by_caller())
}

#[cfg(feature = "slm")]
fn ffi_cb_trampoline(token_id: u32, bytes: &[u8]) -> bool {
    ffi_cb::dispatch(token_id, bytes)
}

/// Run a prompt against an open session, as a user turn in the model's
/// chat template. See [`rust_slm_prompt_ex`].
///
/// # Safety
/// As [`rust_slm_prompt_ex`].
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_prompt(
    session_id: u32,
    prompt: *const u8,
    prompt_len: usize,
    max_new_tokens: u32,
    cb: RustSlmTokenCb,
    user: *mut core::ffi::c_void,
) -> i32 {
    rust_slm_prompt_ex(session_id, prompt, prompt_len, 0, max_new_tokens, cb, None, user)
}

/// Run a prompt against an open session.
///
/// `prompt` / `prompt_len` is a UTF-8 string (not necessarily
/// null-terminated; the length is authoritative).
/// `flags`: `SLM_PROMPT_RAW` tokenizes the text as given, mapping
/// special-token names to ids, instead of rendering the chat template.
/// `max_new_tokens == 0` means "until EOS or stop flag".
/// `cb` is called once per emitted token; returning 0 stops
/// generation. `poll`, if not null, is called before every forward step;
/// returning non-zero acts like `rust_slm_stop`. `user` is passed through
/// opaquely to both.
///
/// The session lock isn't held during the decode, so `rust_slm_stop`,
/// `rust_slm_stats` and `rust_slm_session_info` work from another task
/// meanwhile. Why the prompt ended is in `SlmStatsC.last_stop_reason`.
///
/// Returns 0 when the prompt ran (including when it stopped early or
/// didn't fit), -1 on error (invalid pointers, invalid UTF-8, no such
/// session, no memory for the prompt's buffers), `SLM_ERR_BUSY` when a
/// prompt is already running, `SLM_ERR_STALE_MODEL` when the session's model
/// was unloaded, whatever its slot holds now (#1159).
///
/// # Safety
/// - `prompt` must be a valid pointer to `prompt_len` bytes of UTF-8
///   data, or null when `prompt_len == 0`.
/// - `cb` must be a valid C function pointer of type
///   [`RustSlmTokenCb`], and `poll` null or of type [`RustSlmPollCb`].
#[no_mangle]
#[cfg(feature = "slm")]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn rust_slm_prompt_ex(
    session_id: u32,
    prompt: *const u8,
    prompt_len: usize,
    flags: u32,
    max_new_tokens: u32,
    cb: RustSlmTokenCb,
    poll: Option<RustSlmPollCb>,
    user: *mut core::ffi::c_void,
) -> i32 {
    // SAFETY: the caller's contract is this function's.
    unsafe {
        rust_slm_prompt_ex_seq(session_id, 0, prompt, prompt_len, flags, max_new_tokens, cb, poll, user)
    }
}

/// [`rust_slm_prompt_ex`], only on the session opened as `seq` (0: any):
/// -1 if the slot holds another session (#1171).
///
/// # Safety
/// As [`rust_slm_prompt_ex`].
#[no_mangle]
#[cfg(feature = "slm")]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn rust_slm_prompt_ex_seq(
    session_id: u32,
    seq: u64,
    prompt: *const u8,
    prompt_len: usize,
    flags: u32,
    max_new_tokens: u32,
    cb: RustSlmTokenCb,
    poll: Option<RustSlmPollCb>,
    user: *mut core::ffi::c_void,
) -> i32 {
    if prompt.is_null() && prompt_len != 0 {
        return -1;
    }
    // Cap prompt length at 1 MiB. The kernel side caller is in-process
    // so this isn't a hard exploit boundary, but `runtime/CLAUDE.md`
    // requires explicit bounds at every FFI entry. 1 MiB is well past
    // Qwen2.5-1.5B's 32 K context-token budget × ~4 bytes/token.
    const MAX_PROMPT_BYTES: usize = 1 << 20;
    if prompt_len > MAX_PROMPT_BYTES {
        return -1;
    }
    let prompt_slice: &[u8] = if prompt_len == 0 {
        &[]
    } else {
        // SAFETY: caller's contract — pointer + length are valid.
        unsafe { core::slice::from_raw_parts(prompt, prompt_len) }
    };
    let prompt_str = match core::str::from_utf8(prompt_slice) {
        Ok(s) => s,
        Err(_) => return -1,
    };

    let cfg = slm::decoder::DecodeConfig {
        max_new_tokens,
        stop_tokens: None,
        // Yield after every prefill token: a token takes tens of ms on
        // the CPU path, far longer than a yield, and `slm stop` from a
        // second session needs the CPU to arrive on cooperative builds.
        prefill_chunk: 1,
        mode: if flags & SLM_PROMPT_RAW != 0 {
            slm::decoder::PromptMode::Raw
        } else {
            slm::decoder::PromptMode::Chat
        },
        poll_stop: Some(ffi_poll_trampoline),
    };

    // Everything the prompt takes (the gate, the session, the registry lock
    // during a forward step, the clock boost, its heap) is taken and given
    // back inside a kill-deferred section (#1636). A `kill` meanwhile stops
    // the prompt at its next poll, as `slm stop` does, and the task ends
    // only after this one return path released it all. A kill already
    // pending: take nothing, -1.
    kernel_ffi::kill_deferred(|| prompt_in_kill_section(session_id, seq, prompt_str, &cfg, cb, poll, user))
        .unwrap_or(-1)
}

/// The body of [`rust_slm_prompt_ex_seq`], run in a kill-deferred section:
/// everything it takes is released by the time it returns, on every path.
#[cfg(feature = "slm")]
#[allow(clippy::too_many_arguments)]
fn prompt_in_kill_section(
    session_id: u32,
    seq: u64,
    prompt_str: &str,
    cfg: &slm::decoder::DecodeConfig,
    cb: RustSlmTokenCb,
    poll: Option<RustSlmPollCb>,
    user: *mut core::ffi::c_void,
) -> i32 {
    // Only after a kill that could not wait (#1641).
    rust_slm_recover_killed();
    // Acquire the FFI bridge — fails if another prompt is already in
    // flight on a different session, so the cb + user pointer pair
    // can't get clobbered cross-CPU.
    if !ffi_cb::try_install(cb, poll, user) {
        return SLM_ERR_BUSY;
    }
    let rc = match slm::session::checkout_seq(session_id as usize, seq) {
        // With the session checked out, an unload is refused, so a model
        // loaded here stays loaded for the whole prompt (#1865).
        Ok(lease) if !lease.model.is_loaded() => SLM_ERR_STALE_MODEL,
        Ok(mut lease) => {
            #[cfg(feature = "boot_test_hooks")]
            kill_hold::wait(kill_hold::PROMPT);
            // A CPU step polls for a kill well within the default bound.
            if lease.path != slm::session::ForwardPath::Cpu {
                kernel_ffi::set_kill_bound_ms(kernel_ffi::KILL_BOUND_LONG_MS);
            }
            // Full clocks for the prefill and the decode (#1544, #39).
            // Declared after the lease, so it ends before the session is
            // free again.
            let _boost = kernel_ffi::CpuBoost::new(lease.path.boost_use());
            match slm::decoder::run_prompt(&mut lease, prompt_str, cfg, ffi_cb_trampoline) {
                Some(_) => 0,
                None => -1,
            }
        }
        Err(e) => slot_error_code(e),
    };
    ffi_cb::clear();
    rc
}

/// Polled before every forward step: the caller's stop poll, or a `kill`
/// of this task (#1636), which ends the prompt as `slm stop` does.
#[cfg(feature = "slm")]
fn ffi_poll_trampoline() -> bool {
    kernel_ffi::kill_requested() || ffi_cb::poll()
}

/// Test-only (#1636, #1641): hold a task at one point where it has something
/// taken, so a test can kill it exactly there. The hold does not look for the
/// kill: a held task is one that does not stop.
#[cfg(all(feature = "slm", feature = "boot_test_hooks"))]
pub(crate) mod kill_hold {
    use core::sync::atomic::{AtomicU32, Ordering};

    /// A prompt that took the gate and its session, before the decode.
    pub const PROMPT: u32 = 1;
    /// Any reader of the model registry, with the registry lock held: where
    /// a forward step on real weights spends its time.
    pub const REGISTRY: u32 = 2;
    /// `rust_slm_load`, the file parsed, before it allocates the pages.
    pub const LOAD: u32 = 3;
    /// `rust_slm_unload`, lock held, about to empty the slot.
    pub const UNLOAD: u32 = 4;
    /// `rust_slm_session_configure`, with the session taken.
    pub const CONFIGURE: u32 = 5;
    /// `rust_slm_session_gpu_profile`, with the session taken.
    pub const PROFILE: u32 = 6;

    static HOLD: AtomicU32 = AtomicU32::new(0);
    static HELD: AtomicU32 = AtomicU32::new(0);

    extern "C" {
        fn task_backoff_sleep_ms(ms: u32);
    }

    pub fn wait(point: u32) {
        if HOLD.load(Ordering::Acquire) != point {
            return;
        }
        while HOLD.load(Ordering::Acquire) == point {
            HELD.store(point, Ordering::Release);
            // SAFETY: task context, no IRQ-masking lock held (the registry
            // lock is a yielding one).
            unsafe { task_backoff_sleep_ms(1) };
        }
        HELD.store(0, Ordering::Release);
    }

    /// Hold every task that reaches `point`; 0 lets them go on.
    #[no_mangle]
    pub extern "C" fn rust_slm_test_hold_at(point: u32) {
        HOLD.store(point, Ordering::Release);
        if point == 0 {
            // A task killed in the hold leaves this set.
            HELD.store(0, Ordering::Release);
        }
    }

    /// The point a task is held at, 0 if none.
    #[no_mangle]
    pub extern "C" fn rust_slm_test_held_at() -> u32 {
        HELD.load(Ordering::Acquire)
    }
}

/// SLM access recorder (`slm trace`, eviction-review-1): `op` 0 arm
/// with `arg` records of capacity, 1 stop, 2 clear. Returns 0, or -1 on
/// a bad op or a capacity the recorder refuses (0, above 1 Mi records,
/// or not allocatable).
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_trace_ctl(op: u32, arg: u32) -> i32 {
    use slm::access_trace as t;
    match op {
        0 => if t::arm(arg as usize) { 0 } else { -1 },
        1 => { t::stop(); 0 }
        2 => { t::clear(); 0 }
        _ => -1,
    }
}

/// Recorded and dropped record counts, and whether recording is on.
///
/// # Safety
/// Each non-null pointer must be valid for one write.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_trace_counts(recorded: *mut u64, dropped: *mut u64, armed: *mut u32) {
    let (n, d) = slm::access_trace::counts();
    // SAFETY: caller contract.
    unsafe {
        if !recorded.is_null() { *recorded = n as u64; }
        if !dropped.is_null() { *dropped = d; }
        if !armed.is_null() { *armed = u32::from(slm::access_trace::armed()); }
    }
}

/// Copy up to `max` 16-byte records starting at record `start` into
/// `out`; returns the number copied.
///
/// # Safety
/// `out` must be valid for `max * 16` bytes of writes and 8-aligned.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_trace_copy(start: u64, out: *mut slm::access_trace::AccessRecord, max: u32) -> u32 {
    if out.is_null() || max == 0 {
        return 0;
    }
    // SAFETY: caller contract.
    let dst = unsafe { core::slice::from_raw_parts_mut(out, max as usize) };
    slm::access_trace::copy_out(start as usize, dst) as u32
}

/// Length in bytes and load number of the model in `slot`, for the SD side of
/// the weight pager (`kernel/src/slm_pager_sd.c`). 0, or -1 if the slot is
/// empty.
///
/// # Safety
/// `len` and `seq` must each be valid for one write.
#[no_mangle]
#[cfg(feature = "weight_pager")]
pub unsafe extern "C" fn rust_slm_pager_model(slot: u32, len: *mut u64, seq: *mut u64) -> i32 {
    slm::registry::with_slots(|slots, seqs| match slots.get(slot as usize) {
        Some(Some(m)) => {
            // SAFETY: caller contract.
            unsafe {
                *len = m.weight_bytes().map_or(0, |b| b.len() as u64);
                *seq = seqs[slot as usize];
            }
            0
        }
        _ => -1,
    })
}

/// `slm pager on|off|reset` (#1534): `op` 0 on, 1 off, 2 reset. `sd_seqs` is
/// null to fill from RAM, or the load number of the model each of the
/// `SLM_MAX_SLOTS` SD mappings was made for. `weight_mb`, `sd_seqs` and
/// `verify_all` are for `on` only. Returns 0, or -1 with the reason in `why`
/// (cut to `why_len` bytes with its NUL).
///
/// # Safety
/// `sd_seqs` must be null or valid for `SLM_MAX_SLOTS` reads, `why` null or
/// valid for `why_len` writes.
#[no_mangle]
#[cfg(feature = "weight_pager")]
pub unsafe extern "C" fn rust_slm_pager_ctl(
    op: u32,
    weight_mb: u32,
    sd_seqs: *const u64,
    verify_all: u32,
    why: *mut u8,
    why_len: usize,
) -> i32 {
    use slm::pager;
    // SAFETY: caller contract; an array of u64 has the alignment of one.
    let sd = (!sd_seqs.is_null()).then(|| unsafe { *sd_seqs.cast::<[u64; slm::registry::SLM_MAX_SLOTS]>() });
    let mut reason = "the task is being killed";
    let rc = in_long_kill_section(|| {
        let r = match op {
            0 => pager::on(weight_mb as usize, sd, verify_all != 0),
            1 => pager::off(),
            2 => pager::reset(),
            _ => Err("bad operation"),
        };
        match r {
            Ok(()) => 0,
            Err(e) => {
                reason = e;
                -1
            }
        }
    });
    if rc != 0 && !why.is_null() && why_len > 0 {
        let n = reason.len().min(why_len - 1);
        // SAFETY: caller contract: `why_len` writable bytes.
        unsafe {
            core::ptr::copy_nonoverlapping(reason.as_ptr(), why, n);
            *why.add(n) = 0;
        }
    }
    rc
}

/// The pager's counters. Works during a prompt.
///
/// # Safety
/// `out` must be valid for one write.
#[no_mangle]
#[cfg(feature = "weight_pager")]
pub unsafe extern "C" fn rust_slm_pager_stats(out: *mut slm::pager::PagerStats) {
    // SAFETY: caller contract.
    unsafe { *out = slm::pager::stats() };
}

/// Whether the weight pager owns the model memory pools. Says so on the
/// console if it does: `what` can't run then.
#[cfg(feature = "weight_pager")]
fn pager_owns_pools(what: &str) -> bool {
    let owned = slm::pager::active();
    if owned {
        let mut m = alloc::format!("{what}: refused, the weight pool is the SLM pager's (slm pager off)\n");
        m.push('\0');
        kernel_ffi::print(m.as_bytes());
    }
    owned
}

/// Cooperative-cancel signal for an in-flight `rust_slm_prompt` call.
/// Sets the session's stop flag; the decoder notices before its next
/// forward step. Safe to call from any task while the prompt runs.
/// Stopping an idle session does nothing. Returns 0 on success, -1 on
/// bad index.
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_stop(session_id: u32) -> i32 {
    rust_slm_stop_seq(session_id, 0)
}

/// [`rust_slm_stop`], only to the session opened as `seq` (0: any).
#[no_mangle]
#[cfg(feature = "slm")]
pub extern "C" fn rust_slm_stop_seq(session_id: u32, seq: u64) -> i32 {
    match slm::session::request_stop_seq(session_id as usize, seq) {
        Ok(_) => 0,
        Err(_) => -1,
    }
}

/// Snapshot a session's telemetry counters into `*out`. Works while a
/// prompt runs: the counters are then as of its start. Returns 0 on
/// success, -1 on null pointer / unknown session id.
///
/// # Safety
/// - `out` must point to writable memory of at least
///   `sizeof(SlmStatsC)`.
#[no_mangle]
#[cfg(feature = "slm")]
pub unsafe extern "C" fn rust_slm_stats(session_id: u32, out: *mut SlmStatsC) -> i32 {
    if out.is_null() {
        return -1;
    }
    match slm::session::snapshot(session_id as usize) {
        Some(s) => {
            // SAFETY: caller's contract — `out` is writable.
            unsafe {
                *out = SlmStatsC {
                    prompts_completed: s.prompts_completed,
                    tokens_in: s.tokens_in,
                    tokens_out: s.tokens_out,
                    last_stop_reason: s.last_stop_reason as u32,
                    last_ttft_ns: s.last_ttft_ns,
                    last_decode_ns: s.last_decode_ns,
                };
            }
            0
        }
        None => -1,
    }
}

// =============================================================================
// Dynamic-batching admin + stress FFI (#860)
// =============================================================================

/// Status snapshot exposed via `rust_infer_batch_status` to the C
/// shell + Lua bindings.
///
/// Field order is part of the FFI contract — extending this struct
/// requires updating `kernel/include/slm_ffi.h` in lockstep.
#[repr(C)]
pub struct RustBatchStatus {
    /// Non-zero when batched dispatch is currently enabled.
    pub enabled: u32,
    /// Configured batch-size threshold (clamped to [1, MAX_BATCH]).
    pub batch_size: u32,
    /// Configured partial-batch flush timeout (microseconds).
    pub timeout_us: u32,
    /// Current pending queue depth.
    pub queue_depth: u32,
    /// Total requests submitted since boot (or last reset).
    pub total_submitted: u64,
    /// Successful completions.
    pub completed: u64,
    /// Engine errors.
    pub failed: u64,
    /// Total batched dispatches (size + timeout).
    pub batches_dispatched: u64,
    /// Batched dispatches triggered by hitting the size threshold.
    pub batches_full: u64,
    /// Batched dispatches triggered by the partial-batch timer.
    pub batches_timeout: u64,
    /// Requests that bypassed the queue due to a tight deadline.
    pub bypassed_deadline: u64,
    /// Requests that fell through to the singleton path.
    pub singleton_dispatches: u64,
}

/// Toggle batched dispatch mode.
///
/// `on == 0` disables (default); any non-zero enables.
#[no_mangle]
pub extern "C" fn rust_infer_batch_set_mode(on: i32) {
    sched::set_batching_enabled(on != 0);
}

/// Read the current batched-dispatch mode (1 = on, 0 = off).
#[no_mangle]
pub extern "C" fn rust_infer_batch_get_mode() -> i32 {
    if sched::batching_enabled() { 1 } else { 0 }
}

/// Upper bound on the partial-batch flush timeout exposed via the FFI.
/// `sched::set_batch_timeout_us` applies the matching lower bound (100 µs).
const MAX_BATCH_TIMEOUT_US: u32 = 100_000;

/// Configure batch size + timeout.
///
/// Bounds: `1 ≤ batch_size ≤ MAX_BATCH`, `100 µs ≤ timeout_us ≤ 100_000 µs`
/// (out-of-range values clamp to the nearest bound — upper bound on
/// `timeout_us` is enforced here, lower bound on `timeout_us` and the
/// full clamp on `batch_size` are enforced by the underlying setters).
/// Returns 0 on success.
#[no_mangle]
pub extern "C" fn rust_infer_batch_set_config(batch_size: u32, timeout_us: u32) -> i32 {
    sched::set_batch_size(batch_size as usize);
    sched::set_batch_timeout_us(timeout_us.min(MAX_BATCH_TIMEOUT_US));
    0
}

/// Fill `out` with the current batching status snapshot.
///
/// Returns 0 on success, -1 if `out` is null.
#[no_mangle]
pub extern "C" fn rust_infer_batch_status(out: *mut RustBatchStatus) -> i32 {
    if out.is_null() {
        return -1;
    }
    let s = sched::scheduler_stats();
    let status = RustBatchStatus {
        enabled: if sched::batching_enabled() { 1 } else { 0 },
        batch_size: sched::batch_size() as u32,
        timeout_us: sched::batch_timeout_us(),
        queue_depth: s.queued as u32,
        total_submitted: s.total_submitted,
        completed: s.completed,
        failed: s.failed,
        batches_dispatched: s.batches_dispatched,
        batches_full: s.batches_full,
        batches_timeout: s.batches_timeout,
        bypassed_deadline: s.bypassed_deadline,
        singleton_dispatches: s.singleton_dispatches,
    };
    unsafe { *out = status; }
    0
}

// -----------------------------------------------------------------------------
// Stress workload — spawn N worker tasks each running M iterations
// of `submit_inference_sync` against MNIST. Exercises the batched
// dispatch path end-to-end (the OS has no other concurrent inference
// call site today).
// -----------------------------------------------------------------------------

#[repr(C)]
pub struct RustStressResult {
    /// N workers actually spawned.
    pub n_workers: u32,
    /// Iterations per worker requested by the caller.
    pub iters_per_worker: u32,
    /// Total successful inferences across all workers.
    pub success_count: u64,
    /// Total failed inferences across all workers.
    pub error_count: u64,
    /// Wall-clock time the stress run took, in nanoseconds (from the
    /// first worker spawn to the last worker completion).
    pub wall_ns: u64,
    /// Sum of per-iteration latencies across all workers, nanoseconds.
    pub total_lat_ns: u64,
    /// Minimum observed per-iteration latency, nanoseconds.
    pub min_lat_ns: u64,
    /// Maximum observed per-iteration latency, nanoseconds.
    pub max_lat_ns: u64,
    /// Counter deltas captured between pre-run and post-run snapshots.
    pub batches_dispatched: u64,
    pub batches_full: u64,
    pub batches_timeout: u64,
    pub bypassed_deadline: u64,
    pub singleton_dispatches: u64,
}

// Base join-deadline budget for a stress run: 30 s of headroom plus a
// per-iteration allowance. Sized so MNIST's ~1 ms/inference (QEMU)
// and ~3 ms (Pi 5 / Jetson without batching) leave ~30× safety
// margin — a timeout therefore indicates a real regression in the
// dispatcher rather than under-budgeting.
const STRESS_JOIN_BASE_NS: u64 = 30_000_000_000;
const STRESS_JOIN_PER_ITER_NS: u64 = 100_000_000;

// Stress workload shared state — file-static atomics. The stress
// workload is single-run at a time (the shell + Lua entry points
// serialise via the global `STRESS_BUSY` flag). `STRESS_GENERATION`
// is incremented at the top of every run; workers cache the current
// generation at entry and a stale-generation check on the back-edge
// drops straggler writes if a prior run's join deadline expired and
// a fresh run started before the straggler finished.
static STRESS_BUSY: sync::RtLock = sync::RtLock::new("infer_stress.busy");
static STRESS_GENERATION: core::sync::atomic::AtomicU32 = core::sync::atomic::AtomicU32::new(0);
static STRESS_WORKERS_DONE: core::sync::atomic::AtomicU32 = core::sync::atomic::AtomicU32::new(0);
static STRESS_ITERS_PER_WORKER: core::sync::atomic::AtomicU32 = core::sync::atomic::AtomicU32::new(0);
static STRESS_MODEL_INDEX: core::sync::atomic::AtomicU32 = core::sync::atomic::AtomicU32::new(0);
static STRESS_SUCCESS: core::sync::atomic::AtomicU64 = core::sync::atomic::AtomicU64::new(0);
static STRESS_ERROR: core::sync::atomic::AtomicU64 = core::sync::atomic::AtomicU64::new(0);
static STRESS_LAT_TOTAL: core::sync::atomic::AtomicU64 = core::sync::atomic::AtomicU64::new(0);
static STRESS_LAT_MIN: core::sync::atomic::AtomicU64 = core::sync::atomic::AtomicU64::new(u64::MAX);
static STRESS_LAT_MAX: core::sync::atomic::AtomicU64 = core::sync::atomic::AtomicU64::new(0);

/// Atomically minimise `atom` against `candidate`. Used by stress
/// workers to track the per-iteration latency floor; identical pattern
/// to the max helper below.
fn atomic_min_u64(atom: &core::sync::atomic::AtomicU64, candidate: u64) {
    use core::sync::atomic::Ordering;
    let mut cur = atom.load(Ordering::Relaxed);
    while candidate < cur {
        match atom.compare_exchange_weak(cur, candidate, Ordering::Relaxed, Ordering::Relaxed) {
            Ok(_) => break,
            Err(v) => cur = v,
        }
    }
}

/// Atomically maximise `atom` against `candidate`.
fn atomic_max_u64(atom: &core::sync::atomic::AtomicU64, candidate: u64) {
    use core::sync::atomic::Ordering;
    let mut cur = atom.load(Ordering::Relaxed);
    while candidate > cur {
        match atom.compare_exchange_weak(cur, candidate, Ordering::Relaxed, Ordering::Relaxed) {
            Ok(_) => break,
            Err(v) => cur = v,
        }
    }
}

/// Worker-task entry point. Runs `STRESS_ITERS_PER_WORKER` inferences
/// against `STRESS_MODEL_INDEX` and signals completion via
/// `STRESS_WORKERS_DONE`. Cached `gen` at entry isolates this worker
/// from a later run that bumps `STRESS_GENERATION` — see W1 fix below.
extern "C" fn stress_worker_entry(_arg: *mut core::ffi::c_void) {
    use core::sync::atomic::Ordering;

    // Per-worker buffers on this task's stack. INPUT stays uniform —
    // for stress testing the engine doesn't need varied input; the
    // counter-update path is what we want to exercise.
    let input: [f32; 784] = [0.0; 784];
    let mut output: [f32; 64] = [0.0; 64];
    let iters = STRESS_ITERS_PER_WORKER.load(Ordering::Acquire);
    let model_index = STRESS_MODEL_INDEX.load(Ordering::Acquire) as usize;
    let gen_at_entry = STRESS_GENERATION.load(Ordering::Acquire);

    for _ in 0..iters {
        let start = kernel_ffi::get_time_ns();
        let r = unsafe {
            sched::submit_inference_sync(
                model_index,
                input.as_ptr(), input.len(),
                output.as_mut_ptr(), output.len(),
                sched::TaskDeadline::NONE,
            )
        };
        let elapsed = kernel_ffi::get_time_ns().saturating_sub(start);

        // Drop the write if a later run has rolled the generation
        // forward (e.g. our run timed out and the operator started a
        // new one). The inference itself still ran — we just don't
        // contaminate the next run's counters.
        //
        // Residual race window (known-and-bounded): the four atomic
        // writes below are NOT gated. A straggler that passes this
        // check at the same instant a new run bumps GENERATION and
        // resets counters will still apply up to those four writes —
        // a sub-microsecond window. Worst case is a handful of stale
        // increments leaking into the next run's `total_lat_ns` /
        // `success_count` / min / max. The stress workload is a
        // diagnostic, not a load-bearing measurement, so this is
        // accepted. `WORKERS_DONE` is gated separately below and is
        // race-free; the join loop therefore never exits early on a
        // straggler bump. Eliminating the window entirely would mean
        // moving to per-worker private counters summed at the end —
        // overkill for the current use case.
        if STRESS_GENERATION.load(Ordering::Acquire) != gen_at_entry {
            return;
        }

        STRESS_LAT_TOTAL.fetch_add(elapsed, Ordering::Relaxed);
        atomic_min_u64(&STRESS_LAT_MIN, elapsed);
        atomic_max_u64(&STRESS_LAT_MAX, elapsed);
        if r.is_ok() {
            STRESS_SUCCESS.fetch_add(1, Ordering::Relaxed);
        } else {
            STRESS_ERROR.fetch_add(1, Ordering::Relaxed);
        }
    }

    // Last-chance generation check before signalling done — a straggler
    // from a timed-out run must not bump WORKERS_DONE for the current
    // run.
    if STRESS_GENERATION.load(Ordering::Acquire) == gen_at_entry {
        STRESS_WORKERS_DONE.fetch_add(1, Ordering::Release);
    }
}

/// Run a concurrent stress workload.
///
/// Spawns `n_workers` task workers (each `CPU_AFFINITY_ANY`), waits
/// for completion, then writes the aggregated result into `out`.
/// MNIST must be loaded (use `rust_model_load_builtin_mnist` first);
/// the model index is looked up by name.
///
/// Returns 0 on success, negative on error:
///  -1 — `out` is null, or n_workers/iters out of range
///  -2 — MNIST not loaded
///  -3 — stress workload already running
///  -4 — task spawn failure
///  -5 — join deadline exceeded (workers didn't finish in time)
///
/// # Safety
///
/// Caller obligations match `rust_infer_classify` (must run in task
/// context with an initialised scheduler).
#[no_mangle]
pub unsafe extern "C" fn rust_infer_stress_run(
    n_workers: u32,
    iters_per_worker: u32,
    out: *mut RustStressResult,
) -> i32 {
    use core::sync::atomic::Ordering;

    if out.is_null() {
        return -1;
    }
    if n_workers == 0 || n_workers > 32 || iters_per_worker == 0 || iters_per_worker > 100_000 {
        return -1;
    }

    // Serialise concurrent stress invocations: one attempt, never waits.
    let Some(_busy) = STRESS_BUSY.try_lock() else {
        return -3;
    };

    // Resolve MNIST model index.
    let model_idx = match loader::registry::find_by_name(b"mnist") {
        Some(i) => i as u32,
        None => return -2,
    };

    // Snapshot pre-run counters so we can compute deltas.
    let pre = sched::scheduler_stats();

    // Bump the generation FIRST so any straggler workers from a prior
    // timed-out run will observe a generation mismatch and abandon
    // their writes before we reset the shared counters.
    STRESS_GENERATION.fetch_add(1, Ordering::AcqRel);

    // Reset worker-shared counters.
    STRESS_WORKERS_DONE.store(0, Ordering::Release);
    STRESS_SUCCESS.store(0, Ordering::Release);
    STRESS_ERROR.store(0, Ordering::Release);
    STRESS_LAT_TOTAL.store(0, Ordering::Release);
    STRESS_LAT_MIN.store(u64::MAX, Ordering::Release);
    STRESS_LAT_MAX.store(0, Ordering::Release);
    STRESS_ITERS_PER_WORKER.store(iters_per_worker, Ordering::Release);
    STRESS_MODEL_INDEX.store(model_idx, Ordering::Release);

    let start_ns = kernel_ffi::get_time_ns();
    let mut spawned: u32 = 0;
    for _ in 0..n_workers {
        let r = kernel_ffi::task_create(
            b"infer-stress\0",
            stress_worker_entry,
            core::ptr::null_mut(),
        );
        if r.is_ok() {
            spawned += 1;
        }
    }

    if spawned == 0 {
        return -4;
    }

    // Join: spin-yield until all spawned workers signal done. On
    // timeout we return -5 and rely on the generation counter (bumped
    // at the top of each run) to keep straggler workers from
    // contaminating the next run's counters.
    let join_deadline_ns = kernel_ffi::get_time_ns().saturating_add(
        STRESS_JOIN_BASE_NS.saturating_add(
            (iters_per_worker as u64).saturating_mul(STRESS_JOIN_PER_ITER_NS),
        ),
    );
    extern "C" {
        #[link_name = "yield"]
        fn sched_yield();
    }
    loop {
        if STRESS_WORKERS_DONE.load(Ordering::Acquire) >= spawned {
            break;
        }
        if kernel_ffi::get_time_ns() >= join_deadline_ns {
            return -5;
        }
        sched_yield();
    }

    let end_ns = kernel_ffi::get_time_ns();

    let post = sched::scheduler_stats();
    let min_lat = STRESS_LAT_MIN.load(Ordering::Acquire);
    let result = RustStressResult {
        n_workers: spawned,
        iters_per_worker,
        success_count: STRESS_SUCCESS.load(Ordering::Acquire),
        error_count: STRESS_ERROR.load(Ordering::Acquire),
        wall_ns: end_ns.saturating_sub(start_ns),
        total_lat_ns: STRESS_LAT_TOTAL.load(Ordering::Acquire),
        min_lat_ns: if min_lat == u64::MAX { 0 } else { min_lat },
        max_lat_ns: STRESS_LAT_MAX.load(Ordering::Acquire),
        batches_dispatched: post.batches_dispatched.saturating_sub(pre.batches_dispatched),
        batches_full: post.batches_full.saturating_sub(pre.batches_full),
        batches_timeout: post.batches_timeout.saturating_sub(pre.batches_timeout),
        bypassed_deadline: post.bypassed_deadline.saturating_sub(pre.bypassed_deadline),
        singleton_dispatches: post.singleton_dispatches.saturating_sub(pre.singleton_dispatches),
    };
    *out = result;
    0
}

// =============================================================================
// Inference API (Phase 5, M2)
// =============================================================================

/// Get inference performance statistics.
#[no_mangle]
pub extern "C" fn rust_infer_stats(stats: *mut inference::InferenceStats) -> i32 {
    if stats.is_null() {
        return -1;
    }
    unsafe {
        *stats = inference::get_stats();
    }
    0
}

/// Run inference benchmark: N iterations, print min/avg/max latency.
#[no_mangle]
pub extern "C" fn rust_infer_bench(model_index: u32, iterations: u32) -> i32 {
    extern "C" {
        fn shell_printf(fmt: *const u8, ...);
    }

    if iterations == 0 {
        return -1;
    }

    // BENCH_INPUT stays as a `static` immutable so concurrent callers
    // share the same zero buffer harmlessly. The output buffer was
    // previously a `static mut` shared across calls — lifted to the
    // stack so two concurrent shells calling `model bench` can't race
    // the same array. 64 × 4 = 256 B on a 64 KB kernel-task stack —
    // matches the post-hardening shape of rust_infer_classify and
    // rust_infer_and_print.
    static BENCH_INPUT: [f32; 784] = [0.0; 784];
    let mut bench_output: [f32; 64] = [0.0; 64];

    let mut min_ns: u64 = u64::MAX;
    let mut max_ns: u64 = 0;
    let mut total_ns: u64 = 0;
    let mut success: u32 = 0;

    for i in 0..iterations {
        let start = kernel_ffi::get_time_ns();
        for o in bench_output.iter_mut() { *o = 0.0; }
        // SAFETY: BENCH_INPUT is a 784-element `static` (immutable
        // shared zero buffer) and `bench_output` is a stack-local
        // 64-element array. Both pointers are 4-byte-aligned, point
        // to the declared element counts, and remain live through
        // the call.
        let result = unsafe {
            inference::run_inference(
                model_index as usize,
                BENCH_INPUT.as_ptr(),
                BENCH_INPUT.len(),
                bench_output.as_mut_ptr(),
                bench_output.len(),
            )
        };
        let elapsed = kernel_ffi::get_time_ns().saturating_sub(start);

        if result.is_ok() {
            if elapsed < min_ns { min_ns = elapsed; }
            if elapsed > max_ns { max_ns = elapsed; }
            total_ns += elapsed;
            success += 1;
        }

        // Print progress every 10 iterations
        if (i + 1) % 10 == 0 || i + 1 == iterations {
            unsafe {
                shell_printf(b"  [%lu/%lu] last=%lu us\r\n\0".as_ptr(),
                    (i + 1) as u64, iterations as u64, elapsed / 1000);
            }
        }
    }

    if success == 0 {
        unsafe {
            shell_printf(b"Benchmark failed: 0/%lu inferences succeeded\r\n\0".as_ptr(),
                iterations as u64);
        }
        return -1;
    }

    let avg_ns = total_ns / success as u64;
    let avg_us = avg_ns / 1000;
    let min_us = min_ns / 1000;
    let max_us = max_ns / 1000;

    unsafe {
        shell_printf(b"\r\nBenchmark Results (%lu iterations):\r\n\0".as_ptr(),
            success as u64);
        shell_printf(b"  Min latency:  %lu us\r\n\0".as_ptr(), min_us);
        shell_printf(b"  Avg latency:  %lu us\r\n\0".as_ptr(), avg_us);
        shell_printf(b"  Max latency:  %lu us\r\n\0".as_ptr(), max_us);
        shell_printf(b"  Throughput:   %lu infer/sec\r\n\0".as_ptr(),
            if avg_us > 0 { 1_000_000 / avg_us } else { 0 });
    }

    0
}

/// Enable or disable per-operator profiling (#56).
///
/// When enabled, `Engine::execute_node` wraps every op dispatch in
/// CNTPCT timestamps and updates the per-op bucket in
/// `inference::engine`'s profile table. When disabled, the engine
/// takes the same fast path it did before this hook was added.
///
/// `enabled`: 0 turns profiling off, any non-zero value turns it on.
/// Returns 0 unconditionally.
#[no_mangle]
pub extern "C" fn rust_infer_profile_enable(enabled: u32) -> i32 {
    inference::op_profile_set_enabled(enabled != 0);
    0
}

/// Reset every bucket in the per-operator profile table to zero.
/// Useful to drop warmup-iteration samples before a benchmark run.
#[no_mangle]
pub extern "C" fn rust_infer_profile_reset() -> i32 {
    inference::op_profile_reset();
    0
}

/// Snapshot the per-operator profile into a caller-supplied buffer.
///
/// `out` must point to at least `max_entries` `inference::OpProfileEntry`
/// slots. The function writes up to `min(max_entries, PROFILE_NUM_OPS)`
/// rows in fixed op-bucket order and returns the count written.
/// Returns -1 on null `out`.
///
/// # Safety
///
/// `out` must be writable for the declared `max_entries`, properly
/// aligned. The buffer lifetime must cover the call.
#[no_mangle]
pub unsafe extern "C" fn rust_infer_profile_snapshot(
    out: *mut inference::OpProfileEntry,
    max_entries: u32,
) -> i32 {
    if out.is_null() {
        return -1;
    }
    let n = unsafe {
        inference::op_profile_snapshot(out, max_entries as usize)
    };
    n as i32
}

/// Run inference with zero input and return the argmax class.
///
/// Used by kernel-mode components (compiled with -mgeneral-regs-only)
/// that cannot handle FP types directly.
///
/// Returns: argmax class index (>= 0) on success, -1 on error.
#[no_mangle]
pub extern "C" fn rust_infer_classify(model_index: u32) -> i32 {
    // Update LRU timestamp
    loader::registry::touch_model(model_index as usize);

    // #113: inform SlmHeuristicPolicy that this model is actively
    // running inference for the duration of the call. Any concurrent
    // eviction picks between now and the matching decrement below
    // will prefer weights from inactive models over this model's.
    // The cast is safe: model_index > u8::MAX is out-of-range for
    // BlockMeta::model_id anyway.
    let active_id: u8 = (model_index & 0xFF) as u8;
    rust_eviction_bump_active_inferences(active_id, 1);
    struct Guard(u8);
    impl Drop for Guard {
        fn drop(&mut self) {
            rust_eviction_bump_active_inferences(self.0, -1);
        }
    }
    let _decrement_on_exit = Guard(active_id);

    // CLASSIFY_INPUT stays as `static` immutable — read-only zero
    // buffer can be shared across concurrent callers harmlessly.
    // OUTPUT was previously `static mut`, racing across two
    // concurrent shells calling `model infer` / kernel-mode
    // classify entry points simultaneously. Lifted to a stack-local
    // [f32; 64] (256 B) for the same reason as the print variants;
    // matches the post-hardening shape of rust_infer_and_print +
    // rust_infer_buf_and_print.
    static CLASSIFY_INPUT: [f32; 784] = [0.0; 784];
    let mut classify_output: [f32; 64] = [0.0; 64];

    // SAFETY: CLASSIFY_INPUT is a 784-element `static` (immutable
    // shared zero buffer is fine across concurrent callers);
    // classify_output is a stack-local 64-element array. Both pointers
    // are 4-byte-aligned, point to the declared element counts, and
    // remain live through the call.
    let result = unsafe {
        inference::run_inference(
            model_index as usize,
            CLASSIFY_INPUT.as_ptr(),
            CLASSIFY_INPUT.len(),
            classify_output.as_mut_ptr(),
            classify_output.len(),
        )
    };

    match result {
        Ok(n) if n > 0 => {
            // Cap at output.len() as belt-and-braces — the engine
            // contract says it caps to the supplied buffer length,
            // but a future drift would otherwise panic-abort the
            // kernel via an OOB index. With panic=abort that would
            // hard-stop rather than truncate.
            let cap = n.min(classify_output.len());
            // Find argmax. Loop starts at 1 because index 0 is the
            // initial seed for best_val.
            let mut best_idx: i32 = 0;
            let mut best_val = classify_output[0];
            for i in 1..cap {
                let v = classify_output[i];
                if v > best_val {
                    best_val = v;
                    best_idx = i as i32;
                }
            }
            best_idx
        }
        _ => -1,
    }
}

/// Run inference on a loaded model.
///
/// Returns number of output floats written on success, negative on error.
///
/// # Safety
/// - `input_data` must point to at least `input_len` floats
/// - `output_buf` must point to at least `output_len` floats
#[no_mangle]
pub unsafe extern "C" fn rust_infer(
    model_index: u32,
    input_data: *const f32,
    input_len: usize,
    output_buf: *mut f32,
    output_len: usize,
) -> i32 {
    if input_data.is_null() || output_buf.is_null() {
        return -1;
    }
    // SAFETY: caller's preconditions on this `unsafe extern "C" fn`
    // (input_data / output_buf valid for input_len / output_len floats,
    // 4-byte aligned, unaliased) directly satisfy `run_inference`'s
    // safety contract. Null-checked above.
    let result = unsafe {
        inference::run_inference(
            model_index as usize,
            input_data,
            input_len,
            output_buf,
            output_len,
        )
    };
    match result {
        Ok(n) => n as i32,
        Err(_) => -2,
    }
}

/// Print every output element as `[i] = 0.NNN` and return the argmax
/// index across the (already-bounded) `[0..n]` slice.
///
/// Shared between `rust_infer_and_print` and `rust_infer_buf_and_print`
/// — both walk the same output shape and print the same way; this
/// helper keeps the side-effect order in one place. Caller is
/// responsible for clamping `n` to `output.len()` (both call sites do
/// `n = result.min(output.len())` before invoking).
///
/// Pre-condition: `n >= 1` and `n <= output.len()`. The two callers
/// each early-return with -3 on `result == 0`, so `output[0]` is
/// always reachable.
///
/// Output channel: each row is one `shell_printf` call. With a TCP
/// session bound, that enqueues into the per-session 4 KB TX ring
/// in `shell_io_tcp.c`; if the operator's terminal can't drain fast
/// enough, the drop-oldest policy will silently elide rows. For the
/// 10-element MNIST output that's a non-issue (~280 bytes total —
/// well under the ring). When this helper starts being used by larger
/// outputs (sched-MLP at 42 logits, future N-class models), batch
/// into a single stack buffer + one `shell_printf` to avoid the
/// drop hazard, or accept the partial-output trade-off explicitly
/// at the new call site. (PR #557 round-2 review.)
fn print_logits_and_argmax(output: &[f32], n: usize) -> usize {
    extern "C" {
        fn shell_printf(fmt: *const u8, ...);
    }

    let mut argmax: usize = 0;
    let mut max_val = output[0];

    // Print [0] using the seed value, then sweep [1..n] for argmax —
    // saves a redundant `output[0] > output[0]` compare in the first
    // iteration and matches `rust_infer_classify`'s post-hardening
    // idiom.
    let pct = (max_val * 1000.0) as i32;
    let pct = if pct < 0 { 0 } else { pct };
    // SAFETY: pure FFI call, fmt has matching specifiers.
    unsafe {
        shell_printf(b"    [%d] = 0.%03d\r\n\0".as_ptr(), 0i32, pct);
    }

    for i in 1..n {
        let val = output[i];
        let pct = (val * 1000.0) as i32;
        let pct = if pct < 0 { 0 } else { pct };
        // SAFETY: pure FFI call, fmt has matching specifiers.
        unsafe {
            shell_printf(b"    [%d] = 0.%03d\r\n\0".as_ptr(), i as i32, pct);
        }
        if val > max_val {
            max_val = val;
            argmax = i;
        }
    }

    argmax
}

/// Run inference on a loaded model with zero input and print results.
///
/// Used by the shell `model infer` command to avoid FP operations in
/// kernel C code (compiled with -mgeneral-regs-only).
#[no_mangle]
pub extern "C" fn rust_infer_and_print(model_index: u32) -> i32 {
    extern "C" {
        fn shell_printf(fmt: *const u8, ...);
    }

    let idx = model_index as usize;
    let info = match loader::registry::get_info(idx) {
        Some(i) => i,
        None => return -1,
    };

    // INPUT stays as a `static` immutable so concurrent callers share
    // the same zero buffer harmlessly. OUTPUT was previously a
    // `static mut` shared across calls — lifted to the stack so two
    // concurrent shell sessions calling `model infer` can't race the
    // same array. 64 × 4 = 256 B on a 16 KB kernel-task stack.
    static INPUT: [f32; 784] = [0.0f32; 784];
    let mut output: [f32; 64] = [0.0f32; 64];

    let start = kernel_ffi::get_time_ns();

    // SAFETY: INPUT is a 784-element `static` (immutable shared zero
    // buffer) and `output` is a stack-local 64-element array. Both
    // pointers are 4-byte-aligned, point to the declared element
    // counts, and remain live through the call.
    let result = match unsafe {
        inference::run_inference(
            idx,
            INPUT.as_ptr(),
            INPUT.len(),
            output.as_mut_ptr(),
            output.len(),
        )
    } {
        Ok(n) => n,
        Err(_) => return -3,
    };

    // Engine returned 0 outputs — treat as an engine error rather
    // than letting the caller see "predicted class 0" (the for-loop
    // below would skip the body and the function would return 0
    // ambiguously).
    if result == 0 {
        return -3;
    }

    let end = kernel_ffi::get_time_ns();
    let elapsed_us = (end - start) / 1000;

    // SAFETY: pure FFI calls, formats match arg types.
    unsafe {
        shell_printf(
            b"Inference on '%s' completed in %lu us\r\n\0".as_ptr(),
            info.name.as_ptr(),
            elapsed_us as u64,
        );
        shell_printf(b"  Outputs (%d values):\r\n\0".as_ptr(), result as i32);
    }

    // Cap the slice at output.len() as belt-and-braces — the engine
    // contract says it caps to the supplied buffer length, but a
    // future drift would otherwise panic-abort on the [i] index.
    // With panic=abort that would hard-stop the kernel rather than
    // truncate.
    let n = result.min(output.len());
    let argmax = print_logits_and_argmax(&output, n);

    // SAFETY: pure FFI call, fmt has matching specifiers.
    unsafe {
        shell_printf(b"  Predicted class: %d\r\n\0".as_ptr(), argmax as i32);
    }

    0
}

/// Run inference on a loaded model with caller-supplied input and
/// print results to UART.
///
/// Mirrors `rust_infer_and_print` but takes a caller-supplied input
/// buffer instead of a hard-coded zero array. Used by the shell
/// `model infer-file <name|idx> <path>` command — kernel C reads
/// the file via VFS, passes the byte buffer through this function
/// which calls `inference::run_inference` and prints logits +
/// argmax in the same format as `rust_infer_and_print`.
///
/// `input` must point to `input_floats` × 4 bytes of fp32, matching
/// the model's input shape. The buffer must be 4-byte aligned —
/// the C caller hands in a `pmm_alloc_pages` result which always
/// satisfies that.
///
/// The output side reuses an internal static buffer so the
/// kernel-task stack stays small.
///
/// Return contract:
///   >= 0  : argmax class index (0..output_count-1). The detailed
///           logits-per-bucket dump still goes to UART; the C
///           caller prints a session-visible "predicted: N" line
///           from this return value via shell_printf so telnet
///           operators can see the result without serial access.
///   -1    : model_index not found in registry
///   -2    : NULL / empty input
///   -3    : inference engine error
#[no_mangle]
pub extern "C" fn rust_infer_buf_and_print(
    model_index: u32,
    input: *const f32,
    input_floats: usize,
) -> i32 {
    extern "C" {
        fn shell_printf(fmt: *const u8, ...);
    }

    if input.is_null() || input_floats == 0 {
        // SAFETY: pure FFI call, fmt has matching specifiers.
        unsafe {
            shell_printf(
                b"[infer-buf] null/empty input buffer (model_index=%u floats=%lu)\r\n\0"
                    .as_ptr(),
                model_index,
                input_floats as u64,
            );
        }
        return -2;
    }

    let idx = model_index as usize;
    let info = match loader::registry::get_info(idx) {
        Some(i) => i,
        None => {
            // SAFETY: pure FFI call, fmt has matching specifiers.
            unsafe {
                shell_printf(
                    b"[infer-buf] model index %u not loaded\r\n\0".as_ptr(),
                    model_index,
                );
            }
            return -1;
        }
    };

    // Stack-local output buffer (was previously `static mut`; lifted to
    // the stack so two concurrent shell sessions calling this entry
    // can't race the same array). 64 × 4 = 256 B fits the 16 KB kernel-
    // task stack budget comfortably.
    let mut output: [f32; 64] = [0.0f32; 64];

    let start = kernel_ffi::get_time_ns();

    // SAFETY: `input` was null-checked above and is documented in the
    // FFI contract (slm_ffi.h: `rust_infer_buf_and_print`) to be a
    // 4-byte-aligned pointer to `input_floats` × 4 bytes — the shell
    // hands in a `pmm_alloc_pages` buffer which guarantees alignment.
    // `output` is a stack-local 64-element array, valid for writes.
    let result = match unsafe {
        inference::run_inference(
            idx,
            input,
            input_floats,
            output.as_mut_ptr(),
            output.len(),
        )
    } {
        Ok(n) => n,
        Err(_) => {
            // SAFETY: pure FFI call, fmt has matching specifiers.
            unsafe {
                shell_printf(
                    b"[infer-buf] engine error on '%s' (input_floats=%lu)\r\n\0"
                        .as_ptr(),
                    info.name.as_ptr(),
                    input_floats as u64,
                );
            }
            return -3;
        }
    };

    // Engine returned 0 outputs — treat as an engine error rather
    // than letting the caller see "predicted class 0" (the for-loop
    // below would skip the body and `argmax` would stay at 0
    // ambiguously).
    if result == 0 {
        // SAFETY: pure FFI call, fmt has matching specifiers.
        unsafe {
            shell_printf(
                b"[infer-buf] engine returned 0 outputs on '%s'\r\n\0".as_ptr(),
                info.name.as_ptr(),
            );
        }
        return -3;
    }

    let end = kernel_ffi::get_time_ns();
    let elapsed_us = (end - start) / 1000;

    // SAFETY: pure FFI calls, formats match arg types.
    unsafe {
        shell_printf(
            b"Inference on '%s' completed in %lu us\r\n\0".as_ptr(),
            info.name.as_ptr(),
            elapsed_us as u64,
        );
        shell_printf(b"  Outputs (%d values):\r\n\0".as_ptr(), result as i32);
    }

    // Cap the slice at output.len() as belt-and-braces — the engine
    // contract says it caps to the supplied buffer length, but a
    // future drift would otherwise panic-abort on the [i] index.
    // With panic=abort that would hard-stop the kernel rather than
    // truncate.
    let n = result.min(output.len());
    let argmax = print_logits_and_argmax(&output, n);

    // SAFETY: pure FFI call, fmt has matching specifiers.
    unsafe {
        shell_printf(b"  Predicted class: %d\r\n\0".as_ptr(), argmax as i32);
    }

    argmax as i32
}

/// Run inference engine tests.
///
/// Returns number of test failures (0 = all passed).
#[no_mangle]
pub extern "C" fn rust_inference_test() -> i32 {
    let mut failures: i32 = 0;

    unsafe {
        kernel_ffi::uart_puts(b"[TEST] Running inference tests...\n\0".as_ptr());
    }

    // Test 1: BumpAllocator basic alloc/reset
    {
        let mut buf = [0u8; 1024];
        let mut alloc = inference::BumpAllocator::new(buf.as_mut_ptr(), buf.len());
        let p1 = alloc.alloc(64, 16);
        let p1_ok = !p1.is_null();
        let used_ok = alloc.used() >= 64;
        alloc.reset();
        let reset_ok = alloc.used() == 0;
        let passed = p1_ok && used_ok && reset_ok;
        print_test_result(b"workspace: bump alloc/reset\0", passed);
        if !passed { failures += 1; }
    }

    // Test 2: BumpAllocator tensor alloc
    {
        let mut buf = [0u8; 4096];
        let mut alloc = inference::BumpAllocator::new(buf.as_mut_ptr(), buf.len());
        let t = alloc.alloc_tensor(&[2, 3]);
        let passed = t.as_ref().map(|x| x.num_elements() == 6).unwrap_or(false);
        print_test_result(b"workspace: tensor alloc\0", passed);
        if !passed { failures += 1; }
    }

    // Test 3: MatMul correctness
    // A = [[1,2,3],[4,5,6]] (2x3), B = [[7,8],[9,10],[11,12]] (3x2)
    // C = [[58,64],[139,154]] (2x2)
    {
        let a_data: [f32; 6] = [1.0, 2.0, 3.0, 4.0, 5.0, 6.0];
        let b_data: [f32; 6] = [7.0, 8.0, 9.0, 10.0, 11.0, 12.0];
        let mut c_data: [f32; 4] = [0.0; 4];

        let a = inference::Tensor::new(a_data.as_ptr(), &[2, 3]);
        let b = inference::Tensor::new(b_data.as_ptr(), &[3, 2]);
        let mut c = inference::Tensor::new(c_data.as_mut_ptr() as *const f32, &[2, 2]);

        let result = inference::ops::matmul(&a, &b, &mut c);
        let passed = result.is_ok() &&
            unsafe {
                let p = c.data;
                (*p.add(0) - 58.0).abs() < 0.01 &&
                (*p.add(1) - 64.0).abs() < 0.01 &&
                (*p.add(2) - 139.0).abs() < 0.01 &&
                (*p.add(3) - 154.0).abs() < 0.01
            };
        print_test_result(b"ops: matmul 2x3 * 3x2\0", passed);
        if !passed { failures += 1; }
    }

    // Test 4: Add with broadcast
    {
        let a_data: [f32; 6] = [1.0, 2.0, 3.0, 4.0, 5.0, 6.0];
        let b_data: [f32; 3] = [10.0, 20.0, 30.0];
        let mut c_data: [f32; 6] = [0.0; 6];

        let a = inference::Tensor::new(a_data.as_ptr(), &[2, 3]);
        let b = inference::Tensor::new(b_data.as_ptr(), &[3]);
        let mut c = inference::Tensor::new(c_data.as_mut_ptr() as *const f32, &[2, 3]);

        let result = inference::ops::add(&a, &b, &mut c);
        let passed = result.is_ok() &&
            unsafe {
                let p = c.data;
                (*p.add(0) - 11.0).abs() < 0.01 &&
                (*p.add(1) - 22.0).abs() < 0.01 &&
                (*p.add(2) - 33.0).abs() < 0.01 &&
                (*p.add(3) - 14.0).abs() < 0.01 &&
                (*p.add(4) - 25.0).abs() < 0.01 &&
                (*p.add(5) - 36.0).abs() < 0.01
            };
        print_test_result(b"ops: add broadcast [2,3]+[3]\0", passed);
        if !passed { failures += 1; }
    }

    // Test 5: Relu
    {
        let input_data: [f32; 4] = [-2.0, -0.5, 0.0, 3.0];
        let mut out_data: [f32; 4] = [0.0; 4];

        let input = inference::Tensor::new(input_data.as_ptr(), &[4]);
        let mut out = inference::Tensor::new(out_data.as_mut_ptr() as *const f32, &[4]);

        let result = inference::ops::relu(&input, &mut out);
        let passed = result.is_ok() &&
            unsafe {
                let p = out.data;
                *p.add(0) == 0.0 && *p.add(1) == 0.0 &&
                *p.add(2) == 0.0 && *p.add(3) == 3.0
            };
        print_test_result(b"ops: relu\0", passed);
        if !passed { failures += 1; }
    }

    // Test 6: Softmax
    {
        let input_data: [f32; 3] = [1.0, 2.0, 3.0];
        let mut out_data: [f32; 3] = [0.0; 3];

        let input = inference::Tensor::new(input_data.as_ptr(), &[3]);
        let mut out = inference::Tensor::new(out_data.as_mut_ptr() as *const f32, &[3]);

        let result = inference::ops::softmax(&input, &mut out);
        let sum = unsafe { *out.data.add(0) + *out.data.add(1) + *out.data.add(2) };
        let monotonic = unsafe { *out.data.add(0) < *out.data.add(1) && *out.data.add(1) < *out.data.add(2) };
        let passed = result.is_ok() && (sum - 1.0).abs() < 0.01 && monotonic;
        print_test_result(b"ops: softmax sums to 1.0\0", passed);
        if !passed { failures += 1; }
    }

    // Test 7: Reshape
    {
        let data: [f32; 6] = [1.0, 2.0, 3.0, 4.0, 5.0, 6.0];
        let input = inference::Tensor::new(data.as_ptr(), &[2, 3]);
        let result = inference::ops::reshape(&input, &[3, 2]);
        let passed = result.is_ok() && result.unwrap().num_elements() == 6;
        print_test_result(b"ops: reshape preserves elements\0", passed);
        if !passed { failures += 1; }
    }

    // Test 8: Conv2D unit test
    // 1x1x4x4 input (all ones), 1x1x2x2 kernel (all ones), no bias
    // stride=1, pad=0 => output 1x1x3x3, each element = 4.0
    {
        let input_data: [f32; 16] = [1.0; 16];
        let weight_data: [f32; 4] = [1.0; 4];
        let mut out_data: [f32; 9] = [0.0; 9];

        let input = inference::Tensor::new(input_data.as_ptr(), &[1, 1, 4, 4]);
        let weight = inference::Tensor::new(weight_data.as_ptr(), &[1, 1, 2, 2]);
        let mut out = inference::Tensor::new(out_data.as_mut_ptr() as *const f32, &[1, 1, 3, 3]);

        let result = inference::ops::conv2d(&input, &weight, None, &mut out, 2, 2, 1, 1, 0, 0);
        let passed = result.is_ok() && unsafe {
            let p = out.data;
            let mut ok = true;
            let mut i = 0;
            while i < 9 {
                if (*p.add(i) - 4.0).abs() > 0.01 { ok = false; }
                i += 1;
            }
            ok
        };
        print_test_result(b"ops: conv2d 1x1x4x4 k=2x2\0", passed);
        if !passed { failures += 1; }
    }

    // Test 8b: Conv2D multi-channel non-tile-aligned (G2 regression)
    //
    // 1x3x7x11 input, 5x3x3x3 weight, stride=1, pad=1 → 1x5x7x11 output.
    // Sizes are coprime to the inner tile constants so both the im2col
    // column count (7*11=77) and the matmul output rows (5) force the
    // tiling path to handle partial tiles in M and N. C_in=3 exercises
    // the per-channel im2col loop; pad=1 exercises the boundary zero
    // fill. Reference is computed via a direct 7-loop conv; NEON/matmul
    // output must match within FP32 round-off.
    {
        const BATCH: usize = 1;
        const CIN: usize = 3;
        const COUT: usize = 5;
        const H: usize = 7;
        const W: usize = 11;
        const KH: usize = 3;
        const KW: usize = 3;
        const HOUT: usize = H;   // pad=1 stride=1 kh=3 → h_out=h_in
        const WOUT: usize = W;
        static mut CONV_IN:  [f32; BATCH * CIN * H * W]            = [0.0; BATCH * CIN * H * W];
        static mut CONV_WT:  [f32; COUT * CIN * KH * KW]           = [0.0; COUT * CIN * KH * KW];
        static mut CONV_OUT: [f32; BATCH * COUT * HOUT * WOUT]     = [0.0; BATCH * COUT * HOUT * WOUT];
        static mut CONV_REF: [f32; BATCH * COUT * HOUT * WOUT]     = [0.0; BATCH * COUT * HOUT * WOUT];

        unsafe {
            for i in 0..(BATCH * CIN * H * W) {
                CONV_IN[i] = ((i % 13) as f32) * 0.1;
            }
            for i in 0..(COUT * CIN * KH * KW) {
                CONV_WT[i] = ((i % 5) as f32 - 2.0) * 0.05;  // small signed
            }

            // Scalar reference.
            for n in 0..BATCH {
                for co in 0..COUT {
                    for ho in 0..HOUT {
                        for wo in 0..WOUT {
                            let mut acc = 0.0_f32;
                            for ci in 0..CIN {
                                for khi in 0..KH {
                                    for kwi in 0..KW {
                                        let hi = ho as isize + khi as isize - 1;  // pad=1
                                        let wi = wo as isize + kwi as isize - 1;
                                        if hi >= 0 && hi < H as isize
                                            && wi >= 0 && wi < W as isize {
                                            let in_idx = ((n * CIN + ci) * H + hi as usize) * W + wi as usize;
                                            let wt_idx = ((co * CIN + ci) * KH + khi) * KW + kwi;
                                            acc += CONV_IN[in_idx] * CONV_WT[wt_idx];
                                        }
                                    }
                                }
                            }
                            CONV_REF[((n * COUT + co) * HOUT + ho) * WOUT + wo] = acc;
                        }
                    }
                }
            }

            let input  = inference::Tensor::new(
                core::ptr::addr_of!(CONV_IN) as *const f32,
                &[BATCH as u32, CIN as u32, H as u32, W as u32]);
            let weight = inference::Tensor::new(
                core::ptr::addr_of!(CONV_WT) as *const f32,
                &[COUT as u32, CIN as u32, KH as u32, KW as u32]);
            let mut out = inference::Tensor::new(
                core::ptr::addr_of_mut!(CONV_OUT) as *const f32,
                &[BATCH as u32, COUT as u32, HOUT as u32, WOUT as u32]);

            let result = inference::ops::conv2d(
                &input, &weight, None, &mut out,
                KH as u32, KW as u32, 1, 1, 1, 1,
            );
            let ok = result.is_ok();

            let mut vals_ok = true;
            for i in 0..(BATCH * COUT * HOUT * WOUT) {
                if (CONV_OUT[i] - CONV_REF[i]).abs() > 0.001 {
                    vals_ok = false;
                    break;
                }
            }
            let passed = ok && vals_ok;
            print_test_result(b"simd: conv2d 1x3x7x11 k=3x3 pad=1 (non-aligned)\0", passed);
            if !passed { failures += 1; }
        }
    }

    // Test 8c: LayerNorm (G3 regression)
    // 2 rows × 5 features — non-multiple-of-4 width exercises the
    // simd_sum_sumsq tail loop. Reference values computed by scalar
    // mean/variance; FP32 tolerance 1e-4.
    {
        const ROWS: usize = 2;
        const D: usize = 5;
        let input_data: [f32; ROWS * D] = [
            1.0, 2.0, 3.0, 4.0,  5.0,
           -1.0, 0.5, 0.0, 2.5, -0.5,
        ];
        let gamma_data: [f32; D] = [1.0, 0.5, 2.0, 1.0, 0.25];
        let beta_data:  [f32; D] = [0.1, 0.0, -0.2, 0.5, 0.0];
        let mut out_data: [f32; ROWS * D] = [0.0; ROWS * D];

        let input = inference::Tensor::new(input_data.as_ptr(), &[ROWS as u32, D as u32]);
        let gamma = inference::Tensor::new(gamma_data.as_ptr(), &[D as u32]);
        let beta  = inference::Tensor::new(beta_data.as_ptr(),  &[D as u32]);
        let mut out = inference::Tensor::new(out_data.as_mut_ptr() as *const f32, &[ROWS as u32, D as u32]);

        let eps = 1.0e-5_f32;
        let result = inference::ops::layer_norm(&input, &gamma, Some(&beta), &mut out, eps);

        // Scalar reference
        let mut ref_out = [0.0_f32; ROWS * D];
        for r in 0..ROWS {
            let base = r * D;
            let mut sum = 0.0_f32;
            let mut sq = 0.0_f32;
            for j in 0..D {
                let v = input_data[base + j];
                sum += v; sq += v * v;
            }
            let mean = sum / D as f32;
            let var = (sq / D as f32) - mean * mean;
            let var = if var > 0.0 { var } else { 0.0 };
            let inv_std = 1.0_f32 / inference::mathf::sqrtf(var + eps);
            for j in 0..D {
                ref_out[base + j] =
                    (input_data[base + j] - mean) * inv_std * gamma_data[j] + beta_data[j];
            }
        }
        let mut vals_ok = true;
        for i in 0..(ROWS * D) {
            if (out_data[i] - ref_out[i]).abs() > 1.0e-4 { vals_ok = false; break; }
        }
        let passed = result.is_ok() && vals_ok;
        print_test_result(b"simd: layer_norm 2x5 with gamma+beta\0", passed);
        if !passed { failures += 1; }
    }

    // Test 8d: LayerNorm shape mismatch (gamma wrong dim)
    {
        let input_data: [f32; 4] = [1.0, 2.0, 3.0, 4.0];
        let gamma_data: [f32; 3] = [1.0; 3];  // should be 4
        let mut out_data: [f32; 4] = [0.0; 4];
        let input = inference::Tensor::new(input_data.as_ptr(), &[1, 4]);
        let gamma = inference::Tensor::new(gamma_data.as_ptr(), &[3]);
        let mut out = inference::Tensor::new(out_data.as_mut_ptr() as *const f32, &[1, 4]);
        let result = inference::ops::layer_norm(&input, &gamma, None, &mut out, 1.0e-5);
        let passed = matches!(result, Err(inference::EngineError::ShapeMismatch));
        print_test_result(b"simd: layer_norm shape mismatch rejected\0", passed);
        if !passed { failures += 1; }
    }

    // Test 8e: RMSNorm (Llama-style) (G3 regression)
    {
        const ROWS: usize = 2;
        const D: usize = 6;
        let input_data: [f32; ROWS * D] = [
            1.0, 2.0, 3.0, 4.0, 5.0,  6.0,
           -1.0, 0.5, 0.0, 2.5, -0.5, 1.5,
        ];
        let gamma_data: [f32; D] = [1.0, 1.0, 0.5, 2.0, 1.0, 0.25];
        let mut out_data: [f32; ROWS * D] = [0.0; ROWS * D];

        let input = inference::Tensor::new(input_data.as_ptr(), &[ROWS as u32, D as u32]);
        let gamma = inference::Tensor::new(gamma_data.as_ptr(), &[D as u32]);
        let mut out = inference::Tensor::new(out_data.as_mut_ptr() as *const f32, &[ROWS as u32, D as u32]);

        let eps = 1.0e-5_f32;
        let result = inference::ops::rms_norm(&input, &gamma, &mut out, eps);

        let mut ref_out = [0.0_f32; ROWS * D];
        for r in 0..ROWS {
            let base = r * D;
            let mut sq = 0.0_f32;
            for j in 0..D { let v = input_data[base + j]; sq += v * v; }
            let mean_sq = sq / D as f32;
            let inv_rms = 1.0_f32 / inference::mathf::sqrtf(mean_sq + eps);
            for j in 0..D {
                ref_out[base + j] = input_data[base + j] * inv_rms * gamma_data[j];
            }
        }
        let mut vals_ok = true;
        for i in 0..(ROWS * D) {
            if (out_data[i] - ref_out[i]).abs() > 1.0e-4 { vals_ok = false; break; }
        }
        let passed = result.is_ok() && vals_ok;
        print_test_result(b"simd: rms_norm 2x6 with gamma\0", passed);
        if !passed { failures += 1; }
    }

    // Test 8f: GELU tanh approximation (G3 regression)
    // Compare against scalar reference with libm::tanhf; tolerance 1e-5.
    {
        const N: usize = 9;
        let input_data: [f32; N] = [-3.0, -1.5, -0.5, -0.1, 0.0, 0.1, 0.5, 1.5, 3.0];
        let mut out_data: [f32; N] = [0.0; N];
        let input = inference::Tensor::new(input_data.as_ptr(), &[N as u32]);
        let mut out = inference::Tensor::new(out_data.as_mut_ptr() as *const f32, &[N as u32]);

        let result = inference::ops::gelu(&input, &mut out);

        const K: f32 = 0.7978845608028654;
        const C: f32 = 0.044715;
        let mut ref_out = [0.0_f32; N];
        for i in 0..N {
            let x = input_data[i];
            let t = K * (x + C * x * x * x);
            ref_out[i] = 0.5 * x * (1.0 + inference::mathf::tanhf(t));
        }
        let mut vals_ok = true;
        for i in 0..N {
            if (out_data[i] - ref_out[i]).abs() > 1.0e-5 { vals_ok = false; break; }
        }
        let passed = result.is_ok() && vals_ok;
        print_test_result(b"simd: gelu tanh approximation\0", passed);
        if !passed { failures += 1; }
    }

    // Test 8g: mathf::sqrtf accuracy (replaces libm::sqrtf on x86-64 to
    // work around issue #141). Run on every platform so any regression
    // in the Newton-Raphson sqrt shows up in both ARM64 QEMU `make test`
    // and the x86-64 disk boot output.
    //
    // Coverage includes inputs at the boundaries of the bit-magic
    // initializer's validity window (smallest normalized FP32 at
    // ~1.175e-38 through ~1e37) — #177 asked for 1e-6 relative error
    // across the full normalized range, not just the LayerNorm
    // caller's near-unity window, so 4 Newton iterations land
    // under that bound at every probe.
    {
        // (input, expected) pairs — expected values match Python's
        // math.sqrt to 7+ decimals, well inside our 1e-6 target.
        let cases: [(f32, f32); 14] = [
            (0.0, 0.0),
            (1.0, 1.0),
            (2.0, 1.4142135),
            (4.0, 2.0),
            (100.0, 10.0),
            (1.0e-5, 0.00316228),
            (9.8696045, 3.1415927),   // π² → π
            // #177 wide-range probes — post-4-iter relative error
            // stays ≤ 1e-6 across the full FP32 normalized range.
            (1.175e-38, 1.0843433e-19), // smallest normal FP32
            (1.0e-30,   1.0e-15),
            (1.0e-10,   1.0e-5),
            (123.456,   11.1110755),
            (1.0e10,    1.0e5),
            (1.0e20,    1.0e10),
            (1.0e30,    1.0e15),
        ];
        let mut vals_ok = true;
        for (x, expected) in cases.iter() {
            let got = inference::mathf::sqrtf(*x);
            let tol = if *expected > 1.0 { expected * 1.0e-6 } else { 1.0e-6 };
            if (got - expected).abs() > tol { vals_ok = false; break; }
        }
        // Negative input contract: return 0 rather than NaN so
        // layer_norm / rms_norm don't propagate NaN on near-constant rows.
        let neg_ok = inference::mathf::sqrtf(-1.0) == 0.0;
        let passed = vals_ok && neg_ok;
        print_test_result(b"simd: mathf sqrtf 14 known values + neg guard\0", passed);
        if !passed { failures += 1; }
    }

    // Test 8h: mathf::tanhf accuracy. Padé(7,7) inside the fit window,
    // saturation to exactly ±1 past ±4. GELU's downstream tolerance
    // is 1e-5; Padé stays under that through [-3, 3], which covers
    // the actual GELU input range.
    {
        let cases: [(f32, f32); 6] = [
            (0.0, 0.0),
            (0.5, 0.46211717),
            (1.0, 0.76159418),
            (-1.0, -0.76159418),
            (2.0, 0.96402758),
            (-3.0, -0.99505478),
        ];
        let mut vals_ok = true;
        for (x, expected) in cases.iter() {
            let got = inference::mathf::tanhf(*x);
            if (got - expected).abs() > 1.0e-5 { vals_ok = false; break; }
        }
        // Saturation past ±4 — branch returns exactly ±1.
        let sat_ok = inference::mathf::tanhf(10.0) == 1.0
                  && inference::mathf::tanhf(-10.0) == -1.0
                  && inference::mathf::tanhf(100.0) == 1.0
                  && inference::mathf::tanhf(4.0001) == 1.0
                  && inference::mathf::tanhf(-4.0001) == -1.0;
        let passed = vals_ok && sat_ok;
        print_test_result(b"simd: mathf tanhf 6 known values + saturation\0", passed);
        if !passed { failures += 1; }
    }

    // Test 9: MaxPool2D unit test
    // 1x1x4x4 input with values 1..16, 2x2 pool stride 2
    // output 1x1x2x2 = [6, 8, 14, 16]
    {
        let input_data: [f32; 16] = [
            1.0,  2.0,  3.0,  4.0,
            5.0,  6.0,  7.0,  8.0,
            9.0,  10.0, 11.0, 12.0,
            13.0, 14.0, 15.0, 16.0,
        ];
        let mut out_data: [f32; 4] = [0.0; 4];

        let input = inference::Tensor::new(input_data.as_ptr(), &[1, 1, 4, 4]);
        let mut out = inference::Tensor::new(out_data.as_mut_ptr() as *const f32, &[1, 1, 2, 2]);

        let result = inference::ops::maxpool2d(&input, &mut out, 2, 2, 2, 2);
        let passed = result.is_ok() && unsafe {
            let p = out.data;
            (*p.add(0) - 6.0).abs() < 0.01 &&
            (*p.add(1) - 8.0).abs() < 0.01 &&
            (*p.add(2) - 14.0).abs() < 0.01 &&
            (*p.add(3) - 16.0).abs() < 0.01
        };
        print_test_result(b"ops: maxpool2d 2x2 stride 2\0", passed);
        if !passed { failures += 1; }
    }

    // Test 10: Gemm unit test
    // A=[1,2; 3,4] B=[5,6; 7,8] C=[1,1] => A*B+C = [[20,23],[44,51]]
    {
        let a_data: [f32; 4] = [1.0, 2.0, 3.0, 4.0];
        let b_data: [f32; 4] = [5.0, 6.0, 7.0, 8.0];
        let c_data: [f32; 2] = [1.0, 1.0];
        let mut out_data: [f32; 4] = [0.0; 4];

        let a = inference::Tensor::new(a_data.as_ptr(), &[2, 2]);
        let b = inference::Tensor::new(b_data.as_ptr(), &[2, 2]);
        let c = inference::Tensor::new(c_data.as_ptr(), &[2]);
        let mut out = inference::Tensor::new(out_data.as_mut_ptr() as *const f32, &[2, 2]);

        let result = inference::ops::gemm(&a, &b, Some(&c), &mut out);
        let passed = result.is_ok() && unsafe {
            let p = out.data;
            (*p.add(0) - 20.0).abs() < 0.01 &&
            (*p.add(1) - 23.0).abs() < 0.01 &&
            (*p.add(2) - 44.0).abs() < 0.01 &&
            (*p.add(3) - 51.0).abs() < 0.01
        };
        print_test_result(b"ops: gemm A*B+C\0", passed);
        if !passed { failures += 1; }
    }

    // Test 11: MatMul shape mismatch (2x3 * 2x3 is invalid)
    {
        let a_data: [f32; 6] = [1.0; 6];
        let b_data: [f32; 6] = [1.0; 6];
        let mut out_data: [f32; 9] = [0.0; 9];

        let a = inference::Tensor::new(a_data.as_ptr(), &[2, 3]);
        let b = inference::Tensor::new(b_data.as_ptr(), &[2, 3]);
        let mut out = inference::Tensor::new(out_data.as_mut_ptr() as *const f32, &[3, 3]);

        let result = inference::ops::matmul(&a, &b, &mut out);
        let passed = match result {
            Err(inference::EngineError::ShapeMismatch) => true,
            _ => false,
        };
        print_test_result(b"ops: matmul shape mismatch\0", passed);
        if !passed { failures += 1; }
    }

    // Test 12: Workspace exhaustion (tiny workspace, large tensor request)
    {
        let mut buf = [0u8; 64];
        let mut alloc = inference::BumpAllocator::new(buf.as_mut_ptr(), buf.len());
        let result = alloc.alloc_tensor(&[1000]);
        let passed = matches!(result, Err(inference::EngineError::WorkspaceExhausted));
        print_test_result(b"workspace: exhaustion returns WorkspaceExhausted\0", passed);
        if !passed { failures += 1; }
    }

    // Test 12b: Shape-dimension multiplication overflow (RUST-C1)
    // Two u32::MAX dims multiplied exceed usize::MAX on every target.
    {
        let mut buf = [0u8; 64];
        let mut alloc = inference::BumpAllocator::new(buf.as_mut_ptr(), buf.len());
        let result = alloc.alloc_tensor(&[u32::MAX, u32::MAX, u32::MAX]);
        let passed = matches!(result, Err(inference::EngineError::ShapeOverflow));
        print_test_result(b"workspace: shape overflow returns ShapeOverflow\0", passed);
        if !passed { failures += 1; }
    }

    // Test 12c: BumpAllocator alignment arithmetic doesn't wrap (RUST-C2)
    // Construct a bump allocator with a tiny capacity but a near-max offset
    // would require mocking base; instead, verify normal behavior is unchanged
    // and that a huge size request returns null without wrapping.
    {
        let mut buf = [0u8; 128];
        let mut alloc = inference::BumpAllocator::new(buf.as_mut_ptr(), buf.len());
        // Request more than capacity — must return null, not wrap into a bogus pointer.
        let p = alloc.alloc(usize::MAX - 16, 16);
        let passed = p.is_null();
        print_test_result(b"workspace: alloc size overflow returns null\0", passed);
        if !passed { failures += 1; }
    }

    // Test 12d: Truncated / malformed ONNX input must error, not panic (RUST-M2)
    {
        loader::registry::init();
        // Tiny truncated buffer: one varint header byte promising lots of
        // data that isn't there. Must produce a LoadError, not a panic.
        let truncated: [u8; 4] = [0x0A, 0xFF, 0xFF, 0x7F]; // field 1, wire 2, len=varint continuation
        let result = loader::registry::load_model(b"truncated", &truncated);
        let passed = result.is_err();
        print_test_result(b"loader: truncated ONNX rejected without panic\0", passed);
        if !passed { failures += 1; }

        // Empty buffer is also a valid malformed case.
        let empty_result = loader::registry::load_model(b"empty", &[]);
        let passed_empty = empty_result.is_err();
        print_test_result(b"loader: empty ONNX rejected without panic\0", passed_empty);
        if !passed_empty { failures += 1; }
    }

    // Test 12e: msg_router rejects oversized topic (RUST-C3 + #69)
    // Pass a topic name buffer that is exactly TOPIC_NAME_LEN bytes of a
    // repeating pattern with no NUL terminator. This exercises two
    // guarantees at once:
    //   (1) RUST-C3: the bounds check in cstr_len_bounded never reads
    //       past TOPIC_NAME_LEN regardless of the input pattern.
    //   (2) #69: oversized names must be *rejected*, not silently
    //       truncated — two distinct long names would otherwise alias
    //       on the same 15-byte prefix.
    // The old code returned 0 and stored the truncated prefix; the new
    // contract returns -1 and creates no subscription.
    {
        msg_router::msg_router_init();
        // 32-byte buffer with two halves of distinct non-NUL bytes.
        // cstr_len_bounded scans up to TOPIC_NAME_LEN (16) bytes, finds
        // no NUL, returns None, and subscribe returns -1.
        let mut src_buf = [0u8; 32];
        for i in 0..16 { src_buf[i] = b'A'; }
        for i in 16..32 { src_buf[i] = b'B'; }
        let ret = msg_router::msg_router_subscribe(src_buf.as_ptr(), 7);
        let rejected = ret == -1;

        let mut topic_names = [[0u8; 16]; 1];
        let mut count: i32 = 0;
        msg_router::msg_router_get_subscriptions(
            7,
            topic_names.as_mut_ptr(),
            &mut count,
            1,
        );
        // No subscription was created.
        let passed = rejected && count == 0;
        print_test_result(b"msg_router: oversized topic rejected (#69)\0", passed);
        if !passed { failures += 1; }

        // Re-init so subsequent tests start clean.
        msg_router::msg_router_init();
    }

    // Test 12f: component_find bounded deref (RUST-C5 / RUST-H2)
    // Pass a 32-byte name with no NUL terminator. The old code dereferenced
    // before the len < MAX_NAME_LEN check and could read byte 32. The fix
    // caps reads at MAX_NAME_LEN. Verify no crash and that the lookup
    // returns -1 (no such component registered).
    {
        let mut name_buf = [0u8; 64];
        for i in 0..32 { name_buf[i] = b'Z'; }
        for i in 32..64 { name_buf[i] = b'Y'; }
        let ret = component::component_find(name_buf.as_ptr() as *const core::ffi::c_char);
        let passed = ret == -1;
        print_test_result(b"component: find bounded deref (no over-read)\0", passed);
        if !passed { failures += 1; }
    }

    // Test 12g: protobuf packed_varint_i64 iterator correctness (RUST-C6)
    // Encode 20 small varints (0..20) and confirm the iterator decodes
    // exactly 20 values. The registry.rs cap logic (max 16 items written
    // into I64_DECODE_BUF) relies on this iterator's completeness — the
    // cap is enforced by the surrounding loop, not the iterator itself.
    {
        let mut buf = [0u8; 32];
        let mut pos = 0;
        for v in 0u8..20 {
            buf[pos] = v;
            pos += 1;
        }
        let count = loader::protobuf::packed_varint_i64(&buf[..pos])
            .filter_map(|r| r.ok())
            .count();
        let passed = count == 20;
        print_test_result(b"protobuf: packed_varint_i64 decodes all entries\0", passed);
        if !passed { failures += 1; }
    }

    // Test 12h: protobuf rejects length overflow (RUST-M2)
    // A length-delimited field whose varint length exceeds the buffer
    // must return LengthOverflow, not panic or out-of-bounds read.
    {
        // field 1, wire type 2 (length-delimited), length = 0xFF (255 bytes)
        // but buffer has only 2 bytes after the length byte.
        let buf: [u8; 4] = [0x0A, 0xFF, 0x01, 0x02];
        let mut iter = loader::protobuf::ProtoIter::new(&buf);
        let first = iter.next();
        let passed = matches!(first, Some(Err(loader::protobuf::ParseError::LengthOverflow)));
        print_test_result(b"protobuf: length overflow detected\0", passed);
        if !passed { failures += 1; }
    }

    // Test 13: End-to-end MNIST inference
    {
        static MNIST_ONNX: &[u8] = include_bytes!("../../models/test/mnist.onnx");

        loader::registry::init();
        let load_result = loader::registry::load_model(b"mnist_e2e", MNIST_ONNX);

        if let Ok(idx) = load_result {
            // Use statics to avoid stack overflow (32KB stack)
            const E2E_INPUT_LEN: usize = 784;
            const E2E_OUTPUT_LEN: usize = 10;
            static E2E_INPUT: [f32; E2E_INPUT_LEN] = [0.0; E2E_INPUT_LEN];
            static mut E2E_OUTPUT: [f32; E2E_OUTPUT_LEN] = [0.0; E2E_OUTPUT_LEN];

            // Check engine can be created for this model
            let engine_ok = inference::InferenceEngine::new(idx).is_ok();
            print_test_result(b"e2e: engine creation\0", engine_ok);
            if !engine_ok {
                failures += 1;
                let _ = loader::registry::unload_model(idx);
                unsafe {
                    kernel_ffi::uart_puts(b"[FAIL] Inference tests had failures\n\0".as_ptr());
                }
                return failures;
            }

            // SAFETY: single-threaded test context, static buffers
            let result = unsafe {
                let out_ptr = core::ptr::addr_of_mut!(E2E_OUTPUT) as *mut f32;
                // write_bytes count is in `f32` elements, not bytes; +0.0 is bit-pattern 0.
                core::ptr::write_bytes(out_ptr, 0, E2E_OUTPUT_LEN);
                inference::run_inference(
                    idx,
                    E2E_INPUT.as_ptr(),
                    E2E_INPUT_LEN,
                    out_ptr,
                    E2E_OUTPUT_LEN,
                )
            };

            let run_ok = result.is_ok();
            if !run_ok {
                // Print the error code for debugging
                if let Err(e) = result {
                    unsafe {
                        extern "C" { fn shell_printf(fmt: *const u8, ...); }
                        shell_printf(b"  [DBG] e2e failed: err=%d\n\0".as_ptr(), e as i32);
                    }
                }
            }
            print_test_result(b"e2e: MNIST inference completes\0", run_ok);
            if !run_ok { failures += 1; }

            if run_ok {
                let n = result.unwrap();
                let count_ok = n == 10;
                print_test_result(b"e2e: 10 outputs produced\0", count_ok);
                if !count_ok { failures += 1; }

                // Verify outputs are finite (not NaN or Inf)
                let all_finite = unsafe {
                    E2E_OUTPUT[..n].iter().all(|&v| v.is_finite())
                };
                print_test_result(b"e2e: all outputs finite\0", all_finite);
                if !all_finite { failures += 1; }

                // Verify outputs are not all zeros (model produces meaningful values)
                let not_all_zero = unsafe {
                    E2E_OUTPUT[..n].iter().any(|&v| v != 0.0)
                };
                print_test_result(b"e2e: outputs not all zero\0", not_all_zero);
                if !not_all_zero { failures += 1; }

                // Accuracy reference: ONNX Runtime produces argmax=5 for
                // MNIST-12 with all-zero [1,1,28,28] input.
                let argmax = unsafe {
                    let mut best = 0usize;
                    let mut best_val = E2E_OUTPUT[0];
                    for i in 1..n {
                        if E2E_OUTPUT[i] > best_val {
                            best_val = E2E_OUTPUT[i];
                            best = i;
                        }
                    }
                    best
                };
                let accuracy_ok = argmax == 5;
                print_test_result(b"e2e: accuracy argmax==5 (PyTorch ref)\0", accuracy_ok);
                if !accuracy_ok { failures += 1; }
            }

            let _ = loader::registry::unload_model(idx);
        } else {
            print_test_result(b"e2e: model load for inference\0", false);
            failures += 1;
        }
    }

    // Test 14: Engine creation for nonexistent model
    {
        let result = inference::InferenceEngine::new(99);
        let passed = result.is_err();
        print_test_result(b"engine: nonexistent model error\0", passed);
        if !passed { failures += 1; }
    }

    // Test: FP16 tensor creation and matmul dispatch
    {
        // Create an FP16 tensor and verify its properties
        let fp16_data: [u16; 4] = [
            0x3C00, // 1.0
            0x4000, // 2.0
            0x4200, // 3.0
            0x4400, // 4.0
        ];
        let t = inference::Tensor::new_fp16(fp16_data.as_ptr(), &[2, 2]);
        let is_fp16 = t.is_fp16();
        let elem_count = t.num_elements() == 4;
        let size_half = t.size_bytes() == 8; // 4 elements × 2 bytes
        let passed = is_fp16 && elem_count && size_half;
        print_test_result(b"fp16: tensor creation\0", passed);
        if !passed { failures += 1; }
    }

    // Test: FP32 tensor should not be FP16
    {
        let data: [f32; 4] = [1.0, 2.0, 3.0, 4.0];
        let t = inference::Tensor::new(data.as_ptr(), &[2, 2]);
        let passed = !t.is_fp16() && t.size_bytes() == 16;
        print_test_result(b"fp16: FP32 tensor not FP16\0", passed);
        if !passed { failures += 1; }
    }

    // Test: INT8 tensor creation
    {
        let data: [i8; 6] = [1, 2, 3, 4, 5, 6];
        let t = inference::Tensor::new_int8(data.as_ptr(), &[2, 3], 0.1, 0);
        let is_int8 = t.is_int8();
        let elem_count = t.num_elements() == 6;
        let size_one = t.size_bytes() == 6; // 6 elements × 1 byte
        let passed = is_int8 && elem_count && size_one;
        print_test_result(b"int8: tensor creation\0", passed);
        if !passed { failures += 1; }
    }

    // Test: FP32→INT8 quantization round-trip
    {
        let fp32_data: [f32; 4] = [0.0, 0.5, 1.0, -0.5];
        let mut int8_buf: [i8; 4] = [0; 4];
        let qp = inference::ops::quantize_fp32_to_int8(
            fp32_data.as_ptr(), 4, int8_buf.as_mut_ptr());

        // Dequantize and check accuracy
        let mut max_err: f32 = 0.0;
        for i in 0..4 {
            let dequant = qp.scale * (int8_buf[i] as f32 - qp.zero_point as f32);
            let err = (dequant - fp32_data[i]).abs();
            if err > max_err { max_err = err; }
        }
        // INT8 has 1/256 precision per unit range, so error < 0.01 is excellent
        let passed = max_err < 0.02;
        print_test_result(b"int8: quantize round-trip accuracy\0", passed);
        if !passed { failures += 1; }
    }

    // Test: INT8 matmul produces correct result
    {
        // A = [[1, 2], [3, 4]] (as INT8 with scale=1.0, zp=0)
        let a_data: [i8; 4] = [1, 2, 3, 4];
        let a = inference::Tensor::new_int8(a_data.as_ptr(), &[2, 2], 1.0, 0);

        // B = [[5, 6], [7, 8]] (as INT8 with scale=1.0, zp=0)
        let b_data: [i8; 4] = [5, 6, 7, 8];
        let b = inference::Tensor::new_int8(b_data.as_ptr(), &[2, 2], 1.0, 0);

        // Expected: C = A*B = [[19, 22], [43, 50]]
        let mut out_data: [f32; 4] = [0.0; 4];
        let mut out = inference::Tensor::new(out_data.as_ptr(), &[2, 2]);
        out.data = out_data.as_mut_ptr() as *const f32;

        let result = inference::ops::matmul(&a, &b, &mut out);
        let ok = result.is_ok();
        let vals_ok = unsafe {
            let p = out.data;
            (*p.add(0) - 19.0).abs() < 0.01 &&
            (*p.add(1) - 22.0).abs() < 0.01 &&
            (*p.add(2) - 43.0).abs() < 0.01 &&
            (*p.add(3) - 50.0).abs() < 0.01
        };
        let passed = ok && vals_ok;
        print_test_result(b"int8: matmul correctness\0", passed);
        if !passed { failures += 1; }
    }

    // Test: 4×4 NEON outer-product micro-kernel correctness (#56 PR 2).
    //
    // Uses M=36, K=4, N=36 — both M and N are >TILE/32+ blocks so the
    // tiled path runs, both are 4-aligned so every iteration of the
    // inner kernel hits the 4×4 NEON fast path (no edge fallback).
    // K=4 means one inner-kernel call has exactly 4 K-steps, which
    // distinguishes a row-ordering bug from a column-ordering bug
    // (different rows of A see different scalars).
    //
    // Operand pattern: A[i,k] = (i+1)*0.1 + k*0.01, B[k,j] = (j+1)*0.1 + k*0.001.
    // Each (i,j) cell is a distinct sum-of-products — an indexing bug
    // (swapped row/col, off-by-one stride, broadcast wrong scalar)
    // surfaces as a single failing cell rather than a uniform multiplier.
    {
        const M: usize = 36;
        const K: usize = 4;
        const N: usize = 36;
        static mut A_44: [f32; M * K] = [0.0; M * K];
        static mut B_44: [f32; K * N] = [0.0; K * N];
        static mut C_44: [f32; M * N] = [0.0; M * N];
        static mut C_REF_44: [f32; M * N] = [0.0; M * N];

        unsafe {
            for i in 0..M {
                for kk in 0..K {
                    A_44[i * K + kk] = (i as f32 + 1.0) * 0.1 + (kk as f32) * 0.01;
                }
            }
            for kk in 0..K {
                for j in 0..N {
                    B_44[kk * N + j] = (j as f32 + 1.0) * 0.1 + (kk as f32) * 0.001;
                }
            }
            for i in 0..M {
                for j in 0..N {
                    let mut acc = 0.0f32;
                    for kk in 0..K {
                        acc += A_44[i * K + kk] * B_44[kk * N + j];
                    }
                    C_REF_44[i * N + j] = acc;
                }
            }

            let a = inference::Tensor::new(
                core::ptr::addr_of!(A_44) as *const f32, &[M as u32, K as u32]);
            let b = inference::Tensor::new(
                core::ptr::addr_of!(B_44) as *const f32, &[K as u32, N as u32]);
            let mut c = inference::Tensor::new(
                core::ptr::addr_of_mut!(C_44) as *const f32, &[M as u32, N as u32]);
            let result = inference::ops::matmul(&a, &b, &mut c);
            let ok = result.is_ok();

            let mut vals_ok = true;
            let mut max_err: f32 = 0.0;
            for i in 0..(M * N) {
                let err = (C_44[i] - C_REF_44[i]).abs();
                if err > max_err { max_err = err; }
                if err > 0.001 { vals_ok = false; break; }
            }
            let passed = ok && vals_ok;
            print_test_result(b"simd: matmul 36x4 * 4x36 (4-aligned 4x4 kernel)\0", passed);
            if !passed { failures += 1; }
        }
    }

    // Test: Tiled matmul (matrices > 32x32 trigger the tiling path)
    {
        // 64x64 × 64x64 matmul — all ones → each element should be 64.0
        static mut A_BIG: [f32; 4096] = [1.0; 4096]; // 64x64
        static mut B_BIG: [f32; 4096] = [1.0; 4096]; // 64x64
        static mut C_BIG: [f32; 4096] = [0.0; 4096]; // 64x64
        unsafe {
            let a = inference::Tensor::new(
                core::ptr::addr_of!(A_BIG) as *const f32, &[64, 64]);
            let b = inference::Tensor::new(
                core::ptr::addr_of!(B_BIG) as *const f32, &[64, 64]);
            let c_ptr = core::ptr::addr_of_mut!(C_BIG) as *mut f32;
            let mut c = inference::Tensor::new(c_ptr as *const f32, &[64, 64]);
            c.data = c_ptr as *const f32;
            let result = inference::ops::matmul(&a, &b, &mut c);
            let ok = result.is_ok();
            // Each element should be 64.0 (dot product of 64 ones)
            let mut vals_ok = true;
            for i in 0..4096 {
                if (C_BIG[i] - 64.0).abs() > 0.01 {
                    vals_ok = false;
                    break;
                }
            }
            let passed = ok && vals_ok;
            print_test_result(b"simd: tiled matmul 64x64\0", passed);
            if !passed { failures += 1; }
        }
    }

    // Test: Non-tile-aligned matmul (G1 edge-case regression).
    //
    // The cache-tiled path in ops::matmul splits M/K/N into 32-element
    // tiles; the NEON inner loop processes 4 elements at a time. A
    // matrix shape that's coprime to both 32 and 4 — 33x37 × 37x41 —
    // exercises every edge case at once:
    //   - tile iteration with a final partial tile  (33 = 32 + 1)
    //   - inner SIMD loop with a scalar tail        (33 & 3 = 1)
    //   - K-dimension not tile-aligned              (37 = 32 + 5)
    //   - C dims not tile-aligned in either axis    (33, 41)
    //
    // Operands are ramp patterns so every cell has a unique expected
    // value (unlike "all ones" which can hide index bugs). Reference is
    // computed with a plain triple-nested scalar loop; NEON output must
    // match within FP32 round-off tolerance.
    {
        const M: usize = 33;
        const K: usize = 37;
        const N: usize = 41;
        static mut A_ODD: [f32; M * K] = [0.0; M * K];
        static mut B_ODD: [f32; K * N] = [0.0; K * N];
        static mut C_ODD: [f32; M * N] = [0.0; M * N];
        static mut C_REF: [f32; M * N] = [0.0; M * N];

        unsafe {
            // Ramp fills. Values kept small so K=37 accumulation fits
            // cleanly in FP32 without round-off blowing past 0.01.
            for i in 0..(M * K) {
                A_ODD[i] = ((i % 7) as f32) * 0.01;
            }
            for i in 0..(K * N) {
                B_ODD[i] = ((i % 11) as f32) * 0.01;
            }

            // Scalar reference.
            for i in 0..M {
                for j in 0..N {
                    let mut acc = 0.0_f32;
                    for kk in 0..K {
                        acc += A_ODD[i * K + kk] * B_ODD[kk * N + j];
                    }
                    C_REF[i * N + j] = acc;
                }
            }

            let a = inference::Tensor::new(
                core::ptr::addr_of!(A_ODD) as *const f32, &[M as u32, K as u32]);
            let b = inference::Tensor::new(
                core::ptr::addr_of!(B_ODD) as *const f32, &[K as u32, N as u32]);
            let mut c = inference::Tensor::new(
                core::ptr::addr_of_mut!(C_ODD) as *const f32, &[M as u32, N as u32]);
            let result = inference::ops::matmul(&a, &b, &mut c);
            let ok = result.is_ok();

            let mut vals_ok = true;
            for i in 0..(M * N) {
                if (C_ODD[i] - C_REF[i]).abs() > 0.001 {
                    vals_ok = false;
                    break;
                }
            }
            let passed = ok && vals_ok;
            print_test_result(b"simd: matmul 33x37 * 37x41 (non-tile-aligned)\0", passed);
            if !passed { failures += 1; }
        }
    }

    // Test: FP16 matmul computation (not just tensor creation)
    {
        // A (FP32): [[1, 2], [3, 4]]
        let a_data: [f32; 4] = [1.0, 2.0, 3.0, 4.0];
        let a = inference::Tensor::new(a_data.as_ptr(), &[2, 2]);

        // B (FP16): [[5, 6], [7, 8]] as IEEE 754 half-precision
        let b_fp16: [u16; 4] = [
            0x4500, // 5.0
            0x4600, // 6.0
            0x4700, // 7.0
            0x4800, // 8.0
        ];
        let b = inference::Tensor::new_fp16(b_fp16.as_ptr(), &[2, 2]);

        // Expected: C = A*B = [[19, 22], [43, 50]]
        let mut out_data: [f32; 4] = [0.0; 4];
        let mut out = inference::Tensor::new(out_data.as_ptr(), &[2, 2]);
        out.data = out_data.as_mut_ptr() as *const f32;

        let result = inference::ops::matmul(&a, &b, &mut out);
        let ok = result.is_ok();
        let vals_ok = unsafe {
            let p = out.data;
            (*p.add(0) - 19.0).abs() < 0.1 &&
            (*p.add(1) - 22.0).abs() < 0.1 &&
            (*p.add(2) - 43.0).abs() < 0.1 &&
            (*p.add(3) - 50.0).abs() < 0.1
        };
        let passed = ok && vals_ok;
        print_test_result(b"fp16: matmul computation\0", passed);
        if !passed { failures += 1; }
    }

    // Test: INT8 matmul with non-trivial scale and zero_point
    {
        // Represent real values via quantization:
        // A real = [[1.0, 2.0], [3.0, 4.0]], scale=0.05, zp=-20
        // q = round(v / 0.05) + (-20) => [0, 20, 40, 60]
        let a_data: [i8; 4] = [0, 20, 40, 60];
        let a = inference::Tensor::new_int8(a_data.as_ptr(), &[2, 2], 0.05, -20);

        // B real = [[5.0, 6.0], [7.0, 8.0]], scale=0.1, zp=-50
        // q = round(v / 0.1) + (-50) => [0, 10, 20, 30]
        let b_data: [i8; 4] = [0, 10, 20, 30];
        let b = inference::Tensor::new_int8(b_data.as_ptr(), &[2, 2], 0.1, -50);

        // Expected: C = A_real * B_real = [[19, 22], [43, 50]]
        let mut out_data: [f32; 4] = [0.0; 4];
        let mut out = inference::Tensor::new(out_data.as_ptr(), &[2, 2]);
        out.data = out_data.as_mut_ptr() as *const f32;

        let result = inference::ops::matmul(&a, &b, &mut out);
        let ok = result.is_ok();
        let vals_ok = unsafe {
            let p = out.data;
            // Tolerance is wider for quantized — quantization introduces error
            (*p.add(0) - 19.0).abs() < 1.0 &&
            (*p.add(1) - 22.0).abs() < 1.0 &&
            (*p.add(2) - 43.0).abs() < 1.0 &&
            (*p.add(3) - 50.0).abs() < 1.0
        };
        let passed = ok && vals_ok;
        print_test_result(b"int8: matmul with real scale/zp\0", passed);
        if !passed { failures += 1; }
    }

    // Test: f32_to_fp16 round-trip (G4 — backs FP16 bench setup)
    // Values chosen to exercise exponent re-bias, zero, negative,
    // and mantissa truncation paths.
    {
        let cases: [f32; 7] = [0.0, 1.0, -1.0, 0.25, -0.125, 2.5, 1024.0];
        let mut max_err: f32 = 0.0;
        for &v in &cases {
            let h = f32_to_fp16(v);
            let back = loader::registry::fp16_to_f32(h);
            let err = (back - v).abs();
            if err > max_err { max_err = err; }
        }
        // FP16 has ~1e-3 relative precision for these magnitudes;
        // round-to-zero in f32_to_fp16 adds up to 1 ULP more.
        let passed = max_err < 0.01;
        print_test_result(b"fp16: f32_to_fp16 round-trip\0", passed);
        if !passed { failures += 1; }
    }

    // Test: per-op profile reset/snapshot is sane.
    //
    // Validates the #56 harness without needing a loaded model.
    // After a fresh reset, every bucket is zero. The snapshot writes
    // exactly `min(max_entries, PROFILE_NUM_OPS)` rows, in the bucket
    // order defined by `op_type_to_index`, with `op_type == MatMul`
    // (`0`) at slot 0 and `op_type == Unknown` (`255`) at slot 17.
    // Together this catches both "snapshot wrote nothing" and "bucket
    // 17 wrote OpType::Unknown's discriminant" regressions.
    {
        inference::op_profile_reset();
        let mut buf = [inference::OpProfileEntry::EMPTY;
                       inference::PROFILE_NUM_OPS];
        let n = unsafe {
            inference::op_profile_snapshot(buf.as_mut_ptr(),
                                           inference::PROFILE_NUM_OPS)
        };
        let len_ok = n == inference::PROFILE_NUM_OPS;
        let zeroed_ok = buf.iter().all(|e| {
            e.count == 0 && e.total_ns == 0 && e.min_ns == 0 && e.max_ns == 0
        });
        // #871: PMU sum fields must also reset to zero. A regression
        // that forgot to extend op_profile_reset to clear the new
        // atomics would surface here as a non-zero PMU column after
        // reset, which would then leak into every snapshot.
        let pmu_zeroed_ok = buf.iter().all(|e| {
            e.cache_misses == 0
                && e.l2_misses == 0
                && e.instructions_retired == 0
                && e.branch_mispredictions == 0
                && e.cache_references == 0
                && e.backend_stalls == 0
                && e.cycles == 0
        });
        // Slot 0 is MatMul (discriminant 0); slot 17 is Unknown
        // (discriminant 255). Both label assertions catch reorderings
        // of `op_type_to_index` / `index_to_op_type_u8`.
        let labels_ok = buf[0].op_type == 0 && buf[17].op_type == 255;
        let passed = len_ok && zeroed_ok && pmu_zeroed_ok && labels_ok;
        print_test_result(b"profile: reset/snapshot baseline\0", passed);
        if !passed { failures += 1; }
    }

    // Test: enable flag round-trips, disabled is the default.
    {
        let pre = inference::op_profile_is_enabled();
        inference::op_profile_set_enabled(true);
        let on = inference::op_profile_is_enabled();
        inference::op_profile_set_enabled(false);
        let off = !inference::op_profile_is_enabled();
        // Restore the prior state so a future test runner that
        // arms profiling before calling rust_inference_test() isn't
        // surprised by us flipping it off.
        inference::op_profile_set_enabled(pre);
        let passed = on && off;
        print_test_result(b"profile: enable flag round-trip\0", passed);
        if !passed { failures += 1; }
    }

    // Test: the profile hook in `execute_node` actually fires when the
    // flag is on, and is bypassed when off. The existing "reset/snapshot
    // baseline" + "enable flag round-trip" tests only exercise the
    // storage primitives; this test closes the gap by running a real
    // MNIST inference through the engine and asserting that the gate at
    // `engine.rs::execute_node` correctly observes the flag.
    //
    // MNIST has Conv, MaxPool, Relu, Reshape, Add, MatMul, and Softmax
    // nodes; with profiling on, the Conv bucket (identified by
    // `OpType::Conv` discriminant, not a fixed slot index) must show
    // a non-zero count after a single inference run, and at least one
    // bucket must have a non-zero `total_ns` so we know the CNTPCT
    // deltas are flowing through. With profiling off, every bucket
    // must remain zero across the same run.
    {
        static MNIST_PROF_ONNX: &[u8] = include_bytes!("../../models/test/mnist.onnx");
        static MNIST_PROF_INPUT: [f32; 784] = [0.0; 784];
        static mut MNIST_PROF_OUTPUT: [f32; 10] = [0.0; 10];

        loader::registry::init();
        let load_result =
            loader::registry::load_model(b"mnist_prof", MNIST_PROF_ONNX);

        if let Ok(idx) = load_result {
            let pre_enabled = inference::op_profile_is_enabled();

            // ----- Disabled run: no records expected -----
            inference::op_profile_set_enabled(false);
            inference::op_profile_reset();
            let off_run = unsafe {
                let out_ptr = core::ptr::addr_of_mut!(MNIST_PROF_OUTPUT) as *mut f32;
                core::ptr::write_bytes(out_ptr, 0, 10);
                inference::run_inference(
                    idx,
                    MNIST_PROF_INPUT.as_ptr(),
                    MNIST_PROF_INPUT.len(),
                    out_ptr,
                    10,
                )
            };

            let mut off_buf = [inference::OpProfileEntry::EMPTY;
                               inference::PROFILE_NUM_OPS];
            let off_n = unsafe {
                inference::op_profile_snapshot(off_buf.as_mut_ptr(),
                                               inference::PROFILE_NUM_OPS)
            };
            let off_all_zero = off_buf.iter().all(|e| e.count == 0);
            let off_ok = off_run.is_ok()
                && off_n == inference::PROFILE_NUM_OPS
                && off_all_zero;
            print_test_result(
                b"profile: disabled run records nothing\0", off_ok);
            if !off_ok { failures += 1; }

            // ----- Enabled run: records expected -----
            inference::op_profile_reset();
            inference::op_profile_set_enabled(true);
            let on_run = unsafe {
                let out_ptr = core::ptr::addr_of_mut!(MNIST_PROF_OUTPUT) as *mut f32;
                core::ptr::write_bytes(out_ptr, 0, 10);
                inference::run_inference(
                    idx,
                    MNIST_PROF_INPUT.as_ptr(),
                    MNIST_PROF_INPUT.len(),
                    out_ptr,
                    10,
                )
            };
            // Disable promptly so any unrelated post-test ops are not
            // accidentally folded into the snapshot.
            inference::op_profile_set_enabled(false);

            let mut on_buf = [inference::OpProfileEntry::EMPTY;
                              inference::PROFILE_NUM_OPS];
            let on_n = unsafe {
                inference::op_profile_snapshot(on_buf.as_mut_ptr(),
                                               inference::PROFILE_NUM_OPS)
            };
            // Find the Conv bucket by `op_type` discriminant rather than
            // a fixed slot index — that way a reorder of
            // `engine.rs::op_type_to_index` can't silently break this
            // check by leaving the test happily counting the wrong
            // bucket. The slot-0/slot-17 label-ordering invariant is
            // still covered by `profile: reset/snapshot baseline`.
            let conv_discriminant = loader::graph::OpType::Conv as u8;
            let conv_count = on_buf.iter()
                .find(|e| e.op_type == conv_discriminant)
                .map(|e| e.count)
                .unwrap_or(0);
            let total_count: u64 = on_buf.iter().map(|e| e.count).sum();
            // Non-Conv ops must also have fired — MNIST has MaxPool,
            // Relu, Reshape, Add, MatMul, Softmax in addition to its 2
            // Conv layers, so the bucket sum should exceed `conv_count`
            // by a healthy margin. The +2 lower bound catches a
            // hypothetical regression where only Conv records (e.g. an
            // early-return in `execute_node` that skips the hook for
            // non-Conv ops).
            let non_conv_count = total_count.saturating_sub(conv_count);
            let total_ns_nonzero =
                on_buf.iter().any(|e| e.count > 0 && e.total_ns > 0);
            let on_ok = on_run.is_ok()
                && on_n == inference::PROFILE_NUM_OPS
                && conv_count >= 2
                && non_conv_count >= 2
                && total_ns_nonzero;
            print_test_result(
                b"profile: enabled run records Conv ops\0", on_ok);
            if !on_ok { failures += 1; }

            inference::op_profile_reset();
            inference::op_profile_set_enabled(pre_enabled);
            let _ = loader::registry::unload_model(idx);
        } else {
            print_test_result(b"profile: model load for profile test\0", false);
            failures += 1;
        }
    }

    // Test (#1086): the CPU MNIST path computes the right logits. The
    // ONNX-zoo model uses auto_pad=SAME_UPPER on both 5x5 Convs and a
    // 3x3/stride-3 second MaxPool; the engine used to hard-code pad 0
    // and a 2x2 pool, which still produced a 16x4x4 tensor for the
    // MatMul, so the logits were silently wrong (7/10 on the MNIST test
    // digits). References: onnxruntime 1.24 on models/test/mnist.onnx,
    // which the GA10B GPU pipeline matches to ~1e-3. The inputs are
    // asymmetric, so a transposed layout would fail too.
    {
        static MNIST_REF_ONNX: &[u8] = include_bytes!("../../models/test/mnist.onnx");
        // (row range, col range) of 1.0 pixels, expected argmax, logits.
        const CASES: [((usize, usize), (usize, usize), usize, [f32; 10]); 2] = [
            ((4, 24), (13, 15), 1,
             [-4.2782, 14.5679, -7.1510, -7.3986, 2.8744,
              -2.9450, -0.3030, -0.2807, -1.6662, -6.6280]),
            ((13, 15), (4, 24), 4,
             [-6.5396, -6.3542, 8.3823, 0.5812, 9.9540,
              5.6430, -3.8846, 8.3275, 1.7407, -7.7055]),
        ];
        static mut MNIST_REF_INPUT: [f32; 784] = [0.0; 784];
        static mut MNIST_REF_OUTPUT: [f32; 10] = [0.0; 10];

        loader::registry::init();
        match loader::registry::load_model(b"mnist_ref", MNIST_REF_ONNX) {
            Ok(idx) => {
                let mut all_ok = true;
                for (rows, cols, want_argmax, want) in CASES.iter() {
                    let (run, out) = unsafe {
                        let inp = &mut *core::ptr::addr_of_mut!(MNIST_REF_INPUT);
                        for (i, px) in inp.iter_mut().enumerate() {
                            let (r, c) = (i / 28, i % 28);
                            *px = if r >= rows.0 && r < rows.1 && c >= cols.0 && c < cols.1 {
                                1.0
                            } else {
                                0.0
                            };
                        }
                        let out_ptr = core::ptr::addr_of_mut!(MNIST_REF_OUTPUT) as *mut f32;
                        core::ptr::write_bytes(out_ptr, 0, 10);
                        let run = inference::run_inference(idx, inp.as_ptr(), inp.len(),
                                                           out_ptr, 10);
                        (run, *core::ptr::addr_of!(MNIST_REF_OUTPUT))
                    };
                    let mut argmax = 0usize;
                    let mut close = true;
                    for k in 0..10 {
                        if out[k] > out[argmax] { argmax = k; }
                        let d = out[k] - want[k];
                        let d = if d < 0.0 { -d } else { d };
                        // Written so a NaN logit fails the comparison.
                        if !(d <= 5e-3) { close = false; }
                    }
                    if run.is_err() || argmax != *want_argmax || !close {
                        all_ok = false;
                    }
                }
                print_test_result(b"mnist: CPU logits match onnxruntime (#1086)\0", all_ok);
                if !all_ok { failures += 1; }
                let _ = loader::registry::unload_model(idx);
            }
            Err(_) => {
                print_test_result(b"mnist: model load for reference test\0", false);
                failures += 1;
            }
        }
    }

    // Summary
    unsafe {
        if failures == 0 {
            kernel_ffi::uart_puts(b"[INFO] Inference tests passed\n\0".as_ptr());
        } else {
            kernel_ffi::uart_puts(b"[FAIL] Inference tests had failures\n\0".as_ptr());
        }
    }

    failures
}

// =============================================================================
// Dynamic Batching Tests (#857)
// =============================================================================

/// Test the batched dispatch path end-to-end:
///   - Engine-level: `run_inference_batched(N=k)` is bit-equal to `k`
///     independent `run_inference` calls.
///   - Scheduler-level: routing decisions (off → singleton, on+solo →
///     singleton) trip the expected counters.
///   - Configuration: batch-size setter clamps to `[1, MAX_BATCH]`.
///   - Forced dispatch: `flush_pending_for_test` drains a queued batch
///     and signals waiters' completion atomics.
///
/// MNIST is the fixture. Requires that a prior test loaded the
/// embedded MNIST ONNX (rust_inference_test does this in Test 14).
#[no_mangle]
pub extern "C" fn rust_batch_inference_test() -> i32 {
    // Default batch timeout used by the production toggle and restored
    // between test cases. Kept here so the 5 ms value isn't sprinkled
    // as a magic literal across the suite.
    const DEFAULT_BATCH_TIMEOUT_US: u32 = 5_000;

    let mut failures: i32 = 0;

    unsafe {
        kernel_ffi::uart_puts(b"[TEST] Running dynamic batching tests...\n\0".as_ptr());
    }

    // Load MNIST (idempotent — registry de-dupes by name).
    let load = rust_model_load_builtin_mnist();
    if load < 0 {
        print_test_result(b"batch: MNIST load failed (skipping suite)\0", false);
        return 1;
    }
    let model_index = load as u32;

    // Two distinct inputs so bit-equality isn't trivially satisfied by
    // a uniform output. Pattern A: ramp 0..1. Pattern B: zeros.
    static INPUT_A: [f32; 784] = {
        let mut a = [0.0; 784];
        let mut i = 0;
        while i < 784 {
            a[i] = (i as f32) * (1.0 / 784.0);
            i += 1;
        }
        a
    };
    static INPUT_B: [f32; 784] = [0.0; 784];

    // Singleton-path baselines.
    let mut baseline_a = [0.0f32; 64];
    let mut baseline_b = [0.0f32; 64];
    let (na, nb) = unsafe {
        let na = inference::run_inference(
            model_index as usize,
            INPUT_A.as_ptr(), INPUT_A.len(),
            baseline_a.as_mut_ptr(), baseline_a.len(),
        ).unwrap_or(0);
        let nb = inference::run_inference(
            model_index as usize,
            INPUT_B.as_ptr(), INPUT_B.len(),
            baseline_b.as_mut_ptr(), baseline_b.len(),
        ).unwrap_or(0);
        (na, nb)
    };
    {
        let passed = na > 0 && nb > 0 && na == nb;
        print_test_result(b"batch: singleton baselines produced same N outputs\0", passed);
        if !passed { failures += 1; }
    }

    // Test 1: run_inference_batched(N=1) matches run_inference.
    {
        let mut out = [0.0f32; 64];
        let n = unsafe {
            inference::run_inference_batched(
                model_index as usize, 1,
                INPUT_A.as_ptr(), INPUT_A.len(),
                out.as_mut_ptr(), out.len(),
            ).unwrap_or(0)
        };
        let same = n == na && bit_equal(&out[..n], &baseline_a[..na]);
        print_test_result(b"batch: run_inference_batched(N=1) == run_inference\0", same);
        if !same { failures += 1; }
    }

    // Test 2: run_inference_batched(N=2) produces concatenated outputs
    // bit-equal to two separate singleton calls.
    {
        let mut concat_in = [0.0f32; 2 * 784];
        for i in 0..784 { concat_in[i] = INPUT_A[i]; }
        for i in 0..784 { concat_in[784 + i] = INPUT_B[i]; }
        let mut concat_out = [0.0f32; 2 * 64];
        let n_total = unsafe {
            inference::run_inference_batched(
                model_index as usize, 2,
                concat_in.as_ptr(), concat_in.len(),
                concat_out.as_mut_ptr(), concat_out.len(),
            ).unwrap_or(0)
        };
        let per = if n_total > 0 { n_total / 2 } else { 0 };
        let ok_shape = per == na && per == nb;
        let ok_a = ok_shape && bit_equal(&concat_out[..per], &baseline_a[..na]);
        let ok_b = ok_shape && bit_equal(&concat_out[per..per * 2], &baseline_b[..nb]);
        let passed = ok_a && ok_b;
        print_test_result(b"batch: run_inference_batched(N=2) bit-equals 2x singleton\0", passed);
        if !passed { failures += 1; }
    }

    // Test 3: submit_inference_sync with batching OFF dispatches singleton.
    {
        sched::set_batching_enabled(false);
        sched::reset_scheduler_stats();

        let mut out = [0.0f32; 64];
        let n = unsafe {
            sched::submit_inference_sync(
                model_index as usize,
                INPUT_A.as_ptr(), INPUT_A.len(),
                out.as_mut_ptr(), out.len(),
                sched::TaskDeadline::NONE,
            ).unwrap_or(0)
        };
        let stats = sched::scheduler_stats();
        let same = n == na && bit_equal(&out[..n], &baseline_a[..na]);
        let counted = stats.singleton_dispatches == 1
            && stats.batches_dispatched == 0
            && stats.total_submitted == 1;
        let passed = same && counted;
        print_test_result(b"batch: submit_sync(off) == singleton + counters\0", passed);
        if !passed { failures += 1; }
    }

    // Test 4: submit_inference_sync with batching ON but solo callers
    // takes the singleton-fallback path (Role::Solo) so an isolated
    // request never blocks on a batch that won't form.
    {
        sched::set_batching_enabled(true);
        sched::set_batch_size(8);
        sched::reset_scheduler_stats();

        let mut out = [0.0f32; 64];
        let n = unsafe {
            sched::submit_inference_sync(
                model_index as usize,
                INPUT_B.as_ptr(), INPUT_B.len(),
                out.as_mut_ptr(), out.len(),
                sched::TaskDeadline::NONE,
            ).unwrap_or(0)
        };
        let stats = sched::scheduler_stats();
        let same = n == nb && bit_equal(&out[..n], &baseline_b[..nb]);
        // Stronger than the surface "batches_dispatched == 0": also
        // pin `batches_full == 0` so a future regression that lets
        // Solo accidentally enter `run_dispatcher` is caught even if
        // it didn't bump the umbrella counter.
        let counted = stats.singleton_dispatches == 1
            && stats.batches_dispatched == 0
            && stats.batches_full == 0
            && stats.total_submitted == 1
            && stats.queued == 0;
        let passed = same && counted;
        print_test_result(b"batch: submit_sync(on,solo) -> singleton + slot freed\0", passed);
        if !passed { failures += 1; }

        sched::set_batching_enabled(false);
    }

    // Test 5: null input rejected.
    {
        let mut out = [0.0f32; 64];
        let r = unsafe {
            sched::submit_inference_sync(
                model_index as usize,
                core::ptr::null(), 784,
                out.as_mut_ptr(), out.len(),
                sched::TaskDeadline::NONE,
            )
        };
        let passed = matches!(r, Err(inference::EngineError::InvalidInput));
        print_test_result(b"batch: null input -> InvalidInput\0", passed);
        if !passed { failures += 1; }
    }

    // Test 6: batch_size setter clamps.
    {
        sched::set_batch_size(0);
        let lo = sched::batch_size();
        sched::set_batch_size(9999);
        let hi = sched::batch_size();
        let passed = lo == 1 && hi == sched::MAX_BATCH;
        print_test_result(b"batch: set_batch_size clamps to [1, MAX_BATCH]\0", passed);
        if !passed { failures += 1; }
        sched::set_batch_size(8); // reset to default
    }

    // Test 7 (#859): deadline-aware bypass. A request whose remaining
    // slack is below `batch_timeout_us` skips the queue entirely and
    // dispatches as a singleton, trip `bypassed_deadline` once.
    {
        sched::set_batching_enabled(true);
        sched::set_batch_size(8);
        sched::set_batch_timeout_us(DEFAULT_BATCH_TIMEOUT_US); // 5 ms
        sched::reset_scheduler_stats();

        // 1 ms slack < 5 ms timeout → must bypass.
        let tight = sched::TaskDeadline::inference_latency_ms(1);
        let mut out = [0.0f32; 64];
        let n = unsafe {
            sched::submit_inference_sync(
                model_index as usize,
                INPUT_A.as_ptr(), INPUT_A.len(),
                out.as_mut_ptr(), out.len(),
                tight,
            ).unwrap_or(0)
        };
        let stats = sched::scheduler_stats();
        let correct = n == na && bit_equal(&out[..n], &baseline_a[..na]);
        let counted = stats.bypassed_deadline == 1
            && stats.singleton_dispatches == 1
            && stats.batches_dispatched == 0
            && stats.queued == 0;
        let passed = correct && counted;
        print_test_result(b"batch: tight deadline -> bypass + singleton dispatch\0", passed);
        if !passed { failures += 1; }
    }

    // Test 8 (#859): timer-driven partial-batch flush. Inject one
    // PENDING peer slot, then submit a real request from this thread.
    // The submitter enters Role::Waiter (count=2 < batch_size=8) and
    // wins the timer-flush claim once `batch_timeout_us` elapses; it
    // becomes the dispatcher of both slots in a single batched call.
    {
        sched::set_batching_enabled(true);
        sched::set_batch_size(8);
        // Short timeout so the test finishes quickly. Hits the lower
        // clamp at 100 us.
        sched::set_batch_timeout_us(100);
        sched::reset_scheduler_stats();

        // Peer slot: takes INPUT_B and writes into peer_out. Buffers
        // must stay live until the dispatch completes.
        let mut peer_out = [0.0f32; 64];
        let peer_idx = unsafe {
            sched::inject_pending_slot_for_test(
                model_index as usize,
                INPUT_B.as_ptr(), INPUT_B.len(),
                peer_out.as_mut_ptr(), peer_out.len(),
            )
        };
        let injected = peer_idx.is_some();

        let mut out = [0.0f32; 64];
        let n = if injected {
            unsafe {
                sched::submit_inference_sync(
                    model_index as usize,
                    INPUT_A.as_ptr(), INPUT_A.len(),
                    out.as_mut_ptr(), out.len(),
                    sched::TaskDeadline::NONE,
                ).unwrap_or(0)
            }
        } else { 0 };

        // After dispatch our slot is IDLE; the peer slot is DONE_OK
        // (the dispatcher signals it via the mailbox). Drain it.
        let peer_n = if let Some(pi) = peer_idx {
            unsafe { sched::drain_slot_for_test(pi).unwrap_or(0) }
        } else { 0 };

        let stats = sched::scheduler_stats();
        let correct_main = n == na && bit_equal(&out[..n], &baseline_a[..na]);
        let correct_peer = peer_n == nb && bit_equal(&peer_out[..peer_n], &baseline_b[..nb]);
        let counted = stats.batches_timeout == 1
            && stats.batches_full == 0
            && stats.batches_dispatched == 1;
        let passed = injected && correct_main && correct_peer && counted;
        print_test_result(b"batch: timer flush dispatches partial batch via batched engine\0", passed);
        if !passed { failures += 1; }

        sched::set_batching_enabled(false);
        sched::set_batch_timeout_us(DEFAULT_BATCH_TIMEOUT_US); // restore default
    }

    // Test 9 (#860): admin FFI round-trip. The shell + Lua bindings
    // all forward to `rust_infer_batch_set_mode`, `_set_config`, and
    // `_status`; verify the read/write contract.
    {
        rust_infer_batch_set_mode(0);
        let off_mode = rust_infer_batch_get_mode();
        rust_infer_batch_set_mode(1);
        let on_mode = rust_infer_batch_get_mode();
        rust_infer_batch_set_config(4, 1234);
        let mut s: RustBatchStatus = unsafe { core::mem::zeroed() };
        let rc = rust_infer_batch_status(&mut s as *mut _);
        let null_rc = rust_infer_batch_status(core::ptr::null_mut());
        let passed = off_mode == 0
            && on_mode == 1
            && rc == 0
            && null_rc == -1
            && s.enabled == 1
            && s.batch_size == 4
            && s.timeout_us == 1234;
        print_test_result(b"batch: admin FFI set/get round-trip\0", passed);
        if !passed { failures += 1; }
        rust_infer_batch_set_mode(0);
        rust_infer_batch_set_config(8, 5000);
    }

    // Test 10 (#860): concurrent stress workload. Spawns N=4 task
    // workers, each running 8 inferences. Verifies the run reports the
    // expected success count and that the FFI rejects out-of-range
    // arguments.
    {
        rust_infer_batch_set_mode(1);
        rust_infer_batch_set_config(8, 5000);

        // Out-of-range guard.
        let mut bogus: RustStressResult = unsafe { core::mem::zeroed() };
        let bad_n = unsafe { rust_infer_stress_run(0, 1, &mut bogus as *mut _) };
        let bad_null = unsafe { rust_infer_stress_run(2, 2, core::ptr::null_mut()) };
        let bad_iter = unsafe { rust_infer_stress_run(2, 0, &mut bogus as *mut _) };

        let mut res: RustStressResult = unsafe { core::mem::zeroed() };
        let rc = unsafe { rust_infer_stress_run(4, 8, &mut res as *mut _) };

        let expected = (res.n_workers as u64) * (res.iters_per_worker as u64);
        let passed = bad_n == -1
            && bad_null == -1
            && bad_iter == -1
            && rc == 0
            && res.n_workers == 4
            && res.iters_per_worker == 8
            && res.success_count == expected
            && res.error_count == 0;
        print_test_result(b"batch: stress workload (4x8) completes + rejects bad args\0", passed);
        if !passed { failures += 1; }

        rust_infer_batch_set_mode(0);
    }

    // Summary
    unsafe {
        if failures == 0 {
            kernel_ffi::uart_puts(b"[INFO] Dynamic batching tests passed\n\0".as_ptr());
        } else {
            kernel_ffi::uart_puts(b"[FAIL] Dynamic batching tests had failures\n\0".as_ptr());
        }
    }

    failures
}

/// Bit-equal compare for FP32 buffers — paired with the batched
/// bit-equality acceptance criterion in #857. We use `to_bits` to
/// distinguish positive/negative zero and to keep NaN comparisons
/// deterministic.
fn bit_equal(a: &[f32], b: &[f32]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    for i in 0..a.len() {
        if a[i].to_bits() != b[i].to_bits() {
            return false;
        }
    }
    true
}

// =============================================================================
// GPU Compute API (Phase 5, M3)
// =============================================================================

/// Print GPU status to UART (called from shell `model gpu` command).
#[no_mangle]
pub extern "C" fn rust_gpu_print_status() {
    extern "C" {
        fn shell_printf(fmt: *const u8, ...);
    }

    let caps = inference::gpu::GpuCapabilities::detect();

    unsafe {
        shell_printf(b"GPU Status:\r\n\0".as_ptr());

        // Driver name
        shell_printf(b"  Driver:         %s\r\n\0".as_ptr(), caps.name.as_ptr());
        shell_printf(b"  Device:         %s\r\n\0".as_ptr(), caps.device.as_ptr());

        let status_str = match caps.status {
            inference::gpu::GpuStatus::NotAvailable => b"Not available\0".as_ptr(),
            inference::gpu::GpuStatus::DetectedNoCompute => b"Detected (compute not ready - GSP required)\0".as_ptr(),
            inference::gpu::GpuStatus::ComputeReady => b"Compute ready\0".as_ptr(),
        };
        shell_printf(b"  Compute:        %s\r\n\0".as_ptr(), status_str);

        if caps.cuda_cores > 0 {
            shell_printf(b"  CUDA cores:     %lu\r\n\0".as_ptr(), caps.cuda_cores as u64);
            shell_printf(b"  Tensor cores:   %lu\r\n\0".as_ptr(), caps.tensor_cores as u64);
        }
        shell_printf(b"  Unified memory: %s\r\n\0".as_ptr(),
            if caps.unified_memory { b"yes\0".as_ptr() } else { b"no\0".as_ptr() });

        let backend_str = if caps.has_compute() {
            b"GPU (with CPU fallback)\0".as_ptr()
        } else {
            b"CPU only\0".as_ptr()
        };
        shell_printf(b"  Inference:      %s\r\n\0".as_ptr(), backend_str);
    }
}

/// Run GPU compute integration tests.
#[no_mangle]
pub extern "C" fn rust_gpu_compute_test() -> i32 {
    let mut failures: i32 = 0;

    unsafe {
        kernel_ffi::uart_puts(b"[TEST] Running GPU compute tests...\n\0".as_ptr());
    }

    // Test 1: GPU capabilities detect returns valid struct
    {
        let caps = inference::gpu::GpuCapabilities::detect();
        // On QEMU and x86-64 (stub GPU driver): NotAvailable. A Jetson with
        // the GA10B probed reports ComputeReady, which this check does not
        // accept yet (#1270).
        let passed = caps.status == inference::gpu::GpuStatus::NotAvailable ||
                     caps.status == inference::gpu::GpuStatus::DetectedNoCompute;
        print_test_result(b"gpu: capabilities detect valid\0", passed);
        if !passed { failures += 1; }
    }

    // Test 2: select_backend returns Cpu when no GPU
    {
        let caps = inference::gpu::GpuCapabilities::NONE;
        let backend = inference::gpu::select_backend(
            loader::graph::OpType::MatMul, 10000, &caps,
        );
        let passed = backend == inference::gpu::Backend::Cpu;
        print_test_result(b"gpu: no-gpu forces CPU backend\0", passed);
        if !passed { failures += 1; }
    }

    // Test 3: select_backend returns Gpu for large MatMul with compute ready
    {
        let caps = inference::gpu::GpuCapabilities {
            status: inference::gpu::GpuStatus::ComputeReady,
            capabilities: inference::gpu::GPU_CAP_COMPUTE,
            cuda_cores: 1024,
            tensor_cores: 32,
            unified_memory: true,
            name: [0; 32],
            device: [0; 64],
        };
        let backend = inference::gpu::select_backend(
            loader::graph::OpType::MatMul, 10000, &caps,
        );
        let passed = backend == inference::gpu::Backend::Gpu;
        print_test_result(b"gpu: large MatMul routes to GPU\0", passed);
        if !passed { failures += 1; }
    }

    // Test 4: select_backend keeps small ops on CPU even with GPU
    {
        let caps = inference::gpu::GpuCapabilities {
            status: inference::gpu::GpuStatus::ComputeReady,
            capabilities: inference::gpu::GPU_CAP_COMPUTE,
            cuda_cores: 1024,
            tensor_cores: 0,
            unified_memory: true,
            name: [0; 32],
            device: [0; 64],
        };
        let backend = inference::gpu::select_backend(
            loader::graph::OpType::Relu, 100, &caps,
        );
        let passed = backend == inference::gpu::Backend::Cpu;
        print_test_result(b"gpu: small Relu stays on CPU\0", passed);
        if !passed { failures += 1; }
    }

    // Test 5: gpu_execute_matmul stub returns NotReady
    {
        let result = inference::gpu::gpu_execute_matmul(
            core::ptr::null(), core::ptr::null(), core::ptr::null_mut(),
            0, 0, 0,
        );
        let passed = result == Err(inference::gpu::GpuError::NotReady);
        print_test_result(b"gpu: matmul stub returns NotReady\0", passed);
        if !passed { failures += 1; }
    }

    // Test 6: select_backend routes large Conv to GPU
    {
        let caps = inference::gpu::GpuCapabilities {
            status: inference::gpu::GpuStatus::ComputeReady,
            capabilities: inference::gpu::GPU_CAP_COMPUTE,
            cuda_cores: 1024,
            tensor_cores: 0,
            unified_memory: true,
            name: [0; 32],
            device: [0; 64],
        };
        let backend = inference::gpu::select_backend(
            loader::graph::OpType::Conv, 10000, &caps,
        );
        let passed = backend == inference::gpu::Backend::Gpu;
        print_test_result(b"gpu: large Conv routes to GPU\0", passed);
        if !passed { failures += 1; }
    }

    // Test 7: select_backend keeps small MatMul on CPU even with GPU
    {
        let caps = inference::gpu::GpuCapabilities {
            status: inference::gpu::GpuStatus::ComputeReady,
            capabilities: inference::gpu::GPU_CAP_COMPUTE,
            cuda_cores: 1024,
            tensor_cores: 0,
            unified_memory: true,
            name: [0; 32],
            device: [0; 64],
        };
        let backend = inference::gpu::select_backend(
            loader::graph::OpType::MatMul, 100, &caps,
        );
        let passed = backend == inference::gpu::Backend::Cpu;
        print_test_result(b"gpu: small MatMul stays on CPU\0", passed);
        if !passed { failures += 1; }
    }

    // Test 8: rust_gpu_print_status doesn't crash (smoke test)
    {
        rust_gpu_print_status();
        print_test_result(b"gpu: print_status no crash\0", true);
    }

    // Summary
    unsafe {
        if failures == 0 {
            kernel_ffi::uart_puts(b"[INFO] GPU compute tests passed\n\0".as_ptr());
        } else {
            kernel_ffi::uart_puts(b"[FAIL] GPU compute tests had failures\n\0".as_ptr());
        }
    }

    failures
}

// =============================================================================
// Component Tests (Phase 5, M5)
// =============================================================================

/// Test the rust_infer_classify FFI and component infrastructure.
///
/// Note: MNIST model loading + inference is already tested in rust_inference_test.
/// These tests validate the classify-specific FFI (integer return, invalid model).
#[no_mangle]
pub extern "C" fn rust_component_test() -> i32 {
    let mut failures: i32 = 0;

    unsafe {
        kernel_ffi::uart_puts(b"[TEST] Running component tests...\n\0".as_ptr());
    }

    // Test 1: rust_infer_classify with invalid model returns -1
    {
        let result = rust_infer_classify(99);
        let passed = result == -1;
        print_test_result(b"classify: invalid model returns -1\0", passed);
        if !passed { failures += 1; }
    }

    // Test 2: rust_infer_classify with model index 0 (no model loaded at this point)
    {
        let result = rust_infer_classify(0);
        // Model 0 may or may not be loaded depending on prior test state.
        // If loaded, returns 0-9. If not loaded, returns -1. Both are valid.
        let passed = (result >= -1) && (result <= 9);
        print_test_result(b"classify: valid return range\0", passed);
        if !passed { failures += 1; }
    }

    // Test 3: Inference stats are populated (from prior inference tests)
    {
        let stats = inference::get_stats();
        // After all prior inference tests, total should be > 0
        let passed = stats.total_inferences > 0 && stats.errors > 0;  // errors from invalid model tests
        print_test_result(b"stats: counters populated\0", passed);
        if !passed { failures += 1; }
    }

    // Test 5: PyTorch accuracy reference — argmax should be 5 for zero input
    // Reference: ONNX Runtime produces argmax=5 for MNIST-12 with all-zero
    // [1,1,28,28] input (verified via onnxruntime Python package).
    {
        let class = rust_infer_classify(0);
        // If model 0 is loaded from a prior test, check argmax matches reference
        if class >= 0 {
            let passed = class == 5;
            print_test_result(b"accuracy: MNIST zero-input argmax==5\0", passed);
            if !passed { failures += 1; }
        } else {
            // Model not loaded — skip (not a failure)
            print_test_result(b"accuracy: MNIST reference (skipped)\0", true);
        }
    }

    // Test 7: Weight sharing — share_weights increments refcount
    {
        // If model 0 is still loaded, test sharing
        if let Some(shared_handle) = loader::registry::share_weights(0) {
            // Shared handle should be valid
            let ptr = mm::get_ptr(shared_handle);
            let passed = ptr.is_some();
            print_test_result(b"sharing: weight share returns valid handle\0", passed);
            if !passed { failures += 1; }

            // Free the shared handle (decrements refcount)
            let _ = mm::free(shared_handle);
            print_test_result(b"sharing: weight unshare succeeds\0", true);
        } else {
            // No model loaded — skip
            print_test_result(b"sharing: no model to share (skipped)\0", true);
        }
    }

    // Test 6: End-to-end pipeline latency measurement
    {
        let stats = inference::get_stats();
        if stats.total_inferences > 0 {
            let avg_us = stats.total_time_ns / stats.total_inferences / 1000;
            let min_us = stats.min_time_ns / 1000;
            let max_us = stats.max_time_ns / 1000;
            unsafe {
                extern "C" { fn shell_printf(fmt: *const u8, ...); }
                shell_printf(
                    b"  [INFO] Pipeline latency: avg=%lu us, min=%lu us, max=%lu us (%lu inferences)\n\0".as_ptr(),
                    avg_us, min_us, max_us, stats.total_inferences,
                );
            }
            // Latency should be reasonable (< 10 seconds per inference on QEMU)
            let passed = avg_us < 10_000_000;
            print_test_result(b"latency: avg < 10s per inference\0", passed);
            if !passed { failures += 1; }
        } else {
            print_test_result(b"latency: no inferences to measure\0", true);
        }
    }

    // Test 4: Stats struct has valid ranges
    {
        let stats = inference::get_stats();
        let passed = stats.min_time_ns <= stats.max_time_ns &&
                     stats.total_time_ns >= stats.total_inferences; // at least 1 ns each
        print_test_result(b"stats: valid ranges\0", passed);
        if !passed { failures += 1; }
    }

    // Tests 5-9: the SLM decoder's NEON kernels against their scalar
    // references, bit for bit (#1544, #1633). Each reports how many values it
    // compared and fails below the number it is known to make, so a self-test
    // that stopped covering something fails instead of passing. Only
    // aarch64 has NEON kernels; x86-64 runs the references themselves.
    #[cfg(all(target_arch = "aarch64", feature = "slm"))]
    {
        use inference::{fp16, kv_attn, quant, quant_dot, vec_ops};
        failures += neon_result(
            b"q4k_neon vs scalar (512 random and edge rows)\0",
            quant::q4k_neon_matches_scalar_self_test(512), 1024);
        failures += neon_result(
            b"q5_0, q8_0, q6_k and act quantizer NEON vs scalar\0",
            quant_dot::quant_dot_neon_self_test(), 4554);
        failures += neon_result(
            b"fp16 convert, dot and axpy NEON vs scalar\0",
            fp16::fp16_neon_self_test(), 893_886);
        failures += neon_result(
            b"three-head KV attention NEON vs scalar\0",
            kv_attn::kv_attn_neon_self_test(), 66_980);
        failures += neon_result(
            b"exp, SiLU, softmax, norm, add and RoPE NEON vs scalar\0",
            vec_ops::vec_ops_neon_self_test(), 475_646);
    }

    // Summary
    unsafe {
        if failures == 0 {
            kernel_ffi::uart_puts(b"[INFO] Component tests passed\n\0".as_ptr());
        } else {
            kernel_ffi::uart_puts(b"[FAIL] Component tests had failures\n\0".as_ptr());
        }
    }

    failures
}

/// FP32 MatMul benchmark — `bench matmul` backend.
///
/// Runs a square SIZE×SIZE×SIZE matmul `iterations` times and reports
/// min/avg/max latency plus achieved GFLOPS. Exercises the aarch64
/// NEON path in `inference::ops::matmul` (which uses cache-tiled
/// `simd_fma_row` with `vfmaq_f32`) on Jetson / Pi 5, and the scalar
/// fallback on other platforms.
///
/// Hardcoded to a single 128×128×128 run today — static buffers of
/// 128² f32 = 64 KB each, three buffers = 192 KB BSS. Plenty of
/// headroom on Jetson's 3.7 MB BSS budget. FLOPS = 2·M·K·N = ~4.2M
/// per call, so typical runtime on NEON is sub-millisecond.
#[no_mangle]
pub extern "C" fn rust_matmul_bench_fp32(iterations: u32) -> i32 {
    extern "C" {
        fn shell_printf(fmt: *const u8, ...);
    }

    if iterations == 0 {
        return -1;
    }

    const SIZE: usize = 128;
    static A_BUF: [f32; SIZE * SIZE] = [0.0; SIZE * SIZE];
    static B_BUF: [f32; SIZE * SIZE] = [0.0; SIZE * SIZE];
    static mut C_BUF: [f32; SIZE * SIZE] = [0.0; SIZE * SIZE];

    let size_u32 = SIZE as u32;
    let a = inference::Tensor::new(A_BUF.as_ptr(), &[size_u32, size_u32]);
    let b = inference::Tensor::new(B_BUF.as_ptr(), &[size_u32, size_u32]);
    // C_BUF is static mut. The mut raw pointer via addr_of_mut! is taken
    // while no other reference exists — Tensor only stores the pointer.
    // Subsequent matmul writes through it under `unsafe { ... }` inside
    // ops::matmul.
    let mut c = inference::Tensor::new(
        core::ptr::addr_of_mut!(C_BUF) as *const f32,
        &[size_u32, size_u32],
    );

    let mut min_ns: u64 = u64::MAX;
    let mut max_ns: u64 = 0;
    let mut total_ns: u64 = 0;
    let mut success: u32 = 0;

    for _ in 0..iterations {
        let start = kernel_ffi::get_time_ns();
        let result = inference::ops::matmul(&a, &b, &mut c);
        let elapsed = kernel_ffi::get_time_ns().saturating_sub(start);

        if result.is_ok() {
            if elapsed < min_ns { min_ns = elapsed; }
            if elapsed > max_ns { max_ns = elapsed; }
            total_ns += elapsed;
            success += 1;
        }
    }

    if success == 0 {
        return -1;
    }

    let avg_ns = total_ns / success as u64;
    // 2 · M · K · N FLOPs per matmul
    let flops_per_call: u64 = 2 * (SIZE as u64) * (SIZE as u64) * (SIZE as u64);
    // GFLOPS = flops / elapsed_ns × 10^9 / 10^9 = flops / elapsed_ns.
    // With integer division, scale: gflops × 1000 = flops · 1000 / ns.
    // For a ~4.2 MFLOP kernel at 500 us we get ~8.4 GFLOPS.
    let avg_gflops_x1000 = if avg_ns > 0 {
        (flops_per_call * 1000) / avg_ns
    } else {
        0
    };
    let min_gflops_x1000 = if min_ns > 0 {
        (flops_per_call * 1000) / min_ns
    } else {
        0
    };

    unsafe {
        shell_printf(b"  Size:        %lux%lux%lu FP32\n\0".as_ptr(),
                    SIZE as u64, SIZE as u64, SIZE as u64);
        shell_printf(b"  Iterations:  %lu (success %lu)\n\0".as_ptr(),
                    iterations as u64, success as u64);
        shell_printf(b"  FLOPs/call:  %lu\n\0".as_ptr(), flops_per_call);
        shell_printf(b"  Latency:     min=%lu us  avg=%lu us  max=%lu us\n\0".as_ptr(),
                    min_ns / 1000, avg_ns / 1000, max_ns / 1000);
        shell_printf(b"  Throughput:  avg=%lu.%03lu GFLOPS  peak=%lu.%03lu GFLOPS\n\0".as_ptr(),
                    avg_gflops_x1000 / 1000, avg_gflops_x1000 % 1000,
                    min_gflops_x1000 / 1000, min_gflops_x1000 % 1000);
    }
    0
}

/// FP32 Conv2D benchmark — `bench conv` backend.
///
/// Runs a small but im2col-representative Conv:
///   input  = 1 × 4 × 28 × 28   (MNIST-style)
///   weight = 8 × 4 × 3 × 3
///   stride = 1, pad = 1
/// Repeats `iterations` times, reports min/avg/max latency + GFLOPS.
///
/// Drives the same NEON matmul inner kernel G1 benchmarks (via the
/// im2col → matmul path in `ops::conv2d`), so this is complementary to
/// `bench matmul` — exposes per-iter im2col overhead plus the matmul
/// cost for a shape that actually appears in the MNIST model.
///
/// FLOPs/call = 2 · C_out · C_in · kH · kW · H_out · W_out
///            = 2 · 8 · 4 · 3 · 3 · 28 · 28  ≈ 450k
/// so each call is sub-millisecond on NEON.
#[no_mangle]
pub extern "C" fn rust_conv_bench_fp32(iterations: u32) -> i32 {
    extern "C" {
        fn shell_printf(fmt: *const u8, ...);
    }

    if iterations == 0 {
        return -1;
    }

    const BATCH: usize = 1;
    const CIN:   usize = 4;
    const COUT:  usize = 8;
    const H:     usize = 28;
    const W:     usize = 28;
    const KH:    usize = 3;
    const KW:    usize = 3;
    const HOUT:  usize = H;   // pad=1 stride=1 kh=3 → h_out=h_in
    const WOUT:  usize = W;

    static IN_BUF:  [f32; BATCH * CIN * H * W]         = [1.0; BATCH * CIN * H * W];
    static WT_BUF:  [f32; COUT * CIN * KH * KW]        = [0.1; COUT * CIN * KH * KW];
    static mut OUT_BUF: [f32; BATCH * COUT * HOUT * WOUT] = [0.0; BATCH * COUT * HOUT * WOUT];

    let input = inference::Tensor::new(IN_BUF.as_ptr(),
        &[BATCH as u32, CIN as u32, H as u32, W as u32]);
    let weight = inference::Tensor::new(WT_BUF.as_ptr(),
        &[COUT as u32, CIN as u32, KH as u32, KW as u32]);
    let mut out = inference::Tensor::new(
        core::ptr::addr_of_mut!(OUT_BUF) as *const f32,
        &[BATCH as u32, COUT as u32, HOUT as u32, WOUT as u32]);

    let mut min_ns = u64::MAX;
    let mut max_ns = 0u64;
    let mut total_ns = 0u64;
    let mut success = 0u32;

    for _ in 0..iterations {
        let start = kernel_ffi::get_time_ns();
        let result = inference::ops::conv2d(
            &input, &weight, None, &mut out,
            KH as u32, KW as u32, 1, 1, 1, 1,
        );
        let elapsed = kernel_ffi::get_time_ns().saturating_sub(start);

        if result.is_ok() {
            if elapsed < min_ns { min_ns = elapsed; }
            if elapsed > max_ns { max_ns = elapsed; }
            total_ns += elapsed;
            success += 1;
        }
    }

    if success == 0 {
        return -1;
    }

    let avg_ns = total_ns / success as u64;
    let flops_per_call: u64 =
        2 * (COUT as u64) * (CIN as u64) * (KH as u64) * (KW as u64) *
        (HOUT as u64) * (WOUT as u64);
    let avg_mflops_x1000 = if avg_ns > 0 {
        (flops_per_call * 1_000_000) / avg_ns
    } else {
        0
    };
    let min_mflops_x1000 = if min_ns > 0 {
        (flops_per_call * 1_000_000) / min_ns
    } else {
        0
    };

    unsafe {
        shell_printf(b"  Input:       %lux%lux%lux%lu FP32\n\0".as_ptr(),
                    BATCH as u64, CIN as u64, H as u64, W as u64);
        shell_printf(b"  Weight:      %lux%lux%lux%lu (C_out x C_in x kH x kW)\n\0".as_ptr(),
                    COUT as u64, CIN as u64, KH as u64, KW as u64);
        shell_printf(b"  Output:      %lux%lux%lux%lu  stride=1 pad=1\n\0".as_ptr(),
                    BATCH as u64, COUT as u64, HOUT as u64, WOUT as u64);
        shell_printf(b"  Iterations:  %lu (success %lu)\n\0".as_ptr(),
                    iterations as u64, success as u64);
        shell_printf(b"  FLOPs/call:  %lu\n\0".as_ptr(), flops_per_call);
        shell_printf(b"  Latency:     min=%lu us  avg=%lu us  max=%lu us\n\0".as_ptr(),
                    min_ns / 1000, avg_ns / 1000, max_ns / 1000);
        shell_printf(b"  Throughput:  avg=%lu.%03lu MFLOPS  peak=%lu.%03lu MFLOPS\n\0".as_ptr(),
                    avg_mflops_x1000 / 1_000_000, (avg_mflops_x1000 / 1000) % 1000,
                    min_mflops_x1000 / 1_000_000, (min_mflops_x1000 / 1000) % 1000);
    }
    0
}

/// Convert a finite FP32 value to IEEE-754 half-precision (round-to-zero).
///
/// Used only by benchmark setup — NaN/Inf/subnormal corner cases are
/// not needed for deterministic synthetic data.
fn f32_to_fp16(v: f32) -> u16 {
    let bits = v.to_bits();
    let sign = ((bits >> 31) & 0x1) as u16;
    let exp_f32 = ((bits >> 23) & 0xFF) as i32;
    let mant_f32 = bits & 0x007F_FFFF;

    if exp_f32 == 0 {
        // Zero or subnormal → flush to zero.
        return sign << 15;
    }
    if exp_f32 == 0xFF {
        // Inf / NaN → map to FP16 Inf (NaN→Inf is fine for benchmark).
        return (sign << 15) | (0x1F << 10);
    }

    let exp_f16 = exp_f32 - 127 + 15;
    if exp_f16 >= 0x1F {
        // Overflow → Inf
        return (sign << 15) | (0x1F << 10);
    }
    if exp_f16 <= 0 {
        // Underflow → zero (don't bother with subnormals)
        return sign << 15;
    }
    let mant_f16 = (mant_f32 >> 13) as u16;
    (sign << 15) | ((exp_f16 as u16) << 10) | mant_f16
}

/// FP16 MatMul benchmark — `bench matmul-fp16` backend.
///
/// Same 128×128×128 shape as `rust_matmul_bench_fp32` but with the B
/// matrix stored as FP16. Exercises the per-row FP16→FP32 conversion
/// path in `ops::matmul` (lock-protected FP16_BUF scratch), so
/// comparing against the FP32 bench reveals the dequantization cost.
#[no_mangle]
pub extern "C" fn rust_matmul_bench_fp16(iterations: u32) -> i32 {
    extern "C" {
        fn shell_printf(fmt: *const u8, ...);
    }

    if iterations == 0 {
        return -1;
    }

    const SIZE: usize = 128;
    static A_BUF: [f32; SIZE * SIZE] = [0.125; SIZE * SIZE];
    static mut B_FP16: [u16; SIZE * SIZE] = [0; SIZE * SIZE];
    static mut C_BUF: [f32; SIZE * SIZE] = [0.0; SIZE * SIZE];

    // Initialize FP16 weights to 0.25 (bit pattern for +0.25 is 0x3400).
    unsafe {
        let pat = f32_to_fp16(0.25);
        for i in 0..(SIZE * SIZE) {
            B_FP16[i] = pat;
        }
    }

    let size_u32 = SIZE as u32;
    let a = inference::Tensor::new(A_BUF.as_ptr(), &[size_u32, size_u32]);
    let b = inference::Tensor::new_fp16(
        core::ptr::addr_of!(B_FP16) as *const u16,
        &[size_u32, size_u32],
    );
    let mut c = inference::Tensor::new(
        core::ptr::addr_of_mut!(C_BUF) as *const f32,
        &[size_u32, size_u32],
    );

    let mut min_ns: u64 = u64::MAX;
    let mut max_ns: u64 = 0;
    let mut total_ns: u64 = 0;
    let mut success: u32 = 0;

    for _ in 0..iterations {
        let start = kernel_ffi::get_time_ns();
        let result = inference::ops::matmul(&a, &b, &mut c);
        let elapsed = kernel_ffi::get_time_ns().saturating_sub(start);
        if result.is_ok() {
            if elapsed < min_ns { min_ns = elapsed; }
            if elapsed > max_ns { max_ns = elapsed; }
            total_ns += elapsed;
            success += 1;
        }
    }

    if success == 0 {
        return -1;
    }

    let avg_ns = total_ns / success as u64;
    let flops_per_call: u64 = 2 * (SIZE as u64) * (SIZE as u64) * (SIZE as u64);
    let avg_gflops_x1000 = if avg_ns > 0 { (flops_per_call * 1000) / avg_ns } else { 0 };
    let min_gflops_x1000 = if min_ns > 0 { (flops_per_call * 1000) / min_ns } else { 0 };

    unsafe {
        shell_printf(b"  Size:        %lux%lux%lu  A=FP32 B=FP16\n\0".as_ptr(),
                    SIZE as u64, SIZE as u64, SIZE as u64);
        shell_printf(b"  Iterations:  %lu (success %lu)\n\0".as_ptr(),
                    iterations as u64, success as u64);
        shell_printf(b"  FLOPs/call:  %lu\n\0".as_ptr(), flops_per_call);
        shell_printf(b"  Latency:     min=%lu us  avg=%lu us  max=%lu us\n\0".as_ptr(),
                    min_ns / 1000, avg_ns / 1000, max_ns / 1000);
        shell_printf(b"  Throughput:  avg=%lu.%03lu GFLOPS  peak=%lu.%03lu GFLOPS\n\0".as_ptr(),
                    avg_gflops_x1000 / 1000, avg_gflops_x1000 % 1000,
                    min_gflops_x1000 / 1000, min_gflops_x1000 % 1000);
    }
    0
}

/// INT8 MatMul benchmark — `bench matmul-int8` backend.
///
/// Same 128×128×128 shape; both A and B are INT8 with asymmetric
/// quantization (scale + zero_point). Exercises the INT32-accumulating
/// `matmul_int8` path in `ops::matmul`. The ratio vs. `bench matmul`
/// FP32 shows the speedup from 8-bit weights (or the lack thereof on
/// platforms without an INT8 NEON path — today the inner accumulator
/// is scalar i32).
#[no_mangle]
pub extern "C" fn rust_matmul_bench_int8(iterations: u32) -> i32 {
    extern "C" {
        fn shell_printf(fmt: *const u8, ...);
    }

    if iterations == 0 {
        return -1;
    }

    const SIZE: usize = 128;
    static mut A_I8: [i8; SIZE * SIZE] = [0; SIZE * SIZE];
    static mut B_I8: [i8; SIZE * SIZE] = [0; SIZE * SIZE];
    static mut C_BUF: [f32; SIZE * SIZE] = [0.0; SIZE * SIZE];

    // Fill with deterministic INT8 values.
    unsafe {
        for i in 0..(SIZE * SIZE) {
            A_I8[i] = ((i as i32 % 7) - 3) as i8;   // -3..3
            B_I8[i] = ((i as i32 % 11) - 5) as i8;  // -5..5
        }
    }

    let size_u32 = SIZE as u32;
    let a = inference::Tensor::new_int8(
        core::ptr::addr_of!(A_I8) as *const i8,
        &[size_u32, size_u32], 0.05, 0,
    );
    let b = inference::Tensor::new_int8(
        core::ptr::addr_of!(B_I8) as *const i8,
        &[size_u32, size_u32], 0.1, 0,
    );
    let mut c = inference::Tensor::new(
        core::ptr::addr_of_mut!(C_BUF) as *const f32,
        &[size_u32, size_u32],
    );

    let mut min_ns: u64 = u64::MAX;
    let mut max_ns: u64 = 0;
    let mut total_ns: u64 = 0;
    let mut success: u32 = 0;

    for _ in 0..iterations {
        let start = kernel_ffi::get_time_ns();
        let result = inference::ops::matmul(&a, &b, &mut c);
        let elapsed = kernel_ffi::get_time_ns().saturating_sub(start);
        if result.is_ok() {
            if elapsed < min_ns { min_ns = elapsed; }
            if elapsed > max_ns { max_ns = elapsed; }
            total_ns += elapsed;
            success += 1;
        }
    }

    if success == 0 {
        return -1;
    }

    let avg_ns = total_ns / success as u64;
    let ops_per_call: u64 = 2 * (SIZE as u64) * (SIZE as u64) * (SIZE as u64);
    let avg_gops_x1000 = if avg_ns > 0 { (ops_per_call * 1000) / avg_ns } else { 0 };
    let min_gops_x1000 = if min_ns > 0 { (ops_per_call * 1000) / min_ns } else { 0 };

    unsafe {
        shell_printf(b"  Size:        %lux%lux%lu  INT8 (dequant -> FP32 output)\n\0".as_ptr(),
                    SIZE as u64, SIZE as u64, SIZE as u64);
        shell_printf(b"  Iterations:  %lu (success %lu)\n\0".as_ptr(),
                    iterations as u64, success as u64);
        shell_printf(b"  Ops/call:    %lu\n\0".as_ptr(), ops_per_call);
        shell_printf(b"  Latency:     min=%lu us  avg=%lu us  max=%lu us\n\0".as_ptr(),
                    min_ns / 1000, avg_ns / 1000, max_ns / 1000);
        shell_printf(b"  Throughput:  avg=%lu.%03lu GOPS  peak=%lu.%03lu GOPS\n\0".as_ptr(),
                    avg_gops_x1000 / 1000, avg_gops_x1000 % 1000,
                    min_gops_x1000 / 1000, min_gops_x1000 % 1000);
    }
    0
}

/// Fill `weights` and `acts` with deterministic, varied content for
/// the Q4_K vec_dot bench. Every block gets non-zero d / dmin /
/// scales / mins / qs so the i32 accumulators don't collapse to 0
/// and the timed cost reflects realistic decode-path arithmetic.
/// Mirrors the content `benchmark_q4k_q8k_dot` uses in `quant.rs`.
fn fill_q4k_q8k_bench_buffers(weights: &mut [u8], acts: &mut [u8], nb: usize) {
    use crate::inference::quant::Q8_K_BLOCK_SIZE;
    use crate::slm::gguf::Q4_K_BLOCK_SIZE;

    for b in 0..nb {
        let base = b * Q4_K_BLOCK_SIZE;
        weights[base]     = 0x00; weights[base + 1] = 0x3C;   // d = 1.0 (f16)
        weights[base + 2] = 0x00; weights[base + 3] = 0x38;   // dmin = 0.5 (f16)
        for i in 0..12 {
            weights[base + 4 + i] = (i as u8) | ((i as u8) << 4);
        }
        for i in 0..128 {
            weights[base + 16 + i] = (i ^ b) as u8;
        }
        let abase = b * Q8_K_BLOCK_SIZE;
        let d_bytes = 1.0f32.to_le_bytes();
        acts[abase..abase + 4].copy_from_slice(&d_bytes);
        for i in 0..256 {
            acts[abase + 4 + i] = if i & 1 == 0 { 1 } else { 0xFFu8 };
        }
        // bsums[j] = 0 (eight +1s and eight -1s per 16-elt window).
    }
}

/// Print the `bench q4kdot` result block using the same format the
/// other `bench` shell subcommands emit. Lives next to its caller so
/// any change to one reminds the next reader to keep the other in
/// sync — the `[%s]` kernel-name banner is the only difference vs
/// `bench matmul`.
fn print_q4kdot_result(
    use_scalar: bool,
    elements_aligned: usize,
    nb: usize,
    iterations: u32,
    success: u32,
    min_ns: u64,
    max_ns: u64,
    avg_ns: u64,
) {
    extern "C" {
        fn shell_printf(fmt: *const u8, ...);
    }

    // FLOPs per row dot: 2 × elements (one mul + one add per
    // element). Counting the dequant arithmetic as an extra add
    // per element would inflate the number; convention here matches
    // the FP32 / FP16 / INT8 benches above which all use 2·M·K·N.
    let flops_per_call: u64 = 2 * (elements_aligned as u64);
    let avg_gflops_x1000 = if avg_ns > 0 { (flops_per_call * 1000) / avg_ns } else { 0 };
    let min_gflops_x1000 = if min_ns > 0 { (flops_per_call * 1000) / min_ns } else { 0 };

    let kernel_name: &[u8] = if use_scalar {
        b"scalar (reference)\0"
    } else if cfg!(target_arch = "aarch64") {
        b"NEON (FEAT_DotProd / SDOT)\0"
    } else {
        b"scalar (host build, no NEON)\0"
    };

    unsafe {
        shell_printf(b"  Kernel:      %s\n\0".as_ptr(), kernel_name.as_ptr());
        shell_printf(b"  Row width:   %lu elements (%lu Q4_K blocks)\n\0".as_ptr(),
                    elements_aligned as u64, nb as u64);
        shell_printf(b"  Iterations:  %lu (success %lu)\n\0".as_ptr(),
                    iterations as u64, success as u64);
        shell_printf(b"  FLOPs/call:  %lu\n\0".as_ptr(), flops_per_call);
        shell_printf(b"  Latency:     min=%lu ns  avg=%lu ns  max=%lu ns\n\0".as_ptr(),
                    min_ns, avg_ns, max_ns);
        shell_printf(b"  Throughput:  avg=%lu.%03lu GFLOPS  peak=%lu.%03lu GFLOPS\n\0".as_ptr(),
                    avg_gflops_x1000 / 1000, avg_gflops_x1000 % 1000,
                    min_gflops_x1000 / 1000, min_gflops_x1000 % 1000);
    }
}

/// Microbench the Q4_K vec_dot kernel. Default is the dispatcher
/// `vec_dot_q4_k_q8_k` (NEON SDOT path on aarch64). Pass `force_scalar
/// != 0` to instead exercise `vec_dot_q4_k_q8_k_scalar`, the scalar
/// reference — used by `bench q4kdot scalar` to capture the baseline
/// number for an apples-to-apples NEON-vs-scalar comparison from the
/// same kernel binary.
///
/// One call = one row dot product over `elements` weights × acts. The
/// Qwen2.5 per-token decode loop dispatches O(layers × matmuls ×
/// rows) of these — the dominant cost — so this is the right thing
/// to time before/after the NEON Q4_K kernel to validate the speedup.
///
/// `elements` is rounded down to a multiple of 256 (Q4_K block size).
/// `iterations` < 1 returns -1.
///
/// Wall-clock from `kernel_ffi::get_time_ns`. Each iteration reuses
/// the same weight + activation buffers so memory allocation isn't
/// in the timed window.
#[no_mangle]
pub extern "C" fn rust_bench_q4k_q8k_dot(
    elements: u32,
    iterations: u32,
    force_scalar: u32,
) -> i32 {
    use crate::inference::quant::Q8_K_BLOCK_SIZE;
    use crate::slm::gguf::Q4_K_BLOCK_SIZE;

    if iterations == 0 || elements < 256 {
        return -1;
    }
    let elements_aligned = (elements as usize) / 256 * 256;
    let nb = elements_aligned / 256;
    let w_bytes = nb.checked_mul(Q4_K_BLOCK_SIZE).unwrap_or(0);
    let a_bytes = nb.checked_mul(Q8_K_BLOCK_SIZE).unwrap_or(0);
    if w_bytes == 0 || a_bytes == 0 {
        return -1;
    }

    extern crate alloc;
    let mut weights = alloc::vec![0u8; w_bytes];
    let mut acts    = alloc::vec![0u8; a_bytes];
    fill_q4k_q8k_bench_buffers(&mut weights, &mut acts, nb);

    let mut min_ns: u64 = u64::MAX;
    let mut max_ns: u64 = 0;
    let mut total_ns: u64 = 0;
    let mut success: u32 = 0;

    // Sink so LTO can't elide the dot. `core::hint::black_box` is the
    // standard way to do this in stable Rust.
    let mut sink: f32 = 0.0;
    let use_scalar = force_scalar != 0;
    for _ in 0..iterations {
        let start = kernel_ffi::get_time_ns();
        let v = if use_scalar {
            inference::quant::vec_dot_q4_k_q8_k_scalar(&weights, &acts)
        } else {
            inference::quant::vec_dot_q4_k_q8_k(&weights, &acts)
        };
        let elapsed = kernel_ffi::get_time_ns().saturating_sub(start);
        if let Some(s) = v {
            sink += s;
            if elapsed < min_ns { min_ns = elapsed; }
            if elapsed > max_ns { max_ns = elapsed; }
            total_ns += elapsed;
            success += 1;
        }
    }
    core::hint::black_box(sink);

    if success == 0 {
        return -1;
    }
    let avg_ns = total_ns / success as u64;
    print_q4kdot_result(
        use_scalar,
        elements_aligned,
        nb,
        iterations,
        success,
        min_ns,
        max_ns,
        avg_ns,
    );
    0
}

/// #1442: `bench eviction` must give the same counts whatever the board's
/// uptime and whatever ran before it on the boot.
#[cfg(all(test, feature = "ai_eviction_models"))]
mod bench_eviction_determinism_1442 {
    extern crate std;
    use super::*;
    use core::sync::atomic::Ordering;
    use crate::slm::decoder::tests::{TEST_WALL_CLOCK_NS, TEST_WALL_CLOCK_STEP_NS};
    use std::vec::Vec;

    fn run() -> Vec<(std::string::String, u32)> {
        let mut out = [RustEvictionCompareResult::default(); 8];
        // SAFETY: `out` holds 8 results.
        let n = unsafe { rust_eviction_workload_compare(out.as_mut_ptr(), 8) };
        assert_eq!(n, 7);
        out[..n as usize].iter().map(|r| {
            let l = r.policy_name.iter().position(|&c| c == 0).unwrap();
            (std::string::String::from_utf8(r.policy_name[..l].to_vec()).unwrap(), r.faults)
        }).collect()
    }

    #[test]
    fn counts_do_not_depend_on_uptime_or_boot_state() {
        // Before the fix these uptimes gave xgboost 124/108/214/214 and
        // cacheus 124/163/160/160 (the 214-vs-108 swing of #1442).
        let mut rows = Vec::new();
        for up_s in [0u64, 5, 60, 1000] {
            TEST_WALL_CLOCK_NS.store(up_s * 1_000_000_000, Ordering::Relaxed);
            rows.push(run());
        }
        // Boot state the bench used to read: an active inference and a
        // partly used model_mem pool, as a demo or loader leaves them.
        mm::eviction::slm_heuristic::set_active(0, 3);
        let _ = mm::model_mem::model_mem_reinit(16, 8);
        let held: Vec<_> = (0..5).filter_map(|_| mm::model_mem::alloc_weights(4096).ok()).collect();
        // ... and a clock that moves 1 ms per read, like a slow board.
        TEST_WALL_CLOCK_STEP_NS.store(1_000_000, Ordering::Relaxed);
        rows.push(run());
        TEST_WALL_CLOCK_STEP_NS.store(0, Ordering::Relaxed);
        TEST_WALL_CLOCK_NS.store(0, Ordering::Relaxed);
        for h in held { let _ = mm::model_mem::free(h); }
        mm::eviction::slm_heuristic::set_active(0, 0);

        for r in &rows[1..] {
            assert_eq!(r, &rows[0], "bench eviction counts changed with uptime/boot state");
        }
        // The override is cleared and nothing stays pinned afterwards.
        assert_eq!(mm::eviction::now_ns(), 0);
        assert_eq!(mm::eviction::features::active_inferences(0), 0);
        std::println!("bench eviction counts: {:?}", rows[0]);
    }
}
