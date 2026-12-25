# Final Pi 5 CPU comparison, SLM-OS against llama.cpp: method (#1170)

Written on 2026-12-24 before the first counted boot. Amended the same day, still before the first counted boot,
after boot l1 had reached the temperature limit with 4 threads and the owner had decided on the
cooling; `LOG.md` lists the changes. Amended again after the llama.cpp boots and before the first counted SLM-OS boot,
for the SLM-OS driver and the late replies. Deviations are listed in `LOG.md` too, with date and reason. The base is
D1's method (`../d1-power/METHOD.md`); the points of #1840 (start temperature, heat state, late replies)
are settled here.

**Cooling of every figure here: pi-5-2, bare chip: no heatsink, no fan; 27 W supply.** An active cooler is ordered. (Fitted since; the measurements with it are in [`../pi5-cpu-cooler/`](../pi5-cpu-cooler/README.md).)

## What is compared

| | SLM-OS | llama.cpp |
|---|---|---|
| Board | pi-5-2, bare chip, 27 W supply (fitted by the owner on 2026-12-24, about 04:40 UTC) | the same board, cooling, supply and card |
| Software | the final `main`, after #1824, #1839, #1828 and #1812; commit and image hash go into `LOG.md` before its first boot | Raspberry Pi OS (Debian 13, kernel 6.12.75), llama.cpp `1579b025`, CPU only, `llama-server` |
| Clock | as shipped: raised to 2.4 GHz during prompts | as installed: `ondemand` governor, up to 2.4 GHz |

- **Same on both sides:** SmolLM2-135M-Instruct Q4_K_M (sha256 `8030f045...`), prompt `p1` (64 tokens),
  256 generated tokens, greedy, context 4096, no reuse of the prompt between requests.
- **Threads: 1 now, on both sides.** 2 threads were tried on llama.cpp and stopped after two discarded runs (below),
  so they wait for the cooler on both sides, like 3 (the SLM-OS default since #1839) and 4. All of them then run
  under it with the same start temperature rule.
- **SLM-OS gets the thread count explicitly** (`slm launch ... --threads K`), and the banner of the session must show it.
- **n = 5 cold boots per side.** One value per boot and setting. The llama.cpp boots c1 and c2 also had a
  2-thread window after the 1-thread one; c3 to c5 and all SLM-OS boots have 1 thread only.
- **The same number of tokens, not the same text:** both sides are greedy and generate 256 tokens, but the texts part after
  74 characters. On SLM-OS every request must give its own reference text (`../cpu-par-1170/speed-pi-5-2/text.json`),
  otherwise the boot stops.
- **Order in a boot with several settings, on both sides: rising.** It is fixed and not rotated: the upper bits of the
  throttle word stay set until a reboot, so a limit reached with 2 threads must not be able to reach the
  1-thread window. The 2-thread window therefore always starts on a warmer board.
- **The two sides are not interleaved.** llama.cpp runs now, SLM-OS after #1828 and #1812 are in `main`. A drift of the room,
  the board or the meter between the two halves would therefore count as a difference. The start
  temperature and the idle power of both halves are reported side by side, so that a large drift shows.

## One boot

1. **Off time:** 60 to 90 s between the confirmed power-off (outlet read as off) and the power-on. A longer
   one, for example before the first boot, is allowed and logged; the start temperature below decides.
2. **Proof of the cold boot:** the uptime must be shorter than the time since the power-on command. A lost
   command of the power strip is logged with its time.
3. **90 s after boot**, then per setting:

| Step | Length | Counted |
|---|---|---|
| model loaded with K threads, settle | 20 s | |
| idle window before | 75 s | idle power |
| start temperature (1 thread only, the first load of the boot) | up to 300 s | |
| heat: prompts with K threads until 55.0 °C | at least 60 s, up to 300 s | no |
| **window: whole prompts with K threads, back to back** | **at least 70 s** | **speed, first token, energy** |
| settle | 20 s | |
| idle window after | 75 s | idle power |

There is no pause between heat and window, apart from the readings.

**Differences between the two drivers that remain** (`tools/slmos_run.py`, `tools/pios_run.py` with `tools/board_loop.py`):

- On SLM-OS every prompt follows a `slm reset 0`, as in D1, and both go over telnet from the lab host. On llama.cpp the client
  runs on the board. The mean pause per prompt and the all-in tok/s are given for both sides; on llama.cpp the pause is 4.0 ms.
- Loading the model takes about 43 s on SLM-OS. It lies before the first idle window.
- A reading took 14 ms on Pi OS; on SLM-OS it is one `thermal` command, whose time is recorded with each reading.
- The clock read between two prompts shows 1500 MHz on SLM-OS, which raises it only during a prompt. The count of
  raises and failed raises is recorded with it.

**Readings of temperature, clock and throttle word, throughout and the same on both sides:**

- before every prompt of the heat phase, before and after the window, and before and after every idle window (the
  first of them 5 s before it starts);
- inside the counted window between two prompts, each time at least 20 s have passed since the last reading. Their
  pause and energy are in the figures for power, energy and all-in speed, but not in decode speed or first token.

Nothing talks to the board during an idle window.

## Start temperature

- **40.0 to 44.0 °C before the first load of every boot, the same band on both sides.** With the model loaded and no
  prompt, SLM-OS settled at 43.9 °C on this board (mean of the last 3 minutes, 43.3 to 44.4 °C) about 10 minutes
  after the launch (`probe/`). Pi OS idled at 41.1 to 42.2 °C in D1.
- **For most boots this is a warmed start, not the idle temperature a boot has by itself at that moment.** The probe read
  37.2 °C at the point where a counted boot checks its temperature, and Pi OS boot l1 read 36.7 °C. Both sides are brought
  into the band with short prompts.
- **Read by** `vcgencmd measure_temp` on Pi OS and `thermal` on SLM-OS; both ask the same firmware.
- **Too warm:** wait, with a reading every 10 s. **Too cold:** one short prompt at a time, then 10 s, then a
  reading. After 300 s outside the band the boot is void.
- For the second setting of a boot the temperature is only recorded. The heat phase brings both settings to the same
  side of the step.

## Heat state: every window lies after the step

SLM-OS decodes about 1 % slower once the chip is warm (#1837). On pi-5-1 the last fast request ended at 48.2 °C, the
slow state then held up to 68 °C, and decode was fast again only after cooling to about 39 °C, not yet at 41.6 °C.
Whether llama.cpp has the same step is not known, so both sides are treated alike.

- **A window counts as past the step if** a reading of at least 55.0 °C came before it in the same setting and
  all readings from there to the one after the window are at least 45.0 °C.
- **Every setting heats itself,** with its own thread count. If 1 thread does not reach 55 °C on the first boot, the
  series stops and is reported.
- **A reading under 45.0 °C after 55 °C was reached:** the window is void.
- **A step inside a window:** the median decode time of the first half of its requests and that of the second half differ
  by more than 0.5 % (SLM-OS: after taking off the late replies, below). Such a window is void.
- **A void window is repeated once, at once,** idle windows included, before the next setting. If that one is void too,
  the boot ends and is replaced. All void windows stay in the evidence.

## Throttling

A run of a setting is discarded as throttled if (a) or (b) holds, on both sides and for every thread count. Its data stays
in the evidence, and the boot ends there with a clean shutdown.

- **(a) Any bit of the throttle word is set at any reading,** the soft temperature limit (bit 19) included.
- **(b) A slowdown when hot, with or without a bit:** in the counted window at least two consecutive requests decode at
  least 1.0 % slower than the median of the window's first half, and the readings next to them (the last one before
  and the first one after) are at 75 °C or above. On SLM-OS the late replies are taken off first. The temperature
  condition keeps the 1 % step of #1837, at about 48 °C, out of this rule.
- **Rule (b) was added after the data of boot c1 had been seen,** before any other counted boot was evaluated. In c1 the
  last requests with 2 threads were up to 2.2 % slower at 77 to 80 °C, while the word stayed 0x0 and the clock read 2400 MHz
  between the prompts. The cause is unproven. Under the old rule that run would have counted, with 70.65 tok/s
  and 0.1187 J/token.
- **The 1-thread value of a boot stays valid** if the word was 0x0 up to and including the reading after its last
  idle window and (b) does not hold for it.
- **1 thread:** a discarded or missing run is replaced by another boot, at most two per side. If a third would be
  needed, the series stops and is reported.
- **2 threads:** the first discarded run of a side is replaced by one extra boot with the same sequence. That boot's
  1-thread window is kept but not counted. At the second discarded run of a side, 2 threads stop and wait for the
  cooler on both sides, and 1 thread goes on alone.

## Late replies (#1732)

A slow answer of the firmware costs an SLM-OS prompt about 101 ms.

- **Sign on SLM-OS:** the kernel's own line `[WARN] mailbox: slow reply to tag 0x00030046, N ms`, not a comparison
  with other requests. The lines have no time stamp. So the number of whole steps of about 0.1 s in a boot's request
  times must equal the number of lines in the console of that boot. Where it doesn't, or where the
  console has a gap, the figure "without delays" is not given for that boot.
- **Counted from the times** (`tools/rules.py`): 101 ms per late reply, over the smallest time of the same prompt, thread
  count and part (first token, decode) in all SLM-OS boots, with 12 ms for noise and 1.2 % for the step of #1837. In the
  window the base is the window's fastest decode, with 12 ms only, so that a slowdown is not taken for a late reply. A
  time that fits no whole number counts as not confirmed.
- **Counted on the console:** all `slow reply` lines after the shell came up. The capture must hold the shell's banner and the
  line that closes the telnet session.
- **The driver judges the rules for steps and throttling by the times alone; the console is compared after the boot.** If the
  two numbers differ, both rules are judged again on the times as measured, late replies included. That can
  discard a run but never save one, because the driver's verdict stays.
- **On llama.cpp there is no such line** and no known delay of this kind. Requests more than 50 ms above the median of
  their window are listed as conspicuous, nothing more.
- **Late requests count, on both sides.** The main figures are as measured. For SLM-OS a second figure without the
  delays is given beside them, calculated and marked so. The number of late (SLM-OS) and conspicuous (llama.cpp)
  requests is given per side.
- **Energy windows keep the delays:** they can't be cut out of a power reading.

## Figures and what they cover

| Figure | SLM-OS | llama.cpp |
|---|---|---|
| **Decode tok/s** | `decode=` of the prompt's last line: 255 steps by the time from the first token to the end, with the output to the shell | 255 by the server's `predicted_ms` (from the first token to the last), with the streaming to the client |
| **First token, own timer** | `ttft=`: tokenizing, prefill, sampling the first token | the server's `prompt_ms`: prefill and the first token; tokenizing and HTTP are not in it |
| **First token, seen by the client** | not measured (telnet over the lab network) | request sent to first text received, client on the board |
| **All-in tok/s** | tokens of the window by its length | the same |
| **J per token** | energy of the window by its generated tokens | the same |
| **J per token above idle** | (window's mean power less the mean of the two idle windows around it) times length by tokens | the same |

- `predicted_per_second` of llama.cpp divides 256 by a time that covers 255 steps; it is not used.
- The first token is compared by the two own timers. The part that `prompt_ms` leaves out favours llama.cpp;
  the client's figure shows its size.
- A window holds whole prompts, so prefill, decode and the pauses between two prompts are in the energy. The pauses are
  each side's own: shell and telnet on SLM-OS, HTTP with a client on the board on llama.cpp. The client's power is in
  the llama.cpp windows.
- One value per boot: the mean over the window's requests. Then mean, sample standard deviation and n over the boots.

## Power

- At the wall, supply losses included, from the outlet meter through labctl: `power_watch` before the first window
  of a boot, `power_samples` for the exact window.
- **Coverage below 0.9, or `readings_pending`:** first asked again after a minute. If it stays, that setting has no power or
  energy value in this boot; the run counts as missing and is replaced like a discarded one. (Coverage can only be
  checked after the boot.)
- Pi OS times come from the board's clock. Its offset to the lab host is measured by ssh round trips before
  and after each load.
- D1's power and energy figures came from the 15 W charger. They are shown beside the new ones, without a
  comparison.

## Rule for a difference

A difference between SLM-OS and llama.cpp is claimed only if **all three** hold; otherwise the report says "no
difference shown":

1. the per-boot values of the two sides don't overlap;
2. Welch's t-test gives p < 0.01;
3. the means differ by at least 3 % of the llama.cpp mean, whatever the test says. The reasons are that the
   sides are not interleaved, and that the method was not checked by comparing one image with itself (#1840).

## Not covered

3 and 4 threads (they wait for the cooler), other models and prompts, a second board, an interleaved order, an image against itself, the accuracy of the outlet meter.
