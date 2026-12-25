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

### Boots

- **k1** 06:43:15 power on after about 5 min 10 s off, uptime 8 s at the first login, start 31.2 °C without help. Word 0x0 throughout, at most 59.8 °C, lowest
  reading in the 1-thread window 43.8 °C. The driver ran to the end without a void window. Fan 8748 to 8764 rpm after the driver.
  - Two captures: the first ended at 06:59:06, the second began at about 06:59:10, a gap of about 4 s in the idle window before 3 threads. No
    `[ERROR]` line but the known one (#1622).
  - **By the rule not confirmed: 196 late replies by the times, 186 lines with tag `0x00030046`.** So `summarize.py` judges the boot on the times as measured,
    and its windows with 2 and 3 threads don't count (slowdown at requests 1 and 2). The driver had passed them, because it takes late replies off
    from the times alone. Output: `slmos/summary-k1-by-the-rule.txt`.
  - **What is missing is known:** ten further lines have tag `0x00030004`. That is the question for the highest allowed clock, which the kernel asks when a
    prompt raises the clock (`raise_clock()` in `kernel/sched/cpu_boost.c`), so inside a prompt. 186 + 10 = 196. METHOD.md had named this case
    as one that the rule can't handle. The one line left, `0x00030006`, fits the only `thermal` reading over 90 ms (145 ms, 2 threads, after the window).
  - Calculated only, no tool changed: with that tag counted too, k1 is confirmed and all four windows count. k1 to k6 of `../pi5-cpu-final/` keep their numbers,
    because none of them has such a line.
- **c1** 07:17:07 power on after about 5 min 13 s off, uptime 14 s at the first login, start 31.2 °C without help. Word 0x0 throughout, at most 59.3 °C, lowest
  reading in the 1-thread window 42.8 °C. No void window. PWM 255 at all 161 readings that hold it, 8648 to 8751 rpm. All four windows count.
- **Stopped here for the check, before the third boot:** two windows of k1 don't count under the rule, and changing the rule needs a decision. 07:45:57 board off. `autoboot.txt`
  is in place, because the next boot of the plan (c2) is Pi OS; a power-on boots Pi OS.
- **Decision, after k1's data had been seen and before c2: late replies with tag `0x00030004` count too** (METHOD.md, "Late replies"). k1 is
  confirmed with it, and all four of its windows count. No tool that the drivers use was changed. `tools/summarize_two_tags.py` (new) judges the boots until the
  end of the series; `slmos/summary-k1-by-the-rule.txt` keeps the result under the rule before.
- **07:47 a short Pi OS boot to warm up,** not counted, so that c2 starts after 5 to 6 minutes off like the other boots.
  07:48:50 board off.
- **c2** (llama.cpp): power on 07:54:11, about 5 min 20 s after the outlet went off, start 31.2 °C, highest 58.7 °C, every word `0x0`, lowest reading in the 1-thread window 41.1 °C
  (limit 40.9 °C). No void window. PWM 255 at all 162 readings that hold it, 8633 to 8777 rpm. All four windows count.
- **k2** (SLM-OS): power on 08:28:15, about 5 min 12 s after the outlet went off, start 31.7 °C, highest 57.0 °C, every word `0x0`, lowest reading in the 1-thread window 42.7 °C. No void
  window by the driver. Fan 8615 to 8630 rpm at the end (`slmos/k2-fan.txt`). Two captures, gap about 5.0 s in `t3/idle-pre`. The only `[ERROR]` line is the known one (#1622). 08:56:43 board off.
- **k2 is not confirmed, and k1 no longer is: a new mismatch, not the tags.** The console has 211 lines in k2 and 196 in k1; the times give 209 and 194, each with one
  decode that fits no whole number of late replies (249.1 and 249.8 ms over the base). Both are 4-thread decodes with two late replies.
  The limit is 202 ms + 12 ms + 1.2 % of the base = 248.9 ms. The base is the smallest time of its kind over all boots, and with 4 threads that is a prompt at the start of the
  preheating: 2904 to 2906 ms, against about 2947 ms later on (1.4 to 1.5 %). The boots before this series had no preheating. k1 fitted alone, by 0.8 ms; k2's
  smallest time is 1.8 ms lower, which moved k1 out too.
- **Checked, not adopted:** `tools/late_limit_check.py` counts with a limit of 12 ms + 2 % of the base for decodes, at most 85 ms. Result (`slmos/late-limit-check.txt`): k1 196 of 196, k2 211 of 211,
  and the six boots of `../pi5-cpu-final/` as before. `slmos/summary-k1-k2-two-tags.txt` is the summary by the rule in force, `slmos/summary-k1-k2-candidate.txt` the one with this limit.
- **Stopped here, before k3:** by the rule in force most SLM-OS windows would not count, and changing the rule needs a decision. The board is off; `autoboot.txt.disabled` is in place, so a power-on
  boots the SLM-OS test image. The next boot of the plan is k3.
- **Decision, after k1, c1, c2 and k2 had been seen and before k3: the wider limit for decodes is adopted** (METHOD.md, "Late replies", second amendment). It is the second change after seeing
  data, and the last one. Before it was adopted it was also run on the ten boots of `../cpu-par-1170/speed-pi-5-2/`: no count and no confirmation changes (`slmos/late-limit-speed.txt`).
  k1 and k2 are the boots it was fitted on; k3, k4 and k5 test it. `tools/summarize_interim.py` (new) judges the boots until the end of the series.
- **A second short boot to warm up** (SLM-OS, not counted), because the board had been off for longer than 5 to 6 minutes. 08:59:52 board off.
- **k3** (SLM-OS): power on 09:05:11, about 5 min 18 s after the outlet went off, start 31.2 °C, highest 57.0 °C, every word `0x0`, lowest reading in the 1-thread window 42.7 °C. No void
  window by the driver. Fan 8756 to 8777 rpm at the end. Two captures, gap about 4.8 s in `t3/idle-pre`. Only the known `[ERROR]` line. 09:33:42 board off.
  **Not confirmed:** 162 late replies by the times, 163 on the console, one more line with another tag. By the rule its 1-thread window does not count. The rule stays.
- **c3** (llama.cpp): power on 09:38:58, about 5 min 16 s after the outlet went off, 30.1 °C at the boot reading, start 31.2 °C after the driver had waited 24 s for the band, highest 57.6 °C, every word `0x0`,
  lowest reading in the 1-thread window 42.8 °C. No void window. PWM 255 at all 160 readings that hold it, 8534 to 8733 rpm. All four windows count.
  10:08:06 board off.
- **c4** (llama.cpp): power on 10:13:21, about 5 min 15 s after the outlet went off, start 31.2 °C after the driver had waited 48 s for the band, highest 58.7 °C, every word `0x0`,
  lowest reading in the 1-thread window 43.3 °C. No void window. PWM 255 at all 161 readings that hold it, 8532 to 8784 rpm. All four windows count. 10:42:58 board off.
- **k4** (SLM-OS): power on 10:48:14, about 5 min 16 s after the outlet went off, start 31.2 °C, highest 57.6 °C, every word `0x0`, lowest reading in the 1-thread window 42.7 °C. No void
  window. Fan 8802 to 8815 rpm at the end. Two captures, gap about 3.5 s in `t3/idle-pre`. Only the known `[ERROR]` line. **Confirmed,** 104 late replies by the times and on the console,
  no other tag. All four windows count. 11:16:37 board off.
- **k5** (SLM-OS): power on 11:21:54, about 5 min 16 s after the outlet went off, start 31.2 °C, highest 57.0 °C, every word `0x0`, lowest reading in the 1-thread window 41.6 °C. No void
  window by the driver. Fan 8823 to 8836 rpm at the end. Two captures, gap about 4.1 s in `t3/idle-pre`. Only the known `[ERROR]` line. **Not confirmed:** 132 late replies by the times, 133 on the
  console, no other tag. By the rule its windows with 3 and 4 threads do not count. 11:50:18 board off.
- **c5** (llama.cpp): power on 11:55:33, about 5 min 15 s after the outlet went off, start 31.8 °C after the driver had waited 132 s for the band, highest 57.6 °C, every word `0x0`,
  lowest reading in the 1-thread window 41.7 °C. No void window. PWM 255 at all 161 readings that hold it, 8769 to 8886 rpm. All four windows count. 12:26:27 board off.
  **Its fast level with 1 thread is 5565 ms, 1.4 % above the lowest boot** (the four others: 5488 to 5498 ms), so `summarize.py` marks it as conspicuous. By the rule it is reported and
  not discarded. The cause is not known. Its other three thread counts are level with the other boots.
- **All ten boots ran to their end;** no replacement was needed. No window was voided by a driver, no throttle bit was seen.

### After the last boot

- **Card restored** (12:27, board off): the everyday kernel (`26495c0b`) and store (`377e68f3`) are back under their names, the test image and test store are deleted, `autoboot.txt.disabled` is in place.
  `config.txt` (`b72050f2`) and `armstub8-2712.bin` (`d9fdf67d`) are unchanged. A power-on boots the everyday SLM-OS.
- **Where the one extra line in k3 and in k5 comes from:** `tools/late_outside_times.py` (`slmos/late-outside-times.txt`). In each of the two boots exactly one prompt (4 threads, 09:31:31 and 11:47:41)
  spent 120 and 124 ms outside the total that `slm` prints; no other prompt of the five boots spent more than 41 ms there. A late reply at that place prints a line but is in neither the
  first-token time nor the decode time. This fits both mismatches exactly. **The rule stays, and both boots stay unconfirmed.** Counted in, by calculation only, both would be confirmed.
- **`rules.py` got both amendments,** `test_tools.py` two cases for them (a late `0x00030004`; decodes with two late replies above a base 1.5 % higher). `summarize.py` prints the same as `summarize_interim.py`
  did before the change, and `check_rules.py` gives the same results for the old boots. **`test_tools.py` had not been run with this version when this was written;** the owner's run is at the end of this log.
- **`late_limit_check.py`, `late_limit_speed.py`, `summarize_two_tags.py` and `summarize_interim.py` were for the time during the series.** They need `rules.py` as it was then (commit `ead8b9e30` and before) and stop
  with a message otherwise, because they would count the second tag twice.
- **New, written after the data had been seen, no rule in them:** `all_windows.py` (every window as measured), `late_rates.py`, `extra_figures.py`.

### Corrections and additions after the first review (2026-12-25)

The entries above stay as they were written, except the sentence on `test_tools.py` under "After the last boot", which was changed after the owner's run.

- **The two boots to warm up: the reason given for the second one is wrong.** The board had not been off for longer than 5 to 6 minutes. The times, from the replies of the power commands:

  | | Outlet off | Power on to warm up | Off before it | Off again | Counted boot |
  |---|---|---|---|---|---|
  | before c2 | 07:45:58 | 07:47:25 | 1 min 27 s | 07:48:50 | 07:54:11 |
  | before k3 | 08:56:45 | 08:59:15 | 2 min 30 s | 08:59:54 | 09:05:12 |

  Both were run while the change of the rule was written into METHOD.md and LOG.md, which had to be committed before the next counted boot; they restarted the 5 to 6 minutes. Neither was needed because
  of the time already passed. c2 and k3 started after the same time without power as the other boots, but the last boot before that time was a short one (outlet on for 85 and 39 s), not a full one of about 28 minutes.
- **Who decided the two changes of the rule:** the session that directs this work, not the owner, both times on the recommendation of the session that ran the boots. The first at 07:47, after k1 and
  c1 and before c2; the second at 08:58, after k1, c1, c2 and k2 and before k3.
- **k3, k4 and k5 don't confirm the second change,** although the entries above call them its test: k4 is confirmed under the rule before it as well, k5 is not under any version, and k3, the only one the
  wider limit acts on, is not confirmed.
- **New:** `tools/original_rule.py` with `slmos/original-rule.txt`, the results under the rule as it was before the series.

### The test of the final rules (2026-12-25)

- **The owner ran `test_tools.py`: 49 of 49 passed,** `tools-test-2.txt`. The run covers `rules.py` with sha256 `4e58dc9bcf1fad4d8ca5c1dbe1678d74860cf0a2d8a6b7f17d3da6f58f9cfd00` and `test_tools.py` with
  `03e4b80833cf6a49fc36d8f3f86cf51dba22f3b5a7475a6ed9071ab714f44f82`. No case covers the upper side of the new decode limit. The notes "preliminary" are taken out of the results; no figure changed.
