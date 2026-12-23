# #1541: decode after a warm reset, jetson-nano-2, 2026-12-22

**Result: the slowdown did not reproduce on this board.** Five warm resets from
SD Linux decode Qwen2.5-1.5B at the rate of a cold power-on, over the GPU
temperatures where the December run fell. One of the five ran December's source
and flags, and one followed SD Linux at its highest clocks. No cause is shown,
and nothing here shows that the December slowdown is fixed.

p1 15 times back to back, as in the issue:

| Boot | Image | SD Linux before the reset | First / last run, tok/s | Range | GPU C | GPC MHz measured |
|---|---|---|---|---|---|---|
| cold 1 | diagnostic | (cold power-on) | 53.63 / 53.60 | | 61.9-65.3 | 1007.0 [1005.4-1015.4] |
| warm 1 | diagnostic | 25W | 53.63 / 53.64 | | 61.2-65.5 | 1007.7 [1006.5-1008.6] |
| warm 2 | diagnostic | 25W | 53.60 / 53.59 | | 62.1-65.6 | 1006.8 [1005.7-1009.8] |
| warm 3 | diagnostic | 25W | 53.59 / 53.61 | | 62.5-66.3 | 1006.7 [1005.5-1010.3] |
| dec-warm 1 | December's source | 25W | 53.48 / 53.68 | 53.48-53.71 | 46.5-63.5 | not measured |
| warm-maxn 1 | diagnostic | MAXN_SUPER, loaded | 53.64 / 53.65 | 53.62-53.66 | 51.4-63.5 | 1008.1 [1007.3-1016.3] |
| December, warm | `602a5e55` | not recorded | 50.84 / 48.25 | | 51.5-64.8 | not measured |
| December, cold | `602a5e55` | (cold power-on) | 53.88 / 53.87 | | 53.6-66.7 | not measured |

The December rows are jetson-nano-1; all others are jetson-nano-2. The first
four boots ran the baseline's order (p1, L512, L2048, six runs each) before
these 15 runs, so they start warmer. In dec-warm 1 the first two runs are the
two at 53.48; the other 13 are 53.68-53.71.

The first four boots at the other prompt lengths (medians, first run left out):

| Boot | p1 | L512 | L2048 |
|---|---|---|---|
| cold 1 | 53.67 | 53.09 | 50.93 |
| warm 1 | 53.64 | 53.10 | 50.92 |
| warm 2 | 53.62 | 53.04 | 51.09 |
| warm 3 | 53.63 | 53.04 | 50.91 |

In every run of the diagnostic image the requested GPC rate was 1020 MHz, the
EMC measured 3192 MHz and the GPU rail's ADC read 756-800 mV. Both throttle
status words were 0 before and after the runs. The boot log's `rst_source` is
0xb on the warm boots and 0x0 on the cold one. The five cold boots of the
baseline (another image) gave 53.64-53.67 for p1.

## Images

- **Diagnostic:** commit `66006021`. The first four boots used sha256
  `ee8b008d...`, whose version string says `66006021-dirty`: evidence files of
  baseline cycle 4 were being written, untracked, when it was built. The source
  had been committed just before. That file was overwritten by a later build,
  so warm-maxn 1 used a rebuild from a clean checkout, `6a2a984d...`.
- **December's source:** `602a5e55` with D1's flags, rebuilt from a clean
  checkout. Its sha256 is `15f75ef8...`, not the `31c61638...` of
  `docs/evidence/d1-power/images/jetson-602.manifest`. The build stamp alone
  makes the hashes differ, and December's binary was not at hand for a
  comparison. The size (9521664 bytes) and the sha256 of the GPU shaders
  (`e0ed4821...`) are the same.

## SD Linux before each reset

- **25W boots:** dynamic clocks, GPU idle at 306 MHz, `jetson_clocks` not run,
  Ollama stopped, up for up to about 3 minutes after a cold power-on.
- **warm-maxn 1:** `nvpmodel -m 2`, `jetson_clocks`, then `llama-bench` (5 x 256
  tokens, 46.23 tok/s), ending a few seconds before the reset was asked for.
  Read after it: GPC 1020 MHz requested and 1016.6 measured, EMC 3199, 55.6 C.

The state before each is in `linux-before-*.txt`.

## What is still untested

- **Board.** December was jetson-nano-1, and no boot on this page was. One cold and
  one warm boot there followed on 2026-12-23: the warm one was 3.1 % slower
  (`nano-1/README.md`).
- **SD Linux in December.** Its power mode, uptime and GPU use before the slow
  boots are not in the logs. D1's power notes say 25W was the default and as
  found, and that Ollama was running at the end of that work; it was stopped
  here. For the Llama figures of 2026-12-08 the lab notes show MAXN_SUPER left
  on by the Linux run.
- **Number of boots.** December's image and the MAXN_SUPER state have one boot
  each here. A slowdown that comes only on some warm resets could be missed.
- **Low GPU clock.** The rate re-request (`clocks gpc`) was not run, because no
  boot was slow. The idea that the GPU clock falls below its request after a
  warm reset is neither shown nor ruled out for the December boots.

## Files

`runs.jsonl` has every run, with the clock readings before and during it where
the image has them. `<arm>-<n>.txt` is the shell log, `<arm>-<n>.txt.bpmp` the
BPMP reads (empty for `dec-warm-1`: that image has no reader),
`boot-<arm>-<n>.txt` the console. The script stops and marks the boot void on a
failed or implausible BPMP read; none occurred.
`linux-cold-bpmp-c2.txt` has the same readings on SD Linux at MAXN_SUPER.
