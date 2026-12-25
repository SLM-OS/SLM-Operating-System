#!/usr/bin/env python3
"""Cut the prompts of ../METHOD-lengths.md on the host, before any boot.

usage: lengths_prompts.py <llama-tokenize> <qwen.gguf> <llama.gguf>     (vocabulary-only files do)

The document and chat templates of scripts/bench/bench_prompts.py, cut to exactly n tokens.
At the lengths of the main benchmark its own prompt files are copied. Llama prompts exist
twice: <n>.txt with the literal <|begin_of_text|> for SLM-OS, <n>.nobos.txt for the server,
which adds that token itself."""
import ast
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '../../../../..'))
sys.path.insert(0, os.path.join(REPO, 'scripts/bench'))
import bench_prompts as bp  # noqa: E402

LENGTHS = [32, 64, 65, 66, 80, 96, 100, 127, 128, 129, 130, 160, 192, 193, 256, 257, 300, 512, 513, 1000, 2048, 2049]
MAIN = {('qwen', 64): 'p1', ('qwen', 512): 'L512', ('qwen', 2048): 'L2048',
        ('llama', 66): 'llama32/p1', ('llama', 512): 'llama32/L512', ('llama', 2048): 'llama32/L2048'}
OUT = os.path.join(HERE, '../lengths/prompts')


def main():
    tool, vocab = sys.argv[1], dict(qwen=sys.argv[2], llama=sys.argv[3])
    env = dict(os.environ, LD_LIBRARY_PATH=os.path.dirname(tool))

    def count(model, text):
        with tempfile.NamedTemporaryFile('w', encoding='utf-8') as f:
            f.write(text)
            f.flush()
            r = subprocess.run([tool, '-m', vocab[model], '-f', f.name, '--no-bos', '--no-escape', '--ids', '--log-disable'],
                               env=env, capture_output=True, text=True, check=True)
        return len(ast.literal_eval(r.stdout.strip()))
    words = open(f'{REPO}/scripts/bench/prompts/source.txt', encoding='utf-8').read().split()
    for model, head, tail in (('qwen', bp.HEAD, bp.TAIL), ('llama', bp.LLAMA3_HEAD, bp.LLAMA3_TAIL)):
        for n in LENGTHS:
            path = f'{OUT}/{model}-{n}.txt'
            if (model, n) in MAIN:
                shutil.copyfile(f'{REPO}/scripts/bench/prompts/{MAIN[model, n]}.txt', path)
            else:
                lo, hi = 0, len(words)
                while lo < hi:
                    mid = (lo + hi + 1) // 2
                    lo, hi = (mid, hi) if count(model, head + ' '.join(words[:mid]) + tail) <= n else (lo, mid - 1)
                body = ' '.join(words[:lo])
                body += ' a' * (n - count(model, head + body + tail))
                open(path, 'w', encoding='utf-8').write(head + body + tail)
            text = open(path, encoding='utf-8').read()
            got = count(model, text)
            if got != n:
                raise SystemExit(f'{path}: {got} tokens')
            if model == 'llama':
                open(path.replace('.txt', '.nobos.txt'), 'w', encoding='utf-8').write(text.removeprefix(bp.LLAMA3_BOS))
            print(model, n, 'ok', 'main benchmark' if (model, n) in MAIN else '')


if __name__ == '__main__':
    main()
