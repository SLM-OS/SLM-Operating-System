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

## Probe boots, not counted

- **`ps` (SLM-OS), 04:41:27 power on: no probe. Operator error:** the wait before the power-on ran into the shell's time limit, so the board
  came on after 4 min 22 s off and before the driver was started. The driver refused the boot as older than itself, as it should, and was
  stopped. The boot was used for one reading of the fan registers on the measurement image (`probe/ps-fan.txt`: pin and PWM as on the everyday
  kernel, 8194 to 8225 rpm one minute after the boot) and for the console text (`probe/ps-console.txt`: only the known `[ERROR]` line, #1622).
- **`ps2` (SLM-OS), 04:47:59 power on after 5 min 11 s off,** uptime 7 s at the first login. All steps ran, word 0x0 throughout, at most 62.0 °C.
  - **Its console text is lost.** The capture was cut off after 30 minutes by the limit of the MCP client. It went on inside labctl for 13 more
    minutes and held up every call that needs the hardware lock; `power_read` was not affected. So the late replies of this boot are not checked against
    the console, and it is not known whether it printed a new `[ERROR]` line. All texts matched the reference.
  - Fan after the driver had ended (`probe/ps2-fan.txt`): 8640 to 8655 rpm, pin and PWM as before.
- **`pl` (Pi OS), 05:37:02 power on after 5 min 16 s off,** uptime 13 s at the first login. `fan.py full` was done 37 s after the boot, the
  driver's first reading came at 90 s. All steps ran, word 0x0 throughout, at most 62.6 °C. `check_fan.py`: PWM 255 at all 286
  readings that hold it, 8486 to 8761 rpm.
- **Same boot, after the driver:** 06:20 to 06:30 the power of each fan level at idle, 06:30 to 06:37 the stock governor
  (`tools/fan_probe.py`). Word 0x0 throughout.
- Results and the values chosen from them: METHOD.md. Wall power for orientation (whole stretches with the readings and pauses in them, one boot each, no result):

| | SLM-OS | llama.cpp |
|---|---:|---:|
| idle, model loaded, last 3 of 15 min | 3.76 W | 3.61 W |
| 1 thread, 200 s | 6.52 W | 6.54 W |
| 4 threads, 480 s | 9.85 W | 10.06 W |

- 06:38 clean poweroff, 0.0 W. `autoboot.txt.disabled` in place again. **The test files stay on the card;** the image still reads 0ae3e0df. The test
  store now reads a3f7d5d9 instead of aa0af476, so SLM-OS boots do change the store file. The everyday store is unchanged since the first check (377e68f3).
- **The everyday store to restore at the end is 377e68f3.** ae91ec8f was hashed at 04:25 UTC. Between that and the first 377e68f3 lies one boot of the everyday
  kernel, the coordinating agent's fan check, and its shutdown. That is the likely cause, not a proven one.

## Counted series, written before the first counted boot

- Order S L L S S L L S S L, with `config.json` as committed. Boots k1 to k5 are SLM-OS, c1 to c5 llama.cpp. No rule, limit or value changes from here on.
- **Deviation from `../pi5-cpu-final/METHOD.md`: two console captures per SLM-OS boot** instead of one. The change is placed in the idle time between the 2-thread and
  the 3-thread setting. A capture can't be ended early, so the first one's length is chosen beforehand (about 16 minutes). If a void window or a long wait for the start
  temperature moves the change into a counted window, that is logged, and `summarize.py` decides whether the boot is confirmed; the boot is not
  discarded for it. The length of each gap is logged.
- **Pause for a check after the first boot of each side.** The series stops there if `cool` voided a window, a boot ended early or the captures failed.
- Every console text is searched for `[ERROR]` lines other than the known one (#1622).
- **The fast level of every boot and thread count is reported** (`fast-levels.txt`), because the step on Pi OS (0.6 %) is below the 1.0 % mark of
  `summarize.py`. No boot is discarded for it.
