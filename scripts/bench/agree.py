#!/usr/bin/env python3
"""Greedy-output agreement against llama.cpp (D1 output check).

usage: agree.py <reference server-probs.jsonl> <other> [<other> ...]

The reference is llama-server's top-2 run (llm_http_bench.py with N_PROBS=2):
per prompt, 256 greedy tokens with each token's bytes and the top-2
log-probabilities. An <other> is either
  - another llm_http_bench.py jsonl (Ollama), compared per prompt file name;
  - an slmos_shell.py log: the text each `slm prompt ... @<file>` printed
    before its `[slm]` summary line (first run per prompt per file).
Prompt files are matched by base name, ignoring a `.nobos` infix.

For each pair it reports, in reference tokens:
  agree      tokens matching from the start (byte-exact) before the first
             divergence; 256/256 means identical output
  diverge    the first step (0-based) whose reference token bytes do not
             prefix the other output's remaining bytes, or '-'
  margin     reference top-1 minus top-2 log-probability at that step,
             which is the logit margin (softmax shifts both logits by the
             same constant); a small margin means a near-tie
  min_margin the smallest margin over the agreed prefix
SLM-OS prints \\n as CR LF on the shell; CR is dropped before comparing.
"""
import json
import os
import re
import sys


def key(p):
    return os.path.basename(p).replace('.nobos', '')


def load_ref(path):
    ref = {}
    for line in open(path):
        d = json.loads(line)
        toks = []
        for chunk in d['probs']:
            for t in (chunk if isinstance(chunk, list) else [chunk]):
                tl = t['top_logprobs']
                m = tl[0]['logprob'] - tl[1]['logprob'] if len(tl) > 1 else None
                toks.append((bytes(t['bytes']), m))
        ref[key(d['prompt'])] = toks
    return ref


def load_other(path):
    out = {}
    if path.endswith('.jsonl'):
        for line in open(path):
            d = json.loads(line)
            out.setdefault(key(d['prompt']), d['text'].encode('utf-8'))
        return out
    cmd = re.compile(r'^===== \S+ cmd: slm prompt 0 --raw --max \d+ @(\S+)')
    cur, buf, echo = None, [], False
    for line in open(path, 'rb'):
        s = line.decode('utf-8', 'replace')
        m = cmd.match(s)
        if m:
            cur, buf, echo = key(m.group(1)), [], True
            continue
        if cur is None:
            continue
        if echo:            # the shell's echo of the command line
            echo = False
            continue
        if s.startswith('[slm] ') or s.startswith('===== '):
            # only a prompt that finished (its [slm] summary line) counts;
            # a refused or failed prompt ends at the next ===== marker
            if cur not in out and s.startswith('[slm] '):
                out[cur] = b''.join(buf).replace(b'\r', b'').rstrip(b'\n')
            cur = None
            continue
        buf.append(line)
    return out


def compare(ref, other):
    pos, mins = 0, None
    for i, (b, m) in enumerate(ref):
        if other[pos:pos + len(b)] != b:
            if len(other) - pos < len(b) and b.startswith(other[pos:]):
                return i, 'end', mins     # other output ended here: truncated
            return i, m, mins
        pos += len(b)
        if m is not None:
            mins = m if mins is None else min(mins, m)
    return None, None, mins


ref = load_ref(sys.argv[1])
print(f'reference {sys.argv[1]}: prompts {sorted(ref)}')
for o in sys.argv[2:]:
    oth = load_other(o)
    for p in sorted(ref):
        if p not in oth:
            continue
        step, m, mins = compare(ref[p], oth[p])
        n = len(ref[p])
        agree = n if step is None else step
        if m == 'end':
            print(f'{os.path.basename(o)} {p}: agree {agree}/{n} truncated (output ended, no divergence)')
            continue
        print(f'{os.path.basename(o)} {p}: agree {agree}/{n} diverge {"-" if step is None else step} '
              f'margin {"-" if m is None else f"{m:.3f}"} '
              f'min_margin {"-" if mins is None else f"{mins:.3f}"}')
