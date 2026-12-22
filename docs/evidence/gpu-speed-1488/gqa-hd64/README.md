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

No single full-length `make test-gqa-emu` run has ended in PASS: the only one
is `emu-full.log`.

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

In both `env.log` files the board's hostname is replaced with `HOST`. That is
the only edit to the logs.
