#!/bin/bash
#
# test-check-rust-locks.sh - Host-only test for scripts/check-rust-locks.py
# (#1104): every plain spin-lock shape is rejected, comments and strings are
# not, the allowlist needs a reason and cannot go stale, and the real tree
# passes.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CHECK="$ROOT/scripts/check-rust-locks.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

# expect <name> <exit status> <grep pattern or "-">; Rust source on stdin,
# allowlist in $ALLOW (default empty).
expect() {
    local name="$1" want="$2" pattern="$3" got=0 output
    rm -rf "$WORK/repo"
    mkdir -p "$WORK/repo/runtime/src" "$WORK/repo/scripts"
    cat > "$WORK/repo/runtime/src/m.rs"
    printf '%s\n' "${ALLOW:-}" > "$WORK/repo/scripts/rust-lock-allowlist.txt"
    output="$(python3 "$CHECK" --repo "$WORK/repo" 2>&1)" || got=$?
    if [[ "$got" != "$want" ]]; then
        echo "FAIL: $name: exit $got, wanted $want"; echo "$output"
        fails=$((fails + 1))
    elif [[ "$pattern" != "-" ]] && ! grep -qE -- "$pattern" <<<"$output"; then
        echo "FAIL: $name: no match for '$pattern'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $name"
    fi
}

expect "RtLock use passes" 0 "no plain spin locks" <<'RS'
static LOCK: RtLock = RtLock::new("m");
pub fn f() { let _g = LOCK.lock_irqsave(); }
pub fn g() -> bool { LOCK.try_lock().is_some() }
RS

# The pre-#1093 model_mem guard: a test-and-set loop with IRQs left on.
expect "plain SpinGuard (the #1093 shape) fails" 1 "m.rs:5: plain spin lock \(tas-acquire\) in SpinGuard::new" <<'RS'
static LOCK: AtomicBool = AtomicBool::new(false);
struct SpinGuard;
impl SpinGuard {
    fn new() -> Self {
        while LOCK.compare_exchange_weak(false, true, Ordering::Acquire, Ordering::Relaxed).is_err() {
            core::hint::spin_loop();
        }
        SpinGuard
    }
}
RS

expect "spin_loop wait fails" 1 "\(spin-wait\) in wait" <<'RS'
fn wait() { while BUSY.load(Ordering::Acquire) { core::hint::spin_loop(); } }
RS

expect "swap(true) acquire fails" 1 "\(tas-swap\) in take" <<'RS'
fn take() { while FLAG.swap(true, Ordering::Acquire) {} }
RS

expect "LOCK-named AtomicBool static fails" 1 "\(lock-static\) in static TABLE_LOCK" <<'RS'
static TABLE_LOCK: core::sync::atomic::AtomicBool = core::sync::atomic::AtomicBool::new(false);
RS

expect "spin crate mutex fails" 1 "\(extern-lock\) in static M" <<'RS'
static M: spin::Mutex<u32> = spin::Mutex::new(0);
RS

expect "other .lock() fails" 1 "\(lock-call\) in Foo::bar" <<'RS'
impl Foo { fn bar(&self) { let _g = self.m.lock(); } }
RS

# Round-2 shapes (#1104 review): rustfmt splits calls over lines, flags are
# not always bools or named *LOCK*, and a busy wait can be built from any
# try-lock, RtLock's included.
expect "rustfmt multi-line CAS on a non-LOCK static fails" 1 "m.rs:4: plain spin lock \(tas-acquire\) in f" <<'RS'
static BUSY: AtomicBool = AtomicBool::new(false);
fn f() {
    while BUSY
        .compare_exchange_weak(
            false,
            true,
            Ordering::Acquire,
            Ordering::Relaxed,
        )
        .is_err()
    {}
}
RS

expect "CAS with named constants fails" 1 "\(tas-acquire\) in f" <<'RS'
const FREE: bool = false; const HELD: bool = true;
fn f() { while FLAG.compare_exchange(FREE, HELD, Ordering::Acquire, Ordering::Relaxed).is_err() {} }
RS

expect "AtomicU8 CAS(0, 1) fails" 1 "\(tas-acquire\) in f" <<'RS'
fn f() { while STATE.compare_exchange(0, 1, Ordering::Acquire, Ordering::Relaxed).is_err() {} }
RS

expect "CAS update loop on a computed value passes" 0 - <<'RS'
fn bump() { let mut cur = N.load(Relaxed); while let Err(v) = N.compare_exchange(cur, cur + 1, AcqRel, Relaxed) { cur = v; } }
RS

expect "release-side CAS(true, false) / (1, 0) passes" 0 - <<'RS'
fn release() { let _ = FLAG.compare_exchange(true, false, Ordering::Release, Ordering::Relaxed); }
fn release_u8() { let _ = STATE.compare_exchange(1, 0, Ordering::Release, Ordering::Relaxed); }
RS

expect "inverted-polarity lock: while CAS(true, false).is_err() fails" 1 "\(tas-acquire\) in acquire" <<'RS'
static AVAILABLE: AtomicBool = AtomicBool::new(true);
pub fn acquire() { while AVAILABLE.compare_exchange(true, false, Ordering::Acquire, Ordering::Relaxed).is_err() {} }
pub fn release() { AVAILABLE.store(true, Ordering::Release); }
RS

expect "inverted-polarity lock: while CAS_weak(1, 0).is_err() fails" 1 "\(tas-acquire\) in acquire_u8" <<'RS'
static STATE: AtomicU8 = AtomicU8::new(1);
pub fn acquire_u8() { while STATE.compare_exchange_weak(1, 0, Ordering::Acquire, Ordering::Relaxed).is_err() {} }
RS

expect "discarded CAS(true, false) with its result used before the ; fails" 1 "\(tas-acquire\) in f" <<'RS'
fn f() { loop { let _ = AVAIL.compare_exchange(true, false, Ordering::Acquire, Ordering::Relaxed).is_err() && { work(); true }; } }
RS

expect "inverted-polarity try-acquire: if CAS(true, false).is_ok() fails" 1 "\(tas-acquire\) in try_take" <<'RS'
pub fn try_take() -> bool { if FREE_FLAG.compare_exchange(true, false, Ordering::Acquire, Ordering::Relaxed).is_ok() { return true; } false }
RS

expect "fetch_or(true) acquire fails" 1 "\(tas-swap\) in f" <<'RS'
fn f() { while FLAG.fetch_or(true, Ordering::Acquire) {} }
RS

expect "multi-line swap(true) fails" 1 "m.rs:1: plain spin lock \(tas-swap\) in f" <<'RS'
fn f() { while FLAG.swap(
    true, Ordering::Acquire) {} }
RS

expect "extern C spin_lock fails" 1 "m.rs:2: plain spin lock \(c-spin-lock\) in f" <<'RS'
extern "C" { fn spin_lock(l: *mut u8); fn spin_unlock(l: *mut u8); }
fn f() { unsafe { spin_lock(core::ptr::null_mut()); } }
RS

expect "lock type from another crate fails" 1 "\(lock-type\) in use other_crate::RwLock" <<'RS'
use other_crate::RwLock;
static M: RwLock<u32> = RwLock::new(0);
fn f() { let g = M.write(); let h = M.read(); }
RS

expect "Spinlock type with acquire() fails" 1 "\(lock-type\) in static M" <<'RS'
use parking::Spinlock;
static M: Spinlock<u32> = Spinlock::new(0);
fn f() { let g = M.acquire(); }
RS

expect "busy loop on RtLock::try_lock fails" 1 "\(try-lock-loop\) in f" <<'RS'
static L: RtLock = RtLock::new("x");
fn f() { let g = loop { if let Some(g) = L.try_lock() { break g; } }; }
RS

expect "try_lock in a while condition fails" 1 "\(try-lock-loop\) in f" <<'RS'
fn f() { while L.try_lock().is_none() { core_relax(); } }
RS

expect "one-shot try_lock passes, also beside a loop and in a for<'a> bound" 0 - <<'RS'
fn f() -> bool { for x in 0..3 { use_it(x); } L.try_lock().is_some() }
fn g<F: for<'a> Fn(&'a u8)>(cb: F) -> bool { L.try_lock().is_some() }
RS

expect "duplicate RtLock class fails" 1 "duplicate lock class \(dup-class\) 'a::b'" <<'RS'
static A: RtLock = RtLock::new("a::b");
static B: RtLock = RtLock::new("a::b");
RS

ALLOW='runtime/src/m.rs | static ALLOCATOR | heap' \
expect "module-scope hits are named by statement" 1 "\(extern-lock\) in use linked_list_allocator::LockedHeap" <<'RS'
use linked_list_allocator::LockedHeap;
#[global_allocator]
static ALLOCATOR: LockedHeap = LockedHeap::empty();
RS

expect "patterns in comments and strings pass" 0 - <<'RS'
// while L.compare_exchange_weak(false, true, ..) { core::hint::spin_loop(); }
/* static X_LOCK: AtomicBool = ...; x.lock() */
fn f() -> &'static [u8] { b"spin_loop() .lock() compare_exchange(false, true" }
fn g() -> char { '"' }
RS

ALLOW='runtime/src/m.rs | Foo::bar | test reason' \
expect "allowlisted item passes" 0 "1 allowlisted" <<'RS'
impl Foo { fn bar(&self) { let _g = self.m.lock(); } }
RS

ALLOW='runtime/src/m.rs | tests::* | host tests' \
expect "module wildcard covers nested items" 0 - <<'RS'
#[cfg(test)]
mod tests {
    struct G;
    impl G { fn new() -> Self { while S.compare_exchange(false, true, A, R).is_err() {} G } }
    fn t() { let _x = M.lock(); }
}
RS

ALLOW='runtime/src/m.rs | tests::* | host tests' \
expect "wildcard does not cover other modules" 1 "in other::t" <<'RS'
mod other { fn t() { let _x = M.lock(); } }
RS

ALLOW='runtime/src/m.rs | gone | was removed' \
expect "stale allowlist entry fails" 1 "stale allowlist entry 'runtime/src/m.rs \| gone'" <<'RS'
fn f() {}
RS

ALLOW='runtime/src/m.rs | Foo::bar' \
expect "allowlist entry without a reason fails" 1 "needs '<path> \| <item> \| <reason>'" <<'RS'
impl Foo { fn bar(&self) { let _g = self.m.lock(); } }
RS

# The real tree with its real allowlist.
got=0
output="$(python3 "$CHECK")" || got=$?
if [[ "$got" == 0 ]]; then
    echo "PASS: runtime/src passes with scripts/rust-lock-allowlist.txt"
else
    echo "FAIL: runtime/src: exit $got"; echo "$output"
    fails=$((fails + 1))
fi

if [[ "$fails" -ne 0 ]]; then
    echo "$fails check-rust-locks test(s) failed"
    exit 1
fi
echo "All check-rust-locks tests passed"
