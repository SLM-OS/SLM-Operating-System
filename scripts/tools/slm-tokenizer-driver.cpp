// slm-tokenizer-driver: llama.cpp's token ids and pre-tokenizer chunks for
// the tokenizer corpus (#1486).
//
// Everything this prints comes from upstream llama.cpp, never from SLM-OS
// code, so scripts/fixtures/slm/tokenizer_corpus.tsv is an external
// reference. scripts/tools/slm-gen-tokenizer-corpus.py builds and drives it.
//
//   slm-tokenizer-driver ids <model.gguf>
//       stdin: one case per line, "<mode> <hex UTF-8>", mode "plain" (special
//       token text stays text) or "special" (special tokens parsed). stdout:
//       one line per case, the ids as llama_tokenize() returns them with
//       add_special = false (no BOS), comma separated. The vocabulary is
//       loaded once, vocab_only, as llama-tokenize does.
//   slm-tokenizer-driver chunks <regex> [<regex> ...]
//       stdin: one hex UTF-8 string per line. stdout: one line per string,
//       llama.cpp's unicode_regex_split() of it under those regexes (in
//       order, as llm_tokenizer_bpe applies its regex_exprs), each chunk as
//       hex, comma separated. Raw bytes (byte_encode = false).

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "llama.h"

// Exported by libllama (src/unicode.h), not in a public header.
std::vector<std::string> unicode_regex_split(const std::string & text,
                                             const std::vector<std::string> & regex_exprs,
                                             bool byte_encode);

static std::string unhex(const std::string & h) {
    std::string out;
    for (size_t i = 0; i + 1 < h.size(); i += 2) {
        out.push_back((char) std::strtol(h.substr(i, 2).c_str(), nullptr, 16));
    }
    return out;
}

static std::string hex(const std::string & s) {
    static const char * d = "0123456789abcdef";
    std::string out;
    for (unsigned char c : s) {
        out.push_back(d[c >> 4]);
        out.push_back(d[c & 15]);
    }
    return out;
}

static void quiet(ggml_log_level, const char *, void *) {}

int main(int argc, char ** argv) {
    if (argc >= 3 && std::string(argv[1]) == "ids") {
        llama_log_set(quiet, nullptr);
        llama_backend_init();
        llama_model_params mp = llama_model_default_params();
        mp.vocab_only = true;
        llama_model * model = llama_model_load_from_file(argv[2], mp);
        if (!model) {
            std::fprintf(stderr, "cannot load %s\n", argv[2]);
            return 1;
        }
        const llama_vocab * vocab = llama_model_get_vocab(model);
        std::string line;
        while (std::getline(std::cin, line)) {
            size_t sp = line.find(' ');
            std::string mode = line.substr(0, sp);
            std::string text = sp == std::string::npos ? "" : unhex(line.substr(sp + 1));
            if (mode != "plain" && mode != "special") {
                std::fprintf(stderr, "bad mode %s\n", mode.c_str());
                return 1;
            }
            std::vector<llama_token> ids(text.size() + 16);
            int n = llama_tokenize(vocab, text.data(), (int) text.size(), ids.data(),
                                   (int) ids.size(), false, mode == "special");
            if (n < 0) {
                ids.resize(-n);
                n = llama_tokenize(vocab, text.data(), (int) text.size(), ids.data(),
                                   (int) ids.size(), false, mode == "special");
            }
            if (n < 0) {
                std::fprintf(stderr, "llama_tokenize failed\n");
                return 1;
            }
            for (int i = 0; i < n; i++) {
                std::printf(i ? ",%d" : "%d", ids[i]);
            }
            std::printf("\n");
        }
        llama_model_free(model);
        return 0;
    }
    if (argc >= 3 && std::string(argv[1]) == "chunks") {
        std::vector<std::string> regexes(argv + 2, argv + argc);
        std::string line;
        while (std::getline(std::cin, line)) {
            std::vector<std::string> words = unicode_regex_split(unhex(line), regexes, false);
            for (size_t i = 0; i < words.size(); i++) {
                std::printf(i ? ",%s" : "%s", hex(words[i]).c_str());
            }
            std::printf("\n");
        }
        return 0;
    }
    std::fprintf(stderr, "usage: %s ids <model.gguf> | chunks <regex>...\n", argv[0]);
    return 2;
}
