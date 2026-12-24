# pi-5-1 on the 27 W supply: 1 to 4 threads (#1170)

**Result so far: with the 27 W supply 3 and 4 threads run without under-voltage or throttling. As measured, 4 threads are not faster than 3 (paired difference +0.06 ± 1.47 tok/s, 5 boots). Compared in the same state of the board and without the mailbox delays they are about 0.5 % faster. The heat run and the energy measurement are still to be done.**

This is a speed series of five boots, not a 10-boot reliability series.

- **b1 and b2 had only 5 s without power,** b3 to b5 over 75 s.
- **About the first 15 s of b5's console are missing,** so b5 can't be called free of `[ERROR]` lines. The consoles of a1 and b1 to b4 have none.
- **The power strip lost commands** before every boot; they are listed below.

pi-5-1, 2026-12-24, 04:49 to 05:21 UTC. Supply: 27 W, fitted by the owner, reported done 2026-12-24 04:38 UTC; its type was not read from the board. SmolLM2-135M Q4_K_M from the 160 MB store on the card, prompt p1 of D1, 256 tokens, `--ctx 4096 --sampler greedy --seed 1 --gpu cpu`, 2.4 GHz during prompts.

Image: `main` at `ae8957ea9`, `make kernel PLATFORM=RASPI5`, sha256 `05ff1d5f3477da51ece10b815a9e0d3efb72417087a023af8f5f7790be7f6816`, hashed on the card before the first boot and after the last.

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

### One slowdown of about 1 % in every boot, cause unknown

In b1 to b5 the decode gets about 1 % slower once, 77 to 142 s after the driver's first command, and stays slower to the end of the boot. The throttle word stays 0x0. a1 doesn't show it in its 16 requests. The Review-2 session noticed the pattern.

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

During the uncounted request a second telnet session timed `uptime`, and the host sent pings. The medians per boot were 27 to 387 ms with 4 threads and 22 to 153 ms with 3. The idle board also took up to 4.9 s for one answer and lost pings, so the lab network hides any effect. `cpu_supervisor` reported nothing. The closing of these sessions gave `[WARN]` lines about 1360 to 1552 bytes still on the lwIP heap; they were not looked into.

## Run A: one boot

43.94, 68.84, 86.78 and 87.44 tok/s with 1, 2, 3 and 4 threads (three requests each, as measured), 25.7 to 44.9 °C, word 0x0. No second telnet session. Not part of the run B figures.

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
- `text.json`: the reference text.

Addresses and home paths are replaced by `<lan>`, `<mac>`, `<board>` and `<path>`.

## Not tested

Heat over 10 minutes, power and energy, other models, other prompts, pi-5-2 (still on the 15 W charger).
