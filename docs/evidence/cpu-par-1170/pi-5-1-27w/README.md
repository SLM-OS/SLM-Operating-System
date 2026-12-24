# pi-5-1 on the 27 W supply: 1 to 4 threads (#1170)

**Result: with the 27 W supply pi-5-1 reported no under-voltage and no throttling with 3 and 4 threads, with 4 also through 10 minutes of back-to-back prompts. With SmolLM2-135M, 4 threads decode about 0.5 % faster than 3 and use about 5 % more energy per token.**

- **Speed (run B, 5 boots):** as measured there is no difference between 3 and 4 threads (paired +0.06 ± 1.47 tok/s). The 0.5 % shows only in the same state of the board and without the mailbox delays.
- **Heat (run C):** 4 threads, one slowdown of about 1 % after 31 s, then the speed stayed level. The temperature did not: it still rose slowly at the end, with 68.0 °C as the highest reading.
- **Energy (run D, 5 pairs of windows in one boot):** 0.1778 ± 0.0018 J per token with 3 threads, 0.1876 ± 0.0018 with 4. That is +5.5 % by pair, and +5.0 % when each 4-thread window is compared with the 3-thread window after it.
- **Limits of run D:** it is one boot, 3 threads always ran first in each pair, and 1 and 2 threads have one window each.

Run B is a speed series of five boots, not a 10-boot reliability series.

- **b1 and b2 had only 5 s without power,** b3 to b5 over 75 s.
- **About the first 15 s of b5's console are missing,** so b5 can't be called free of `[ERROR]` lines. The consoles of a1 and b1 to b4 have none.
- **The power strip lost commands** before every boot; they are listed below.

pi-5-1, 2026-12-24, runs A and B 04:49 to 05:21 UTC, runs C and D 07:15 to 07:54 UTC. Supply: 27 W, fitted by the owner, reported done 2026-12-24 04:38 UTC; its type was not read from the board. The room temperature and the board's cooling were not recorded. SmolLM2-135M Q4_K_M from the 160 MB store on the card, prompt p1 of D1, 256 tokens, `--ctx 4096 --sampler greedy --seed 1 --gpu cpu`, 2.4 GHz during prompts.

Image: `main` at `ae8957ea9`, `make kernel PLATFORM=RASPI5`, sha256 `05ff1d5f3477da51ece10b815a9e0d3efb72417087a023af8f5f7790be7f6816`, hashed on the card before the first boot and after the last (`card-hashes.txt`).

## What "no throttling" rests on

`thermal` was read between the requests, when the clock was back at 1.5 GHz, not during them. The statement therefore rests on two things:

- **The "since boot" bits** of the throttle word, which were 0 at every reading. On the 15 W charger they were set after the first run with 4 threads and stayed set.
- **The kernel's own check:** during a prompt it reads the word every 500 ms and prints `[WARN] cpu_boost: the firmware holds the CPU back ...` when a "now" bit is set. No such line is in any captured console. The warning has not been seen firing anywhere in this evidence, so its absence is weaker support than the "since boot" bits.

**The consoles have gaps.** b5's starts about 15 s late, before its first request. The one of runs C and D misses 07:17:10 to 07:17:14, 07:20:04 to 07:23:00, 07:25:50 to 07:28:24, 07:34:04 to 07:37:04 and 07:45:34 to 07:45:37 UTC (from the capture times); 110 of its 412 requests started in these gaps, 62 of them in run C. For those only the "since boot" bits count.

## Run B: five boots, every setting in each

Per setting and boot: one request that is not counted, then three timed ones. The table gives mean ± sd over the five boot means. Every request and the per boot figures: `tables-by-state.txt`, made by `analyse.py --fit a1 b1 b2 b3 b4 b5` (a1 only helps to find the decode times of the two states).

**The settings of this table ran partly before and partly after a slowdown of about 1 %** (next section), so its sd and the 4-minus-3 difference below it mix two states.

| Threads | Decode tok/s, as measured | Without the mailbox delays | TTFT ms, as measured | TTFT without | Delays per s | Single requests tok/s | Max °C |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 43.70 ± 0.53 | 44.14 ± 0.28 | 1442 ± 21 | 1362 ± 6 | 0.19 | 41.05-44.48 | 47.7 |
| 2 | 67.96 ± 0.96 | 68.42 ± 0.41 | 916 ± 47 | 876 ± 4 | 0.14 | 64.65-68.92 | 48.8 |
| 3 | 85.98 ± 0.40 | 85.98 ± 0.40 | 752 ± 4 | 718 ± 4 | 0.09 | 85.42-86.81 | 51.5 |
| 4 | 86.04 ± 1.10 | 86.77 ± 0.59 | 738 ± 27 | 711 ± 3 | 0.14 | 78.80-87.49 | 48.2 |

| 4 minus 3 threads | b1 | b2 | b3 | b4 | b5 | Mean ± sd |
|---|---:|---:|---:|---:|---:|---:|
| As measured | +0.41 | +0.13 | -2.41 | +0.70 | +1.46 | +0.06 ± 1.47 |
| Without the delays | +0.41 | +0.13 | +0.30 | +1.67 | +1.46 | +0.79 ± 0.72 |

- **"Without the mailbox delays" is calculated, not measured.** A slow reply (#1732) costs about 0.101 s. `analyse.py` takes off whole steps of that size, counted from the decode time of the request's own state. What is left differs from that time by up to 17 ms, except in the requests during the slowdown's onset (up to 36 ms). An earlier version counted from the fastest request of the same boot and setting; it gave the same number of delays.
- **Throttle word:** 0x0 at every reading, for "now" and "since boot". It was read after every request.
- **Text:** all 80 requests gave the reference text.
- **Earlier figures** of this board (15 W charger, image `4f933bc2`, 4 boots): 44.15 ± 0.13 with 1 thread and 67.87 ± 1.14 with 2. Two threads match. One thread is 1 % lower as measured, with more scatter. The slowdown described below is a likely part of the reason: the 1-thread requests came after it in b2 and b5, and during its onset or after it in b3 (42.99, 43.91 and 43.49 tok/s; b1 and b4, before it, 43.70 and 44.44). The rest is mailbox delays. None of the four earlier boots shows the slowdown. Before the slowdown and without the delays the new image is not slower: 5760 ms for 256 tokens against about 5790 ms.
- **Variability:** single 4-thread requests vary more (sd 2.19 tok/s) than 3-thread ones (0.41). The slowest is about three mailbox delays long. The word is polled at every setting, so this doesn't show that 4 threads cause it.

### Why the fourth thread adds so little: a sign of contention

`slm threads` in b3, over the four requests of each setting. The number of chunks is the same for every setting (8,473,980 with the caller's); the time is working time divided by chunks.

| Threads | CPU 1, µs per chunk | CPU 2 | CPU 3 |
|---:|---:|---:|---:|
| 2 | 3.78 | | |
| 3 | 4.35 | 4.33 | |
| 4 | 5.70 | 5.69 | 5.13 |

- **Every chunk takes longer with more threads.** a1 and the other four boots show the same (CPU 1: 3.75 to 3.79, 4.35 to 4.39 and 5.69 to 5.73 µs). This is a sign that the CPUs compete for something they share, for example memory. The cause was not shown.
- **Attention can't use the fourth thread with this model.** Its 9 query heads share 3 KV heads and are split into at most 3 chunks (`heads_per_chunk` in `runtime/src/inference/ops_transformer.rs`).

### One slowdown of about 1 % in every boot, cause unknown

In b1 to b5 the decode gets about 1 % slower once, 77 to 142 s after the driver's first command, and stays slower to the end of the boot. The throttle word stays 0x0. a1 doesn't show it in its 16 requests. The Review-2 session noticed the pattern. It is tracked in #1837.

| Threads | Decode of 256 tokens before, ms | After, ms | Longer by |
|---:|---:|---:|---:|
| 1 | 5760.5 | 5827.7 | 1.17 % |
| 2 | 3716.9 | 3753.8 | 0.99 % |
| 3 | 2951.4 | 2985.8 | 1.17 % |
| 4 | 2928.3 | 2970.1 | 1.43 % |

| Boot | Last request before | In between | First request after |
|---|---:|---|---:|
| b1 | 8 | 9 | 10 |
| b2 | 5 | 6 | 7 |
| b3 | 7 | 8, 9, 10 | 11 |
| b4 | 8 | none | 9 |
| b5 | 5 | none | 6 |

Decode tok/s by state, mean ± sd over single timed requests:

| Threads | State | Requests | As measured | Without the mailbox delays |
|---:|---|---:|---:|---:|
| 1 | before | 6 | 44.07 ± 0.63 | 44.45 ± 0.02 |
| 1 | after | 8 | 43.57 ± 1.02 | 43.93 ± 0.03 |
| 2 | before | 6 | 68.87 ± 0.09 | 68.87 ± 0.09 |
| 2 | after | 9 | 67.35 ± 1.51 | 68.13 ± 0.11 |
| 3 | before | 3 | 86.67 ± 0.22 | 86.67 ± 0.22 |
| 3 | after | 11 | 85.75 ± 0.13 | 85.75 ± 0.13 |
| 4 | before | 8 | 85.88 ± 3.08 | 87.26 ± 0.23 |
| 4 | after | 6 | 86.15 ± 0.13 | 86.15 ± 0.13 |

Three timed requests fall in between and are in neither state: b2 no. 6 with 3 threads, b3 no. 8 with 4 and no. 10 with 1.

4 minus 3 threads in the same boot and the same state, tok/s. b4 and b5 have no timed requests of both settings in one state.

| Boot | State | As measured | Without the mailbox delays |
|---|---|---:|---:|
| b1 | after | +0.41 | +0.41 (0.48 %) |
| b2 | after | +0.34 | +0.34 (0.39 %) |
| b3 | before | -3.58 | +0.47 (0.54 %) |
| a1 (run A) | before | +0.66 | +0.66 (0.76 %) |

b3's -3.58 comes from one request with three mailbox delays.

What other boots show:

- **It isn't tied to this board or to the worker pool.** On pi-5-2 (15 W charger, `main` at `4215b686`, before the pool) boot [b01](../speed-pi-5-2/README.md) went from 5689 ms over 5723 ms to 5752 ms, also about 1 %.
- **It comes at similar temperatures.** In that boot the SoC read 44.9 °C after the last fast request and 48.2 °C after the first slow one. pi-5-2's boot b04, at 50 °C and more, was slow from its first request. In b1 to b5 the reading was 40.5 to 47.1 °C around the change, and a1 reached 44.9 °C only after its last request. This is a correlation: temperature and time since boot rise together here, and the decode stayed slow in b3 and b5 when the reading fell to 41.6 °C.


### Response of other tasks: not answered

During the uncounted request a second telnet session timed `uptime`, and the host sent pings. The medians per boot were 27 to 387 ms with 4 threads and 22 to 153 ms with 3. The idle board also took up to 4.9 s for one answer and lost pings, so the lab network hides any effect. `cpu_supervisor` reported nothing. The closing of these sessions gave `[WARN]` lines about 1360 to 1552 bytes still on the lwIP heap. Each of them names `PBUF_POOL-1`, the known loss of one buffer per closed session (#1107, reported on a Jetson); they were not looked into further here.

## Run A: one boot

43.94, 68.84, 86.78 and 87.44 tok/s with 1, 2, 3 and 4 threads (three requests each, as measured), 25.7 to 44.9 °C, word 0x0. No second telnet session. Not part of the run B figures.

## Runs C and D: heat and energy, one boot

The same image and card. `threads_run.py` unchanged, with the steps `heat:600 idle:300 4`, five times `e3:80 e4:80`, then `e2:80 e1:80 idle:80`. All figures: `energy-tables.txt`, made by `energy.py cd1`. The throttle word was 0x0 at all 189 readings, all 412 requests gave the reference text, and the captured console has no `[ERROR]` line (with the gaps listed above; the telnet log is complete). No switch command was lost in this run.

### C: 10 minutes of 4 threads

| Requests | Decode of 256 tokens, ms, as measured | Without the mailbox delays | °C |
|---|---:|---:|---:|
| 1 to 8, before the slowdown | 2932.0 ± 3.1 | 2932.0 ± 3.1 | 44.4-48.2 |
| first 20 after it | 3016.4 ± 83.0 | 2971.0 ± 2.4 | 49.3-57.6 |
| last 20 | 2971.4 ± 0.9 | 2971.4 ± 0.9 | 64.2-68.0 |

- **One slowdown, no second one.** It came between request 8 (48.2 °C after it) and request 9 (49.3 °C), 31 s after the first request started. The 148 requests after it lie between 2963 and 2975 ms without the delays.
- **The speed levelled, the temperature did not.** Mean reading per minute, from the first: 49.0, 55.4, 60.2, 61.7, 63.8, 64.5, 65.2, 65.7, 66.3 and 66.4 °C. That is 1.2 °C more in the last minute than in the seventh. Where it would settle is not known.
- **Power rises with the temperature** at the same speed: 11.92 W in the first minute, 12.49 W in the last.
- **The slowdown went away and came back.** After 300 s idle the first request with 4 threads took 2931 ms, the next one 2974 ms (47.1 and 51.0 °C after them). This fits a dependence on temperature. The cause is still unknown.

### D: energy per token

The board was watched by `power_watch`. `power_samples` gave coverage 1.0 and no gap for every window, so none was thrown out. Power is measured at the wall, including the supply's losses. A window of about 80 s holds whole prompts, with prefill, decode, mailbox delays and the short pauses. J per token is the window's energy by the generated tokens. All windows lie after the slowdown.

| Threads | Windows | W | J per token | Above idle, J per token | Decode tok/s, as measured | Without the mailbox delays | Tokens per s of the window |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 8.81 | 0.2513 | 0.0859 | 43.65 | 43.92 | 35.07 |
| 2 | 1 | 10.47 | 0.1941 | 0.0866 | 67.96 | 68.16 | 53.97 |
| 3 | 5 | 11.84 ± 0.16 | 0.1778 ± 0.0018 | 0.0907 ± 0.0019 | 84.49 ± 0.92 | 85.66 ± 0.03 | 66.58 ± 0.67 |
| 4 | 5 | 12.62 ± 0.09 | 0.1876 ± 0.0018 | 0.1014 ± 0.0012 | 84.86 ± 1.04 | 86.12 ± 0.03 | 67.29 ± 0.74 |

"Above idle" uses the warm idle power of 5.80 W, the 80 s right after the last window. The idle power after 3 to 5 minutes of rest was 5.65 W; it gives 0.0929 and 0.1036 J for 3 and 4 threads.

| 4 minus 3 threads, by pair | 1 | 2 | 3 | 4 | 5 | Mean ± sd |
|---|---:|---:|---:|---:|---:|---:|
| J per token | +0.0096 | +0.0094 | +0.0104 | +0.0108 | +0.0087 | +0.0098 ± 0.0008 (+5.5 %) |
| Above idle | +0.0117 | +0.0112 | +0.0100 | +0.0108 | +0.0099 | +0.0107 ± 0.0008 (+11.8 %) |
| Decode tok/s, as measured | +2.19 | +1.02 | -1.37 | -0.58 | +0.59 | +0.37 ± 1.39 (+0.4 %) |
| Without the mailbox delays | +0.50 | +0.49 | +0.42 | +0.45 | +0.48 | +0.47 ± 0.03 (+0.5 %) |

- 3 threads always ran first in a pair, so a drift within a pair would count against 4. From window to window the figures of each setting rise by up to 2.7 %, less than the difference.
- **The other pairing turns the order around:** each 4-thread window against the 3-thread window after it gives +0.0086, +0.0079, +0.0106 and +0.0086 J per token, mean +0.0089 ± 0.0012 (+5.0 %). So the difference is about 5 %, whichever way the drift counts.
- 1 and 2 threads have one window each and no spread.
- Energy figures from the 15 W charger are not comparable and are not listed here.

## Boots and lost switch commands

The power strip dropped off the network again and again from 04:37 UTC. The outlet state, the power readings or the uptime show what happened each time. The times are in `off-times.txt`.

| Boot | Order of the settings | Time without power | Lost commands before it (UTC) |
|---|---|---|---|
| a1 | 1 2 3 4 | off since before the session | about 04:44 first card write refused, nothing written; 04:48:34 power-on not sent, outlet read as off at 04:49:03 |
| b1 | 1 2 3 4 | 5 s | 04:53:36 power-off not sent, uptime 5:29 afterwards |
| b2 | 2 3 4 1 | 5 s | about 04:59 power-off not sent, uptime 4:56 afterwards |
| b3 | 3 4 1 2 | over 75 s | 05:04:05 power-off not sent, repeated 05:04:38; 05:05:57 `boot_test` sent nothing, readings 0.0 W |
| b4 | 4 1 2 3 | over 75 s | 05:11:29 power-on not sent, readings 0.0 W |
| b5 | 4 3 2 1 | over 75 s | 05:15:08 power-off not sent, outlet read as on; 05:17:21 power-on carried out but not confirmed, so `boot_test` stopped and the console was captured late |

- Each time power was applied, the board reached the shell and loaded the model.
- No timed request was affected: in every boot the driver kept one telnet session open from the load to the last request.

## Files

- `threads_run.py`: the driver, as used for b3 to b5. a1 ran without the second telnet session. b2 also pinged the access point, which doesn't answer, so its response samples are few.
- `<boot>-console.txt`, `<boot>-telnet.txt`, `<boot>.json`, `<boot>-summary.txt`: raw logs and results. `b5-after.txt`: uptime and throttle word before the last power-off.
- `cd1*`: runs C and D. `cd1-power.json` holds labctl's answer for each window: the energy from all readings (about 1.7 per s) and the readings averaged over 2 to 10 s. `cd1-after.txt`: uptime and throttle word before the power-off.
- `text.json`: the reference text.
- `card-hashes.txt`: labctl's answers for the files on the card, before, between and after the runs.

Addresses and home paths are replaced by `<lan>`, `<mac>`, `<board>` and `<path>`.

## Not tested

Energy in more than one boot, heat with 3 threads, a warmer room or a case, other models, other prompts, how much 4 threads slow other tasks, pi-5-2 (still on the 15 W charger), this image on a 15 W charger.
