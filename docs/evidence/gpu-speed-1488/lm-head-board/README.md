# One-row Q6_K kernel under JetPack: raw logs (#1488)

One run of `scripts/cuda/harness/run-mm-b1s-bench.sh` on jetson-nano-2,
2026-12-22 16:32 UTC, in SD Linux at MAXN_SUPER with `jetson_clocks`. What it
shows and what it does not is in `docs/design/slm-gpu-program.md`, "One-row
Q6_K for large N".

| File | Content |
|---|---|
| `lmhead/bench.log` | checks, summary, the `DECISION:` line |
| `lmhead/mm_b1s_bench_raw.csv` | every timed launch |
| `lmhead/env.log`, `lmhead/env-after.log` | clocks, power mode and toolkit before and after |
| `lmhead/kernels.txt` | the two kernels' registers, shared memory and code sha256 |
| `lmhead/build.log` | compiler output for the benchmark (empty) |
| `lmhead.out`, `lmhead.rc` | the script's own output and exit code |
| `lmhead.clk` | GPU, memory and CPU clocks and the GPU temperature every 5 s |
| `snaps.log` | clocks and temperatures around each benchmark of the session |
| `SHA256SUMS.board` | hashes taken on the board, before scrubbing |

`lmhead/env.log` and `lmhead.out` are scrubbed: the board's Linux hostname is
replaced with `HOST`, so their hashes differ from `SHA256SUMS.board`. A MAC
address would read `MAC`; neither file had one. Nothing else was changed. The
two dmesg files in `SHA256SUMS.board` are left out because they hold MAC
addresses.

`mm_b1s_bench --decide lmhead/mm_b1s_bench_raw.csv` prints the summary and the
decision again without a GPU.
