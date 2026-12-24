# Proof runs on jetson-nano-2 (#1744)

Written before the images were booted. main is `slmos-1/main/` (`4eb0b1e38`).
Every timed series runs after `clocks fixed`, with `clocks` read before and after
(1728 / 1020 / 3199 MHz, 0 changes). A series without that is void.

| Boot | Image | For |
|---|---|---|
| A | golden image (`SLM_REAL_GOLDEN=ON SLM_GPU_GOLDEN=ON`) | the checks against the CPU |
| B | production image | speed, texts, outcheck, race, hang |
| C | production image, after a power cycle with at least 45 s off | speed and texts again |

If an image of a later commit differs in code that runs on the board, B and C are
repeated on it.

## Bars

1. First token, ms, on B and on C: Qwen at most 48 at 64 tokens, under 272 at
   512, under 1107 at 2048; Llama at most 53 at 66, at most 195 at 512 and at most
   800 at 2048.
2. Decode at least 62.29 / 61.54 / 58.64 tok/s on Qwen and 79.67 / 78.83 / 75.86
   on Llama.
3. No length of the sweep more than 1 ms slower than on main. Qwen at 137 to 193
   tokens and Llama at 137 to 193 within 3 ms of LOG.md's expectation.
4. Texts: the 24 odd-length ones and the benchmark texts equal main's. One that
   differs has to be a near-tie by the 0.2-logit rule.
5. `slm gpu opcheck 0`: 0 failed on both models at 1, 2, 9, 63, 64, 65, 129 and
   256 rows.
6. `slm gpu golden`, `slm gpu golden batch`, `slm golden 0`, `slm golden 0 batch`:
   PASS with the tolerances of main. `slm golden 0 drop-bias` fails, as it must.
7. `slm outcheck` on both models: PASS.
8. `nvgpu cold race` beside prompts of 2048 tokens: 0 wrong, 0 errors, no round
   over 5000 ms.
9. `slm gpu inject hang`: the prompt gives main's text after the recovery, and the
   next prompt runs on the GPU at full speed.
