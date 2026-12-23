# Second run: the cut and pf at 2 to 8 rows (#1744)

Written before the image was booted. The image is this branch with the cut of
LOG.md ("What the sweep changed") and pf8 at 2 to 8 rows for N up to 2048. One
cold boot on jetson-nano-2, `clocks fixed`, the series of METHOD-slmos-1.md.

## Prediction (derived), GPU ms of the prompt

| Tokens | Qwen before | Qwen now | Llama before | Llama now |
|---|---|---|---|---|
| 2 | 28.6 | 26.4 | 24.5 | 18.7 |
| 8 | 29.4 | 27.2 | 25.1 | 19.3 |
| 65 | 56.6 | 52.2 | 45.7 | 38.4 |
| 129 | 97.3 | 78.1 | 69.3 | 62.0 |
| 130 | 97.2 | 89.2 | 69.3 | 68.7 |
| 136 | 97.5 | 90.0 | 69.6 | 69.3 |

## Pass bars

- 65, 129, 130 and 136 tokens: within 2 ms of the prediction, and no measured
  length more than 1 ms slower than main (`slmos-1/main/`).
- Every other length within 1 % or 1 ms of `slmos-1/new/`, whichever is more.
- The benchmark prompts and decode meet the bars of METHOD-slmos-1.md.
- opcheck: 0 failed for both models. The texts equal main's.
- The rule is applied once more to the new sweep. If another rule in the table is
  then better by more than 1 ms, that rule is taken and its lengths are timed.
