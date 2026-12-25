# SLM GPU program: design and evidence

The decision and its reasons are in [ADR 0003](../adr/0003-slm-gpu-graph.md).
This page holds how the program is built, how it is checked, and the
engineering measurements behind the ADR. Shell verbs and the board checks are in
[Running the checks on a board](#running-the-checks-on-a-board); how SLM-OS brings
the GPU up and submits work is in [`../gpu.md`](../gpu.md).

**Current figures are in [`../results.md`](../results.md#language-model-inference-against-linux-jetson)**
(jetson-nano-2, 2026-12-24, commit `429a2dac3`, five cold boots per side). After a short prompt
the GPU program decodes Qwen2.5-1.5B at 62.58 tok/s and Llama-3.2-1B at 80.15,
against 45.11 and 67.35 for llama-server (llama.cpp `1579b025`, CUDA 12.6, all
layers on the GPU, stock settings), with 256 greedy tokens, the same GGUF files
and identical clocks (MAXN_SUPER plus `jetson_clocks`: GPU 1020 MHz, memory
3199 MHz). Its first token comes after 36, 232 and 976 ms on Qwen (64, 512 and 2048
prompt tokens) against 52.6, 272.1 and 1108.0 ms, and after 44, 172 and 725 ms on Llama
(66, 512 and 2048) against 41.4, 201.8 and 816.7 ms. Over
[22 prompt lengths](../results.md#first-token-at-other-prompt-lengths), two boots per side, it is ahead of
llama.cpp at all of them on Qwen and at 19 on Llama, and behind on Llama at 66 and 80
tokens: a prompt just past a multiple of 64 pays for rows that are not used. Every other figure on this page is engineering
history: a dated measurement on an older build, kept for the decision it
supported.

Terms used below:
- **p1, p2, p3:** the three fixed benchmark prompts
  (`scripts/bench/prompts/`).
- **The bar from ADR 0001:** the original target, llama.cpp CUDA on JetPack
  at the time (43.0 tok/s decode, 74 ms for a 63-token prefill).
- **The DoD:** the definition of done of #475, the GPU-program work item; its
  60 % tensor-core target was replaced by ADR 0005.
- **C3K:** the #475 kernel-tuning stage whose kernels were developed in the
  native harness under JetPack (section "Kernels under JetPack").
- **Step page:** a small control page the CPU writes before each step (token
  ids, positions) and the kernels read.
- **Tier:** which backend an operator is allowed to use (GPU or CPU), set per
  op class.

**Model support.** The plan builder accepts a model whose activation sizes
are multiples of 256 and whose matmul weights are Q4_K or Q6_K. Qwen2.5-1.5B
is the model it was built and checked for. Llama-3.2-1B is supported too: its
GPU output was wrong from the first token until the RoPE pairing fix
([#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431), below), and it now
matches the CPU path (`slm outcheck`, 16 of 16 tokens on three boots). SmolLM2-135M is refused
(hidden size 576), and `--gpu auto` runs it on the CPU.

## How a program is built

- `slm launch` builds the plan in Rust (`runtime/src/slm/gpu_program.rs`).
  `kernel/gpu/slm_prog.c` encodes each op for its kernel, and
  `kernel/gpu/nvidia/ga10b_prog.c` writes the pushbuffer, QMDs and cbufs.
- Weights are the GGUF tensor bytes mapped into the cold channel's VM on
  64 KB PTEs, without a copy. Weights and activations are cacheable; QMDs,
  cbufs, the pushbuffer, semaphores and the step page are volatile. One L2
  evict per step makes the logits visible to the CPU.
- The session arena holds activations, the KV cache, QMDs, cbufs and
  pushbuffers: 132 MB at `--ctx 4096` for Qwen2.5-1.5B and 147 MB for
  Llama-3.2-1B (118 and 133 with the 64-row steps before #1744).
- For Qwen2.5-1.5B the program has 423 launches and 310 barriers. A step is
  one GPFIFO entry. Barriers and the drains are described below.
- The embedding lookup runs on the GPU. KV append needs no op: the K and V
  projections write the position's cache slot. Kernels read positions and
  token ids from the step page, so a decode step patches 84 cbufs.
- The kernel ABI comes from `scripts/cuda/slm/MANIFEST.json`.
  `scripts/cuda/gen-slm-kernel-table.py` checks the parameter offsets and
  generates the table the encoder uses.

### Prompt steps without logits (#1166)

A prompt goes in as steps of up to 256 rows (64 before #1744), and only the last
step's logits are sampled from. The final RMSNorm and the LM head took 3.6 ms of a step on
Qwen2.5-1.5B and 4.6 ms on Llama-3.2-1B, so the other steps leave them out.
Since #1744 they also leave out nearly all of the last layer: nothing but the final
norm reads its output, and later tokens only need its K and V.

- The prefill program has two pushbuffers over the same QMDs and cbufs: the
  whole one, and one cut right after the last launch that writes the KV cache
  (`Plan::logits_from`, found from the plan's writes by `after_last_cache_write`;
  `slm_prog_cut`, `ga10b_prog_cut`). A step picks one by its GPFIFO entry. The
  whole pushbuffer holds the same commands as without a cut.
- **The last layer of a prefill plan** runs its norm, K, V and RoPE on K for every
  row, then the cut, then Q, attention and the feed-forward part for the last row
  alone. Only that row's logits are read, so the other rows' output of the layer has
  no reader. The one-row launches use the kernels of a decode step. They read x, its
  norm and the token's position at the batch's last row (`Ref::DataLastRow`,
  `Ref::StepLastRow`) and write row 0 of the other buffers. Q moves behind the cache
  writes, which it shares nothing with but its input. This costs the prefill plan one
  barrier more than the decode plan, whose order did not change.
- The last row's result can differ in rounding from a step that runs the layer on
  all rows, because the one-row matmuls add up in another order.
- The decoder asks for logits on the prompt's last step and on every decode
  step. `slm golden`, `slm gpu golden` and `slm outcheck` ask for them wherever
  they compare. The replay after a channel recovery only fills the KV cache, so
  it runs without logits, then repeats the failed step as it was asked for.
  `slm gpu opcheck` builds its own one-launch programs and is not affected.
- A single row always runs the whole decode program. Without logits only the
  copy to the caller is saved.

Three checks keep an older step's logits from being used:

1. `GpuProgram::run_no_logits` has no output argument, and the decoder empties
   its buffer before such a step. A caller that sampled anyway would end the
   prompt with "no logits".
2. The cut pushbuffer ends with its own semaphore payload. If the wrong one
   ran, the wait times out and the step fails.
3. Before a step with logits, a NaN bit pattern that no kernel produces goes
   into `logits[0]`. If it is still there afterwards, the step fails with "GPU
   step wrote no logits" and the session replays on the CPU.

Host tests: `the_cut_is_right_after_the_last_cache_write` (a cut one launch earlier or
later fails it, for 1 to 28 layers), `the_last_layer_runs_on_the_last_row`,
`split_prompts_give_the_same_logits` (bit for bit in the software GPU, also with one
layer), `only_the_last_prompt_batch_makes_logits`,
`run_no_logits_fills_the_cache_as_run_does`, `stale_logits_are_refused`,
`a_step_without_logits_empties_the_buffer`,
`a_failed_step_without_logits_changes_nothing` and
`stop_during_a_step_without_logits` (`make runtime-test`), `test_prog_cut`,
`test_run_cut_uses_the_cut_entry` and `test_cut_timeout_with_recovery` (`make
test`). On a board, `slm golden 0
batch` splits each prompt in two, the first part without logits, before it
runs the prompt as one step.

**Measured** together with the SwiGLU and add kernels below, on jetson-nano-2,
2026-12-22, cold power-on boots. Before: `50548717`, median of five boots.
After: `b56d26c9`, two boots, which agreed to 1 ms and 0.02 tok/s. A boot's
figure is the median of runs 2 to 6.

| Model | Prompt tokens | First token before, ms | Predicted | Measured | Decode before, tok/s | Measured |
|---|---|---|---|---|---|---|
| Qwen2.5-1.5B | 64 | 77 | about 70 | 70 | 53.66 | 53.93 |
| Qwen2.5-1.5B | 512 | 567 | about 491 | 483 | 53.09 | 53.36 |
| Qwen2.5-1.5B | 2048 | 2325 | about 2010 | 1973 | 50.93 | 51.17 |
| Llama-3.2-1B | 66 | 95 | about 87 | 86 | 57.86 | 58.02 |
| Llama-3.2-1B | 512 | 747 | about 686 | 678 | 50.39 | 50.51 |
| Llama-3.2-1B | 2048 | 6214 | about 5960 | 5923 | 33.94 | 33.99 |

The predictions were 8 to 37 ms too high from 512 tokens up. The cause of that
gap was not looked into. The generated texts are the baseline's.

At equal positions the cut saves 4.6 ms on Llama and 3.7 ms on Qwen, as the
profile of the two launches says. This comes from 64-row steps at position 0:
the full step of `50548717` minus the cut step, 8.7 ms (Llama) and 10.6 ms
(Qwen), less what the SwiGLU and add kernels save on a full step under the
profiler, 4.1 and 6.9 ms. One check looked wrong at first. The last full step
of the 512-token Llama prompt took 12.2 ms more than the cut step before it,
against an expected 4.0 to 5.5. Those two steps are 64 positions apart, and
`slm_gqa_w8`, which Llama's attention runs on, takes time in proportion to the
position: 8.4 µs per position and layer from position 0 to 128, and about
9.5 µs from 128 to 384, where one of the two steps ran under the profiler and
the other did not. For 64 positions and 16 layers that is 8.6 to 9.8 ms. It
leaves 2.4 to 3.6 ms for the norm and head, 1 to 2 ms less than the 4.6. No
measurement explains that difference. A comparison at equal positions (one
more prompt, of 536 tokens) was prepared but not run.

**Measured for the last layer (#1744)** on jetson-nano-2, 2026-12-23: two cold
power-on boots of `43983cbfa` against #1811, which has the same kernels and the whole
last layer in every step. First token in ms; decode did not change (within 0.2 %):

| Model | Prompt tokens | Before | Predicted | Measured |
|---|---|---|---|---|
| Qwen2.5-1.5B | 64 | 45 | 44 | 44 |
| Qwen2.5-1.5B | 512 | 252 | 244 | 244 |
| Qwen2.5-1.5B | 2048 | 1033 to 1038 | 998 | 999, 1002 |
| Llama-3.2-1B | 66 | 50 | 48 | 48 |
| Llama-3.2-1B | 512 | 188 | 177 | 177 |
| Llama-3.2-1B | 2048 | 781 | 733 | 734 |

None of 51 prompt lengths became slower, and the 30 texts compared are the same. Two
more boots after merging main (`ae976d795`) gave the same times to 2 ms. Of
Llama's 48 ms at 66 tokens, about 42 are kernels over 66 rows, 3 the LM head and the
last row, and 3.8 the CPU path's buffers, which are filled before the first step
whether or not they are used. The matmuls compute whole groups of 64 rows, so 66 rows
cost nearly what 128 do ([log and what could still be
saved](../evidence/ttft-1744/program/LOG.md#where-llamas-48-ms-at-66-tokens-go)).

Setting the QMD's shared memory fields on every prompt launch was measured on the same
day and gained nothing (at most 0.3 %, limit 0.5 %), so `write_sm_config` still sets
them only where a kernel needs them.

### Barriers and drains

A barrier is a pushbuffer immediate between two launches that depend on each
other. The default is WAIT_FOR_IDLE alone, with each QMD invalidating shader
data on its own (the "lean QMD" option); `slm gpu opts <wfi-flush|flush|wfi>
[lean] [profile] [simt]` selects the alternatives for the next launch.

- **Prologue:** INVALIDATE_SKED_CACHES, the texture-header cache and all shader
  caches, so no state from a previous submission is reused.
- **End of step:** WAIT_FOR_IDLE, then INVALIDATE_SHADER_CACHES with DATA and
  FLUSH_DATA, then a semaphore release that also writes the GPU timestamp.
  The release alone fired about 1 µs after launching a kernel that was still
  running, which returned half-computed logits: a REPORT_SEMAPHORE release does
  not wait for launched grids.
- **Profile marks:** with `--profile`, the same drain before each class
  boundary's timestamp.
- **The v7 dispatcher** (operator library, MNIST, scheduler and eviction
  pipelines) had the same gap until #1345 (94f8d160, 2026-12-03): GR was still
  busy when its trailing semaphore matched on 140 of 140 dispatches, and after
  a GPU-program run 23 of 80 RMSNorm smokes read stale output. Its trailing
  entry is now the same drain (`ga10b_build_compute_drain_sema_release_pushbuffer`):
  GR idle at the match on 140 of 140, no stale result. The pre-v7 per-op path,
  which also lacked the drain (#1344), was removed with the kexec path. The
  same change added `slm outcheck` (below).
- **Pinned by host tests** (#1371, 609e5a06, 2026-12-05): one per drain in
  `ga10b_prog.c` (between launches, with the lean QMD, before the end release,
  in the prologue, before a profile timestamp, the profile mark under a
  flush barrier, and before the cut pushbuffer's end release) and `test_v7_trailing_semaphore_is_drained`, all in
  `host-tools/gsp-harness/test_ga10b_bringup.c` (`make test-ga10b-bringup`).
  Each fails if its drain is removed.

### Kernel selection

| Op | Decode (1 row) | Prefill, 2 to 8 rows | Prefill, 9 to 256 rows |
|---|---|---|---|
| Q4_K / Q6_K matmul, N above 2048 | `_b1`; Q6_K: `_b1s` | `_b8` | `_pf8` or `_pf16` ([below](#matmuls-for-steps-of-up-to-256-rows-1744)) |
| Q4_K / Q6_K matmul, N up to 2048 | `_b1`; Q6_K with N of 1024 and more: `_b1s` | `_pf8` | `_pf8` or `_pf16` |
| Q4_K matmul, weights not 16-byte aligned, or Q6_K at an odd address (steps stay at 64 rows) | as above | `_b8` | N above 256: `_bs` (Q4_K), `_bs16` (Q6_K); smaller N: `_b8` split per x tile of 8 rows |
| RMSNorm | `_w8` (block 32x8) | `_w8` | `_w8` |
| GQA, head dim 128, whole groups | `slm_gqa_hmma_dec` | `_hmma_dec` to 2 rows, then `_hmma_pf` | `slm_gqa_hmma_pf` |
| GQA, head dim 64, whole groups (#1488) | `slm_gqa_hmma_dec_hd64` | `_hmma_dec_hd64` to 2 rows, then `_hmma_pf_hd64` | `slm_gqa_hmma_pf_hd64` |
| GQA, other shapes (tiny test model) | `slm_gqa_w8` | `slm_gqa_w8` | `slm_gqa_w8` |
| SwiGLU, residual add | `_w8` (block 32x8, up to 64 CTAs) | `_w8` | `_w8` |

SwiGLU and add used to launch one warp of 32 elements per CTA. A 64-row
SwiGLU was then 17920 CTAs on Qwen2.5-1.5B and took about 250 µs. The add
and the Llama SwiGLU took time in proportion to their CTA count as well, at
70 to 90 CTAs per µs, while RMSNorm read and wrote 400 KB in 13 µs with 64
CTAs. The launches were the cost, not the arithmetic. `slm_swiglu_w8` and
`slm_add_w8` loop over `span` chunks of 512 elements per CTA, with the same
arithmetic and rounding as the kernels they replace (#1166).

Decode uses them too. One row of Qwen2.5-1.5B is then 3 CTAs for the add
(48 before) and 18 for the SwiGLU (280 before). Three CTAs leave five of the
eight SMs idle, so the effect on decode had to be measured, not derived from
the prompt's: decode is 0.1 to 0.5 % faster (table above). `scripts/cuda/harness/run-ew-w8-check.sh` runs both kernels
under JetPack at these and larger sizes, against the CPU reference and against
the kernels they replace, with three mutants that must fail.

x must be 16-byte aligned. Shaders come from `make oplib-shaders` with host
CUDA 12.0. When the operator library in use is older than a kernel in this
table, the program takes that kernel's predecessor (`slm_gqa_w8`, `_b1`,
`_ahead` and `_bs16` for `_pf*`, `_bs`) and
prints one line per session for each kind (`older_sass` in `kernel/gpu/slm_prog.c`).
Without the `_pf*` kernels a step stays at 64 rows (`slm_prog_max_batch`).

### Matmuls for steps of up to 256 rows (#1744)

The matmuls of the next section read every weight again for each 64 rows of x.
`scripts/cuda/slm/slm_mm_pf.cu` holds four kernels that read them once for up to
64 rows (`_pf8`) or 128 (`_pf16`) per CTA, each for Q4_K and Q6_K, and are cheaper
per row as well: Q4_K scales are multiplied into the weights before the tensor
core instruction, and Q6_K needs no sum of x. The file's header has the details.

| Kernel | Registers | Shared memory per CTA | SM_CONFIG min/target/max |
|---|---|---|---|
| `slm_mm_q4k_hmma_pf8` | 106 | 44 KB | 17/34/42 |
| `slm_mm_q4k_hmma_pf16` | 167 | 68 KB | 26/42/42 |
| `slm_mm_q6k_hmma_pf8` | 104 | 64 KB | 17/34/42 |
| `slm_mm_q6k_hmma_pf16` | 136 | 78 KB | 26/42/42 |

**Launch.** Grid x counts the groups of 64 or 128 x rows, grid y the groups of
16 nw weight rows, so CTAs that read the same weights start next to each other.
`_pf16` runs 6 warps and is taken when more than 64 rows are in the last group of
128 and N is above 512. Otherwise `_pf8` runs with 8 warps for N above 2048 and
4 to 8 below. From 2 to 8 rows `_b8` stays the faster one for N of 8192 and 8960.

**Step size.** `SLM_PROG_PROMPT_ROWS` is 256. Under JetPack the matmuls take
28.2 ms per 64 rows at 256 rows and 27.4 at 512 on Qwen2.5-1.5B (43.6 before), so
512 rows would save another 3 % at twice the extra arena and twice the wait for
the other GPU consumers. This is a choice, not a limit.

**Short remainders.** Kernels that take x in groups pay for a full group when few
rows are left. `prompt_step_rows` (`gpu_program.rs`) therefore cuts 65 rows at 64,
and 129 to 193 at 128. No measured length is more than 1.7 ms from its best cut.

**Other consumers of the channel.** While a step is in flight the scheduler and
eviction dispatches take their CPU fallback at once; MNIST waits for the step to end,
with its caller's interrupt state restored, so a caller that comes with interrupts
masked spins masked for that long. On Qwen the longest step takes, in ms:

| | 64 rows, before #1744 | 256 rows |
|---|---|---|
| At position 0 (measured) | 46 | 120 |
| Mean over a prompt of 2048 tokens (measured) | 48 | 128 |
| Last step of that prompt (derived: linear in the position, plus the LM head) | about 53 | about 138 |

These are from before the last layer was cut, which shortened them: 117 ms at position 0
and 122 ms on average, both measured.

With `nvgpu cold race` beside prompts of 2048 tokens, the slowest round took 136 ms;
all 1600 results were right. The 5 s step deadline is far off. The cost to the other
users is tracked in
[#1815](https://github.com/SLM-OS/SLM-Operating-System/issues/1815).

**Stopping a prompt.** A stop is looked at between steps (`decoder.rs`), so it waits up
to one step: the same times.

**Memory at a small context.** A step never has more rows than `--ctx`, so the arena
has room for the smaller of 256 and that (host test
`a_small_context_gets_a_small_batch`). On jetson-nano-2 the arena is 10 MB at `--ctx 100`
for both models, against 132 MB (Qwen) and 147 MB (Llama) at 4096, and prompts that fill
a context of 100 or 65 give the same first tokens as at 4096
(`docs/evidence/ttft-1744/program/LOG.md`, boot 7).

**Time to first token** on jetson-nano-2, 2026-12-23, `clocks fixed`, ms. Before:
`4eb0b1e38`, one cold boot. After: `3f480a999`, two cold boots, which agreed to
3 ms at 2048 tokens and to 1 ms elsewhere. Two more boots after merging main
(`3ec050bf3`) gave the same times to 5 ms and 1 ms:

| Model | Prompt tokens | Before | After |
|---|---|---|---|
| Qwen2.5-1.5B | 64 | 54 | 45 |
| Qwen2.5-1.5B | 512 | 374 | 252 |
| Qwen2.5-1.5B | 2048 | 1545 | 1038 |
| Llama-3.2-1B | 66 | 56 | 50 |
| Llama-3.2-1B | 512 | 226 | 188 |
| Llama-3.2-1B | 2048 | 935 | 781 |

Other lengths, a prompt of n equal tokens, median of three:

| Tokens | Qwen before | after | Llama before | after |
|---|---|---|---|---|
| 1 | 23 | 23 | 16 | 16 |
| 2 | 36 | 35 | 29 | 24 |
| 9 | 46 | 40 | 30 | 27 |
| 65 | 67 | 58 | 43 | 40 |
| 100 | 94 | 68 | 59 | 52 |
| 129 | 112 | 84 | 70 | 64 |
| 193 | 157 | 121 | 97 | 89 |
| 200 | 172 | 123 | 110 | 91 |
| 257 | 202 | 142 | 124 | 105 |
| 511 | 371 | 251 | 225 | 187 |
| 513 | 385 | 263 | 234 | 196 |

None of the 51 lengths timed, 1 to 2048, got slower on either model. Decode did
not change, and all texts compared (24 of odd length, 6 benchmark prompts) are
those of before.

**Accuracy.** Every kernel stays within the limit of `slm gpu opcheck` (0.002 of
the value plus 0.03, unchanged) at 1, 2, 9, 63, 64, 65, 129 and 256 rows on both
models, but most matmuls are less exact than before. Largest error over the row counts
both builds ran (1, 2, 9, 63, 64), against the exact reference:

| Launch | Qwen before | after | Llama before | after |
|---|---|---|---|---|
| `mm_k` | 0.001 | 0.250 | 0.007 | 0.015 |
| `mm_q` | 0.007 | 0.031 | 0.007 | 0.015 |
| `mm_down_alt` | 0.007 | 0.015 | 0.007 | 0.007 |
| `mm_gate` | 0.003 | 0.007 | 0.003 | 0.007 |
| `mm_down` | 0.003 | 0.007 | 0.003 | 0.003 |
| `mm_o` | 0.007 | 0.007 | 0.001 | 0.003 |

At 65 to 256 rows none is larger, except Llama's `mm_down` with 0.007 at 256. An error
of 0.25 passes the limit only on a value above 110, where FP16 values are at least
0.0625 apart (0.25 from 256 on). Whether it is one FP16 step is not shown: opcheck
does not print the value.

The FP32 outputs, before that rounding, had a largest error of 4.1e-5 of the output's
RMS for Q4_K (2.4e-6 before) and 2.2e-5 for Q6_K (2.6e-6), limit 1e-3
(`jetpack-1/r2-bench.log`). The goldens against the exact reference, limit 0.1, in
batch form: `slm gpu golden` 0.026 (0.022 before), `slm golden` 0.036 (0.032). Fed one
token at a time they are unchanged, 0.021 and 0.036.

Checks: `make test-mm-pf-emu` runs the kernels lane by lane on the host with 28
mutants that must fail. Evidence and the runs' plans, written before them:
`docs/evidence/ttft-1744/kernels/`.

### The CPU before the first step (#1744)

The first token's time starts before tokenizing. Two parts of it ran on the CPU while
the GPU waited; both are gone or small now. Measured inside one boot of a diagnostic
image on jetson-nano-2, 2026-12-23, `clocks fixed`, `--ctx 4096`, ms:

| | Qwen before (profile) | Qwen now | Llama now |
|---|---|---|---|
| Tokenizing 512 tokens | 4.27 | 0.41 | 0.34 |
| Tokenizing 2048 tokens | 16.21 | 1.29 | 0.98 |
| From the tokens to the first step | 7.89 | 0.002 | 0.002 |

- **The CPU path's scratch.** Every prompt made the buffers of the CPU path, also a prompt
  on the GPU program, which never reads them. On that boot making them took 7.0 ms on Qwen
  and 3.7 ms on Llama, 96 to 97 % of it for the RoPE table of `--ctx` positions. A session
  on the program makes them only when a step fails and the CPU takes over
  (`fall_back_to_cpu`), together with the CPU's KV cache. If the heap has no room at that
  moment the prompt ends with `stop=no-logits`, as it did without room for the KV cache.
  About 0.9 ms of the 7.89 ms is not explained by the scratch.
- **The tokenizer.** Merging works on token ids with flat tables instead of byte strings in
  ordered maps ([`slm-integration.md`](slm-integration.md#inference-runtime-stack)). The ids
  are the same.

First token, ms, medians of two cold boots each on jetson-nano-2 (2026-12-24, `clocks
fixed`), main 177729973 against this change:

| | 64 / 66 tokens | 512 | 2048 |
|---|---|---|---|
| Qwen | 45 to 37 | 251 to 241 | 1035 to 1013 |
| Llama | 50 to 46 | 188 to 183 | 781.5 to 770 |

Decode stayed within -0.10 to +0.16 % of main's. The fallback was seen on the board after a
failed decode step; a failure in the first prompt step is covered by host tests only.
Where the timer starts and ends has not changed. Evidence and plans:
`docs/evidence/ttft-1744/cpu/`.

### Prefill matmuls with 16 rows per tile (#1166)

Since #1744 these run only with an operator library without the `_pf*` kernels;
`_bs16` also takes Q6_K weights at an odd address. This section describes them as
they were measured.

`scripts/cuda/slm/slm_mm_bs16.cu` holds two prefill matmuls that replace those
of `slm_mm_bs.cu`: `slm_mm_q4k_hmma_ahead` and `slm_mm_q6k_hmma_bs16`. A weight
is `scale * n - offset`, one scale and offset per sub-block, so every output
needs the sum of x over each sub-block. `_bs` spends one of the 16 rows of its
weight tile on a row of ones, and all 8 warps of a CTA compute the same sums
again. In both new kernels:

- the warp that loads an x tile computes its sub-block means once per CTA and
  leaves them in shared memory;
- the offsets of a 256-element block are applied together after it, by one
  mma (Q4_K) or two (Q6_K) whose 16 columns are sub-blocks;
- the freed tile row holds a weight row, 16 per tile instead of 15.

The Q4_K kernel also stages its weights and block headers in shared memory
next to x. `cp.async` copies them two passes (128 elements of K) before the
pass that reads them. `cp.async` moves 16 bytes at a time, so the weights must
be 16-byte aligned; GGUF pads tensors to 32 bytes. For a tensor at any other
address `slm_prog_op_sass` takes `_bs`, and `slm_prog_encode` refuses the new
kernel.

Each mean is stored as two FP16 values, the rounded mean and the remainder.
One FP16 value is not enough. In the emulation, on five layers of
Qwen2.5-1.5B with random x between about 1 and 100 in size, errors reached
1.6e-2 of the output's RMS against a limit of 1e-3.

The remainder is stored multiplied by 2^11. Without that, as first committed,
it ran into FP16's smallest step and the error stopped shrinking with x: 3e-3
to 4e-3 of the output's RMS at x within ±2e-4, over the limit. With it the
kernels take any finite FP16 x. The mean is stored to within 2^-22 of itself or
2^-36, whichever is larger. Emulated errors with FP32 outputs, K = 768,
N = 64, B = 64:

| x | `_bs` | `_ahead` (Q4_K) | `_bs16` (Q6_K) |
|---|---|---|---|
| ±6e-4, ±2e-4, ±2e-5; small x of one sign | 7e-7 to 1.1e-6 | 5e-7 to 7.1e-7 | 1.2e-6 to 3.0e-6 |
| one small row among ordinary ones, against that row's own RMS | 9e-7 to 1.2e-6 | 7e-7 | 1.1e-6 |
| near FP16's largest value, both signs or one | 9e-7 to 1.1e-6 | 7e-7 | 1.2e-6 to 3.1e-6 |

The emulation computes each mma exactly. The tensor cores may round
differently, so the board benchmark repeats these cases. On jetson-nano-2 the
new kernels passed all 85 checks; the first version, without the 2^11, failed
11 of them, all with small x.

Real activations are larger. Over the first 128 tokens of a prompt on the CPU
path, the smallest RMS of one row of x read by a matmul with N above 256 was
7.4e-3 on Llama-3.2-1B (`ffn_down`, layer 0) and 6.0e-2 on Qwen2.5-1.5B
(`ffn_down`, layer 0). Both of those are Q6_K; on the 64-row windows holding
them, with the model's own weights, `_bs16` stayed within 4.8e-6 of a row's RMS
(`docs/evidence/gpu-speed-1488/prompt-matmul-host/real-activations.txt`). For
`_ahead`, one window of Llama's `attn_output` input was run the same way, with
rows down to 1.3e-2: within 1.7e-6. On Qwen's weights it was run with random x
only (`prompt-matmul-host-2/real-weights.txt`). One prompt per model is not a
bound.

| Kernel | Registers | Shared memory |
|---|---|---|
| `slm_mm_q4k_hmma_bs` | 104 | 16 KB |
| `slm_mm_q4k_hmma_ahead` | 110 | 44 KB |
| `slm_mm_q6k_hmma_bs` | 118 | 16 KB |
| `slm_mm_q6k_hmma_bs16` | 110 | 24 KB |

Up to 128 registers, two CTAs of 8 warps fit on an SM, 16 on the GPU. They
need shared memory for two as well: 88 KB for `_ahead`, of the SM's 164 KB.
44 KB per CTA was the most any kernel took then; `_pf16` takes up to 78 KB.

**Shared memory configuration.** An SM divides one memory between L1 cache and
shared memory. Three fields of the launch descriptor (QMD) say how:
`MIN_`, `TARGET_` and `MAX_SM_CONFIG_SHARED_MEM_SIZE`. SLM-OS left them at 0,
and `_ahead` then ran at the times of one CTA per SM. `ga10b_prog.c` now sets
them for launches with over 32 KB of shared memory per CTA, which was `_ahead`
alone until #1744 and includes the `_pf*` kernels since, by the rule of Mesa's NVK driver: 64, 132 and 164 KB. Every other
launch keeps its descriptor unchanged. Times from `slm gpu opcheck` on
jetson-nano-2, 64 rows, 2026-12-22, one boot of an experiment image that could
switch the fields, two runs each way, µs:

| Kernel | Model | Tensor | K | N | Fields 0 | Fields set | JetPack |
|---|---|---|---|---|---|---|---|
| `_ahead` | Qwen2.5-1.5B | attn_q | 1536 | 1536 | 106, 107 | 80, 80 | 80 |
| `_ahead` | Qwen2.5-1.5B | ffn_gate | 1536 | 8960 | 446, 446 | 332, 331 | 338 |
| `_ahead` | Qwen2.5-1.5B | ffn_down (Q4_K) | 8960 | 1536 | 550, 550 | 406, 406 | 406 |
| `_ahead` | Llama-3.2-1B | attn_q | 2048 | 2048 | 136, 137 | 103, 103 | 104 |
| `_ahead` | Llama-3.2-1B | ffn_gate | 2048 | 8192 | 514, 513 | 380, 381 | 388 |
| `_ahead` | Llama-3.2-1B | ffn_down (Q4_K) | 8192 | 2048 | 504, 505 | 373, 373 | 375 |
| `_bs16` | Qwen2.5-1.5B | ffn_down (Q6_K) | 8960 | 1536 | 700, 696 | 732, 734 | 708 |
| `_bs16` | Llama-3.2-1B | ffn_down (Q6_K) | 8192 | 2048 | 602, 604 | 705, 702 | 624 |

- Known: the fields are why `_ahead` was slower than under JetPack. With them
  set it takes the JetPack times.
- Inferred: with the fields at 0 an SM gives shared memory 64 KB. Two CTAs of
  24 KB fit in that and two of 44 KB do not, which agrees with every time
  above. No document found says what 0 means. The 32 KB limit in
  `ga10b_prog.h` is half of it.
- Not explained: `_bs16` gets 5 % (Qwen) and 17 % (Llama) slower at 64 rows
  with the fields set; at 9 rows, 2 % faster and 15 % slower. It is why they
  are not set for every launch. More shared memory
  leaves less L1, and `_bs16` reads its weights through L1 where `_ahead`
  stages them in shared memory; whether that is the reason was not tested.
- Not tried: any other TARGET. By registers an SM holds two of these CTAs,
  so 100 KB would be enough; NVK's rule counts warps only, allows three, and
  gives 132.

**Time to first token** on jetson-nano-2, ms, 2026-12-22 to 23 UTC, one boot
per column and two in the last, median of runs 2 to 6. The last column is commit
`2f58a9ae`, with the clock governor (#39) and #1681's stack merged in, under
`clocks fixed`; the one before it is `4715629d`, without them:

| Model | Prompt tokens | Without these kernels | Fields 0 | Predicted, fields set | Fields set | Merged, fields set |
|---|---|---|---|---|---|---|
| Qwen2.5-1.5B | 64 | 68 | 63 | 53 | 55 | 55, 55 |
| Qwen2.5-1.5B | 512 | 481 | 442 | 362 | 374 | 374, 374 |
| Qwen2.5-1.5B | 2048 | 1972 | 1820 | 1500 | 1545 | 1546, 1546 |
| Llama-3.2-1B | 66 | 76 | 62 | 56 | 56 | 56, 56 |
| Llama-3.2-1B | 512 | 387 | 275 | 224 | 226 | 226, 227 |
| Llama-3.2-1B | 2048 | 1579 | 1130 | 925 | 936 | 935, 935 |

With the default clocks (`clocks auto`) one Llama prompt of 512 tokens after
10 s idle took 231 and 233 ms on the two boots, against 226 and 227 with fixed
clocks right after it, with the same text.

Decode did not change, in either clock mode. Qwen misses the prediction by about 3 %, 1.45 ms per
64-row step; with the fields set on every launch it was faster (366 ms at 512
tokens). An untested lead: launches with different settings may not share an
SM, and on Qwen `attn_k` and `attn_v`, which run without a barrier next to
`attn_q`, leave the fields at 0. Llama with the fields at 0 gained 14.0 ms per
step where its kernel times add up to 16.3; that is unexplained too. Both are
in #1744. Raw logs: `docs/evidence/gpu-speed-1488/prompt-matmul-slmos/`.

Measured on jetson-nano-2 under JetPack (`run-mm-bs16-bench.sh`, 2026-12-22,
GPC 1020 MHz, EMC 3199 MHz, L2 scrubbed before each launch, median of 21), at
64 rows, and the range of the ratio over 64, 40, 24, 16 and 9 rows:

| Type | K | N | `_bs` µs | New µs | Time ratio | Ratio, 9 to 64 rows |
|---|---|---|---|---|---|---|
| Q4_K | 1536 | 8960 | 508.4 | 338.0 | 0.66 | 0.64 to 0.66 |
| Q4_K | 1536 | 1536 | 105.8 | 80.1 | 0.76 | 0.73 to 0.76 |
| Q4_K | 8960 | 1536 | 569.2 | 405.6 | 0.71 | 0.68 to 0.71 |
| Q4_K | 2048 | 8192 | 653.0 | 387.7 | 0.59 | 0.56 to 0.59 |
| Q4_K | 2048 | 2048 | 240.8 | 104.4 | 0.43 | 0.42 to 0.43 |
| Q4_K | 8192 | 2048 | 910.2 | 374.6 | 0.41 | 0.35 to 0.41 |
| Q4_K | 2048 | 512 | 102.1 | 67.3 | 0.66 | 0.65 to 0.66 |
| Q6_K | 8960 | 1536 | 865.4 | 707.5 | 0.82 | 0.74 to 0.82 |
| Q6_K | 8192 | 2048 | 1356.6 | 624.3 | 0.46 | 0.45 to 0.46 |
| Q6_K | 2048 | 512 | 143.7 | 121.7 | 0.85 | 0.77 to 0.85 |

The new kernel was faster at all 50 points, so `slm_prog_op_sass` takes it for
every prompt step of 9 to 64 rows with N above 256. Extrapolated: any N or K
not in the table, and the row counts between the five timed.

These matmuls take 39.0 ms of a 64-row step on Qwen2.5-1.5B (54.5 with `_bs`)
and 26.3 ms on Llama-3.2-1B (50.3). These are sums of the medians over the
launches of a step, not a measured step.

A Q4_K kernel with 16 rows per tile but without the staged weights was tried
first and dropped: it was 3 to 7 % slower than `_bs` at four of the seven
Q4_K shapes at 64 rows, and `_ahead` takes 0.61 to 0.75 of its time over all
seven shapes and five row counts. Staging the weights, loading them ahead and
the 16th row each contributed in the trial that led to `_ahead`. Waiting for
loads was not the main cost there. What limits the kernel now is not known.

Checks: `make test-mm-bs16-emu` runs both kernels and `_bs` lane by lane on the
host against the exact reference, the Q4_K kernel with its copies landing as
early and as late as they may, and 28 mutants that must fail.

Evidence, in `docs/evidence/gpu-speed-1488/`: `prompt-matmul-board-3` (the
times above), `prompt-matmul-host-2`, `prompt-matmul-ahead-trial`;
`prompt-matmul-board` and `prompt-matmul-board-2` hold the dropped kernel's
runs.

### One-row Q6_K for large N (#1488)

The profile of 2026-12-22 has the one-row Q6_K matmuls reading weights more
slowly than the Q4_K ones and than llama.cpp. The SLM-OS times come from one
cold boot of a diagnostic image (`2890aaf4`) on jetson-nano-2, with profiling
on, which drains the GPU after every launch: decode at short context, time per
launch. The records are in `docs/evidence/gpu-speed-1488/lm-head-profile/`,
`serial-profiles.txt` for SLM-OS and the two CSV files for llama.cpp. Bytes
are K / 256 x N x 210 (Q6_K) or 144 (Q4_K); cycles are GPC cycles at 1020 MHz,
per SM and mma instruction:

| Launch | MB | ms | GB/s | SM cycles per mma |
|---|---|---|---|---|
| Llama LM head, K 2048, N 128256 | 215.5 | 4.62 | 46.7 | 34.4 |
| Qwen LM head, K 1536, N 151936 | 191.4 | 3.62 | 52.9 | 30.4 |
| Llama `ffn_down` Q6_K, K 8192, N 2048 | 13.8 | 0.360 | 38.3 | 41.8 |
| Qwen `ffn_down` Q6_K, K 8960, N 1536 | 11.3 | 0.221 | 51.1 | 31.2 |
| Llama `attn_v` Q6_K, K 2048, N 512 | 0.86 | 0.0243 | 35.5 | 44.2 |
| Qwen `attn_v` Q6_K, K 1536, N 256 | 0.32 | 0.0150 | 21.5 | 70.8 |
| Llama Q4_K, K 2048, N 8192 | 9.4 | 0.151 | 62.4 | 17.6 |
| Qwen Q4_K, K 1536, N 8960 | 7.7 | 0.123 | 62.9 | 17.5 |
| llama.cpp, Llama LM head | 215.5 | 3.00 | 71.9 | |
| llama.cpp, Qwen LM head | 191.4 | 3.00 | 63.9 | |

So the memory allows at least 71.9 GB/s (a plain read of the same bytes
reaches 101 GB/s in the bench below), and `slm_mm_q6k_hmma_b1` is not at that
limit. Its loop is 702 instructions per 16 mma, 82 of them global loads,
66 of those 16-bit, because a 210-byte block leaves its fields 2-byte
aligned. In the m16n8k16 layout a load of weights or scales touches eight
rows, which are eight cache lines. An answer on NVIDIA's developer forum says
the L1 data stage "can access 1 cache line at a time"
([thread 354027](https://forums.developer.nvidia.com/t/question-about-l1-tag-stage-resolution-per-cycle/354027),
read 2026-12-22; it names no architecture, and the page as read does not mark
its author as NVIDIA staff). Taken as one line per cycle, that would make about
34 SM cycles of L1 per mma, against 30 to 42 measured on the heads and
`ffn_down`.
The Q4_K loop has 18 loads, all of 8 or 16 bytes. That the loads are the limit
is therefore an inference from the arithmetic, not a counter reading; why the
heads and `ffn_down` whose K is a multiple of 2048 are slower than the others
is not explained. The arithmetic
also does not give the 51 to 52 cycles per mma that the same kernel takes on
both heads under JetPack (below).

`slm_mm_q6k_hmma_b1s` (`scripts/cuda/slm/slm_mm_b1s.cu`) is one warp per 15
rows, 72 registers, 3840 bytes of shared memory. Its loop is 432 instructions
per 16 mma:

- Weights go to shared memory with `cp.async`: 8 copies per block, two rows and
  448 contiguous bytes at a time, in place of the 66 loads. A row keeps its
  misalignment there, and lanes shift by 0 or 16 bits after an aligned read.
- The mma's eight columns hold the eight 16-weight sub-blocks of half a
  block, where the b1 kernel repeats x in all of them, so eight mma share one
  set of accumulators and four lanes share the scale arithmetic.
- Weights stay at their nibble's bit position, a subnormal FP16 of
  n x 2^-24 or n x 2^-20. Activations stay FP16 (ADR 0004).

`slm_prog.c` selects it from N = 1024 (`MM_B1S_MIN_N`), which covers the LM
heads and the Q6_K `ffn_down` of both models. Below that, one warp per 15
rows does not fill eight SMs, so `attn_v` stays on `_b1`. An operator library
without the kernel falls back to `_b1` with one line on the console.
`slm_prog_encode` refuses an odd weight address, and weights that end 4 GB or
more past that address rounded down to 16 bytes, because the kernel's offsets
are `uint32_t`.

The kernel reads whole aligned 16-byte chunks that hold at least one byte of a
block. A tensor that starts 16-byte aligned with N a multiple of 8, as every
Q6_K matmul of both models, is a multiple of 16 bytes long (8 x 210 = 105 x
16), so nothing past it is read. For another N, up to 14 bytes past the end
are read, in the same chunk as the last weight byte and so in the same mapped
page.

Measured under JetPack on jetson-nano-2, 2026-12-22, one session, GPC
1020 MHz, EMC 3199 MHz, MAXN_SUPER: medians of 21 launches, the two kernels
alternating, L2 scrubbed before each. All 161 checks passed before the timing,
and a deliberately wrong launch failed them.

| Launch | `_b1` us | `_b1s` us | `_b1s` / `_b1` | `_b1s` GB/s | plain read GB/s |
|---|---|---|---|---|---|
| Llama LM head | 6895.3 | 2785.0 | 0.404 | 77.4 | 101.0 |
| Qwen LM head | 6201.6 | 2483.6 | 0.400 | 77.1 | 100.9 |
| Llama `ffn_down` | 423.4 | 264.8 | 0.625 | 52.0 | 95.7 |
| Qwen `ffn_down` | 270.3 | 201.5 | 0.746 | 56.0 | 93.7 |
| K 2048, N 1024 | 48.1 | 44.7 | 0.929 | 38.5 | 67.2 |
| Llama `attn_v`, N 512 | 31.9 | 33.2 | 1.042 | 25.9 | 49.5 |
| Qwen `attn_v`, N 256 | 18.8 | 25.6 | 1.360 | 12.6 | 26.3 |

Measured on SLM-OS, jetson-nano-2, 2026-12-22, image `e18750a6`, all boots cold
power-on boots. Launch times under the profiler, one boot before (the profile
above) and one after, ms per decode step at short context:

| Launches | `_b1` ms | `_b1s` ms | `_b1s` / `_b1` |
|---|---|---|---|
| Llama LM head | 4.616 | 2.132 | 0.46 |
| Qwen LM head | 3.622 | 1.895 | 0.52 |
| Llama `ffn_down`, 8 launches | 2.876 | 1.727 | 0.60 |
| Qwen `ffn_down`, 14 launches | 3.092 | 2.203 | 0.71 |

The Q4_K launches with N of 1536 and more, whose kernel did not change, agree
within 0.3 % between the two boots.

Unprofiled speed, greedy: the median of each boot's five warm runs, then median
[min-max] over the boots, five before (`50548717`) and **two** after:

| Model | Prompt | Decode before, tok/s | Decode after, tok/s | Change |
|---|---|---|---|---|
| Qwen | p1 (64 tokens) | 53.66 [53.64-53.67] | 62.29 [62.28-62.30] | +16 % |
| Qwen | L512 | 53.09 [53.09-53.18] | 61.52 [61.51-61.53] | +16 % |
| Qwen | L2048 | 50.93 [50.92-51.02] | 58.64 [58.63-58.65] | +15 % |
| Llama | p1 (66 tokens) | 57.86 [57.85-57.87] | 73.06 [73.06-73.06] | +26 % |
| Llama | L512 | 50.39 [50.38-50.40] | 61.53 [61.52-61.54] | +22 % |
| Llama | L2048 | 33.94 [33.93-34.01] | 38.64 [38.64-38.65] | +14 % |

| Model | Prompt | First token before, ms | First token after, ms |
|---|---|---|---|
| Qwen | p1 / L512 / L2048 | 77 / 567 / 2325 | 75 / 553 / 2270.5 |
| Llama | p1 / L512 / L2048 | 95 / 747 / 6214 | 90 / 727 / 6135.5 |

The first token comes sooner because every prompt step ran the LM head. With
#1166 (PR #1712) only the last prompt step does, so this gain should shrink to
one head launch, about 1.7 ms (Qwen) and 2.5 ms (Llama), whatever the prompt
length. The decode gain stays.

**Confirmation with #1166 merged in.** Image `da0d6d3d`, one cold boot for
checks and one for speed. This confirms that the merge kept both gains; one
boot is not a published figure:

| Model | p1 / L512 / L2048 | #1166 alone (two boots) | This kernel alone (two boots) | Both (one boot) |
|---|---|---|---|---|
| Qwen | decode, tok/s | 53.93 / 53.36 / 51.17 | 62.29 / 61.52 / 58.64 | 62.59 / 61.82 / 58.91 |
| Qwen | first token, ms | 70 / 483 / 1973 | 75 / 553 / 2270.5 | 68 / 481 / 1973 |
| Llama | decode, tok/s | 58.02 / 50.51 / 33.99 | 73.06 / 61.53 / 38.64 | 73.23 / 61.65 / 38.72 |
| Llama | first token, ms | 86 / 678 / 5923 | 90 / 727 / 6135.5 | 83 / 676 / 5906 |

Against #1166 alone the first token is 2 to 3 ms sooner on p1 and L512, as
expected. On L2048 it is not: 0 ms on Qwen and 17 ms on Llama, which was not
looked into. Opcheck reports 0 failed, outcheck is identical on both boots, and
all six texts are again the baseline's.

All six texts equal the baseline's, `slm gpu opcheck` reports 0 failed on both
models and `slm outcheck` is identical on all three boots.

**Threshold.** N = 1536, Qwen's `ffn_down`, is settled on SLM-OS: 0.71. It is
the smallest N of either model that gets `_b1s`. Between 1024 and 1535 the only
measurement is the bench's 0.929 at N = 1024, under JetPack; neither model has a
Q6_K tensor there.

**Bench and SLM-OS times differ.** Both kernels, the same SASS at the same
reported clocks, are slower in the bench than on SLM-OS. `_b1`: 1.49 (Llama
head), 1.71 (Qwen head), 1.18 (Llama `ffn_down`), 1.22 (Qwen `ffn_down`), 1.32
(Llama `attn_v`) and 1.25 times (Qwen `attn_v`). `_b1s`: 1.31, 1.31, 1.23 and
1.28 times on the first four. The bench's own per-token line ("saves 5.38 ms",
"saves 4.68 ms") therefore overstates the gain, which on SLM-OS is 3.6 ms
(Llama) and 2.6 ms (Qwen) per token. The reason is not known:

- It is not the L2 scrub, for the heads: the L2 holds 2 MB, 1 % of a head's
  weights.
- It is not a cost of every launch or every CTA: `_b1s` uses the same grid
  and finishes a whole head in 2.8 ms.
- The launch settings differ (CUDA's `cuLaunchKernel` against SLM-OS's own
  QMD), and so may the page size: SLM-OS maps weights with 64 KB pages, and
  the page size behind `cudaMalloc` was not read. Neither was tested.
- The weights differ too: random blocks in the bench, a real model in the
  profile. The kernel has no branch on weight values.

Up to 28 of the kernel's CTAs want shared memory on an SM at once, more than any
earlier kernel, and SLM-OS's QMD leaves the `*_SM_CONFIG_SHARED_MEM_SIZE`
fields at zero for it, which Mesa fills in. That does no harm: filling them in
changed neither head by more than 2 µs (1911 to 1913 µs on Qwen2.5-1.5B, 2151
to 2153 on Llama-3.2-1B, 2026-12-22; see "Shared memory configuration" above).

Raw logs: `docs/evidence/gpu-speed-1488/lm-head-board/` (bench) and
`lm-head-slmos/` (SLM-OS).

Checks: `make test-mm-b1s-emu` runs the source lane by lane on the host
against an exact reference on random blocks (error at most 8e-7 of the RMS
for FP32 output) and requires five mutants to fail. `slm gpu opcheck` covers
it on hardware through the LM head and, where layer 0's is Q6_K, `mm_down`.
`scripts/cuda/harness/run-mm-b1s-bench.sh` checks and times it against `_b1`
under JetPack, with no model file. Both kernels are cubins from the host's
nvcc 12.0 whose code has the sha256 in `MANIFEST.json`, because the board's
toolkit is CUDA 12.6. The rule for keeping the selection was set before any
measurement: at least 5 % faster than `_b1` on both LM heads, and no slower
on either `ffn_down`. The bench and the SLM-OS profile both meet it.

### RoPE pairing and frequency factors (#1431)

| Architecture | RoPE op `scal[0]` | Kernel | Pair `i` |
|---|---|---|---|
| `qwen2` | 0 | `slm_rope` | `(i, i + hd/2)`, ggml NEOX |
| `llama` | `SLM_PROG_ROPE_NORM` (1) | `slm_rope_norm` | `(2i, 2i + 1)`, ggml NORM |

`ModelDesc::rope_interleaved` comes from `RopePairing::for_arch`, the same
rule the CPU path uses. `slm_prog_op_sass` refuses any other `scal[0]` bit, so
an unknown pairing fails the build and `--gpu auto` stays on the CPU. Both
kernels read the same cos/sin table. It is built per model by
`LoadedSlm::rope_table`, and for a Llama 3 file it divides each pair's angle
by `rope_freqs.weight[i]` (validated at load: F32, `head_dim / 2` values,
finite and positive), on the CPU path and the GPU program alike.

Before #1431 the plan carried no pairing and every RoPE launch was
`slm_rope`. On Llama-3.2-1B, layer 0 matched the CPU path through Q, K and V
(cosine 0.999995 or better) and diverged at `rope_q` (cosine 0.706). The GPU
output equalled the CPU input rotated half-split (cosine 0.999997), so
`slm outcheck` failed at step 0. `slm gpu actdiff` found it, and the capture
is `docs/evidence/1431/`. The soft backend and `slm gpu opcheck` share
`reference::exec`, which was also half-split, so neither could see it. The
Llama-shaped program fixture now does ([fixture check](#program-fixture-against-references-the-suites-fixture-check-1336-1431)).

### RMSNorm epsilon (#1468)

Every RMSNorm op's `scal[0]` is the model's epsilon, `ModelDesc::rms_eps`,
from `ArchInfo::rms_norm_eps`: the GGUF's
`<arch>.attention.layer_norm_rms_epsilon` (Llama-3.2 1e-5, Qwen2.5 1e-6), or
1e-6 when the key is missing. The CPU path's three norms use the same value.
Before #1468 both hard-coded 1e-6, which matched Qwen2.5 and not Llama; both
paths shared the error, so `slm outcheck` could not see it. The Llama-shaped
fixture now sets 1e-5 with a small embedding and fails with the old constant
(`llama_fixture_catches_hard_coded_eps`). `slm gpu opcheck` uses the model's
value; the RMSNorm chain bench keeps 1e-6.

### GQA on tensor cores (#1167)

`scripts/cuda/slm/slm_gqa_hmma.cu` computes Q.K^T and P.V with
`mma.m16n8k16`. The six query heads that share a KV head form one M tile,
so a K or V tile serves all of them; `slm_gqa_w8` reads it six times.
`_hmma_dec` (rows times group up to 16; grid KV heads by 8, block 32x8)
splits positions over its warps and output dims over its CTAs, so it needs
no workspace. `_hmma_pf` (grid KV heads by ceil(M tiles / 4), block 32x4)
gives each warp a 16-row M tile and shares K and V tiles through cp.async.
P enters P.V as two FP16 parts and each score mma starts from zero (the
tensor core truncates when it adds into an accumulator), which keeps the
output within 4 FP16 ULP of an exact reference where `slm_gqa_w8` is.
Selection depends on rows only, because a prebuilt program cannot change
kernels with the KV length and the pair is faster at every length measured.

Engineering history (#1167, 2026-11-08). Native harness under JetPack
(`scripts/cuda/harness/gqa_bench.cu`, 25W, GPU 918 MHz, L2 scrubbed before
each launch), median µs per layer:

| KV length | Decode `w8` | Decode `_hmma_dec` | Prefill 64 rows `w8` | Prefill `_hmma_pf` |
|---|---|---|---|---|
| 64 | 32.6 | 14.2 | 225.5 | 24.3 |
| 128 | 48.0 | 14.3 | 503.9 | 33.8 |
| 256 | 87.3 | 16.9 | 1061 | 48.8 |
| 512 | 163.3 | 22.4 | 2182 | 84.2 |
| 1024 | 314.4 | 32.9 | 4385 | 149.3 |
| 2048 | 619.4 | 53.8 | 9004 | 279.3 |
| 4096 | 1400 | 102.3 | 22923 | 534.9 |

Engineering history: on SLM-OS (jetson-nano-2, UEFI-direct, 1020 / 3199 MHz,
before and after PR #1178, merged 2026-11-09) the pair raised p1 to p3
decode by about 7 % and cut the 64-row prefill from 72.5 to 67.8 ms and the
first token from 75 to 70 ms; a 1900-token generation at
`--ctx 2048` ran at 51.8 tok/s against 37.8 on main, and positions about
1980 to 2040 at 50.5 against 29.5. Greedy text changed on p2 only, at one
near tie (#1167, PR #1178).

Checks: `make test-gqa-emu` runs the kernel source lane by lane on the host
against the exact reference, at head dims 128 and 64, and mutants that must
fail; `gqa_bench --checks-only` (`--shape llama` for head dim 64) runs the
same cases on the board. `run-gqa-bench.sh --prepare <dir>` makes a bundle on
the host: it builds the kernels with the pinned nvcc 12.0, stops unless their
code matches `MANIFEST.json`, and the board only loads them. The #1167 table
above came from kernels compiled on the board by its own CUDA toolkit, not from the
shipped SASS.

### GQA on tensor cores at head dim 64 (#1488)

Llama-3.2-1B has 32 query heads on 8 KV heads of 64 dims. Until #1488 the
HMMA pair took head dim 128 only, so Llama ran `slm_gqa_w8`. The pair is now
a template over the head dim. Qwen's two kernels compile to the same SASS as
before, byte for byte; the head dim 64 pair is two more kernels at the end of
the table, so earlier op kinds keep their numbers. An operator library
without them falls back to `slm_gqa_w8`, and `slm_prog_encode` refuses a pair
built for the other head dim.

`_hmma_dec_hd64` takes 8 M rows (rows times group), which two rows of Llama
fill. With half the rows of the head dim 128 tile, one CTA writes 32 output
dims instead of 16 in 8.5 KB (8704 bytes) of shared memory, so a KV head needs two CTAs.
`_hmma_pf_hd64` has the prefill grid and block of the head dim 128 kernel.

Bytes read per layer, from the kernel sources, for T positions:

| Kernel | Decode (1 row) | Prefill (64 rows) |
|---|---|---|
| `slm_gqa_w8`, Llama | 8192 T (K and V once per query head) | 524288 T, before the mask |
| `_hd64` pair, Llama | 3072 T (K twice, V once) | 8192 T (four CTAs per KV head) |
| llama.cpp flash attention, Llama | 2048 T (K and V once) | not compared: its batch is 512 rows |
| head dim 128 pair, Qwen | 4608 T (K eight times, V once) | 6144 T |

These are reads by the shaders, most of them from the L2. K and V themselves
are 2048 T bytes per layer for Llama and 1024 T for Qwen, and that much has
to come from DRAM once they no longer fit in the L2.

Kernel times on the board (`run-gqa-bench.sh`, the shipped SASS under SD
Linux, one cold boot, 2026-12-22, GPU 1020 MHz, memory 3199 MHz, L2 scrubbed
before each launch, microseconds per launch, one launch per layer; decode is
1 row, prefill 64 rows). Each figure is the median over 21 runs times the
layers: 336 launches for Llama, 588 for Qwen. It includes the launch and the
two events around it. For an empty kernel these take about 3.6 us with the
decode grid, and with the prefill grid 15.4 us for Llama and 8.4 us for Qwen:

| Positions | Llama decode, `_w8` | Llama decode, `_hd64` | Llama prefill, `_w8` | Llama prefill, `_hd64` | Qwen decode | Qwen prefill |
|---|---|---|---|---|---|---|
| 128 | 60.2 | 15.0 | 983 | 31.7 | 13.7 | 30.5 |
| 1024 | 414 | 35.5 | 8504 | 150 | 31.5 | 137 |
| 2048 | 819 | 57.7 | 34320 | 282 | 49.3 | 257 |
| 4096 | 1627 | 104 | 68741 | 540 | 91.4 | 496 |

All 118 checks at head dim 64 and 102 at 128 passed, and the wrong kernels
failed. Those counts include the comparison kernels (`_p16`, `_s16`), which
are not in the operator library. Two CTAs of 32 dims beat four of 16 at
every length in decode (57.7 against 93.2 at 2048), so the mapping stays.
These are kernel times under CUDA, not SLM-OS token times.

On SLM-OS (jetson-nano-2, 2026-12-22, GPU 1020 MHz, memory 3199 MHz, cold
boots). "Before" is main at 50548717, five boots; "after" is this change alone
(58acead1, without #1710 and #1712), two boots, each the median of runs 2 to 6:

| Llama prompt | First token before, ms | after | Decode before, tok/s | after |
|---|---|---|---|---|
| p1 | 95 | 88 | 57.86 | 62.04 |
| 512 tokens | 747 | 459 | 50.39 | 61.54 |
| 2048 tokens | 6214 | 1872 | 33.94 | 59.72 |

With #1710 and #1712 merged in (b8727e3e, one boot), Llama gives 80.07, 79.23
and 76.24 tok/s and 76, 387 and 1579 ms.

Qwen's figures did not change with this pair. Attention per decode step fell
from 0.544 to 0.173 ms after p1 and from 13.129 to 0.815 ms after 2048 tokens. Greedy text
equals the CPU path's at 540 tokens and differs once at 68 and once at 2559
tokens, both times at a near-tie (CPU top-2 margins 0.037 and 0.043) where
`slm_gqa_w8` gives the same GPU text. Past 2048 positions the prefill kernel's
largest error on real activations is 0.75 FP16 ULP (limit 4), above
`slm_gqa_w8`'s 0.51. Logs and limits: `docs/evidence/gpu-speed-1488/gqa-hd64/`.

## Measurements on SLM-OS

Current figures, with their method and the llama.cpp comparison, are in
[`../results.md`](../results.md#language-model-inference-against-linux-jetson).

### Engineering history: the build before #1167 (78105b51, 2026-11-07)

This table is the evidence ADR 0001's bar was met with; it predates GQA on
tensor cores and is not the current speed.

jetson-nano-2, cold UEFI-direct boot, model from `/boot/models`, GPC
1020 MHz, EMC 3199 MHz (read by `slm gpu` after the runs). C3K kernels at
78105b51, built with CUDA 12.0. Each run: `slm reset 0`, then
`slm prompt 0 --raw --max 256`, then `slm gpu profile 0`.

| Run | Decode (tok/s) | First token (ms) | Prefill, 64 rows, GPU (ms) |
|---|---|---|---|
| p1 r1 | 49.528 | 75 | 72.67 |
| p1 r2 | 49.517 | 75 | 72.51 |
| p1 r3 | 49.513 | 75 | 72.55 |
| p2 r1 | 49.526 | 75 | 72.49 |
| p2 r2 | 49.528 | 75 | 72.60 |
| p2 r3 | 49.531 | 75 | 72.54 |
| p3 r1 | 49.518 | 75 | 72.53 |
| p3 r2 | 49.523 | 75 | 72.44 |
| p3 r3 | 49.519 | 75 | 72.52 |

The bar from ADR 0001 is 43.0 tok/s decode and 74 ms for a 63-token
prefill; this build met both. The bar is from an earlier llama.cpp run; the
current comparison is the one in `results.md`. A decode step takes 19.82 ms: 19.32 ms on the GPU,
52 us of L2 evict. The previous build (C3K kernels at 97d69f43, split
`_b64` for the small-N matmuls) gave 49.42 to 49.44 tok/s, 88.5 ms of
prefill and 91 to 92 ms to the first token.

Output is coherent and identical across the three runs of each prompt. It
departs from llama.cpp's output at p1 "page tables. The" (hardware against
page), p2 "She had" (always against never) and p3 "repeatedly" (attempt
against try), the same points as with the previous kernels. On the earlier
kernels at p1, SLM-OS's CPU path printed the same 64 tokens as the program.

### Correctness checks

- `slm outcheck <handle>` (#1345): 16 greedy tokens of a fixed prompt on the
  GPU program and on the CPU path, same boot. PASS if identical, or if the
  first divergence falls where the CPU path's top-2 margin is under 0.2 (a
  near tie); FAIL otherwise. Qwen2.5-1.5B and Llama-3.2-1B pass (Llama failed at
  step 0 with a margin of 4.4 before #1431). It also prints the first
  step's logits, GPU against CPU (max 0.37 on both models).
- Seeded program fixture (#1371): the smallest model a program can be built
  from, with seeded non-zero weights, run four ways on one boot
  (`runtime/src/slm/fixture_check.rs`): the CPU path, an independent
  straight-line FP32 reference with its own GGUF reader and dequantizers
  (`naive_ref.rs`), the GPU program and the per-op path. The program must be
  within 0.1 of the reference's first-step logits and pick the same 8 greedy
  tokens; the check fails, never passes, if the fixture's CPU top-2 gap falls
  below 0.2. On a boot without a program backend (QEMU) the GPU arm reports
  no backend; on the Jetson it runs in the UEFI test suite boot.

Engineering history, the same 2026-11-07 build (before #1167) unless noted:

- `slm gpu opcheck 0`: every kernel at 1, 2, 9, 63 and 64 rows on the real
  model's tensors against an exact FP64 dot product over dequantized
  weights. 0 failed; the largest absolute error is 0.007 (the FFN down
  projection, `mm_down`, at 63 and 64 rows). FP16 subnormals are honoured. The `vs q8k` lines compare against
  llama.cpp-style Q8_K activations and are informational.
- `slm gpu golden` on the tiny model: same top token on 10 of 10 steps, at
  most 1.423 from llama.cpp (limit 1.5) and 0.021 from the exact CPU
  reference (limit 0.1).
- Launch overhead, measured with the earlier kernels: 4.1 µs per launch and
  barrier.

### Failure and race tests

- `slm gpu inject hang` and `fault` each time out once at 5 s, print GR
  state (the fault names its VA), replay on the CPU with the same tokens and
  leave the shell working. On that build (before #1171) the other consumers on
  the channel then timed out too until a reboot; since #1171 the channel is
  recovered in place (next section).
- (2026-11-07, before #1167) `nvgpu cold race 2000` during p1 gave 4000 correct results with no errors
  and unchanged text. Decode dropped to 48.92 tok/s; the slowest consumer
  pair took 87.6 ms (it waited out the prefill).

## Channel recovery on hardware

ADR 0006 records the decision; this is what jetson-nano-2 showed (2026-11-08).

- Level 2 always ran for the injected hang and fault: the TSG preempt cannot stop a compute semaphore acquire or a faulted SM, so level 1 gives up after its 100 ms wait, and the GR engine reset takes about 7 ms more. A level-1 recovery by hand on an idle channel takes about 0.5 ms.
- A forced context reload left pending at the GR reset kept the TSG marked as on the engine (CHRAM 0xb8a, an MMU fault on an unbound instance block): the first hang recovered, the second left the channel DEAD. An empty runlist before the resubmit, or clearing the latched state first, did not help. The recovery's channel reset therefore enables without a reload, and the v7 dispatch path forced one only on the kexec-inherited channel (#844; that channel went with the kexec path in ADR 0018).

Raw logs for what follows are in `~/slmos-ref/derivatives/475-followups/1171/` (MANIFEST.md lists them).

- One boot, Qwen2.5-1.5B session with `--gpu on`: 20 injected hangs and 5 injected faults, each in a fresh session. 25 of 25 recovered at level 2 (level 1: the TSG preempt timed out). Failure to working channel: 1.594 s the first time (with the full fault dump), then 124.7 to 125.0 ms. Each session rebuilt its program and replayed its 64 steps on the GPU in 134 ms, and every reply was byte-identical to the run without an injection.
- `nvgpu cold race` (sched MLP, eviction network, MNIST, the operator library's RMSNorm) ran through all 25 recoveries: 160830 rounds, 0 wrong results. First correct result after each timeout line: sched 158 ms, eviction 169 to 170 ms, MNIST and RMSNorm 181 ms (1627 to 1650 ms after the first). Calls that arrived while a recovery was running were turned away to the CPU, 448 per consumer. On this image the race counted 198 of the RMSNorm refusals as errors, because the operator library returned -1 for a refusal; it now returns `SLM_GPU_ERR_CHANNEL_DOWN`.
- After the 25 recoveries, p1 (256 tokens, greedy) decoded at 49.507 tok/s with TTFT 75 ms. The text was the same as before the injections. `nvgpu cold check` passed. A level-1 recovery by hand on the idle channel took 570 us.
- Gate boot of image 1c392ce5: nine greedy runs of p1 to p3 at 49.416 to 49.528 tok/s, TTFT 75 to 76 ms, prefill 72.4 to 73.1 ms, text byte-identical to main; 10 of 10 cold boots. Then 5 injected hangs with the race running: 5 of 5 recovered, every consumer correct again 157 to 181 ms after each timeout line, and the refusals counted as down. One RMSNorm result out of 18375 rounds was wrong (#1186). That run predates the v7 dispatcher's drain (#1345, above), which fixed stale RMSNorm reads; #1186 stays open until a race on the drained dispatcher shows none. The race now records the first wrong result of each consumer.
- Wrong-result rate of the race's operator-library RMSNorm, per round, two-sided 95% bounds: main without the recovery code 0 in 105,368 [0, 3.5e-5]; the recovery images with recoveries 1 in 305,173 over 51 recoveries (3.3e-6 [8e-8, 1.8e-5]); without recoveries 0 in 81,735. The two cannot be told apart at these counts; the one wrong result is tracked in #1186, and `nvgpu cold race status` records the next one's detail (scratch slots after, a re-run, its epoch).

## Kernels under JetPack (C3K)

Engineering history (#475, 2026-11-07, before #1167). Native CUDA 12.6
harness (`scripts/cuda/harness/`), MAXN_SUPER, 1020 MHz,
479 ops in one CUDA graph, real weights, random 63-token prompt. These
figures are for the kernels built by CUDA 12.6 on JetPack, not for the CUDA
12.0 SASS that SLM-OS embeds; the shipped kernels are checked on SLM-OS by
`slm gpu opcheck` and `slm outcheck`.

| | Native harness | Bar |
|---|---|---|
| Decode at position 63 | 22.47 ms, 44.5 tok/s (44.2 with logit readback) | 43.0 tok/s |
| Prefill, 63 tokens | 71.4 ms | 74 ms |

- 147 checks pass on the real model. At B=63 the logits stay within 0.018
  of an exact CPU reference (tolerance 0.1) and the top token matches.
  Every kernel is within 1e-3 of output RMS or 2 FP16 ULP.
- Against llama.cpp on the tiny model the largest logit error is 1.42, with
  the same top token at 10 of 10 steps. CPU variants put this down to
  llama.cpp's Q8_K activations: F32 plus Q8_K gives 0.54, F32 plus an exact
  dot gives 1.41. The remaining 0.5 is not explained. Q8_K differs from an
  exact dot by up to 3.4 percent of RMS on real weights; the GPU kernels
  differ by under 3e-5.

How each step was found:

- Decode matmuls are issue-bound. The stall counters show about one
  instruction per active scheduler cycle, while reads stay under the
  72 GB/s that the tile shape sustains. Weights go into HMMA as FP16
  subnormals, which the tensor core honours, at 30 instructions per mma
  (52 at first).
- Prefill was limited by x missing the L1 and by registers. x sits in shared
  memory across 8 warps, and register use dropped from 132 to 104 so that
  more warps fit.
- Splitting K into ranges kept x in the L1 but was slower overall.
- llama.cpp's mmq uses 26 to 28 instructions per mma with int8 activations.
  These kernels stay FP16; no IMMA is used.

### Tensor-core utilization

Engineering history (#475, 2026-11-07, before #1167):

- `ncu` counter `sm__pipe_tensor_cycles_active`, percent of peak elapsed:
  decode matmuls 2 to 10 percent, prefill 13 to 23 percent. llama.cpp under
  the same tool: decode 0.2 to 0.9 percent, prefill 1.1 to 14.6 percent.
  Neither reaches the 60 percent in the DoD.
- Mma issue cycles over matmul wall time, from known mma counts and the
  measured 3.44 G mma/s: 7.7 percent.
- MAC share on tensor cores: 99.47 percent, measured while GQA was the
  only SIMT matmul-class op; since #1167 GQA runs on HMMA for head dim 128,
  and since #1488 for 64.
- On bare metal these counters are programmed through `tegra-soc-hwpm`, not
  nvgpu. Its `hwpm_dbg_regops` log lists 323 register addresses for one
  `ncu` read but no values, so SLM-OS does not read them yet.

## Greedy text against llama.cpp

Engineering history (#475, 2026-11-07, before #1167). Greedy text against llama.cpp CUDA (`run-teacher.sh`, p1 to p3, 256 tokens, llama.cpp's tokens fed back); the current agreement figures are in [`../results.md`](../results.md#output-agreement-with-llamacpp):

| Matmul input | Top-1 agreement | Largest llama.cpp gap where we differ | First free-run divergence |
|---|---|---|---|
| FP16 (as shipped) | 98.8, 98.8, 99.6 percent | 0.091 logits | 50, 83, 154 |
| q8_1, as llama.cpp CUDA | 99.6, 98.4, 98.4 percent | 0.126 logits | 50, 83, 20 |

Every disagreement is a near tie. The FP16 divergences are the ones seen on SLM-OS: "page tables. The" hardware/page, "She had" always/never, "repeatedly" attempt/try. Emulating q8_1 does not track llama.cpp longer, so it is not adopted. On p2, the FP16 harness output does not loop (no sentence more than twice). The q8_1 run loops on "It was a creature that was unlike any she had ever seen before." (8 times), the sentence SLM-OS repeats. So the loop follows from which near-tie branch is taken; it is not a systematic error.

## Concurrency and failure handling

- A dispatcher that finds a program in flight releases the dispatch lock
  until it ends; sched-MLP's try-lock takes its CPU fallback. Any CPU can
  retire the program from its end semaphore, so a waiter with IRQs masked
  cannot deadlock (#1093 class).
- A step times out after 5 s. The timeout dumps GR and MMU fault state, the
  channel is recovered in place (#1171, ADR 0006), and the session builds its
  program again and replays its steps on it, the same rows in the same order,
  so the KV cache and the output are what they would have been. Only if the
  recovery or the rebuild fails does it replay its tokens on the CPU.
- Without a cold channel (the GA10B cold bring-up failed) `--gpu on` is
  refused and `--gpu auto` keeps the per-op path. Before ADR 0018 this
  was also the case after every kexec boot.
- Which path a session opens on (#1362). `Session::open` runs
  `choose_path(Auto)`: the program when the boot has a backend, the per-op
  path when it has none, the CPU when the build fails. A caller that needs
  one path says so with `Session::open_with(.., OpenPath)`: the golden
  tests ask for `PerOp` (they check that path against llama.cpp),
  `slm outcheck`'s reference for `Cpu`. `rust_slm_session_open` opens
  `Deferred` (on `PerOp`, nothing built) because both of its production
  callers, `slm launch` and slm-runner, call `rust_slm_session_configure`
  straight after; their behaviour is unchanged. On the per-op path,
  `slm gpu ops` counts which backend each hybrid op ran and why the CPU
  ran when it did (#1349).
- Hybrid-op counters (#1349, 5e95d1b1): on the per-op path each of the five
  hybrid ops (RMSNorm, embedding, GQA, Q4_K dot, SwiGLU) records, with relaxed
  atomics and nothing printed, whether it ran on the GPU, on the CPU by design
  (path, tier, shape, unstaged weights) or on the CPU after a GPU error (shape,
  channel, dispatch). `slm gpu ops [reset]` prints them; a session on the GPU
  program leaves them at 0.
- One lock in `slm_prog.c` covers the global program tables, every write to the cold channel's GPU VM, and each step from submit to the end of its wait. A waiter yields instead of spinning with IRQs masked, and gets `SLM_PROG_ERR_BUSY` after 9 s (the 5 s step timeout, a 3 s recovery budget and 1 s of margin). A close that cannot take the lock is finished by the holder on release, whether the holder is `slm_prog` or another VM writer.
- The GPU VM lock (#1173). `ga10b_vm_reserve` is a bump allocator and `ga10b_vm_map` allocates a table and then writes the entry that points at it, so two writers at once could get the same VA, or one could overwrite an entry the other had just written and lose its mappings (`nvgpu oplib wpool` during `slm launch --gpu on`). The program lock is the VM lock: writers outside `slm_prog` take it through `slm_prog_vm_lock` / `slm_prog_vm_unlock` (`slm_prog.h`), and `slm_prog_vm_lock_stats` counts how often each side found the other holding it.

  | Writer | Where | Lock |
  |---|---|---|
  | `slm launch` / `slm close`: weights, arena and control maps, unmaps, VA reuse | `slm_prog.c`: `open_locked`, `wmap_get`, `map_weights_fresh`, `va_get`, `session_free`, `wmap_put` | program lock (`slm_prog_open` / `_close`) |
  | Operator library cold address space: `nvgpu oplib wpool` (`oplib_wpool_build`), `nvgpu oplib stage` and attach (SASS pool, cbuf, QMD pool) | `oplib_gpu_as.c`: `cold_reserve`, `cold_map_at`, `cold_map` | VM lock around each call; `map` reserves and maps in one hold |
  | Sched-MLP and eviction network pipelines, re-run by `nvgpu cold` after a failed policies step | `ga10b_cold_pipelines_embed.c`: `ga10b_cold_pipeline_build` around `ga10b_cp_build` | VM lock, released before the publish (dispatch lock) |
  | MNIST pipeline | `ga10b_mnist_embed.c`: `ga10b_mnist_cold_install` around `ga10b_mnist_pipeline_build` | VM lock |
  | Software walk (reader) | `oplib_cold.c`: `oplib_cold_lookup` | VM lock, so it never follows a half-written entry |
  | Race driver, test only | `oplib_cold.c`: `oplib_cold_vmrace_round` (`nvgpu oplib vmrace`) | VM lock (through the cold address space, then for the walk and unmap) |
  | Channel VM creation and first maps (GPFIFO, pushbuffer, semaphore, GR context buffers) | `ga10b_chan.c`: `ga10b_chan_create`, `ga10b_grctx.c`: `ctx_prepare` | none: boot step `channel`, before `oplib_cold_attach` (step `policies`) makes any other writer possible; `ga10b_cold_run` runs one bring-up at a time and never repeats a step that succeeded |
  | PMU VM, golden-context VM | `ga10b_cold.c`: `step_pmu`; `ga10b_grctx.c`: golden create | none: separate VMs, boot only |

  Lock order: the program (VM) lock, then the GPU dispatch lock (`submit`, `l2_evict` and the TLB invalidates take it inside). No VM writer holds the dispatch lock, and a taker with IRQs masked, as every dispatch-lock holder is, makes one try and gets BUSY, so there is no ABBA. VM writers outside `slm_prog` never call back into it while they hold the lock (it is not recursive). The fake-backend tests in `kernel/tests/test_slm_prog.c` (`test_vm_*`) run one side inside the other's page-table write, where the lost write happened, and fail with the operator library's lock removed.
- The in-flight flag (`g_chan` in `slm_ffi.c`, `kernel/gpu/gpu_chan_state.c`) has no owner field. One session cannot clear another's because `run_step` holds the `slm_prog` lock from submit to `slm_gpu_prog_finished` or the recovery, so only one program is ever in flight. A program past its deadline turns the other dispatchers away to their CPU path instead of letting them queue behind it (#1171).
- Channel recovery (#1171, ADR 0006). `run_step` calls the backend's `recover` after a timeout or a failed L2 evict, still holding the program lock. `slm_gpu_channel_recover` sets the channel RECOVERING under the dispatch lock (every dispatcher then takes its CPU path), runs `ga10b_cold_recover` with IRQs on and no spinlock held, and sets it UP (the channel epoch, a count of recoveries, incremented, which `nvgpu cold race` uses to tell results from before and after a recovery apart; the dispatch circuit breaker reset, see `../gpu.md`; and each pipeline's first-dispatch setup run again) or DEAD. Level 1 preempts the TSG and resets the channel; level 2 (after a failed level 1) preempts the runlist and resets the GR engine as `nvgpu_gr_reset` does. Both reload the channel's GR context from the golden image, put RAMFC, USERD and the GPFIFO cursor back to 0, evict L2, resubmit the runlist, enable the channel without a forced context reload, and probe with a host and a compute semaphore. A forced reload pending at a GR reset keeps the TSG marked as on the engine, so neither the recovery nor the v7 dispatch path on the cold channel forces one (ADR 0006). Recovery writes no VM entry, so holding the program (VM) lock is safe. `nvgpu cold recover` runs it by hand under the same lock. Cache clean and invalidate take no lock, so they never skip. `slm launch` reads and pins the model under the registry lock and opens the program after releasing it.
- After a step timeout or a failed L2 evict that the channel recovery could not undo, closing the session removes the PTEs but deliberately leaks the arena, control pages and VA (one log line), because dirty GPU lines could otherwise land on reused pages. After a successful recovery (`SLM_PROG_ERR_RECOVERED`) nothing of the program can run any more and L2 was evicted, so its memory is freed.
- A GPU program pins its model: `slm unload` returns BUSY while one is mapped.
- A deferred close keeps the model too (#1159). When another holder keeps the program lock past a close's 9 s wait (a step timeout's dump, which is 5 s plus about 270 UART lines, or an operator-library VM writer), `slm_prog_close` marks the session and returns; the holder's unlock removes its PTEs later. The program's Drop has already dropped the registry pin by then, so the pin alone would let `slm unload` free owned weight pages (a VFS copy or `slm xload`) that the GPU VM still maps. Each session records its weights range, and `slm_prog_weights_mapped` (`slm_prog.h`, no lock) reports 1 for any session that maps the range until `session_free` has removed its PTEs and invalidated the TLB (a release store of `open`). The registry's `unload_slm` asks it under the registry lock after the pin check; no new mapping can start then, because a program maps weights only while it holds a pin and pins are taken under that lock. Boot models (`/boot/models`) are borrowed and never freed, but unload refuses for them in the same way. Tests: `test_deferred_close_keeps_weights_mapped` and `test_e2e_unload_waits_for_a_deferred_close` (`kernel/tests/test_slm_prog.c`), `unload_refused_until_a_deferred_close_finishes` (`runtime/src/slm/gpu_program.rs`).
- At build, each tensor's dims, type and byte length are checked against the plan; a mismatch keeps the session on the CPU and says why.
- The q8_1 activation emulation (ADR 0004) is compiled into the matmul kernels only with `-DSLM_MM_XQ_EMULATE` (harness use). Having it in the production kernels cost about 0.7 ms per decode step (47.8 instead of 49.4 tok/s on the 2026-11-07 build).
- `slm gpu golden` exists only in a build with `SLM_GPU_GOLDEN=ON`.

## Running the checks on a board

Moved here from `docs/deploy/jetson-uefi-direct.md` on 2026-12-08 (docs refresh
D2 batch 5). Code comments that cite that file for "SLM GPU program",
"Real-model golden", `slm outcheck` or the fixture check mean this section.
Every command runs on a UEFI-direct Jetson boot; how to deploy an image is in
[`../deploy/jetson-uefi-direct.md`](../deploy/jetson-uefi-direct.md).

### Commands and the timeout path (#475)

`slm launch --gpu auto|on` builds one GPU command stream for a session's
whole forward step instead of dispatching ops one at a time
([ADR 0003](../adr/0003-slm-gpu-graph.md)). It needs the cold channel:
without one (cold bring-up failed) `--gpu on` is refused and `--gpu auto`
keeps the per-op path.
The weights pool (`nvgpu oplib wpool`) is not used: the GGUF is mapped in
place.

The kernels come from `scripts/cuda/` and are not checked in. `make kernel
PLATFORM=JETSON_ORIN_NANO` builds them first when they are missing or older
than their sources and nvcc is installed (`scripts/cuda/ensure-oplib-shaders.sh`).
Without nvcc the kernel still builds, after a warning that every GPU consumer
will run on the CPU. Such a kernel boots normally: the cold bring-up stops at
its MNIST step and says the library has no SASS, and `slm launch --gpu on`
gives the same reason.

| Command | Expected |
|---|---|
| `slm gpu smoke [n]` | `PASS`, n launches, ns per launch. Needs only `rmsnorm_f16_shader.sass`; no model |
| `slm gpu opts <wfi-flush\|flush\|wfi> [lean] [profile] [simt]` | Barrier and QMD options for the next launch, to measure them. The default is `wfi lean` |
| `slm gpu opcheck <handle> [simt]` | Each kernel on the model's shapes against its CPU reference, one line per kernel and batch size. `mm_down_alt` is the first `ffn_down` of the other quant type than layer 0's. `max E (at V)` is the largest error and the reference value it is at, in thousandths: FP16 numbers are 0.25 apart from 256 to 512, 0.5 from 512 to 1024. `smcfg min/target/max` at the end of a line is the shared memory configuration read back from the launch's QMD, each KB / 4 + 1: `17/34/42` for the `_pf8` matmuls, `26/42/42` for `_pf16`, `0/0/0` (unset) for every other launch (#1166, #1744). Batch sizes 1, 2, 9, 63, 64, 65, 129 and 256, up to the longest step of the operator library; about 3 to 4 minutes a model |
| `slm gpu actdiff <handle> [layer]` | One layer's ops, GPU program against the CPU path at the last prompt position of the outcheck prompt: one line per op with max and RMS difference and cosine, `<-- DIVERGES` under cosine 0.99, and for each RoPE op which pairing the GPU applied. Ends with the first diverging op, or `no divergence` (#1431) |
| `slm gpu profile <session>` | Time per decode step. With `opts ... profile`, also the GPU time per kernel of the last decode step and the last prompt step, matmuls by tensor (`prefill MmQ4k attn_q K=1536 N=1536: 27 launches, ... us`, and with `last row` before the colon for launches that do one row of the batch). After a step that stopped at the cut, launches past it show 0. Launch i's time runs from the end of launch i-1 to its own end, so the launch and the wait for it count in; a profiled step is slower than a normal one, because launches that would overlap run one by one. Refused while a prompt runs on that session |
| `slm gpu inject <hang\|fault\|off>` | Make the next launch's decode program fail, to test the timeout path and the channel recovery (#1171). One launch only: the build that uses it clears it |
| `nvgpu cold race <n>` | A task runs every GPU consumer on the channel (sched, eviction, MNIST, the operator library's per-op RMSNorm) n times and checks each result against its reference, to run during prompts and step timeouts. One run at a time. `nvgpu cold race status` prints the counts and, per recovery, how many ms after the failure each consumer was correct again (`race: PASS` when all within 5000 ms); `... stop` ends it |
| `nvgpu cold recover [l1\|l2\|status\|opts <n>]` | Recover the channel by hand (`l1`: channel reset only; `l2`: straight to the GR engine reset), or list the recoveries so far with the level, time and the state each one found. `opts` sets the channel-reset options for experiments (default 0x2, no forced context reload; `ga10b_cold.h`) |
| `nvgpu oplib vmrace <rounds> [cpu]` | Test only (#1173). A task (CPU 2 by default) runs the weights-pool build's VM writes about once a millisecond, checks each page and unmaps it, to run during `slm launch --gpu on` / `slm close`. `nvgpu oplib vmrace` prints `bad walks 0, stale after unmap 0` and how often each side found the GPU VM lock held by the other; `... stop` ends it |
| `nvgpu oplib vmhold <ms> [cpu]` | Test only (#1159). A task (CPU 2 by default) holds the GPU VM lock for 1000 to 60000 ms, so a `slm close` of a `--gpu on` session meanwhile is deferred (it returns after 9 s). `slm unload` of that model then answers `in use` until the hold ends. `nvgpu oplib vmhold` prints `holding the lock` or `idle`, and how often an open or close waited on a VM writer |
| `slm gpu golden [batch]` | `PASS`: same top token every step, within 1.5 of llama.cpp and 0.1 of the exact CPU reference on the tiny model. Needs a build with the fixtures embedded (about 790 KB): `make kernel-clean && make kernel PLATFORM=JETSON_ORIN_NANO EXTRA_KERNEL_CMAKE_ARGS=-DSLM_GPU_GOLDEN=ON`, then deploy it ([`../deploy/jetson-uefi-direct.md`](../deploy/jetson-uefi-direct.md)) |
| `slm launch 0 --gpu on` | `backend=GPU program(launches=.. barriers=.. batch=.. arena=..MB weights=64KB)`, or the reason it was refused |
| `slm gpu` | EMC and GPC clocks, and per session the path and tokens run on it |
| `slm gpu ops [reset]` | Per-op path only (#1349): for each hybrid op (RMSNORM, EMBEDDING, GQA_ATTN, Q4K_DOT, SWIGLU), how many calls ran on the GPU and how many ran on the CPU, by reason: `path` (session not on the per-op path), `tier` (tier table says CPU), `shape` (outside the kernel's limits), `unstaged` (weight not on the GPU), or after a GPU error `e-shape`, `e-chan` (channel down), `e-disp` (dispatch failed; `rc` is the last code). Counters only, never printed from the dispatch path. A GPU-program or `--gpu cpu` session calls none of these ops, so a Qwen run on the program leaves every row at 0 |

A prompt raises the GPU to 1020 MHz and the memory to 3199 MHz, and both go down
1 s after it ends ([clock governor](../jetson-bringup.md#clock-governor-39)), so
`slm gpu` between prompts reads 204 and 306 MHz (the memory a few seconds later,
when BPMP lets it down). The GPU program makes no clock
call of its own. `slm stats --gpu` prints the rates the last inference's raise
reached, or, with a note, the current ones if none was read.

A step that times out (5 s) prints the GR and MMU fault state (in full at
the first timeout of a boot only), then the channel is recovered (#1171,
[ADR 0006](../adr/0006-gpu-channel-recovery.md)):
`[gpu] channel recovered: level N ...`. Level 1 preempts the channel and
resets it; level 2, when level 1 fails, also resets the GR engine. Clock
gating is off meanwhile ([gpu.md](../gpu.md#clock-gating)). The injected hang and fault both need level 2: about 125 ms from the timeout to a
working channel. The session then builds its program again and replays its
steps on the GPU: `[slm] GPU step timed out; the channel was recovered, the
program rebuilt and N tokens replayed on the GPU`. Its output is the same as
without the timeout, and the other consumers are correct again within about
0.2 s of the timeout line (jetson-nano-2, 25 recoveries in one boot). While the program is past its deadline and during the recovery, the
other GPU consumers take their CPU path at once instead of queueing behind the
hung step. If the recovery fails, the channel stays down
(`[gpu] channel DEAD`), the consumers stay on the CPU without touching it, and
the session replays on the CPU: `[slm] GPU program failed (...)`.
`nvgpu cold recover` tries again.

### Real-model golden (#1165)

The goldens that `/ci` runs use a 773 KB tiny model; the real Qwen2.5-1.5B
GGUF (1.1 GB) is too big for CI, so its golden is a hardware target. It runs
the GPU program, the production path for `slm prompt --gpu on` and the one
part of the stack only a board runs, on the model `/boot/models` delivers, and
compares it with reference data made on the host
(`scripts/fixtures/slm/qwen25_real_golden.rec`, provenance in
`PROVENANCE.md` there). The fixture holds two cases:

- `short`: a 10-token raw prompt and 8 greedy tokens;
- `long`: the 64-token benchmark prompt `bench/475/prompts/p1.txt` and 4
  greedy tokens. In batch mode it runs as one 64-row step. Longer steps, up to
  256 rows, are not covered by this golden: `slm gpu opcheck` checks their
  kernels against the exact reference.

Each case holds llama.cpp's greedy continuation (pinned llama.cpp commit, CPU,
plain argmax), with every step's top-1 margin at least 1.0, and for each step
that predicts one of those tokens all 151936 logits of the exact CPU
reference: the GPU program's own reference with exact dot products (ADR 0004),
run on the host one token at a time. They are stored as 16-bit values with a
per-row offset and scale, at most 0.001 from the reference.

For each case the board builds the GPU program as `slm launch --gpu on`
builds it (context 512) and feeds the prompt and llama.cpp's tokens,
teacher-forced, through `GpuProgram::run`, the call a session's decode makes.
A step passes when every one of its logits is within 0.1 of the exact
reference (`GOLDEN_EXACT_TOLERANCE`, the bound ADR 0004 sets for the real
model) and its top token is llama.cpp's. The verdict is `PASS` only when every
step of every case passes.

Build, deploy and run:

```bash
make jetson-real-golden                       # Jetson image with the fixture
scripts/jetson-uefi-deploy.sh --session <board-ip> build/kernel/slmos.bin
```

```
slmos> slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
slmos> slm golden 0
slmos> slm golden 0 batch
slmos> slm golden 0 drop-bias
```

| Command | Expected |
|---|---|
| `slm golden <handle>` | Per case a `[slm] real golden <case>: GPU program(launches=.. barriers=.. batch=256 arena=..MB) ...` line, one `[slm] real golden <case> step N` line per step (largest error and where, top token against llama.cpp's), then `slm golden: PASS (GPU program, per token), 2 cases, largest step 1 rows, 12 steps, 12 with llama.cpp's top token ...` |
| `slm golden <handle> batch` | The same with each prompt first in two prefill steps, the first without logits, then in one, as `slm prompt` feeds it. Step 0 is compared for both, so each case has one step more: `PASS (GPU program, batch), 2 cases, largest step 64 rows` |
| `slm golden <handle> drop-bias` | The deliberate mutation: the Q, K and V biases of layer 0 are zeroed in the weights the GPU program maps for this run and put back afterwards. Must print `FAIL` and `restored: yes`. Refused while a session's GPU program maps that handle's weights |

`drop-bias` must run with no prompt running anywhere and with no second slot
borrowing the same boot model (a second `slm load` of the same
`/boot/models` file shares its pages). Neither is enforced: the verb takes
the shell's mutation lock, but `slm-runner` and the HTTP API do not, and the
GPU-program check covers only the handle given. A prompt or another slot that
reads the weights during the run sees the zeroed biases. The plain and `batch`
runs change nothing and can run beside other work. A `slm golden` that cannot
run (no GPU channel, a different model file, a session holding
the weights) says why and prints `FAIL, the check did not run`.

The same check runs on the host, on the real model and the software GPU, which
executes the exact reference: `make slm-real-golden-host` (needs the GGUF,
`SLM_GOLDEN_MODEL=`, default `~/models/qwen2.5-1.5b-instruct-q4_k_m.gguf`). It
passes both ways and fails with the mutation, so it shows the fixture and the
harness agree; only the board tests the GPU kernels. Regenerate the fixture only
when the reference itself moves: `scripts/tools/slm-gen-goldens.py --only
real-model --llama-cpp <dir> --model <gguf>`.

### GPU program against the CPU path: `slm outcheck` (#1145)

`slm golden` compares the GPU program with a fixed reference, teacher-forced.
`slm outcheck <handle>` checks free-running output on the production image:
it greedy-decodes the fixed prompt `The capital of France is Paris. The
capital of Germany is` for 16 tokens, once on the GPU program and once on the
pure CPU path (`--gpu cpu`), on the same boot, and compares the token streams.

```
slmos> slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
slmos> slm outcheck 0
```

It prints both streams with their text, the CPU top-2 logit margin at every
step, and a verdict:

| Verdict | Meaning |
|---|---|
| `PASS (identical)` | The two streams are the same |
| `PASS (near-tie)` | They first differ at step k, and the CPU top-2 margin at k is under 0.2 |
| `FAIL` | They first differ at a step whose CPU margin is 0.2 or more (the command returns -1) |

The 0.2 threshold is twice `slm golden`'s per-logit tolerance (0.1): two
logits that are each within 0.1 of the exact value can swap order only when
their exact gap is under 0.2, so a divergence there is FP16 rounding, not a
wrong result. A larger gap means the GPU program produced a different token
than any rounding allows. The verb needs the GPU program, so it runs after a
UEFI-direct boot only; it takes about a minute (the CPU path dominates).

Before the verdict it also prints the first pick's logits, GPU program against
the CPU path (#1431): `first-step logits GPU vs CPU: max|d|=... at <token>
rms(d)=... rms(cpu)=... cos=...`. The line is informational; the verdict
depends on the picks only. The CPU path rounds activations to Q8_K and the
program keeps them in FP16, so the two never match exactly. On jetson-nano-2
(2026-12-08) Qwen2.5-1.5B read max 0.370, cos 0.99966, and Llama-3.2-1B read
max 0.373, cos 0.99948. A value well above `GOLDEN_LLAMA_TOLERANCE` (1.5)
points at the program, not the rounding.
Source: `runtime/src/slm/output_check.rs`, `kernel/src/slm_shell.c`
(`slm_outcheck`).

### Program fixture against references: the suite's fixture check (#1336, #1431)

The `slm launch` tests load `build_program_test_fixture` (#1327), whose
weights are seeded and non-zero (seed `PROGRAM_FIXTURE_SEED`, generated, no
file committed, 0.29 MB). `test_slm_launch_fixture_reference_output` runs the
prompt `Hi!` and 8 greedy steps four ways on one boot and prints:

```
[fixture-check] cpu [80 80 214 67 37 0 86 224] gaps [<8 values>] milli (floor 200); reference [...]
[fixture-check] naive [...] vs cpu <n> micro (bound 1500 milli)
[fixture-check] program rc 0 [...] vs naive <d> micro at <i> (tol 100 milli)
[fixture-check] per-op [...] max|dlogit| <p> micro at <i>; failures 0x0
```

- **CPU path:** picks equal to the host-pinned ones. Precondition: a top-2
  logit gap of at least 0.2 at every one of the 8 steps. Under it the test
  fails with `fixture degenerate`; it does not pass.
- **Naive reference** (`runtime/src/slm/naive_ref.rs`): a straight-line FP32
  forward over the loaded GGUF bytes, with its own GGUF reader, Q4_K/Q6_K
  decoding, RMSNorm, RoPE, attention and SwiGLU. It uses none of the GPU
  program's plan, arena layout or kernels, nor the CPU path's ops. It must be
  within 1.5 (`GOLDEN_LLAMA_TOLERANCE`, the CPU path's Q8_K activation
  rounding) of the CPU path and pick the same tokens.
- **GPU program** (UEFI-direct only): first-step logits within 0.1
  (`slm golden`'s FP16-vs-FP32 standard) of the naive reference, and the same
  8 picks as the naive reference and as the CPU path. Elsewhere the arm must
  report no backend.
- **Per-op path:** within 0.1 of the CPU path, same picks, and on UEFI-direct
  RMSNorm and GQA on the GPU for every call.

`test_slm_launch_llama_fixture_reference_output` runs the same check on
`build_llama_program_test_fixture` (#1431, seed `LLAMA_PROGRAM_FIXTURE_SEED`
0x143a since #1468, 0.27 MB). It has what Llama-3.2-1B has and the qwen2
fixture lacks: arch `llama` (interleaved RoPE pairs), head dim 64 with four
query heads per KV head, no Q/K/V biases, a tied Q6_K head, Llama 3
`rope_freqs` (seeded in [0.1, 1), so every pair moves) and Llama's RMSNorm
epsilon 1e-5 over a small embedding (#1468). The naive reference reads the
arch, the epsilon and the factors and applies them itself. The line starts
`[fixture-check] llama cpu [113 75 181 120 27 167 119 238]`, and the test
prints `[fixture-check-llama] ...`. With the GPU program's RoPE forced back
to half-split, the first-step logits are 20.2 from the naive reference (host
test `llama_fixture_catches_half_split_rope`). Without `rope_freqs` they are
4.7 away (`llama_fixture_catches_ignored_rope_freqs`). With the CPU path and
the program on the old hard-coded epsilon 1e-6, the program is 3.25 away and
the CPU path 3.54 (`llama_fixture_catches_hard_coded_eps`). All are far above
the 0.1 tolerance.

The drains the GPU program depends on (barriers between launches, lean QMD
data invalidates, the end-of-program drain, the prologue invalidate, the
profile and mark drains, and the v7 dispatcher's trailing drain from #1345)
each have a host test in `make test-ga10b-bringup` (run by `make test` and
CI) that fails when the drain is removed; the plan's barrier placement is `every_dependency_has_a_barrier`
in `make runtime-test`. The reasoning, and how the seed was chosen, are in
`runtime/src/slm/fixture_check.rs`.

*Last updated: 24 December 2026 (current figures of the #1744 benchmark)*
