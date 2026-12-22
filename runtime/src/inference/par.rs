//! Rows and heads of a decode step on several CPUs (#1170).
//!
//! The pool is C (`kernel/src/cpu_par.c`; its header has the design and the
//! contract this module keeps). A forward step holds a [`Scope`]; an op hands
//! its independent items to [`run`], which returns when they are all done.
//! With no scope, one CPU or little work, `run` is a plain call.
//!
//! The result never depends on the split: an item (a matrix row, an attention
//! head) is computed whole by one lane, with the same kernel as on one CPU, and
//! nothing is summed across items.

#![cfg(feature = "slm")]

use core::marker::PhantomData;

/// Bytes of weights or cache one chunk should read. An item is never split, so
/// a chunk has at least one. Large against the cost of taking a chunk (one
/// atomic add on a shared cache line), small against an op, so that a lane that
/// is preempted holds the others up for little.
pub(crate) const GRAIN_BYTES: usize = 16 * 1024;

#[cfg(not(any(test, feature = "boot_test_hooks")))]
fn grain() -> usize {
    GRAIN_BYTES
}

/// Test models are far smaller than one grain: tests lower it so that their
/// ops are split at all. 0 is the real value.
#[cfg(all(not(test), feature = "boot_test_hooks"))]
static TEST_GRAIN: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);

#[cfg(all(not(test), feature = "boot_test_hooks"))]
fn grain() -> usize {
    match TEST_GRAIN.load(core::sync::atomic::Ordering::Relaxed) {
        0 => GRAIN_BYTES,
        n => n,
    }
}

/// Host tests run side by side, so each test thread has its own.
#[cfg(test)]
fn grain() -> usize {
    sys::GRAIN.get()
}

/// See [`TEST_GRAIN`].
#[cfg(all(not(test), feature = "boot_test_hooks"))]
#[no_mangle]
pub extern "C" fn rust_slm_test_par_grain(bytes: usize) {
    TEST_GRAIN.store(bytes, core::sync::atomic::Ordering::Relaxed);
}

/// Chunks of two or more items that did not start at item 0. Only such a chunk
/// shows a mistake in where a job's inputs and outputs start.
#[cfg(all(not(test), feature = "boot_test_hooks"))]
static LATER_CHUNKS: core::sync::atomic::AtomicU32 = core::sync::atomic::AtomicU32::new(0);

/// [`LATER_CHUNKS`] since the last call.
#[cfg(all(not(test), feature = "boot_test_hooks"))]
#[no_mangle]
pub extern "C" fn rust_slm_test_par_later_chunks() -> u32 {
    LATER_CHUNKS.swap(0, core::sync::atomic::Ordering::Relaxed)
}

/// The pool, held for one forward step. It belongs to the task, so the value
/// must not move to another one.
pub struct Scope(PhantomData<*mut ()>);

impl Scope {
    /// Ask for `threads` lanes, this task's included. Getting fewer, or only
    /// its own, is not an error: see [`lanes`].
    pub fn begin(threads: u32) -> Self {
        // SAFETY: task context, like every forward step; `drop` pairs it.
        unsafe { sys::cpu_par_begin(threads) };
        Self(PhantomData)
    }
}

impl Drop for Scope {
    fn drop(&mut self) {
        // SAFETY: pairs the call in `begin`, on the same task.
        unsafe { sys::cpu_par_end() };
    }
}

/// Lanes the current task holds; 1 without a [`Scope`]. Constant within one.
/// Scratch memory that is split per lane needs this many parts.
pub fn lanes() -> usize {
    // SAFETY: reads the pool's state for the current task.
    unsafe { sys::cpu_par_lanes() as usize }
}

/// Before memory that ops read is freed, and once no live task can start an op
/// on it: end the op of a caller that was terminated in the middle of one. True
/// if none of its workers is left; false if one still runs after `wait_ms`, and
/// the memory must be kept. Sleeps.
pub fn stop_dead_op(wait_ms: u32) -> bool {
    // SAFETY: task context, by this function's contract.
    unsafe { sys::cpu_par_stop_dead_loop(wait_ms) }
}

/// Independent items of one op.
///
/// # Safety
///
/// `run` is called on several CPUs at once with disjoint `items` and distinct
/// `lane < lanes()`, and an item may be done more than once, on different
/// lanes, never at the same time (after a worker was lost, every item is done
/// again). The implementation must hold to this:
///
/// - It writes only the outputs of `items` and the scratch memory of `lane`.
/// - No output overlaps an input, and an output is stored, never added to.
/// - It takes no lock and does not sleep, yield, allocate or call [`run`].
/// - No pointer in the value leads to the stack of the task that calls
///   [`run`]. If that task is terminated in mid-op, its stack is reused while
///   other lanes finish their chunk.
pub unsafe trait Job: Copy {
    /// Do `items`; `None` fails the op.
    fn run(&self, items: core::ops::Range<usize>, lane: usize) -> Option<()>;
}

/// Do items `0..n` of `job`, each reading about `item_bytes`, on the lanes this
/// task holds. `None` if `job` failed; some items may then be undone.
pub fn run<J: Job>(job: &J, n: usize, item_bytes: usize) -> Option<()> {
    run_chunks(job, n, item_bytes, (grain() / item_bytes.max(1)).max(1))
}

/// [`run`] with a given number of items per chunk, for items that are better
/// done together. Chunks start at multiples of `chunk`.
pub fn run_chunks<J: Job>(job: &J, n: usize, item_bytes: usize, chunk: usize) -> Option<()> {
    const {
        assert!(core::mem::size_of::<J>() <= sys::CTX_MAX);
        assert!(core::mem::align_of::<J>() <= 16);
    }
    // Less than two grains: not worth waking anybody.
    let small = n.saturating_mul(item_bytes) < grain().saturating_mul(2);
    let (Ok(n32), Ok(chunk32)) = (u32::try_from(n), u32::try_from(chunk)) else {
        return job.run(0..n, 0);
    };
    if small || lanes() < 2 {
        return job.run(0..n, 0);
    }

    unsafe extern "C" fn call<J: Job>(
        ctx: *const core::ffi::c_void,
        begin: u32,
        end: u32,
        lane: u32,
    ) -> bool {
        #[cfg(all(not(test), feature = "boot_test_hooks"))]
        if begin > 0 && end - begin > 1 {
            LATER_CHUNKS.fetch_add(1, core::sync::atomic::Ordering::Relaxed);
        }
        // SAFETY: `ctx` is a bytewise copy of the `J` given to `run`, aligned
        // to 16; `J: Copy`.
        let job = unsafe { &*ctx.cast::<J>() };
        job.run(begin as usize..end as usize, lane as usize).is_some()
    }
    // SAFETY: `job` is `size_of::<J>()` readable bytes, and `Job`'s contract
    // is the one cpu_par.h states for the function.
    let ok = unsafe {
        sys::cpu_par_for(
            call::<J>,
            core::ptr::from_ref(job).cast(),
            core::mem::size_of::<J>(),
            n32,
            chunk32,
        )
    };
    ok.then_some(())
}

/// kernel/include/cpu_par.h
#[cfg(not(test))]
mod sys {
    use core::ffi::c_void;

    /// `CPU_PAR_CTX_MAX`
    pub const CTX_MAX: usize = 128;

    extern "C" {
        pub fn cpu_par_begin(want: u32) -> u32;
        pub fn cpu_par_end();
        pub fn cpu_par_lanes() -> u32;
        pub fn cpu_par_stop_dead_loop(wait_ms: u32) -> bool;
        pub fn cpu_par_for(
            f: unsafe extern "C" fn(*const c_void, u32, u32, u32) -> bool,
            ctx: *const c_void,
            ctx_size: usize,
            n: u32,
            chunk: u32,
        ) -> bool;
    }
}

/// Host tests: the same interface on threads, one per lane, for the current
/// test thread. No limit from the number of CPUs.
#[cfg(test)]
mod sys {
    use core::ffi::c_void;
    use std::cell::Cell;
    use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};

    pub const CTX_MAX: usize = 128;

    #[repr(align(16))]
    #[derive(Clone, Copy)]
    struct Ctx([u8; CTX_MAX]);

    std::thread_local! {
        static LANES: Cell<u32> = const { Cell::new(1) };
        static DEPTH: Cell<u32> = const { Cell::new(0) };
        /// Loops this test thread has split.
        pub static LOOPS: Cell<u32> = const { Cell::new(0) };
        /// Of these, the ones with a chunk of two or more items after the
        /// first, and a last chunk that is shorter but has two or more too.
        pub static UNEVEN: Cell<u32> = const { Cell::new(0) };
        pub static GRAIN: Cell<usize> = const { Cell::new(super::GRAIN_BYTES) };
    }

    pub unsafe fn cpu_par_begin(want: u32) -> u32 {
        if DEPTH.get() == 0 {
            LANES.set(want.max(1));
        }
        DEPTH.set(DEPTH.get() + 1);
        LANES.get()
    }

    pub unsafe fn cpu_par_end() {
        DEPTH.set(DEPTH.get() - 1);
        if DEPTH.get() == 0 {
            LANES.set(1);
        }
    }

    pub unsafe fn cpu_par_lanes() -> u32 {
        LANES.get()
    }

    /// Host threads are never terminated in an op.
    pub unsafe fn cpu_par_stop_dead_loop(_wait_ms: u32) -> bool {
        true
    }

    pub unsafe fn cpu_par_for(
        f: unsafe extern "C" fn(*const c_void, u32, u32, u32) -> bool,
        ctx: *const c_void,
        ctx_size: usize,
        n: u32,
        chunk: u32,
    ) -> bool {
        let mut copy = Ctx([0; CTX_MAX]);
        // SAFETY: the caller's `ctx_size` readable bytes, at most CTX_MAX.
        unsafe { core::ptr::copy_nonoverlapping(ctx.cast::<u8>(), copy.0.as_mut_ptr(), ctx_size) };
        LOOPS.set(LOOPS.get() + 1);
        if n > 2 * chunk && n % chunk > 1 {
            UNEVEN.set(UNEVEN.get() + 1);
        }
        let (next, ok) = (AtomicU32::new(0), AtomicBool::new(true));
        let work = |lane: u32| {
            loop {
                let begin = next.fetch_add(1, Ordering::Relaxed).saturating_mul(chunk);
                if begin >= n {
                    return;
                }
                // SAFETY: the contract of `Job`.
                if !unsafe { f(copy.0.as_ptr().cast(), begin, (begin + chunk).min(n), lane) } {
                    ok.store(false, Ordering::Relaxed);
                    return;
                }
                std::thread::yield_now();
            }
        };
        std::thread::scope(|s| {
            for lane in 1..LANES.get() {
                let work = &work;
                s.spawn(move || work(lane));
            }
            work(0);
        });
        ok.load(Ordering::Relaxed)
    }
}

/// Run `f` with chunks of `grain` bytes, and return how many ops were split and
/// how many of them unevenly (`sys::UNEVEN`).
#[cfg(test)]
pub fn with_grain_for_test<R>(grain: usize, f: impl FnOnce() -> R) -> (R, u32, u32) {
    sys::GRAIN.set(grain);
    let before = (sys::LOOPS.get(), sys::UNEVEN.get());
    let r = f();
    sys::GRAIN.set(GRAIN_BYTES);
    (r, sys::LOOPS.get() - before.0, sys::UNEVEN.get() - before.1)
}

/// Run `f` with chunks of a single item, and return how many ops were split.
#[cfg(test)]
pub fn with_small_chunks_for_test<R>(f: impl FnOnce() -> R) -> (R, u32) {
    let (r, split, _) = with_grain_for_test(1, f);
    (r, split)
}

/// The same, inside a [`Scope`] of `threads`.
#[cfg(test)]
pub fn with_threads_for_test<R>(threads: u32, f: impl FnOnce() -> R) -> (R, u32) {
    with_small_chunks_for_test(|| {
        let _scope = Scope::begin(threads);
        f()
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use alloc::vec;

    /// Stores `item + 1` per item and counts nothing: safe to repeat.
    #[derive(Clone, Copy)]
    struct Fill {
        out: *mut u32,
        fail_at: usize,
    }
    // SAFETY: writes only `out[items]`.
    unsafe impl Job for Fill {
        fn run(&self, items: core::ops::Range<usize>, _lane: usize) -> Option<()> {
            for i in items {
                if i == self.fail_at {
                    return None;
                }
                // SAFETY: the tests allocate `n` elements.
                unsafe { self.out.add(i).write(i as u32 + 1) };
            }
            Some(())
        }
    }

    #[test]
    fn every_item_is_done_for_any_lane_count() {
        for threads in 1..=9 {
            for n in [0usize, 1, 2, 3, 7, 64, 100] {
                let mut out = vec![0u32; n];
                let job = Fill { out: out.as_mut_ptr(), fail_at: usize::MAX };
                let (r, loops) = with_threads_for_test(threads, || run(&job, n, 1));
                assert_eq!(r, Some(()));
                assert!(out.iter().enumerate().all(|(i, &v)| v == i as u32 + 1), "{threads} {n}");
                assert_eq!(loops, u32::from(threads > 1 && n > 1), "{threads} {n}");
            }
        }
    }

    #[test]
    fn a_failed_item_fails_the_op() {
        for threads in [1, 4] {
            let mut out = vec![0u32; 50];
            let job = Fill { out: out.as_mut_ptr(), fail_at: 33 };
            let (r, _) = with_threads_for_test(threads, || run(&job, 50, 1));
            assert_eq!(r, None);
        }
    }

    #[test]
    fn small_ops_and_ops_without_a_scope_are_not_split() {
        let mut out = vec![0u32; 50];
        let job = Fill { out: out.as_mut_ptr(), fail_at: usize::MAX };
        let before = sys::LOOPS.get();
        run(&job, 50, 1 << 20).unwrap();
        assert_eq!(lanes(), 1);
        {
            let _outer = Scope::begin(3);
            let _inner = Scope::begin(5);
            assert_eq!(lanes(), 3, "an inner scope gets the outer one's lanes");
            // Less than two grains.
            run(&job, 50, 1).unwrap();
        }
        assert_eq!(lanes(), 1);
        assert_eq!(sys::LOOPS.get(), before);
    }
}
