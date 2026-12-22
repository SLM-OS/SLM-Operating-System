# 16-row prefill matmuls against `_bs` on the board (#1166)

Run of `scripts/cuda/harness/run-mm-bs16-bench.sh` on jetson-nano-2,
2026-12-22 (UTC), under SD Linux (JetPack) with the clocks of `../METHOD.md`
(GPU 1020 MHz, memory 3199 MHz). 0 of 69 checks against the exact reference
failed. It is a kernel benchmark, not an SLM-OS run.

The `_bs16` kernels timed here are those of `ab659873`. Their sums lose
precision for activations of about +-6e-4 and below, which none of the 69
checks used. The kernels were changed after this run, so these times are not
those of the current ones.

`env.log` shows nvcc 12.6, the board's toolkit. It compiled the benchmark
program only. The kernels were loaded from cubins built on the host with nvcc
12.0. The `bs16.cubin` copied back from the board is the host's file (sha256
`3b21289a...`), and the SASS in the two cubins has the sha256 of
`MANIFEST.json` at `ab659873`:

| Cubin | Kernel | SASS sha256 |
|---|---|---|
| `bs.cubin` | `slm_mm_q4k_hmma_bs` | `2db0c9bd67232f8fac8f86d68efca0bce625f4d7f7b61215b450daa81b3dde1f` |
| `bs.cubin` | `slm_mm_q6k_hmma_bs` | `cf6d7839aa911c122ff5b073c18fe1c3305ba7318d4cd0cf7174dabee970f479` |
| `bs16.cubin` | `slm_mm_q4k_hmma_bs16` | `eedfc7ed554b428d6d61115e2fe115ee7709978a8a4cf41a6e3ba2d6a8d3c3d1` |
| `bs16.cubin` | `slm_mm_q6k_hmma_bs16` | `1431f7f616f1d591d9ff61c3e15b84681cf8e029dcaa1f31a157ee7a68e177d3` |
| `bs.cubin` | `slm_mm_q4k_hmma_bsq` (not timed) | `c0f9d7f7cba9d93d224dada06c51aa74e9bbb378f41d395e5d411affedd88b95` |
| `bs.cubin` | `slm_mm_q6k_hmma_bsq` (not timed) | `b629bd928a3d568d56995901368505d0f44a193622a87e2ff8acff573d055d6d` |

| File | Content |
|---|---|
| `bench.log` | checks, then median, minimum and maximum time per shape |
| `mm_bs16_bench_raw.csv` | every timed launch |
| `instr.txt` | instruction counts of the kernels compared |
| `env.log`, `env-after.log`, `bs16.clk` | software, power mode and clocks |
| `snaps.log` | board state around each benchmark of that boot |

The board's host name in `env.log` is replaced with `HOST`, as
`docs/evidence/nic-25/tools/scrub.py` does. No other file held a host name,
MAC or IP address. The kernel logs of that boot are left out.
