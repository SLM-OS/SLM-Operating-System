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
//! | [`RtLock::lock_yielding`] | unchanged (on) | try, spin briefly, then `yield()` | sections that allocate or run long; task context only |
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
//! Acquisitions with no current task (boot before the scheduler starts)
//! are not recorded: nothing can preempt a holder then. The `make test`
//! kernels build with lockdep on, production images (`make kernel`) with
//! it off (`LOCKDEP=ON|OFF`); with it off none of this code is compiled.

use core::marker::PhantomData;
use core::sync::atomic::{AtomicBool, Ordering};

/// Failed attempts [`RtLock::lock_yielding`] spins through before it
/// yields the CPU. A holder on another CPU usually lets go well inside
/// this; a holder preempted on this CPU only runs once we yield.
const YIELD_AFTER_SPINS: u32 = 64;

/// A spin lock with a lock class. See the module docs for the three ways
/// to take it.
pub struct RtLock {
    locked: AtomicBool,
    class: &'static str,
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
            locked: AtomicBool::new(false),
            class,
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
        self.locked.load(Ordering::Acquire)
    }

    fn try_acquire(&self) -> bool {
        self.locked
            .compare_exchange(false, true, Ordering::Acquire, Ordering::Relaxed)
            .is_ok()
    }

    /// Mask IRQs, then spin until the lock is free. IRQs stay masked
    /// until the guard drops, so the holder cannot be preempted and an
    /// IRQs-off caller on the same CPU never waits on a descheduled
    /// holder. The section must be short and must not allocate, free,
    /// yield or take a [`RtLock::lock_yielding`] lock.
    pub fn lock_irqsave(&self) -> RtGuard<'_> {
        let flags = irq::save();
        dep::wait_irqs_off(self, dep::How::IrqSave);
        while !self.try_acquire() {
            while self.locked.load(Ordering::Relaxed) {
                core::hint::spin_loop();
            }
        }
        RtGuard { lock: self, irq_flags: Some(flags), _not_send: PhantomData }
    }

    /// One attempt, IRQ state unchanged. `None` if the lock is held. Never
    /// waits, so it is safe from any context.
    pub fn try_lock(&self) -> Option<RtGuard<'_>> {
        if !self.try_acquire() {
            return None;
        }
        dep::held(self, dep::How::TryLock);
        Some(RtGuard { lock: self, irq_flags: None, _not_send: PhantomData })
    }

    /// Take the lock from task context with IRQs on: try, spin briefly,
    /// then `yield()` between attempts so a holder preempted on this CPU
    /// gets to run and release it. For sections that allocate or run
    /// long (model inference, a policy consult). Never call it with IRQs
    /// masked: lockdep reports that as waiting with IRQs off.
    pub fn lock_yielding(&self) -> RtGuard<'_> {
        dep::before_yielding(self);
        let mut spins: u32 = 0;
        while !self.try_acquire() {
            spins += 1;
            if spins >= YIELD_AFTER_SPINS {
                spins = 0;
                irq::yield_cpu();
            } else {
                core::hint::spin_loop();
            }
        }
        dep::held(self, dep::How::Yielding);
        RtGuard { lock: self, irq_flags: None, _not_send: PhantomData }
    }
}

impl Drop for RtGuard<'_> {
    fn drop(&mut self) {
        self.lock.locked.store(false, Ordering::Release);
        if let Some(flags) = self.irq_flags {
            irq::restore(flags);
        }
    }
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

    #[inline(always)]
    pub fn wait_irqs_off(_lock: &RtLock, _how: How) {
        #[cfg(any(test, feature = "lockdep"))]
        super::lockdep::note_wait_irqs_off(_lock, _how);
    }

    #[inline(always)]
    pub fn held(_lock: &RtLock, _how: How) {
        #[cfg(any(test, feature = "lockdep"))]
        super::lockdep::note_held(_lock, _how);
    }

    /// `lock_yielding` with IRQs already masked waits with IRQs off.
    #[inline(always)]
    pub fn before_yielding(_lock: &RtLock) {
        #[cfg(any(test, feature = "lockdep"))]
        if !super::irq::enabled() {
            super::lockdep::note_wait_irqs_off(_lock, How::Yielding);
        }
    }
}

/// IRQ state and yield. Kernel builds call the kernel; host tests run a
/// per-thread simulation so they can reproduce IRQs-off callers.
mod irq {
    #[cfg(not(test))]
    extern "C" {
        fn slm_irq_save() -> u64;
        fn slm_irq_restore(flags: u64);
        #[link_name = "yield"]
        fn sched_yield();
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

    /// Whether IRQs are unmasked on this CPU.
    #[cfg(all(not(test), feature = "lockdep"))]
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
    pub use sim::{enabled, restore, save, yield_cpu};

    /// Host-test simulation: IRQs start enabled (a task), `save` masks.
    #[cfg(test)]
    pub mod sim {
        use std::cell::Cell;
        std::thread_local! {
            static IRQS_ON: Cell<bool> = const { Cell::new(true) };
            static TASK: Cell<u32> = const { Cell::new(1) };
            static YIELDS: Cell<u32> = const { Cell::new(0) };
        }
        pub fn save() -> u64 {
            let was = IRQS_ON.with(|c| c.replace(false));
            if was { 0 } else { 1 }
        }
        pub fn restore(flags: u64) {
            IRQS_ON.with(|c| c.set(flags == 0));
        }
        pub fn enabled() -> bool {
            IRQS_ON.with(|c| c.get())
        }
        pub fn yield_cpu() {
            YIELDS.with(|c| c.set(c.get() + 1));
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
    use super::RtLock;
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
        reported: AtomicBool,
    }

    impl ClassState {
        pub const fn new() -> Self {
            ClassState {
                usage: AtomicU8::new(0),
                first_wait: AtomicU32::new(0),
                first_held: AtomicU32::new(0),
                reported: AtomicBool::new(false),
            }
        }
    }

    static REPORTS: AtomicU32 = AtomicU32::new(0);

    /// `LOCKDEP: rust` lines printed since boot.
    pub fn report_count() -> u32 {
        REPORTS.load(Ordering::Relaxed)
    }

    #[cfg(not(test))]
    fn current_task() -> u32 {
        crate::kernel_ffi::task_current().0
    }

    #[cfg(test)]
    fn current_task() -> u32 {
        super::irq::sim::task()
    }

    pub(super) fn note_wait_irqs_off(lock: &RtLock, how: How) {
        note(lock, WAIT_IRQS_OFF, how);
    }

    pub(super) fn note_held(lock: &RtLock, how: How) {
        if super::irq::enabled() {
            note(lock, HELD_IRQS_ON, how);
        }
    }

    fn note(lock: &RtLock, bit: u8, how: How) {
        let task = current_task();
        if task == 0 {
            return; // boot, before the scheduler: no preemptible holder
        }
        let st = &lock.dep;
        let tag = ((how as u32) << 24) | (task & 0x00FF_FFFF);
        let first = if bit == WAIT_IRQS_OFF { &st.first_wait } else { &st.first_held };
        let _ = first.compare_exchange(0, tag, Ordering::Relaxed, Ordering::Relaxed);
        let prev = st.usage.fetch_or(bit, Ordering::AcqRel);
        if (prev | bit) == (WAIT_IRQS_OFF | HELD_IRQS_ON)
            && !st.reported.swap(true, Ordering::AcqRel)
        {
            report(lock);
        }
    }

    fn report(lock: &RtLock) {
        let st = &lock.dep;
        let held = st.first_held.load(Ordering::Relaxed);
        let wait = st.first_wait.load(Ordering::Relaxed);
        let mut line = Line::new();
        use core::fmt::Write;
        let _ = write!(
            line,
            "LOCKDEP: rust class={} held with IRQs on by a preemptible task ({}, task {}) \
             and waited on with IRQs masked ({}, task {}) (#1093)\n",
            lock.class,
            How::name(held >> 24),
            held & 0x00FF_FFFF,
            How::name(wait >> 24),
            wait & 0x00FF_FFFF,
        );
        REPORTS.fetch_add(1, Ordering::Relaxed);
        line.emit();
    }

    /// Fixed buffer for one report line (no allocation: the reporter may
    /// run with IRQs masked).
    pub(super) struct Line {
        buf: [u8; 320],
        len: usize,
    }

    impl Line {
        fn new() -> Self {
            Line { buf: [0; 320], len: 0 }
        }

        #[cfg(not(test))]
        fn emit(&mut self) {
            let end = self.len.min(self.buf.len() - 1);
            self.buf[end] = 0;
            // SAFETY: NUL-terminated buffer that outlives the call. The
            // UART lock is IRQ-saving and never calls back into Rust.
            unsafe { crate::kernel_ffi::uart_puts(self.buf.as_ptr()) };
        }

        #[cfg(test)]
        fn emit(&mut self) {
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
        static LAST: core::cell::RefCell<std::string::String> =
            const { core::cell::RefCell::new(std::string::String::new()) };
    }

    /// The last report line this thread printed (host tests).
    #[cfg(test)]
    pub fn last_report() -> std::string::String {
        LAST.with(|l| l.borrow().clone())
    }

    /// Kernel self-test (`rust_run_tests`, lockdep kernels): reproduce the
    /// #1093 shape on a private class from the calling task, IRQs on. A
    /// preemptible holder takes it with IRQs open, then an IRQs-off caller
    /// waits on it. Returns true if exactly one report was printed and
    /// a second round printed nothing more.
    #[cfg(not(test))]
    pub fn self_test() -> bool {
        static SELFTEST: RtLock = RtLock::new("lockdep_selftest.expected_report");
        if !super::irq::enabled() || current_task() == 0 {
            return false; // must run in a task with IRQs on
        }
        let before = report_count();
        drop(SELFTEST.lock_yielding()); // preemptible holder, IRQs on
        let after_holder = report_count();
        drop(SELFTEST.lock_irqsave()); // IRQs-off waiter: the report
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

    #[test]
    fn lock_yielding_yields_while_held() {
        use std::sync::atomic::{AtomicBool, Ordering};
        use std::sync::Arc;
        static L: RtLock = RtLock::new("test.yielding_contended");
        let g = L.lock_yielding();
        let got = Arc::new(AtomicBool::new(false));
        let got2 = got.clone();
        let t = std::thread::spawn(move || {
            let before = sim::yields();
            drop(L.lock_yielding());
            got2.store(true, Ordering::SeqCst);
            sim::yields() - before
        });
        std::thread::sleep(std::time::Duration::from_millis(20));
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
        assert!(line.contains("waited on with IRQs masked (lock_irqsave, task 3)"), "{line}");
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
        assert!(line.contains("(lock_yielding, task 1)"), "{line}");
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
        sim::set_task(0);
        let m = sim::save();
        drop(L.lock_yielding());
        sim::restore(m);
        sim::set_task(1);
        drop(L.lock_yielding());
        assert_eq!(report_count(), before);
    }
}
