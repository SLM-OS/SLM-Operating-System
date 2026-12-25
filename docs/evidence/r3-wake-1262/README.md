# R3 wake on 20 cold boots: closing check of #1262

#1262: one iteration of `test_wake_during_switch_out` in 600 failed on jetson-nano-2 on 2026-11-14. Three READY tasks
on CPU 5 did not run for 2 s (`NOT-FINISHED`). This run repeats that test on the same board with the fixes merged since
then (#1263, #1505, #1512 and others).

**Result (2026-12-25): not reproduced.** 20 of 20 cold boots pass, 4000 of 4000 iterations.

| | This run | The failing boot of 2026-11-14 |
|---|---|---|
| Iterations | 4000 passed, 0 failed | 199 passed, 1 failed |
| Slowest iteration | 312.9 ms (median 308.1 ms) | 2414 ms (others 311 to 338 ms) |
| Unfinished 10 ms after the stop (`slow finish`) | 0 | not recorded |
| Prelude or run queue lock wait over 1 ms (`swo-diag prelude`) | 0 | not recorded |
| `bad_gen`, `two_cpus` | 0 on all 4000 lines | 0 |

The unpadded kernels measured on this board on 2026-11-15 had a slow finish in 2.8 % of the iterations on this boot path
(table in #1262).

## Method

- **Image:** test kernel of main `a778b4af0`, `PLATFORM=JETSON_ORIN_NANO SWO_DIAG=ON
  TEST_FILTER=test_wake_during_switch_out TEST_REPEAT=200` (`IMAGE.txt`). Its sha256 was compared at each deploy
  (`boots/stage-*.txt`).
- **Boots:** each one a power-on after at least 45 s off (`cold-times.txt`), started from the session slot with
  `scripts/jetson-uefi-deploy.sh --session --no-reboot`. The firmware reports `Coldboot` on each. The board's own image and
  boot order were not touched (`check-before.txt` and `check-after.txt` are identical).
- **Pass rule:** `PLAN.md`, written before the first boot. `SUMMARY.txt` has the verdict of each boot,
  `boots/boot-*.log` the full console.
- **Not counted:** one boot of the board's own SLM-OS after boot 1, because a key was lost in the firmware menu
  (`misses.txt`). No capture was lost and no test boot was left out.

## Limits

- **This is not proof that the fixes cured it on hardware.** At the original rate of 1 in 600, 4000 clean iterations would
  come up by chance about 0.1 % of the time. But that rate rests on one failure, and later hardware runs without the fixes
  for #1505 and #1512 had none in 12000 iterations.
- **The kernel is not the one of 2026-11-14.** Test kernels now have lockdep on by default, and an iteration makes 39,275 to
  40,432 task moves, against about 53,700 then.
- One board, UEFI-direct boot, the wake phase of the test only.
