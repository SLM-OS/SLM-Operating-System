# The prefill matmuls of this branch, on the board (#1166)

Run of `scripts/cuda/harness/run-mm-bs16-bench.sh` on jetson-nano-2,
2026-12-22 20:46 UTC, under SD Linux (JetPack), GPU 1020 MHz, memory 3199 MHz,
CPU 1728 MHz in all nine samples. It is a kernel benchmark, not an SLM-OS run.
The GPU was at 49.9 C at the start, 4 C warmer than for `../prompt-matmul-board-2/`.

| Name in the logs | Q4_K | Q6_K |
|---|---|---|
| `bs` | `slm_mm_q4k_hmma_bs` | `slm_mm_q6k_hmma_bs` |
| `new` | `slm_mm_q4k_hmma_ahead` | `slm_mm_q6k_hmma_bs16` |
| `old` | the `_bs16` kernel of `ab659873`, dropped | `_bs16` as in `ab659873` |

Printed last: `verdict: KEEP`. The rule was fixed before the run: `new` at most
1.02 times `bs` at every shape and row count.

**Checks** against the exact reference, 85 per kernel: `bs` and `new` failed
none, before the timing or in the repeat after it. `old` failed 11 (5 Q4_K,
6 Q6_K), all with small activations, which shows that the checks see that
defect on this GPU. A launch with a wrong warp count failed as it must.

**Times**, medians of the csv, 10 shapes at 64, 40, 24, 16 and 9 rows: `new` was
faster than `bs` at all 50 points. The worst was 0.850 (Q6_K 2048 x 512, 40
rows); for Q4_K the worst was 0.757 (1536 x 1536, 64 rows). Against `old`, Q4_K
`new` took 0.61 to 0.75. For Q6_K, `new` over `old` is the cost of the precision
fix: 0.99 to 1.03, the most at 8960 x 1536 with 64 rows.

`env.log` shows nvcc 12.6, the board's toolkit, which compiled the benchmark
program only. The kernels came from cubins built on the host with nvcc 12.0;
`kernels.txt` compares their SASS with `MANIFEST.json` (`old`: at `ab659873`).
`instr.txt` holds instruction counts of `_bs` and `_bs16`, Q6_K only. The other
files are described in `../prompt-matmul-board-2/README.md`.

The logs were searched for host names, user names, MAC and IP addresses; none is
left. The kernel logs of that boot are left out.
