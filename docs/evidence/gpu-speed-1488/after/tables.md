# Final measurement, 2026-12-23, jetson-nano-2: after the speed changes

SLM-OS image: git `2f58a9ae`, sha256
`53b0797a6a8511517ea7532ec1fb7d57172040359c7fc8a6b274f5c4bb95344d`. `main` at
`87cbb3ea` has the same files outside `docs/`. Before: SLM-OS `50548717`.
llama.cpp `1579b025` and Ollama 0.40.21: the five baseline boots of 2026-12-22.
Method: `METHOD.md`, "Final measurement". Deviations and void windows: `LOG.md`.

Five cold boots per column, matched clocks (CPU 1728, GPU 1020, EMC 3199 MHz).
Medians over the boots of each boot's median of runs 2 to 6. All 85 clock
read-backs on the SLM-OS boots matched, so no series is void. The GPU and CPU
paths gave the same 16 greedy tokens (`slm outcheck`) for both models on all
five boots.

**Limits of what is claimed** against llama.cpp and Ollama: no first-token
difference below 1.5 % or within the timing difference below, no decode difference
below 0.5 %, no energy difference below 1 %. They come from how far the control
boots moved (below). No figure is corrected.

"Before" and "after" are 16 merged PRs apart, not only the four GPU speed changes.
The effect of each of those is in its own directory (`README.md`).

## Time to first token, ms

| Model | Prompt tokens | Before | After | llama.cpp | Ollama | After vs before | After vs llama.cpp | After vs Ollama |
|---|---|---|---|---|---|---|---|---|
| Qwen | 64 | 77 | 55 | 52.6 | 59.6 | -28.6 % | +4.5 to +6.4 % | not claimed |
| Qwen | 512 | 567 | 374 | 271.7 | 280.2 | -34.0 % | +37.7 % | +33.5 % |
| Qwen | 2048 | 2325 | 1546 | 1107.2 | 1124.5 | -33.5 % | +39.6 % | +37.5 % |
| Llama | 66 | 95 | 56 | 41.4 | 47.6 | -41.1 % | +35 to +38 % | +18 to +20 % |
| Llama | 512 | 747 | 226 | 201.8 | 210.9 | -69.7 % | +12.0 % | +7.2 % |
| Llama | 2048 | 6214 | 935 | 817.1 | 840.3 | -85.0 % | +14.4 % | +11.3 % |

SLM-OS takes its own timestamp and cuts it down to whole milliseconds. The Linux
figures are the client's wall time and include HTTP and tokenizing (`README.md`),
which favours SLM-OS at every length. Client time minus the server's own prompt
time, ms, median over the five boots of the baseline:

| | Qwen 64 | Qwen 512 | Qwen 2048 | Llama 66 | Llama 512 | Llama 2048 |
|---|---|---|---|---|---|---|
| llama-server | 1.5 | 3.1 | 7.0 | 1.2 | 2.1 | 4.5 |
| Ollama | 5.2 | 6.7 | 16.6 | 4.3 | 5.3 | 11.5 |

On Qwen's 64-token prompt the gap to llama.cpp is 2.4 to 3.4 ms. Ollama's own
prompt time there is 54.5 ms, so SLM-OS's 55 ms is no lead over it.

## Decode, tok/s

| Model | Prompt tokens | Before | After | llama.cpp | Ollama | After vs before | After vs llama.cpp | After vs Ollama |
|---|---|---|---|---|---|---|---|---|
| Qwen | 64 | 53.66 | 62.63 | 45.10 | 45.25 | +16.7 % | +38.9 % | +38.4 % |
| Qwen | 512 | 53.09 | 61.86 | 44.95 | 44.93 | +16.5 % | +37.6 % | +37.7 % |
| Qwen | 2048 | 50.93 | 58.94 | 43.70 | 43.88 | +15.7 % | +34.9 % | +34.3 % |
| Llama | 66 | 57.86 | 80.08 | 67.35 | 67.29 | +38.4 % | +18.9 % | +19.0 % |
| Llama | 512 | 50.39 | 79.24 | 66.57 | 66.54 | +57.3 % | +19.0 % | +19.1 % |
| Llama | 2048 | 33.94 | 76.25 | 63.82 | 64.15 | +124.7 % | +19.5 % | +18.9 % |

SLM-OS writes the same six texts, byte for byte, as before the changes, on every
run of every boot. Both SLM-OS and Ollama stop at the end of the sequence on
three of the prompts, llama-server does not. Tokens generated, SLM-OS / Ollama /
llama.cpp: Qwen at 512 tokens 113 / 114 / 256, Llama at 512 tokens
177 / 191 / 256, Llama at 2048 tokens 158 / 161 / 256, otherwise 256 each.

## Energy, whole board at the outlet, short prompt (Qwen 64, Llama 66 tokens), 256 tokens

| Model | J/token before | J/token after | llama.cpp | Ollama | After vs before | After vs llama.cpp | After vs Ollama |
|---|---|---|---|---|---|---|---|
| Qwen | 0.5030 | 0.4433 | 0.5183 | 0.5157 | -11.9 % | -14.5 % | -14.0 % |
| Llama | 0.4358 | 0.3533 | 0.3814 | 0.3790 | -18.9 % | -7.4 % | -6.8 % |

| Model | W decoding before | W decoding after | llama.cpp | Ollama | W idle before | W idle after | llama.cpp | Ollama |
|---|---|---|---|---|---|---|---|---|
| Qwen | 26.53 | 27.11 | 23.25 | 23.30 | 9.24 | 9.24 | 10.14 | 10.09 |
| Llama | 24.64 | 27.53 | 25.51 | 25.56 | 9.23 | 9.25 | 10.15 | 10.11 |

Idle: model loaded, clocks held high, no request.

## Default clock mode, reported separately

SLM-OS boot 5 only, `clocks auto`, each request after 10 s idle (clocks read
before each request: lowered, CPU 729, GPU 306, EMC 204 MHz). Three requests
each, median [min-max]. Not comparable with the Linux columns, which were
measured at fixed clocks. No energy was measured in this mode.

| Model | Prompt tokens | First token, ms | Fixed clocks, ms | Decode, tok/s | Fixed clocks, tok/s |
|---|---|---|---|---|---|
| Qwen | 64 | 57 [57-59] | 55 | 62.62 [62.61-62.62] | 62.63 |
| Qwen | 512 | 380 [379-381] | 374 | 61.85 [61.84-61.85] | 61.86 |
| Llama | 66 | 65 [63-65] | 56 | 80.07 [80.06-80.07] | 80.08 |
| Llama | 512 | 232 [232-233] | 226 | 79.23 [79.23-79.24] | 79.24 |

## Linux control boots

One before the five SLM-OS boots and one after them, against the baseline's
range over its five boots.

| | Control 1 | Control 2 |
|---|---|---|
| First token, largest deviation from the baseline median | -1.24 % (Llama 512, Ollama) | -0.98 % (Llama 512, Ollama) |
| Decode, largest deviation from the baseline median | +0.10 % | +0.13 % |
| Speed figures outside the baseline range (unrounded) | 7 of 24 | 5 of 24 |
| Energy figures outside the baseline range | 4 of 4 | 3 of 4 |

| J/token | Baseline median | Control 1 | Control 2 | Control 2 vs 1 |
|---|---|---|---|---|
| Qwen, llama.cpp | 0.5183 | 0.5194 (+0.21 %) | 0.5201 (+0.35 %) | +0.13 % |
| Qwen, Ollama | 0.5157 | 0.5176 (+0.37 %) | 0.5165 (+0.16 %) | -0.21 % |
| Llama, llama.cpp | 0.3814 | 0.3831 (+0.45 %) | 0.3820 (+0.16 %) | -0.29 % |
| Llama, Ollama | 0.3790 | 0.3805 (+0.40 %) | 0.3797 (+0.18 %) | -0.21 % |

Both controls read higher than the baseline on energy, for an unknown reason.
The rule for four more Linux boots (controls more than 0.5 % apart on energy, or
an SLM-OS energy figure within 1 % of a Linux one) was not met.

## Output of `tools/baseline_tables.py` on `after/raw`

The Linux columns here are the two control boots, not the comparison above.

coverage under 0.9: 1 linux-ollama-llama/decode 0.864
coverage under 0.9: 1 slmos-qwen/idle-post 0.842
coverage under 0.9: 2 slmos-llama/idle-pre 0.898

### ttft_ms: median [min-max] of per-boot medians

| model | prompt | SLM-OS | llama.cpp | Ollama |
|---|---|---|---|---|
| qwen | p1 | 55.0 [55.0-55.0] n=5 | 52.8 [52.7-52.8] n=2 | 59.7 [59.6-59.7] n=2 |
| qwen | L512 | 374.0 [374.0-374.0] n=5 | 271.9 [271.5-272.3] n=2 | 279.9 [279.7-280.2] n=2 |
| qwen | L2048 | 1546.0 [1546.0-1547.0] n=5 | 1108.0 [1106.7-1109.2] n=2 | 1124.4 [1123.4-1125.3] n=2 |
| llama | p1 | 56.0 [56.0-56.0] n=5 | 41.4 [41.4-41.4] n=2 | 47.8 [47.5-48.0] n=2 |
| llama | L512 | 226.0 [226.0-227.0] n=5 | 201.7 [201.5-201.8] n=2 | 208.6 [208.3-208.8] n=2 |
| llama | L2048 | 935.0 [935.0-936.0] n=5 | 816.4 [815.9-816.8] n=2 | 840.3 [840.1-840.4] n=2 |

### decode_tok_s: median [min-max] of per-boot medians

| model | prompt | SLM-OS | llama.cpp | Ollama |
|---|---|---|---|---|
| qwen | p1 | 62.63 [62.61-62.64] n=5 | 45.11 [45.11-45.11] n=2 | 45.28 [45.28-45.29] n=2 |
| qwen | L512 | 61.86 [61.82-61.87] n=5 | 44.97 [44.94-44.99] n=2 | 44.97 [44.95-44.99] n=2 |
| qwen | L2048 | 58.94 [58.91-58.95] n=5 | 43.69 [43.68-43.69] n=2 | 43.89 [43.88-43.91] n=2 |
| llama | p1 | 80.08 [80.05-80.09] n=5 | 67.32 [67.31-67.32] n=2 | 67.32 [67.29-67.35] n=2 |
| llama | L512 | 79.24 [79.21-79.26] n=5 | 66.61 [66.60-66.61] n=2 | 66.55 [66.53-66.58] n=2 |
| llama | L2048 | 76.25 [76.24-76.27] n=5 | 63.80 [63.78-63.82] n=2 | 64.16 [64.14-64.19] n=2 |

### drift: decode of run 6 over run 2, median [min-max] of boots; GPU C at the start and end of the series

| model | prompt | runtime | ratio | C |
|---|---|---|---|---|
| qwen | p1 | SLM-OS | 1.0016 [0.9999-1.0033] n=5 | 51.5 [50.7-54.6] n=5 to 56.9 [56.5-58.8] n=5 |
| qwen | p1 | llama.cpp | 1.0004 [0.9995-1.0013] n=2 | 52.9 [52.3-53.5] n=2 to 58.4 [58.2-58.5] n=2 |
| qwen | p1 | Ollama | 1.0001 [0.9999-1.0003] n=2 | 56.1 [55.6-56.6] n=2 to 57.8 [56.8-58.8] n=2 |
| qwen | L512 | SLM-OS | 1.0001 [1.0000-1.0002] n=5 | 57.0 [56.5-59.3] n=5 to 59.1 [58.5-60.4] n=5 |
| qwen | L512 | llama.cpp | 1.0002 [0.9998-1.0007] n=2 | 59.1 [58.9-59.3] n=2 to 62.2 [61.9-62.4] n=2 |
| qwen | L512 | Ollama | 1.0002 [0.9999-1.0005] n=2 | 55.0 [54.7-55.3] n=2 to 56.7 [55.7-57.8] n=2 |
| qwen | L2048 | SLM-OS | 0.9999 [0.9997-1.0001] n=5 | 59.4 [59.0-60.1] n=5 to 62.9 [62.6-63.5] n=5 |
| qwen | L2048 | llama.cpp | 1.0000 [0.9995-1.0006] n=2 | 62.3 [62.3-62.4] n=2 to 63.7 [62.9-64.4] n=2 |
| qwen | L2048 | Ollama | 1.0003 [0.9990-1.0016] n=2 | 55.8 [55.0-56.7] n=2 to 59.2 [59.1-59.3] n=2 |
| llama | p1 | SLM-OS | 0.9999 [0.9998-1.0000] n=5 | 56.0 [55.4-56.7] n=5 to 59.5 [59.1-59.8] n=5 |
| llama | p1 | llama.cpp | 1.0003 [1.0000-1.0005] n=2 | 58.0 [57.8-58.2] n=2 to 60.9 [60.8-61.1] n=2 |
| llama | p1 | Ollama | 0.9979 [0.9954-1.0005] n=2 | 54.2 [54.2-54.3] n=2 to 58.1 [57.6-58.6] n=2 |
| llama | L512 | SLM-OS | 1.0000 [0.9999-1.0001] n=5 | 59.8 [59.2-60.0] n=5 to 61.8 [61.3-61.9] n=5 |
| llama | L512 | llama.cpp | 0.9998 [0.9996-1.0000] n=2 | 61.5 [61.4-61.6] n=2 to 63.6 [63.5-63.6] n=2 |
| llama | L512 | Ollama | 1.0026 [1.0024-1.0029] n=2 | 54.9 [54.8-55.1] n=2 to 57.1 [56.2-58.0] n=2 |
| llama | L2048 | SLM-OS | 0.9998 [0.9997-1.0001] n=5 | 61.8 [61.7-62.1] n=5 to 63.1 [62.5-63.2] n=5 |
| llama | L2048 | llama.cpp | 1.0001 [1.0000-1.0003] n=2 | 64.0 [63.9-64.1] n=2 to 65.4 [65.4-65.5] n=2 |
| llama | L2048 | Ollama | 1.0006 [1.0002-1.0011] n=2 | 55.7 [54.4-57.0] n=2 to 56.5 [56.1-56.9] n=2 |

### energy, p1 with 256 tokens: J per token and mean W, median [min-max] of boots

| model | runtime | J/token | W decoding | W idle, model loaded |
|---|---|---|---|---|
| qwen | SLM-OS | 0.4433 [0.4417-0.4451] n=5 | 27.11 [26.85-27.21] n=5 | 9.24 [9.16-9.27] n=10 |
| qwen | llama.cpp | 0.5197 [0.5194-0.5201] n=2 | 23.32 [23.31-23.34] n=2 | 10.16 [10.12-10.18] n=4 |
| qwen | Ollama | 0.5170 [0.5165-0.5176] n=2 | 23.37 [23.35-23.39] n=2 | 10.13 [10.08-10.15] n=4 |
| llama | SLM-OS | 0.3533 [0.3528-0.3539] n=5 | 27.53 [27.42-27.67] n=5 | 9.25 [9.17-9.27] n=10 |
| llama | llama.cpp | 0.3825 [0.3820-0.3831] n=2 | 25.59 [25.56-25.62] n=2 | 10.17 [10.14-10.20] n=4 |
| llama | Ollama | 0.3801 [0.3797-0.3805] n=2 | 25.63 [25.61-25.65] n=2 | 10.13 [10.11-10.18] n=4 |
