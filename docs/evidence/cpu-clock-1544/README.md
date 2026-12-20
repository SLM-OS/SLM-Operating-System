# Pi 5 at 2.4 GHz during inference (#1544)

SmolLM2-135M-Instruct Q4_K_M on pi-5-2, one thread, with PR #1637 (`b57b79a5`):
the clock goes to 2400 MHz while a prompt runs and back to 1500 MHz after it
([how it works](../../pi5-baremetal-status.md#cpu-clock)). Measured 2026-12-20
(UTC) with the method, model, prompt and settings of
[`neon-decode-1544`](../neon-decode-1544/README.md), which follow the
[D1 power add-on](../d1-power/METHOD.md).

## Decode against llama.cpp at the same clock

| | SLM-OS, 2.4 GHz (n=5 cold boots) | SLM-OS, 1.5 GHz (n=5) | llama.cpp, 2.4 GHz, 1 thread (n=3) |
|---|---|---|---|
| Decode, tok/s | **33.70 ± 0.004** | 21.34 ± 0.01 | 46.40 |
| Time to first token, 64-token prompt | 1.5-1.6 s | 2.37 s | |
| Mean power over the window | 6.17 ± 0.02 W | 4.28 ± 0.01 W | 6.39 ± 0.04 W |
| Energy per token | 0.2215 ± 0.0003 J | 0.2399 ± 0.0004 J | 0.1583 ± 0.0009 J |
| Energy per token, idle subtracted | 0.0991 ± 0.0002 J | 0.0490 ± 0.0003 J | 0.0825 ± 0.0007 J |

± is the sample standard deviation between boots. Coverage was 100 % in every
window.

- **llama.cpp is 1.38 times faster at the same clock.** That is against
  llama-server on the same prompt and length; against D1's llama-bench figure
  (52.7 tok/s, 128 tokens) it is 1.56 times. At 1.5 GHz the gap was 2.17 times.
- **SLM-OS uses 1.40 times llama.cpp's energy per token**, or 1.20 times with
  idle power subtracted.
- **The clock gives 1.58 times the speed for 1.60 times the clock**, so memory
  barely limits one thread. The whole board uses 8 % less energy per token, as it
  finishes sooner; with idle subtracted it uses twice as much.
- **The llama.cpp column is D1's, from 2026-12-15**, not a new run: same board,
  outlet, model and prompt. Its clock read 2400 MHz right after each one-thread
  load (`../d1-power/raw/state-pi-linux-*.txt`). In two of the three cycles the
  throttle word already showed an earlier throttling, from the four-thread run
  before it; in the third it was 0x0, and the decode time per request was the same.
- **The output is the same at both clocks:** the text in the state file of each
  boot is identical to the one at 1.5 GHz.

## Ten minutes of decoding

One cold boot, 68 prompts back to back (17,408 tokens, 627 s), with temperature,
clock and the firmware's throttle word read every 3 s.

- **No throttling.** The throttle word was 0x0 in every reading, now and since
  boot. The clock measured 2400 MHz in all 210 readings.
- **Temperature:** 46.0 °C at the start, peak 71.9 °C, mean 70.6 °C in the last
  minute and still rising by 0.2 to 0.4 °C per minute. So the final temperature
  of a longer run is not known. Three minutes after the end it was 51 °C.
- **Speed:** 33.6 tok/s at the end. About 10 of the 68 requests ran slower, the
  lowest at 30.7. The cause is not established; another build ran on the host at
  the time, and the board also answered a console command every 3 s.
- **Power:** 6.27 W on average over the run, with a few idle seconds at its
  edges; coverage 100 %.
- The room temperature and the board's cooler are not recorded.

An earlier build (`3cbc2e3f`) ran the same test without throttling, with a peak
of 74.1 °C (`earlier-builds/sustained-3cbc2e3f/`).

## Idle power before and after

| | Before a decode | After it | Difference |
|---|---|---|---|
| 2.4 GHz, 20 s after (n=5) | 3.392 W | 3.432 W | +40.5 ± 4.0 mW |
| 2.4 GHz, about 4 min after (n=5) | 3.392 W | 3.414 W | +22.7 ± 9.5 mW |
| 1.5 GHz, 20 s after (n=5, `neon-decode-1544`) | | | +22.5 ± 2.6 mW |
| 2.4 GHz, about 7 to 13 min after (one boot) | 3.403 W | 3.417 W | **+13.2 mW** |
| 1.5 GHz, about 7 to 13 min after (one boot, main `f69b4437`) | 3.399 W | 3.414 W | **+14.5 mW** |

- **In the first minutes idle is higher after a 2.4 GHz decode**, by about 18 mW
  more than after one at 1.5 GHz (first and third row), while the board cools. The
  chip read 52 °C after 20 s and 46 to 48 °C from two minutes on, as before the
  decode.
- **After 7 to 13 minutes there is no difference between the clocks:** idle is 13
  to 15 mW (0.4 %) above its level before the decode at either one.
- **That rise is not shown to come from the decode either.** In the six windows
  before it, idle was already rising by 0.8 mW per minute on both boots. If that
  had gone on, it alone would give about 12 mW. In the late windows idle was
  level again.
- The two long boots are n=1 each and differ in their build. The first three rows
  compare one 75 s window on each side, the last two the mean of six windows
  before with the mean of five after.

## Every way a prompt can end

| Case | Clock before | Clock after | File |
|---|---|---|---|
| Normal end | 2400 MHz | 1500 MHz after every prompt checked | `raw/` |
| `slm stop` | 2400 MHz | 1500 MHz at the first reading, 1 s later | `exits/stop-and-disconnect.txt` |
| Connection closed | 2400 MHz | 1500 MHz at the first reading, 1 s later | same |
| Task killed | 2400 MHz | 1500 MHz at the first reading, 0.06 s later | `exits/kill.txt` |
| Error | **not raised** | 1500 MHz | `exits/error.txt` |
| `reboot force` (build `d28e7cd0`) | 2400 MHz | 1500 MHz on the next boot | `exits/reboot-d28e7cd0.txt` |

- **The error case is weak on the board:** the prompt failed before the clock was
  raised. That a raised clock comes back after an error is shown by the tests in
  QEMU (`test_boost_ends_when_the_prompt_fails`), not here.
- **A kernel panic or a fault on CPU 0 leaves the clock raised** until the board
  is reset. Not tested on the board.
- **The next prompt after the kill was refused as busy**, a separate bug that a
  killed prompt leaves behind
  ([#1636](https://github.com/SLM-OS/SLM-Operating-System/issues/1636)).

## Cold boots

`b57b79a5` reached the prompt on 10 of 10 cold boots. Each printed one `[ERROR]`
line, the known pcie1 link timeout
([#1622](https://github.com/SLM-OS/SLM-Operating-System/issues/1622)). One of
them also printed a `[WARN]` about a 103 ms reply from the firmware mailbox, from
code that main already had.

## Files

| Path | Content |
|---|---|
| `summary.txt` | Every figure above that comes from a script, with the command |
| `raw/n5/` | The five cold boots: window limits, state per boot, every power reading |
| `raw/idle-2400/`, `raw/idle-1500/` | The two long idle boots |
| `raw/sustained/` | The ten-minute run: requests, console readings, power |
| `raw/calls.jsonl` | labctl power and console calls of the task with their replies, both boards, all boots |
| `exits/` | Console text for the table above |
| `bench-context/` | `bench context` before and after on both boards |
| `earlier-builds/` | Runs of two earlier builds of the PR (`3cbc2e3f`, `d28e7cd0`); they back no figure in the first table |
| `runs/` | Script output per boot |
| `tools/` | The scripts. `pi_decode.py` uses `../d1-power/tools/` |

Local paths in the logs were shortened; nothing else was edited.
