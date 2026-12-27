//! Index masking against speculative out-of-bounds reads (#1673, ADR 0019
//! section 1): the Rust side of `kernel/include/nospec.h`.
//!
//! A bounds check is a conditional branch, and a core may run past it before
//! the comparison is known. An index that a user process chose can then read
//! memory far outside the array, and what it read can leak through the cache
//! (Spectre variant 1). Rust's own bounds checks are such branches too.
//!
//! [`index_nospec`] returns the index unchanged when it is below `size` and 0
//! otherwise, computed from the comparison's flags without a branch, with
//! CSDB after it: the mask is 0 on any path, speculative or not, where the
//! index is out of range.
//!
//! Use it after the bounds check, on every index that comes from a system
//! call's arguments, at the place where the array is indexed. The two such
//! places today: `loader::registry::with_entry` (SYS_INFER's model index) and
//! the block index of a `ModelHandle` in `mm::model_mem` (SYS_TOUCH_BLOCK).
//! `scripts/check-ubench-code.py` checks that the instructions are in every
//! ARM64 kernel.

/// All ones if `index < size`, 0 otherwise; no branch, and no speculation
/// past it with a stale value.
#[inline(always)]
pub fn index_mask_nospec(index: usize, size: usize) -> usize {
    #[cfg(target_arch = "aarch64")]
    {
        let mask: usize;
        // SAFETY: register-only arithmetic. `cmp` clears the carry flag
        // exactly when index < size (a borrow), and `sbc` of two zero
        // registers is then 0 - 0 - 1. `hint #20` is CSDB.
        unsafe {
            core::arch::asm!(
                "cmp {index}, {size}",
                "sbc {mask}, xzr, xzr",
                "hint #20",
                index = in(reg) index,
                size = in(reg) size,
                mask = lateout(reg) mask,
                options(pure, nomem, nostack),
            );
        }
        mask
    }
    #[cfg(not(target_arch = "aarch64"))]
    {
        // x86-64 has no user mode in SLM-OS, and host tests only need the
        // value: the same result, without the speculation barrier.
        if index < size { usize::MAX } else { 0 }
    }
}

/// `index` if it is below `size`, 0 otherwise. See the module comment.
#[inline(always)]
pub fn index_nospec(index: usize, size: usize) -> usize {
    index & index_mask_nospec(index, size)
}

/// Boot self-test (`rust_run_tests`): the mask's values on the running
/// kernel, where the asm path is the one in use. Returns the number of wrong
/// results.
pub fn self_test() -> u32 {
    let mut wrong = 0u32;
    let size = core::hint::black_box(10usize);
    for i in 0..10usize {
        wrong += (index_nospec(core::hint::black_box(i), size) != i) as u32;
    }
    for &i in &[10usize, 11, 0x100, 1 << 32, 1 << 63, usize::MAX] {
        wrong += (index_nospec(core::hint::black_box(i), size) != 0) as u32;
    }
    wrong += (index_nospec(core::hint::black_box(0), core::hint::black_box(0)) != 0) as u32;
    wrong += (index_mask_nospec(core::hint::black_box(0), size) != usize::MAX) as u32;
    wrong += (index_mask_nospec(size, size) != 0) as u32;
    wrong
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mask_keeps_indexes_below_the_size_and_zeroes_the_rest() {
        assert_eq!(self_test(), 0);
        for size in [1usize, 2, 8, 512, usize::MAX] {
            assert_eq!(index_nospec(0, size), 0);
            assert_eq!(index_nospec(size - 1, size), size - 1);
            assert_eq!(index_nospec(size, size), 0);
        }
        assert_eq!(index_nospec(5, 0), 0);
    }
}
