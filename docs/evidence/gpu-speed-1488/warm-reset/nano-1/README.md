# #1541 on jetson-nano-1: one cold and one warm boot, 2026-12-23

**Result: the warm boot decoded 3.1 % slower than the cold one.** One boot each,
so this points to the slowdown of #1541 on this board and does not measure it.

SLM-OS `2f58a9ae` (sha256 `53b0797a6a851151...`), the same file on both boots,
Qwen2.5-1.5B, p1 with 256 tokens, 15 times. The compared figure was fixed before
the boots: the median of runs 2 to 6.

| | Cold power-on | Warm reset from SD Linux |
|---|---|---|
| `rst_source` in the boot log | 0x0 | 0xb |
| **Median of runs 2 to 6, tok/s** | **62.823** | **60.884** (-3.1 %) |
| Run 1 / run 15, tok/s | 62.697 / 62.809 (+0.18 %) | 60.895 / 60.868 (-0.04 %) |
| Range of all 15 runs, tok/s | 62.686-62.833 | 60.867-60.895 |
| First token, ms | 55 | 55 (run 1: 56) |
| GPU temperature, first to last run, C | 44.6-61.9 | 48.7-63.3 |
| Clock read-backs matched (CPU 1728, GPU 1020, EMC 3199 MHz) | 4 of 4 | 4 of 4 |
| `slm outcheck` | PASS, 16 of 16 | PASS, 16 of 16 |

All 15 runs, tok/s:

- cold: 62.697, 62.686, 62.705, 62.823, 62.833, 62.830, 62.824, 62.828, 62.824,
  62.821, 62.821, 62.812, 62.815, 62.813, 62.809
- warm: 60.895, 60.891, 60.884, 60.883, 60.885, 60.881, 60.880, 60.887, 60.876,
  60.874, 60.872, 60.869, 60.869, 60.867, 60.868

The text is the same, byte for byte, on all 30 runs. Neither boot printed an
`[ERROR]` line.

## What it does and does not show

- The GPU rate read back is the rate SLM-OS asked for, not a measured one. This
  image cannot measure it, so a GPU clock below its request is still possible.
- It differs from December: that warm boot (`602a5e55`, same board) was 6 % slow at
  the first run and 10 % at the fifteenth. Here the loss is smaller and constant.
- jetson-nano-1's spread between boots was not measured with this image. On
  jetson-nano-2 five cold boots of it were within 0.05 %.
- The cause is not known.

## SD Linux before the warm reset

25W mode, up for about a minute after a cold power-on, Ollama running with no
model loaded, no other inference. Nothing was changed. December's power mode is
not known. The state is in `state-before-warm.txt`; its first time stamps are from
before the clock was synchronized.

## Files

`cold.txt` and `warm.txt` are the shell logs, `boot-*.txt` the consoles,
`runs.jsonl` and `clock-checks.jsonl` every run and read-back, `deploy-*.txt` and
`state-*.txt` the staging and SD Linux's state. `../../tools/pair_run.py` ran both.
The Ethernet MAC address and the host name are masked. The board was left as found
(`state-before.txt` and `state-after.txt`: same boot state).
