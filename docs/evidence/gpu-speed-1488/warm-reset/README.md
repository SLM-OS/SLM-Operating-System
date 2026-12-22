# #1541: decode after a warm reset, jetson-nano-2, 2026-12-22

**Result: the slowdown did not reproduce.** Three warm resets from SD Linux
decode Qwen2.5-1.5B at the same rate as a cold power-on of the same image, over
the GPU temperatures where the December run fell. No cause is shown, and
nothing here shows that the December slowdown is fixed.

One diagnostic image (commit `66006021`, sha256 `ee8b008d...`) in both arms,
from the session slot. Order: warm 1, cold 1, warm 2, warm 3. Each boot runs
the baseline's order (p1, L512, L2048, six runs each), then p1 15 times back to
back as in the issue. Medians with [min-max] over runs; the first run of each
of the three series is left out.

| Boot | p1 | L512 | L2048 | p1 x 15, first / last run | GPU C in the 15 | GPC MHz measured in the 15 |
|---|---|---|---|---|---|---|
| cold 1 | 53.67 | 53.09 | 50.93 | 53.63 / 53.60 | 61.9-65.3 | 1007.0 [1005.4-1015.4] |
| warm 1 | 53.64 | 53.10 | 50.92 | 53.63 / 53.64 | 61.2-65.5 | 1007.7 [1006.5-1008.6] |
| warm 2 | 53.62 | 53.04 | 51.09 | 53.60 / 53.59 | 62.1-65.6 | 1006.8 [1005.7-1009.8] |
| warm 3 | 53.63 | 53.04 | 50.91 | 53.59 / 53.61 | 62.5-66.3 | 1006.7 [1005.5-1010.3] |
| December, warm | | | | 50.84 / 48.25 | 51.5-64.8 | not measured |
| December, cold | | | | 53.88 / 53.87 | 53.6-66.7 | not measured |

Decode is in tok/s. In every run of both arms the requested GPC rate was
1020 MHz, the EMC measured 3192 MHz and the GPU rail's ADC read 756-800 mV.
Both throttle status words were 0 before and after the runs. The boot log's
`rst_source` is 0xb on the warm boots and 0x0 on the cold one. The five cold
boots of the baseline (another image) gave 53.64-53.67 for p1.

SD Linux before each warm reset: 25W mode, dynamic clocks, GPU idle at 306 MHz,
`jetson_clocks` not run, up for less than a minute after a cold power-on
(`linux-before-warm-*.txt`).

## What differs from December

Any of these could be why it does not show. None was tested.

- **Board.** December was jetson-nano-1.
- **Image.** December was `602a5e55` and `2f211680`. GPU clock gating (#1660)
  and the sleeping GPU wait (#1662) came after both.
- **SD Linux before the reset.** December's logs do not record its power mode,
  uptime or GPU use. 25W with dynamic clocks is the default and is assumed.

## Not done

The rate re-request (`clocks gpc`) was not run on either arm: there was no slow
boot to repair. The idea that the GPU clock falls below its request after a
warm reset is therefore neither shown nor ruled out for the December boots.

## Files

`runs.jsonl` has every run with its readings before and during it.
`<arm>-<n>.txt` is the shell log, `<arm>-<n>.txt.bpmp` the BPMP reads,
`boot-<arm>-<n>.txt` the console. The script stops and marks the boot void on a
failed or implausible BPMP read; none occurred.
`linux-cold-bpmp-c2.txt` has the same readings on SD Linux at MAXN_SUPER.
