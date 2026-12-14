//! Research baselines and the evaluation driver for eviction-review-1
//! (`docs/archive/structural/eviction-review-1.md`).
//!
//! Test builds only (`#[cfg(test)]` in `mod.rs`): nothing here is
//! compiled into a kernel, and nothing here changes a shipped policy.
//! The baselines run through the same replay path as the shipped
//! policies (`mm::weight_cache`: real `model_mem` pools,
//! `evict_and_retry`, the registry), so every policy sees the same
//! candidate lists.
//!
//! - [`Belady`]: offline optimum. Evicts the candidate whose next use in
//!   the scenario is furthest away (never used again = infinitely far).
//!   It reads the replay position from the eviction clock, which
//!   `weight_cache` drives at `tick * SIM_TICK_NS` (tick 1-based).
//! - [`Clock`]: second chance over slot order. The reference bit of a
//!   slot is "accessed since the hand last passed it", read from the
//!   access count the replay keeps; a newly loaded block starts with the
//!   bit set.
//! - [`RandomPolicy`]: uniform over the candidates, seeded SplitMix64.
//! - [`LoadMru`]: evicts the most recently loaded block. Not a baseline
//!   of the review: the audit compares it with `first_candidate`.
//! - [`Arc`]: ARC (Megiddo & Modha, FAST 2003, Fig. 4) keyed on block
//!   content. It needs to see every request, which the eviction trait
//!   does not provide, so the replay reports each access to it through
//!   [`set_access_observer`]. The shipped `ARCPolicy` is not used as the
//!   ARC baseline: the replay never calls its `notify_access`, and its
//!   feedback path keys ghost entries on slot ids, so its T1/T2 lists do
//!   not follow the content (see the review's audit).

// The whole module sits in `imp` so the lock check's allowlist can name
// it (`imp::*`): it uses std::sync::Mutex, which only host tests may.
pub use imp::*;

mod imp {
    extern crate std;

    use std::boxed::Box;
    use std::collections::{HashMap, VecDeque};
    use std::string::String;
    use std::sync::{Arc as StdArc, Mutex};
    use std::vec::Vec;

    use crate::mm::eviction::{BlockMeta, EvictionPolicy, SIM_TICK_NS};

    /// Residency key of the replay: `(model_id, layer_idx, pool)`.
    pub type Key = (u8, i16, u8);

    fn key_of(b: &BlockMeta) -> Key {
        (b.model_id, b.layer_idx, b.pool_type as u8)
    }

    /// 0-based index of the access being replayed.
    fn position() -> usize {
        let t = crate::mm::eviction::now_ns() / SIM_TICK_NS;
        (t as usize).saturating_sub(1)
    }

    // -----------------------------------------------------------------------------
    // Access observer (ARC needs every request)
    // -----------------------------------------------------------------------------

    type Observer = Box<dyn FnMut(Key, bool) + Send>;
    static OBSERVER: Mutex<Option<Observer>> = Mutex::new(None);

    /// Install (or clear) the per-access observer `weight_cache` calls with
    /// `(key, hit)` before it handles each access.
    pub fn set_access_observer(o: Option<Observer>) {
        *OBSERVER.lock().unwrap() = o;
    }

    /// Called by `weight_cache::access` (test builds only).
    pub fn observe_access(key: Key, hit: bool) {
        if let Some(o) = OBSERVER.lock().unwrap().as_mut() {
            o(key, hit);
        }
    }

    // -----------------------------------------------------------------------------
    // Bélády
    // -----------------------------------------------------------------------------

    pub struct Belady {
        uses: StdArc<HashMap<Key, Vec<usize>>>,
    }

    impl Belady {
        /// `keys`: the scenario's access sequence.
        pub fn new(keys: &[Key]) -> Self {
            let mut uses: HashMap<Key, Vec<usize>> = HashMap::new();
            for (i, k) in keys.iter().enumerate() {
                uses.entry(*k).or_default().push(i);
            }
            Belady { uses: StdArc::new(uses) }
        }

        pub fn shared(&self) -> Self {
            Belady { uses: self.uses.clone() }
        }

        fn next_use(&self, k: &Key, after: usize) -> usize {
            match self.uses.get(k) {
                Some(v) => {
                    let i = v.partition_point(|&p| p <= after);
                    v.get(i).copied().unwrap_or(usize::MAX)
                }
                None => usize::MAX,
            }
        }
    }

    impl EvictionPolicy for Belady {
        fn select_victim(&mut self, c: &[BlockMeta]) -> usize {
            let p = position();
            let mut best = 0;
            let mut best_next = self.next_use(&key_of(&c[0]), p);
            for (i, b) in c.iter().enumerate().skip(1) {
                let n = self.next_use(&key_of(b), p);
                if n > best_next {
                    best = i;
                    best_next = n;
                }
            }
            best
        }
        fn name(&self) -> &'static str {
            "Belady"
        }
    }

    // -----------------------------------------------------------------------------
    // CLOCK
    // -----------------------------------------------------------------------------

    #[derive(Default)]
    pub struct Clock {
        hand: u32,
        /// slot block_id -> (load_time, access_count when the hand last passed)
        seen: HashMap<u32, (u64, u32)>,
    }

    impl EvictionPolicy for Clock {
        fn select_victim(&mut self, c: &[BlockMeta]) -> usize {
            // Candidates arrive in slot order; start at the first slot at or
            // after the hand, wrapping.
            let n = c.len();
            let start = c.iter().position(|b| b.block_id >= self.hand).unwrap_or(0);
            for step in 0..=n {
                let i = (start + step) % n;
                let b = &c[i];
                let referenced = match self.seen.get(&b.block_id) {
                    Some(&(lt, cnt)) if lt == b.load_time => b.access_count > cnt,
                    _ => true, // newly loaded: bit set on load
                };
                if referenced {
                    self.seen.insert(b.block_id, (b.load_time, b.access_count));
                } else {
                    self.hand = b.block_id.wrapping_add(1);
                    return i;
                }
            }
            // Unreachable: one full sweep clears every bit.
            start
        }
        fn reset(&mut self) {
            self.hand = 0;
            self.seen.clear();
        }
        fn name(&self) -> &'static str {
            "CLOCK"
        }
    }

    // -----------------------------------------------------------------------------
    // Random and load-MRU
    // -----------------------------------------------------------------------------

    pub struct RandomPolicy {
        state: u64,
    }

    impl RandomPolicy {
        pub fn new(seed: u64) -> Self {
            RandomPolicy { state: seed }
        }
        fn next(&mut self) -> u64 {
            // SplitMix64
            self.state = self.state.wrapping_add(0x9E37_79B9_7F4A_7C15);
            let mut z = self.state;
            z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
            z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
            z ^ (z >> 31)
        }
    }

    impl EvictionPolicy for RandomPolicy {
        fn select_victim(&mut self, c: &[BlockMeta]) -> usize {
            (self.next() % c.len() as u64) as usize
        }
        fn name(&self) -> &'static str {
            "Random"
        }
    }

    /// Control for the candidate-order audit: shows `inner` the candidates
    /// reversed (`reverse`) or in a seeded shuffle, and maps its choice
    /// back. A policy whose choice depends only on candidate contents
    /// gives the same faults either way; one that reads the slot order
    /// (first_candidate) does not.
    pub struct Permuted {
        inner: Box<dyn EvictionPolicy + Send>,
        reverse: bool,
        rng: RandomPolicy,
        perm: Vec<usize>,
        buf: Vec<BlockMeta>,
    }

    impl Permuted {
        pub fn new(inner: Box<dyn EvictionPolicy + Send>, reverse: bool, seed: u64) -> Self {
            Permuted { inner, reverse, rng: RandomPolicy::new(seed), perm: Vec::new(), buf: Vec::new() }
        }
    }

    impl EvictionPolicy for Permuted {
        fn select_victim(&mut self, c: &[BlockMeta]) -> usize {
            let n = c.len();
            self.perm.clear();
            self.perm.extend(0..n);
            if self.reverse {
                self.perm.reverse();
            } else {
                for i in (1..n).rev() {
                    let j = (self.rng.next() % (i as u64 + 1)) as usize;
                    self.perm.swap(i, j);
                }
            }
            self.buf.clear();
            self.buf.extend(self.perm.iter().map(|&i| c[i]));
            let v = self.inner.select_victim(&self.buf);
            self.perm[v]
        }
        fn update_feedback(&mut self, block_id: u32, was_fault: bool) {
            self.inner.update_feedback(block_id, was_fault);
        }
        fn reset(&mut self) {
            self.inner.reset();
        }
        fn name(&self) -> &'static str {
            "Permuted"
        }
    }

    #[derive(Default)]
    pub struct LoadMru;

    impl EvictionPolicy for LoadMru {
        fn select_victim(&mut self, c: &[BlockMeta]) -> usize {
            let mut best = 0;
            for (i, b) in c.iter().enumerate().skip(1) {
                if b.load_time > c[best].load_time {
                    best = i;
                }
            }
            best
        }
        fn name(&self) -> &'static str {
            "LoadMRU"
        }
    }

    // -----------------------------------------------------------------------------
    // ARC (content-keyed, sees every request)
    // -----------------------------------------------------------------------------

    #[derive(Default)]
    struct Lru {
        q: VecDeque<Key>,
    }

    impl Lru {
        fn contains(&self, k: &Key) -> bool {
            self.q.contains(k)
        }
        fn remove(&mut self, k: &Key) -> bool {
            if let Some(i) = self.q.iter().position(|x| x == k) {
                self.q.remove(i);
                true
            } else {
                false
            }
        }
        fn push_mru(&mut self, k: Key) {
            self.q.push_back(k);
        }
        fn pop_lru(&mut self) -> Option<Key> {
            self.q.pop_front()
        }
        fn len(&self) -> usize {
            self.q.len()
        }
    }

    #[derive(Default)]
    pub struct ArcState {
        c: usize,
        pool: u8,
        p: f64,
        t1: Lru,
        t2: Lru,
        b1: Lru,
        b2: Lru,
        /// Victim chosen by REPLACE for the request in flight.
        pending: Option<Key>,
    }

    impl ArcState {
        pub fn new(capacity: usize, pool: u8) -> Self {
            ArcState { c: capacity, pool, ..Default::default() }
        }

        fn replace(&mut self, x: &Key) {
            let t1_ok = self.t1.len() > 0
                && ((self.t1.len() as f64) > self.p
                    || (self.b2.contains(x) && (self.t1.len() as f64) == self.p));
            let v = if t1_ok {
                let v = self.t1.pop_lru().unwrap();
                self.b1.push_mru(v);
                v
            } else {
                let v = self.t2.pop_lru().unwrap();
                self.b2.push_mru(v);
                v
            };
            self.pending = Some(v);
        }

        /// One request, as in Fig. 4. Sets `pending` when the cache is full
        /// and a block must go.
        pub fn access(&mut self, x: Key) {
            if x.2 != self.pool {
                return;
            }
            self.pending = None;
            if self.t1.remove(&x) {
                self.t2.push_mru(x);
                return;
            }
            if self.t2.remove(&x) {
                self.t2.push_mru(x);
                return;
            }
            let (l1, l2) = (self.b1.len() as f64, self.b2.len() as f64);
            if self.b1.contains(&x) {
                self.p = (self.p + (l2 / l1).max(1.0)).min(self.c as f64);
                self.replace(&x);
                self.b1.remove(&x);
                self.t2.push_mru(x);
                return;
            }
            if self.b2.contains(&x) {
                self.p = (self.p - (l1 / l2).max(1.0)).max(0.0);
                self.replace(&x);
                self.b2.remove(&x);
                self.t2.push_mru(x);
                return;
            }
            let (t1, t2, b1, b2) = (self.t1.len(), self.t2.len(), self.b1.len(), self.b2.len());
            if t1 + b1 == self.c {
                if t1 < self.c {
                    self.b1.pop_lru();
                    self.replace(&x);
                } else {
                    // B1 empty: evict T1's LRU without a ghost entry.
                    self.pending = self.t1.pop_lru();
                }
            } else if t1 + b1 < self.c && t1 + t2 + b1 + b2 >= self.c {
                if t1 + t2 + b1 + b2 == 2 * self.c {
                    self.b2.pop_lru();
                }
                self.replace(&x);
            }
            self.t1.push_mru(x);
        }
    }

    /// ARC baseline: the eviction-trait face of a shared [`ArcState`].
    pub struct Arc {
        st: StdArc<Mutex<ArcState>>,
    }

    impl Arc {
        pub fn new(st: StdArc<Mutex<ArcState>>) -> Self {
            Arc { st }
        }
    }

    impl EvictionPolicy for Arc {
        fn select_victim(&mut self, c: &[BlockMeta]) -> usize {
            let v = self.st.lock().unwrap().pending.take();
            match v {
                Some(k) => c.iter().position(|b| key_of(b) == k).unwrap_or_else(|| {
                    panic!("ARC victim {:?} is not resident", k)
                }),
                None => panic!("ARC asked for a victim it did not choose (cache not full in ARC's view)"),
            }
        }
        fn name(&self) -> &'static str {
            "ARC-ref"
        }
    }

    // -----------------------------------------------------------------------------
    // Policy factory for the driver
    // -----------------------------------------------------------------------------

    /// Names the driver accepts: every shipped name (`registry::
    /// make_policy_by_name`) plus `belady`, `clock`, `random`, `arc_ref`,
    /// `load_mru`.
    pub const RESEARCH_POLICIES: [&str; 5] = ["belady", "clock", "random", "arc_ref", "load_mru"];

    /// Build the policy `name` for one pool of one scenario replay.
    /// `keys` is the scenario's access sequence; `seed` seeds `random`;
    /// `capacity` is the pool's block count (for ARC). Returns the policy
    /// and, for ARC, the state the access observer must drive.
    pub fn make(
        name: &str,
        keys: &[Key],
        seed: u64,
        capacity: usize,
        pool: u8,
    ) -> Option<(Box<dyn EvictionPolicy + Send>, Option<StdArc<Mutex<ArcState>>>)> {
        match name {
            "belady" => Some((Box::new(Belady::new(keys)), None)),
            "clock" => Some((Box::new(Clock::default()), None)),
            "random" => Some((Box::new(RandomPolicy::new(seed ^ ((pool as u64) << 56))), None)),
            "load_mru" => Some((Box::new(LoadMru), None)),
            "arc_ref" => {
                let st = StdArc::new(Mutex::new(ArcState::new(capacity, pool)));
                Some((Box::new(Arc::new(st.clone())), Some(st)))
            }
            _ if name.ends_with("@rev") || name.ends_with("@shuf") => {
                let (base, rev) = match name.strip_suffix("@rev") {
                    Some(b) => (b, true),
                    None => (name.strip_suffix("@shuf").unwrap(), false),
                };
                if base.contains('@') || base == "arc_ref" {
                    return None; // arc_ref's observer is keyed to the unwrapped policy
                }
                let (inner, _) = make(base, keys, seed, capacity, pool)?;
                let s = seed ^ 0x5EED_0000 ^ ((pool as u64) << 48);
                Some((Box::new(Permuted::new(inner, rev, s)), None))
            }
            _ => crate::mm::eviction::registry::make_policy_by_name(name).map(|p| (p, None)),
        }
    }

    /// Human-readable list of every policy the driver runs by default.
    pub fn default_policies() -> Vec<String> {
        [
            "lru", "lfu", "arc", "arc_ref", "clock", "random", "first_candidate", "load_mru",
            "slm", "xgboost", "mlp", "cacheus", "belady",
        ]
        .iter()
        .map(|s| String::from(*s))
        .collect()
    }
}
