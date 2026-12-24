# Prefill matmuls for larger prompt steps: bench under JetPack (#1744)

Written before the first board run. Part of #1744 and #1166.

## Question

Do the kernels of `scripts/cuda/slm/slm_mm_pf.cu` cut the matmul time of a
prompt step enough to bring the first token of Qwen2.5-1.5B under llama.cpp's
(272 ms at 512 prompt tokens, 1107 ms at 2048), and at which step size?

## Setup

- jetson-nano-2, SD Linux, MAXN_SUPER and `jetson_clocks`, put back to 25W after.
- `scripts/cuda/harness/run-mm-pf-bench.sh`: kernels built on the host with
  CUDA 12.0; the script refuses to go on when a kernel in use today differs from
  `MANIFEST.json`.
- Columns: `now` (today's kernels, one launch per 64 rows), and every candidate
  with 8, 6 or 4 warps and with weight groups (`w`) or x groups (`x`) as
  neighbours. Columns take turns, with the L2 cache scrubbed before each launch.
- Row counts: 64, 128, 256, 512, and the odd ones 65, 100, 129, 200.
- Correctness first, on the board: a candidate that fails one check against the
  exact reference (tolerances of `mm_bs16_check.h`, unchanged) is not timed.
- The bench runs twice. The best column per shape and row count is picked from
  run 1, and its time is read from run 2, so that picking the smallest of many
  noisy medians does not flatter the result.

## Prediction (estimates, not measurements)

Matmuls of a Qwen prompt step without the LM head, in ms per 64 rows:

| shape | now | candidates at 256 rows |
|---|---|---|
| gate, up | 18.2 | 16.2 |
| down, Q6_K | 9.6 | 5.6 to 6.2 |
| down, Q4_K | 5.6 | 4.1 |
| q, o | 4.3 | 2.8 |
| k, v | 4.2 | 0.8 |
| sum | 41.9 | 29.5 to 30.1 |

With the two smaller changes (about 30 ms at 512 tokens and 110 ms at 2048), the
first token would be about 249 ms at 512 and 1055 ms at 2048. To beat llama.cpp
the sum must be at most 32.9 (512) and 31.6 (2048).

## Rule

Go when all of these hold in run 2:

1. every emulation check and every board check of the chosen kernels passes;
2. the Qwen sum with the chosen columns is at most 30.5 ms per 64 rows at 256
   rows (or at 128 or 512, if that size is then chosen);
3. at 64 rows no shape is slower than `now` by more than 1 % with the column
   chosen for 64 rows.

A shape that misses rule 3 keeps today's kernel at 64 rows, and the sum decides.
A sum above 30.5 and up to 31.6 is reported to the lead before any SLM-OS work.
Above 31.6 is no-go for these candidates as they are.
