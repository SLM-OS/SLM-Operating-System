# 16-row prefill matmuls against `_bs` on the board (#1166)

Run of `scripts/cuda/harness/run-mm-bs16-bench.sh` on jetson-nano-2,
2026-12-22 (UTC), under SD Linux (JetPack) with the clocks of `../METHOD.md`
(GPU 1020 MHz, memory 3199 MHz). 0 of 69 checks against the exact reference
failed. It is a kernel benchmark, not an SLM-OS run.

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
