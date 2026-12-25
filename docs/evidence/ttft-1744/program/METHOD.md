# Prompt steps that skip what nobody reads (#1744): plan and bars

Written and committed before the first board run. What happened is in `LOG.md`.

## What changes

A prompt plan now runs its last layer in this order: norm, K, V and RoPE on K for
every row; then Q and everything after it for the prompt's last row alone.

- A step without logits stops after RoPE on K. Before, it stopped before the final
  norm, one whole layer later.
- A step with logits runs the rest on one row, with the kernels of a decode step.

Decode plans and their launch descriptors don't change.

## Board

jetson-nano-2, cold power-on boots from the session slot, `clocks fixed`, `clocks`
read before and after (CPU 1728, GPU 1020, memory 3199 MHz, 0 changes), sessions of
`--ctx 4096`, greedy. Prompts: p1 (64 tokens on Qwen, 66 on Llama), L512 and L2048.

The comparison is #1811's image on the same board
(`../kernels/slmos-3`, `../kernels/slmos-4`, four boots), not a new run of it.

## Boot 0, diagnostic image: the shared memory fields, and Llama's 66 tokens

This branch plus the diagnostic commit `7083c76e8` of
`evidence/1744-prefill-profile`: a switch that sets the fields on every prompt
launch, and a log of each prompt step. It never goes to main.

For each model the phases A1 (fields as #1811 sets them), B1 (on every prompt
launch), A2, B2, each with a warm-up prompt and then 5 runs of each prompt. The
figure is the GPU time of the prompt from `slm stats 0 --gpu`, median of the runs.
The old third setting, all launches but the Q6_K matmul, is gone: that matmul runs
on a pf kernel now, which has the fields already.

**Rule.** The fields go on every prompt launch only if, comparing both B phases
with both A phases, B is at least 0.5 % faster at 512 or 2048 tokens on one model
and on neither model more than 0.2 % slower at any length. Otherwise the
descriptors stay as they are.

**Expected.** 1.2 ms per step was gained on old main. If that holds per step, 2.4 ms
at 512 tokens and 9 at 2048, about 1 % on both. It may be nothing.

Then one session per model with a timestamp after every launch: p1 and L512, twice
each, `slm gpu profile 0` after each. Its lines go to the serial console.

## Boots 1 and 2, the image of the pull request

First token, ms, median of the runs of a boot:

| Model | Tokens | #1811 | expected | bar (at most) |
|---|---|---|---|---|
| Qwen | 64 | 45 | 44 | 45 |
| Qwen | 512 | 252 | 244 | 248 |
| Qwen | 2048 | 1033 to 1038 | 998 | 1012 |
| Llama | 66 | 50 | 48 | 49 |
| Llama | 512 | 188 | 177 | 181 |
| Llama | 2048 | 781 | 733 | 748 |

How the expected values are derived: a 256-row step at position 0 takes 120.5 ms of
GPU time on Qwen and 91.2 on Llama, about 4.2 ms and 5.6 ms a layer without the LM
head. The last layer has a Q6_K `ffn_down`, so it costs a little more than the mean.
Its norm, K, V and RoPE stay (0.15 to 0.2 ms). A step with logits still runs the rest
on one row, 0.45 ms on Qwen and 0.6 on Llama, from the time of a one-row step.
Attention grows with the position and is saved too.

- **Decode**: at least 99.5 % of #1811's 62.63 / 61.86 / 58.94 tok/s on Qwen and
  80.08 / 79.24 / 76.25 on Llama.
- **Prompt lengths**: none of the 51 lengths of `sweep.py` slower than #1811's median
  by more than 0.3 ms of GPU time. Lengths of one token don't change.
- **Texts**: the six benchmark texts and the 24 texts of odd lengths equal #1811's.
  The last row now goes through other kernels, which round differently, so a text may
  part at a near tie; it passes only if the two tokens are within the existing 0.2
  rule.
- **`slm gpu opcheck 0`**: 0 failed on both models.
- **`slm gpu golden`** and **`slm golden 0`**, each also with `batch`, on an image with
  the fixtures: PASS, limit 0.1 unchanged. `drop-bias` fails, as it must.
- **`slm outcheck 0`**: PASS on both models.
- **`slm gpu inject hang`**: the prompt goes on after the recovery with the text of an
  undisturbed run, and the next prompts run at full speed.
- **`slm gpu profile 0`** on the image of the pull request: the prefill lines show the
  last layer's launches as `last row`.
