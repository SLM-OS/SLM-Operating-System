# Decode gets about 1 % slower once the board is warm (pi-5-1)

In the shared series the seventh decode of a boot was 15 to 40 ms slower on the series
image, and 2 to 5 ms on plain main. These boots, 2026-12-24 UTC, ask why. `PLAN.md` holds
the plan with its additions, each dated against the boots it came before, and the result.

**Result:** plain main has the same step. It comes when the board is warm and goes when it
has cooled, so #1828, #1812 and #1827 don't cause it. The mechanism is not shown; #1837
follows it.

| Boot | Image | Fast, ms | Slow from request | Step |
|---|---|---|---|---|
| O1 | plain main d146e32f5 | 3688 | 9 | +37 ms |
| F1 | series image 5ee6eedaf | 3660 | 8 | +28, then +40 ms |
| F2 | series image | 3660 | 6 | +32, then +40 ms |
| O2 | plain main | 3686 | 5 | +19, then +40 ms |

- **H1** (plain main): decode was fast again after an idle minute that left the chip at
  39.4 C, then slow again. A count of requests or the time since boot is excluded.
- **H2** (plain main): the load meant to warm the chip reached 41.6 C at most, so the
  condition of the test was not met. No evidence either way.
- **H3** (plain main): slow from request 8 at 47 to 48 C; still slow after idling at
  41.6 C; fast at 38.3 C. The clock measured 2400.0 MHz in 12 of 12 readings, fast and
  slow. Per token: `lm_head` +1.6 %, `gqa` +1.2 %, `matmul` +0.7 %, `rmsnorm` and `rope` 0.
- **Not shown:** why the seventh request slowed on the series image in 10 of 10 boots and
  on plain main in 0 of 3 in the earlier series. That series ran on the old power supply.

The throttle word was 0x0 at every reading, with 2 threads. The owner had swapped the
board's supply at about 04:40 UTC, before these boots; `../../series-1693-1812/README.md`
has the details. Figures from before the swap are not compared with these.

## Files

- `runs/<boot>-*`: console, requests, upload, uptime and boot check of each boot; `C0` is
  the check boot, not measured.
- `runs/void-O1/`, `runs/void-O2/`: two boots without a result, because of network stalls
  to the board. Each has a `README` with the reason.
- `IMAGES.txt`: `main` with one of the three changes each (P1693, P1695, P1812). Built in
  case only the series image had drifted; **not booted**.
- `scripts/`: the scripts as run, private paths replaced. MAC addresses are `<mac>`.
