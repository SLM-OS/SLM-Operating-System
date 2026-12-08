#!/usr/bin/env python3
"""Build the D1 long prompts (exact token counts) and their SLM-OS shell chunks.

usage: bench_prompts.py <tokenize-url> <source.txt> <out-dir> <n_tokens> [<n_tokens> ...]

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
"""
import json
import os
import sys
import urllib.request

HEAD = ('<|im_start|>system\nYou are a helpful assistant.<|im_end|>\n<|im_start|>user\n'
        'Summarize the following document in five sentences.\n\n')
TAIL = '<|im_end|>\n<|im_start|>assistant\n'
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


def build(url, words, n):
    lo, hi = 1, len(words)
    while lo < hi:  # largest word count with tokens <= n
        mid = (lo + hi + 1) // 2
        if ntok(url, HEAD + ' '.join(words[:mid]) + TAIL) <= n:
            lo = mid
        else:
            hi = mid - 1
    body = ' '.join(words[:lo])
    for _ in range(64):  # top up with short pieces until exact
        t = ntok(url, HEAD + body + TAIL)
        if t == n:
            return HEAD + body + TAIL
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
    url, src, outdir = sys.argv[1:4]
    words = open(src, encoding='utf-8').read().split()
    os.makedirs(outdir, exist_ok=True)
    for n in map(int, sys.argv[4:]):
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
