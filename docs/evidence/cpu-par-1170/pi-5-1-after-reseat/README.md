# pi-5-1 after the reseat: eight cold boots, images alternating (#1170, #1663, #1195)

**Result: 8 of 8 boots good. No silent boot, no failed load, no `[ERROR]` line, throttle word 0x0, the same text everywhere.**

Before this series the board had four bad boots in a row (two failed loads, two silent, [21:18 to 21:32 UTC](../sd-alternating/README.md)). The owner then reseated the SD card and the SDWire. It is the same card (file system UUID, hashes of both kept originals).

pi-5-1, 2026-12-23, 00:12 to 00:39 UTC, 15 W charger as far as known, 2.4 GHz during prompts. SmolLM2-135M Q4_K_M from the 160 MB store on the card, prompt p1 of D1 (64 tokens), `--ctx 4096 --sampler greedy --seed 1 --gpu cpu`. At most two threads, no power figures.

| Image | Commit | sha256 of the kernel |
|---|---|---|
| main | `4215b686` | `810dac65e2e9a47df3bb5e8ef963973e9b61da0108d4434d11f492b4fd406ff1` |
| branch | `4f933bc2` | `2de9ea7782523c4f4727451ea894eb21490dbc69005f3af93f7369141892f726` |

Before every boot the image was written to the card and hashed, with 75 s off plus the 5 s of `boot_test`. One model load per boot.

| Boot | Image | Settings, in order | Load | Slow firmware replies on the console |
|---|---|---|---|---|
| 1 | main | 1 thread; 1000 tokens | ok, 38.5 s | 4 |
| 2 | branch | 1, 2 threads | ok, 38.5 s | 9 |
| 3 | branch | 2, 1 threads; 1000 tokens with 2 | ok, 43.5 s | 13 |
| 4 | main | 1 thread | ok, 38.5 s | 7 |
| 5 | main | 1 thread | ok, 44.1 s | 8 |
| 6 | branch | 1, 2 threads; 1000 tokens with 2 | ok, 38.5 s | 4 |
| 7 | branch | 2, 1 threads | ok, 43.5 s | 5 |
| 8 | main | 1 thread | ok, 38.5 s | 6 |

Load times of 38.5 and 43.5 s also occur on [pi-5-2](../speed-pi-5-2/README.md) with both images.

## What eight good boots show

- **The branch image boots and loads the model on this board:** 4 of 4, with the same file that had failed twice and been silent once.
- **They do not show that the fault is gone.** With 0 bad boots in 8, a rate of up to 31 % per boot is still possible (95 % bound). Per image, with 0 in 4, it is up to 53 %.
- **They do not show that the reseat was the repair.** In the boots with a counted load, 6 of 24 had been bad so far (4 failed loads, 2 silent). At that rate eight good boots in a row come by chance about once in ten series. They would be very unlikely only if the state of the last six boots before the reseat (4 of 6 bad) had lasted. The board had also been off for about two and a half hours.
- **They do not show that the images are equally reliable.** First loads on pi-5-1 are now 19 good and 1 failed without the worker pool, 7 good and 3 failed with it. All failures are from before the reseat.
- **A plain power cycle was not tested.** The card went to the host and back before every boot. #1195 is about boots without that.

## Speed

Per boot and setting: one request of 256 tokens that is not counted, then three. Every request is in `tables.txt`, made by `analyse.py`. These figures are not mixed with those of pi-5-2.

| Setting | Boot means, tok/s | Mean ± SD | Without a delay in the decode | Time to first token, ms |
|---|---|---|---|---|
| main, 1 thread | 44.939 43.642 44.413 44.404 | **44.35 ± 0.53** | 44.94 (8 of 12 requests) | 1383 ± 33 |
| branch, 1 thread | 43.966 44.202 44.236 44.208 | **44.15 ± 0.13** | 44.22 (11 of 12) | 1407 ± 19 |
| branch, 2 threads | 67.581 66.377 68.744 68.778 | **67.87 ± 1.14** | 68.77 (9 of 12) | 916 ± 51 |

- **Two threads are 1.53 times as fast as main with one,** with and without the delays. pi-5-2 had 1.49 and 1.53.
- **One thread is 1.6 % slower than main here** on requests without a delay (44.19 to 44.26 against 44.93 to 44.94). In the plain means it is 0.4 %, because main happened to have more delays. On pi-5-2 the gap without delays was 0.5 %. The cause of the difference between the boards is not known.
- **The delays of 0.1 s are here too** (#1732), and not more frequent with two threads: 6 in 45 s of decode (0.13 per second), against 9 in 69 s on main (0.13) and 1 in 70 s with one thread (0.01). The delays counted from the request times equal the console's lines on five boots. On boots 1, 3 and 6 the console has 4, 4 and 2 more; these had a 1000-token prompt, which is not in the count. The two with two threads differ by 0.20 s, which fits the difference of two delays.
- One of the slow replies on boot 5 was to tag 0x00030004, not to the throttle word (0x00030046).

## Two threads for 18 seconds

| Boot | Threads | Tokens | Time | tok/s | Text |
|---|---|---|---|---|---|
| 1, main | 1 | 1000 | 27.3 s | 38.44 | reference; starts with the 256-token text |
| 3, branch | 2 | 1000 | 18.2 s | 57.70 | same |
| 6, branch | 2 | 1000 | 18.0 s | 58.37 | same |

The run on boot 1 was added to the plan, to have a text to compare with.

- **"idle counter frozen", "queue drained", "software wedge" (#1686): none** in the eight consoles, recorded from power-on to the last prompt. `tasks` after the prompts lists the worker, `net_pump` and both shells; no task was lost.
- **That is what the code leads to expect, so it does not test #1686.** The supervisor acts on a CPU whose idle counter stands still for 6 s, and warns after 3 s. The pool runs one step per token (1063 steps for 64 + 1000 tokens) and its worker sleeps after each step, about every 17 ms; it was woken 1093 and 1090 times. CPU 1 is idle in between and its counter goes on, however long the prompt is. The worker also watches that counter and takes a forced nap when it stands still for too long (`PAR_NAP_MS`); there were 0 naps.
- **Not covered:** another task that keeps CPU 1 busy during a prompt, a single step that lasts seconds, and three or four threads. The image does not have the fix of #1728.

These boots are not the 10-boot series; that needs the final image.

## Files

`cN-*-console.txt`: serial console from power-on. `-telnet.txt`, `.json`: record of the driver `speed_run.py`. `off-times.txt`: off time and start of each boot. `text.json`: the reference texts. Network addresses, MAC addresses and home paths are replaced in these copies.
