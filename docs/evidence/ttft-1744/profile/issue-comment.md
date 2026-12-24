## Prompt profile: SLM-OS against llama.cpp, Qwen2.5-1.5B

jetson-nano-2, CPU 1728 / GPU 1020 / memory 3199 MHz, medians. SLM-OS: main `e682a8cb6` with profiling added, two cold boots that agree within 0.4 ms. llama.cpp: `1579b025`, llama-server, kernel times from CUPTI.

| First token, ms | 512 tokens | 2048 tokens |
|---|---|---|
| SLM-OS main (64 rows per step) | 374.3 | 1546.0 |
| llama.cpp, ubatch 512 (default) | 272.2 | 1109.0 |
| llama.cpp, ubatch 64 | 366.2 | 1484.4 |

**With 64 rows per step on both sides, SLM-OS is 8 ms (512 tokens) and 62 ms (2048) behind.** The other 92 % and 86 % of the gap is what llama.cpp gains from 512-row steps.

### Gap by kernel, ms per 64 prompt tokens

| Class | SLM-OS | llama.cpp ub 512 | Difference at 512 tokens | at 2048 | Difference to ub 64, at 512 |
|---|---|---|---|---|---|
| `ffn_down` Q6_K | 9.55 | 4.45 | 5.11 (40 %) | 5.12 (38 %) | 3.21 |
| `ffn_gate` + `ffn_up` + SwiGLU | 19.51 | 16.26 | 3.26 (26 %) | 3.29 (24 %) | -0.96 |
| `attn_k` + `attn_v` | 4.16 | 0.98 | 3.19 (25 %) | 3.19 (23 %) | 1.78 |
| `ffn_down` Q4_K | 5.61 | 4.20 | 1.41 (11 %) | 1.41 (10 %) | 0.09 |
| `attn_output` | 2.15 | 1.58 | 0.57 (4 %) | 0.56 (4 %) | -0.16 |
| `attn_q` | 2.15 | 1.87 | 0.28 (2 %) | 0.28 (2 %) | -0.51 |
| attention, with the KV write | 1.26 | 1.54 | -0.28 (-2 %) | 0.80 (6 %) | -0.94 |
| RMSNorm, RoPE, add, embedding, LM head | 2.16 | 2.35 | -0.20 (-2 %) | -0.08 (-1 %) | -0.22 |
| Overlap of launches (SLM-OS) | -1.48 | | -1.48 (-12 %) | -1.45 (-11 %) | -1.48 |
| Outside the kernels | 1.71 | 0.81 | 0.91 (7 %) | 0.53 (4 %) | 0.22 |
| **Total** | 46.79 | 34.03 | **12.76** | **13.66** | 1.02 |

The first two columns are at 512 tokens. SLM-OS kernel times are taken with a wait after every launch. A normal step is 1.5 ms shorter than their sum, because `attn_q`, `attn_k` and `attn_v` overlap; that is the "overlap" row, so the `attn_k` + `attn_v` figure is somewhat too high.

### Where the first token goes (SLM-OS main, ms)

| | 512 tokens | 2048 tokens |
|---|---|---|
| Tokenize the prompt | 4.3 | 16.2 |
| Tokens ready to first step | 7.9 | 7.9 |
| GPU, all steps | 360.6 | 1517.2 |
| Submit, wait, patches, logits copy | 1.4 | 4.6 |
| Not in a timer | 0.1 | 0.1 |
| **First token** | **374.3** | **1546.0** |

A step without logits takes 44.0 ms at position 0 and about 50.4 ms near 2048. The growth is attention.

### Shared memory fields (hypothesis 1)

| First token, ms | 512 | 2048 |
|---|---|---|
| Fields on `_ahead` only (main) | 374.3 | 1546.0 |
| On every prompt launch | 365.7 | 1512.1 |
| On every prompt launch except the Q6_K matmul | **364.8** | **1508.5** |
| Predicted in this issue | 362 | 1500 |

- Measured: the last variant saves 9.5 and 37.5 ms, about 80 % of the gap to the prediction. Decode stays at 62.6 tok/s and the text is the same.
- Measured: with a wait after every launch, the fields save nothing (49.0 against 49.1 ms per step). So the gain comes from how launches follow or overlap each other, not from faster kernels.
- Not known: whether launches with different fields cannot share an SM, or changing the fields costs time.

### Derived

- **Larger steps.** The matmuls take 41.9 ms per step. At the measured mma peak they would take 11.9, and reading the weights once at 71.9 GB/s takes 11.0. If those reads are the only thing larger steps save, the most to gain is:

  | Rows per step | 512 tokens | 2048 tokens |
  |---|---|---|
  | 128 | 44 ms | 175 ms |
  | 256 | 66 ms | 263 ms |
  | 512 | 77 ms | 307 ms |

  llama.cpp's own matmuls save 10.4 ms per 64 tokens from ub 64 to ub 512, close to the 9.6 behind the last row. A kernel that reads the weights more than once per launch could gain more.
- **Last layer's FFN.** llama.cpp runs it only for the row it needs logits for; SLM-OS runs it for every row. That costs about 1.4 ms per step: 10 ms at 512 tokens, 43 ms at 2048.
- **`attn_k` and `attn_v`** still use the 8-row `_b8` kernels, because the 16-row ones take only N above 256. `attn_k` takes 65 µs and `attn_q` 77 µs, for a sixth of the work.

### Not known

- What limits the Q6_K matmul: 683 µs per launch, against 125 at the mma peak and 157 to read its weights once.
- What the 7.9 ms before the first step is. The code there mostly allocates and fills the CPU path's scratch, RoPE table included, which a GPU session should not need.

### Causes, ranked by what they cost

Savings overlap, so they don't add up.

| | Cause | 512 tokens | 2048 tokens | Evidence |
|---|---|---|---|---|
| 1 | 64-row steps | up to about 77 ms | up to about 307 ms | llama.cpp's gain measured (94 and 375 ms); SLM-OS's derived |
| 2 | Q6_K `ffn_down` kernel, against llama.cpp at 64 rows | 26 ms | 104 ms | measured, cause not known |
| 3 | `attn_k` + `attn_v` kernels, the same | up to 14 ms | up to 58 ms | measured without overlap |
| 4 | Last layer's FFN on rows without logits | 10 ms | 43 ms | derived from launch times |
| 5 | Shared memory fields | 9.5 ms | 37.5 ms | measured |
| 6 | CPU time before the first step | 12 ms | 24 ms | measured; how much can go is not known |

Items 2 to 5 would put SLM-OS ahead of llama.cpp at 64 rows, but not at its default. Beating 272 and 1109 ms needs larger steps as well.

Raw files and full tables: `docs/evidence/ttft-1744/profile/`.
