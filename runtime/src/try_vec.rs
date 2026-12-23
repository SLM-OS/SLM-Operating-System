//! `Vec`s that report a full heap instead of panicking (#1698).
//!
//! `vec![0; n]` and `Vec::resize` end in Rust's allocation error handler,
//! which halts the kernel. A buffer whose size follows a model, a context
//! length or anything else a user picks is allocated here.

use alloc::vec::Vec;

/// `n` default (zero) elements, or `None` if the heap can't hold them.
pub fn zeroed<T: Copy + Default>(n: usize) -> Option<Vec<T>> {
    let mut v = Vec::new();
    grow(&mut v, n)?;
    Some(v)
}

/// Lengthen `v` to `n` elements, new ones zero. `None`, with `v` as it was,
/// if the heap can't hold them. No allocation when `v` has the capacity.
pub fn grow<T: Copy + Default>(v: &mut Vec<T>, n: usize) -> Option<()> {
    if n > v.len() {
        v.try_reserve_exact(n - v.len()).ok()?;
        v.resize(n, T::default());
    }
    Some(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn zeroed_and_grow() {
        assert_eq!(zeroed::<u16>(3).unwrap(), [0, 0, 0]);
        let mut v = alloc::vec![7u16, 8];
        grow(&mut v, 4).unwrap();
        assert_eq!(v, [7, 8, 0, 0]);
        grow(&mut v, 1).unwrap();
        assert_eq!(v.len(), 4, "never shorter");
    }

    /// Past `isize::MAX` bytes there is nothing to ask the heap for.
    #[test]
    fn impossible_sizes_are_an_error() {
        assert!(zeroed::<u16>(usize::MAX).is_none());
        let mut v = alloc::vec![1u32];
        assert!(grow(&mut v, usize::MAX / 2).is_none());
        assert_eq!(v, [1]);
    }
}
