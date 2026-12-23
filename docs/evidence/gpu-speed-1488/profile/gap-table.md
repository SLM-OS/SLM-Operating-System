
### Qwen2.5-1.5B, decode, short context

| class | llama.cpp ms | SLM-OS ms | SLM-OS minus llama.cpp |
|---|---:|---:|---:|
| layer matmuls (+ activation quantize) | 18.10 | 13.98 | -4.13 |
| LM head | 3.00 | 3.62 | +0.63 |
| attention + KV append | 0.67 | 0.27 | -0.40 |
| SwiGLU | 0.00 | 0.23 | +0.23 |
| RMSNorm | 0.22 | 0.54 | +0.32 |
| RoPE | 0.16 | 0.31 | +0.15 |
| add | 0.00 | 0.25 | +0.25 |
| embed / get_rows | 0.01 | 0.02 | +0.01 |
| **total GPU** | **22.16** | **19.23** | **-2.93** |

### Qwen2.5-1.5B, decode, near 2048

| class | llama.cpp ms | SLM-OS ms | SLM-OS minus llama.cpp |
|---|---:|---:|---:|
| layer matmuls (+ activation quantize) | 18.12 | 13.97 | -4.16 |
| LM head | 3.00 | 3.61 | +0.61 |
| attention + KV append | 1.48 | 1.29 | -0.18 |
| SwiGLU | 0.00 | 0.23 | +0.23 |
| RMSNorm | 0.23 | 0.54 | +0.31 |
| RoPE | 0.15 | 0.31 | +0.15 |
| add | 0.00 | 0.27 | +0.26 |
| embed / get_rows | 0.01 | 0.02 | +0.02 |
| **total GPU** | **22.99** | **20.23** | **-2.76** |

### Qwen2.5-1.5B, first prompt step

| class | llama.cpp ms | SLM-OS ms | SLM-OS minus llama.cpp |
|---|---:|---:|---:|
| layer matmuls (+ activation quantize) | 40.22 | 57.42 | +17.19 |
| LM head | 2.99 | 3.62 | +0.63 |
| attention + KV append | 1.82 | 0.52 | -1.30 |
| SwiGLU | 0.00 | 6.95 | +6.95 |
| RMSNorm | 0.59 | 0.73 | +0.15 |
| RoPE | 0.77 | 0.69 | -0.08 |
| add | 1.44 | 1.89 | +0.45 |
| embed / get_rows | 0.01 | 0.02 | +0.01 |
| **total GPU** | **47.85** | **71.84** | **+23.99** |

SLM-OS 64 rows; llama.cpp 63 rows.

### Qwen2.5-1.5B, last prompt step near 2048

| class | llama.cpp ms | SLM-OS ms | SLM-OS minus llama.cpp |
|---|---:|---:|---:|
| layer matmuls (+ activation quantize) | 40.23 | 57.41 | +17.19 |
| LM head | 3.00 | 3.63 | +0.63 |
| attention + KV append | 5.18 | 7.04 | +1.86 |
| SwiGLU | 0.00 | 6.93 | +6.93 |
| RMSNorm | 0.58 | 0.73 | +0.15 |
| RoPE | 0.77 | 0.70 | -0.07 |
| add | 1.43 | 2.12 | +0.69 |
| embed / get_rows | 0.01 | 0.02 | +0.01 |
| **total GPU** | **51.20** | **78.58** | **+27.38** |

SLM-OS 64 rows; llama.cpp 63 rows.

### Llama-3.2-1B, decode, short context

| class | llama.cpp ms | SLM-OS ms | SLM-OS minus llama.cpp |
|---|---:|---:|---:|
| layer matmuls (+ activation quantize) | 11.05 | 10.85 | -0.21 |
| LM head | 3.00 | 4.62 | +1.62 |
| attention + KV append | 0.33 | 0.54 | +0.22 |
| SwiGLU | 0.00 | 0.12 | +0.12 |
| RMSNorm | 0.15 | 0.35 | +0.21 |
| RoPE | 0.10 | 0.16 | +0.07 |
| add | 0.00 | 0.15 | +0.15 |
| embed / get_rows | 0.01 | 0.02 | +0.02 |
| **total GPU** | **14.63** | **16.81** | **+2.19** |

### Llama-3.2-1B, decode, near 2048

| class | llama.cpp ms | SLM-OS ms | SLM-OS minus llama.cpp |
|---|---:|---:|---:|
| layer matmuls (+ activation quantize) | 11.07 | 10.83 | -0.24 |
| LM head | 3.00 | 4.61 | +1.61 |
| attention + KV append | 1.08 | 13.13 | +12.05 |
| SwiGLU | 0.00 | 0.12 | +0.12 |
| RMSNorm | 0.14 | 0.35 | +0.20 |
| RoPE | 0.10 | 0.16 | +0.06 |
| add | 0.00 | 0.15 | +0.15 |
| embed / get_rows | 0.01 | 0.02 | +0.02 |
| **total GPU** | **15.39** | **29.37** | **+13.97** |

### Llama-3.2-1B, first prompt step

| class | llama.cpp ms | SLM-OS ms | SLM-OS minus llama.cpp |
|---|---:|---:|---:|
| layer matmuls (+ activation quantize) | 27.41 | 48.56 | +21.15 |
| LM head | 0.00 | 4.62 | +4.62 |
| attention + KV append | 1.22 | 6.04 | +4.82 |
| SwiGLU | 0.00 | 3.56 | +3.56 |
| RMSNorm | 0.38 | 0.47 | +0.09 |
| RoPE | 1.05 | 0.71 | -0.34 |
| add | 0.58 | 1.54 | +0.96 |
| embed / get_rows | 0.00 | 0.03 | +0.03 |
| **total GPU** | **30.63** | **65.52** | **+34.88** |

SLM-OS 62 rows; llama.cpp 64 rows, and it runs the LM head only on the last step of a prompt.

### Llama-3.2-1B, last prompt step near 2048

| class | llama.cpp ms | SLM-OS ms | SLM-OS minus llama.cpp |
|---|---:|---:|---:|
| layer matmuls (+ activation quantize) | 28.03 | 48.74 | +20.71 |
| LM head | 3.00 | 4.61 | +1.60 |
| attention + KV append | 4.25 | 272.01 | +267.75 |
| SwiGLU | 0.00 | 3.67 | +3.67 |
| RMSNorm | 0.39 | 0.46 | +0.08 |
| RoPE | 1.05 | 0.71 | -0.34 |
| add | 0.58 | 1.58 | +1.01 |
| embed / get_rows | 0.01 | 0.03 | +0.01 |
| **total GPU** | **37.31** | **331.80** | **+294.50** |

SLM-OS 64 rows; llama.cpp 64 rows.
