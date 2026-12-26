//! The runtime's one spin lock type, [`RtLock`] (#1104, epic #1365).
//!
//! Every lock in `runtime/` is an `RtLock`; `make check-rust-locks`
//! (`scripts/check-rust-locks.py`, run by `make test`) rejects any other
//! spin lock outside its allowlist. An `RtLock` protects data the module
//! keeps in statics, as the old per-module `SpinGuard`s did; it carries
//! no data itself.
//!
//! # Why one type (#1093)
//!
//! A plain spin guard leaves IRQs on, so its holder can be preempted. If
//! code on the same CPU then spins on that lock with IRQs masked (the
//! lwIP core lock, a `spin_lock_irqsave` section, an ISR), the holder
//! never runs again and the CPU hangs. That took down CPU 0 on Jetson in
//! #1093. An `RtLock` is only taken in one of three ways, each safe on
//! its own:
//!
//! | Method | IRQs while held | Waits by | Use for |
//! |---|---|---|---|
//! | [`RtLock::lock_irqsave`] | masked | spinning, IRQs masked | short sections with no allocation, reachable from IRQs-off code |
//! | [`RtLock::try_lock`] | unchanged | never waits | a caller that must not wait (IRQs-off readers of a long-held lock) |
//! | [`RtLock::lock_yielding`] | unchanged (on) | try, spin briefly, `yield()`, then sleep 1 ms per try | sections that allocate or run long; task context only |
//!
//! A class may mix [`RtLock::try_lock`] with either of the others. It
//! must not mix [`RtLock::lock_irqsave`] with a holder that keeps IRQs
//! open ([`RtLock::lock_yielding`], or [`RtLock::try_lock`] from a task
//! with IRQs on): that is the #1093 shape.
//!
//! # Lockdep (`--features lockdep`, and every host test build)
//!
//! Each lock names its class. Under lockdep every acquisition records how
//! the class is used:
//!
//! - *waited on with IRQs masked*: [`RtLock::lock_irqsave`], or
//!   [`RtLock::lock_yielding`] called with IRQs already masked;
//! - *held with IRQs on*: [`RtLock::lock_yielding`] or a successful
//!   [`RtLock::try_lock`] with IRQs on.
//!
//! The first time one class has both, one line is printed and counted
//! (the kernel keeps running):
//!
//! ```text
//! LOCKDEP: rust class=<name> held with IRQs on by a preemptible task (<how>, task <id>) and waited on with IRQs masked (<how>, task <id>) (#1093)
//! ```
//!
//! A waiter that entered [`RtLock::lock_irqsave`] with IRQs already
//! masked (net_pump in the lwIP core lock, an ISR) is named as such in the
//! report: `(lock_irqsave, IRQs already masked, task 3)`.
//!
//! Only acquisitions on a CPU whose scheduler has not started (no current
//! task at all: early boot) are skipped, since nothing can preempt a holder
//! then. The idle tasks (ordinary task ids, flagged `TASK_FLAG_IDLE`), and
//! an ISR, which runs on the task it interrupted, are recorded
//! (`task 2 (idle)` in a report). The
//! `make test` kernels build with lockdep on, production images
//! (`make kernel`) with it off (`LOCKDEP=ON|OFF`); with it off none of
//! the lockdep code is compiled.
//!
//! # `lock_yielding` with IRQs masked, in every build
//!
//! [`RtLock::lock_yielding`] never calls `yield()` or sleeps when IRQs are
//! masked on entry (an ISR, a `spin_lock_irqsave` section, net_pump):
//! switching away there is not allowed. It spins instead, and prints one
//! line per lock, in production images too:
//!
//! ```text
//! RTLOCK: class=<name> lock_yielding called with IRQs masked: spinning without yielding (#1104)
//! ```
//!
//! A task that runs with IRQs masked by design counts as IRQs on for all
//! of this: `lock_yielding` yields and sleeps, prints nothing, and lockdep
//! records a held class rather than a masked wait. Those are the tasks that
//! start on a Pi 5 or Jetson secondary built without `SECONDARY_PREEMPT`
//! (e.g. `JETSON_HW_TICK=OFF`): `task_entry_unmasks_irq()` is false there,
//! so `task_entry_trampoline` leaves them masked and records that on the
//! task (`entry_masked`, read through `slm_task_runs_masked()`). It is a
//! property of the task, not of the CPU, because the mask travels with the
//! task: `schedule()` restores its saved DAIF wherever work stealing or
//! `CPU_AFFINITY_ANY` moves it. Such a task is descheduled only at its own
//! yields (cooperative preemption) and takes no ISR while masked in the
//! kernel; an EL0 user task with the flag set runs with IRQs on in user
//! mode, and an ISR taken from there would count as IRQs on (#1456). A task
//! that started unmasked is never treated this way, so its ISRs and
//! `irqsave` sections stay masked callers on any CPU. Idle tasks are never
//! treated this way either (on these builds a secondary's idle loop waits
//! with WFE and never unmasks). The cost: an `irqsave` section inside a
//! masked-by-design task is indistinguishable from its plain task context,
//! so a `lock_yielding` there would yield as it did before #1104's masked
//! check; lockdep on the default builds (every task unmasked) is what
//! catches that shape (#1456 tracks these gaps and the fact that this
//! path has only been built, never run on a board).
//!
//! That spin is the #1093 shape if the holder is a preempted task on this
//! CPU; lockdep (test kernels) reports the class, and
//! `test_rtlock_netpump_path_irqs_masked` drives the real net_pump path
//! with IRQs masked so such a regression fails `make test`.
//!
//! # Priority
//!
//! The scheduler is strict priority per CPU, so a higher-priority waiter
//! that only yields is picked again at once and a lower-priority holder
//! preempted on the same CPU never runs (a livelock the old plain spin
//! guards had too). [`RtLock::lock_yielding`] therefore sleeps 1 ms per
//! attempt after [`SLEEP_AFTER_YIELDS`] yields, which lets every lower
//! priority run; `test_rtlock_high_waiter_lower_holder_same_cpu` (kernel
//! test) contends one lock between a LOW holder and a HIGH waiter on CPU 0.

use core::marker::PhantomData;
use core::sync::atomic::{AtomicBool, AtomicU64, Ordering};

use crate::kernel_ffi::{task_gone, task_token};

/// Lock word: nobody holds the lock.
const FREE: u64 = 0;
/// Lock word: held, holder not recorded ([`RtLock::lock_irqsave`], whose
/// holder can't be stopped in the section, [`RtLock::try_lock`], and callers
/// without a task). Equal to `KILL_DEFER_NO_TASK`.
const ANON: u64 = u64::MAX;

/// Failed attempts [`RtLock::lock_yielding`] spins through before it
/// yields the CPU. A holder on another CPU usually lets go well inside
/// this; a holder preempted on this CPU only runs once we yield.
const YIELD_AFTER_SPINS: u32 = 64;

/// Yields [`RtLock::lock_yielding`] makes before it sleeps 1 ms per
/// attempt instead: a yield only lets tasks of the waiter's priority or
/// higher run, a sleep lets a lower-priority holder run too.
pub const SLEEP_AFTER_YIELDS: u32 = 16;

/// A spin lock with a lock class. See the module docs for the three ways
/// to take it.
pub struct RtLock {
    /// [`FREE`], [`ANON`], or the holder's task token
    /// (`kill_defer_task_token`) for [`RtLock::lock_yielding`], whose
    /// holder can be killed while it has the lock (#1641). In the lock word
    /// itself, so there is no moment at which the lock is held and its
    /// holder unknown.
    word: AtomicU64,
    class: &'static str,
    /// The once-per-lock `RTLOCK:` line for a `lock_yielding` call with
    /// IRQs masked has been printed (all builds).
    warned_masked: AtomicBool,
    #[cfg(any(test, feature = "lockdep"))]
    dep: lockdep::ClassState,
}

/// Holds an [`RtLock`]; releases it (and restores IRQs, for
/// [`RtLock::lock_irqsave`]) on drop.
#[must_use = "the lock is released as soon as the guard is dropped"]
pub struct RtGuard<'a> {
    lock: &'a RtLock,
    irq_flags: Option<u64>,
    /// IRQ state belongs to this CPU: the guard must not move to another.
    _not_send: PhantomData<*const ()>,
}

impl RtLock {
    /// A lock of class `class` (by convention the module path and the
    /// lock's name, e.g. `"mm::model_mem"`).
    pub const fn new(class: &'static str) -> Self {
        RtLock {
            word: AtomicU64::new(FREE),
            class,
            warned_masked: AtomicBool::new(false),
            #[cfg(any(test, feature = "lockdep"))]
            dep: lockdep::ClassState::new(),
        }
    }

    /// The class name.
    pub fn class(&self) -> &'static str {
        self.class
    }

    /// Whether some holder has the lock (diagnostics and tests only).
    pub fn is_locked(&self) -> bool {
        self.word.load(Ordering::Acquire) != FREE
    }

    fn try_acquire(&self, holder: u64) -> bool {
        self.word
            .compare_exchange(FREE, holder, Ordering::Acquire, Ordering::Relaxed)
            .is_ok()
    }

    /// Take the lock over from a [`RtLock::lock_yielding`] holder that was
    /// killed and never runs again (#1641). `None` if the lock is free or its
    /// holder lives. Never waits. The caller must repair whatever the holder
    /// may have left half done before it drops the guard.
    pub fn take_over_gone(&self) -> Option<RtGuard<'_>> {
        let was = self.word.load(Ordering::Acquire);
        if was == FREE || was == ANON || !task_gone(was) {
            return None;
        }
        // One attempt, never retried: if it fails, another caller took it over.
        self.word
            .compare_exchange(was, task_token(), Ordering::Acquire, Ordering::Relaxed)
            .ok()?;
        dep::held(self, dep::How::Yielding);
        Some(RtGuard { lock: self, irq_flags: None, _not_send: PhantomData })
    }

    /// Mask IRQs, then spin until the lock is free. IRQs stay masked
    /// until the guard drops, so the holder cannot be preempted and an
    /// IRQs-off caller on the same CPU never waits on a descheduled
    /// holder. The section must be short and must not allocate, free,
    /// yield or take a [`RtLock::lock_yielding`] lock.
    pub fn lock_irqsave(&self) -> RtGuard<'_> {
        let flags = irq::save();
        dep::wait_irqs_off(self, dep::How::IrqSave, irq::was_masked(flags));
        while !self.try_acquire(ANON) {
            while self.word.load(Ordering::Relaxed) != FREE {
                core::hint::spin_loop();
            }
        }
        RtGuard { lock: self, irq_flags: Some(flags), _not_send: PhantomData }
    }

    /// One attempt, IRQ state unchanged. `None` if the lock is held. Never
    /// waits, so it is safe from any context.
    pub fn try_lock(&self) -> Option<RtGuard<'_>> {
        if !self.try_acquire(ANON) {
            return None;
        }
        dep::held(self, dep::How::TryLock);
        Some(RtGuard { lock: self, irq_flags: None, _not_send: PhantomData })
    }

    /// Take the lock from task context with IRQs on: try, spin briefly,
    /// then `yield()` between attempts so a holder preempted on this CPU
    /// gets to run and release it, and after [`SLEEP_AFTER_YIELDS`]
    /// yields sleep 1 ms per attempt so a lower-priority holder runs too.
    /// For sections that allocate or run long (model inference, a policy
    /// consult).
    ///
    /// Never call it with IRQs masked. If it is, it neither yields nor
    /// sleeps (it spins), prints one `RTLOCK:` line per lock in every
    /// build, and lockdep reports the class as waited on with IRQs off.
    pub fn lock_yielding(&self) -> RtGuard<'_> {
        self.lock_yielding_counted().0
    }

    /// [`RtLock::lock_yielding`], also returning how many 1 ms sleeps it
    /// took (the kernel livelock test checks the sleep path ran).
    pub fn lock_yielding_counted(&self) -> (RtGuard<'_>, u32) {
        let masked = !irq::task_irqs_on();
        let mut sleeps: u32 = 0;
        if masked {
            dep::wait_irqs_off(self, dep::How::Yielding, true);
            self.warn_masked();
        }
        // Masked, the caller may be an ISR, not the task it interrupted.
        let holder = if masked { ANON } else { task_token() };
        let mut spins: u32 = 0;
        let mut yields: u32 = 0;
        while !self.try_acquire(holder) {
            spins += 1;
            if masked || spins < YIELD_AFTER_SPINS {
                core::hint::spin_loop();
                continue;
            }
            spins = 0;
            if yields < SLEEP_AFTER_YIELDS {
                yields += 1;
                irq::yield_cpu();
            } else {
                sleeps += 1;
                irq::sleep_1ms();
            }
        }
        dep::held(self, dep::How::Yielding);
        (RtGuard { lock: self, irq_flags: None, _not_send: PhantomData }, sleeps)
    }

    /// Release the lock without a guard. Kernel-test hooks only: a test
    /// that reproduces a hang (a holder that never runs again) uses it
    /// from another CPU to free the stuck waiter so the suite can go on
    /// and report the failure.
    ///
    /// # Safety
    /// The caller must know the holder will not touch the protected data
    /// again and will not release the lock itself; [`test_hold::Handoff`]
    /// decides which of the two releases.
    #[cfg(feature = "boot_test_hooks")]
    pub unsafe fn force_unlock_for_test(&self) {
        self.word.store(FREE, Ordering::Release);
    }

    #[cold]
    fn warn_masked(&self) {
        // Early boot runs with IRQs masked and no scheduler: spinning is
        // all lock_yielding can do there, and nothing can preempt a holder.
        if irq::current_task() == irq::NO_TASK {
            return;
        }
        if self.warned_masked.swap(true, Ordering::Relaxed) {
            return;
        }
        let mut line = Line::new();
        use core::fmt::Write;
        let _ = write!(
            line,
            "RTLOCK: class={} lock_yielding called with IRQs masked: spinning without yielding (#1104)\n",
            self.class
        );
        line.emit();
    }
}

/// Sleep the calling task 1 ms. Task context with IRQs on and no lock
/// held only: for a bounded wait outside every lock (`sched::xgb`'s
/// retired list, #1436).
pub(crate) fn task_sleep_1ms() {
    irq::sleep_1ms();
}

#[cfg(feature = "boot_test_hooks")]
impl RtGuard<'_> {
    /// Give up the guard without touching the lock word, restoring the
    /// IRQ state `lock_irqsave` saved. Kernel-test hooks only: for a
    /// holder whose lock a test rescue already released (see
    /// [`RtLock::force_unlock_for_test`]).
    pub fn forget_lock_for_test(self) {
        let flags = self.irq_flags;
        core::mem::forget(self);
        if let Some(flags) = flags {
            irq::restore(flags);
        }
    }
}

/// Kernel-test hold/rescue handshake (boot-test builds only, #1365 S5).
///
/// A reproduction holds a lock in a task that may never run again (that
/// is the hang it shows); after a timeout another CPU frees the lock so
/// the suite can report the failure. Exactly one of the two may clear
/// the lock word: if both did, the second clear could release the lock
/// under a new holder. The holder marks `HELD` after taking the lock;
/// the holder's release and the rescue each move `HELD` away with one
/// compare-exchange, and only the side whose exchange succeeds clears
/// the lock word. AcqRel on the exchange orders the holder's critical
/// section before a rescuer's clear, and the rescue before the holder's
/// check.
#[cfg(feature = "boot_test_hooks")]
pub mod test_hold {
    use core::sync::atomic::{AtomicU8, Ordering};

    const FREE: u8 = 0;
    const HELD: u8 = 1;
    const RESCUED: u8 = 2;

    pub struct Handoff(AtomicU8);

    impl Handoff {
        pub const fn new() -> Self {
            Handoff(AtomicU8::new(FREE))
        }
        /// The holder has the lock (call right after taking it).
        pub fn held(&self) {
            self.0.store(HELD, Ordering::Release);
        }
        /// The holder is done: true if it still owns the lock word and
        /// must release it, false if a rescue already did.
        pub fn holder_release(&self) -> bool {
            self.0
                .compare_exchange(HELD, FREE, Ordering::AcqRel, Ordering::Acquire)
                .is_ok()
        }
        /// The rescuer: true if it now owns the lock word and must clear
        /// it, false if the holder released it first (nothing to do).
        pub fn rescue(&self) -> bool {
            self.0
                .compare_exchange(HELD, RESCUED, Ordering::AcqRel, Ordering::Acquire)
                .is_ok()
        }
    }
}

impl Drop for RtGuard<'_> {
    fn drop(&mut self) {
        self.lock.word.store(FREE, Ordering::Release);
        if let Some(flags) = self.irq_flags {
            irq::restore(flags);
        }
    }
}

/// Fixed buffer for one report line (no allocation: the reporter may
/// run with IRQs masked).
pub(crate) struct Line {
    buf: [u8; 320],
    len: usize,
}

impl Line {
    pub(crate) fn new() -> Self {
        Line { buf: [0; 320], len: 0 }
    }

    #[cfg(not(test))]
    pub(crate) fn emit(&mut self) {
        let end = self.len.min(self.buf.len() - 1);
        self.buf[end] = 0;
        // SAFETY: NUL-terminated buffer that outlives the call. The
        // UART lock is IRQ-saving and never calls back into Rust.
        unsafe { crate::kernel_ffi::uart_puts(self.buf.as_ptr()) };
    }

    #[cfg(test)]
    pub(crate) fn emit(&mut self) {
        let text = std::string::String::from_utf8_lossy(&self.buf[..self.len]).into_owned();
        eprint!("{}", text);
        LAST.with(|l| *l.borrow_mut() = text);
    }
}

impl core::fmt::Write for Line {
    fn write_str(&mut self, s: &str) -> core::fmt::Result {
        let room = self.buf.len() - 1 - self.len;
        let n = s.len().min(room);
        self.buf[self.len..self.len + n].copy_from_slice(&s.as_bytes()[..n]);
        self.len += n;
        Ok(())
    }
}

#[cfg(test)]
std::thread_local! {
    /// The last line this thread emitted (host tests).
    pub(crate) static LAST: core::cell::RefCell<std::string::String> =
        const { core::cell::RefCell::new(std::string::String::new()) };
}

/// Lockdep hooks: forward to [`lockdep`] when it is built, compile to
/// nothing otherwise.
mod dep {
    use super::RtLock;
    #[cfg(any(test, feature = "lockdep"))]
    pub use super::lockdep::How;

    #[cfg(not(any(test, feature = "lockdep")))]
    #[derive(Clone, Copy)]
    pub enum How {
        IrqSave,
        TryLock,
        Yielding,
    }

    /// `_caller_masked`: IRQs were already masked when the caller came in.
    #[inline(always)]
    pub fn wait_irqs_off(_lock: &RtLock, _how: How, _caller_masked: bool) {
        #[cfg(any(test, feature = "lockdep"))]
        super::lockdep::note_wait_irqs_off(_lock, _how, _caller_masked);
    }

    #[inline(always)]
    pub fn held(_lock: &RtLock, _how: How) {
        #[cfg(any(test, feature = "lockdep"))]
        super::lockdep::note_held(_lock, _how);
    }

}

/// The host-test IRQ simulation, for other modules' tests (e.g. a drop
/// made "in IRQ context" in `sched::xgb`).
#[cfg(test)]
pub(crate) use irq::sim as irq_sim_for_tests;

/// IRQ state and yield. Kernel builds call the kernel; host tests run a
/// per-thread simulation so they can reproduce IRQs-off callers.
mod irq {
    #[cfg(not(test))]
    extern "C" {
        fn slm_irq_save() -> u64;
        fn slm_irq_restore(flags: u64);
        #[link_name = "yield"]
        fn sched_yield();
        /// task_sleep_ms that leaves a pending wake for the caller's own
        /// later wait (kernel/sched/task_sleep.c).
        fn task_backoff_sleep_ms(ms: u32);
        /// Current task id, `UINT32_MAX` if this CPU has no current task
        /// (kernel/src/slm_ffi.c). A running task never has id 0.
        fn slm_task_current_or_none() -> u32;
        /// The current task is a per-CPU idle task (kernel/src/slm_ffi.c).
        /// Only lockdep names idle tasks.
        #[cfg(feature = "lockdep")]
        fn slm_task_current_is_idle() -> bool;
        /// The current task is a non-idle task that runs with IRQs masked
        /// by design (kernel/src/slm_ffi.c).
        fn slm_task_runs_masked() -> bool;
    }

    /// The current task runs with IRQs masked by design: its entry
    /// trampoline left it masked because it started on a Pi 5 / Jetson
    /// secondary built without SECONDARY_PREEMPT (e.g. JETSON_HW_TICK=OFF;
    /// `task_entry_unmasks_irq()` is false there). A property of the task,
    /// not of the CPU: the mask travels with the task when it is stolen
    /// or moved. Never true for an idle task.
    #[cfg(not(test))]
    pub fn task_runs_masked() -> bool {
        // SAFETY: reads the current task's flag byte; no side effects.
        unsafe { slm_task_runs_masked() }
    }

    /// The current task is a per-CPU idle task (lockdep only).
    #[cfg(all(not(test), feature = "lockdep"))]
    pub fn current_is_idle() -> bool {
        // SAFETY: reads the current task's flags; no side effects.
        unsafe { slm_task_current_is_idle() }
    }

    /// The caller runs as a task would with IRQs on: IRQs are unmasked,
    /// or it is a task that runs masked by design.
    /// [`RtLock::lock_yielding`](super::RtLock::lock_yielding) and lockdep
    /// use this instead of the raw mask, so those builds neither warn nor
    /// spin on every task-side acquisition.
    pub fn task_irqs_on() -> bool {
        enabled() || task_runs_masked()
    }

    /// [`current_task`] when this CPU's scheduler has not started.
    pub const NO_TASK: u32 = u32::MAX;

    /// The current task's id, or [`NO_TASK`] in early boot.
    #[cfg(not(test))]
    pub fn current_task() -> u32 {
        // SAFETY: reads this CPU's current-task pointer; no side effects.
        unsafe { slm_task_current_or_none() }
    }

    #[cfg(not(test))]
    pub fn save() -> u64 {
        // SAFETY: reads DAIF (ARM64) / RFLAGS (x86-64) and masks IRQs.
        unsafe { slm_irq_save() }
    }

    #[cfg(not(test))]
    pub fn restore(flags: u64) {
        // SAFETY: flags came from the paired save().
        unsafe { slm_irq_restore(flags) }
    }

    #[cfg(not(test))]
    pub fn yield_cpu() {
        // SAFETY: task-context yield; the caller holds no IRQ-saving lock
        // (lockdep reports a lock_yielding call with IRQs masked).
        unsafe { sched_yield() }
    }

    #[cfg(not(test))]
    pub fn sleep_1ms() {
        // SAFETY: task context with IRQs on (lock_yielding never sleeps
        // with IRQs masked). The backoff variant keeps a pending
        // task_sleep_wake for the caller's own wait instead of eating it.
        unsafe { task_backoff_sleep_ms(1) }
    }

    /// Whether the `flags` a `save()` returned say IRQs were already masked.
    #[cfg(not(test))]
    pub fn was_masked(flags: u64) -> bool {
        #[cfg(target_arch = "aarch64")]
        {
            flags & (1 << 7) != 0
        }
        #[cfg(target_arch = "x86_64")]
        {
            flags & (1 << 9) == 0
        }
    }

    /// Whether IRQs are unmasked on this CPU.
    #[cfg(not(test))]
    pub fn enabled() -> bool {
        #[cfg(target_arch = "aarch64")]
        {
            let daif: u64;
            // SAFETY: reading DAIF has no side effects.
            unsafe { core::arch::asm!("mrs {}, daif", out(reg) daif, options(nomem, nostack)) };
            daif & (1 << 7) == 0
        }
        #[cfg(target_arch = "x86_64")]
        {
            let flags: u64;
            // SAFETY: pushes and pops RFLAGS; no other effect.
            unsafe { core::arch::asm!("pushfq", "pop {}", out(reg) flags) };
            flags & (1 << 9) != 0
        }
    }

    #[cfg(test)]
    pub use sim::{
        current_is_idle, enabled, restore, save, sleep_1ms, task as current_task, task_runs_masked,
        was_masked, yield_cpu,
    };

    /// Host-test simulation: IRQs start enabled (a task), `save` masks.
    #[cfg(test)]
    pub mod sim {
        use std::cell::{Cell, RefCell};
        use std::sync::mpsc::Sender;

        /// What a waiting thread did, sent as it does it.
        #[derive(Clone, Copy, PartialEq, Eq, Debug)]
        pub enum Wait {
            Yield,
            Sleep,
        }

        std::thread_local! {
            static WAITS: RefCell<Option<Sender<Wait>>> = const { RefCell::new(None) };
            static NEXT_SAVE: RefCell<Option<Sender<()>>> = const { RefCell::new(None) };
            static IRQS_ON: Cell<bool> = const { Cell::new(true) };
            static TASK: Cell<u32> = const { Cell::new(1) };
            static YIELDS: Cell<u32> = const { Cell::new(0) };
            static SLEEPS: Cell<u32> = const { Cell::new(0) };
            static RUNS_MASKED: Cell<bool> = const { Cell::new(false) };
            static IDLE: Cell<bool> = const { Cell::new(false) };
        }
        /// Like the kernel's slm_task_runs_masked: never for idle.
        pub fn task_runs_masked() -> bool {
            RUNS_MASKED.with(|c| c.get()) && !current_is_idle() && task() != NO_TASK
        }
        pub fn set_task_runs_masked(on: bool) {
            RUNS_MASKED.with(|c| c.set(on));
        }
        pub fn current_is_idle() -> bool {
            IDLE.with(|c| c.get())
        }
        pub fn set_idle(on: bool) {
            IDLE.with(|c| c.set(on));
        }
        /// `task()` value for "no current task" (scheduler not started).
        pub const NO_TASK: u32 = super::NO_TASK;
        pub fn save() -> u64 {
            let was = IRQS_ON.with(|c| c.replace(false));
            if let Some(tx) = NEXT_SAVE.with(|n| n.borrow_mut().take()) {
                let _ = tx.send(());
            }
            if was { 0 } else { 1 }
        }
        /// Send to `tx` when this thread next masks IRQs, once: a
        /// `lock_irqsave` does that before it tries for the lock.
        pub fn report_next_save(tx: Sender<()>) {
            NEXT_SAVE.with(|n| *n.borrow_mut() = Some(tx));
        }
        pub fn restore(flags: u64) {
            IRQS_ON.with(|c| c.set(flags == 0));
        }
        pub fn enabled() -> bool {
            IRQS_ON.with(|c| c.get())
        }
        pub fn was_masked(flags: u64) -> bool {
            flags != 0
        }
        /// Report this thread's yields and sleeps to `tx`, so a test can hold
        /// a lock until the waiter has got somewhere instead of for a time.
        pub fn report_waits(tx: Sender<Wait>) {
            WAITS.with(|w| *w.borrow_mut() = Some(tx));
        }
        fn report(what: Wait) {
            WAITS.with(|w| {
                if let Some(tx) = &*w.borrow() {
                    let _ = tx.send(what);
                }
            });
        }
        pub fn sleep_1ms() {
            SLEEPS.with(|c| c.set(c.get() + 1));
            report(Wait::Sleep);
            std::thread::sleep(std::time::Duration::from_millis(1));
        }
        pub fn sleeps() -> u32 {
            SLEEPS.with(|c| c.get())
        }
        pub fn yield_cpu() {
            YIELDS.with(|c| c.set(c.get() + 1));
            report(Wait::Yield);
            std::thread::yield_now();
        }
        pub fn yields() -> u32 {
            YIELDS.with(|c| c.get())
        }
        pub fn task() -> u32 {
            TASK.with(|c| c.get())
        }
        pub fn set_task(id: u32) {
            TASK.with(|c| c.set(id));
        }
    }
}

#[cfg(any(test, feature = "lockdep"))]
pub mod lockdep {
    //! Per-class IRQ-state tracking (see the module docs above).
    use super::{Line, RtLock};
    use core::sync::atomic::{AtomicBool, AtomicU32, AtomicU8, Ordering};

    const WAIT_IRQS_OFF: u8 = 1;
    const HELD_IRQS_ON: u8 = 2;

    /// How a class was taken, for the report.
    #[derive(Clone, Copy, PartialEq, Eq, Debug)]
    #[repr(u8)]
    pub enum How {
        IrqSave = 1,
        TryLock = 2,
        Yielding = 3,
    }

    impl How {
        fn name(code: u32) -> &'static str {
            match code {
                1 => "lock_irqsave",
                2 => "try_lock",
                3 => "lock_yielding",
                _ => "?",
            }
        }
    }

    pub struct ClassState {
        usage: AtomicU8,
        /// First "waited with IRQs masked": `how << 24 | task id`.
        first_wait: AtomicU32,
        /// First "held with IRQs on": `how << 24 | task id`.
        first_held: AtomicU32,
        /// First wait whose caller already had IRQs masked, same encoding.
        first_masked_wait: AtomicU32,
        reported: AtomicBool,
    }

    impl ClassState {
        pub const fn new() -> Self {
            ClassState {
                usage: AtomicU8::new(0),
                first_wait: AtomicU32::new(0),
                first_held: AtomicU32::new(0),
                first_masked_wait: AtomicU32::new(0),
                reported: AtomicBool::new(false),
            }
        }
    }

    static REPORTS: AtomicU32 = AtomicU32::new(0);

    /// `LOCKDEP: rust` lines printed since boot.
    pub fn report_count() -> u32 {
        REPORTS.load(Ordering::Relaxed)
    }

    use super::irq::{current_is_idle, current_task, NO_TASK};

    /// Tag bit: the waiter came in with IRQs already masked.
    const CALLER_MASKED: u32 = 1 << 23;
    /// Tag bit: the task was a per-CPU idle task (idle tasks have
    /// ordinary ids, 1 to 4 on QEMU).
    const IDLE: u32 = 1 << 22;
    const TASK_MASK: u32 = IDLE - 1;

    pub(super) fn note_wait_irqs_off(lock: &RtLock, how: How, caller_masked: bool) {
        // A task that runs masked by design is not an IRQs-off caller (it
        // is descheduled only at its own yields). Asked here, under the
        // lockdep feature, so production lock_irqsave makes no FFI call.
        let caller_masked = caller_masked && !super::irq::task_runs_masked();
        note(lock, WAIT_IRQS_OFF, how, caller_masked);
    }

    pub(super) fn note_held(lock: &RtLock, how: How) {
        if super::irq::task_irqs_on() {
            note(lock, HELD_IRQS_ON, how, false);
        }
    }

    fn note(lock: &RtLock, bit: u8, how: How, caller_masked: bool) {
        let task = current_task();
        if task == NO_TASK {
            return; // early boot, scheduler not started: no preemptible holder
        }
        let st = &lock.dep;
        let tag = ((how as u32) << 24)
            | if caller_masked { CALLER_MASKED } else { 0 }
            | if current_is_idle() { IDLE } else { 0 }
            | (task & TASK_MASK);
        if bit == WAIT_IRQS_OFF && caller_masked {
            // Prefer a waiter that really had IRQs masked for the report.
            let _ = st.first_masked_wait.compare_exchange(0, tag, Ordering::Relaxed, Ordering::Relaxed);
        }
        let first = if bit == WAIT_IRQS_OFF { &st.first_wait } else { &st.first_held };
        let _ = first.compare_exchange(0, tag, Ordering::Relaxed, Ordering::Relaxed);
        let prev = st.usage.fetch_or(bit, Ordering::AcqRel);
        if (prev | bit) == (WAIT_IRQS_OFF | HELD_IRQS_ON)
            && !st.reported.swap(true, Ordering::AcqRel)
        {
            report(lock);
        }
    }

    /// `task 3`, `task 2 (idle)`.
    struct Who(u32);

    impl core::fmt::Display for Who {
        fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
            let id = self.0 & TASK_MASK;
            if self.0 & IDLE != 0 {
                write!(f, "task {} (idle)", id)
            } else {
                write!(f, "task {}", id)
            }
        }
    }

    fn report(lock: &RtLock) {
        let st = &lock.dep;
        let held = st.first_held.load(Ordering::Relaxed);
        let masked = st.first_masked_wait.load(Ordering::Relaxed);
        let wait = if masked != 0 { masked } else { st.first_wait.load(Ordering::Relaxed) };
        let mut line = Line::new();
        use core::fmt::Write;
        let _ = write!(
            line,
            "LOCKDEP: rust class={} held with IRQs on by a preemptible task ({}, {}) \
             and waited on with IRQs masked ({}{}, {}) (#1093)\n",
            lock.class,
            How::name(held >> 24),
            Who(held),
            How::name(wait >> 24),
            if wait & CALLER_MASKED != 0 { ", IRQs already masked" } else { "" },
            Who(wait),
        );
        REPORTS.fetch_add(1, Ordering::Relaxed);
        line.emit();
    }

    /// Whether `lock`'s class has been held with IRQs on by a task (a
    /// preemptible holder) since boot. Host tests use it to show a class
    /// is only ever taken IRQ-saving (`component::registry`, #1438).
    #[cfg(test)]
    pub fn held_with_irqs_on(lock: &RtLock) -> bool {
        lock.dep.usage.load(Ordering::Acquire) & HELD_IRQS_ON != 0
    }

    /// Whether `lock`'s class has been waited on with IRQs masked.
    #[cfg(test)]
    pub fn waited_irqs_off(lock: &RtLock) -> bool {
        lock.dep.usage.load(Ordering::Acquire) & WAIT_IRQS_OFF != 0
    }

    /// The last report line this thread printed (host tests).
    #[cfg(test)]
    pub fn last_report() -> std::string::String {
        super::LAST.with(|l| l.borrow().clone())
    }

    /// Kernel self-test (`rust_run_tests`, lockdep kernels): reproduce the
    /// #1093 shape on a private class from the calling task, IRQs on. A
    /// preemptible holder takes it with IRQs open, then an IRQs-off caller
    /// waits on it. Returns true if exactly one report was printed and
    /// a second round printed nothing more.
    #[cfg(not(test))]
    pub fn self_test() -> bool {
        static SELFTEST: RtLock = RtLock::new("lockdep_selftest.expected_report");
        if !super::irq::task_irqs_on() || current_task() == NO_TASK {
            return false; // must run in a task with IRQs on
        }
        let before = report_count();
        drop(SELFTEST.lock_yielding()); // preemptible holder, IRQs on
        let after_holder = report_count();
        let masked = super::irq::save(); // an IRQs-off caller, as net_pump
        drop(SELFTEST.lock_irqsave()); // IRQs-off waiter: the report
        super::irq::restore(masked);
        let after_waiter = report_count();
        drop(SELFTEST.lock_irqsave()); // once per class
        drop(SELFTEST.lock_yielding());
        after_holder == before && after_waiter == before + 1 && report_count() == before + 1
    }
}

#[cfg(test)]
mod tests {
    use super::irq::sim;
    use super::lockdep::{last_report, report_count};
    use super::*;

    #[test]
    fn guards_release_and_restore_irqs() {
        static L: RtLock = RtLock::new("test.guards");
        assert!(sim::enabled());
        {
            let _g = L.lock_irqsave();
            assert!(L.is_locked());
            assert!(!sim::enabled());
            assert!(L.try_lock().is_none());
        }
        assert!(!L.is_locked());
        assert!(sim::enabled(), "lock_irqsave restores IRQs on drop");
        // A second class for the IRQs-on methods: mixing them with
        // lock_irqsave on L would be the reported #1093 shape.
        static T: RtLock = RtLock::new("test.guards_task");
        {
            let _g = T.try_lock().expect("free");
            assert!(T.is_locked());
            assert!(sim::enabled(), "try_lock leaves IRQs alone");
        }
        drop(T.lock_yielding());
        assert!(!T.is_locked());
    }

    /// #1641: only a lock whose `lock_yielding` holder is gone can be taken
    /// over, once, and the new holder releases it as usual.
    #[test]
    fn take_over_needs_a_gone_holder() {
        use crate::test_ffi_stubs::fake_task;
        static L: RtLock = RtLock::new("test.take_over");
        assert!(L.take_over_gone().is_none(), "free");
        fake_task::become_task(0x1641_0001);
        let g = L.lock_yielding();
        assert!(L.take_over_gone().is_none(), "the holder lives");
        core::mem::forget(g); // a killed holder drops nothing
        fake_task::become_task(0x1641_0002);
        assert!(L.take_over_gone().is_none(), "still alive");
        fake_task::kill(0x1641_0001);
        {
            let _g = L.take_over_gone().expect("its holder is gone");
            assert!(L.is_locked());
            assert!(L.take_over_gone().is_none(), "the new holder lives");
        }
        assert!(!L.is_locked());
        // A try_lock holder is not recorded and never counts as gone.
        let _t = L.try_lock().expect("free");
        assert!(L.take_over_gone().is_none());
    }

    #[test]
    fn irqsave_nests_inside_masked_section() {
        static L: RtLock = RtLock::new("test.nested_irqs");
        let outer = sim::save();
        {
            let _g = L.lock_irqsave();
        }
        assert!(!sim::enabled(), "inner guard restores the outer masked state");
        sim::restore(outer);
        assert!(sim::enabled());
    }

    /// Wait until the thread behind `rx` has done `what` `n` times. False if
    /// it ended first, or did not get there within two minutes (a hang guard:
    /// the wait normally ends with the event).
    fn waited(rx: &std::sync::mpsc::Receiver<sim::Wait>, what: sim::Wait, n: u32) -> bool {
        let end = std::time::Instant::now() + std::time::Duration::from_secs(120);
        let mut seen = 0;
        while seen < n {
            let left = end.saturating_duration_since(std::time::Instant::now());
            match rx.recv_timeout(left) {
                Ok(w) if w == what => seen += 1,
                Ok(_) if !left.is_zero() => {}
                _ => return false,
            }
        }
        true
    }

    #[test]
    fn lock_yielding_yields_while_held() {
        use std::sync::atomic::{AtomicBool, Ordering};
        use std::sync::Arc;
        static L: RtLock = RtLock::new("test.yielding_contended");
        let g = L.lock_yielding();
        let got = Arc::new(AtomicBool::new(false));
        let got2 = got.clone();
        let (tx, rx) = std::sync::mpsc::channel();
        let t = std::thread::spawn(move || {
            sim::report_waits(tx);
            let before = sim::yields();
            drop(L.lock_yielding());
            got2.store(true, Ordering::SeqCst);
            sim::yields() - before
        });
        waited(&rx, sim::Wait::Yield, 1);
        assert!(!got.load(Ordering::SeqCst), "waiter must not get a held lock");
        drop(g);
        let yields = t.join().unwrap();
        assert!(got.load(Ordering::SeqCst));
        assert!(yields > 0, "a contended lock_yielding yields instead of only spinning");
    }

    /// The #1093 shape: net_pump (IRQs masked, inside the lwIP core lock)
    /// waits on a lock that a preempted shell task holds with IRQs on.
    #[test]
    fn preemptible_holder_then_irqs_off_waiter_is_reported() {
        static L: RtLock = RtLock::new("test.netpump_shape");
        let before = report_count();
        // The telnet shell task (id 7) takes the lock with IRQs on.
        sim::set_task(7);
        drop(L.lock_yielding());
        assert_eq!(report_count(), before, "a preemptible holder alone is fine");
        // net_pump (task 3) waits on it with IRQs masked.
        sim::set_task(3);
        let core_lock = sim::save();
        drop(L.lock_irqsave());
        sim::restore(core_lock);
        sim::set_task(1);
        assert_eq!(report_count(), before + 1);
        let line = last_report();
        assert!(line.starts_with("LOCKDEP: rust class=test.netpump_shape "), "{line}");
        assert!(line.contains("held with IRQs on by a preemptible task (lock_yielding, task 7)"), "{line}");
        assert!(line.contains("waited on with IRQs masked (lock_irqsave, IRQs already masked, task 3)"), "{line}");
        // Once per class.
        drop(L.lock_yielding());
        drop(L.lock_irqsave());
        assert_eq!(report_count(), before + 1);
    }

    /// Same pair, other order, and a yielding lock taken with IRQs masked.
    #[test]
    fn irqs_off_waiter_then_preemptible_holder_is_reported() {
        static L: RtLock = RtLock::new("test.yield_irqs_off");
        let before = report_count();
        let masked = sim::save();
        drop(L.lock_yielding()); // waits with IRQs masked
        sim::restore(masked);
        assert_eq!(report_count(), before);
        let _g = L.try_lock().expect("free"); // held with IRQs on
        assert_eq!(report_count(), before + 1);
        let line = last_report();
        assert!(line.contains("class=test.yield_irqs_off"), "{line}");
        assert!(line.contains("(try_lock, task 1)"), "{line}");
        assert!(line.contains("(lock_yielding, IRQs already masked, task 1)"), "{line}");
    }

    #[test]
    fn safe_mixes_are_not_reported() {
        static IRQSAFE: RtLock = RtLock::new("test.irqsave_plus_masked_try");
        static TASKONLY: RtLock = RtLock::new("test.yielding_plus_try");
        let before = report_count();
        // IRQ-saving class read by an IRQs-off try_lock (holder can't be
        // preempted either way).
        drop(IRQSAFE.lock_irqsave());
        let m = sim::save();
        drop(IRQSAFE.try_lock());
        sim::restore(m);
        // Task-only class, plus an IRQs-off one-shot reader that never
        // waits (mm::eviction stats path).
        drop(TASKONLY.lock_yielding());
        let m = sim::save();
        drop(TASKONLY.try_lock());
        sim::restore(m);
        drop(TASKONLY.try_lock());
        assert_eq!(report_count(), before);
    }

    #[test]
    fn boot_context_is_not_recorded() {
        static L: RtLock = RtLock::new("test.boot");
        let before = report_count();
        sim::set_task(sim::NO_TASK); // this CPU's scheduler has not started
        let m = sim::save();
        drop(L.lock_irqsave());
        sim::restore(m);
        sim::set_task(1);
        drop(L.lock_yielding());
        assert_eq!(report_count(), before);
    }

    /// An idle task is a task, not boot: an ISR that interrupts idle and
    /// waits with IRQs masked is recorded (round-1 review). Idle tasks have
    /// ordinary ids; the report names them by their idle flag.
    #[test]
    fn idle_task_and_isr_on_idle_are_recorded() {
        static L: RtLock = RtLock::new("test.isr_on_idle");
        let before = report_count();
        drop(L.lock_yielding()); // task 1, IRQs on
        sim::set_task(2); // an ISR on idle task 2: IRQs masked
        sim::set_idle(true);
        let m = sim::save();
        drop(L.lock_irqsave());
        sim::restore(m);
        sim::set_idle(false);
        sim::set_task(1);
        assert_eq!(report_count(), before + 1);
        let line = last_report();
        assert!(line.contains("(lock_irqsave, IRQs already masked, task 2 (idle))"), "{line}");
        assert!(line.contains("(lock_yielding, task 1)"), "{line}");
    }

    /// The report names a waiter that really had IRQs masked when there is
    /// one, not the first `lock_irqsave` from a task with IRQs on.
    #[test]
    fn report_prefers_the_irqs_off_caller() {
        static L: RtLock = RtLock::new("test.prefers_masked_caller");
        static M: RtLock = RtLock::new("test.unmasked_caller_only");
        let before = report_count();
        sim::set_task(5);
        drop(L.lock_irqsave()); // a task, IRQs on: masks inside
        sim::set_task(3);
        let core_lock = sim::save(); // net_pump in the lwIP core lock
        drop(L.lock_irqsave());
        sim::restore(core_lock);
        sim::set_task(7);
        drop(L.lock_yielding()); // the preemptible holder: report
        sim::set_task(1);
        assert_eq!(report_count(), before + 1);
        let line = last_report();
        assert!(line.contains("waited on with IRQs masked (lock_irqsave, IRQs already masked, task 3)"), "{line}");
        // With no IRQs-off caller the report says so by leaving it out.
        drop(M.lock_irqsave());
        drop(M.lock_yielding());
        let line = last_report();
        assert!(line.contains("class=test.unmasked_caller_only"), "{line}");
        assert!(line.contains("waited on with IRQs masked (lock_irqsave, task 1)"), "{line}");
    }

    /// `lock_yielding` with IRQs masked never yields or sleeps (it spins),
    /// warns once per lock in every build, and lockdep records the wait.
    #[test]
    fn lock_yielding_with_irqs_masked_spins_and_warns_once() {
        use std::sync::atomic::{AtomicBool, Ordering};
        use std::sync::Arc;
        static L: RtLock = RtLock::new("test.yielding_masked");
        let g = L.lock_yielding(); // held by this thread
        let got = Arc::new(AtomicBool::new(false));
        let got2 = got.clone();
        let t = std::thread::spawn(move || {
            let (y, z) = (sim::yields(), sim::sleeps());
            let m = sim::save();
            drop(L.lock_yielding());
            sim::restore(m);
            got2.store(true, Ordering::SeqCst);
            // The RTLOCK line is this thread's last emitted line; a second
            // masked call prints nothing more.
            let warn = super::LAST.with(|l| l.borrow().clone());
            super::LAST.with(|l| l.borrow_mut().clear());
            let m = sim::save();
            drop(L.lock_yielding());
            sim::restore(m);
            let again = super::LAST.with(|l| l.borrow().clone());
            (sim::yields() - y, sim::sleeps() - z, warn, again)
        });
        std::thread::sleep(std::time::Duration::from_millis(30));
        assert!(!got.load(Ordering::SeqCst));
        drop(g);
        let (yields, sleeps, warn, again) = t.join().unwrap();
        assert_eq!((yields, sleeps), (0, 0), "no yield or sleep with IRQs masked");
        assert!(
            warn.starts_with("RTLOCK: class=test.yielding_masked lock_yielding called with IRQs masked"),
            "{warn}"
        );
        assert!(again.is_empty(), "once per lock: {again}");
    }

    /// A task that runs with IRQs masked by design counts as IRQs on: no
    /// RTLOCK line, no spin-only wait, no lockdep report for a task-only
    /// class (tasks started on JETSON_HW_TICK=OFF secondaries).
    #[test]
    fn masked_by_design_task_context_counts_as_irqs_on() {
        static L: RtLock = RtLock::new("test.masked_by_design");
        let before = report_count();
        sim::set_task_runs_masked(true);
        let m = sim::save(); // the task's normal state
        drop(L.lock_yielding());
        drop(L.try_lock());
        drop(L.lock_yielding());
        sim::restore(m);
        sim::set_task_runs_masked(false);
        assert!(!L.warned_masked.load(core::sync::atomic::Ordering::SeqCst), "no RTLOCK line");
        assert_eq!(report_count(), before);
        // A task that started unmasked (no flag) waiting with IRQs masked,
        // an ISR on it or an irqsave section: still a masked caller.
        let m = sim::save();
        drop(L.lock_yielding());
        sim::restore(m);
        assert!(L.warned_masked.load(core::sync::atomic::Ordering::SeqCst));
        assert_eq!(report_count(), before + 1, "held by a task, waited on with IRQs masked");
    }

    /// The flag never applies to an idle task (the kernel predicate checks
    /// is_idle_task; idle tasks have ordinary ids).
    #[test]
    fn masked_by_design_never_applies_to_idle() {
        static L: RtLock = RtLock::new("test.masked_by_design_idle");
        sim::set_task_runs_masked(true);
        sim::set_task(3);
        sim::set_idle(true);
        assert!(!sim::task_runs_masked());
        let m = sim::save();
        drop(L.lock_yielding());
        sim::restore(m);
        sim::set_idle(false);
        sim::set_task(1);
        sim::set_task_runs_masked(false);
        assert!(L.warned_masked.load(core::sync::atomic::Ordering::SeqCst), "idle is masked");
    }

    /// The livelock fix: a waiter that keeps failing moves from yields to
    /// 1 ms sleeps, so a lower-priority holder on its CPU gets to run.
    #[test]
    fn lock_yielding_sleeps_after_yields() {
        use std::sync::atomic::{AtomicBool, Ordering};
        use std::sync::Arc;
        static L: RtLock = RtLock::new("test.yielding_sleeps");
        let g = L.lock_yielding();
        let got = Arc::new(AtomicBool::new(false));
        let got2 = got.clone();
        let (tx, rx) = std::sync::mpsc::channel();
        let t = std::thread::spawn(move || {
            sim::report_waits(tx);
            let (y, z) = (sim::yields(), sim::sleeps());
            drop(L.lock_yielding());
            got2.store(true, Ordering::SeqCst);
            (sim::yields() - y, sim::sleeps() - z)
        });
        // Held until the third sleep, so that a waiter that went back to
        // yielding after a sleep would be over the cap below.
        waited(&rx, sim::Wait::Sleep, 3);
        assert!(!got.load(Ordering::SeqCst));
        drop(g);
        let (yields, sleeps) = t.join().unwrap();
        assert_eq!(yields, SLEEP_AFTER_YIELDS, "yields first, up to the cap");
        assert!(sleeps >= 3, "then sleeps between attempts: {sleeps}");
    }
}
