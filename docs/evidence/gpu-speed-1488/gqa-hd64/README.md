# Head dim 64 GQA kernels: host evidence (#1488)

Host only, 2026-12-22, nvcc 12.0 and the lane-by-lane emulator. Nothing here
ran on a GPU.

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
