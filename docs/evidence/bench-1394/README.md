# #1394 bench verb captures

Serial captures of the fixed `bench context / irq / ipc / shared` verbs
(branch `fix/1394-bench-verbs`, afe1c604; the two `*-final-*` files are the final commit 72581507) and of the old `bench context`
for board comparison, taken 2026-12-06/07 on jetson-nano-1 and pi-5-2.
Lines are copied from the console; summary lines (`mean of run means`)
are computed from them.

| File | Board | What |
|---|---|---|
| `pi5-2-fix-boot1.txt` | pi-5-2 | All four fixed verbs on one boot |
| `pi5-2-ctx-series.txt` | pi-5-2 | Fixed `bench context` 3 boots x 2 runs; old verb (main be65419f) 3 runs |
| `nano1-fix-boot1.txt` | jetson-nano-1 | All four fixed verbs on one boot, then Qwen from `/boot/models` on the GPU program (`slm outcheck` PASS) |
| `pi5-2-final-72581507.txt` | pi-5-2 | All four verbs on the final commit (after the critic fixes) |
| `nano1-final-72581507.txt` | jetson-nano-1 | All four verbs on the final commit (after the critic fixes) |
| `nano1-ctx-series.txt` | jetson-nano-1 | Fixed `bench context` 3 boots x 2 runs; old verb (default image b905ae9e-dirty) 2 runs |

The ledger that uses them: `docs/perf/context-switch.md`.
