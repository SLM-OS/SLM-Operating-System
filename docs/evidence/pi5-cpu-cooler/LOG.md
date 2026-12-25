# Log

Times in UTC.

- 2026-12-24, about 22:30: folder prepared off the board. No claim, no card, no boot.
  - Tools copied from `../pi5-cpu-final/tools/` and changed: `rules.py` (fast level, tag), both drivers, `board_loop.py`, `summarize.py`,
    `compare.py` (all thread counts), `test_tools.py`. New: `config.json` with `config.py`, `check_rules.py`, and the `probe` steps in both
    drivers. `idle_probe.py` is not needed any more.
  - **`check_rules.py` ran** on the recorded data: `rules-check.txt`.
  - **`test_tools.py` has not run.** The changed drivers, `summarize.py` and `compare.py` have not run either; only their syntax was checked.
- Open before the first boot: the owner's decision on the fan, the SLM-OS image, the test against the stub, the two probe boots, `config.json`.

## 2026-12-25: cooler fitted, before the probe boots

- **The owner fitted the active cooler on pi-5-2** and ran `test_tools.py` (sha256 581f6faf): 47 of 47 passed, `tools-test.txt`. The drivers,
  `rules.py`, `board_loop.py` and `config.py` have not changed since.
- **Fan under SLM-OS, by the coordinating agent, everyday kernel 26495c0b, booted 04:25:** GPIO45 (`0x1F000D8058`: 04400000 00000085) on function 5
  (GPIO) and low, PWM1 off (`0x1F0009C000` = 0), its clock off (`0x1F00018084` = 01000000), speed register 0x2084 = 8324. The owner
  hears the fan as relatively fast.
- **Decisions:** full fan speed on both sides, no new SLM-OS code; SLM-OS image 4e526d56c again.
- **04:33:50, an extra short Pi OS boot, only to look at the fan controls** (`probe/fan-look.txt`) and to try `tools/fan.py` (`probe/fan-try.txt`).
  Stock state: fan off at 31 °C. Full speed held through 45 s of load on all four cores (45.5 °C): PWM 255, 8415 rpm. The speed needs about a minute to settle. PWM
  125 and the way back to the stock trips worked too. Clean poweroff, off by 04:37:05.
- The board's clock was half a day behind right after the boot and right again 2.5 minutes later (time service).
- **`p1` for the probes:** image 0ae3e0df and test store aa0af476 copied, both originals renamed aside, `autoboot.txt.disabled` in place. All
  hashes checked. **The everyday store reads 377e68f3, not ae91ec8f as at 04:25.** In between, the everyday kernel had booted with it and saved it
  at its shutdown. That this changed it is likely, not proven.
