# SLM-OS against llama.cpp on the Pi 5 CPU, 27 W supply (#1170)

**Result with one thread: SLM-OS decodes SmolLM2-135M 3.4 % slower than llama.cpp, uses 12.7 % more energy per token and takes 1.67 times as long to the first token.** Two, three and four threads were measured later, on 2026-12-25 under an active cooler, together with one thread again: [`../pi5-cpu-cooler/`](../pi5-cpu-cooler/README.md).

**Cooling and supply of every figure here: pi-5-2, bare chip, no heatsink, no fan; 27 W supply.**

SLM-OS `main` at `4e526d56c` (image sha256 `0ae3e0df...`) against llama.cpp `1579b0254` (`llama-server`, CPU only) on Raspberry Pi OS. SmolLM2-135M-Instruct Q4_K_M, a 64-token prompt, 256 generated tokens, greedy, up to 2.4 GHz on both sides. 2026-12-24 (UTC). Five cold boots per side, mean ± sd over the boots. The throttle word was 0x0 at every reading of these ten boots.

| One thread | llama.cpp | SLM-OS | SLM-OS / llama.cpp | Welch p | Difference shown |
|---|---:|---:|---:|---:|---|
| Decode, tok/s | 46.45 ± 0.10 | 44.87 ± 0.44 | 0.966 | 0.001 | yes |
| First token, each side's own timer, ms | 847.4 ± 1.6 | 1413.2 ± 6.8 | 1.668 | < 0.001 | yes |
| Energy per token at the wall, J | 0.1422 ± 0.0007 | 0.1603 ± 0.0014 | 1.127 | < 0.001 | yes |
| Energy per token above idle, J | 0.0747 ± 0.0006 | 0.0777 ± 0.0010 | 1.041 | < 0.001 | yes |
| Whole requests with pauses, tok/s | 40.37 ± 0.08 | 35.73 ± 0.26 | 0.885 | < 0.001 | yes |
| Power under load, W | 5.742 ± 0.026 | 5.726 ± 0.014 | 0.997 | 0.28 | no |
| Power idle, model loaded, W | 2.727 ± 0.003 | 2.950 ± 0.018 | 1.082 | < 0.001 | yes |
| Start temperature, °C | 41.1 to 43.3 | 41.1 to 42.2 | | | |
| Highest temperature, °C | 65.3 to 66.4 | 63.6 to 65.3 | | | |

| More threads, on the bare chip | llama.cpp | SLM-OS |
|---|---|---|
| 2 | two runs, both discarded | not run |
| 3, the SLM-OS default | not run | not run |
| 4 | one attempt reached the temperature limit before its counted window | not run |

"Difference shown" follows the rule in [`METHOD.md`](METHOD.md): the values of the boots don't overlap, p < 0.01, and the means differ by at least 3 %.

## How far this goes

- **The decode difference is close to the 3 % limit.** Slow replies of the firmware (#1732) cost SLM-OS about 0.1 s each and count in the figures above. Without them, calculated on the four boots where the console confirms their number, SLM-OS decodes at 45.18 ± 0.01 tok/s. That is 2.7 % behind llama.cpp, and by the rule no difference shown.
- **The first-token timers cover different work.** SLM-OS includes tokenizing; llama.cpp's server leaves it out, and HTTP too. Its client on the board saw 848.7 ± 1.6 ms, 1.3 ms more. Without the slow replies SLM-OS takes 1342.4 ± 0.9 ms (n = 4), 1.58 times.
- **The energy covers whole requests with the pauses between them.** A pause is 69 ms on SLM-OS (`slm reset` over telnet from the lab host) and 4 ms on llama.cpp (client on the board).
- **The two sides ran about eight hours apart,** not interleaved, and an image was not compared with itself (#1840). The 3 % in the rule is there for this.
- **The two sides came to the start temperature from opposite directions.** The method asks for 60 to 90 s without power between boots. llama.cpp's boots had 50 to 62 s, some of them too short, and read 40.0 to 43.9 °C 90 s after the boot. SLM-OS's counted boots had more than five minutes (k1 hours) and read 36.7 to 38.9 °C there. When the load began, all ten were inside the band, at 41.1 to 43.3 °C. Whether the difference matters was not tested.
- **k6 counts only because the method takes confirmed slow replies off before it looks for a step in a window.** As measured, the two halves of its window differ by 3.5 %. Without k6 SLM-OS's mean would be 45.03 tok/s.
- **k3 has no figure without slow replies.** Its console shows one more than the request times; the extra line belongs to a `thermal` command.
- **k2 is void and was replaced by k6.** It stayed at 44.9 to 46.6 °C for the whole five minutes and never entered the start band of 40 to 44 °C. Its outlet had been off for only about 19 s instead of 60 to 90 s, an operator error; whether that was the cause is not known. From k3 on the outlet was off for at least five minutes. No prompt had run in k2.
- **Both sides generate 256 tokens, but not the same text:** the texts part after 74 characters.
- One board, one model, one prompt. The accuracy of the outlet meter was not checked.

## Why more threads were not measured here

Without a cooler the board gets too hot for a sustained run (llama.cpp, Pi OS):

- **Two threads, boots c1 and c2:** at 78 to 80 °C the last requests of the window became up to 2.2 % (c1) and 2.7 % (c2) slower, while the throttle word stayed 0x0 and the clock read 2400 MHz between the prompts. The cause is not proven. The owner's rule is to discard runs with throttling and to stop after the second one, so two threads stopped on both sides. The rule that counts such a slowdown as throttling was added after c1's data had been seen; without it c1 would have counted ([`METHOD.md`](METHOD.md), "Throttling").
- **Four threads, boot l1:** 81.8 °C and the "soft temperature limit" bit (`0x80000`) about a minute after the load began.

This says nothing about SLM-OS with several threads on a bare chip; that was not run here. Its measurements with one to four threads are from pi-5-1, whose cooling was not recorded ([`../cpu-par-1170/pi-5-1-27w/`](../cpu-par-1170/pi-5-1-27w/README.md)).

## Files

- [`METHOD.md`](METHOD.md), [`LOG.md`](LOG.md): the method with its amendments, and the log with every deviation. Each version of the method was committed locally before the boots it applies to (`78903f697` before c1, `a94997d7d` with rule (b), `77763c46b` before k1). Those commits are not in the pull request, which holds only the final state, so this can't be checked from it.
- `llama/`, `slmos/`: per boot the events, every request and reading, the console and telnet output, the power windows, and `summary.txt`. The first line of both summaries was added by hand. `llama/summary.txt` was made by an earlier version of `tools/summarize.py`: the present one gives the same figures, adds columns and prints that the unneeded repeat in c2 was cut off by the shutdown.
- `comparison.txt`: the comparison table, from `tools/compare.py`. That tool was written after the data was seen; the rule it applies was not changed.
- `probe/`: where SLM-OS settles when idle with the model loaded, for the start band (not counted).
- `tools/`: the drivers and their check against a simulated board (`test_tools.py`). The owner ran it; the files it left show that all 32 simulated boots ended as expected. Its printed result was not recorded.
- `default-3-merged/`: a separate check of #1839 on pi-5-1.
