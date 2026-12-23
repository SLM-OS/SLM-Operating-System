# The worker pool with the clock governor and the supervisor fix (#1170, #39, #1686)

Commit `de1088ac9c70ab2e64d17376af1d33c4d39645f0`, 2026-12-23 (UTC): the branch of #1681 merged locally with `main` as it was going to be, that is with #1728, #1714 and four smaller PRs. Outside `docs/` its tree is identical to `39510825`, the branch after the real merge.

**Result**

- **Pi 5 (pi-5-1): 10 of 10 cold boots good,** and one more boot with a model: same speed as before on requests without a mailbox delay, same text, stop and kill followed by a right answer.
- **Jetson (jetson-nano-2), one cold boot:** the clocks are up for the whole prompt and fall again within 2.33 s after it. The CPU figures are within 0.2 % of the earlier ones. **The GPU program is 16.8 % faster than in the earlier check;** see below.
- **Tests:** all passed; ARM64 `make test` needed a second run with a longer limit. Table at the end.

| Image | sha256 |
|---|---|
| Pi 5, default build | `94165df651dce2deec985a5fbe577f91d600bc176e96e129b789cffb07db9341` |
| Jetson, default build | `57b756dc84913131750165355ee56166d105a1389efa1e7ec817ddd94f2558fb` |

## pi-5-1: ten cold boots

Supply: **generic 5 V / 3 A USB-C charger (15 W); official 27 W supply not yet installed.** Board pi-5-1, 2026-12-23, 02:36 to 02:59 UTC, image `94165df6...`, written to the card once and hashed before the first boot and after the last; the card stayed in the board. `boot_test`, one run per call, pattern `slmos>`. Before boots 2 to 10 the board was off for 75 s plus the 5 s of `boot_test`. After every prompt the shell was asked for uptime, throttle word and temperature.

| Boot | Prompt after | `[ERROR]` lines | Uptime when asked | Throttle word | SoC |
|---|---|---|---|---|---|
| 1 | 18.7 s | 0 | 0:28 | 0x0 | 27.3 °C |
| 2 | 13.5 s | 0 | 0:23 | 0x0 | 27.9 °C |
| 3 | 13.8 s | 0 | 0:23 | 0x0 | 30.1 °C |
| 4 | 13.6 s | 0 | 0:23 | 0x0 | 30.1 °C |
| 5 | 13.5 s | 0 | 0:22 | 0x0 | 31.2 °C |
| 6 | 13.4 s | 0 | 0:23 | 0x0 | 30.1 °C |
| *no boot* | *the plug did not answer, the switch command was not sent; `boot_test` said 0/1* | | *2:17, still boot 6* | *0x0* | *33.4 °C* |
| 7 | 13.3 s | 0 | 0:22 | 0x0 | 32.3 °C |
| 8 | 13.5 s | 0 | 0:29 | 0x0 | 33.9 °C |
| 9 | 13.6 s | 0 | 0:23 | 0x0 | 31.7 °C |
| 10 | 13.3 s | 0 | 0:23 | 0x0 | 32.3 °C |

- **The line between 6 and 7 is neither a good nor a failed boot:** power was never cut. labctl's errors and both uptimes are in `plug-timeout.txt`.
- **Supervisor:** only its start line on every boot; no "idle counter frozen", "queue drained" or restart. All four CPUs were online each time.
- **Limits of the record:** a console file ends at the prompt. The console was then recorded for another 15 s with a short gap for reconnecting; it printed nothing, except for a single `\` on boot 8 (origin not known). These boots loaded no model.
- **0 bad boots in 10** still allows a rate of up to 26 % per boot (95 % bound). The four bad boots of 2026-12-22 on this board ([sd-alternating](../sd-alternating/README.md)) are not explained by this series.

## pi-5-1: one boot with a model

An eleventh boot, 03:00 UTC, not part of the series; same supply, image and card. SmolLM2-135M Q4_K_M from the card, prompt p1 of D1, 256 tokens, `--ctx 4096 --sampler greedy --seed 1 --gpu cpu`. Per setting one request is not counted, three are. Compared with the four boots per setting [after the reseat](../pi-5-1-after-reseat/README.md) (`4f933bc2`).

| Setting | Requests, tok/s | Mean | Mean before | Without a delay | Without a delay before |
|---|---|---|---|---|---|
| 1 thread | 42.873 43.614 44.395 | 43.63 | 44.15 ± 0.13 | 44.40 (1 of 3) | 44.22 |
| 2 threads | 69.336 69.340 65.661 | 68.11 | 67.87 ± 1.14 | 69.34 (2 of 3) | 68.77 |
| default (2 threads) | 65.671 63.975 65.674 | 65.11 | | 69.32 (the request not counted) | |
| 2 threads, 1000 tokens | 58.15 in 18.1 s | | 57.70 and 58.37 | | |

- **The default is two threads,** as the launch line says. Its three requests are slower only by the known delays of about 0.1 s in the firmware mailbox (#1732): they have 2, 3 and 2 of them.
- **More of those delays than before:** 3 in 17.6 s of counted decode with one thread (before: 1 in 70 s), 9 in 23.1 s with two (before: 6 in 45 s). This is one boot, and the governor reads the throttle word at the same interval in both images (500 ms). Whether the merged code has a part in it is not known.
- **Text:** the reference text in every request, the 1000-token text too.
- **Stop and kill** in prefill and in decode, with the default two threads: the next prompt gave the right text four times out of four. No loop was redone, no pool reclaimed.
- **Load** 44.1 s (before: 38.5 to 44.1 s). **Throttle word** 0x0 at every reading, 30.6 to 48.2 °C. No `[ERROR]` line, no supervisor message in the console from power-on to the end.
- Not tested: three and four threads, power, long heat. They wait for the 27 W supply.

## jetson-nano-2: one cold boot

Orin Nano Super, nvpmodel 25W, session slot, off for more than 45 s before it. Qwen2.5-1.5B-Instruct Q4_K_M from `/boot/models`, prompt `scripts/bench/prompts/p1.txt`, greedy, `--ctx 4096`. The serial console was recorded in one piece from power-on to the last prompt (`console.txt`, no `[ERROR]` line). Before and after: `--check` identical.

### Clocks in the default mode, 4 threads

`clocks` from a second session about every 0.6 s, during a prompt of 128 tokens that took 19.13 s.

| When | CPU asks / measured | EMC | GPU | What `clocks` says |
|---|---|---|---|---|
| before | 729 / 729 MHz | 204 MHz | 306 MHz | lowered; no inference, no load, no busy CPU |
| 0.00 s | 1728 / CPU 0 still 729, CPU 1 1689, others 1727-1728 | 3199 | 1020 | the reading fell into the raise |
| 0.57 to 19.02 s, 32 readings | 1728 / 1727-1728, all six | 3199 | 1020 | 1 inference running; from 1.15 s also busy CPU 0 1 2 3 |
| 0.47 and 0.78 s after the end | 1728 / 1727-1728 | 3199 | 1020 | busy CPU 0 1 2 3 |
| 1.09 and 1.40 s after | 1728 / 1727-1728 | 3199 | 306 | hold after an inference or a busy CPU |
| 1.71 s after | 729 / 729 | 665 | 306 | lowered; no busy CPU |
| 2.33 s after | 729 / 729 | 204 | 306 | lowered |

- **The parked workers do not keep the clocks up.** After the prompt `slm threads` says 3 alive, 3 asleep, and the load of their CPUs reads 0 to 2 %. The hold after a busy CPU stayed at 1000 ms.
- **Speed in this mode:** 9.975 tok/s with the polling, 10.045 without it, same text.
- **After `clocks auto` at the end** (from `clocks fixed`): down 2.2 s after the command.

### `clocks fixed`, 64 tokens, n = 3

Clocks in a reading during each setting: CPU asked 1728, measured 1726 to 1728 MHz, EMC 3199, GPU 1020.

| Setting | tok/s | [Earlier check](../jetson/README.md), `dddced48` | Difference | Time to first token (earlier) |
|---|---|---|---|---|
| 1 thread | 3.353 3.353 3.354 | 3.348 | +0.2 % | 18979 ms (19013) |
| 4 threads | 10.066 10.066 10.066 | 10.057 | +0.1 % | 6338 ms (6344) |
| 6 threads | 14.822 14.821 14.822 | 14.808 | +0.1 % | 4295 ms (4301) |
| GPU program | 62.875 62.863 62.877 | 53.839 | **+16.8 %** | 68 ms (77) |

- **Text:** the text of the earlier check in all 16 requests. `slm outcheck` passes (16 of 16 tokens, 15291 us per token).
- **The GPU difference is above the 3 % limit set for this check.** The clocks during a request were CPU 1728, EMC 3199, GPU 1020 MHz; the earlier check also read EMC 3199 and GPU 1020 MHz. `dddced48` does not have #1710, #1711 and #1712, which change GPU programs and are in this image. The two were not separated here, so the cause is not shown.
- **Stop and kill** at 4 threads, in prefill and in decode: the right text afterwards, four of four.
- **Highest temperature** 57.0 °C (any sensor).
- One boot, so these are check figures and no benchmark.

## Tests on the same commit

2026-12-23, UTC, one host shared with other test runs (at most two QEMU at a time); load is the one-minute value at the start and the end.

| Test | Result | From, to | Load |
|---|---|---|---|
| `make test`, ARM64, first run | **not a pass:** stopped at the 240 s limit, 2991 tests passed, none failed | 02:07, 02:24 | 19.5, 12.2 |
| `make test TEST_TIMEOUT=600`, ARM64, repeat | pass, 3773 passed, 0 failed; the QEMU part took about 286 s | 03:07, 03:22 | 11.7, 8.7 |
| `make test PLATFORM=X86_64` | pass, 2201 passed, 0 failed | 02:24, 02:44 | 12.2, 14.1 |
| `make test-sched-wake`, ARM64 (forced, icount) | pass, 6 tests 5 times and 2 once | 03:22, 03:40 | 8.7, 5.8 |
| `make test-sched-wake PLATFORM=X86_64` (forced, apstart) | pass, 3 tests 5 times and 2 once | 03:40, 03:45 | 5.8, 9.2 |
| `test_workers_on_cpus_that_stop`, ARM64 | pass | 02:44, 02:55 | 14.1, 10.7 |
| the same, x86-64 | pass | 02:55, 03:00 | 10.7, 9.0 |
| `test_threaded_prompt_killed`, ARM64, 20 times | 20 of 20 | 03:00, 03:07 | 9.0, 11.7 |
| `make check-braces` | 0 violations; two host-tool files not checked (`test_mrq_late_reply.c`, `test_cpu_boost_tegra.c`) | 02:04, 02:13 | 16.6, 27.6 |
| Pi 5 and Jetson builds | built | | |

The limit was raised for the repeat only; it is a guard against hangs and stays 240 s in the Makefile. The first run ended after `test_busy_cpu_raises_cpu_and_emc`, while tests were still passing; the repeat went on from there with `test_busy_two_thresholds`. With about 286 s on this loaded host the suite can't finish within 240 s; the CI job, on a machine of its own, took 183 s for the same code.

## Files

`jetson/`: `console.txt`, `telnet.txt` (every command and answer), `summary.txt`, `result.json`, driver `stack_par.py`, `check-before.txt`, `check-after.txt`. `pi-5-1/`: `bNN-console.txt`, `bNN-shell.txt`, `off-times.txt`, `plug-timeout.txt`, `functional-*`, driver `functional_run.py`. Network addresses, MAC addresses and home paths are replaced in these copies.
