# Log of the prompt program change (#1744)

jetson-nano-2, 2026-12-23. Times are UTC, from labctl's clock or the host's. Every
SLM-OS boot is a cold power-on boot of an image in the session slot, `clocks fixed`,
0 clock changes before and after. The board was off, with `--check` as before, at the
start and at the end.

| Boot | Image | sha256 | Raw data |
|---|---|---|---|
| 0, 21:06 | `e1b4d6ea7`: `a34986025` plus the diagnostic commit (step log, fields switch) | `af14fa50...` | `fields/` |
| 1, 21:21 | `43983cbfa`: `7027bc546`, #1811's `372f283e0` and main `514ae3f0b` | `0bd0554a...` | `boot1/` |
| 2, 21:38 | the same image | `0bd0554a...` | `boot2/` |
| 3, 21:46 | `43983cbfa` with `SLM_GPU_GOLDEN=ON` | `dff0636b...` | `golden-one-fixture.txt` |
| 4, 21:53 | `43983cbfa` with `SLM_GPU_GOLDEN=ON` and `SLM_REAL_GOLDEN=ON` | `61dfc78e...` | `golden.txt` |

`e1b4d6ea7` is not on this branch and is not for main. Boot 4 prints `43983cbfa-dirty`:
new evidence files lay in the tree, and no tracked file was changed.

## Boot 0: the shared memory fields (dropped)

GPU time of the prompt, ms, median of 5 runs a phase (`tools/fields.py report fields`):

| Model | Tokens | A1 | B1 | A2 | B2 | B against A |
|---|---|---|---|---|---|---|
| Qwen | 64 | 36.10 | 35.93 | 35.90 | 35.91 | -0.24 % |
| Qwen | 512 | 233.26 | 231.77 | 231.80 | 231.85 | -0.28 % |
| Qwen | 2048 | 977.67 | 977.21 | 977.27 | 977.78 | +0.03 % |
| Llama | 66 | 43.70 | 43.71 | 43.73 | 43.72 | +0.00 % |
| Llama | 512 | 171.56 | 171.58 | 171.64 | 171.54 | -0.02 % |
| Llama | 2048 | 723.17 | 722.91 | 723.34 | 722.76 | -0.05 % |

The rule asked for 0.5 %. The two Qwen figures that look like a gain come from phase A1
alone, the first one after the load; A2 equals B1 and B2. The expected 1 % was wrong:
the matmuls that gained 1.2 ms a step on old main were replaced in #1811 by kernels
that have the fields already. The descriptors stay as they are.

## Boots 1 and 2: every bar met

`tools/check_boot.py boot1` and `boot2`: 0 failed on both.

| Model | Tokens | First token #1811, ms | Expected | Boot 1 | Boot 2 | Decode #1811, tok/s | Boot 1 | Boot 2 |
|---|---|---|---|---|---|---|---|---|
| Qwen | 64 | 45 | 44 | 44 | 44 | 62.63 | 62.58 | 62.59 |
| Qwen | 512 | 252 | 244 | 244 | 244 | 61.86 | 61.82 | 61.81 |
| Qwen | 2048 | 1033 to 1038 | 998 | 999 | 1002 | 58.94 | 59.01 | 58.91 |
| Llama | 66 | 50 | 48 | 48 | 48 | 80.08 | 80.14 | 80.14 |
| Llama | 512 | 188 | 177 | 177 | 177 | 79.24 | 79.30 | 79.30 |
| Llama | 2048 | 781 | 733 | 734 | 734 | 76.25 | 76.33 | 76.34 |

- The limits were met, but the predictions were missed by 1 to 4 ms at 2048 tokens
  (Qwen 999 and 1002 against 998, Llama 734 against 733).
- None of the 51 prompt lengths is slower on either model. One token is unchanged;
  from 2 tokens up the GPU time falls by 0.4 ms (Qwen, 8 tokens) to 47 ms (Llama, 2048).
- The 6 benchmark texts and the 24 texts of odd lengths equal #1811's.

On boot 1 only:

- `slm outcheck 0`: PASS, identical, on both models.
- `slm gpu opcheck 0`: 0 failed on both. The largest errors are single FP16 steps:
  0.25 at -286.5 for Qwen's `mm_k`, 0.0156 at -19.97 for Llama's.
- `slm gpu inject hang`: the channel was recovered and 2048 tokens replayed on the GPU
  in 1110 ms. That text, the next one and a 512-token one equal the undisturbed runs.
- `slm gpu profile 0` shows the last layer's launches as `last row`.

`boot1/serial.txt` leaves out the instance block dump of the hang. Its second and
third captures keep only their last 20 and 60 lines; the verdicts are in `*-checks.txt`.
The console captures of the boots themselves, up to the prompt, weren't kept for boots 1
and 2, so "no `[ERROR]` line" can't be checked here.

## Boots 3 and 4: golden

Boot 3 lacked `SLM_REAL_GOLDEN`, so `slm golden` was an unknown verb: a mistake in the
build line. Boot 4: `slm gpu golden` and `slm golden 0`, each also with `batch`, PASS (at
most 0.026 and 0.036 from the exact reference, limit 0.1); `drop-bias` fails, as it must.

## Where Llama's 48 ms at 66 tokens go

From `fields/`: the step log and `slm gpu profile 0` (times of single launches add 1.1 ms
to the step, 44.9 against 43.7 ms).

| Part | ms |
|---|---|
| Tokenizing | 0.2 |
| Before the first step: the CPU path's scratch buffers and RoPE table (`ForwardScratch::new`) | 3.8 |
| Matmuls of 66 rows, layers 1 to 15 and the last layer's K and V | 39.5 |
| Other launches of 66 rows (RoPE, SwiGLU, norm, attention, add, embedding) | 2.6 |
| Last layer on one row | 0.7 |
| LM head | 2.1 |
| After the step | 0.3 |

The parts add up to 49.2 ms, the first token of the profiled run (49 ms).

What could still be saved (derived, not tried):

- **Rows nobody asked for, up to about 17 ms.** A step of 66 rows takes 43.7 ms, one of
  64 takes 25.5 and one of 128 takes 47.6: the pf matmuls compute whole groups of 64
  rows. If cost followed the rows, 66 would take about 26 ms. Reaching that needs
  kernels that skip the columns past the real rows; how finely they can skip decides
  how much of it is real. It helps every prompt whose last step isn't a multiple of 64.
- **The CPU path's buffers, 3.8 ms on Llama and 7.0 on Qwen**, for every prompt. A GPU
  session doesn't use them unless it falls back to the CPU.
- **Cutting 66 as 64 + 2, about 1 ms**: 22.7 ms for a 64-row step without logits
  (from the 65-token prompt, 34.6 less a one-row step of 11.9) and 19.8 for two rows,
  42.5 against 43.7, less the overhead of a second step (0.35 ms).

llama.cpp takes 41.4 ms for this prompt. The buffers alone would bring SLM-OS to about
44 ms.

## Boots 5 and 6: after merging main

Plan: `METHOD-merged.md`. Image of `ae976d795` (sha256 `e7b734bb...`), with #1811 and the
scheduler changes #1765, #1808 and #1821 from main. Two cold boots, 23:46 and 00:05,
clocks fixed with 0 changes. `tools/check_boot.py`: 0 failed on both. No `[ERROR]` line
was seen up to the prompt, but the full console captures weren't kept, so that can't be
checked here.

| Model | Tokens | First token, ms, boot 5 | Boot 6 | Decode, tok/s, boot 5 | Boot 6 |
|---|---|---|---|---|---|
| Qwen | 64 | 44 | 44 | 62.60 | 62.56 |
| Qwen | 512 | 244 | 244 | 61.83 | 61.80 |
| Qwen | 2048 | 1001 | 1001 | 58.93 | 59.01 |
| Llama | 66 | 48 | 48 | 80.16 | 80.12 |
| Llama | 512 | 177 | 177 | 79.33 | 79.28 |
| Llama | 2048 | 734 | 734 | 76.33 | 76.32 |

- The scheduler changes make no difference that these boots show. No prompt length is
  slower than #1811's, and all 30 texts equal #1811's.
- `slm outcheck 0`: PASS, identical, on both models and both boots.
- On boot 5, `slm gpu opcheck 0`: 0 failed on both models. The injected hang was
  recovered, 2048 tokens replayed in 1111 ms, and the three texts equal the undisturbed
  runs. `slm gpu profile 0` shows the last row's launches.

The board was left as before: session slot cleared, 25W on SD Linux, off.

## Boot 7: a small context

Plan: `METHOD-small-ctx.md`. The image of boots 5 and 6, one cold boot on 2026-12-24 at
01:12, clocks fixed with 0 changes. `tools/small_ctx.py report boot7/small.jsonl`: 14
checks, 0 failed.

| Model | `--ctx` | Prompt tokens | Steps | Tokens generated | Text as at `--ctx 4096` | GPU time of the prompt, ms, at 4096 / at `--ctx` |
|---|---|---|---|---|---|---|
| Qwen | 100 | 70 | 1 | 31 | yes | 55.53 / 55.72 |
| Qwen | 100 | 99 | 1 | 2 | yes | 58.56 / 58.64 |
| Qwen | 100 | 100 | 1 | 1 | yes | 58.66 / 58.68 |
| Qwen | 65 | 64 | 1 | 2 | yes | 36.12 / 36.25 |
| Qwen | 65 | 65 | 2 | 1 | yes | 49.08 / 49.05 |
| Llama | 100 | 70 | 1 | 31 | yes | 44.13 / 44.30 |
| Llama | 100 | 99 | 1 | 2 | yes | 46.14 / 46.20 |
| Llama | 100 | 100 | 1 | 1 | yes | 46.20 / 46.25 |
| Llama | 65 | 64 | 1 | 2 | yes | 25.62 / 25.77 |
| Llama | 65 | 65 | 2 | 1 | yes | 34.82 / 34.84 |

- The largest step is 100 or 65 rows, as `--ctx`. Prompts of 127 and 100 tokens are
  refused there ("context full", no token).
- Arena, as `slm launch` prints it:

  | Model | `--ctx 4096` | `--ctx 100` | `--ctx 65` |
  |---|---|---|---|
  | Qwen | 132 MB | 10 MB | 6 MB |
  | Llama | 147 MB | 10 MB | 7 MB |

- The boot has no `[ERROR]` line up to the prompt (`boot7/boot.txt`, the full capture,
  1407 lines; NUL bytes from power-on are replaced so that it stays a text file), and the console during the run shows no GPU fault, recovery or fallback to the CPU
  (`boot7/serial.txt`, 150 s from the start of the run).
- `slm outcheck 0`: PASS, identical, on both models, at its own context of 128.

What this doesn't show: a prompt that fills the context leaves room for one or two tokens,
so at 99 and 100 rows only those are compared, not the values the GPU computed. At
`--ctx 65` the pf matmuls run too, but on 64 rows, whole tiles of 8 that end inside the
buffer, so only `--ctx 100` with 99 or 100 rows covers the read past its end.

From this boot on, the full console capture of every boot is kept, with MAC addresses
replaced. The board was left as before.
