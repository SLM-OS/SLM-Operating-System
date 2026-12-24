# Where Qwen's prompt time goes: SLM-OS against llama.cpp (#1744)

Written before the first counted run. Changes and surprises go in `LOG.md`.

**Question.** Which GPU kernels make SLM-OS's first token later than
llama.cpp's on Qwen2.5-1.5B (Q4_K_M), at 512 and 2048 prompt tokens, and how
much of the difference is outside the kernels? Nothing is optimised here.

**Board.** jetson-nano-2, one board for both systems. SLM-OS boots are cold
power-on boots from the session slot (`--session --no-reboot`, at least 45 s
off). SLM-OS runs with `clocks fixed`; `clocks` is read before and after, and
the figures count only at CPU 1728 MHz, GPU 1020 MHz, memory 3199 MHz and 0
clock changes. SD Linux runs with `nvpmodel` MAXN_SUPER and `jetson_clocks`.

**SLM-OS image.** main `e682a8cb` plus two commits. `88023120c` makes `slm gpu
profile` print the last prompt step per kernel and tensor (printing only).
`7083c76e8` is diagnostic only: a log of the last prompt's steps, and two
options for the shared memory fields of the QMD (the per-launch descriptor).
Without an option the QMDs are main's.

*Added later:* the image that ran was built from `f9b2a390a`, which is `7083c76e8` plus
this file and the tools (`LOG.md`). These hashes are those of the branch
`evidence/1744-prefill-profile`. On main the printing change and this evidence have
other hashes, and the diagnostic commit is left out, so `tools/slmos_profile.py`'s
`smcfg-*` phases and the step log need that branch.

**llama.cpp.** `1579b025`, the build of #1488 (`tools/install_linux.sh`).
`llama-server` is profiled, because it is what the first-token figures are
measured on; `llama-completion`, profiled in #1488, evaluates the prompt's last
token on its own. Kernel times come from CUPTI (`cupti_kernels.c`).

**Prompts.** `scripts/bench/prompts/` p1 (64 tokens), L512 (512) and L2048
(2048), greedy, a fresh context for every run.

## SLM-OS runs, on each of two cold boots (`tools/slmos_profile.py`)

| Phase | Options for `slm launch` | Prompts and counted runs |
|---|---|---|
| A1 | `wfi lean` (main's) | p1 with 256 tokens x3, L512 x5, L2048 x5 |
| P | `wfi lean profile` | p1 x3, L512 x3, L2048 x3 |
| B | `wfi lean smcfg-all` | as A1 |
| C | `wfi lean smcfg-notq6` | as A1 |
| PB | `wfi lean profile smcfg-all` | L512 x2 |
| A2 | `wfi lean` again, to show drift | as A1 |

One more run of each prompt comes first in every phase and is not counted.
`slm gpu smoke 400` x3 gives the cost of a launch plus a barrier.

- The last step of p1, L512 and L2048 is a 64-row step at position 0, 448 and
  1984. It has the final norm and the LM head; the steps before it do not.
- A profiled launch's time runs from the end of the launch before it to its
  own end, with a wait for idle after every launch. So it includes the launch
  cost, and `attn_q`, `attn_k` and `attn_v`, which overlap in a normal step,
  run one by one. The sum is compared with the unprofiled step, and the
  difference is reported.
- Per step the log has CPU times: start, token copy and cbuf patches, GPU run
  (submit to return), what follows it, and the GPU's own start-to-end time.

## llama.cpp runs (`tools/llamacpp_profile.sh`)

`-ub 512` (the default) and `-ub 64`, each with and without CUPTI, p1, L512
and L2048, 1 + 5 requests of 8 tokens each. The first request is not counted.

## Reduction (`tools/gap_table.py`)

- Medians over the counted runs, per class. Classes on both sides: `attn_q`,
  `attn_k` + `attn_v`, `attn_output`, `ffn_gate` + `ffn_up` + SwiGLU
  (llama.cpp runs these as one kernel), `ffn_down` Q4_K, `ffn_down` Q6_K,
  attention (with the KV cache write), residual add, RMSNorm, RoPE, embedding,
  LM head.
- llama.cpp's activation quantize and fixup kernels count with their matmul, and so do
  its bias adds after `attn_q`, `attn_k` and `attn_v`: SLM-OS's matmul kernels
  do that work inside.
- Everything is given in ms per 64 prompt tokens. llama.cpp: the sum over all
  prompt passes, divided by (tokens / 64). SLM-OS: the mean of the profiled
  steps at position 0 and at the prompt's end, with the LM head and the final
  norm divided by the number of steps. This takes attention time to grow
  linearly with the position; the step at 448 is checked against the line from 0
  to 1984.
- Work per launch (multiply-adds, weight and activation bytes) is computed
  from the shapes, not measured.
