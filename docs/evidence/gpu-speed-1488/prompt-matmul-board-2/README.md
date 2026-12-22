# 16-row prefill matmuls after the precision fix, on the board (#1166)

The Q4_K `_bs16` kernel timed here, and with it the choice in `mm_bs16_wins`,
have been dropped since for `slm_mm_q4k_hmma_ahead` (`../prompt-matmul-board-3/`).
The Q6_K kernel is unchanged. "This branch" below means the branch at `817a9ccd`.

Second run of `scripts/cuda/harness/run-mm-bs16-bench.sh` on jetson-nano-2,
2026-12-22 20:16 UTC, under SD Linux (JetPack), GPU 1020 MHz, memory 3199 MHz,
CPU 1728 MHz in every sample. It is a kernel benchmark, not an SLM-OS run.
Three kernels ran: `_bs`, `_bs16` as in this branch, and `old`, the `_bs16` of
`ab659873` that `../prompt-matmul-board/` timed.

Printed last: `verdict: KEEP`, by the rule at the top of
`scripts/cuda/harness/mm_bs16_bench.cu`, written before the run.

**Checks** against the exact reference, 85 per kernel: `_bs` and `_bs16` failed
none, before the timing or in the repeat after it. `old` failed 11, all of them
the cases with small activations that were added with the fix. The run had to
show this, or the new cases would prove nothing on this GPU. A launch with a
wrong warp count failed as it must.

**The choice in `mm_bs16_wins`** against the medians in the csv, 10 shapes at
64, 40, 24 and 9 rows: it takes the faster kernel at 36 of 40 points. At the
other four it takes `_bs` for Q4_K where `_bs16` was faster by:

| K x N | Rows | `_bs` us | `_bs16` us | Loss |
|---|---|---|---|---|
| 1536 x 1536 | 9 | 99.1 | 97.2 | 1.9 % |
| 1536 x 1536 | 24 | 100.5 | 98.9 | 1.6 % |
| 8960 x 1536 | 9 | 555.0 | 547.3 | 1.4 % |
| 8960 x 1536 | 24 | 558.8 | 558.3 | 0.1 % |

**Cost of the fix**, `_bs16` over `old`: 0.99 to 1.01 at 38 of 40 points, and
1.02 to 1.03 for Q6_K 8960 x 1536 at 40 and 64 rows.

`env.log` shows nvcc 12.6, the board's toolkit, which compiled the benchmark
program only. The kernels came from cubins built on the host with nvcc 12.0;
`kernels.txt` compares their SASS with `MANIFEST.json` (`old`: at `ab659873`).

| File | Content |
|---|---|
| `bench.log` | checks, times per shape and row count, verdict |
| `mm_bs16_bench_raw.csv` | every timed launch |
| `instr.txt` | instruction counts of `_bs` and `_bs16` |
| `kernels.txt` | SASS sha256 of the kernels that ran |
| `env.log`, `env-after.log`, `bs16b.clk` | software, power mode and clocks |
| `snaps.log` | board state around the benchmark |

The logs were searched for host names, MAC and IP addresses; none is left.
The kernel logs of that boot are left out.
