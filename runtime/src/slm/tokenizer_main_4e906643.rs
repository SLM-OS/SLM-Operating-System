//! Main's BPE encoder at 4e906643 (`runtime/src/slm/tokenizer.rs`),
//! test-only: the oracle for "the same ids as main" (#1744). The method
//! bodies and the pre-tokenizer splits are verbatim, only the fields and
//! methods that decoding needs are left out. Do not edit; replace it only
//! together with the encoder it pins.

#![allow(dead_code)]

use super::*;
use alloc::collections::BTreeMap;

pub struct MainBbpe {
    oov_pieces: core::sync::atomic::AtomicU64,
    pre: PreTokenizer,
    vocab: Vec<Vec<u8>>,
    bytes_to_id: BTreeMap<Vec<u8>, u32>,
    merges: BTreeMap<(Vec<u8>, Vec<u8>), u32>,
    specials: BTreeMap<String, u32>,
    byte_table: [Option<u32>; 256],
}

impl MainBbpe {
    pub fn from_gguf(gguf: &Gguf<'_>) -> Result<Self, TokenizerError> {
        // Refuse an unknown split before building anything.
        let pre = PreTokenizer::from_gguf(gguf)?;

        // -- Vocab ---------------------------------------------------
        let tokens_meta = gguf
            .metadata("tokenizer.ggml.tokens")
            .ok_or(TokenizerError::MissingVocab)?;
        let tokens_arr = match tokens_meta {
            MetaValue::Array(a) if a.elem_type == MetaType::String => a,
            _ => return Err(TokenizerError::MissingVocab),
        };
        if tokens_arr.values.len() > MAX_PLAUSIBLE_VOCAB {
            return Err(TokenizerError::VocabTooLarge);
        }
        let mut vocab: Vec<Vec<u8>> = Vec::with_capacity(tokens_arr.values.len());
        for v in &tokens_arr.values {
            let s = match v {
                MetaValue::String(s) => s,
                _ => return Err(TokenizerError::MissingVocab),
            };
            // Per-token byte-length ceiling. Without this gate, the
            // upstream `MAX_PLAUSIBLE_STRING_LEN` of 16 MB combined
            // with `MAX_PLAUSIBLE_VOCAB = 1<<20` would let a hostile
            // metadata file demand ~16 TB of allocation. Real
            // tokens (including specials like `<|endoftext|>` at
            // 13 bytes) sit well under MAX_TOKEN_BYTES.
            if s.as_bytes().len() > MAX_TOKEN_BYTES {
                return Err(TokenizerError::VocabTooLarge);
            }
            vocab.push(s.as_bytes().to_vec());
        }

        // -- Merges --------------------------------------------------
        let merges_meta = gguf
            .metadata("tokenizer.ggml.merges")
            .ok_or(TokenizerError::MissingMerges)?;
        let merges_arr = match merges_meta {
            MetaValue::Array(a) if a.elem_type == MetaType::String => a,
            _ => return Err(TokenizerError::MissingMerges),
        };
        if merges_arr.values.len() > MAX_PLAUSIBLE_MERGES {
            return Err(TokenizerError::MergesTooLarge);
        }
        let mut merges: BTreeMap<(Vec<u8>, Vec<u8>), u32> = BTreeMap::new();
        for (rank, v) in merges_arr.values.iter().enumerate() {
            let s = match v {
                MetaValue::String(s) => s,
                _ => return Err(TokenizerError::BadMergeFormat),
            };
            // Split on the FIRST space — merge bodies may contain
            // additional space-mapped bytes (e.g. the GPT-2 byte-to-
            // unicode mapping makes `' '` round-trip as a printable
            // glyph, but some GGUF exporters keep the literal space).
            let bytes = s.as_bytes();
            let split = bytes.iter().position(|&b| b == b' ');
            let split = match split {
                Some(i) if i > 0 && i + 1 < bytes.len() => i,
                _ => return Err(TokenizerError::BadMergeFormat),
            };
            let left = bytes[..split].to_vec();
            let right = bytes[split + 1..].to_vec();
            // Cap merged-piece length here as well — merges that
            // would produce > MAX_TOKEN_BYTES bodies are discarded.
            if left.len() + right.len() > MAX_TOKEN_BYTES {
                continue;
            }
            // u32::try_from rather than `as` per "Checked arithmetic
            // at boundaries" in runtime/CLAUDE.md.
            let r = u32::try_from(rank).map_err(|_| TokenizerError::MergesTooLarge)?;
            merges.insert((left, right), r);
        }

        // -- Reverse lookup + specials + byte fallback table --------
        let mut bytes_to_id: BTreeMap<Vec<u8>, u32> = BTreeMap::new();
        let mut specials: BTreeMap<String, u32> = BTreeMap::new();
        let mut special_ids_to_bytes: BTreeMap<u32, Vec<u8>> = BTreeMap::new();
        let mut byte_table: [Option<u32>; 256] = [None; 256];

        // Token-type metadata is optional. When present, it is a
        // homogeneous `Array<I32>` (or one of the other signed/unsigned
        // widths some exporters emit) one entry per token.
        let token_types: Option<Vec<i32>> = gguf
            .metadata("tokenizer.ggml.token_type")
            .and_then(|v| match v {
                MetaValue::Array(a) => {
                    // Same DoS gate as the vocab itself: a hostile
                    // metadata file mustn't get to allocate an
                    // unbounded Vec via Vec::with_capacity. The
                    // token_type array is supposed to mirror the
                    // vocab one-for-one; reject anything larger
                    // outright.
                    if a.values.len() > MAX_PLAUSIBLE_VOCAB {
                        return None;
                    }
                    let cap = a.values.len().min(MAX_PLAUSIBLE_VOCAB);
                    let mut out = Vec::with_capacity(cap);
                    for elem in &a.values {
                        match *elem {
                            MetaValue::Int8(x) => out.push(i32::from(x)),
                            MetaValue::Int16(x) => out.push(i32::from(x)),
                            MetaValue::Int32(x) => out.push(x),
                            MetaValue::Uint8(x) => out.push(i32::from(x)),
                            MetaValue::Uint16(x) => out.push(i32::from(x)),
                            // Use try_from per runtime/CLAUDE.md
                            // "Checked arithmetic at boundaries" —
                            // a Uint32 that doesn't fit in i32 means
                            // the metadata is corrupt; reject the
                            // whole array.
                            MetaValue::Uint32(x) => match i32::try_from(x) {
                                Ok(v) => out.push(v),
                                Err(_) => return None,
                            },
                            _ => return None,
                        }
                    }
                    Some(out)
                }
                _ => None,
            });

        for (id, bytes) in vocab.iter().enumerate() {
            let id_u32 = u32::try_from(id).map_err(|_| TokenizerError::VocabTooLarge)?;
            // Reverse lookup keeps the *first* id seen for any given
            // body — duplicates would only arise from corrupted
            // metadata, but in that case we want deterministic
            // round-trip on the canonical id.
            bytes_to_id.entry(bytes.clone()).or_insert(id_u32);

            let tt = token_types.as_ref().and_then(|v| v.get(id).copied());
            let is_special = match tt {
                Some(t) => t == TOKEN_TYPE_CONTROL || t == TOKEN_TYPE_USER_DEFINED,
                None => is_specialish(bytes),
            };
            if is_special {
                if let Ok(name) = core::str::from_utf8(bytes) {
                    specials.insert(String::from(name), id_u32);
                }
                special_ids_to_bytes.insert(id_u32, bytes.clone());
                continue;
            }

            // BYTE-type fallback registration. Two on-disk forms are
            // handled:
            //
            //   (a) Single-byte body — the GGUF stores the raw byte
            //       as a one-byte UTF-8 string. Only valid for bytes
            //       0x00..=0x7F (ASCII range).
            //   (b) Hex-string body `<0xNN>` — used by Qwen2 for
            //       non-ASCII bytes 0x80..=0xFF where the UTF-8
            //       String type can't carry a raw single byte.
            let is_byte_entry = match tt {
                Some(t) => t == TOKEN_TYPE_BYTE,
                None => bytes.len() == 1,
            };
            if is_byte_entry {
                if let Some(b) = byte_for_token(bytes) {
                    let idx = b as usize;
                    if byte_table[idx].is_none() {
                        byte_table[idx] = Some(id_u32);
                    }
                }
            }
        }

        Ok(Self {
            oov_pieces: core::sync::atomic::AtomicU64::new(0),
            pre,
            vocab,
            bytes_to_id,
            merges,
            specials,
            byte_table,
        })
    }

    /// Encode text that may contain special-token names. A name that
    /// the vocab marks as control or user-defined (`<|im_start|>`,
    /// `<tool_call>`) becomes its single id; the text between them goes
    /// through [`Self::encode`]. The longest name wins at each position.
    ///
    /// This is what `slm prompt --raw` feeds the model. Use it only on
    /// text the caller rendered on purpose: [`Self::encode`] is the one
    /// that keeps user text from forging a ChatML turn boundary.
    pub fn encode_with_specials(&self, text: &str) -> Vec<u32> {
        let mut out: Vec<u32> = Vec::with_capacity(text.len() / 3);
        // First-byte filter so ordinary text skips the map walk.
        let mut first = [false; 256];
        for name in self.specials.keys() {
            if let Some(&b) = name.as_bytes().first() {
                first[b as usize] = true;
            }
        }
        let bytes = text.as_bytes();
        let mut chunk_start = 0usize;
        let mut i = 0usize;
        while i < bytes.len() {
            if first[bytes[i] as usize] && text.is_char_boundary(i) {
                let rest = &text[i..];
                let mut best: Option<(usize, u32)> = None;
                for (name, &id) in &self.specials {
                    let longer = match best {
                        Some((len, _)) => name.len() > len,
                        None => true,
                    };
                    if !name.is_empty() && longer && rest.starts_with(name.as_str()) {
                        best = Some((name.len(), id));
                    }
                }
                if let Some((len, id)) = best {
                    if chunk_start < i {
                        out.extend(self.encode(&text[chunk_start..i]));
                    }
                    out.push(id);
                    i += len;
                    chunk_start = i;
                    continue;
                }
            }
            i += 1;
        }
        if chunk_start < bytes.len() {
            out.extend(self.encode(&text[chunk_start..]));
        }
        out
    }

    /// Encode a UTF-8 string into a Vec of token ids. The GGUF's
    /// [`PreTokenizer`] splits the text; BPE merges run within each chunk.
    /// Special-token strings are tokenized as bytes — pass ChatML
    /// inputs through [`crate::slm::chat_template::encode_chat`] or
    /// [`Self::encode_with_specials`] to have specials looked up by name.
    ///
    /// Each pre-tokenized chunk's raw bytes are run through the GPT-2
    /// byte-to-unicode mapping ([`byte_to_unicode_char`]) before BPE
    /// merging because the GGUF vocab and merges are stored in that
    /// encoded form. Without this, raw bytes like `0x20` (space) would
    /// never match a vocab entry whose body is `Ġ` (UTF-8 `0xC4 0xA0`),
    /// and every chunk would degenerate to single-byte fallback tokens
    /// that the model wasn't trained on.
    pub fn encode(&self, text: &str) -> Vec<u32> {
        let mut out: Vec<u32> = Vec::with_capacity(text.len() / 3);
        let mut encoded: String = String::new();
        for chunk in pre_tokenize(text, self.pre) {
            encoded.clear();
            encoded.reserve(chunk.len() * 2);
            for &b in chunk.as_bytes() {
                encoded.push(byte_to_unicode_char(b));
            }
            // llama.cpp's `ignore_merges` (Llama 3): a chunk that is a
            // vocab entry is that token. The merges could reach a
            // different split of the same text.
            if self.pre == PreTokenizer::Llama3 {
                if let Some(&id) = self.bytes_to_id.get(encoded.as_bytes()) {
                    out.push(id);
                    continue;
                }
            }
            self.encode_piece(encoded.as_bytes(), &mut out);
        }
        out
    }

    /// Pieces encoded so far with no vocab entry of their own.
    pub fn oov_pieces(&self) -> u64 {
        self.oov_pieces.load(core::sync::atomic::Ordering::Relaxed)
    }

    fn encode_piece(&self, bytes: &[u8], out: &mut Vec<u32>) {
        if bytes.is_empty() {
            return;
        }

        // Initial pieces: one CHARACTER each. If the input isn't valid
        // UTF-8 (shouldn't happen — `encode` produces it from the
        // byte-to-unicode mapping which always yields valid UTF-8),
        // fall back to per-byte fallback for the whole piece.
        let s = match core::str::from_utf8(bytes) {
            Ok(s) => s,
            Err(_) => {
                for &b in bytes {
                    if let Some(id) = self.byte_table[b as usize] {
                        out.push(id);
                    } else if let Some(&id) = self.bytes_to_id.get(&alloc::vec![b]) {
                        out.push(id);
                    }
                }
                return;
            }
        };
        let mut pieces: Vec<Vec<u8>> = Vec::with_capacity(s.chars().count());
        for ch in s.chars() {
            let mut buf = [0u8; 4];
            let utf8 = ch.encode_utf8(&mut buf);
            pieces.push(utf8.as_bytes().to_vec());
        }

        // Repeatedly merge the lowest-rank adjacent pair. O(n²) worst
        // case but n is small (length of one pre-tokenized chunk).
        loop {
            let mut best_rank: Option<u32> = None;
            let mut best_idx: usize = 0;
            for i in 0..pieces.len().saturating_sub(1) {
                let key = (pieces[i].clone(), pieces[i + 1].clone());
                if let Some(&rank) = self.merges.get(&key) {
                    if best_rank.map_or(true, |b| rank < b) {
                        best_rank = Some(rank);
                        best_idx = i;
                    }
                }
            }
            match best_rank {
                None => break,
                Some(_) => {
                    let mut merged = Vec::with_capacity(
                        pieces[best_idx].len() + pieces[best_idx + 1].len(),
                    );
                    merged.extend_from_slice(&pieces[best_idx]);
                    merged.extend_from_slice(&pieces[best_idx + 1]);
                    if merged.len() > MAX_TOKEN_BYTES {
                        // Refuse to grow a merged piece past the cap;
                        // bail out of the merge loop and emit what we
                        // have via byte fallback.
                        break;
                    }
                    pieces[best_idx] = merged;
                    pieces.remove(best_idx + 1);
                }
            }
        }

        for piece in &pieces {
            if let Some(&id) = self.bytes_to_id.get(piece) {
                out.push(id);
                continue;
            }
            self.oov_pieces.fetch_add(1, core::sync::atomic::Ordering::Relaxed);
            // Byte fallback, one token per ORIGINAL input byte. Each
            // char of the piece is the byte-to-unicode encoding of one
            // input byte (`encode` built it that way), and a BYTE token
            // stands for the raw byte, so `\n` falls back to `<0x0A>`,
            // not to the BYTE tokens for `Ċ`'s UTF-8 (`<0xC4><0x8A>`),
            // which the model would read as different bytes. Real
            // GPT-2-style vocabs hold every encoded char as a normal
            // token, so this mostly fires on small synthetic vocabs.
            let piece_str = core::str::from_utf8(piece).unwrap_or("");
            for ch in piece_str.chars() {
                let mut buf = [0u8; 4];
                let utf8 = ch.encode_utf8(&mut buf).as_bytes();
                // A single-char normal token is the form the model was
                // trained on, so it wins over the BYTE token.
                if let Some(&id) = self.bytes_to_id.get(utf8) {
                    out.push(id);
                } else if let Some(id) = unicode_char_to_byte(ch)
                    .and_then(|b| self.byte_table[b as usize])
                {
                    out.push(id);
                }
                // Else: unrepresentable in this vocab. Drop silently;
                // Qwen2 / Llama vocabs cover all 256 bytes.
            }
        }
    }
}

// The splits, verbatim too.

/// Pre-tokenize `text` into chunks per `kind`'s split. Implemented by hand: no
/// regex crate.
pub(crate) fn pre_tokenize(text: &str, kind: PreTokenizer) -> PreTokens<'_> {
    PreTokens { text, pos: 0, kind }
}

/// Iterator returned by [`pre_tokenize`].
pub(crate) struct PreTokens<'a> {
    text: &'a str,
    pos: usize,
    kind: PreTokenizer,
}

impl<'a> Iterator for PreTokens<'a> {
    type Item = &'a str;

    fn next(&mut self) -> Option<Self::Item> {
        if self.pos >= self.text.len() {
            return None;
        }
        let rest = &self.text[self.pos..];
        let len = match self.kind {
            PreTokenizer::Llama3 => next_chunk_llama3_family(rest, 3)?,
            PreTokenizer::Qwen2 => next_chunk_llama3_family(rest, 1)?,
            PreTokenizer::Smollm => next_chunk_smollm(rest)?,
        };
        let start = self.pos;
        self.pos += len;
        Some(&self.text[start..self.pos])
    }
}

/// Membership in a sorted table of inclusive ranges.
fn in_ranges(c: char, table: &[(u32, u32)]) -> bool {
    let c = c as u32;
    table
        .binary_search_by(|&(lo, hi)| {
            if c < lo {
                core::cmp::Ordering::Greater
            } else if c > hi {
                core::cmp::Ordering::Less
            } else {
                core::cmp::Ordering::Equal
            }
        })
        .is_ok()
}

/// `\p{L}`. Not `char::is_alphabetic`, which also accepts marks and so would
/// keep a Devanagari virama inside a letter run.
fn is_letter(c: char) -> bool {
    in_ranges(c, LETTER_RANGES)
}

/// `\p{N}`, from the same data as [`is_letter`].
fn is_number(c: char) -> bool {
    in_ranges(c, NUMBER_RANGES)
}

/// `[^\s\p{L}\p{N}]`.
fn is_other(c: char) -> bool {
    !c.is_whitespace() && !is_letter(c) && !is_number(c)
}

/// Byte length of the next chunk of `rest` under the Llama 3 / Qwen2 split,
/// `None` when it is empty. `max_digits` is 3 for Llama 3, 1 for Qwen2:
///
/// ```text
/// (?i:'s|'t|'re|'ve|'m|'ll|'d)|[^\r\n\p{L}\p{N}]?\p{L}+|\p{N}{1,3}| ?[^\s\p{L}\p{N}]+[\r\n]*|\s*[\r\n]+|\s+(?!\S)|\s+
/// ```
///
/// (Qwen2's has `\p{N}` for `\p{N}{1,3}`.) Port of llama.cpp's
/// `unicode_regex_split_custom_llama3` and `_qwen2`, which differ only
/// there. The goldens in `scripts/fixtures/slm/` and the corpus
/// `tokenizer_corpus.tsv` come from llama.cpp. The alternatives run in order,
/// and each `at` below is a char boundary because it only moves by whole
/// chars.
fn next_chunk_llama3_family(rest: &str, max_digits: usize) -> Option<usize> {
    let at = |pos: usize| rest[pos..].chars().next();
    let c0 = at(0)?;
    let p1 = c0.len_utf8();
    let c1 = at(p1);

    // (?i:'s|'t|'re|'ve|'m|'ll|'d). ASCII lowercasing is enough:
    // slm-gen-unicode-tables.py checks no other char lowercases to these.
    if c0 == '\'' {
        if let Some(next) = c1 {
            let n1 = next.to_ascii_lowercase();
            if matches!(n1, 's' | 't' | 'm' | 'd') {
                return Some(p1 + 1);
            }
            if let Some(n2) = at(p1 + next.len_utf8()) {
                let n2 = n2.to_ascii_lowercase();
                if matches!((n1, n2), ('r', 'e') | ('v', 'e') | ('l', 'l')) {
                    return Some(p1 + 2);
                }
            }
        }
    }

    // [^\r\n\p{L}\p{N}]?\p{L}+. Taken as "any char, then letters" when either
    // of the first two chars is a letter, so one leading space or symbol joins.
    if c0 != '\r' && c0 != '\n' && !is_number(c0) && (is_letter(c0) || c1.is_some_and(is_letter)) {
        let mut pos = p1;
        while let Some(c) = at(pos).filter(|&c| is_letter(c)) {
            pos += c.len_utf8();
        }
        return Some(pos);
    }

    // \p{N}{1,max_digits}: a longer run goes out in chunks of max_digits from
    // the left.
    if is_number(c0) {
        let mut pos = 0;
        let mut n = 0;
        while let Some(c) = at(pos).filter(|&c| is_number(c)) {
            pos += c.len_utf8();
            n += 1;
            if n == max_digits {
                break;
            }
        }
        return Some(pos);
    }

    // <space>?[^\s\p{L}\p{N}]+[\r\n]*. A lone final space comes through here
    // too, as itself.
    let body = if c0 == ' ' { p1 } else { 0 };
    if at(body).map_or(true, is_other) {
        let mut pos = body;
        while let Some(c) = at(pos).filter(|&c| is_other(c)) {
            pos += c.len_utf8();
        }
        while let Some(c) = at(pos).filter(|&c| c == '\r' || c == '\n') {
            pos += c.len_utf8();
        }
        return Some(pos);
    }

    // What is left starts with whitespace, so measure the run.
    let mut count = 0usize;
    let mut run_end = 0usize;
    let mut before_last = 0usize;
    let mut after_newline = 0usize;
    for (i, c) in rest.char_indices() {
        if !c.is_whitespace() {
            break;
        }
        count += 1;
        before_last = i;
        run_end = i + c.len_utf8();
        if c == '\r' || c == '\n' {
            after_newline = run_end;
        }
    }
    // \s*[\r\n]+
    if after_newline > 0 {
        return Some(after_newline);
    }
    // \s+(?!\S): the last space stays for the chunk after it.
    if count > 1 && run_end < rest.len() {
        return Some(before_last);
    }
    // \s+
    Some(run_end.max(p1))
}

/// Byte length of the next SmolLM2 chunk of `rest`, `None` when it is empty.
/// llama.cpp runs two regexes in turn: `\p{N}` cuts every digit out as a chunk
/// of its own, then GPT-2's split runs on each stretch between digits, which
/// it cannot see past.
fn next_chunk_smollm(rest: &str) -> Option<usize> {
    let c0 = rest.chars().next()?;
    if is_number(c0) {
        return Some(c0.len_utf8());
    }
    let segment_end = rest.char_indices().find(|&(_, c)| is_number(c)).map_or(rest.len(), |(i, _)| i);
    next_chunk_gpt2(&rest[..segment_end])
}

/// Byte length of the next GPT-2 chunk of `rest`, `None` when it is empty:
///
/// ```text
/// 's|'t|'re|'ve|'m|'ll|'d| ?\p{L}+| ?\p{N}+| ?[^\s\p{L}\p{N}]+|\s+(?!\S)|\s+
/// ```
///
/// Port of llama.cpp's `unicode_regex_split_custom_gpt2`. Contractions are
/// case-sensitive here, unlike Llama 3's.
fn next_chunk_gpt2(rest: &str) -> Option<usize> {
    let at = |pos: usize| rest[pos..].chars().next();
    let c0 = at(0)?;
    let p1 = c0.len_utf8();
    let c1 = at(p1);

    // 's|'t|'re|'ve|'m|'ll|'d
    if c0 == '\'' {
        if let Some(next) = c1 {
            if matches!(next, 's' | 't' | 'm' | 'd') {
                return Some(p1 + 1);
            }
            if let Some(n2) = at(p1 + next.len_utf8()) {
                if matches!((next, n2), ('r', 'e') | ('v', 'e') | ('l', 'l')) {
                    return Some(p1 + 2);
                }
            }
        }
    }

    // <space>?\p{L}+ | <space>?\p{N}+ | <space>?[^\s\p{L}\p{N}]+: the class of
    // the char after an optional space picks the run. A lone final space
    // falls through to the whitespace rules.
    let body = if c0 == ' ' { p1 } else { 0 };
    let class: Option<fn(char) -> bool> = match at(body) {
        Some(c) if is_letter(c) => Some(is_letter),
        Some(c) if is_number(c) => Some(is_number),
        Some(c) if is_other(c) => Some(is_other),
        _ => None,
    };
    if let Some(class) = class {
        let mut pos = body;
        while let Some(c) = at(pos).filter(|&c| class(c)) {
            pos += c.len_utf8();
        }
        return Some(pos);
    }

    // Whitespace run.
    let mut count = 0usize;
    let mut run_end = 0usize;
    let mut before_last = 0usize;
    for (i, c) in rest.char_indices() {
        if !c.is_whitespace() {
            break;
        }
        count += 1;
        before_last = i;
        run_end = i + c.len_utf8();
    }
    // \s+(?!\S): the last space stays for the chunk after it.
    if count > 1 && run_end < rest.len() {
        return Some(before_last);
    }
    // \s+
    Some(run_end.max(p1))
}
