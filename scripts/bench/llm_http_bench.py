#!/usr/bin/env python3
"""Time raw-prompt completions against llama-server or Ollama (stdlib only).

usage: llm_http_bench.py <backend> <url> <out.jsonl> <runs> <n_predict> <prompt> [<prompt> ...]
  backend   llama  -> POST <url>/completion  (llama.cpp llama-server)
            ollama -> POST <url>/api/generate (raw: true)
  runs      runs per prompt, run 1 is kept in the file but marked warm=false
  n_predict tokens to generate (llama: ignore_eos=true, so exactly n_predict;
            Ollama has no ignore_eos, so a run may stop at EOS: eval_count says)
  prompt    file holding the pre-rendered ChatML prompt (bench/475/prompts/*)

Env: N_PROBS (default 0): ask for the top-N token probabilities (text runs),
     NUM_CTX (default 4096), MODEL (Ollama model name, default qwen2.5-1.5b-d1),
     SEED (default 1).

One JSON line per run: backend, prompt file, run index, warm flag, client wall
TTFT (request sent -> first streamed token, ms), wall total, the server's own
timings (llama: prompt_n/prompt_ms/predicted_n/predicted_ms; ollama:
prompt_eval_count/prompt_eval_duration/eval_count/eval_duration/load_duration),
decode tok/s from the server's timings, the generated text, and the per-token
top-N probabilities when N_PROBS > 0. Sampling is greedy: temperature 0.
"""
import json
import os
import sys
import time
import urllib.request


def stream(url, body):
    req = urllib.request.Request(url, data=json.dumps(body).encode(),
                                 headers={'Content-Type': 'application/json'})
    t0 = time.perf_counter()
    first = None
    chunks = []
    with urllib.request.urlopen(req, timeout=900) as r:
        for raw in r:
            line = raw.decode('utf-8', 'replace').strip()
            if not line:
                continue
            if line.startswith('data: '):
                line = line[6:]
            if line == '[DONE]':
                break
            obj = json.loads(line)
            piece = obj.get('content', obj.get('response', ''))
            if first is None and piece:
                first = time.perf_counter()
            chunks.append(obj)
            if obj.get('stop') or obj.get('done'):
                break
    t1 = time.perf_counter()
    return t0, first, t1, chunks


def main():
    backend, url, out, runs, n_predict = sys.argv[1:6]
    runs, n_predict = int(runs), int(n_predict)
    prompts = sys.argv[6:]
    n_probs = int(os.environ.get('N_PROBS', '0'))
    num_ctx = int(os.environ.get('NUM_CTX', '4096'))
    seed = int(os.environ.get('SEED', '1'))
    model = os.environ.get('MODEL', 'qwen2.5-1.5b-d1')
    with open(out, 'a') as f:
        for p in prompts:
            text = open(p, encoding='utf-8').read()
            for r in range(1, runs + 1):
                if backend == 'llama':
                    body = {'prompt': text, 'n_predict': n_predict, 'temperature': 0.0,
                            'seed': seed, 'ignore_eos': True, 'cache_prompt': False,
                            'stream': True, 'n_probs': n_probs, 'samplers': ['top_k'],
                            'top_k': 1}
                    t0, first, t1, ch = stream(url.rstrip('/') + '/completion', body)
                    last = ch[-1]
                    tm = last.get('timings', {})
                    text_out = ''.join(c.get('content', '') for c in ch)
                    probs = [c.get('completion_probabilities') for c in ch
                             if c.get('completion_probabilities')] if n_probs else None
                    rec = {'prompt_n': tm.get('prompt_n'), 'prompt_ms': tm.get('prompt_ms'),
                           'predicted_n': tm.get('predicted_n'),
                           'predicted_ms': tm.get('predicted_ms'),
                           'decode_tok_s': tm.get('predicted_per_second'),
                           'tokens_predicted': last.get('tokens_predicted'),
                           'stop_type': last.get('stop_type')}
                else:
                    # Ollama reuses the KV cache of a matching prompt prefix
                    # (it still reports the full prompt_eval_count), and its
                    # llama-server runner also keeps a host-RAM prompt cache
                    # (8192 MiB, no Ollama setting turns it off). So: unload
                    # the model (keep_alive 0), then a 1-token request with an
                    # unrelated prompt, which reloads and warms it; the timed
                    # run then starts with nothing cached (as llama-server's
                    # cache_prompt=false and SLM-OS's slm reset do). The load
                    # is outside the timed request.
                    urllib.request.urlopen(urllib.request.Request(
                        url.rstrip('/') + '/api/generate',
                        data=json.dumps({'model': model, 'keep_alive': 0}).encode(),
                        headers={'Content-Type': 'application/json'}), timeout=120).read()
                    time.sleep(2)
                    stream(url.rstrip('/') + '/api/generate',
                           {'model': model, 'prompt': 'Hello', 'raw': True, 'stream': True,
                            'keep_alive': -1,
                            'options': {'temperature': 0.0, 'seed': seed, 'top_k': 1,
                                        'num_ctx': num_ctx, 'num_predict': 1}})
                    body = {'model': model, 'prompt': text, 'raw': True, 'stream': True,
                            'keep_alive': -1,
                            'options': {'temperature': 0.0, 'seed': seed, 'top_k': 1,
                                        'num_ctx': num_ctx, 'num_predict': n_predict}}
                    if n_probs:
                        body['logprobs'] = True
                        body['top_logprobs'] = n_probs
                    t0, first, t1, ch = stream(url.rstrip('/') + '/api/generate', body)
                    last = ch[-1]
                    text_out = ''.join(c.get('response', '') for c in ch)
                    probs = [c.get('logprobs') for c in ch if c.get('logprobs')] if n_probs else None
                    ec, ed = last.get('eval_count'), last.get('eval_duration')
                    rec = {'prompt_eval_count': last.get('prompt_eval_count'),
                           'prompt_eval_ms': (last.get('prompt_eval_duration') or 0) / 1e6,
                           'eval_count': ec, 'eval_ms': (ed or 0) / 1e6,
                           'load_ms': (last.get('load_duration') or 0) / 1e6,
                           'decode_tok_s': (ec / (ed / 1e9)) if ec and ed else None,
                           'done_reason': last.get('done_reason')}
                rec.update({'backend': backend, 'prompt': os.path.basename(p), 'run': r,
                            'warm': r > 1, 'n_predict': n_predict,
                            'date_utc': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
                            'wall_ttft_ms': (first - t0) * 1000 if first else None,
                            'wall_total_ms': (t1 - t0) * 1000, 'text': text_out})
                if probs is not None:
                    rec['probs'] = probs
                f.write(json.dumps(rec) + '\n')
                f.flush()
                print(f"{backend} {os.path.basename(p)} r{r}: ttft {rec['wall_ttft_ms']:.1f} ms "
                      f"decode {rec['decode_tok_s']}", flush=True)


if __name__ == '__main__':
    main()
