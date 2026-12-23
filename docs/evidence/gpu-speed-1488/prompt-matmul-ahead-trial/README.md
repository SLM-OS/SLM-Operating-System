# Q4_K prefill matmuls with loads issued ahead: the trial (#1166)

The trial that led to `slm_mm_q4k_hmma_ahead`, on jetson-nano-2 under SD Linux
(JetPack), 2026-12-22. It is the reason for choosing that design. **It does not
measure the kernel in the tree:** every variant timed here (`a0` to `a2r16`)
stored the low part of the sub-block sums without the factor 2^11, and none of
the 238 checks used activations small enough to show the error that causes.

The trial's source is not in the tree. It was built on `ab659873`.

| Variant | What it does |
|---|---|
| `bs` | `slm_mm_q4k_hmma_bs`, 15 weight rows per tile |
| `a0` | `bs` with x and weights staged in shared memory, no load ahead |
| `a1`, `a2` | `a0` with the copies issued one or two passes ahead |
| `a1r16`, `a2r16` | the same with 16 weight rows per tile and the sums computed once per CTA |

Printed last: `DECISION: GO` for `a2r16`, by a rule fixed before the run.
Timed at 64 and 40 rows only.

What the counters of the profiles show at K = 1536, N = 8960:

- Waiting for loads was one part of the time, not the main one. Issuing them
  ahead (`a0` to `a1`) cut the stall on them from 20.7k to 2.0k warp cycles, but
  the time only to 0.912. The benchmark's own rule prints that the wait for
  loads is not the cost.
- Staging alone (`bs` to `a0`) took 15 % off the SM cycles.
- 16 rows per tile with the sums once per CTA (`a2` to `a2r16`) took another
  16 % off.

These are differences between variants. They do not say what limits the kernel
that remains.

| File | Content |
|---|---|
| `bench.log`, `ahead.out` | checks, times, decision; the whole console output |
| `mm_ahead_bench_raw.csv` | every timed launch |
| `profile-*-stalls.txt`, `profile-*-pcsamp.txt` | Nsight Compute counters and samples |
| `env*.log`, `cooldown.log`, `ahead.clk`, `snaps.log` | software, clocks, board state |

The logs were searched for host names, user names, MAC and IP addresses; none is
left but the profiler's `127.0.0.1`. The empty build log and the two binary
sampling reports are left out.
