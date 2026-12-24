# Prompt time per kernel, Qwen2.5-1.5B on jetson-nano-2 (#1744)

Made by `tools/gap_table.py` from the raw files here; method in `../METHOD.md`. All times in ms, medians.

## 1. First token

| SLM-OS | 512, boot 1 | 512, boot 2 | 2048, boot 1 | 2048, boot 2 | decode tok/s (p1, 256 tokens) |
|---|---|---|---|---|---|
| main (A1, A2) | 374.20 | 374.50 | 1546.05 | 1545.93 | 62.61 |
| fields on every launch (B) | 365.77 | 365.66 | 1512.19 | 1512.06 | 62.62 |
| all but the Q6_K matmul (C) | 364.78 | 364.82 | 1508.35 | 1508.59 | 62.61 |

| llama-server, client time | 512 | 2048 |
|---|---|---|
| ubatch 512, CUPTI off | 272.21 | 1109.00 |
| ubatch 512, CUPTI on | 274.63 | 1118.28 |
| ubatch 64, CUPTI off | 366.15 | 1484.43 |
| ubatch 64, CUPTI on | 374.35 | 1519.05 |

Same reply in every SLM-OS run of a prompt, whatever the options: yes.

## 2. SLM-OS, one 64-row step by kernel (profiled: every launch waits for the one before)

| Kernel | Launches | at 0 | at 448 | at 1984 | us per launch at 448 |
|---|---|---|---|---|---|
| ffn_down (MmQ6k) | 14 | 9.55 | 9.56 | 9.55 | 683 |
| ffn_up (MmQ4k) | 28 | 9.14 | 9.14 | 9.14 | 326 |
| ffn_gate (MmQ4k) | 28 | 9.10 | 9.10 | 9.10 | 325 |
| ffn_down (MmQ4k) | 14 | 5.61 | 5.61 | 5.61 | 401 |
| attn_output (MmQ4k) | 28 | 2.14 | 2.15 | 2.14 | 77 |
| attn_q (MmQ4k) | 28 | 2.15 | 2.15 | 2.15 | 77 |
| Gqa | 28 | 0.52 | 2.00 | 6.97 | 71 |
| lm_head (MmQ6k) | 1 | 1.91 | 1.91 | 1.91 | 1906 |
| attn_k (MmQ4k) | 28 | 1.82 | 1.82 | 1.82 | 65 |
| attn_v (MmQ6k) | 14 | 1.43 | 1.43 | 1.44 | 102 |
| SwiGlu | 28 | 1.27 | 1.28 | 1.27 | 46 |
| attn_v (MmQ4k) | 14 | 0.91 | 0.91 | 0.91 | 65 |
| RmsNorm | 57 | 0.72 | 0.72 | 0.73 | 13 |
| Rope | 56 | 0.68 | 0.69 | 0.68 | 12 |
| Add | 56 | 0.48 | 0.52 | 0.53 | 9 |
| EmbedQ4k | 1 | 0.02 | 0.02 | 0.02 | 22 |
| **sum** | 423 | 47.46 | 49.01 | 53.98 |  |
| same step, GPU start to end, profiled |  | 47.48 | 49.02 | 54.00 |  |
| same step, not profiled (main) |  | 45.98 | 47.49 | 52.49 |  |
| sum minus the unprofiled step |  | 1.49 | 1.52 | 1.49 |  |

Attention at 448 on the line from 0 to 1984: 1.98, measured 2.00.

## 3. Where the first token goes (main, not profiled)

| Part | 512 (8 steps) | 2048 (32 steps) |
|---|---|---|
| tokenize the prompt | 4.27 | 16.21 |
| tokens ready to first step | 7.89 | 7.89 |
| GPU, start to end, all steps | 360.59 | 1517.15 |
| submit and wait beyond the GPU time | 0.52 | 2.10 |
| token copy and cbuf patches | 0.53 | 2.14 |
| after the run (logits copy) | 0.37 | 0.37 |
| not in a timer (between steps, sampling) | 0.10 | 0.12 |
| **first token** | 374.29 | 1545.97 |

## 4. Gap by class, ms per 64 prompt tokens

llama.cpp's activation quantize, fixup and bias adds are in its matmuls. Share: of the first token difference at the default ubatch.

### 512 tokens

| Class | SLM-OS | llama.cpp ub 512 | difference | share | llama.cpp ub 64 | difference at 64 rows |
|---|---|---|---|---|---|---|
| ffn_down Q6_K | 9.55 | 4.45 | 5.11 | 40 % | 6.34 | 3.21 |
| ffn_gate + ffn_up + SwiGLU | 19.51 | 16.26 | 3.26 | 26 % | 20.48 | -0.96 |
| attn_k + attn_v | 4.16 | 0.98 | 3.19 | 25 % | 2.39 | 1.78 |
| ffn_down Q4_K | 5.61 | 4.20 | 1.41 | 11 % | 5.52 | 0.09 |
| attn_output | 2.15 | 1.58 | 0.57 | 4 % | 2.31 | -0.16 |
| attn_q | 2.15 | 1.87 | 0.28 | 2 % | 2.66 | -0.51 |
| RMSNorm | 0.71 | 0.53 | 0.18 | 1 % | 0.54 | 0.17 |
| embedding | 0.02 | 0.00 | 0.02 | 0 % | 0.00 | 0.02 |
| RoPE | 0.69 | 0.73 | -0.05 | -0 % | 0.73 | -0.04 |
| LM head | 0.24 | 0.38 | -0.14 | -1 % | 0.37 | -0.14 |
| residual add | 0.50 | 0.71 | -0.21 | -2 % | 0.74 | -0.23 |
| attention + KV write | 1.26 | 1.54 | -0.28 | -2 % | 2.20 | -0.94 |
| sum of kernels | 46.56 | 33.22 | 13.34 | 105 % | 44.27 | 2.28 |
| launches that overlap (SLM-OS, unprofiled minus sum) | -1.48 | 0.00 | -1.48 | -12 % | 0.00 | -1.48 |
| outside the kernels | 1.71 | 0.81 | 0.91 | 7 % | 1.50 | 0.22 |
| **first token / steps** | 46.79 | 34.03 | 12.76 | 100 % | 45.77 | 1.02 |

### 2048 tokens

| Class | SLM-OS | llama.cpp ub 512 | difference | share | llama.cpp ub 64 | difference at 64 rows |
|---|---|---|---|---|---|---|
| ffn_down Q6_K | 9.55 | 4.43 | 5.12 | 38 % | 6.32 | 3.24 |
| ffn_gate + ffn_up + SwiGLU | 19.51 | 16.22 | 3.29 | 24 % | 20.43 | -0.92 |
| attn_k + attn_v | 4.17 | 0.98 | 3.19 | 23 % | 2.36 | 1.81 |
| ffn_down Q4_K | 5.61 | 4.20 | 1.41 | 10 % | 5.51 | 0.10 |
| attention + KV write | 3.75 | 2.94 | 0.80 | 6 % | 3.74 | 0.01 |
| attn_output | 2.14 | 1.58 | 0.56 | 4 % | 2.32 | -0.18 |
| attn_q | 2.15 | 1.87 | 0.28 | 2 % | 2.64 | -0.49 |
| RMSNorm | 0.71 | 0.53 | 0.19 | 1 % | 0.53 | 0.18 |
| embedding | 0.02 | 0.00 | 0.02 | 0 % | 0.00 | 0.02 |
| LM head | 0.06 | 0.09 | -0.03 | -0 % | 0.09 | -0.03 |
| RoPE | 0.68 | 0.73 | -0.05 | -0 % | 0.72 | -0.04 |
| residual add | 0.51 | 0.71 | -0.21 | -2 % | 0.73 | -0.22 |
| sum of kernels | 48.86 | 34.28 | 14.58 | 107 % | 45.39 | 3.47 |
| launches that overlap (SLM-OS, unprofiled minus sum) | -1.45 | 0.00 | -1.45 | -11 % | 0.00 | -1.45 |
| outside the kernels | 0.90 | 0.37 | 0.53 | 4 % | 1.00 | -0.09 |
| **first token / steps** | 48.31 | 34.66 | 13.66 | 100 % | 46.39 | 1.92 |

## 5. Step size against kernel speed (first token, unprofiled)

| Tokens | gap | llama.cpp ub 64 minus ub 512 (step size) | SLM-OS minus ub 64 (same rows) | step size share |
|---|---|---|---|---|
| 512 | 102.09 | 93.94 | 8.15 | 92 % |
| 2048 | 436.97 | 375.43 | 61.54 | 86 % |

## 6. Matmul work per 64-row launch (computed from the shapes)

One mma is m16n8k16. Peak 3.44 G mma/s, weights at 71.9 GB/s (both measured earlier, `docs/design/slm-gpu-program.md`).

| Matmul | launches | mma | weights, MB | x (FP16), KB | us at mma peak | us to read the weights once | us measured |
|---|---|---|---|---|---|---|---|
| attn_q Q4_K | 28 | 73728 | 1.33 | 197 | 21.4 | 18.5 | 76.7 |
| attn_k Q4_K | 28 | 12288 | 0.22 | 197 | 3.6 | 3.1 | 65.0 |
| attn_v Q4_K | 14 | 12288 | 0.22 | 197 | 3.6 | 3.1 | 65.1 |
| attn_v Q6_K | 14 | 12288 | 0.32 | 197 | 3.6 | 4.5 | 102.3 |
| attn_output Q4_K | 28 | 73728 | 1.33 | 197 | 21.4 | 18.5 | 76.9 |
| ffn_gate Q4_K | 28 | 430080 | 7.74 | 197 | 125.0 | 107.7 | 325.0 |
| ffn_up Q4_K | 28 | 430080 | 7.74 | 197 | 125.0 | 107.7 | 326.5 |
| ffn_down Q4_K | 14 | 430080 | 7.74 | 1147 | 125.0 | 107.7 | 401.0 |
| ffn_down Q6_K | 14 | 430080 | 11.29 | 1147 | 125.0 | 157.0 | 682.8 |

Per step: 41.9 ms measured, 11.9 at the mma peak, 11.0 to read the weights once.

| Rows per step | saved per 64 tokens | at 512 tokens | at 2048 tokens |
|---|---|---|---|
| 128 | 5.48 | 43.84 | 175.37 |
| 256 | 8.22 | 65.76 | 263.06 |
| 512 | 9.59 | 76.73 | 306.90 |

llama.cpp's own matmuls, ub 64 to 512, per 64 tokens: 39.70 to 29.33 (10.36 saved).

## 7. The last layer's FFN

llama.cpp runs it only for the row whose logits are asked for; SLM-OS runs it for all 64 rows of every step. Mean launch times of its six kernels (norm, gate, up, SwiGLU, down, add) add up to 1.40 ms per step: 9.8 ms over the 7 steps without logits at 512 tokens, 43.5 ms over 31 at 2048.

## 8. Shared memory fields

| Prompt | last step GPU: main | all | all but Q6_K | first token: main | all | all but Q6_K |
|---|---|---|---|---|---|---|
| p1 | 45.98 | 44.89 | 44.78 | 55.34 | 54.29 | 54.17 |
| L512 | 47.49 | 46.45 | 46.33 | 374.29 | 365.71 | 364.81 |
| L2048 | 52.49 | 51.44 | 51.30 | 1545.97 | 1512.13 | 1508.52 |

Profiled (no overlap), 512 tokens, sum of the last step: main 49.01, all 49.14; Q6_K ffn_down 9.56 and 9.68.
