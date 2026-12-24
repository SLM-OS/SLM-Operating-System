//! Lookup tables and the merge loop of the BPE encoder (#1744).
//!
//! Pieces of text are numbers here ([`Sym`]), not strings: a piece the
//! vocabulary has is its token id, so a merged piece needs no lookup to
//! become a token and a merge no allocation. The tables are flat arrays of a
//! fixed size, built once per model by [`crate::slm::tokenizer::Bbpe`].
//!
//! The order of merges is the usual one: always the adjacent pair with the
//! lowest rank, the leftmost of equals.

use alloc::collections::BinaryHeap;
use alloc::vec::Vec;
use core::cmp::Reverse;
use core::ops::Range;

/// A piece of text: the token id for one in the vocabulary (the lowest id if
/// several have the same bytes), a number from the vocabulary's size on for
/// one only the merge rules name.
pub type Sym = u32;

/// A piece no merge rule names and the vocabulary doesn't have.
pub const NO_SYM: Sym = u32::MAX;

/// An empty `Vec` with room for `n`, `None` if the heap has no such block.
fn room<T>(n: usize) -> Option<Vec<T>> {
    let mut v = Vec::new();
    v.try_reserve_exact(n).ok()?;
    Some(v)
}

/// FNV-1a with a final mix, so that the top bits, which pick the bucket,
/// depend on every byte of a short string.
fn hash(s: &[u8]) -> u32 {
    let mut h = 0x811C_9DC5u32;
    for &b in s {
        h = (h ^ u32::from(b)).wrapping_mul(0x0100_0193);
    }
    h ^= h >> 15;
    h = h.wrapping_mul(0x85EB_CA6B);
    h ^ (h >> 13)
}

/// Token bytes to token id. Entries are sorted by hash, then bytes, then id,
/// and `starts` cuts them into buckets of about two by the hash's top bits.
/// Each lookup is a binary search inside a bucket, so a file made to collide
/// costs a few more steps, not a scan.
pub struct StrIndex {
    /// Bucket `b` is `entries[starts[b]..starts[b + 1]]`.
    starts: Vec<u32>,
    /// (hash, id).
    entries: Vec<(u32, u32)>,
    shift: u32,
}

impl StrIndex {
    /// `None` if the heap can't hold it. `vocab` has at most `u32::MAX`
    /// entries ([`crate::slm::tokenizer::MAX_PLAUSIBLE_VOCAB`]).
    pub fn new(vocab: &[Vec<u8>]) -> Option<Self> {
        let mut entries = room(vocab.len())?;
        entries.extend(vocab.iter().enumerate().map(|(id, s)| (hash(s), id as u32)));
        entries.sort_unstable_by(|a, b| {
            a.0.cmp(&b.0)
                .then_with(|| vocab[a.1 as usize].cmp(&vocab[b.1 as usize]))
                .then(a.1.cmp(&b.1))
        });
        let bits = (vocab.len() / 2).max(2).ilog2();
        let shift = 32 - bits;
        let mut starts = room((1usize << bits) + 1)?;
        let mut at = 0usize;
        for bucket in 0..1u32 << bits {
            starts.push(at as u32);
            while entries.get(at).is_some_and(|e| e.0 >> shift == bucket) {
                at += 1;
            }
        }
        starts.push(at as u32);
        Some(Self { starts, entries, shift })
    }

    /// The lowest id whose bytes are `s`.
    pub fn get(&self, vocab: &[Vec<u8>], s: &[u8]) -> Option<u32> {
        let h = hash(s);
        let b = (h >> self.shift) as usize;
        let bucket = &self.entries[self.starts[b] as usize..self.starts[b + 1] as usize];
        let at = bucket.partition_point(|&(eh, id)| (eh, vocab[id as usize].as_slice()) < (h, s));
        bucket.get(at).filter(|&&(eh, id)| eh == h && vocab[id as usize] == s).map(|&(_, id)| id)
    }

    #[cfg(test)]
    pub fn heap_bytes(&self) -> usize {
        self.starts.capacity() * 4 + self.entries.capacity() * 8
    }
}

/// One merge rule under its left piece.
#[derive(Clone, Copy)]
struct Rule {
    right: Sym,
    rank: u32,
    out: Sym,
}

/// (left, right) to (rank, merged piece): the rules sorted by left, then
/// right, with an index of where each left piece's rules start.
pub struct MergeTable {
    /// The rules of left piece `s` are `rules[starts[s]..starts[s + 1]]`.
    starts: Vec<u32>,
    rules: Vec<Rule>,
}

/// A merge rule before [`MergeTable::new`]: left, right, rank, result.
pub type RawRule = (Sym, Sym, u32, Sym);

impl MergeTable {
    /// `raw` in any order; of several rules for one pair the one with the
    /// highest rank counts. `syms` is above every piece named. `None` if the
    /// heap can't hold the table.
    pub fn new(mut raw: Vec<RawRule>, syms: usize) -> Option<Self> {
        raw.sort_unstable();
        let mut starts = room(syms.checked_add(1)?)?;
        let mut rules: Vec<Rule> = room(raw.len())?;
        let mut last = None;
        for &(left, right, rank, out) in &raw {
            if last == Some((left, right)) {
                rules.pop();
            }
            last = Some((left, right));
            while starts.len() <= left as usize {
                starts.push(rules.len() as u32);
            }
            rules.push(Rule { right, rank, out });
        }
        while starts.len() <= syms {
            starts.push(rules.len() as u32);
        }
        Some(Self { starts, rules })
    }

    fn get(&self, left: Sym, right: Sym) -> Pair {
        let l = left as usize;
        // `NO_SYM` is past the end of `starts`.
        if l.saturating_add(1) >= self.starts.len() {
            return NO_PAIR;
        }
        let rules = &self.rules[self.starts[l] as usize..self.starts[l + 1] as usize];
        match rules.binary_search_by_key(&right, |r| r.right) {
            Ok(i) => (rules[i].rank, rules[i].out),
            Err(_) => NO_PAIR,
        }
    }

    #[cfg(test)]
    pub fn heap_bytes(&self) -> usize {
        self.starts.capacity() * 4 + self.rules.capacity() * core::mem::size_of::<Rule>()
    }
}

/// Rank and result of merging two neighbours. No rule has rank `u32::MAX`:
/// ranks count the file's rules, at most
/// [`crate::slm::tokenizer::MAX_PLAUSIBLE_MERGES`].
type Pair = (u32, Sym);
const NO_PAIR: Pair = (u32::MAX, NO_SYM);

/// A piece during merging, and what it makes with the piece after it.
#[derive(Clone, Copy)]
struct Piece {
    sym: Sym,
    /// Its bytes in the chunk are `start..end`; `end == 0` marks one that was
    /// merged into the piece before it ([`Merger::long`] only).
    start: u32,
    end: u32,
    /// Neighbours, for [`Merger::long`].
    prev: u32,
    next: u32,
    pair: Pair,
}

const NONE: u32 = u32::MAX;

/// Chunks of up to this many bytes are merged by scanning all pairs for each
/// merge, longer ones with a heap. The scan is faster on words, and its cost
/// grows with the square of the length.
const SCAN_MAX: usize = 48;

/// The merge loop's buffers, reused from chunk to chunk.
#[derive(Default)]
pub struct Merger {
    pieces: Vec<Piece>,
    heap: BinaryHeap<Reverse<(u32, u32)>>,
}

impl Merger {
    /// Merge `chunk`, whose bytes are the pieces `byte_sym` gives, and call
    /// `emit` with each final piece and the chunk's bytes it covers.
    pub fn run(
        &mut self,
        table: &MergeTable,
        byte_sym: &[Sym; 256],
        chunk: &[u8],
        emit: impl FnMut(Sym, Range<usize>),
    ) {
        self.pieces.clear();
        self.pieces.extend(chunk.iter().enumerate().map(|(i, &b)| {
            // A prompt is at most 1 MiB.
            let i = i as u32;
            Piece { sym: byte_sym[b as usize], start: i, end: i + 1, prev: i.wrapping_sub(1), next: i + 1, pair: NO_PAIR }
        }));
        for i in 1..self.pieces.len() {
            self.pieces[i - 1].pair = table.get(self.pieces[i - 1].sym, self.pieces[i].sym);
        }
        if let Some(last) = self.pieces.last_mut() {
            last.next = NONE;
        }
        if chunk.len() <= SCAN_MAX {
            self.short(table);
        } else {
            self.long(table);
        }
        let mut emit = emit;
        for p in self.pieces.iter().filter(|p| p.end != 0) {
            emit(p.sym, p.start as usize..p.end as usize);
        }
    }

    fn short(&mut self, table: &MergeTable) {
        let p = &mut self.pieces;
        loop {
            let mut best = u32::MAX;
            let mut at = 0;
            for (i, piece) in p.iter().enumerate() {
                if piece.pair.0 < best {
                    best = piece.pair.0;
                    at = i;
                }
            }
            if best == u32::MAX {
                return;
            }
            // A pair with a rank has a piece after it.
            let gone = p.remove(at + 1);
            p[at].sym = p[at].pair.1;
            p[at].end = gone.end;
            p[at].pair = p.get(at + 1).map_or(NO_PAIR, |n| table.get(p[at].sym, n.sym));
            if at > 0 {
                p[at - 1].pair = table.get(p[at - 1].sym, p[at].sym);
            }
        }
    }

    fn long(&mut self, table: &MergeTable) {
        let p = &mut self.pieces;
        self.heap.clear();
        self.heap.extend(
            p.iter().enumerate().filter(|(_, x)| x.pair.0 != u32::MAX).map(|(i, x)| Reverse((x.pair.0, i as u32))),
        );
        while let Some(Reverse((rank, at))) = self.heap.pop() {
            let i = at as usize;
            // An entry from before one of its two pieces changed.
            if p[i].end == 0 || p[i].pair.0 != rank {
                continue;
            }
            // A pair with a rank has a piece after it.
            let next = p[i].next as usize;
            let gone = p[next];
            p[next].end = 0;
            p[i].sym = p[i].pair.1;
            p[i].end = gone.end;
            p[i].next = gone.next;
            p[i].pair = NO_PAIR;
            if gone.next != NONE {
                let n = gone.next as usize;
                p[n].prev = at;
                p[i].pair = table.get(p[i].sym, p[n].sym);
                if p[i].pair.0 != u32::MAX {
                    self.heap.push(Reverse((p[i].pair.0, at)));
                }
            }
            if p[i].prev != NONE {
                let b = p[i].prev as usize;
                p[b].pair = table.get(p[b].sym, p[i].sym);
                if p[b].pair.0 != u32::MAX {
                    self.heap.push(Reverse((p[b].pair.0, p[i].prev)));
                }
            }
        }
    }
}
