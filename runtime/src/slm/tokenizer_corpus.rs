//! The tokenizer corpus against llama.cpp (#1486).
//!
//! `scripts/fixtures/slm/tokenizer_corpus.tsv` holds a few hundred strings
//! (the D1 prompts, Unicode, digits, whitespace runs, code, contractions,
//! emoji, seeded random mixes) with llama.cpp's token ids and pre-tokenizer
//! chunks for Llama 3, Qwen2 and SmolLM2. `scripts/tools/slm-gen-tokenizer-corpus.py`
//! writes it from upstream llama.cpp (its header records the commit, build
//! and models); nothing in it comes from SLM-OS.
//!
//! - Chunks, all three splits: every case, no vocabulary needed.
//! - Ids, Qwen2 and SmolLM2: the vocab-only fixtures in the same directory.
//! - Ids, Llama 3: Llama 3.2's vocabulary is under Meta's license and not in
//!   the tree, so that test is `#[ignore]`d and reads the real GGUF from
//!   `SLMOS_LLAMA3_GGUF` (default `build/slm-models/llama-3.2-1b-instruct-q4_k_m.gguf`):
//!   `make test-tokenizer-corpus`.
//!
//! A `special` case is encoded with [`Bbpe::encode_with_specials`] (special
//! tokens by name, as `slm prompt --raw`), a `plain` one with [`Bbpe::encode`].

extern crate std;

use alloc::format;
use alloc::string::String;
use alloc::vec::Vec;

use crate::slm::gguf::Gguf;
use crate::slm::tokenizer::{pre_tokenize, Bbpe, PreTokenizer};

const CORPUS: &str = include_str!("../../../scripts/fixtures/slm/tokenizer_corpus.tsv");

/// Column order of the per-model fields after name, mode and text.
const MODELS: [(&str, PreTokenizer); 3] = [
    ("llama3", PreTokenizer::Llama3),
    ("qwen2", PreTokenizer::Qwen2),
    ("smollm", PreTokenizer::Smollm),
];

struct Case {
    name: String,
    special: bool,
    text: String,
    /// Per model, in [`MODELS`] order: (ids, chunks).
    want: Vec<(Vec<u32>, Vec<String>)>,
}

fn unhex(s: &str) -> Vec<u8> {
    (0..s.len() / 2)
        .map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).unwrap())
        .collect()
}

fn cases() -> Vec<Case> {
    let mut out = Vec::new();
    for line in CORPUS.lines().filter(|l| !l.starts_with('#')) {
        let f: Vec<&str> = line.split('\t').collect();
        assert_eq!(f.len(), 3 + 2 * MODELS.len(), "{line}");
        let want = (0..MODELS.len())
            .map(|m| {
                let ids = f[3 + 2 * m];
                let chunks = f[4 + 2 * m];
                let ids = if ids.is_empty() {
                    Vec::new()
                } else {
                    ids.split(',').map(|x| x.parse().unwrap()).collect()
                };
                let chunks = if chunks.is_empty() {
                    Vec::new()
                } else {
                    chunks.split(',').map(|h| String::from_utf8(unhex(h)).unwrap()).collect()
                };
                (ids, chunks)
            })
            .collect();
        out.push(Case {
            name: String::from(f[0]),
            special: match f[1] {
                "plain" => false,
                "special" => true,
                other => panic!("mode {other}"),
            },
            text: String::from_utf8(unhex(f[2])).unwrap(),
            want,
        });
    }
    out
}

/// The strings alone, for the comparison with main's encoder
/// (`tokenizer_diff.rs`).
pub(super) fn corpus_texts() -> Vec<String> {
    cases().into_iter().map(|c| c.text).collect()
}

/// The real Llama-3.2-1B GGUF, for the ignored tests.
pub(super) fn llama3_gguf() -> Vec<u8> {
    let path = std::env::var("SLMOS_LLAMA3_GGUF").unwrap_or_else(|_| {
        String::from(concat!(
            env!("CARGO_MANIFEST_DIR"),
            "/../build/slm-models/llama-3.2-1b-instruct-q4_k_m.gguf"
        ))
    });
    std::fs::read(&path).unwrap_or_else(|e| panic!("{path}: {e}"))
}

fn model_index(key: &str) -> usize {
    MODELS.iter().position(|(k, _)| *k == key).unwrap()
}

/// Runs every case through `tok` and returns one line per mismatch, the
/// first differing id with its position.
fn id_mismatches(tok: &Bbpe, key: &str) -> (usize, Vec<String>) {
    let m = model_index(key);
    let all = cases();
    let mut bad = Vec::new();
    for c in &all {
        let got = if c.special { tok.encode_with_specials(&c.text) } else { tok.encode(&c.text) };
        let want = &c.want[m].0;
        if &got != want {
            let at = got.iter().zip(want).position(|(a, b)| a != b).unwrap_or(got.len().min(want.len()));
            bad.push(format!(
                "{key} {}: {} ids, llama.cpp {}; first difference at {at}: got {:?}, want {:?}",
                c.name,
                got.len(),
                want.len(),
                &got[at..(at + 4).min(got.len())],
                &want[at..(at + 4).min(want.len())],
            ));
        }
    }
    (all.len(), bad)
}

fn check_ids(tok: &Bbpe, key: &str) {
    let (n, bad) = id_mismatches(tok, key);
    std::println!("{key}: {} of {n} corpus cases match llama.cpp's ids", n - bad.len());
    assert!(n >= 400, "only {n} cases");
    assert!(bad.is_empty(), "{} of {n} cases differ:\n{}", bad.len(), bad.join("\n"));
}

fn tokenizer_of(bytes: &[u8]) -> Bbpe {
    let gguf = Gguf::parse(bytes).expect("GGUF parses");
    Bbpe::from_gguf(&gguf).expect("tokenizer builds")
}

#[test]
fn corpus_header_names_llama_cpp_and_models() {
    let header: Vec<&str> = CORPUS.lines().take_while(|l| l.starts_with('#')).collect();
    assert!(header.iter().any(|l| l.starts_with("# llama.cpp ") && l.contains("llama-tokenize --version")));
    for (key, _) in MODELS {
        assert!(header.iter().any(|l| l.starts_with(&format!("# model {key}: "))), "{key}");
    }
    let all = cases();
    assert!(all.len() >= 400, "{} cases", all.len());
    // The three D1 prompts, in both templates.
    for name in ["prompt_llama32_p1", "prompt_llama32_p2", "prompt_llama32_p3", "prompt_p1", "prompt_p2", "prompt_p3"] {
        assert!(all.iter().any(|c| c.name == name && c.special), "{name}");
    }
}

/// Each split against llama.cpp's own `unicode_regex_split`, on every case
/// (special-token text included, as plain text).
#[test]
fn corpus_chunks_match_llama_cpp() {
    let all = cases();
    let mut bad = Vec::new();
    for (m, (key, kind)) in MODELS.iter().enumerate() {
        for c in &all {
            let got: Vec<&str> = pre_tokenize(&c.text, *kind).collect();
            if got != c.want[m].1 {
                let at = got.iter().zip(&c.want[m].1).position(|(a, b)| a != b).unwrap_or(0);
                bad.push(format!(
                    "{key} {}: chunk {at}: got {:?}, llama.cpp {:?}",
                    c.name,
                    got.get(at),
                    c.want[m].1.get(at)
                ));
            }
        }
    }
    std::println!(
        "chunks: {} of {} (case, split) pairs match llama.cpp",
        all.len() * MODELS.len() - bad.len(),
        all.len() * MODELS.len()
    );
    assert!(bad.is_empty(), "{} differ:\n{}", bad.len(), bad.join("\n"));
}

#[test]
fn corpus_qwen2_ids_match_llama_cpp() {
    let tok = tokenizer_of(include_bytes!("../../../scripts/fixtures/slm/qwen_vocab.gguf"));
    assert_eq!(tok.pre_tokenizer(), PreTokenizer::Qwen2);
    check_ids(&tok, "qwen2");
}

#[test]
fn corpus_smollm_ids_match_llama_cpp() {
    let tok = tokenizer_of(include_bytes!("../../../scripts/fixtures/slm/smollm_vocab.gguf"));
    assert_eq!(tok.pre_tokenizer(), PreTokenizer::Smollm);
    check_ids(&tok, "smollm");
}

/// Needs the Llama-3.2-1B GGUF (Meta's license keeps its vocabulary out of
/// the tree): `make test-tokenizer-corpus`, or set `SLMOS_LLAMA3_GGUF`.
#[test]
#[ignore = "needs the Llama-3.2-1B GGUF: make test-tokenizer-corpus (SLMOS_LLAMA3_GGUF)"]
fn corpus_llama3_ids_match_llama_cpp() {
    let tok = tokenizer_of(&llama3_gguf());
    assert_eq!(tok.pre_tokenizer(), PreTokenizer::Llama3);
    check_ids(&tok, "llama3");
}
