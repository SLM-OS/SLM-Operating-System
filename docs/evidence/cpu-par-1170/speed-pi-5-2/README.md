# One and two threads on pi-5-2, five cold boots per image (#1170)

pi-5-2, 2026-12-22, 21:47-22:23 UTC, generic 15 W charger, 2.4 GHz during prompts. SmolLM2-135M Q4_K_M from a 160 MB test store on the card (sha256 `aa0af4769bbe07f0...`, the same image as first used on pi-5-1), prompt p1 of D1 (64 tokens), 256 tokens, `--ctx 4096 --sampler greedy --seed 1 --gpu cpu`. These figures are not mixed with those of pi-5-1. No power, no 3 or 4 threads.

| Image | Commit | sha256 of the kernel |
|---|---|---|
| main | `4215b686` | `810dac65e2e9a47df3bb5e8ef963973e9b61da0108d4434d11f492b4fd406ff1` |
| branch | `4f933bc2` | `2de9ea7782523c4f4727451ea894eb21490dbc69005f3af93f7369141892f726` |

Order: main, branch, branch, main, main, branch, branch, main, main, branch. Before every boot the image was written and hashed, with 75 s off plus the 5 s of `boot_test`. Per boot and setting: one request that is not counted, then 5 (one thread) or 8 (two threads). Every request is in `tables.txt`, made by `analyse.py`.

## Result

Decode, tok/s: mean of the counted requests of each boot, then mean ± SD of the five boots.

| Setting | Boot means | Mean ± SD | Time to first token, ms |
|---|---|---|---|
| main, 1 thread | 44.748 43.908 44.198 44.198 44.185 | **44.25 ± 0.31** | 1397 ± 15 |
| branch, 1 thread | 43.997 44.110 43.845 43.532 44.287 | **43.95 ± 0.29** | 1430 ± 16 |
| branch, 2 threads | 64.529 65.003 65.600 67.348 68.262 | **66.15 ± 1.59** | 939 ± 8 |

- **Two threads are 1.49 times as fast as main with one** (means of all requests). Without the delays described below it is 68.23 against 44.50, 1.53 times.
- **One thread against main: 0.7 % slower (0.29 tok/s), about the size of the spread between boots.** On requests without a delay it is steadier: 44.27 to 44.32 on the five branch boots against 44.50 to 44.51 on four main boots, 0.5 % slower. The first main boot was faster in its first three prompts (45.0), with the chip below 45 °C.
- **Direct calls of the kernels:** on pi-5-1 the branch without them was 2.4 to 2.6 % slower than its main on one boot. The gap here is smaller, but board and main differ too, so the change can't be credited to them.
- **Same text** in all 106 requests, at one and two threads and on both images, and the same as on pi-5-1.
- **Default:** the request without `--threads` on boot 2 ran with 2.
- **Throttle word** 0x0 in every reading; 28.4 to 70.2 °C.

## The levels of two threads are delays of 0.1 s

Two threads do not have two levels here but five: about 68.25, 66.4, 64.65, 63.0 and 61.45 tok/s. In time for 256 tokens they are 0.10 s apart. The level changes from request to request within a boot.

- **The steps occur in every setting, but were more frequent with two threads on three of the five branch boots.** Over all five boots that is about four times as often as with one thread. The cause of the difference is not known. Delays in the decode of the timed requests:

  | Setting | Delays | Decode time, s | Per second |
  |---|---|---|---|
  | main, 1 thread | 10 | 145 | 0.069 |
  | branch, 1 thread | 11 | 146 | 0.076 |
  | branch, 2 threads | 48 | 155 | 0.310 |

  | Branch boot | 2 | 3 | 6 | 7 | 10 |
  |---|---|---|---|---|---|
  | 1 thread (5 requests) | 2 | 1 | 3 | 5 | 0 |
  | 2 threads (8 requests) | 17 | 15 | 12 | 4 | 0 |

  So the delays cost two threads more than one: 1.49 times main is the figure as measured, 1.53 times the one without decode delays.
- **No link with the order** of the two settings is visible: the three boots with many delays had one thread first twice and two threads first once.
- **They match slow firmware replies.** The console has a line `mailbox: slow reply to tag 0x00030046, 101 ms` (the throttle word) for each. The delays counted from the request times, in the decode and before the first token, are 3, 32, 28, 6, 6, 29, 21, 7, 4 and 6 for the ten boots. The console has exactly those numbers of lines. (The fastest usual time of each setting is the base; the first main boot has its own for its first four prompts, `analyse.py`.) The lines have no time stamp, so they are matched per boot, not per request.
- **The code explains the loss.** The clock governor asks for the throttle word every 500 ms while the clock is raised (`look_for_throttling`, `kernel/sched/cpu_boost.c`). It has priority HIGH on CPU 0 and waits for the reply in a busy loop (`mbox_send_and_wait`, `kernel/drivers/bcm_mailbox.c`). The shell task that runs the prompt is on CPU 0 too and stands still meanwhile. This code is the same on main.
- **Not known:** why the firmware sometimes takes 100 ms, and why that happened more often with two threads on three boots. Tracked in [#1732](https://github.com/SLM-OS/SLM-Operating-System/issues/1732).
- The two levels of pi-5-1 (65.6 and 69.2 tok/s) are 0.20 s apart, which fits two such delays. Its console was not recorded during those prompts, so this is not shown.

## Loads and console

| Image | Boots | Model loaded | Failed | Silent |
|---|---|---|---|---|
| main | 5 | 5 (38.5 to 43.5 s) | 0 | 0 |
| branch | 5 | 5 (38.5 to 43.5 s) | 0 | 0 |

- `[ERROR]` lines: only the known `pcie1: link training timeout` (#1622), once per boot.
- "idle counter frozen", "queue drained", "software wedge" (#1686): **none** in the ten consoles, recorded from power-on to the last prompt. The branch boots ran 46 prompts with two threads. The longest took about 5.2 s, shorter than the 6 s after which the supervisor takes a busy CPU for dead, so a longer prompt is not covered by this. Two prompts of 18 s followed on [pi-5-1](../pi-5-1-after-reseat/README.md), with no message either; that page also says why none was to be expected. `slm threads` counted no forced nap and no redone loop.
- These boots are not the 10-boot series; that needs the final image.

## Files

`bNN-*-console.txt`: serial console from power-on. `-telnet.txt`, `.json`: record of the driver `speed_run.py`. `off-times.txt`: off time and start of each boot, in order. `text.json`: the text. Network addresses, MAC addresses and home paths are replaced in these copies.
