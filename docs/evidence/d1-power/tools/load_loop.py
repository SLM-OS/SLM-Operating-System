#!/usr/bin/env python3
"""Repeat one prompt back to back against llama-server or Ollama for a fixed
time; runs on the board. Request bodies are scripts/bench/llm_http_bench.py's.

usage: load_loop.py llama|ollama <url> <prompt-file> <out.jsonl> <seconds> [n_predict]
One JSON line per request, with board-clock epoch times. Request 1 is warm-up;
the loop stops at the first request end >= <seconds> after request 2 starts."""
import json
import os
import sys
import time
import urllib.request

backend, url, pf, out, secs = sys.argv[1:6]
n = int(sys.argv[6]) if len(sys.argv) > 6 else 256
text = open(pf, encoding='utf-8').read()
if backend == 'llama':
    ep, body = '/completion', {
        'prompt': text, 'n_predict': n, 'temperature': 0.0, 'seed': 1, 'ignore_eos': True,
        'cache_prompt': False, 'stream': True, 'n_probs': 0, 'samplers': ['top_k'], 'top_k': 1}
else:
    ep, body = '/api/generate', {
        'model': os.environ.get('MODEL', 'qwen2.5-1.5b-d1'), 'prompt': text, 'raw': True,
        'stream': True, 'keep_alive': -1,
        'options': {'temperature': 0.0, 'seed': 1, 'top_k': 1, 'num_ctx': 4096, 'num_predict': n}}
data = json.dumps(body).encode()
t2 = None
r = 0
with open(out, 'w') as f:
    while t2 is None or time.time() - t2 < float(secs):
        r += 1
        t0 = time.time()
        if r == 2:
            t2 = t0
        first = last = None
        req = urllib.request.Request(url + ep, data=data, headers={'Content-Type': 'application/json'})
        with urllib.request.urlopen(req, timeout=900) as h:
            for raw in h:
                line = raw.decode('utf-8', 'replace').strip()
                if line.startswith('data: '):
                    line = line[6:]
                if not line or line == '[DONE]':
                    continue
                last = json.loads(line)
                if first is None and last.get('content', last.get('response')):
                    first = time.time()
                if last.get('stop') or last.get('done'):
                    break
        t1 = time.time()
        if backend == 'llama':
            tm = last['timings']
            rec = {'prompt_n': tm['prompt_n'], 'prompt_ms': tm['prompt_ms'],
                   'tokens': tm['predicted_n'], 'decode_ms': tm['predicted_ms']}
        else:
            rec = {'prompt_n': last.get('prompt_eval_count'),
                   'prompt_ms': (last.get('prompt_eval_duration') or 0) / 1e6,
                   'tokens': last['eval_count'], 'decode_ms': last['eval_duration'] / 1e6}
        rec.update(req=r, t_start=t0, t_first=first, t_end=t1)
        f.write(json.dumps(rec) + '\n')
        f.flush()
