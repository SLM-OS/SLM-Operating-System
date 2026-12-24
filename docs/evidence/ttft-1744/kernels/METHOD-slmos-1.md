# First run of the 256-row prompt steps on SLM-OS (#1744)

Written before the images were booted. It decides how a prompt is cut into
steps; the final proof is a later run on the final head.

## Images

- `main`: origin/main `4eb0b1e38`, 64-row steps.
- `new`: this branch, up to 256 rows a step on the pf matmuls.

One cold power-on boot each on jetson-nano-2, `clocks fixed`, clocks read before
and after each series. Qwen2.5-1.5B and Llama-3.2-1B, `--ctx 4096`, greedy.

## Measured on each

1. `tools/sweep.py time`: 51 prompt lengths from 1 to 2048 tokens, three runs,
   first token and GPU time of the prompt.
2. `tools/sweep.py texts`: 12 odd lengths of real text, 64 tokens generated.
3. The three benchmark prompts, 256 tokens, as `run_cycle.py` sends them.
4. On `new` also `slm gpu opcheck 0` for both models.

## Prediction (derived)

The bench has the matmuls at 15.4 ms less per 64 rows for Qwen at 256 rows and
5.1 ms less for Llama. The matmuls of #1166 gave 14.0 ms of the 16.3 that their
bench promised, so 0.86 to 1.0 of the sum is expected here.

| Model | Tokens | main | predicted | must be |
|---|---|---|---|---|
| Qwen | 64 | 55 | 50 | at most 55 |
| Qwen | 512 | 374 | 251 to 268 | under 272 |
| Qwen | 2048 | 1546 | 1053 to 1124 | under 1107 |
| Llama | 66 | 56 | 54 to 60 | at most 57 |
| Llama | 512 | 226 | 185 to 191 | at most 226 |
| Llama | 2048 | 935 | 772 to 795 | at most 935 |

Decode is not touched: at least 62.29 / 61.54 / 58.64 tok/s on Qwen and
79.67 / 78.83 / 75.86 on Llama, the bars of the run before.

Session arena at `--ctx 4096`: 131 MB, 118 on main.

opcheck: 0 failed at 1, 2, 9, 63, 64, 65, 129 and 256 rows. Texts: those of
main; one that differs has to be a near-tie by the 0.2-logit rule.

## Rule for cutting a prompt

A step of 65 rows pays for a second, nearly empty group of 64 in every CTA, so
64 rows and then 1 may be faster. With f(n) the GPU time of a prompt of n tokens
from the sweep, for every n up to 256 compare f(n) with the smallest f(a) + f(n - a).

- No n gains more than 1 ms by a cut: one step for every remainder, as now.
- Otherwise the decoder cuts by one rule in terms of the row count alone, the
  simplest that keeps every measured length of both models within 1 ms of its
  best, or, if none does, the one with the smallest worst loss.
- No length may be slower than on main by more than 1 ms after that.

f is measured at position 0. A second part would run at position a, where
attention is slower by a few us per position and layer; that is ignored.

If a kernel of today is faster than pf at some row count from 9 to 63 (from
opcheck at 9 and 63 rows, and the sweep between), the encoder keeps it there.
