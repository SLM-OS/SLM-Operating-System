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

expect "spin crate mutex fails" 1 "\(extern-lock\) in <module>" <<'RS'
static M: spin::Mutex<u32> = spin::Mutex::new(0);
RS

expect "other .lock() fails" 1 "\(lock-call\) in Foo::bar" <<'RS'
impl Foo { fn bar(&self) { let _g = self.m.lock(); } }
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
