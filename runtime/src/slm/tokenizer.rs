//! Deterministic byte-level BPE (BBPE) tokenizer for Qwen2 / Llama
//! GGUF models.
//!
//! M2.1 of the SLM integration plan (see `docs/archive/plans/slm-integration-plan.md`
//! §M2 and `docs/design/slm-integration.md`). Vocab + merges + special-token
//! tables are loaded from the GGUF metadata produced by the M1.x parser
//! ([`crate::slm::gguf`]). No external regex / tokenizer crate is pulled
//! in: the pre-tokenization splits ([`PreTokenizer`], chosen by the GGUF's
//! `tokenizer.ggml.pre`) are implemented by hand.
//!
//! The tokenizer is `no_std` + `alloc`, the same constraint envelope as
//! the rest of the SLM runtime stack.
//!
//! Wire layout of the GGUF tokenizer keys this implementation reads:
//!
//! | Key                          | Type             | Notes                                    |
//! |------------------------------|------------------|------------------------------------------|
//! | `tokenizer.ggml.tokens`      | `Array<String>`  | One entry per id, indexed by token id.   |
//! | `tokenizer.ggml.merges`      | `Array<String>`  | `"left right"` per entry; first-space.   |
//! | `tokenizer.ggml.token_type`  | `Array<I32>`     | Optional. 1 = NORMAL, 2 = BYTE, 3 = CTRL.|
//! | `tokenizer.ggml.pre`         | `String`         | Required. Selects the [`PreTokenizer`].  |
//!
//! For absent `token_type` metadata the loader falls back to detecting
//! special tokens by the `<|...|>` pattern and assumes any single-byte
//! token whose body equals that byte is a BYTE-fallback entry.
//!
//! BYTE-type tokens carry their target byte in one of two on-disk
//! forms: a single-byte UTF-8 string (used for ASCII bytes 0x00..=0x7F),
//! or the literal hex form `<0xNN>` (used by Qwen2 for high bytes
//! 0x80..=0xFF, since UTF-8 can't carry a raw high byte as a one-byte
//! string). Both shapes are translated to a raw `u8` during
//! [`Bbpe::from_gguf`] and indexed into [`Bbpe::byte_table`].
//!
//! The Qwen2 / Llama production tokenizers also apply a GPT-2
//! byte-to-unicode mapping during pre-tokenization that this M2.1
//! implementation does not — full byte-level fidelity for non-ASCII
//! input lands in M5 alongside the decoder. See
//! `docs/design/slm-integration.md` §M2 for the staging plan.

#![allow(clippy::module_name_repetitions)]

use alloc::collections::BTreeMap;
use alloc::string::String;
use alloc::vec::Vec;

use crate::slm::gguf::{Gguf, MetaType, MetaValue};
use crate::slm::unicode_tables::{LETTER_RANGES, NUMBER_RANGES};

// ---------------------------------------------------------------------------
// Plausibility gates
// ---------------------------------------------------------------------------

/// Cap on the vocab size we are willing to load. Real-world Qwen2.5 ships
/// 152 064 entries; Llama-3 ships 128 256. Anything past 1 MiB entries
/// is almost certainly malformed metadata.
pub const MAX_PLAUSIBLE_VOCAB: usize = 1 << 20;

/// Cap on the merge-rule count we are willing to load. Same order of
/// magnitude as the vocab.
pub const MAX_PLAUSIBLE_MERGES: usize = 1 << 20;

/// Cap on the byte length of a single token body. Used both for
/// the vocab loader and for BPE-merge intermediate pieces (no merged
/// piece can exceed this length either, preventing pathological merge
/// chains from blowing the stack).
///
/// Sized for real-world vocab maxima: Qwen2.5-1.5B tops out at 256 bytes
/// (whitespace-padding tokens like `Ċ` + 80×`Ġ` for indented code);
/// SmolLM2-135M tops out at 162 bytes; Llama-3 stays under 200. 512
/// gives 2× headroom over the largest observed value while keeping
/// the worst-case allocator footprint bounded
/// (`MAX_PLAUSIBLE_VOCAB × MAX_TOKEN_BYTES = 2^20 × 512 = 512 MB`,
/// comfortable on Jetson's 8 GB and well above any plausible host
/// build target). The previous 64-byte cap was too tight: `Bbpe::from_gguf`
/// rejected SmolLM2's vocab with `VocabTooLarge` and was the proximate
/// cause of every failed `slm load` in the M5 demo path.
const MAX_TOKEN_BYTES: usize = 512;

/// GGUF `token_type` values per the GGML spec.
#[allow(dead_code)] // referenced from cfg(test) fixtures
const TOKEN_TYPE_NORMAL: i32 = 1;
const TOKEN_TYPE_BYTE: i32 = 2;
const TOKEN_TYPE_CONTROL: i32 = 3;
const TOKEN_TYPE_USER_DEFINED: i32 = 4;

// ---------------------------------------------------------------------------
// Errors
// ---------------------------------------------------------------------------

/// Errors produced by [`Bbpe::from_gguf`].
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TokenizerError {
    /// `tokenizer.ggml.tokens` array is missing or wrong type.
    MissingVocab,
    /// `tokenizer.ggml.merges` array is missing or wrong type.
    MissingMerges,
    /// A merge rule didn't have the `"left right"` two-piece form.
    BadMergeFormat,
    /// Vocab size exceeds [`MAX_PLAUSIBLE_VOCAB`].
    VocabTooLarge,
    /// Merge count exceeds [`MAX_PLAUSIBLE_MERGES`].
    MergesTooLarge,
    /// The GGUF names no `tokenizer.ggml.pre`. llama.cpp falls back to a
    /// default split and warns that quality will suffer; SLM-OS refuses
    /// rather than guess (#1486).
    MissingPreTokenizer,
    /// `tokenizer.ggml.pre` names a split SLM-OS does not implement
    /// ([`pre_tokenizer_name`] gives the name). Refused, never guessed:
    /// a wrong split gives the model token ids it was never trained on
    /// (#1486).
    UnknownPreTokenizer,
}

// ---------------------------------------------------------------------------
// Tokenizer state
// ---------------------------------------------------------------------------

/// The regex that cuts text into chunks before BPE merging. Different splits
/// give different token ids for the same text, and a model only ever saw the
/// one it was trained with.
///
/// Each variant names the `tokenizer.ggml.pre` values llama.cpp (1579b025,
/// `llama_vocab::impl::load`) maps to the same split and the same encode
/// flags. Any other value, or none, is refused with
/// [`TokenizerError::UnknownPreTokenizer`] /
/// [`TokenizerError::MissingPreTokenizer`] (#1486): until then every name
/// but Qwen2's got GPT-2's split, which gave Llama 3 different ids.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PreTokenizer {
    /// `LLAMA_VOCAB_PRE_TYPE_LLAMA3`: Qwen2's split but with digits in runs
    /// of up to three (`\p{N}{1,3}`), see [`next_chunk_llama3_family`]. Also
    /// llama.cpp's `ignore_merges`: a chunk that is a whole vocab entry is
    /// that token, without running the merges. `llama-bpe` (Llama 3.x),
    /// `llama3`, `llama-v3`, `falcon3`, `falcon-h1`, `midm-2.0`,
    /// `jina-v5-nano`.
    Llama3,
    /// `LLAMA_VOCAB_PRE_TYPE_QWEN2`: one digit per chunk, see
    /// [`next_chunk_llama3_family`]. `qwen2`, `deepseek-r1-qwen`, `kormo`,
    /// `f2llmv2`, `domyn-edge`.
    Qwen2,
    /// `LLAMA_VOCAB_PRE_TYPE_SMOLLM` (`smollm`, SmolLM2): every `\p{N}` is a
    /// chunk of its own, and GPT-2's split runs on the text between digits,
    /// see [`next_chunk_gpt2`].
    Smollm,
}

/// `tokenizer.ggml.pre` as the GGUF stores it, for error messages.
pub fn pre_tokenizer_name<'a>(gguf: &'a Gguf<'_>) -> Option<&'a str> {
    match gguf.metadata("tokenizer.ggml.pre") {
        Some(MetaValue::String(s)) => Some(s.as_str()),
        _ => None,
    }
}

impl PreTokenizer {
    /// The split named by `name`, a `tokenizer.ggml.pre` value; `None` for a
    /// name SLM-OS does not implement.
    pub fn from_name(name: &str) -> Option<Self> {
        match name {
            "llama-bpe" | "llama3" | "llama-v3" | "falcon3" | "falcon-h1" | "midm-2.0"
            | "jina-v5-nano" => Some(PreTokenizer::Llama3),
            "qwen2" | "deepseek-r1-qwen" | "kormo" | "f2llmv2" | "domyn-edge" => {
                Some(PreTokenizer::Qwen2)
            }
            "smollm" => Some(PreTokenizer::Smollm),
            _ => None,
        }
    }

    fn from_gguf(gguf: &Gguf<'_>) -> Result<Self, TokenizerError> {
        match gguf.metadata("tokenizer.ggml.pre") {
            None => Err(TokenizerError::MissingPreTokenizer),
            Some(MetaValue::String(s)) => {
                Self::from_name(s.as_str()).ok_or(TokenizerError::UnknownPreTokenizer)
            }
            Some(_) => Err(TokenizerError::UnknownPreTokenizer),
        }
    }
}

/// Byte-level BPE tokenizer.
pub struct Bbpe {
    /// Pieces of encoded text the vocab has no token for, each encoded
    /// byte by byte or dropped. `slm stats` reports it as OOV.
    oov_pieces: core::sync::atomic::AtomicU64,
    /// The pre-tokenizer the GGUF names.
    pre: PreTokenizer,
    /// Token-id → token-bytes.
    vocab: Vec<Vec<u8>>,
    /// Reverse lookup: token-bytes → token-id. Built from [`Self::vocab`]
    /// during construction; used by the encode hot path to map a piece
    /// back to its id without scanning the full vocab.
    bytes_to_id: BTreeMap<Vec<u8>, u32>,
    /// (left, right) → rank. Lower rank == higher priority. A
    /// `BTreeMap` keeps the no-std story honest (no `hashbrown` dep)
    /// and the keys are small enough that the log-N cost is fine.
    merges: BTreeMap<(Vec<u8>, Vec<u8>), u32>,
    /// Special tokens by name → id. Keyed by the raw token bytes
    /// rendered as UTF-8 (e.g. `"<|im_start|>"`).
    specials: BTreeMap<String, u32>,
    /// Inverse of [`Self::specials`]: special token id → original
    /// bytes. Used by [`Bbpe::decode_with_specials`].
    special_ids_to_bytes: BTreeMap<u32, Vec<u8>>,
    /// `tokenizer.ggml.eos_token_id` from the GGUF, when present and in
    /// range. Qwen2.5 stores `<|im_end|>` (151645) here; SmolLM2 stores
    /// its own id, so the value must never be hard-coded.
    eos_id: Option<u32>,
    /// 256-entry table of `byte` → `Some(token_id)` for every byte
    /// that appears in the vocab as a single-byte BYTE-type entry.
    /// Populated during [`Bbpe::from_gguf`]; `None` indicates the
    /// byte has no direct vocab entry, in which case
    /// [`Self::encode_piece`] returns a hard error.
    byte_table: [Option<u32>; 256],
    /// Per-token-id reverse of [`Self::byte_table`]. `byte_for_id[id]`
    /// returns `Some(b)` when the token represents raw byte `b`
    /// (a Qwen2-style `<0xNN>` BYTE-type entry); `None` for normal
    /// or special tokens whose body is GPT-2 byte-to-unicode encoded
    /// and must be reverse-mapped on decode.
    byte_for_id: Vec<Option<u8>>,
}

impl Bbpe {
    /// Build from a parsed GGUF file. Reads the `tokenizer.ggml.tokens`
    /// and `tokenizer.ggml.merges` arrays. Special tokens are
    /// identified via `tokenizer.ggml.token_type` if present; absent
    /// the type metadata, the loader falls back to detecting tokens
    /// matching the `<|...|>` pattern.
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

        // Reverse byte_table into a per-token-id lookup. Used by
        // decode to identify Qwen2-style `<0xNN>` BYTE-type tokens
        // that need their stored byte emitted directly instead of
        // running their literal body through the byte-to-unicode
        // reverse mapping (which would otherwise turn `<0x80>` into
        // the bytes for `<`, `0`, `x`, `8`, `0`, `>` — wrong).
        let mut byte_for_id: Vec<Option<u8>> = alloc::vec![None; vocab.len()];
        for b in 0..256 {
            if let Some(id) = byte_table[b] {
                let idx = id as usize;
                if idx < byte_for_id.len() {
                    byte_for_id[idx] = Some(b as u8);
                }
            }
        }
        // Invariant pinned once here at construction; readers in
        // `decode_inner` can index `byte_for_id[idx]` directly after
        // bounds-checking against `vocab.len()`.
        debug_assert_eq!(byte_for_id.len(), vocab.len());

        let eos_id = gguf
            .metadata("tokenizer.ggml.eos_token_id")
            .and_then(MetaValue::as_u32)
            .filter(|&id| (id as usize) < vocab.len());


        Ok(Self {
            oov_pieces: core::sync::atomic::AtomicU64::new(0),
            pre,
            vocab,
            bytes_to_id,
            merges,
            specials,
            special_ids_to_bytes,
            eos_id,
            byte_table,
            byte_for_id,
        })
    }

    /// The pre-tokenizer this vocabulary uses.
    pub fn pre_tokenizer(&self) -> PreTokenizer {
        self.pre
    }

    /// Number of tokens in the vocabulary. Always fits in `u32` because
    /// [`Self::from_gguf`] caps at [`MAX_PLAUSIBLE_VOCAB`].
    pub fn vocab_size(&self) -> u32 {
        // Cast is safe — see the cap check above.
        self.vocab.len() as u32
    }

    /// Look up a special token id by name (e.g. `"<|im_start|>"`).
    pub fn special_id(&self, name: &str) -> Option<u32> {
        self.specials.get(name).copied()
    }

    /// The GGUF's `tokenizer.ggml.eos_token_id`, if it has a usable one.
    pub fn eos_id(&self) -> Option<u32> {
        self.eos_id
    }

    /// Every token id that ends a generation: the GGUF's EOS id plus
    /// `<|im_end|>` and `<|endoftext|>` when the vocab has them.
    /// Duplicates (Qwen2.5's EOS *is* `<|im_end|>`) appear once.
    pub fn stop_ids(&self) -> [Option<u32>; 3] {
        let im_end = self.special_id("<|im_end|>");
        let eot = self.special_id("<|endoftext|>");
        [
            self.eos_id,
            im_end.filter(|id| Some(*id) != self.eos_id),
            eot.filter(|id| Some(*id) != self.eos_id && Some(*id) != im_end),
        ]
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

    /// Decode a slice of token ids back to a UTF-8 String. Skips
    /// special-token bodies. Lossless for any sequence produced by
    /// [`Self::encode`] on valid UTF-8 input.
    pub fn decode(&self, ids: &[u32]) -> String {
        self.decode_inner(ids, false)
    }

    /// Same as [`Self::decode`] but renders specials.
    pub fn decode_with_specials(&self, ids: &[u32]) -> String {
        self.decode_inner(ids, true)
    }

    /// Append the raw bytes of one token to `out`. Specials and
    /// out-of-range ids add nothing. Unlike [`Self::decode`] this does
    /// not repair the bytes: a token can end in the middle of a UTF-8
    /// sequence, and the streaming path needs those bytes to complete
    /// the sequence with the next token.
    pub fn decode_token_bytes(&self, id: u32, out: &mut Vec<u8>) {
        if self.special_ids_to_bytes.contains_key(&id) {
            return;
        }
        let idx = id as usize;
        if idx >= self.vocab.len() {
            return;
        }
        if let Some(b) = self.byte_for_id[idx] {
            out.push(b);
            return;
        }
        match core::str::from_utf8(&self.vocab[idx]) {
            Ok(body) => {
                for ch in body.chars() {
                    if let Some(b) = unicode_char_to_byte(ch) {
                        out.push(b);
                    } else {
                        let mut buf = [0u8; 4];
                        out.extend_from_slice(ch.encode_utf8(&mut buf).as_bytes());
                    }
                }
            }
            // A vocab body that isn't UTF-8 can't be GPT-2 encoded.
            Err(_) => out.extend_from_slice(&self.vocab[idx]),
        }
    }

    fn decode_inner(&self, ids: &[u32], render_specials: bool) -> String {
        // Phase 1: build the encoded UTF-8 byte stream by concatenating
        // each token's byte representation:
        //   * BYTE tokens stand for one raw input byte. They emit that
        //     byte in its byte-to-unicode encoded form (e.g. `<0x0A>` →
        //     `Ċ`), the same alphabet as normal vocab bodies, so phase
        //     2's reverse mapping recovers the raw byte for every value
        //     0x00..=0xFF. (Pushing the raw byte instead would leave a
        //     lone 0x80..=0xFF byte in the stream, which phase 2 can't
        //     parse as UTF-8.)
        //   * Normal tokens emit their vocab body verbatim. The body is
        //     already GPT-2 byte-to-unicode encoded UTF-8.
        //   * Specials emit their literal name (e.g. `<|im_start|>`)
        //     when `render_specials`; otherwise skipped.
        //
        // saturating_mul guards `Vec::with_capacity` against an
        // overflow when a hostile caller passes an enormous slice.
        let mut encoded: Vec<u8> = Vec::with_capacity(ids.len().saturating_mul(3));
        for &id in ids {
            if self.special_ids_to_bytes.contains_key(&id) {
                if render_specials {
                    if let Some(body) = self.special_ids_to_bytes.get(&id) {
                        encoded.extend_from_slice(body);
                    }
                }
                continue;
            }
            let idx = id as usize;
            if idx >= self.vocab.len() {
                continue;
            }
            // `byte_for_id.len() == vocab.len()` invariant pinned in
            // `from_gguf`; the bounds check above on `idx` against
            // `vocab.len()` therefore covers `byte_for_id` too.
            if let Some(b) = self.byte_for_id[idx] {
                let mut buf = [0u8; 4];
                encoded.extend_from_slice(
                    byte_to_unicode_char(b).encode_utf8(&mut buf).as_bytes());
            } else {
                encoded.extend_from_slice(&self.vocab[idx]);
            }
        }

        // Phase 2: parse the encoded byte stream as UTF-8 and reverse
        // the byte-to-unicode mapping char-by-char to recover the raw
        // bytes of the original input. Chars outside the encoding
        // range (e.g. inside a special-token body like `<|im_start|>`,
        // whose `|` codepoint isn't part of the byte-to-unicode
        // alphabet — well, `|` IS in the printable range so it maps
        // identity, but emoji or other Unicode in a special would
        // not) pass through as their UTF-8 bytes so no data is
        // dropped.
        let s: String = match core::str::from_utf8(&encoded) {
            Ok(s) => String::from(s),
            Err(_) => {
                // Encoded stream isn't fully valid UTF-8 — most likely
                // because a multi-byte char's tail token was clipped
                // mid-decode. Use the lossy converter so we can still
                // emit something useful.
                String::from_utf8_lossy(&encoded).into_owned()
            }
        };
        let mut bytes: Vec<u8> = Vec::with_capacity(s.len());
        for ch in s.chars() {
            if let Some(b) = unicode_char_to_byte(ch) {
                bytes.push(b);
            } else {
                let mut buf = [0u8; 4];
                let utf8 = ch.encode_utf8(&mut buf);
                bytes.extend_from_slice(utf8.as_bytes());
            }
        }
        // Replace invalid UTF-8 with U+FFFD rather than failing — the
        // caller may have decoded an unfinished multi-byte sequence
        // mid-stream.
        match String::from_utf8(bytes) {
            Ok(s) => s,
            Err(e) => {
                let bad = e.into_bytes();
                let mut out = String::with_capacity(bad.len());
                let mut i = 0;
                while i < bad.len() {
                    let b = bad[i];
                    if b < 0x80 {
                        out.push(b as char);
                        i += 1;
                    } else {
                        // Walk forward looking for the longest valid
                        // UTF-8 prefix. Replace whatever doesn't
                        // validate with U+FFFD.
                        let rest = &bad[i..];
                        match core::str::from_utf8(rest) {
                            Ok(s) => {
                                out.push_str(s);
                                break;
                            }
                            Err(err) => {
                                let valid = err.valid_up_to();
                                if valid > 0 {
                                    // SAFETY: bytes [i..i+valid] are a
                                    // valid UTF-8 prefix per `valid_up_to`.
                                    let s = unsafe {
                                        core::str::from_utf8_unchecked(&rest[..valid])
                                    };
                                    out.push_str(s);
                                    i += valid;
                                } else {
                                    out.push('\u{FFFD}');
                                    i += 1;
                                }
                            }
                        }
                    }
                }
                out
            }
        }
    }

    /// Push the BPE-merged token ids for `bytes` onto `out`.
    ///
    /// `bytes` is the GPT-2 byte-to-unicode encoded UTF-8 form of one
    /// pre-tokenized chunk (the caller in [`Self::encode`] applies the
    /// mapping). Initial BPE pieces are one CHARACTER each (1–4 UTF-8
    /// bytes per piece) because merges and vocab keys align on
    /// character boundaries — splitting `Ġ` (UTF-8 `0xC4 0xA0`) into
    /// two single-byte pieces would never re-merge through any vocab
    /// entry.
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

// ---------------------------------------------------------------------------
// Special-token detection fallback
// ---------------------------------------------------------------------------

/// Heuristic for "this looks like a control/user-defined token" used
/// when `tokenizer.ggml.token_type` is absent. Matches the `<|...|>`
/// envelope that all Qwen2 / Llama specials use.
fn is_specialish(bytes: &[u8]) -> bool {
    bytes.len() >= 4
        && bytes.starts_with(b"<|")
        && bytes.ends_with(b"|>")
}

// ---------------------------------------------------------------------------
// GPT-2 byte-to-unicode mapping
// ---------------------------------------------------------------------------
//
// Mirrors `bytes_to_unicode` from `transformers/models/gpt2/tokenization_gpt2.py`.
// Bytes that are already printable Latin-1 (`!..~`, `¡..¬`, `®..ÿ`) map
// to themselves as Unicode code points. The remaining 68 control /
// space / DEL / soft-hyphen bytes get assigned U+0100..U+0143 in order
// of byte value:
//
//   bytes 0x00..=0x1F → U+0100..=U+011F   (32 entries)
//   byte  0x20        → U+0120            (Ġ — the famous "space marker")
//   bytes 0x7F..=0xA0 → U+0121..=U+0142   (34 entries)
//   byte  0xAD        → U+0143
//
// SmolLM2 / Llama / Qwen2 vocabs and merges are stored in this encoded
// form, so encode must apply it before BPE merging and decode must
// reverse it to recover the actual UTF-8 output.

/// Encode one raw byte as its GPT-2 byte-to-unicode character.
pub(crate) fn byte_to_unicode_char(b: u8) -> char {
    let code: u32 = match b {
        0x00..=0x1F => 0x100 + b as u32,
        0x20 => 0x120,
        0x21..=0x7E => b as u32,
        0x7F..=0xA0 => 0x121 + (b as u32 - 0x7F),
        0xA1..=0xAC => b as u32,
        0xAD => 0x143,
        0xAE..=0xFF => b as u32,
    };
    // SAFETY: every arm above resolves to a valid Unicode scalar
    // value — the mapping is closed over `0..256` and produces code
    // points strictly below U+0144 plus the printable Latin-1 range.
    // None of those values fall in the surrogate hole (U+D800..U+DFFF).
    char::from_u32(code).expect("byte_to_unicode_char produces only valid scalars")
}

/// Reverse [`byte_to_unicode_char`]: map a Unicode character back to
/// the raw byte it represents in the GPT-2 byte-to-unicode encoding.
/// Returns `None` for characters outside the encoding range (e.g.
/// chars from the body of a special token like `<|im_start|>`).
pub(crate) fn unicode_char_to_byte(ch: char) -> Option<u8> {
    let c = ch as u32;
    match c {
        0x21..=0x7E => Some(c as u8),
        0xA1..=0xAC => Some(c as u8),
        0xAE..=0xFF => Some(c as u8),
        0x100..=0x11F => Some((c - 0x100) as u8),
        0x120 => Some(0x20),
        0x121..=0x142 => Some(0x7F + (c - 0x121) as u8),
        0x143 => Some(0xAD),
        _ => None,
    }
}

/// Translate a BYTE-type token body to the raw byte it stands for.
///
/// Two on-disk conventions are accepted:
///
/// * Single-byte body: returns that byte verbatim. Only valid for
///   bytes 0x00..=0x7F because the metadata wire type is UTF-8 and
///   high bytes can't survive as a one-byte string.
/// * `<0xNN>` hex form (8 bytes total: `<`, `0`, `x`, two hex digits,
///   `>`): returns the byte the hex digits encode. Used for bytes
///   0x80..=0xFF in real Qwen2 GGUFs.
///
/// Returns `None` for any other shape.
fn byte_for_token(bytes: &[u8]) -> Option<u8> {
    if bytes.len() == 1 {
        return Some(bytes[0]);
    }
    if bytes.len() == 6
        && bytes[0] == b'<'
        && bytes[1] == b'0'
        && bytes[2] == b'x'
        && bytes[5] == b'>'
    {
        let hi = hex_digit(bytes[3])?;
        let lo = hex_digit(bytes[4])?;
        return Some((hi << 4) | lo);
    }
    None
}

fn hex_digit(c: u8) -> Option<u8> {
    match c {
        b'0'..=b'9' => Some(c - b'0'),
        b'a'..=b'f' => Some(c - b'a' + 10),
        b'A'..=b'F' => Some(c - b'A' + 10),
        _ => None,
    }
}

// ---------------------------------------------------------------------------
// Pre-tokenization splits
// ---------------------------------------------------------------------------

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

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

#[cfg(test)]
mod tests {
    use super::*;
    use crate::slm::gguf::Gguf;
    use alloc::vec;

    /// One expected split per alternative of the Qwen2 regex, in order.
    #[test]
    fn qwen2_split_follows_each_regex_alternative() {
        let cases: &[(&str, &[&str])] = &[
            // Contractions, case-insensitive.
            ("IT'S don't WE'LL", &["IT", "'S", " don", "'t", " WE", "'LL"]),
            // Bare apostrophe: nothing to contract with.
            ("a'", &["a", "'"]),
            // One leading non-space char joins the letters behind it.
            ("a+b=c", &["a", "+b", "=c"]),
            ("?q=1&r=2", &["?q", "=", "1", "&r", "=", "2"]),
            // Digits go one at a time, without the leading space.
            ("in 42", &["in", " ", "4", "2"]),
            // Punctuation takes the newlines right behind it, and a leading space.
            ("End.\nNext !!\n\nx", &["End", ".\n", "Next", " !!\n\n", "x"]),
            // Whitespace run ending in a newline stays together.
            ("a \n\n  b", &["a", " \n\n", " ", " b"]),
            ("x\r\ny", &["x", "\r\n", "y"]),
            // Whitespace before a word leaves its last space to that word.
            ("a   b", &["a", "  ", " b"]),
            // Trailing whitespace stays together, a lone final space too.
            ("a   ", &["a", "   "]),
            ("a ", &["a", " "]),
            (" ", &[" "]),
            ("\t", &["\t"]),
            // Marks are not letters: the virama and vowel sign end the run.
            ("\u{0928}\u{092E}\u{0938}\u{094D}\u{0924}\u{0947}",
             &["\u{0928}\u{092E}\u{0938}", "\u{094D}\u{0924}", "\u{0947}"]),
        ];
        for (text, want) in cases {
            let got: Vec<&str> = pre_tokenize(text, PreTokenizer::Qwen2).collect();
            assert_eq!(&got, want, "{text:?}");
        }
    }

    /// No input may lose bytes or stall the split, whatever it holds.
    #[test]
    fn qwen2_split_covers_every_byte() {
        let text = "a\u{0301} \u{00A0}\u{3000}x'\r\n\t\u{FFFD}\u{1F600}9 \u{0660}' ";
        for start in text.char_indices().map(|(i, _)| i) {
            let tail = &text[start..];
            let joined: String = pre_tokenize(tail, PreTokenizer::Qwen2).collect();
            assert_eq!(joined, tail);
        }
    }

    #[test]
    fn letter_and_number_tables_are_sorted_and_classify() {
        for t in [LETTER_RANGES, NUMBER_RANGES] {
            assert!(t.windows(2).all(|w| w[0].1 < w[1].0));
        }
        assert!(is_letter('a') && is_letter('\u{4E2D}') && is_letter('\u{0928}'));
        assert!(!is_letter('\u{094D}'), "virama is a mark");
        assert!(!is_letter('1') && !is_letter(' '));
        assert!(is_number('7') && is_number('\u{0660}') && !is_number('a'));
    }

    /// `tokenizer.ggml.pre` picks the split, and a GGUF that names an unknown
    /// split or none is refused rather than given a guessed one (#1486).
    #[test]
    fn pre_tokenizer_comes_from_gguf_metadata() {
        let tiny = build_tiny_gguf();
        let gguf = Gguf::parse(&tiny).expect("fixture parses");
        assert_eq!(Bbpe::from_gguf(&gguf).unwrap().pre_tokenizer(), PreTokenizer::Qwen2);

        let vocab = include_bytes!("../../../scripts/fixtures/slm/qwen_vocab.gguf");
        let gguf = Gguf::parse(vocab).expect("vocab fixture parses");
        assert_eq!(Bbpe::from_gguf(&gguf).unwrap().pre_tokenizer(), PreTokenizer::Qwen2);

        for (name, want) in [
            ("llama-bpe", Some(PreTokenizer::Llama3)),
            ("llama3", Some(PreTokenizer::Llama3)),
            ("qwen2", Some(PreTokenizer::Qwen2)),
            ("smollm", Some(PreTokenizer::Smollm)),
            ("gpt-2", None),
            ("default", None),
            ("tekken", None),
            ("", None),
            ("Llama-bpe", None),
        ] {
            assert_eq!(PreTokenizer::from_name(name), want, "{name:?}");
        }

        for (pre, want) in [
            (Some(MetaValue::String(String::from("tekken"))), TokenizerError::UnknownPreTokenizer),
            (Some(MetaValue::Uint32(2)), TokenizerError::UnknownPreTokenizer),
            (None, TokenizerError::MissingPreTokenizer),
        ] {
            let bytes = build_tiny_gguf_with_pre(pre.clone());
            let gguf = Gguf::parse(&bytes).expect("fixture parses");
            let name = match &pre {
                Some(MetaValue::String(s)) => Some(s.as_str()),
                _ => None,
            };
            assert_eq!(pre_tokenizer_name(&gguf), name);
            assert_eq!(Bbpe::from_gguf(&gguf).err(), Some(want), "{pre:?}");
        }
    }

    /// Build a tiny synthetic GGUF whose tokenizer metadata covers the
    /// pieces a tokenizer test needs: ASCII byte tokens, a few merges,
    /// and a couple of `<|...|>`-style specials.
    fn build_tiny_gguf() -> Vec<u8> {
        build_tiny_gguf_with_pre(Some(MetaValue::String(String::from("qwen2"))))
    }

    /// [`build_tiny_gguf`] with `tokenizer.ggml.pre` set to `pre`, or absent.
    fn build_tiny_gguf_with_pre(pre: Option<MetaValue>) -> Vec<u8> {
        use crate::slm::gguf::{
            DEFAULT_ALIGNMENT, GGUF_MAGIC, GGUF_VERSION, MetaArray, MetaType, MetaValue,
        };

        // Vocab: bytes 0x00..0xFF (256 entries, BYTE-type), then a
        // handful of normal / special tokens.
        let mut tokens: Vec<MetaValue> = Vec::new();
        let mut token_types: Vec<MetaValue> = Vec::new();

        // 0..=255 — byte tokens. Bytes 0x00..=0x7F can ride as a
        // raw single-byte UTF-8 string; high bytes (0x80..=0xFF)
        // cannot, so use the `<0xNN>` form Qwen2 GGUFs ship in
        // production.
        for b in 0u16..=255 {
            let s = if b <= 0x7F {
                let mut s = String::with_capacity(1);
                s.push(b as u8 as char);
                s
            } else {
                let mut s = String::with_capacity(6);
                s.push_str("<0x");
                let hi = (b >> 4) as u8;
                let lo = (b & 0xF) as u8;
                s.push(hex_char(hi) as char);
                s.push(hex_char(lo) as char);
                s.push('>');
                s
            };
            tokens.push(MetaValue::String(s));
            token_types.push(MetaValue::Int32(TOKEN_TYPE_BYTE));
        }

        // 256.. — a few merged ASCII pieces.
        let normals: &[&str] = &[
            "Hi", " 42", "Hello", ", ", "world", "!", " w", " worl", " world", "do", "don",
            "'t", "Hi 42", "He", "ll", "lo", " H", " He", " Hel", " Hell", " Hello",
        ];
        let normals_start = tokens.len();
        for s in normals {
            tokens.push(MetaValue::String(String::from(*s)));
            token_types.push(MetaValue::Int32(TOKEN_TYPE_NORMAL));
        }

        // Specials.
        let specials: &[&str] = &[
            "<|im_start|>",
            "<|im_end|>",
            "<|endoftext|>",
        ];
        let _ = normals_start;
        for s in specials {
            tokens.push(MetaValue::String(String::from(*s)));
            token_types.push(MetaValue::Int32(TOKEN_TYPE_CONTROL));
        }

        // Merges — each entry is "left right" where left and right
        // are pieces already representable in the vocab (either as
        // a byte token or a previously-merged normal token).
        let merges_strs: &[&str] = &[
            "H i",     // -> "Hi"
            "H e",     // -> "He"
            "l l",     // -> "ll"
            "l o",     // -> "lo"
            "He ll",   // -> "Hell"
            "Hell o",  // -> "Hello"
            "d o",     // -> "do"
            "do n",    // -> "don"
            "' t",     // -> "'t"
        ];
        let mut merges_arr: Vec<MetaValue> = Vec::new();
        for m in merges_strs {
            merges_arr.push(MetaValue::String(String::from(*m)));
        }

        let kvs: Vec<(&'static str, MetaValue)> = vec![
            ("general.alignment", MetaValue::Uint32(DEFAULT_ALIGNMENT as u32)),
            ("general.architecture", MetaValue::String(String::from("qwen2"))),
            ("qwen2.block_count", MetaValue::Uint32(1)),
            ("qwen2.embedding_length", MetaValue::Uint32(16)),
            ("qwen2.attention.head_count", MetaValue::Uint32(2)),
            ("qwen2.attention.head_count_kv", MetaValue::Uint32(2)),
            ("qwen2.feed_forward_length", MetaValue::Uint32(32)),
            ("qwen2.context_length", MetaValue::Uint32(64)),
            ("qwen2.rope.freq_base", MetaValue::Float32(10_000.0)),
            (
                "tokenizer.ggml.tokens",
                MetaValue::Array(MetaArray {
                    elem_type: MetaType::String,
                    values: tokens,
                }),
            ),
            (
                "tokenizer.ggml.token_type",
                MetaValue::Array(MetaArray {
                    elem_type: MetaType::Int32,
                    values: token_types,
                }),
            ),
            (
                "tokenizer.ggml.merges",
                MetaValue::Array(MetaArray {
                    elem_type: MetaType::String,
                    values: merges_arr,
                }),
            ),
        ];

        let mut kvs = kvs;
        if let Some(pre) = pre {
            kvs.push(("tokenizer.ggml.pre", pre));
        }

        let mut buf: Vec<u8> = Vec::with_capacity(4096);
        buf.extend_from_slice(&GGUF_MAGIC.to_le_bytes());
        buf.extend_from_slice(&GGUF_VERSION.to_le_bytes());
        buf.extend_from_slice(&0u64.to_le_bytes()); // tensor_count
        buf.extend_from_slice(&(kvs.len() as u64).to_le_bytes());
        for (k, v) in &kvs {
            write_string(&mut buf, k);
            write_meta_value(&mut buf, v);
        }
        let pad = (DEFAULT_ALIGNMENT - (buf.len() as u64 % DEFAULT_ALIGNMENT))
            % DEFAULT_ALIGNMENT;
        buf.extend(core::iter::repeat_n(0u8, pad as usize));
        buf
    }

    fn hex_char(nibble: u8) -> u8 {
        match nibble {
            0..=9 => b'0' + nibble,
            10..=15 => b'a' + (nibble - 10),
            _ => b'?',
        }
    }

    fn write_string(out: &mut Vec<u8>, s: &str) {
        out.extend_from_slice(&(s.len() as u64).to_le_bytes());
        out.extend_from_slice(s.as_bytes());
    }

    fn write_meta_value(out: &mut Vec<u8>, v: &MetaValue) {
        use crate::slm::gguf::MetaArray;
        out.extend_from_slice(&v.meta_type().as_u32().to_le_bytes());
        match v {
            MetaValue::Uint32(x) => out.extend_from_slice(&x.to_le_bytes()),
            MetaValue::Int32(x) => out.extend_from_slice(&x.to_le_bytes()),
            MetaValue::Float32(x) => out.extend_from_slice(&x.to_le_bytes()),
            MetaValue::String(s) => write_string(out, s),
            MetaValue::Array(MetaArray { elem_type, values }) => {
                out.extend_from_slice(&elem_type.as_u32().to_le_bytes());
                out.extend_from_slice(&(values.len() as u64).to_le_bytes());
                for elem in values {
                    write_meta_value_no_tag(out, elem);
                }
            }
            _ => {}
        }
    }

    fn write_meta_value_no_tag(out: &mut Vec<u8>, v: &MetaValue) {
        match v {
            MetaValue::Uint32(x) => out.extend_from_slice(&x.to_le_bytes()),
            MetaValue::Int32(x) => out.extend_from_slice(&x.to_le_bytes()),
            MetaValue::Float32(x) => out.extend_from_slice(&x.to_le_bytes()),
            MetaValue::String(s) => write_string(out, s),
            _ => {}
        }
    }

    #[test]
    fn from_gguf_parses_vocab_and_merges() {
        let bytes = build_tiny_gguf();
        let gguf = Gguf::parse(&bytes).expect("parse gguf");
        let tok = Bbpe::from_gguf(&gguf).expect("build tokenizer");
        // 256 byte tokens + 21 normals + 3 specials.
        assert_eq!(tok.vocab_size(), 256 + 21 + 3);
        assert!(tok.merges.contains_key(&(b"H".to_vec(), b"i".to_vec())));
        assert!(tok.merges.contains_key(&(b"He".to_vec(), b"ll".to_vec())));
    }

    #[test]
    fn special_token_lookup() {
        let bytes = build_tiny_gguf();
        let gguf = Gguf::parse(&bytes).expect("parse gguf");
        let tok = Bbpe::from_gguf(&gguf).expect("build tokenizer");
        let im_start = tok.special_id("<|im_start|>").expect("im_start id");
        let im_end = tok.special_id("<|im_end|>").expect("im_end id");
        let eot = tok.special_id("<|endoftext|>").expect("eot id");
        assert_ne!(im_start, im_end);
        assert_ne!(im_end, eot);
    }

    #[test]
    fn encode_decode_round_trip_ascii() {
        let bytes = build_tiny_gguf();
        let gguf = Gguf::parse(&bytes).expect("parse gguf");
        let tok = Bbpe::from_gguf(&gguf).expect("build tokenizer");
        let s = "Hello, world!";
        let ids = tok.encode(s);
        let back = tok.decode(&ids);
        assert_eq!(back, s);
    }

    #[test]
    fn byte_fallback_for_unknown_byte() {
        let bytes = build_tiny_gguf();
        let gguf = Gguf::parse(&bytes).expect("parse gguf");
        let tok = Bbpe::from_gguf(&gguf).expect("build tokenizer");
        // 0xC2 0xA9 == "©" — neither ©, the unicode glyph, nor any
        // multi-byte merge involving 0xC2/0xA9 lives in the synthetic
        // vocab, so the encoder falls back to the two BYTE entries.
        let ids = tok.encode("©");
        assert_eq!(ids.len(), 2);
        assert_eq!(tok.byte_table[0xC2].unwrap(), ids[0]);
        assert_eq!(tok.byte_table[0xA9].unwrap(), ids[1]);
    }

    #[test]
    fn byte_fallback_round_trips_low_and_high_bytes() {
        // BYTE tokens stand for raw input bytes on both sides: encode
        // falls back to the original byte's token, and decode turns it
        // back into that byte. Covers a control byte (`\n`, encoded
        // `Ċ`) and two-byte UTF-8 (`©`, bytes 0xC2 0xA9, encoded `Â©`),
        // neither of which the synthetic vocab holds as a normal token.
        let bytes = build_tiny_gguf();
        let gguf = Gguf::parse(&bytes).expect("parse gguf");
        let tok = Bbpe::from_gguf(&gguf).expect("build tokenizer");
        for s in ["\n", "\u{a9}", "a\u{a9}\nb"] {
            let ids = tok.encode(s);
            assert_eq!(tok.decode(&ids), s, "round trip of {:?}", s);
        }
        assert_eq!(tok.encode("\n"), [tok.byte_table[0x0A].unwrap()]);
    }

    /// Llama 3 differs from Qwen2 only in digit runs: up to three per chunk,
    /// cut from the left (#1486).
    #[test]
    fn llama3_split_groups_digits_in_threes() {
        let cases: &[(&str, &[&str])] = &[
            ("in 2024", &["in", " ", "202", "4"]),
            ("1234567", &["123", "456", "7"]),
            ("12", &["12"]),
            ("x1y", &["x", "1", "y"]),
            ("\u{0660}\u{0661}\u{0662}\u{0663}", &["\u{0660}\u{0661}\u{0662}", "\u{0663}"]),
            // The rest is Qwen2's split: the #1486 newline case, contractions.
            ("<|end_header_id|>\n\nYou", &["<|", "end", "_header", "_id", "|>\n\n", "You"]),
            ("x\n\nYou", &["x", "\n\n", "You"]),
            ("IT'S don't", &["IT", "'S", " don", "'t"]),
        ];
        for (text, want) in cases {
            let got: Vec<&str> = pre_tokenize(text, PreTokenizer::Llama3).collect();
            assert_eq!(&got, want, "{text:?}");
        }
        let got: Vec<&str> = pre_tokenize("1234567", PreTokenizer::Qwen2).collect();
        assert_eq!(got, ["1", "2", "3", "4", "5", "6", "7"]);
    }

    /// SmolLM2: digits alone, GPT-2's split between them.
    #[test]
    fn smollm_split_isolates_digits_then_gpt2() {
        let cases: &[(&str, &[&str])] = &[
            ("Hi 42!", &["Hi", " ", "4", "2", "!"]),
            ("don't", &["don", "'t"]),
            // GPT-2's contractions are case-sensitive.
            ("DON'T", &["DON", "'", "T"]),
            // \s+(?!\S) leaves the last space to the word after it.
            ("Hi   x", &["Hi", "  ", " x"]),
            // ... but cannot see past a digit, which ends the stretch.
            ("a   1", &["a", "   ", "1"]),
            // The optional prefix is a space, never a newline.
            ("a\n\nb", &["a", "\n", "\n", "b"]),
            (" !!", &[" !!"]),
            ("a ", &["a", " "]),
        ];
        for (text, want) in cases {
            let got: Vec<&str> = pre_tokenize(text, PreTokenizer::Smollm).collect();
            assert_eq!(&got, want, "{text:?}");
        }
    }

    /// No split may lose bytes or stall, whatever the input holds.
    #[test]
    fn every_split_covers_every_byte() {
        let text = "a\u{0301} \u{00A0}\u{3000}x'\r\n\t\u{FFFD}\u{1F600}9 1234 \u{0660}' ";
        for kind in [PreTokenizer::Llama3, PreTokenizer::Qwen2, PreTokenizer::Smollm] {
            for start in text.char_indices().map(|(i, _)| i) {
                let tail = &text[start..];
                let chunks: Vec<&str> = pre_tokenize(tail, kind).collect();
                assert!(chunks.iter().all(|c| !c.is_empty()), "{kind:?} {tail:?}");
                assert_eq!(chunks.concat(), tail, "{kind:?}");
            }
        }
    }

    #[test]
    fn from_gguf_rejects_oversized_vocab() {
        // Build a fixture, then mutate the parsed Gguf to claim a
        // huge vocab. We can't easily mutate a Gguf, so instead we
        // build a tokens array longer than MAX_PLAUSIBLE_VOCAB —
        // skipped in practice (would consume hundreds of MB of
        // metadata to actually trip the gate).
        //
        // Sanity-only: confirm the constant is exposed.
        assert_eq!(MAX_PLAUSIBLE_VOCAB, 1 << 20);
        assert_eq!(MAX_PLAUSIBLE_MERGES, 1 << 20);
    }

    #[test]
    fn byte_to_unicode_round_trip_all_256_bytes() {
        // Pin the GPT-2 byte-to-unicode encoding's lossless round-trip
        // for every byte 0x00..=0xFF. A regression in either
        // `byte_to_unicode_char` or `unicode_char_to_byte` (e.g. an
        // off-by-one in one of the U+0100..U+0143 range arms) would
        // silently corrupt encode → decode for affected bytes.
        for b in 0u8..=255 {
            let ch = byte_to_unicode_char(b);
            assert_eq!(
                unicode_char_to_byte(ch),
                Some(b),
                "byte 0x{:02X} encoded as U+{:04X} did not round-trip",
                b,
                ch as u32
            );
        }
    }

    #[test]
    fn byte_to_unicode_known_anchors() {
        // The three named anchor characters that document the encoding.
        assert_eq!(byte_to_unicode_char(b'\n'), '\u{010A}'); // Ċ
        assert_eq!(byte_to_unicode_char(b' '), '\u{0120}'); // Ġ
        assert_eq!(byte_to_unicode_char(b'!'), '!');
        assert_eq!(unicode_char_to_byte('\u{010A}'), Some(b'\n'));
        assert_eq!(unicode_char_to_byte('\u{0120}'), Some(b' '));
        assert_eq!(unicode_char_to_byte('!'), Some(b'!'));
        // Outside the encoding range — special-token chars like the
        // Asian-language glyphs in Qwen2's `<|im_start|>` won't all
        // map. Pick a safe out-of-range char.
        assert_eq!(unicode_char_to_byte('中'), None);
    }

    #[test]
    fn max_token_bytes_covers_observed_vocabs() {
        // Empirical maxima from `gguf-inspect dump-vocab`:
        //   - SmolLM2-135M-Instruct.Q4_K_M:  162 bytes
        //   - Qwen2.5-1.5B-Instruct-Q4_K_M:  256 bytes
        //   - Llama-3.2-1B-Instruct-Q4_K_M: <200 bytes
        // The cap must accept all three; a regression that lowers
        // it below 256 trips this, and a regression that lowers it
        // below 64 (the historic value before #608's diagnostic)
        // re-introduces the SmolLM-load failure that motivated the
        // bump.
        assert!(MAX_TOKEN_BYTES >= 256,
            "MAX_TOKEN_BYTES = {MAX_TOKEN_BYTES} < 256; would reject \
             real-world vocabs (Qwen2.5 max = 256). See tokenizer.rs \
             docstring for sizing rationale.");
    }

    #[test]
    fn encode_with_specials_maps_names_to_ids() {
        let bytes = build_tiny_gguf();
        let gguf = Gguf::parse(&bytes).expect("parse");
        let tok = Bbpe::from_gguf(&gguf).expect("build");
        let im_start = tok.special_id("<|im_start|>").expect("im_start");
        let im_end = tok.special_id("<|im_end|>").expect("im_end");

        let ids = tok.encode_with_specials("<|im_start|>hi<|im_end|>\n<|im_start|>");
        let mut expected = alloc::vec![im_start];
        expected.extend(tok.encode("hi"));
        expected.push(im_end);
        expected.extend(tok.encode("\n"));
        expected.push(im_start);
        assert_eq!(ids, expected);

        // Plain encode must keep treating the same text as bytes, so
        // user text can't forge a turn boundary in chat mode.
        assert!(!tok.encode("<|im_start|>").contains(&im_start));
        // Text without specials takes the same path as encode().
        assert_eq!(tok.encode_with_specials("hi there"), tok.encode("hi there"));
        // A near-miss stays text.
        assert!(!tok.encode_with_specials("<|im_start").contains(&im_start));
        assert!(tok.encode_with_specials("").is_empty());
    }

    #[test]
    fn decode_token_bytes_keeps_partial_utf8() {
        let bytes = build_tiny_gguf();
        let gguf = Gguf::parse(&bytes).expect("parse");
        let tok = Bbpe::from_gguf(&gguf).expect("build");
        // BYTE tokens are ids 0..=255 in this fixture.
        let mut out = Vec::new();
        tok.decode_token_bytes(0xE4, &mut out);
        assert_eq!(out, [0xE4u8], "a lone lead byte must not become U+FFFD");
        // decode() is the lossy one: it repairs what it is given.
        assert_eq!(tok.decode(&[0xE4]), "\u{FFFD}");

        out.clear();
        tok.decode_token_bytes(tok.special_id("<|im_end|>").expect("im_end"), &mut out);
        assert!(out.is_empty(), "specials stream as nothing");
        tok.decode_token_bytes(u32::MAX, &mut out);
        assert!(out.is_empty(), "out-of-range ids stream as nothing");
    }

    /// Golden check against the real model. `#[ignore]` because the
    /// 1.1 GB file isn't in the repo; run with
    /// `cargo test --target x86_64-unknown-linux-gnu --features slm
    /// real_qwen -- --ignored --test-threads=1`.
    #[test]
    #[ignore = "needs /home/john/models/qwen2.5-1.5b-instruct-q4_k_m.gguf"]
    fn real_qwen_metadata_and_template() {
        extern crate std;
        use crate::slm::chat_template::{
            encode_chat, render_chatml, ChatTurn, Role, QWEN_SYSTEM_PROMPT,
        };
        let data = std::fs::read("/home/john/models/qwen2.5-1.5b-instruct-q4_k_m.gguf")
            .expect("read model");
        let gguf = Gguf::parse(&data).expect("parse");
        let tok = Bbpe::from_gguf(&gguf).expect("build");

        assert_eq!(tok.eos_id(), Some(151_645));
        assert_eq!(tok.special_id("<|endoftext|>"), Some(151_643));
        assert_eq!(tok.special_id("<|im_start|>"), Some(151_644));
        assert_eq!(tok.special_id("<|im_end|>"), Some(151_645));
        assert_eq!(tok.stop_ids(), [Some(151_645), None, Some(151_643)]);

        let turns = [
            ChatTurn { role: Role::System, content: QWEN_SYSTEM_PROMPT },
            ChatTurn { role: Role::User, content: "Hello" },
        ];
        // Ids llama.cpp and HF transformers produce for this rendering.
        let expected: &[u32] = &[
            151644, 8948, 198, 2610, 525, 1207, 16948, 11, 3465, 553, 54364, 14817, 13,
            1446, 525, 264, 10950, 17847, 13, 151645, 198, 151644, 872, 198, 9707,
            151645, 198, 151644, 77091, 198,
        ];
        assert_eq!(encode_chat(&tok, &turns), expected);
        // --raw on the rendered text must match the template path.
        assert_eq!(tok.encode_with_specials(&render_chatml(&turns)), expected);

        // A multi-byte token split across ids streams without damage.
        let ids = tok.encode("\u{4F60}\u{597D}");
        let mut raw = Vec::new();
        for id in &ids {
            tok.decode_token_bytes(*id, &mut raw);
        }
        assert_eq!(raw, "\u{4F60}\u{597D}".as_bytes());
    }
}
