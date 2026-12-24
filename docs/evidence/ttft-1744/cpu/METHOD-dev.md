# Plan: CPU time before the first prompt step, development boots (#1744)

Written before the images were booted. jetson-nano-2, cold power-on boots from the
session slot, `clocks fixed` with `clocks` read before and after (CPU 1728, GPU
1020, EMC 3199 MHz, 0 changes; a series without that is void), Qwen2.5-1.5B and
Llama-3.2-1B at `--ctx 4096`, greedy, prompts p1, L512 and L2048 of
`scripts/bench/prompts`, two runs each. Tool: `tools/boot.sh`.

These boots are for the split and for development. The boots that count for the
PR come after main is merged in, with their own plan.

| Boot | Image | For |
|---|---|---|
| diag | this branch plus `diag.patch` | where the CPU time went |
| dev | this branch | speed, texts, outcheck, inject hang |

## Known before

Profile of main (`origin/evidence/1744-prefill-profile`, Qwen): tokenizing 4.27 ms
at 512 tokens and 16.21 at 2048; from tokens to the first step 7.89 ms at both.
#1811's first token, ms: Qwen 45 / 252 / 1033 to 1038, Llama 50 / 188 / 781.

Host (x86, release profile, other load on the machine), best of many: the RoPE table of 4096
positions 8.7 ms for a 128-wide head (Qwen) and 4.1 ms for 64 (Llama); the
scratch's other buffers about 0.3 ms. Tokenizer, us per token at 2048 tokens:
Qwen 7.4 before, 0.51 after; Llama 2.7 before, 0.39 after.

## diag: predictions

After each prompt the image prints the clock at each stage of the first token,
then makes the RoPE table and the whole scratch once more and times them.

1. The RoPE table takes 6.5 to 8 ms on Qwen and 3 to 5 ms on Llama, at least 85 %
   of the whole scratch. The whole scratch is 7.4 to 8.2 ms on Qwen. If it is not, the reading of the code
   is wrong and the rest of the 7.9 ms has to be found.
2. Tokens to first step: under 0.3 ms.
3. Tokenizing on Qwen: 0.2 to 0.6 ms at 512 tokens, 0.8 to 2.0 ms at 2048.

## dev: predictions and bars

| Model | Tokens | #1811 | predicted | bar: at most |
|---|---|---|---|---|
| Qwen | 64 | 45 | 37 | 39 |
| Qwen | 512 | 252 | 240 | 243 |
| Qwen | 2048 | 1033 to 1038 | 1010 to 1016 | 1020 |
| Llama | 66 | 50 | 46 | 47 |
| Llama | 512 | 188 | 183 | 185 |
| Llama | 2048 | 781 | 772 | 776 |

- Decode at least 62.29 / 61.54 / 58.64 tok/s on Qwen and 79.67 / 78.83 / 75.86 on
  Llama (#1811's bars, 0.5 % under main).
- Texts of the benchmark prompts equal to those of #1811's boot D
  (`../kernels/slmos-4/D`).
- `slm outcheck` on both models: PASS.
- `slm gpu inject hang`: the prompt gives the usual text after the recovery and the next
  prompt runs on the GPU at full speed. This is the recovered channel, not the
  CPU: with `inject hang` the CPU takes over only if the rebuild fails. The
  fallback to the CPU is covered by host tests.
