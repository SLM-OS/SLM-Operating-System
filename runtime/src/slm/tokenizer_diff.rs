//! The encoder against main's (#1744): the same ids and the same count of
//! pieces the vocabulary lacks, on the corpus, on seeded random and
//! adversarial UTF-8, and on random vocabularies made to reach the cases a
//! real one doesn't have (rules for pieces that are no tokens, duplicate
//! tokens and rules, bytes with no token). Main's encoder is in
//! `tokenizer_main_4e906643.rs`.
//!
//! The Qwen2 and SmolLM2 vocabularies are the fixtures in the tree. Llama 3's
//! is not (Meta's license): that test is ignored and runs with
//! `make test-tokenizer-corpus`.
//!
//! [`report`] is not a check: times and table sizes, old against new.

extern crate std;

use alloc::format;
use alloc::string::String;
use alloc::vec::Vec;

use crate::slm::gguf::{Gguf, MetaValue, GGUF_MAGIC, GGUF_VERSION};
use crate::slm::sampler::tests::counting::{live_bytes, with_heap_full};
use crate::slm::tokenizer::{main_4e906643::MainBbpe, Bbpe, PreTokenizer, TokenizerError};
use crate::slm::tokenizer_corpus::{corpus_texts, llama3_gguf};

const QWEN: &[u8] = include_bytes!("../../../scripts/fixtures/slm/qwen_vocab.gguf");
const SMOLLM: &[u8] = include_bytes!("../../../scripts/fixtures/slm/smollm_vocab.gguf");

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn below(&mut self, n: usize) -> usize {
        ((self.next() >> 20) % n as u64) as usize
    }
    fn pick<'a>(&mut self, s: &[&'a str]) -> &'a str {
        s[self.below(s.len())]
    }
}

struct Pair {
    main: MainBbpe,
    new: Bbpe,
}

impl Pair {
    fn of(bytes: &[u8]) -> Self {
        let gguf = Gguf::parse(bytes).expect("GGUF parses");
        Self {
            main: MainBbpe::from_gguf(&gguf).expect("main builds"),
            new: Bbpe::from_gguf(&gguf).expect("builds"),
        }
    }

    fn same(&self, text: &str) {
        let start: String = text.chars().take(200).collect();
        let oov = (self.main.oov_pieces(), self.new.oov_pieces());
        assert_eq!(self.new.encode(text), self.main.encode(text), "{} bytes: {start:?}", text.len());
        assert_eq!(
            self.new.encode_with_specials(text),
            self.main.encode_with_specials(text),
            "with specials: {start:?}"
        );
        assert_eq!(self.new.oov_pieces() - oov.1, self.main.oov_pieces() - oov.0, "OOV: {start:?}");
    }
}

/// Parts that hit each branch of the splits and pieces of all UTF-8 lengths.
const PARTS: &[&str] = &[
    "the", " the", "ing", " Hello", "don't", "'LL", "'", " '", "world", "1", "42", " 2024", "1234567", ".", "...",
    "!?", " !!", "\n", "\n\n", "\r\n", " ", "  ", "     ", "\t", "\u{A0}", "\u{3000}", "caf\u{E9}", "e\u{301}",
    "\u{4F60}\u{597D}", "\u{4E2D}", "\u{0928}\u{092E}\u{0938}\u{094D}\u{0924}\u{0947}", "\u{1F600}",
    "\u{1F469}\u{200D}\u{1F4BB}", "\u{FFFD}", "\u{0}", "\u{7F}", "\u{AD}", "\u{0660}", "\u{B2}", "_id", "|>", "<|",
    "<|im_start|>", "<|im_end|>", "<|eot_id|>", "<tool_call>", "fn main() {", "};", "==", "-----", "aaaaaaa", "\u{10FFFF}",
];

fn random_char(r: &mut Rng) -> char {
    let max = [0x80, 0x800, 0x1_0000, 0x11_0000][r.below(4)];
    char::from_u32(r.below(max) as u32).unwrap_or('\u{D7FF}')
}

fn random_texts(p: &Pair, seed: u64, n: usize) {
    let mut r = Rng(seed);
    for _ in 0..n {
        let mut s = String::new();
        for _ in 0..r.below(40) {
            s.push_str(r.pick(PARTS));
        }
        p.same(&s);
        // Characters from all of Unicode, and from what few merges cover.
        let s: String = (0..r.below(60)).map(|_| random_char(&mut r)).collect();
        p.same(&s);
        let s: String = (0..r.below(120)).map(|_| (b' ' + r.below(95) as u8) as char).collect();
        p.same(&s);
    }
}

/// One chunk each: no space, no digit, longer than any token. The scan and
/// the heap of the merge loop meet at 48 bytes, so every length around it.
fn long_words(p: &Pair) {
    let mut r = Rng(0x1744);
    for n in (30..70).chain([150, 511, 512, 513, 900]) {
        let word: String = (0..n).map(|_| (b'a' + r.below(26) as u8) as char).collect();
        p.same(&word);
        p.same(&"a".repeat(n));
        p.same(&"ab".repeat(n / 2));
        p.same(&"=".repeat(n));
        p.same(&" ".repeat(n));
        p.same(&"\n".repeat(n));
        p.same(&"\u{4E2D}".repeat(n / 3));
        p.same(&(0..n / 3).map(|_| char::from_u32(0x4E00 + r.below(5000) as u32).unwrap()).collect::<String>());
        let words: String = (0..n / 6).map(|_| r.pick(&["ing", "token", "izer", "un", "ation", "th"])).collect();
        p.same(&words);
    }
}

fn all_checks(p: &Pair, n: usize) {
    for t in corpus_texts() {
        p.same(&t);
    }
    random_texts(p, 0xC0FF_EE00_1744, n);
    long_words(p);
}

#[test]
fn qwen2_ids_equal_mains() {
    all_checks(&Pair::of(QWEN), 1500);
}

#[test]
fn smollm_ids_equal_mains() {
    all_checks(&Pair::of(SMOLLM), 1500);
}

#[test]
#[ignore = "needs the Llama-3.2-1B GGUF: make test-tokenizer-corpus (SLMOS_LLAMA3_GGUF)"]
fn llama3_ids_equal_mains() {
    let p = Pair::of(&llama3_gguf());
    assert_eq!(p.new.pre_tokenizer(), PreTokenizer::Llama3);
    all_checks(&p, 20_000);
}

/// A GGUF with this vocabulary: (body, token type), rules, split.
fn vocab_gguf(tokens: &[(String, i32)], rules: &[String], pre: &str) -> Vec<u8> {
    fn string(out: &mut Vec<u8>, s: &str) {
        out.extend_from_slice(&(s.len() as u64).to_le_bytes());
        out.extend_from_slice(s.as_bytes());
    }
    // Value types of GGUF: 5 = i32, 8 = string, 9 = array.
    fn array(out: &mut Vec<u8>, key: &str, elem: u32, n: usize) {
        string(out, key);
        out.extend_from_slice(&9u32.to_le_bytes());
        out.extend_from_slice(&elem.to_le_bytes());
        out.extend_from_slice(&(n as u64).to_le_bytes());
    }
    let mut b = Vec::new();
    b.extend_from_slice(&GGUF_MAGIC.to_le_bytes());
    b.extend_from_slice(&GGUF_VERSION.to_le_bytes());
    b.extend_from_slice(&0u64.to_le_bytes());
    b.extend_from_slice(&5u64.to_le_bytes());
    for (k, v) in [("general.architecture", "qwen2"), ("tokenizer.ggml.pre", pre)] {
        string(&mut b, k);
        b.extend_from_slice(&8u32.to_le_bytes());
        string(&mut b, v);
    }
    array(&mut b, "tokenizer.ggml.tokens", 8, tokens.len());
    for (t, _) in tokens {
        string(&mut b, t);
    }
    array(&mut b, "tokenizer.ggml.token_type", 5, tokens.len());
    for (_, t) in tokens {
        b.extend_from_slice(&t.to_le_bytes());
    }
    array(&mut b, "tokenizer.ggml.merges", 8, rules.len());
    for r in rules {
        string(&mut b, r);
    }
    b.resize(b.len().next_multiple_of(32), 0);
    b
}

/// 400 small random vocabularies over few letters, so that their rules chain,
/// compete and repeat. Pieces are missing from the vocabulary on purpose.
#[test]
fn random_vocabularies_give_mains_ids() {
    // `\u{120}` is an encoded space, `\u{10A}` a newline, `\u{C3}` a byte.
    const LETTERS: &[&str] = &["a", "b", "c", "\u{120}", "\u{10A}", "\u{C3}", "."];
    const TEXT: &[&str] = &["a", "b", "c", "a", "b", " ", "\n", "\u{E9}", ".", "z", "7"];
    let mut r = Rng(0x0BAD_5EED);
    let mut missing = 0;
    for round in 0..400 {
        let mut pieces: Vec<String> = LETTERS.iter().map(|s| String::from(*s)).collect();
        let mut rules = Vec::new();
        for _ in 0..r.below(40) {
            let (a, b) = (r.below(pieces.len()), r.below(pieces.len()));
            rules.push(format!("{} {}", pieces[a], pieces[b]));
            if r.below(8) != 0 {
                pieces.push(format!("{}{}", pieces[a], pieces[b]));
            }
            if r.below(8) == 0 {
                rules.push(rules[r.below(rules.len())].clone());
            }
        }
        let mut tokens: Vec<(String, i32)> = Vec::new();
        for p in &pieces {
            for _ in 0..[0, 1, 1, 1, 2][r.below(5)] {
                tokens.insert(r.below(tokens.len() + 1), (p.clone(), if r.below(20) == 0 { 3 } else { 1 }));
            }
        }
        for t in ["a", "z", "<0x0A>", "<0xC3>", "<0x20>"] {
            if r.below(2) == 0 {
                tokens.push((String::from(t), 2));
            }
        }
        tokens.push((String::from("<|x|>"), 3));
        let pre = ["qwen2", "llama-bpe", "smollm"][round % 3];
        let p = Pair::of(&vocab_gguf(&tokens, &rules, pre));
        for _ in 0..20 {
            let n = [12, 60, 200][r.below(3)];
            let s: String = (0..r.below(n)).map(|_| r.pick(TEXT)).collect();
            p.same(&s);
        }
        missing += p.new.oov_pieces();
    }
    assert!(missing > 1000, "only {missing} pieces without a token: the fallback was hardly run");
}

/// Llama 3 looks a whole chunk up before it merges, up to the longest token
/// the vocabulary can have, 512 bytes. No rule makes these tokens, so only
/// that lookup finds them.
#[test]
fn a_chunk_as_long_as_the_longest_token_is_looked_up() {
    let word = |n: usize| "a".repeat(n);
    let mut tokens: Vec<(String, i32)> = [1, 9, 511, 512].iter().map(|&n| (word(n), 1)).collect();
    tokens.push((String::from("aa"), 1));
    let p = Pair::of(&vocab_gguf(&tokens, &[String::from("a a")], "llama-bpe"));
    for (n, id) in [(9, 1), (511, 2), (512, 3)] {
        assert_eq!(p.new.encode(&word(n)), [id], "{n} bytes");
        p.same(&word(n));
    }
    // One byte more than any token: 256 pairs and a single one.
    let ids = p.new.encode(&word(513));
    assert_eq!((ids.len(), ids[0], ids[256]), (257, 4, 0));
    p.same(&word(513));
}

/// The longest prompt the FFI takes, 1 MiB, as one word, as one run of a
/// character, and as words without digits (SmolLM2's split looked for the
/// next digit once per chunk). In time that grows with the square of the
/// length each would take many minutes; they take about a second here.
#[test]
fn a_mebibyte_without_a_break_is_not_quadratic() {
    const N: usize = 1 << 20;
    let mut r = Rng(7);
    let word: String = (0..N).map(|_| (b'a' + r.below(26) as u8) as char).collect();
    for bytes in [QWEN, SMOLLM] {
        let gguf = Gguf::parse(bytes).unwrap();
        let tok = Bbpe::from_gguf(&gguf).unwrap();
        for text in [&word, &"a".repeat(N), &"word ".repeat(N / 5)] {
            let t = std::time::Instant::now();
            let ids = tok.encode(text);
            assert!(t.elapsed().as_secs() < 60, "{} s", t.elapsed().as_secs());
            assert_eq!(tok.decode(&ids), *text);
        }
    }
}

fn best_us(n: usize, mut f: impl FnMut()) -> f64 {
    (0..n)
        .map(|_| {
            let t = std::time::Instant::now();
            f();
            t.elapsed().as_nanos() as f64 / 1000.0
        })
        .fold(f64::MAX, f64::min)
}

/// Each lookup table fails to fit in turn: an error, nothing leaked. The
/// vocabulary's own copy still panics (#1781), so only the tables' sizes fail.
#[test]
fn a_table_that_doesnt_fit_is_an_error() {
    let gguf = Gguf::parse(SMOLLM).unwrap();
    let len = |key: &str| match gguf.metadata(key) {
        Some(MetaValue::Array(a)) => a.values.len(),
        _ => panic!("{key}"),
    };
    let (tokens, rules) = (len("tokenizer.ggml.tokens"), len("tokenizer.ggml.merges"));
    let buckets = 1usize << (tokens / 2).ilog2();
    for (what, size) in [
        ("token index", tokens * 8),
        ("its buckets", (buckets + 1) * 4),
        ("raw rules", rules * 16),
        ("rule starts", (tokens + 1) * 4),
        ("rules", rules * 12),
    ] {
        let live = live_bytes();
        let (failed, got) = with_heap_full(size..=size, 0, || Bbpe::from_gguf(&gguf).err());
        assert!(failed > 0, "no allocation of {size} bytes for the {what}");
        assert_eq!(got, Some(TokenizerError::OutOfMemory), "{what}");
        assert_eq!(live_bytes(), live, "leaked: {what}");
    }
}

/// Host times and sizes, old against new. The release profile is the one the
/// kernel is built with (`opt-level = "z"`):
/// `cargo test --release --target x86_64-unknown-linux-gnu --features slm \
///  tokenizer_diff::report -- --ignored --nocapture --test-threads=1`
#[test]
#[ignore = "a report, not a check"]
fn report() {
    let dir = concat!(env!("CARGO_MANIFEST_DIR"), "/../scripts/bench/prompts");
    let llama = std::env::var("SLMOS_LLAMA3_GGUF").is_ok().then(llama3_gguf);
    let mut models = alloc::vec![("qwen2", QWEN, "")];
    if let Some(l) = llama.as_deref() {
        models.push(("llama3", l, "/llama32"));
    }
    for (name, bytes, sub) in models {
        let gguf = Gguf::parse(bytes).unwrap();
        let held = live_bytes();
        let t = std::time::Instant::now();
        let main = MainBbpe::from_gguf(&gguf).unwrap();
        let (main_ms, main_mb) = (t.elapsed().as_millis(), live_bytes() - held);
        let held = live_bytes();
        let t = std::time::Instant::now();
        let new = Bbpe::from_gguf(&gguf).unwrap();
        let (new_ms, new_mb) = (t.elapsed().as_millis(), live_bytes() - held);
        std::println!(
            "{name}: build {main_ms} ms -> {new_ms} ms; heap {main_mb} -> {new_mb} bytes, of which tables {}",
            new.table_bytes()
        );
        for f in ["p1", "L512", "L2048"] {
            let text = std::fs::read_to_string(format!("{dir}{sub}/{f}.txt")).unwrap();
            let n = new.encode_with_specials(&text).len();
            let a = best_us(50, || drop(main.encode_with_specials(&text)));
            let b = best_us(50, || drop(new.encode_with_specials(&text)));
            std::println!("  {f}: {n} tokens, {a:.1} us -> {b:.1} us ({:.3} -> {:.3} a token)", a / n as f64, b / n as f64);
        }
    }
}
