# Eviction pressure, step 0 (#1534): measurement method

Written on 2026-12-23, before any counted run. Changes after that go in `LOG.md`,
dated, with the reason. The design is the 2026-12-23 comment on #1534.

## What runs

`tools/pressure_run.py` drives one cold boot over the telnet shell. Three models are
loaded, one CPU session each (`--gpu cpu`, greedy, seed 1, context 512). Every arm
runs the same 12 requests (`tools/workload.py`, seed 1), the session reset before
each, in whole passes until at least 60 s have gone by.

| | jetson-nano-1 | pi-5-2 |
|---|---|---|
| Tenants | Qwen2.5-1.5B, Llama-3.2-1B, SmolLM2-135M (all Q4_K_M) | SmolLM2-135M loaded three times, as three separate models |
| Threads | 6 | 1 |
| Clocks | `clocks fixed` on every boot, checked before and after every arm | the board's own prompt clock (2.4 GHz) |
| Fill of a missing block | copy from RAM | copy from RAM; two arms read the SD card |

The Pi 5 tenants are three copies of one model because that board has no larger
model that fits. The pager keeps them apart, so they share no blocks.

## Arms

| Arm | Pool, MB (2 MB blocks) | Policies |
|---|---|---|
| `resident` | no pager | none |
| `fit-lru`: the pager without pressure | Jetson 1024 (512), Pi 320 (160) | lru |
| `switch-*`: any one model fits, not all | Jetson 1024 (512), Pi 128 (64) | lru, lfu, first_candidate |
| `over-*`: a little under the largest model | Jetson 896 (448), Pi 96 (48) | lru, lfu, first_candidate |
| `switch-lru-sd`, `over-lru-sd` | Pi only, as above, blocks read from the SD card | lru |

- **Jetson `fit-lru` runs only the Qwen requests.** The pool cannot exceed 1024 MB
  and the three models together need more. It is compared with the same requests in
  `resident`.
- **`over-lru-sd` runs one request of 4 tokens,** because a token is expected to take
  several seconds. It gives a rate, not a comparison of whole runs.
- `first_candidate` evicts the lowest-numbered pool slot. In a loop that behaves like
  evict-newest.

Each arm starts with an empty pool; those first loads are counted. The arm order is
rotated by one per boot.

## Runs

Five cold boots per board, at least 45 s off. A boot whose script exits non-zero is
reported and repeated, never dropped silently. One trial boot per board may come
first; it is labelled `trial` and not counted.

## Figures

- **Faults and evictions:** the pager's counters, per second of the window and per
  generated token. Prompt tokens cause faults too, so faults per forward pass (prompt
  plus generated tokens) is also given.
- **Decode speed:** generated tokens over decode time, summed over the requests.
- **Energy per token:** wall energy of the window (labctl `power_samples`) over
  generated tokens. Prompt processing is included, so it is comparable between arms
  here and not with the decode-only figures in `docs/results.md`. Coverage under 90 %:
  the arm is not used for energy.
- Mean, sample standard deviation and n over the five boots. A difference is claimed
  only if the per-boot values do not overlap and Welch's t-test gives p < 0.01.

## Pass criteria, from the design

1. The generated text of every request is the same in every arm.
2. The board's fault count for the first pass equals an offline replay of the recorded
   trace, for `lru` and `first_candidate`.
3. **Meaningful rate:** at least 1 eviction per second and at least 1 per generated
   token, averaged over the window.
4. **Eviction can matter:** (faults of the best simple policy minus Belady's faults) x
   the measured time per fault is over 5 % of that arm's run time. If not, the report
   says so.

## Traces

One boot per board after the counted ones, or the trial boot, with `slm trace` on.
The recorder holds 2^20 records. Seed 1 is recorded for the replay check; seeds 2 to 5
give sequences that were not measured. They are converted to EVT1.
