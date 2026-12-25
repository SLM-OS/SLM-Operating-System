# Pi 5 CPU with an active cooler, SLM-OS against llama.cpp, 1 to 4 threads: method (#1170)

**Written 2026-12-24 off the board, fan decision added 2026-12-25, before the probe boots. The values from the probe boots were added the same
day, before any counted boot,** and are in `tools/config.json`. The drivers refuse a counted boot without them. The ten counted boots ran on 2026-12-25; the rule for late replies was amended twice during
the series, after data had been seen ("Late replies"). Nothing else in the rules was changed.

This follows `../pi5-cpu-final/METHOD.md`. **Unchanged from there:** model, prompt, 256 greedy tokens, context, the reference text on
SLM-OS, what each figure covers, how power is read, the differences between the two drivers, the readings (before every heating prompt,
about every 20 s in the window, around every idle window), and the rule for a difference. This page has what is new.

| | `pi5-cpu-final` | here |
|---|---|---|
| Cooling | bare chip | active cooler, all rows; text per side in `config.json` |
| Threads | 1 | 1, 2, 3, 4 in one boot, rising; 1 is repeated so that all rows share the cooling |
| Order of the sides | one after the other | alternating boots |
| Off time | 50 to 62 s on one side, over 5 min on the other | 5 to 6 min on both |
| Start band | 40 to 44 °C | 31 to 35 °C, both sides |
| Heating | own threads to 55 °C | 60 s with 4 threads, then 60 s with the setting's own threads |
| Slowdown | against the first half of the window | against a fast level that an early slowdown can't raise |
| Late replies on the console | all lines | only tags `0x00030046` and, since k1, `0x00030004` |

## The fan comes first

**Decision (2026-12-25): full fan speed on both sides, no new SLM-OS code.** The fan matters twice: for the temperature, and for the
energy, because its power is in the reading at the wall. The Pi OS probe therefore also measures the power of each fan level.

- **SLM-OS doesn't drive the fan** (its fan driver is for the Jetson only) **and the fan then runs at full speed.** Read with `peek` on the
  everyday kernel: the control pin GPIO45 is a plain input or output that reads low, and the PWM block is off. The device tree
  gives the PWM as inverted, so a low pin means full speed. The speed register (`0x1F0009C03C`, the device tree's `rpm-offset`) read 8324. The
  same registers are read on the image of the series **after the driver has ended and before the shutdown,** never in a counted window.
- **Pi OS keeps the fan off below 50 °C by default.** `tools/fan.py full` sets it to full speed at runtime, within the 90 s before the
  first reading. It uses sysfs only; a reboot undoes it.
  - The only governor in this kernel is `step_wise`, so changing the governor was not possible. Turning the thermal zone off would also have turned off
    its critical trip.
  - **The way chosen:** the zone stays on and its critical trip stays at 110 °C. The four fan trips are lowered to 10 to 13 °C, so the
    governor asks for its highest level (PWM 250) at every working temperature. Then PWM is set to 255. The governor leaves it there, because its own
    request no longer changes. The firmware's temperature limit doesn't depend on this.
- **A Pi OS boot whose fan is not at full speed at every reading from the first idle window on is void** (`tools/check_fan.py`). The readings of
  `board_loop.py` hold the PWM value and the speed. The readings around the idle windows hold the speed only, so there the speed is checked.
- **The speeds of the two sides are compared.** A difference of more than 5 % is settled before the series goes on. In the probe boots:
  8640 to 8655 rpm on SLM-OS (4 readings after the driver) and 8486 to 8761 rpm on Pi OS (332 readings), so they agree within 2 %.

**What the fan costs,** at the wall, Pi OS idle without a server, 60 s windows, one pass (`probe/pl-levels.jsonl`, `probe/power/`):

| PWM | rpm at the end | Power | More than fan off |
|---:|---:|---:|---:|
| 0 | 0 | 2.84 W | |
| 75 | 2392 | 3.17 W | 0.33 W |
| 125 | 4992 | 3.38 W | 0.54 W |
| 175 | 7087 | 3.61 W | 0.77 W |
| 250 | 8650 | 3.81 W | 0.97 W |
| 255 (first and last window) | 8650, 8660 | 3.82 and 3.86 W | 0.97 and 1.02 W |

- **Full speed adds about 1.0 W to every figure of both sides.** A reader who wants energy without it has to take that off; the energy above
  idle doesn't contain it. The readings over ssh every 15 s raise all rows alike.
- **The stock governor would run the fan slower** (one look, `probe/pl-stock.jsonl`): off for 4 minutes of idle (still rising at
  38.9 °C), level 1 (PWM 75) from 52.7 °C and level 2 (PWM 125) from 59.8 °C with 4 threads for 2 minutes, 64.2 °C at the end and still
  rising, word 0x0. Off again within a minute after the load. The energy figures here are therefore higher than with Pi OS as it comes.

## One boot

1. **Off time: 5 to 6 minutes** between the outlet read as off and the power-on, on both sides, the first boot included. A shorter or longer
   one is not started, except after a failure, and is logged. The card is switched in this time.
2. **Cold boot shown by the uptime**, as before. 90 s after the boot the first reading.
3. **Per setting, 1, 2, 3, 4 threads:**

| Step | Length | Counted |
|---|---|---|
| start with K threads, settle | 20 s | |
| idle window before | 75 s | idle power |
| start band (first setting only) | up to 300 s | |
| preheating with 4 threads for 60 s, then back to K | about 70 s | no |
| heating with K threads | 60 s, at least 5 prompts | no; the last 5 prompts help to find the fast level |
| **window with K threads** | **at least 70 s** | **speed, first token, energy** |
| settle, idle window after | 95 s | idle power |

**The order stays rising and fixed.** The upper bits of the throttle word stay set until a reboot, so a limit reached with 4 threads
must not reach a window with fewer. If preheating is used, 4 threads run before every window. It is allowed only if the
probe held 4 threads for 10 minutes with the word at 0x0 and below 75 °C.

**n = 5 boots per side, alternating: S L L S S L L S S L.** The mean positions are then 5.4 and 5.6, and a slow drift
of the room or the meter hits both. A replacement boot goes to the end.

## Start temperature

Owner's rule: the same idle start temperature on both sides before every boot.

- **Band, 4 °C wide:** upper edge = the higher of the two sides' settled idle temperatures under the cooler, rounded up, plus 2 °C. The probe
  gives them (mean of the last 3 of 15 idle minutes). The room above the settled value is there because boot k2 stayed 2 °C above the
  probe's value and never came down into its band.
- **By this rule: 31.0 to 35.0 °C** (32.6 °C on SLM-OS, rounded up to 33, plus 2). Pi OS settles at 31.2 °C, at the lower edge, so it will often
  need a short prompt.
- **Both sides come from below.** After 5 minutes off the board is colder than its idle state. It is brought up with one short prompt at a
  time. A board above the band waits. After 300 s outside the band the boot is void.

## The step of #1837: what replaces 55 °C

- **What is recorded:** on pi-5-1 decode became 1.0 to 1.5 % slower in one step at 46 to 49 °C, stayed slow at 41.6 °C and was fast again
  at 38 to 39 °C. One boot of pi-5-2 with an older image had it too.
- **In the counted boots of `pi5-cpu-final` no step shows on pi-5-2,** on either side: from the first heating prompt at 41 to 44 °C to 66 °C
  decode stayed level within 0.25 %, late replies taken off. Whether the chip was already past the step or has none with these
  programs can't be told from them.
- **A fixed temperature is no good proof under the cooler.** One thread may never reach 55 °C. The cause of the step is not known either. If it
  sits in the memory, as #1837 guesses, a cooler on the processor also changes what the processor's temperature says about it.

**The probe, one boot per side, not counted,** with the steps in `config.json`: 15 min idle, 5 min prompts with 1 thread, 10 min with 4, 5 min
with 1, 5 min idle, 30 s with 1. It must show:

1. where each side settles when idle, and what the fan does;
2. that 4 threads stay below 75 °C with the word at 0x0 for 10 minutes;
3. whether 1 thread is slower right after 4 threads than before, by more than 0.5 %;
4. if so, whether it is still slow at the end of the 5 minutes with 1 thread, and at which temperature it is fast again.

| The probe shows | Then |
|---|---|
| no step on a side | nothing to be behind of on that side; preheating as the other side needs it |
| a step, and 1 thread stays slow after 4 threads | **preheating with 4 threads for 60 s before every window, on both sides;** `cool` = 2 °C above the highest temperature at which decode was fast again |
| a step, but 1 thread falls back to fast | the slow state can't be held: the series does not start, and the owner decides |

**What the probe boots showed (2026-12-25, `probe/`, one boot per side):**

| | SLM-OS | llama.cpp |
|---|---|---|
| settled idle temperature (mean of the last 3 of 15 min) | 32.6 °C | 31.2 °C |
| 4 threads for 10 min: highest temperature, throttle word | 62.0 °C, 0x0 | 62.6 °C, 0x0 |
| 1 thread, first prompts (readings before them) | 5581 ms (32.3 to 38.3 °C) | 5450 to 5457 ms (31.2 to 37.8 °C) |
| 1 thread from then on (readings before them) | 5640 ms without late replies: **1.1 % slower** (from 38.9 °C) | 5476 to 5484 ms: **0.6 % slower** (from 38.9 °C) |
| 1 thread for 5 min after 4 threads | slow to the end, readings 44.9 to 56.5 °C | slow to the end, readings 44.4 to 53.2 °C |
| 1 thread after 5 min idle | fast for 1 prompt (reading before it 33.9 °C), then slow | fast for 3 prompts (31.2 to 38.9 °C), then slow |

- **Both sides have the step, and the slow state holds with 1 thread.** By the table above: 60 s of preheating with 4 threads before every
  window, on both sides. With 4 threads no step shows, because they started at 42 to 44 °C.
- **`cool` = 40.9 °C:** fast decode was seen up to a reading of 38.9 °C, plus 2 °C. Where a cooling chip turns fast again was not seen: between
  44.4 °C (still slow) and the idle level nothing ran.
- **A 1-thread window may come close to `cool`.** One to two and a half minutes after a start from idle, 1 thread was at 40.0 °C or more; after 10 minutes
  with 4 threads it stayed at 45.0 °C or more. 60 s of preheating will end up between the two; that was not tried. A reading under `cool`
  makes the window void, and it is repeated once.
- **Rule (f) and the comparison of the fast levels over the boots are weaker against the step on Pi OS:** it is 0.6 % there, under the 1.0 % mark of
  `summarize.py`. The preheating has to do the work.

- **`cool`:** a reading under it between the start of the window and the one after it makes the window void.
- **Checked on the data as well:** a step in the last five heating prompts or in the window makes the window void (next section). A window that lies
  wholly on the wrong side shows in the comparison of the fast levels over the boots.

## Slowdowns

**Fast level of a setting:** the median of the three fastest decode times among the last five heating prompts and all prompts of the
window. A slowdown that starts early in the window, or with it, can't raise it, because the heating prompts are in it. On SLM-OS late
replies are taken off first.

A window does not count if, in this order:

| | Condition | Then |
|---|---|---|
| (a) | any bit of the throttle word at any reading | discarded, the boot ends |
| (b) | **two prompts in a row at least 1.0 % slower than the fast level, with the readings next to them at 75 °C or above** | throttled: discarded, the boot ends |
| (c) | the same below 75 °C | void |
| (d) | a reading below `cool` | void |
| (e) | **the window's mean more than 0.5 % slower than the fast level** | void |
| (f) | the medians of the window's halves differ by more than 0.5 % | void |

- **Void:** repeated once, at once, idle windows included. Void twice: the boot ends.
- **A boot that ends early keeps its finished windows.** It is replaced by a whole boot at the end, at most two per side; of a thread
  count that then has six values the first five count. If one thread count is discarded as throttled twice on a side, it and the higher ones
  stop on both sides and the lower ones go on.
- **On recorded data** (`tools/check_rules.py`, output in `rules-check.txt`): c1 and c2 with 2 threads are discarded under (b). All ten counted
  1-thread windows pass, their means at most 0.08 % above the fast level. Six windows cut from ten minutes with 4 threads on pi-5-1 pass
  too. Every slowdown of 1.1 % or more added from request 1, 2, 4 or 6 on is caught. The old rule caught none that began at
  request 1 or 2 in one step.

**What the rules still can't see:**

- (added after the series) **a step in the last five heating prompts after which fewer than two fast ones are left.** With two or more, a step of 1.0 % or more is
  caught by (c) and one between 0.5 and 1.0 % by (e) alone; (f) looks only inside the window;
- **a slowdown that began before the last five heating prompts,** because the fast level is slow too. `summarize.py` compares the fast levels of all
  boots of a side and thread count and marks one that is 1.0 % or more above the lowest. It is reported, not discarded: discarding by
  speed alone would favour fast boots. If all boots are slow, nothing shows it;
- **a shift of the mean of up to 0.5 %;** no calculated slowdown that passed moved the mean by more;
- **a single slow prompt,** as long as it moves the mean by less than 0.5 %;
- **on SLM-OS, while the boot runs, a slowdown the size of a late reply** (about 1.6 to 2.0 % with 1 thread, 3.0 to 3.8 % with 4). The console then
  has fewer lines than the times suggest, and the window is judged again on the times as measured.

## Late replies

**Amended on 2026-12-25 after the data of boot k1 had been seen, before c2. From here on two tags count: `0x00030046` and `0x00030004`.**

- **Why:** k1 had 196 late replies by the times and 186 lines with `0x00030046`. Ten more lines had `0x00030004`, the question for the highest allowed
  clock. The kernel asks it when a prompt raises the clock (`raise_clock()` in `kernel/sched/cpu_boost.c`), so inside the prompt, as it does with the
  throttle query (`look_for_throttling()`). 186 + 10 = 196.
- **What it changes:** k1 is confirmed, and its windows with 2 and 3 threads count. Under the rule before they didn't.
- **What it doesn't change:** the main figures still contain every late reply, and nothing published changes: none of the boots of `../pi5-cpu-final/` and
  `../cpu-par-1170/speed-pi-5-2/` has a line with `0x00030004`.
- **Only these two tags.** Lines with any other tag, `0x00038002` included, stay "other". If the counts then differ, the boot is not confirmed.
  The rule is not changed again; a new mismatch is reported as one. (Written before c2. The limit for decodes was changed once more before k3, see below; the tags weren't.)
- **How it is applied:** the drivers import `rules.py`, which was tested as it is, so it is not edited while the series runs. Until then
  `tools/summarize_two_tags.py` judges the boots. After the last boot `rules.py` gets the change, and the final figures come from it.

**Amended a second time on 2026-12-25, after the data of k1, c1, c2 and k2 had been seen, before k3. A decode belongs to k late replies if it is at most
12 ms + 2 % of the base, and never more than 85 ms, above base + k × 101 ms.** Before, it was 12 ms + 1.2 %. The limit for first tokens stays as it was.

- **Why:** the base is the smallest time of its kind over all boots. With 4 threads that is a prompt at the fast start of the preheating, 1.4 to 1.5 % below
  the level later in the boot (2904 to 2906 ms against about 2947 ms). A later decode with two late replies was then just above the limit: 249.1 ms (k2) and 249.8 ms (k1) over the
  base, with a limit of 248.9 ms. The last series had no preheating.
- **Why at most 85 ms:** from 89 ms on, a time could belong to k as well as to k + 1 late replies (101 ms - 12 ms).
- **Independent check:** the number of lines on the console, which this limit can't influence. It must equal the number from the times; otherwise the boot is not confirmed.
- **Fitted on k1 and k2, meant to be tested on k3, k4 and k5.** The limit was chosen so that k1 (196 of 196) and k2 (211 of 211) fit; that they are confirmed now
  is no evidence for it. The three later SLM-OS boots were to be. (They turned out to be no confirmation either, see "Done after the last boot".)
- **Effect on boots before this series: none.** k1 to k6 of `../pi5-cpu-final/` (`slmos/late-limit-check.txt`) and the ten boots of `../cpu-par-1170/speed-pi-5-2/`
  (`slmos/late-limit-speed.txt`) keep their counts and stay confirmed.
- **No third change.** If k3, k4 or k5 is not confirmed, it is reported as not confirmed.
- **Two tables in the results:** the counted one by this rule, and one with every completed SLM-OS window as measured, nothing dropped.
- **How it is applied:** as with the tags, in `rules.py` only after the last boot. Until then `tools/summarize_interim.py` judges the boots by both amendments.
  Only `summarize.py` and `check_rules.py` use this limit; the drivers and the main figures don't.
- **Done after the last boot (2026-12-25):** `rules.py` has both amendments, and `summarize.py` with it printed the same as `tools/summarize_interim.py` had before
  the change (`slmos/summary-interim.txt`). **The amendments have no independent confirmation:** k4 is
  confirmed (104 and 104), but under the rule before them too, so it uses neither. k3, the only later boot on which the wider limit acts, is not confirmed (162 and 163; before
  153, three misfits and 163). k5 is not confirmed under any version (132 and 133). `slmos/original-rule.txt` has the results under the rule before the series.
- **Test of the final version:** the owner ran `test_tools.py` (sha256 `03e4b808...`) with `rules.py` (`4e58dc9b...`) on 2026-12-25, 49 of 49 passed (`tools-test-2.txt`).
  No case covers the upper side of the new decode limit.

The text below was written before both amendments and describes the rule with one tag; k1 to k6 in it are the boots of `../pi5-cpu-final/`.

- **Counted on the console: only `slow reply to tag 0x00030046`,** the throttle query. The kernel sends it during prompts, and all late replies seen inside prompts so far had this tag. Lines for other tags are
  given beside it.
- **Effect on k1 to k6:** k3 agrees (15 and 15, before 15 and 16), k2 agrees too (0 and 0, before 0 and 3), the four others stay as they were. The four extra
  lines belong to `thermal` commands: exactly as many readings took over 90 ms in these two boots, and none in the others. The ten
  boots of `../cpu-par-1170/speed-pi-5-2/` still agree. The published figures don't change.
- **What can still go wrong:** `thermal` asks for the same tag. A late reply there would give one line too many, and the boot would be "not
  confirmed". Its reading would take over 90 ms, so the log would show it. A late reply to another query inside a prompt, such as
  the one that raises the clock, would give a line too few, with the same result.
- Otherwise as before: a figure "without delays" only for a confirmed boot, and late prompts count in the main figures.

## Length

Calculated from the recorded boots (one setting took 328 s, the rest of a boot about 150 s); not measured.

| | Without preheating | With |
|---|---:|---:|
| boot with 1 to 4 threads | 24 min | 29 min |
| with shutdown and off time | 30 min | 35 min |
| ten boots | 5.0 h | 5.8 h |
| two probe boots | 1.6 h | 1.6 h |
| **total, with about 15 min for the card** | **6.9 h** | **7.7 h** |

A replacement boot adds 30 to 35 minutes, a void window about 6.

**The console needs two captures per SLM-OS boot.** One labctl call is cut off after 30 minutes without an answer, and its text is lost; that
happened in the probe boot. A counted boot takes 24 to 29 minutes, and a void window would pass the limit. The change from the first to the
second capture belongs in the idle time between the 2-thread and the 3-thread window (about 190 s). A late-reply line lost in the gap would
leave the boot "not confirmed". Not tried yet.

**Changing sides costs no time.** SLM-OS's image and test store stay on `p1` for the whole series; Pi OS boots from `p2`. One rename per
change, `autoboot.txt.disabled` to `autoboot.txt` or back, took about 10 s in the last series and fits into the off time. The order above
has five changes. The price is one more write to the card, with the board off, at each.

## Not covered

Other models and prompts, a second board, an image compared with itself (#1840), the accuracy of the outlet meter, and a run without preheating beside
one with it.
