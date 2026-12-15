#!/usr/bin/env python3
"""Build the D1 long prompts (exact token counts) and their SLM-OS shell chunks.

usage: bench_prompts.py [--chat llama3] <tokenize-url> <source.txt> <out-dir> <n_tokens> [<n_tokens> ...]

<tokenize-url> is a llama-server base URL (POST /tokenize, same GGUF as every
runtime). Each prompt is pre-rendered ChatML in the bench/475 shape:

    <|im_start|>system\\nYou are a helpful assistant.<|im_end|>\\n<|im_start|>user\\n
    Summarize the following document in five sentences.\\n\\n<source words...><|im_end|>\\n
    <|im_start|>assistant\\n

with as many source words as make the whole prompt exactly <n_tokens> tokens
(words are added one at a time; if one word overshoots, characters of a filler
word are tried). Writes <out-dir>/L<n>.txt, and <out-dir>/L<n>.chunks/NN.txt:
the same bytes split before a space into pieces that fit one SLM-OS shell line
(slm prompt 0 --raw --max N "...", 1024 bytes, after \\n escaping), plus
L<n>.tokens.json (token count of the whole prompt and of each chunk).

--chat llama3 (Llama-3.2, #1468 follow-up): the same document and instruction
in the Llama 3 chat format of prompts/llama32/p1-p3:

    <|begin_of_text|><|start_header_id|>system<|end_header_id|>\n\nYou are a helpful
    assistant.<|eot_id|><|start_header_id|>user<|end_header_id|>\n\nSummarize the
    following document in five sentences.\n\n<source words...><|eot_id|>
    <|start_header_id|>assistant<|end_header_id|>\n\n

<n_tokens> counts the literal <|begin_of_text|> (SLM-OS adds no BOS, so it gets
L<n>.txt as is). L<n>.nobos.txt is the same text without it, for llama-server
and Ollama, which add BOS themselves: the same <n_tokens> tokens reach every
runtime. The --tokenize-url server must run the Llama GGUF.
"""
import json
import os
import sys
import urllib.request

HEAD = ('<|im_start|>system\nYou are a helpful assistant.<|im_end|>\n<|im_start|>user\n'
        'Summarize the following document in five sentences.\n\n')
TAIL = '<|im_end|>\n<|im_start|>assistant\n'
LLAMA3_BOS = '<|begin_of_text|>'
LLAMA3_HEAD = (LLAMA3_BOS + '<|start_header_id|>system<|end_header_id|>\n\n'
               'You are a helpful assistant.<|eot_id|><|start_header_id|>user<|end_header_id|>\n\n'
               'Summarize the following document in five sentences.\n\n')
LLAMA3_TAIL = '<|eot_id|><|start_header_id|>assistant<|end_header_id|>\n\n'
CHUNK_BYTES = 900  # escaped payload; leaves room for the verb and quotes


def ntok(url, text):
    req = urllib.request.Request(url.rstrip('/') + '/tokenize',
                                 data=json.dumps({'content': text, 'add_special': False,
                                                  'parse_special': True}).encode(),
                                 headers={'Content-Type': 'application/json'})
    with urllib.request.urlopen(req, timeout=60) as r:
        return len(json.load(r)['tokens'])


def escaped_len(s):
    return len(s.replace('\\', '\\\\').replace('\n', '\\n').replace('"', '\\"').encode())


def build(url, words, n, head=HEAD, tail=TAIL):
    lo, hi = 1, len(words)
    while lo < hi:  # largest word count with tokens <= n
        mid = (lo + hi + 1) // 2
        if ntok(url, head + ' '.join(words[:mid]) + tail) <= n:
            lo = mid
        else:
            hi = mid - 1
    body = ' '.join(words[:lo])
    for _ in range(64):  # top up with short pieces until exact
        t = ntok(url, head + body + tail)
        if t == n:
            return head + body + tail
        if t > n:
            break
        body += ' a'
    raise SystemExit(f'could not hit exactly {n} tokens (at {t})')


def chunks(text):
    out, cur = [], ''
    for i, piece in enumerate(text.split(' ')):
        piece = piece if i == 0 else ' ' + piece
        if cur and escaped_len(cur + piece) > CHUNK_BYTES:
            out.append(cur)
            cur = piece
        else:
            cur += piece
    out.append(cur)
    assert ''.join(out) == text
    return out


def main():
    args = sys.argv[1:]
    llama3 = args[:2] == ['--chat', 'llama3']
    if llama3:
        args = args[2:]
    url, src, outdir = args[:3]
    words = open(src, encoding='utf-8').read().split()
    os.makedirs(outdir, exist_ok=True)
    for n in map(int, args[3:]):
        if llama3:
            text = build(url, words, n, LLAMA3_HEAD, LLAMA3_TAIL)
            nobos = text[len(LLAMA3_BOS):]
            open(f'{outdir}/L{n}.nobos.txt', 'w', encoding='utf-8').write(nobos)
        else:
            text = build(url, words, n)
        open(f'{outdir}/L{n}.txt', 'w', encoding='utf-8').write(text)
        cdir = f'{outdir}/L{n}.chunks'
        os.makedirs(cdir, exist_ok=True)
        cs = chunks(text)
        counts = []
        for i, c in enumerate(cs):
            open(f'{cdir}/{i:02d}.txt', 'w', encoding='utf-8').write(c)
            counts.append(ntok(url, c))
        info = {'tokens': ntok(url, text), 'chunks': len(cs), 'chunk_tokens': counts,
                'sum_chunk_tokens': sum(counts)}
        json.dump(info, open(f'{outdir}/L{n}.tokens.json', 'w'), indent=1)
        print(n, info)


if __name__ == '__main__':
    main()
