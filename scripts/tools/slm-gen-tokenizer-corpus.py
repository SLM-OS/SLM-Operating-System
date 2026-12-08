#!/usr/bin/env python3
"""Regenerate scripts/fixtures/slm/tokenizer_corpus.tsv (#1486).

A corpus of strings (the D1 prompts, Unicode, digits, whitespace runs, code,
contractions, emoji, and seeded random mixes of the characters splits get
wrong) with llama.cpp's token ids for Llama 3, Qwen2 and SmolLM2, and
llama.cpp's own pre-tokenizer chunks for each split. The runtime tests read
the file (runtime/src/slm/tokenizer_corpus.rs); nothing here runs in CI.

Every id and chunk comes from upstream llama.cpp, never from SLM-OS code:
scripts/tools/slm-tokenizer-driver.cpp calls llama_tokenize() (the function
llama-tokenize calls) and unicode_regex_split() with the regexes this script
reads out of the same tree's src/llama-vocab.cpp. As a check on the driver,
the script also runs the llama-tokenize binary on a sample of cases and
stops if any id differs, and checks that tokenizing each chunk on its own
gives the same ids as the whole text (so the chunks are the split the
tokenizer used).

Needs a llama.cpp build with shared libraries and llama-tokenize:

    git clone https://github.com/ggml-org/llama.cpp <dir>
    cmake -S <dir> -B <dir>/build -DCMAKE_BUILD_TYPE=Release -DLLAMA_CURL=OFF \\
        -DBUILD_SHARED_LIBS=ON
    cmake --build <dir>/build -j --target llama-tokenize llama
    scripts/tools/slm-gen-tokenizer-corpus.py --llama-cpp <dir> \\
        --llama3 <path>/llama-3.2-1b-instruct-q4_k_m.gguf \\
        --qwen2 <path>/qwen2.5-1.5b-instruct-q4_k_m.gguf \\
        --smollm <path>/SmolLM2-135M-Instruct.Q4_K_M.gguf

The header of the output records the llama.cpp commit and build, and each
model's file name, sha256 and tokenizer.ggml.pre.
"""

import argparse
import hashlib
import random
import re
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
OUT = REPO / "scripts" / "fixtures" / "slm" / "tokenizer_corpus.tsv"
# SmolLM2 is Apache-2.0, so its tokenizer metadata can live in the tree as
# Qwen's does (qwen_vocab.gguf) and CI checks its ids. Llama 3.2's is under
# Meta's community license and is not copied here: the Llama id check reads
# the real GGUF (runtime/src/slm/tokenizer_corpus.rs).
SMOLLM_VOCAB = REPO / "scripts" / "fixtures" / "slm" / "smollm_vocab.gguf"
DRIVER_SRC = REPO / "scripts" / "tools" / "slm-tokenizer-driver.cpp"

# Column order in the output, and the llama.cpp pre-type whose regexes give
# each model's chunks.
MODELS = [
    ("llama3", "LLAMA_VOCAB_PRE_TYPE_LLAMA3", "llama-bpe"),
    ("qwen2", "LLAMA_VOCAB_PRE_TYPE_QWEN2", "qwen2"),
    ("smollm", "LLAMA_VOCAB_PRE_TYPE_SMOLLM", "smollm"),
]

# Prompt files run as one case each, special tokens parsed, the way
# `slm prompt --raw` / llama-server see them. Missing files are skipped
# with a note (the Llama long prompts arrive with PR #1490).
PROMPT_FILES = [
    "scripts/bench/prompts/llama32/p1.txt",
    "scripts/bench/prompts/llama32/p2.txt",
    "scripts/bench/prompts/llama32/p3.txt",
    "scripts/bench/prompts/llama32/L512.txt",
    "scripts/bench/prompts/llama32/L2048.txt",
    "scripts/bench/prompts/p1.txt",
    "scripts/bench/prompts/p2.txt",
    "scripts/bench/prompts/p3.txt",
    "scripts/bench/prompts/L512.txt",
    "scripts/bench/prompts/L2048.txt",
]

CHATML = "<|im_start|>{r}\n{c}<|im_end|>\n"
LLAMA3 = "<|start_header_id|>{r}<|end_header_id|>\n\n{c}<|eot_id|>"


def cases():
    """(name, mode, text) in a fixed order."""
    out = []

    def add(name, text, mode="plain"):
        out.append((name, mode, text))

    for rel in PROMPT_FILES:
        p = REPO / rel
        if not p.exists():
            print(f"note: {rel} not in this tree, skipped", file=sys.stderr)
            continue
        text = p.read_text(encoding="utf-8")
        tag = rel.replace("scripts/bench/prompts/", "").replace("/", "_").replace(".txt", "")
        add(f"prompt_{tag}", text, "special")
        # The same text with the special tokens as plain text.
        add(f"prompt_{tag}_plain", text)

    # Chat renderings in both templates, special tokens parsed.
    turns = [
        [("user", "Hi!")],
        [("system", "You are a helpful assistant."), ("user", "What is 2 + 2?")],
        [("user", "\nHello")],
        [("user", "\n\n\nHello there")],
        [("user", " Hi")],
        [("user", "    indented code")],
        [("user", "\r\nWindows line")],
        [("user", "   ")],
        [("user", "Hi  \n")],
        [("user", "翻译成中文: good morning\n\nThanks 😀")],
        [("user", "1234567 + 89 = ?")],
        [("system", "Be brief."), ("user", "Name a color."), ("assistant", "Blue."),
         ("user", "Another one, please.")],
    ]
    for i, t in enumerate(turns):
        add(f"chatml_{i}", "".join(CHATML.format(r=r, c=c) for r, c in t)
            + "<|im_start|>assistant\n", "special")
        add(f"llama3chat_{i}", "<|begin_of_text|>"
            + "".join(LLAMA3.format(r=r, c=c) for r, c in t)
            + "<|start_header_id|>assistant<|end_header_id|>\n\n", "special")

    # The earlier Qwen goldens' plain cases (slm-gen-goldens.py).
    basic = [
        "Hello, world! This is a test.",
        "the quick brown fox jumps over the lazy dog",
        "I'll say we've done it, don't you think? It's John's.",
        "IT'S DON'T WE'LL",
        "In 2024, 12345 people paid $3.14 each.",
        "0123456789",
        "wow!!! really??? (yes) [no] {maybe} ...---...",
        "End of line.\nNext line!\n\nAnother?\r\nDone",
        "a+b=c; x->y && z||w #define <tag/> @home ~/path",
        "https://example.com/a/b?q=1&r=2#frag",
        "a  b   c    d",
        "   leading spaces",
        "trailing spaces   ",
        "     ",
        " ",
        "col1\tcol2\t\tcol3\t",
        "\n\n\n",
        "\n",
        "one\r\ntwo\r\n\r\nthree",
        "x \n y  \n\n  z \t\n",
        "pneumonoultramicroscopicsilicovolcanoconiosis",
        "supercalifragilisticexpialidocious" * 3,
        "a" * 200,
        "9" * 64,
        "<|im_start|>user\nHi<|im_end|>\n",
        "<|begin_of_text|><|start_header_id|>user<|end_header_id|>\n\nHi<|eot_id|>",
    ]
    for i, t in enumerate(basic):
        add(f"basic_{i}", t)

    # Contractions: every suffix, every case, in context and not.
    for i, suf in enumerate(["s", "t", "re", "ve", "m", "ll", "d", "S", "T", "RE", "Re", "rE",
                             "VE", "M", "LL", "Ll", "lL", "D", "x", "", "r", "v", "l"]):
        add(f"contraction_{i}", f"it'{suf} and '{suf}x and IT'{suf}!")
    for i, t in enumerate([
        "don't can't won't shouldn't y'all ma'am o'clock rock'n'roll",
        "I'M HERE, YOU'RE THERE, WE'VE GONE, THEY'D GO, SHE'LL SEE",
        "'s 't 're 've 'm 'll 'd", "''s '''", "'", "'' '", "rock’n’roll it’s", "l'été c'est",
        "'S'T'RE", "a'\nb", "'1 '99", "x 's", "x  's",
    ]):
        add(f"contractions_{i}", t)

    # Digits.
    for n in range(1, 13):
        add(f"digits_{n}", "".join(str((k * 7 + 3) % 10) for k in range(n)))
        add(f"digits_sp_{n}", "x " + "5" * n + " y")
    for i, t in enumerate([
        "3.14159 2.71828 1.41421", "-42 +17 1e10 6.02e23 0x1F 0b1011 0o777",
        "1,234,567.89", "1 000 000", "$1,000.00 €2.50 £3 ¥400", "12:34:56 2026-12-08",
        "v1.2.3-rc4", "192.168.1.100:8080", "Call 555-0123 now", "ISBN 978-3-16-148410-0",
        "٠١٢٣٤٥٦٧٨٩", "۰۱۲۳۴۵", "०१२३४५६७८९", "０１２３４５６７８９", "¹²³ x² H₂O",
        "½ ¼ ¾ ⅓", "Ⅰ Ⅱ Ⅻ ⅰⅱ", "①②③", "1a2b3c4d", "a1234b", "12345678901234567890",
        "007", "1.", ".5", "100%", "50/50", "3x4=12", "#1 #22 #333 #4444",
    ]):
        add(f"numbers_{i}", t)

    # Whitespace: runs of each kind in front of each kind of char.
    pieces = [" ", "  ", "   ", "\t", "\t\t", "\n", "\n\n", "\r\n", " \n", "\n ", " \t ",
              "\n\n\n", "\r", " ", "　", "  \n  "]
    follow = ["x", "1", "!", "", "é", "中"]
    for i, ws in enumerate(pieces):
        for j, f in enumerate(follow):
            add(f"ws_{i}_{j}", "a" + ws + f)
    for i, t in enumerate([
        " x", "a b", "           ",
        "a b c", "x y z", " a", "a\u0085b", "a\u000bb\u000cc",
        "a​b", "﻿hello", "a᠎b", "　　x", "   x", "\t \t\nx",
    ]):
        add(f"unicode_ws_{i}", t)

    # Code.
    code = [
        "def f(x):\n    return x * 2  # double\n",
        "for (int i = 0; i < n; ++i) {\n\tsum += a[i];\n}\n",
        "fn main() {\n    let v: Vec<u32> = (0..10).collect();\n    println!(\"{v:?}\");\n}\n",
        "{\"key\": [1, 2, 3], \"nested\": {\"a\": null, \"b\": true}}",
        "<div class=\"x\"><a href='/p?q=1'>link</a></div>",
        "SELECT id, name FROM users WHERE age >= 21 ORDER BY name;",
        "if [ -f \"$HOME/.bashrc\" ]; then . ~/.bashrc; fi",
        "x = re.compile(r'^\\s*(\\d+)\\.(\\w+)$')",
        "printf(\"%d\\n\", x);  // \\t tab \\\\ backslash",
        "    indented\n        more\n\tmixed\n",
        "a->b; c::d; e=>f; g|>h; i?.j; k ?? l",
        "#include <stdio.h>\n#define MAX(a,b) ((a)>(b)?(a):(b))\n",
        "const x = `template ${a + b} literal`;",
        "@decorator\nclass A(B, metaclass=M):\n    pass\n",
        "// comment\n/* block\n * comment */\n",
        "mov x0, #0x80000000\nldr x1, [x0, #8]!\n",
        "    \n\n    \n",
        "if(x){y();}else{z();}",
        "key: value\nlist:\n  - a\n  - b\n",
        "diff --git a/f b/f\n--- a/f\n+++ b/f\n@@ -1,3 +1,4 @@\n",
    ]
    for i, t in enumerate(code):
        add(f"code_{i}", t)

    # Unicode scripts, marks, symbols.
    uni = [
        "café naïve Zürich résumé señor", "Привет, мир! Как дела?", "Καλημέρα κόσμε",
        "مرحبا بالعالم", "שלום עולם", "नमस्ते दुनिया", "你好，世界！今天天气很好。",
        "こんにちは世界、カタカナ漢字", "안녕하세요 세계", "é ä ñ", "a b c　d",
        "GPT-4o和Qwen2.5比较，score=0.95!", "ภาษาไทย", "ქართული", "Հայերեն", "தமிழ்",
        "বাংলা", "ગુજરાતી", "ಕನ್ನಡ", "മലയാളം", "සිංහල", "ລາວ", "ខ្មែរ", "မြန်မာ",
        "አማርኛ", "ᚠᚢᚦᚨᚱᚲ", "𝔘𝔫𝔦𝔠𝔬𝔡𝔢 𝕄𝕒𝕥𝕙", "ﬁ ﬂ ﬀ", "Ⓐⓑⓒ", "™ © ® ° ± × ÷",
        "← → ↑ ↓ ⇒ ∀ ∃ ∈ ∑ ∫ √ ∞ ≠ ≤", "€$£¥₹₿", "«quoted» „German“ “curly” ‘single’",
        "—dash– and … ellipsis", "áèô", "é́́",
        "क्ष", "Z͑͠a͢l͟g͡o", "İstanbul ıi ǅ ǈ",
        "ß ẞ ſ", "ǅungla", "a‍b‌c", "‏‎RTL marks", "͸͹x",
        "", "\U000f0000", "\U0010fffd", "��", "￿",
        "Ꙭ ꙮ", "𐌰𐌱𐌲", "𓀀𓀁", "😀", "­ soft hyphen",
    ]
    for i, t in enumerate(uni):
        add(f"unicode_{i}", t)

    # Emoji.
    emoji = [
        "smile 😀 family 👨‍👩‍👧 flag 🇺🇸 end", "👍🏽 👍🏿 👋🏻", "🏳️‍🌈 🏴‍☠️", "1️⃣ #️⃣ *️⃣",
        "❤️ ❤ ♥️", "🇬🇧🇫🇷🇩🇪🇯🇵", "👩🏽‍💻 🧑‍🚀", "🙂🙃😉😊", "text😀text", "😀 😀  😀",
        "🎉🎉🎉", "☺ ☹ ✌️", "🫠🫡🫶", "𝟘𝟙𝟚",
    ]
    for i, t in enumerate(emoji):
        add(f"emoji_{i}", t)

    # Seeded random mixes of the characters the splits treat differently.
    alphabet = (list("aZé中ß") + list("0123٣") + list(" \t\n\r") + list("'.,!?-_/\\\"<>|")
                + [" ", "　", "́", "😀", "👍🏽", "‍", "͸", "s", "t",
                   "ll", "re", "  ", "\n\n", "123456"])
    rng = random.Random(1486)
    for i in range(160):
        n = rng.randint(1, 24)
        add(f"random_{i}", "".join(rng.choice(alphabet) for _ in range(n)))
    return out


def run(*args, **kw):
    return subprocess.run([str(a) for a in args], check=True, **kw)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def gguf_pre(path):
    """tokenizer.ggml.pre of a GGUF, read with gguf-py from the llama.cpp tree."""
    import gguf  # noqa: PLC0415 (path set up in main)
    return gguf.GGUFReader(str(path)).fields["tokenizer.ggml.pre"].contents()


def extract_vocab(model, out_path):
    """Tokenizer metadata of `model`, no tensors, as slm-gen-goldens.py does
    for Qwen."""
    import gguf  # noqa: PLC0415
    r = gguf.GGUFReader(str(model))
    f = r.fields
    arch = f["general.architecture"].contents()
    w = gguf.GGUFWriter(str(out_path), arch)
    w.add_name(f"{model.name} tokenizer only")
    w.add_tokenizer_model(f["tokenizer.ggml.model"].contents())
    w.add_tokenizer_pre(f["tokenizer.ggml.pre"].contents())
    w.add_token_list(f["tokenizer.ggml.tokens"].contents())
    w.add_token_types(f["tokenizer.ggml.token_type"].contents())
    w.add_token_merges(f["tokenizer.ggml.merges"].contents())
    for key, add in [("bos", w.add_bos_token_id), ("eos", w.add_eos_token_id),
                     ("unknown", w.add_unk_token_id), ("padding", w.add_pad_token_id)]:
        field = f.get(f"tokenizer.ggml.{key}_token_id")
        if field is not None:
            add(int(field.contents()))
    w.write_header_to_file()
    w.write_kv_data_to_file()
    w.write_tensors_to_file()
    w.close()


def regexes_for(llama, pre_type):
    """The regex_exprs llm_tokenizer_bpe uses for `pre_type`, read from the
    tree's src/llama-vocab.cpp so they cannot drift from the build."""
    src = (llama / "src" / "llama-vocab.cpp").read_text()
    at = src.index(f"case {pre_type}:", src.index("struct llm_tokenizer_bpe"))
    start = src.index("regex_exprs = {", at)
    end = src.index("};", start)
    lits = []
    for line in src[start:end].splitlines()[1:]:
        line = line.strip()
        if line.startswith("//") or not line.startswith('"'):
            continue
        lit = line[1:line.rindex('"')]
        lits.append(lit.encode().decode("unicode_escape"))
    if not lits:
        raise SystemExit(f"no regexes found for {pre_type}")
    return lits


def build_driver(llama, tmp):
    exe = Path(tmp) / "slm-tokenizer-driver"
    bin_dir = llama / "build" / "bin"
    run("g++", "-std=c++17", "-O2", DRIVER_SRC, "-o", exe, f"-I{llama}/include",
        f"-I{llama}/ggml/include", f"-L{bin_dir}", "-lllama", "-lggml-base", "-lggml",
        f"-Wl,-rpath,{bin_dir}")
    return exe


def driver_ids(driver, model, items):
    """llama_tokenize ids for (mode, text) items, one driver process."""
    inp = "".join(f"{m} {t.encode().hex()}\n" for m, t in items)
    out = run(driver, "ids", model, input=inp, capture_output=True, text=True).stdout
    lines = out.split("\n")[:-1]
    assert len(lines) == len(items), (len(lines), len(items))
    return [[int(x) for x in ln.split(",")] if ln else [] for ln in lines]


def driver_chunks(driver, regexes, texts):
    inp = "".join(t.encode().hex() + "\n" for t in texts)
    out = run(driver, "chunks", *regexes, input=inp, capture_output=True, text=True).stdout
    lines = out.split("\n")[:-1]
    assert len(lines) == len(texts)
    return [[bytes.fromhex(h).decode() for h in ln.split(",")] if ln else [] for ln in lines]


def cli_ids(llama, model, mode, text, tmp):
    p = Path(tmp) / "tok.txt"
    p.write_bytes(text.encode())
    args = [llama / "build/bin/llama-tokenize", "-m", model, "--ids", "--log-disable",
            "--no-bos", "--no-escape", "-f", p]
    if mode == "plain":
        args.append("--no-parse-special")
    out = run(*args, capture_output=True, text=True).stdout.strip().strip("[]").strip()
    return [int(x) for x in out.split(",")] if out else []


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--llama-cpp", type=Path, required=True)
    for key, _, _ in MODELS:
        ap.add_argument(f"--{key}", type=Path, required=True)
    ap.add_argument("--cli-sample", type=int, default=10,
                    help="check every Nth case against the llama-tokenize binary")
    args = ap.parse_args()
    llama = args.llama_cpp.absolute()
    sys.path.insert(0, str(llama / "gguf-py"))

    commit = run("git", "-c", "safe.directory=*", "-C", llama, "rev-parse", "HEAD", capture_output=True,
                 text=True).stdout.strip()
    describe = run("git", "-c", "safe.directory=*", "-C", llama, "describe", "--tags", "--always", "--dirty",
                   capture_output=True, text=True).stdout.strip()
    version = run(llama / "build/bin/llama-tokenize", "--version", capture_output=True,
                  text=True)
    version = (version.stdout + version.stderr).strip().splitlines()[0]

    corpus = cases()
    names = [n for n, _, _ in corpus]
    assert len(names) == len(set(names)), "duplicate case names"
    for n, _, t in corpus:
        assert "\t" not in n and t.encode().decode() == t

    with tempfile.TemporaryDirectory() as tmp:
        driver = build_driver(llama, tmp)
        ids = {}
        chunks = {}
        header_models = []
        for key, pre_type, want_pre in MODELS:
            model = getattr(args, key).resolve()
            pre = gguf_pre(model)
            if pre != want_pre:
                raise SystemExit(f"{model.name}: tokenizer.ggml.pre {pre!r}, expected {want_pre!r}")
            header_models.append(f"# model {key}: {model.name} sha256 {sha256(model)} "
                                 f"tokenizer.ggml.pre {pre}")
            ids[key] = driver_ids(driver, model, [(m, t) for _, m, t in corpus])
            regexes = regexes_for(llama, pre_type)
            header_models.append(f"# regexes {key} ({pre_type}): "
                                 + " ".join(repr(r) for r in regexes))
            chunks[key] = driver_chunks(driver, regexes, [t for _, _, t in corpus])
            # Chunks must cover the text, and (plain cases) give the same
            # ids one at a time as the whole text does.
            per_chunk = driver_ids(driver, model, [("plain", c) for i, (_, m, _) in
                                                   enumerate(corpus) if m == "plain"
                                                   for c in chunks[key][i]])
            k = 0
            for i, (name, mode, text) in enumerate(corpus):
                assert "".join(chunks[key][i]) == text, (key, name)
                if mode != "plain":
                    continue
                joined = []
                for _ in chunks[key][i]:
                    joined += per_chunk[k]
                    k += 1
                if joined != ids[key][i]:
                    raise SystemExit(f"{key} {name}: chunk-by-chunk ids differ from the whole")
            # The driver against the llama-tokenize binary.
            sample = [i for i in range(len(corpus))
                      if corpus[i][1] == "special" or i % args.cli_sample == 0]
            for i in sample:
                _, mode, text = corpus[i]
                got = cli_ids(llama, model, mode, text, tmp)
                if got != ids[key][i]:
                    raise SystemExit(f"{key} {corpus[i][0]}: llama-tokenize {got} "
                                     f"!= driver {ids[key][i]}")
            print(f"{key}: {len(corpus)} cases, {len(sample)} checked against llama-tokenize",
                  file=sys.stderr)
            if key == "smollm":
                # The vocab-only fixture must tokenize as the whole model does.
                extract_vocab(model, SMOLLM_VOCAB)
                fixture = driver_ids(driver, SMOLLM_VOCAB, [(m, t) for _, m, t in corpus])
                if fixture != ids[key]:
                    raise SystemExit("smollm_vocab.gguf tokenizes differently from the model")
                header_models.append(f"# smollm_vocab.gguf: tokenizer metadata of {model.name}, "
                                     f"sha256 {sha256(SMOLLM_VOCAB)}, same ids on every case")

    def j(xs):
        return ",".join(map(str, xs))

    def jc(cs):
        return ",".join(c.encode().hex() for c in cs)

    lines = [
        "# Generated by scripts/tools/slm-gen-tokenizer-corpus.py; do not edit (#1486).",
        f"# llama.cpp {commit} ({describe}); llama-tokenize --version: {version}",
        "# ids: llama_tokenize(add_special=false, parse_special=mode==special), as",
        "#   llama-tokenize --no-bos --no-escape [--no-parse-special] prints them",
        "# chunks: unicode_regex_split(text, regexes, byte_encode=false)",
        *header_models,
        "# columns: name, mode, text (hex UTF-8), then per model in the order llama3,",
        "#   qwen2, smollm: ids (comma separated), chunks (hex, comma separated)",
    ]
    for i, (name, mode, text) in enumerate(corpus):
        row = [name, mode, text.encode().hex()]
        for key, _, _ in MODELS:
            row += [j(ids[key][i]), jc(chunks[key][i])]
        lines.append("\t".join(row))
    OUT.write_text("\n".join(lines) + "\n")
    print(f"wrote {OUT.relative_to(REPO)}: {len(corpus)} cases, llama.cpp {commit}",
          file=sys.stderr)


if __name__ == "__main__":
    main()
