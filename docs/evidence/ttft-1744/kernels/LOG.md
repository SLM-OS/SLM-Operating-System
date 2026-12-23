# Log of the prefill matmul work (#1744)

Times are UTC, from labctl's clock.

## JetPack bench 1, 2026-12-23 (`jetpack-1/`)

- Kernels and METHOD.md committed as `bb0f5cf65` before the board was powered on.
- 14:10: first power-on. The boot menu lost the `Down` key and the board booted
  its default SLM-OS; one power cycle later it was at SD Linux.
- SD Linux was at 25W. MAXN_SUPER and `jetson_clocks` set, GPU 1020 MHz and EMC
  3199 MHz before and after both runs. Put back to 25W, bench files removed, board
  off at 14:15, as found.
- `r1-env.log` starts with a wrong date: SD Linux had not set its clock yet.
- Both runs: 704 of 704 checks passed, and the deliberately wrong launch failed.
- Kernels in use today had the sha256 of `MANIFEST.json`.

### Result (measured; `jetpack-1/pick.txt`, columns from run 1, times from run 2)

Qwen2.5-1.5B, ms of a prompt step per 64 rows:

| shape | now | chosen, 256 rows | predicted |
|---|---|---|---|
| gate, up | 19.1 | 15.2 | 16.2 |
| down, Q6_K | 9.8 | 5.9 | 5.6 to 6.2 |
| down, Q4_K | 5.7 | 3.5 | 4.1 |
| q, o | 4.4 | 2.8 | 2.8 |
| k, v | 4.6 | 0.8 | 0.8 |
| sum | 43.6 | 28.2 | 29.5 to 30.1 |

| rows | Qwen now | Qwen chosen | Llama now | Llama chosen |
|---|---|---|---|---|
| 64 | 43.8 | 35.7 | 26.1 | 23.7 |
| 128 | 43.6 | 29.6 | 26.2 | 21.9 |
| 256 | 43.6 | 28.2 | 26.3 | 21.1 |
| 512 | 43.5 | 27.4 | 26.3 | 20.2 |

The rule of METHOD.md says go at 128 and at 256 rows: checks pass, the sum is at
or under 30.5, and no shape is slower at 64 rows.

`now` is 43.6 ms here and 41.9 ms in the profile on SLM-OS. The difference is not
explained; the bench scrubs the L2 before every launch, which a prompt step does
not.

### A simpler launch rule

Chosen after seeing the data, read from run 2: 16-tile CTAs with 6 warps for
N > 512 and more than 64 rows in the last CTA row, otherwise 8-tile CTAs with 8
warps, x groups as neighbours. Qwen 37.9 / 29.8 / 28.2 / 27.4 and Llama
24.0 / 22.9 / 21.2 / 20.3 ms at 64 / 128 / 256 / 512 rows. The kernels that split
the Q6_K scale (`pf8s`, `pf16s`) were slower than the others for every down
projection at 256 rows and are dropped.
