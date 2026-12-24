//! Access recorder for the SLM forward pass (eviction-review-1).
//!
//! While armed, every weight-tensor read through
//! [`LoadedSlm::tensor_info_and_bytes`](crate::slm::registry::LoadedSlm::tensor_info_and_bytes)
//! and every KV-cache append and attention view is appended to a
//! fixed-capacity buffer as a 16-byte [`AccessRecord`]: what region,
//! which layer, and the byte range touched. The shell saves the buffer
//! with `slm trace save <path>`; the eviction review quantizes the
//! ranges into 2 MB blocks offline and replays them through the
//! eviction policies.
//!
//! Disarmed (the default) each hook costs one relaxed atomic load. The
//! buffer is reserved at `arm`, so recording never allocates, and the
//! lock is held only for one push (`lock_irqsave`, no allocation).
//! Records past the capacity are counted in `dropped`, not stored.

use alloc::vec::Vec;
use core::sync::atomic::{AtomicBool, AtomicU64, Ordering};

use crate::sync::RtLock;

/// A weight tensor read; `offset` is the byte offset in the loaded
/// weight buffer (the GGUF file image), `layer` the block number or -1.
pub const KIND_WEIGHT: u8 = 0;
/// K cache write of one position (`kv_cache::append`).
pub const KIND_K_APPEND: u8 = 1;
/// V cache write of one position.
pub const KIND_V_APPEND: u8 = 2;
/// K cache read for attention (`k_view_with_pending`): positions `0..=len`.
pub const KIND_K_VIEW: u8 = 3;
/// V cache read for attention.
pub const KIND_V_VIEW: u8 = 4;

/// One recorded access. Layout is the on-disk record of the `SAT1`
/// file `slm trace save` writes (little-endian, 16 bytes).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct AccessRecord {
    /// `KIND_*`.
    pub kind: u8,
    /// Registry slot of the model, or 0xFF for a model outside the registry
    /// (file version 2). Without the `weight_pager` feature always 0, and
    /// the file version is 1.
    pub model: u8,
    /// Transformer block, or -1 for tensors outside the blocks
    /// (embedding, output norm, LM head).
    pub layer: i16,
    /// Bytes touched.
    pub len: u32,
    /// Byte offset: in the weight buffer for weights, in the K or V
    /// array (`[layer][pos][kv_head][dim]`, FP16) for the KV kinds.
    pub offset: u64,
}

const _: () = assert!(core::mem::size_of::<AccessRecord>() == 16);

/// Largest buffer `arm` accepts (16 MB of records).
pub const MAX_RECORDS: usize = 1 << 20;

static ARMED: AtomicBool = AtomicBool::new(false);
static DROPPED: AtomicU64 = AtomicU64::new(0);
static LOCK: RtLock = RtLock::new("slm::access_trace");
static mut BUF: Vec<AccessRecord> = Vec::new();

/// The model whose forward pass runs. Forward passes hold the registry lock,
/// so there is one at a time.
#[cfg(feature = "weight_pager")]
static MODEL: core::sync::atomic::AtomicU8 = core::sync::atomic::AtomicU8::new(0xFF);

/// The records from here on are `slm`'s. Registry lock held.
#[cfg(feature = "weight_pager")]
pub fn set_model(slm: &crate::slm::registry::LoadedSlm) {
    // Also while not recording: it may start in the middle of this pass.
    let slot = crate::slm::registry::slot_of(slm).map_or(0xFF, |(slot, _)| slot as u8);
    MODEL.store(slot, Ordering::Relaxed);
}

#[cfg(feature = "weight_pager")]
fn model() -> u8 {
    MODEL.load(Ordering::Relaxed)
}
#[cfg(not(feature = "weight_pager"))]
fn model() -> u8 {
    0
}

/// Start recording into a fresh buffer of `capacity` records
/// (1..=[`MAX_RECORDS`]). Drops anything recorded before. Returns false
/// on a bad capacity or a failed reservation.
pub fn arm(capacity: usize) -> bool {
    if capacity == 0 || capacity > MAX_RECORDS {
        return false;
    }
    let mut fresh: Vec<AccessRecord> = Vec::new();
    if fresh.try_reserve_exact(capacity).is_err() {
        return false;
    }
    ARMED.store(false, Ordering::SeqCst);
    let old = {
        let _g = LOCK.lock_irqsave();
        // SAFETY: BUF is only touched with LOCK held.
        unsafe { core::mem::replace(&mut *core::ptr::addr_of_mut!(BUF), fresh) }
    };
    drop(old); // freed outside the IRQs-off section
    DROPPED.store(0, Ordering::SeqCst);
    ARMED.store(true, Ordering::SeqCst);
    true
}

/// Stop recording; the buffer stays for `copy_out`.
pub fn stop() {
    ARMED.store(false, Ordering::SeqCst);
}

/// Whether recording is on.
#[inline]
pub fn armed() -> bool {
    ARMED.load(Ordering::Relaxed)
}

/// `(recorded, dropped)`.
pub fn counts() -> (usize, u64) {
    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held.
    let n = unsafe { (*core::ptr::addr_of!(BUF)).len() };
    (n, DROPPED.load(Ordering::SeqCst))
}

/// Copy records `[start, start + out.len())` into `out`; returns how
/// many were copied.
pub fn copy_out(start: usize, out: &mut [AccessRecord]) -> usize {
    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held.
    let buf = unsafe { &*core::ptr::addr_of!(BUF) };
    if start >= buf.len() {
        return 0;
    }
    let n = core::cmp::min(out.len(), buf.len() - start);
    out[..n].copy_from_slice(&buf[start..start + n]);
    n
}

/// Free the buffer and stop.
pub fn clear() {
    ARMED.store(false, Ordering::SeqCst);
    let old = {
        let _g = LOCK.lock_irqsave();
        // SAFETY: LOCK held.
        unsafe { core::mem::take(&mut *core::ptr::addr_of_mut!(BUF)) }
    };
    drop(old);
    DROPPED.store(0, Ordering::SeqCst);
}

#[inline]
fn push(rec: AccessRecord) {
    let _g = LOCK.lock_irqsave();
    // SAFETY: LOCK held.
    let buf = unsafe { &mut *core::ptr::addr_of_mut!(BUF) };
    if buf.len() < buf.capacity() {
        buf.push(rec); // within capacity: no allocation
    } else {
        DROPPED.fetch_add(1, Ordering::Relaxed);
    }
}

/// Block number from a GGUF tensor name (`blk.<n>.…`), else -1.
fn layer_of(name: &str) -> i16 {
    let rest = match name.strip_prefix("blk.") {
        Some(r) => r,
        None => return -1,
    };
    let mut v: i32 = 0;
    let mut any = false;
    for b in rest.bytes() {
        if !b.is_ascii_digit() {
            break;
        }
        any = true;
        v = v * 10 + i32::from(b - b'0');
        if v > i32::from(i16::MAX) {
            return -1;
        }
    }
    if any { v as i16 } else { -1 }
}

/// Hook: a weight tensor `name` at `offset..offset+len` of the weight buffer.
#[inline]
pub fn record_weight(name: &str, offset: usize, len: usize) {
    if !armed() {
        return;
    }
    push(AccessRecord {
        kind: KIND_WEIGHT,
        model: model(),
        layer: layer_of(name),
        len: u32::try_from(len).unwrap_or(u32::MAX),
        offset: offset as u64,
    });
}

/// Hook: a KV access of `kind` in `layer`, element range `off..off+n`
/// of the FP16 K or V array.
#[inline]
pub fn record_kv(kind: u8, layer: usize, off_elems: usize, n_elems: usize) {
    if !armed() {
        return;
    }
    push(AccessRecord {
        kind,
        model: model(),
        layer: i16::try_from(layer).unwrap_or(-1),
        len: u32::try_from(n_elems.saturating_mul(2)).unwrap_or(u32::MAX),
        offset: (off_elems as u64).saturating_mul(2),
    });
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    #[test]
    fn layer_numbers_parse_from_tensor_names() {
        assert_eq!(layer_of("blk.0.attn_q.weight"), 0);
        assert_eq!(layer_of("blk.27.ffn_down.weight"), 27);
        assert_eq!(layer_of("token_embd.weight"), -1);
        assert_eq!(layer_of("output.weight"), -1);
        assert_eq!(layer_of("blk.x.attn_q.weight"), -1);
    }

    #[test]
    fn records_only_while_armed_and_counts_overflow() {
        clear();
        let model = model();
        record_weight("blk.1.attn_q.weight", 100, 50);
        assert_eq!(counts(), (0, 0), "disarmed: nothing recorded");
        assert!(arm(2));
        record_weight("blk.1.attn_q.weight", 100, 50);
        record_kv(KIND_K_APPEND, 3, 10, 4);
        record_kv(KIND_V_VIEW, 3, 0, 8);
        assert_eq!(counts(), (2, 1));
        stop();
        record_weight("output.weight", 0, 1);
        assert_eq!(counts(), (2, 1), "stopped: nothing more recorded");
        let mut out = [AccessRecord::default(); 4];
        assert_eq!(copy_out(0, &mut out), 2);
        assert_eq!(out[0], AccessRecord { kind: KIND_WEIGHT, model, layer: 1, len: 50, offset: 100 });
        assert_eq!(out[1], AccessRecord { kind: KIND_K_APPEND, model, layer: 3, len: 8, offset: 20 });
        assert_eq!(copy_out(1, &mut out), 1);
        assert_eq!(copy_out(2, &mut out), 0);
        assert!(!arm(0));
        assert!(!arm(MAX_RECORDS + 1));
        clear();
        assert_eq!(counts(), (0, 0));
    }
}
