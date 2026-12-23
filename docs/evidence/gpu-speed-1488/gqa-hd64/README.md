# Head dim 64 GQA kernels: evidence (#1488)

## Host

2026-12-22, nvcc 12.0 and the lane-by-lane emulator.

- `sass-compare.txt`: registers, shared memory, code size, HMMA count and
  SHA-256 of each kernel's SASS. `base` is main at 50548717, `new` the
  operator library's build, `var` the build with the comparison kernels.
  `slm_gqa_hmma_dec` and `slm_gqa_hmma_pf` (Qwen) have the same hash in
  `base` and `new`.
- `emu-full.log`: `make test-gqa-emu`, full length. The kernels pass (0 of 331
  checks failed at head dim 128, 0 of 404 at 64). The run itself ends in FAIL
  because the two `mask` mutants passed: their case filter had been narrowed
  to one-row cases, where the mask decides nothing.
- `emu-quick.log`: `make test-gqa-emu GQA_EMU_ARGS=--quick` with that filter
  set to two rows. The kernel source is the same in both runs.
- `emu-hd64-kv4096.log`: `gqa_emu_test --hd 64` on the Llama shape at 4096
  positions with 1, 2, 9, 63 and 64 rows, added after review: 0 of 28 checks
  failed, largest error 3.43 ULP (64 rows, bar 4).
- `emu-quick-round1.log`: the `--quick` run after review, with the two-row
  case at positions 30 and 50 and the `block` mutants. It ends in PASS and
  all twelve mutants fail. Without that case the decode kernel's `block`
  mutant was not caught; the prefill kernel's was, at 63 and 64 rows.
- `emu-full-round1.log`: `make test-gqa-emu`, full length, after review. It
  ends in PASS: 0 of 349 checks failed at head dim 128, 0 of 460 at 64, and
  all twelve mutants fail.

## Board

jetson-nano-2, SD Linux, one cold power-on boot, 2026-12-22 16:22Z to 16:48Z,
MAXN_SUPER with `jetson_clocks`. The kernels are the shipped SASS
(`orin-bundle-SHA256SUMS`, branch commit 79ecedf5).

- `orin-llama/`, `orin-qwen/`: `run-gqa-bench.sh llama` and `qwen`, both exit
  0. 0 of 118 and 0 of 102 checks of the HMMA kernels failed; the mutant
  failed 11 of 16 and 10 of 14. In the Llama run one check of the old
  `slm_gqa_w8` failed (4.50 ULP at 4096 positions, 64 rows); it is printed
  but not counted.
- `orin-*/clock-samples.log`: time, GPU Hz, memory Hz, the six CPU clocks in
  kHz and the GPU temperature every 5 s. Every sample is at 1020 / 3199 /
  1728 MHz.
- `orin-llama/first-attempt.txt`: a first attempt failed to build because the
  bundle lacked a header. Its logs were lost; nothing had run.
- `snaps.log`, `cooldown.log`: clocks and temperatures before and after each
  bench, including two of other PRs. The Llama run started at 45.4 C
  and the Qwen run at about 49.7 C: the cool-down stopped at its 5-minute
  limit. The 40.8 C reading is from the failed first attempt.
- `check-before.txt`, `check-after.txt`: the board's boot state, unchanged.
- `orin-memcheck/`: compute-sanitizer memcheck on the same SASS, a later boot
  the same day, Llama shape. 0 errors at 2048 and at 4096 positions, up to 64
  rows; 0 of 44 and 0 of 16 checks failed. `memrun.sh` runs only the memcheck
  part of `run-gqa-bench.sh`.

In both `env.log` files the board's hostname is replaced with `HOST`. That is
the only edit to the logs.

## SLM-OS

jetson-nano-2, 2026-12-22, image 58acead1 (`slmos/SHA256SUMS`), three cold
power-on boots: A (all checks), A' (speed again) and B (the fixture build).
`slmos/CHECKS.md` holds the procedure and the pass bars, set before each run.

Speed, tok/s and ms to first token. "Before" is the five-boot baseline of the
#1541 branch; "after" is two boots, each the median of runs 2 to 6
(`slmos/raw/slmos-runs.jsonl`). Both boots gave the same rounded figures
within 0.01 tok/s.

| Model, prompt | First token before | after | Decode before | after |
|---|---|---|---|---|
| Llama p1 | 95 | 88 | 57.86 | 62.04 |
| Llama L512 | 747 | 459 | 50.39 | 61.54 |
| Llama L2048 | 6214 | 1872 | 33.94 | 59.72 |
| Qwen p1 (control) | 77 | 77 | 53.66 | 53.66 |
| Qwen L512 (control) | 567 | 567 | 53.09 | 53.10 |
| Qwen L2048 (control) | 2325 | 2325 | 50.93 | 50.94 |

- All six texts are the baseline's. `slm outcheck` is identical for both models
  in both boots, `slm gpu opcheck` has 0 failures for both. opcheck ran twice
  on Llama, because the first serial capture missed part of the first run; both
  runs had 0 failures.
- Attention per decode step (`a6-*`, `serial/`): 0.544 to 0.173 ms after p1,
  13.129 to 0.815 ms after L2048. The last prompt step of L2048 took 63.7 ms,
  from 331.8.
- A GPU hang injected during a Llama prompt was recovered and 66 tokens were
  replayed; the text is that of a run without the hang.
- Fixture (`boot-B.txt`): `program_max_abs` 31560 micro against a naive
  reference, limit 100000.
- 68, 540 and 2280 tokens, #1488's lengths: 89, 512 and 2111 ms, 62.2, 61.6 and
  59.6 tok/s, one run each. At 540 the text is the CPU path's. At 68 (check
  A10) the bar of an identical text was missed: at step 29 the GPU picks " a"
  and the CPU " an". The CPU's two best logits there are " an" 24.5809 and " a"
  24.5441, a margin of 0.037, so the difference passes as a near-tie (limit
  0.2; `margin-llama-T68.txt`, and `margin-llama-T68-top5.txt` for the names).
- Past 2048 positions (check A8, a 2559-token prompt, `long-gpu.txt` and
  `long-cpu.txt`): the bar of an identical text was missed. The first 12 tokens
  are the CPU path's; at step 12 the GPU picks " S" and the CPU " document".
  The CPU's two best logits there are " document" 21.0034 and " S" 20.9604, a
  margin of 0.043, so the difference then passed as a near-tie. The margin is
  from the same CPU path run on the host (`a8-attention/a8-margin.log`), not
  from logits on the board; its 16 tokens are those of the board's CPU run.
- Control with the old kernel (`control-w8-gpu.txt`): image da0d6d3d, main with
  #1712 and also with #1710's LM head kernel, but without these kernels, so
  Llama's attention runs on `slm_gqa_w8`. It gives the same GPU text as
  58acead1 at 68 tokens and after the 2559-token prompt, the two places where
  the GPU and CPU texts differ. The differences do not come from the head dim
  64 kernels. The file has no `kernel status` line; the image's sha was read at
  the start of that boot, in #1710's logs.
- Up to the context limit: the `full` run did not meet its bar, `context full`
  near 4096, because the model ended its answer at position 3762. It had no
  timeout, fallback or `[ERROR]`. A separate run, whose bar was set before it,
  starts at 4092 tokens and stops with `context full` at 4096 (`a11.log`).
- Not covered on SLM-OS: decode between positions 3762 and 4092. No SLM-OS
  output past position 2574 was compared with the CPU path.

When the near-tie rule was written (UTC, 2026-12-22, from the session's
transcript; `slmos/CHECKS.md` has a later file time because A11 was added at
19:53). Boot A's log, the first boot of this image, was saved at 19:19:58.

- A8, 17:09:23, not changed since: "Pass: the 16 tokens' text is identical. If
  it differs, the check has **not passed**. The two paths round differently, so
  a near-tie can differ harmlessly, but the shell prints no margin here. The PR
  then stays a draft until the CPU margin at the first different token has been
  measured, with outcheck's rule (under 0.2 is a near-tie)."
- A10, first wording, 18:05:49: "Texts at 68 and 540: identical to the CPU path.
  A difference counts as a near-tie only if the CPU margin there is under 0.2
  and main prints the CPU's token or the same one as this image is explained by
  the changed kernel; otherwise it fails."
- A10, second wording, 18:08:42: "A difference counts as a near-tie only if the
  CPU margin there is under 0.2 (measured on the host with the same CPU path);
  otherwise it fails."

The second wording dropped a condition about main. The first is garbled, so
whether it would have passed cannot be said for certain. Read as "main prints
the CPU's token, or the same one as this image", it would have: the old kernel
prints " a" at 68 tokens, as this image does. That control was main with #1710,
not main alone.

MAC addresses in the boot logs are replaced with `MAC`; the logs are otherwise
unedited.

## SLM-OS with #1710 and #1712 merged in

jetson-nano-2, 2026-12-22, image b8727e3e (`merged/IMAGE.txt`), one cold boot
for the checks (`merged/boot-a/`) and one for speed (`merged/speed/`).
`merged/CHECKS.md` holds the bars and the prediction, both written before the
image existed; `python3 merged/confirm.py merged/speed slmos/raw/slmos-1.txt
merged/boot-a/serial-opcheck.txt` gives the verdict, `confirm: PASS`.

| Model, prompt | First token, ms | predicted | Decode, tok/s | predicted |
|---|---|---|---|---|
| Llama p1 | 76 | 76 | 80.07 | 80.1 |
| Llama L512 | 387 | 388 | 79.23 | 79.2 |
| Llama L2048 | 1579 | 1564 | 76.24 | 76.3 |
| Qwen p1 | 68 | 68 | 62.60 | 62.6 |
| Qwen L512 | 481 | 481 | 61.85 | 61.8 |
| Qwen L2048 | 1972 | 1973 | 58.93 | 58.9 |

One boot, each figure the median of runs 2 to 6. The prediction adds up what
each PR saved alone.

- opcheck has 0 failures and outcheck is identical on both models. `lm_head` at
  one row took 1911 us on Qwen and 2151 us on Llama, GQA at 64 rows 32 and
  34 us, so both PRs' kernels ran.
- 540 tokens: the text is the CPU path's. 68 and 2559 tokens: the GPU texts are
  58acead1's (`merged/ref/`); they were not compared with the CPU path again.
- The serial capture missed the first Qwen opcheck lines at one row. No bar
  uses them, and the shell's count of 0 failures covers them.

## Attention error past 2048 positions

Host, 2026-12-22, kernel source of 40ed823b, files in `a8-attention/`. The q, K
and V of the A8 run on the CPU path, all 16 layers, went through the hd64
kernels (in the lane emulator), `slm_gqa_w8` (emulated) and an exact reference
in double (`compare.cpp`). The bar, written down before the run (`bar.txt`), is
the op's stated tolerance: at most 4 FP16 ULP, and 0.002|ref| + 0.03.

| Rows | Largest error, ULP: hd64 / w8 / CPU path | RMS error over output RMS: hd64 / w8 |
|---|---|---|
| positions 2048 to 2111, prefill kernel | 0.70 / 0.51 / 0.59 | 2.0748e-4 / 2.0747e-4 |
| positions 2495 to 2558, prefill kernel | 0.75 / 0.51 / 0.58 | 2.0707e-4 / 2.0706e-4 |
| position 2570, decode kernel | 0.51 / 0.50 / 0.51 | 2.0726e-4 / 2.0726e-4 |

hd64 meets the bar in every layer (`attention-summary.txt`,
`attention-errors.txt`). In both prefill batches its largest error is above
w8's in all 16 layers, by 0.03 to 0.24 ULP (most in layer 12, positions 2495 to
2558). Its RMS error is at most 0.033 % above w8's in any layer. Rounding the
output to FP16 alone gives up to 0.5 ULP.

Cause: two differences from `slm_gqa_w8`, together in 13 of 16 layers. The
prefill kernel runs all positions of a row in one softmax chain, where w8 has eight interleaved ones,
and it holds the weights P as two FP16 parts, where w8 has FP32. `ablate.cpp`
gives the emulated w8 each change alone and both (`ablate-2495.txt`, positions
2495 to 2558, 16 layers; the other batch was not run). With both, the largest
error equals hd64's to four decimals in 12 layers and is 0.004 to 0.023 ULP
above it in the other 4. In three layers one change alone is enough: the FP16
parts in layer 0 (0.5262, hd64's figure), one chain in layer 4 (0.5603, hd64's
figure) and in layer 5 (0.5758, above hd64's 0.5415). In layer 12:

| hd64 | w8 | w8, FP16 parts only | w8, one chain only | w8, both |
|---|---|---|---|---|
| 0.7463 | 0.5079 | 0.5106 | 0.5253 | 0.7463 |

The likely mechanism, read from the code and not measured separately: the FP16
parts have an absolute rounding floor of about 2^-25, and with one chain more
weights are small against the running maximum, so more of them lose bits. The
decode kernel has the FP16 parts but eight chains.

Limits: the emulator computes each mma exactly and models `__expf` with
`exp2f`; the tensor cores may round differently. This is the error of each
attention op on the CPU path's inputs, not an error of the logits. Both batches
lie past position 2048, so nothing here compares with short contexts.
