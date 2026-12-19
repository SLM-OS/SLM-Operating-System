# CPU decode with the NEON kernels (#1544)

SmolLM2-135M-Instruct Q4_K_M on pi-5-2, one thread, before and after the NEON
kernels of PR #1632, with the method of the
[D1 power add-on](../d1-power/METHOD.md). Measured 2026-12-19 (UTC). The results
are in [`results.md`](../../results.md#raspberry-pi-5).

| Pi 5, SmolLM2-135M | SLM-OS, this run (n=5 cold boots) | SLM-OS, D1 add-on (n=3) | SLM-OS, 2026-12-18 | llama.cpp, 1 thread (n=3) |
|---|---|---|---|---|
| Decode, tok/s | **21.34 ± 0.01** | 1.47 | 1.511 | 46.40 |
| Time to first token, 64-token prompt | 2.37 s | 40.7 s | | |
| Mean power over the window | 4.28 ± 0.01 W | 3.73 W | 3.73 W | 6.39 W |
| Energy per token | 0.2399 ± 0.0004 J | 3.120 J | | 0.1583 J |
| Energy per token, idle subtracted | 0.0490 ± 0.0003 J | 0.280 J | | 0.0825 J |
| CPU clock | 1.500 GHz | not read | 1.500 GHz | 2.400 GHz |

± is the sample standard deviation between boots. Coverage was 100 % in every
window. The gap to llama.cpp on one thread is 2.17 times, from 31.

| Jetson (jetson-nano-1), one thread, n=5, **one cold boot** | SLM-OS, this run | SLM-OS, D1 | llama.cpp, 1 thread |
|---|---|---|---|
| SmolLM2-135M, 16 tokens | 36.65 tok/s | 2.744 | 40.6 |
| SmolLM2-135M, 256 tokens (n=3) | 31.67 tok/s | | |
| Qwen2.5-1.5B, 16 tokens | 3.10 tok/s | 0.395 | 4.80 |

## Method

- **Image:** PR #1632 at `cc04d7d7`. Pi 5 sha256 `65d21fb7dc7e964a...`, Jetson
  `75b781b4eb989248...`, default flags. The D1 image carried extra flags
  (`NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON`); the 2026-12-18 figure is
  from a default build.
- **Each boot:** power off at least 20 s, power on, upload the model, launch
  with `--ctx 4096 --sampler greedy --seed 1 --gpu cpu`, 20 s, idle 75 s, the
  decode window, 20 s, idle 75 s.
- **Decode window:** D1's prompt p1 with 256 output tokens, back to back.
  Request 1 is discarded; the window runs from the start of request 2 until at
  least 70 s have passed, whole requests only (five requests, 1280 tokens). D1's
  SLM-OS window was a single request of 214 s, so prompt processing is 17 % of
  the window here and was 19 % there.
- **Power:** labctl `power_watch` at about 2.4 readings/s, integrated as in D1.
  `python3 tools/analyze.py raw` recomputes [`summary.txt`](summary.txt).
- **Output check:** the 15 texts kept in the state files (requests 1 and 2 and
  the profiling request of each boot) are identical, and the Jetson gave the same
  text. It differs from the D1 build's
  text from the fifth token, " fundamental" instead of " feature". llama.cpp
  ranks those two first and second there, 0.017 logits apart
  (`../bench-2026-12/pi5-linux/smol/server-probs.jsonl`): the new kernels round
  activations to 8 bits as llama.cpp does, and that is enough to flip a near tie.

## Recheck of the merged code

Review changed the PR after these runs: `3899b73d` corrects a declaration on one
kernel and leaves every kernel's instructions as they were. It was checked with
one cold boot per board (`final-head/`), which is not part of the n=5 above:

- **Pi 5:** 21.33 tok/s, 4.26 W, 0.2391 J per token, the same text.
- **jetson-nano-1:** SmolLM2 36.65 tok/s (n=5), Qwen2.5-1.5B 3.10 tok/s (n=2 after
  the discarded first), the same 256-token text. `slm outcheck` on Qwen2.5-1.5B:
  the GPU program and the CPU path chose the same 16 tokens.

## Deviations

- **Two boots gave no data:** the model upload stalled
  ([#1425](https://github.com/SLM-OS/SLM-Operating-System/issues/1425),
  `runs/attempt1-stall.log`, `runs/attempt2-stall.log`). Both stalled before any
  measurement. A 6 KB send buffer then worked on 5 of 5 boots.
- **Before cycle 5 the board was switched off without a clean shutdown:** a stray
  character on the serial console turned `shutdown` into an unknown command. The
  next boot was normal.
- The Jetson figures are one boot each, so they show that nothing regressed and
  roughly how much was gained. They are not quotable results.

## Where the time goes

One decode step, `slm stats 0 --profile`, ms per token at 1.5 GHz. Before: the
timing build in `profile/` (111 forward passes, positions 0-110). After: 319
passes, positions 0-318, so its attention figure covers longer contexts.

| Class | Before | After |
|---|---|---|
| MLP: 3 matmuls per layer, with SwiGLU | 351.5 | 22.7 |
| Attention projections | 127.5 | 6.1 |
| LM head | 126.7 | 4.4 |
| Attention over the KV cache | 16.7 (32.6 at position 110) | 10.0 (20.0 at position 318) |
| Norms, RoPE, adds | 3.1 | 1.4 |
| **Sum** | **625.5** | **44.5** |

Before, by weight type (175 passes): Q5_0 373.2 ms (58.1 % of the weights), Q8_0
133.8 ms (22.2 %) and Q6_K 66.0 ms (9.2 %) had no NEON kernel, 89.5 % of the
weights in all; Q4_K took 26.3 ms.

## Clock

SLM-OS runs the Pi 5 at 1.5 GHz, the firmware's setting at hand-over, and never
changes it. At the stock maximum of 2.4 GHz decode would gain **at most 1.6
times, to about 34 tok/s**; less if memory becomes the limit. This was not
tried. At equal clocks the gap to llama.cpp would then be about 1.36 times.

Two ways to get there, neither needing an overclock:

- `force_turbo=1` in `config.txt`: no code change, full clock all the time, idle
  included. Raspberry Pi documents it as possibly setting the warranty bit only
  together with `over_voltage_*`.
- `bcm_mailbox_set_clock_rate()` for the ARM clock at boot, or around inference.
  The function exists and has no caller. Lowering the clock again when idle would
  keep the idle power.

Cooling: on this board Pi OS held 2.4 GHz with one thread at 59-62 °C after
about 75 s of load, but reached 77 °C and throttled with four
(`../d1-power/raw/state-pi-linux-*.txt`). So one inference thread fits the
board's present cooling for runs of that length; longer runs and several threads
assume an active cooler. The board's cooler is not recorded. Power would rise:
llama.cpp drew 6.39 W with one thread at 2.4 GHz.

## Files

| Path | Content |
|---|---|
| `raw/windows.jsonl`, `raw/state-pi-*.txt` | Window limits with per-request times; build, clock, model output and the profile per boot |
| `raw/power/`, `raw/calls.jsonl` | Every power reading; every labctl power and console call |
| `runs/` | Script output per boot, the two stalled attempts included |
| `jetson/` | jetson-nano-1 outputs and its boot state before and after (identical) |
| `profile/` | Profile of the old kernels: output, the timing patch, the weight count by type |
| `tools/` | The scripts. `collect.py` is D1's |

Local paths in the logs were shortened; nothing else was edited.
