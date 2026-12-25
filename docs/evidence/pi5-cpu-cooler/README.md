# SLM-OS against llama.cpp on the Pi 5 CPU with an active cooler, 1 to 4 threads (#1170)

**PRELIMINARY: the rules in `tools/rules.py` were changed twice after data had been seen, and the test of the final version (`tools/test_tools.py`) has not been run yet.**

**Result:**

- **Decode speed: with 1, 2 and 3 threads no difference is shown; with 4 threads SLM-OS is 4.2 % faster.** Best setting of each side: SLM-OS 86.4 tok/s (4 threads), llama.cpp 86.0 tok/s (3 threads).
- **First token: SLM-OS takes 1.65, 2.10, 2.61 and 3.27 times as long** with 1, 2, 3 and 4 threads. It hardly falls with more threads: 1401, 919, 785 and 773 ms against 847, 438, 300 and 237 ms. Why is not known; tracked in #1849.
- **Energy per token at the wall: SLM-OS uses 12 to 15 % more.** Above idle it is 5 to 10 % more.
- **With 1 thread the decode result is close to the limit of 3 %** (2.6 % slower); see "How far this goes".
- **With every completed window instead of the counted ones, no conclusion changes** (32 of 32 comparisons with the same verdict).

**Cooling and supply of every figure here: pi-5-2, active cooler, fan at full speed on both sides; 27 W supply. The fan adds about 1.0 W to every power and energy figure of both sides.** SLM-OS does not drive the fan, so it runs at full speed; on Pi OS it was held there. Pi OS as it comes would run the fan slower or not at all, so its energy in everyday use is lower by up to that watt. The energy is therefore higher than in [`../pi5-cpu-final/`](../pi5-cpu-final/README.md) (no cooler) and not comparable with it.

SLM-OS `main` at `4e526d56c` (image sha256 `0ae3e0df...`) against llama.cpp `1579b0254` (`llama-server`, CPU only) on Raspberry Pi OS. SmolLM2-135M-Instruct Q4_K_M, a 64-token prompt, 256 generated tokens, greedy, up to 2.4 GHz on both sides. 2026-12-25 (UTC). Five cold boots per side, alternating, each with 1, 2, 3 and 4 threads. Mean ± sd over the boots. The throttle word was 0x0 at every reading.

## Counted figures

| Threads | | llama.cpp | SLM-OS | SLM-OS / llama.cpp | Welch p | Difference shown |
|---:|---|---:|---:|---:|---:|---|
| 1 | Decode, tok/s | 46.26 ± 0.26 | 45.08 ± 0.16 (n = 4) | 0.974 | < 0.001 | **no** |
| | First token, own timer, ms | 846.8 ± 2.2 | 1400.7 ± 12.7 | 1.654 | < 0.001 | yes |
| | Energy per token, J | 0.1624 ± 0.0003 | 0.1818 ± 0.0009 | 1.119 | < 0.001 | yes |
| | Energy per token above idle, J | 0.0725 ± 0.0001 | 0.0762 ± 0.0008 | 1.051 | 0.003 | yes |
| | Power under load / idle, W | 6.54 / 3.62 | 6.53 / 3.79 | 0.999 / 1.049 | 0.87 / < 0.001 | no / yes |
| 2 | Decode, tok/s | 70.96 ± 0.07 | 69.43 ± 1.18 (n = 5) | 0.978 | 0.044 | **no** |
| | First token, own timer, ms | 437.6 ± 1.1 | 918.6 ± 13.6 | 2.099 | < 0.001 | yes |
| | Energy per token, J | 0.1280 ± 0.0005 | 0.1457 ± 0.0016 | 1.138 | < 0.001 | yes |
| | Energy per token above idle, J | 0.0709 ± 0.0004 | 0.0763 ± 0.0006 | 1.075 | < 0.001 | yes |
| | Power under load / idle, W | 8.12 / 3.62 | 8.02 / 3.82 | 0.987 / 1.055 | 0.007 / < 0.001 | no / yes |
| 3, the SLM-OS default | Decode, tok/s | 86.04 ± 0.18 | 85.38 ± 2.28 (n = 4) | 0.992 | 0.60 | **no** |
| | First token, own timer, ms | 300.4 ± 0.3 | 785.1 ± 7.4 | 2.613 | < 0.001 | yes |
| | Energy per token, J | 0.1202 ± 0.0005 | 0.1383 ± 0.0015 | 1.150 | < 0.001 | yes |
| | Energy per token above idle, J | 0.0739 ± 0.0005 | 0.0810 ± 0.0003 | 1.096 | < 0.001 | yes |
| | Power under load / idle, W | 9.42 / 3.63 | 9.25 / 3.83 | 0.983 / 1.057 | 0.038 / < 0.001 | no / yes |
| 4 | Decode, tok/s | 82.86 ± 0.09 | 86.38 ± 0.17 (n = 4) | 1.042 | < 0.001 | **yes** |
| | First token, own timer, ms | 236.7 ± 0.5 | 773.3 ± 11.7 | 3.267 | < 0.001 | yes |
| | Energy per token, J | 0.1298 ± 0.0005 | 0.1467 ± 0.0003 | 1.130 | < 0.001 | yes |
| | Energy per token above idle, J | 0.0827 ± 0.0005 | 0.0899 ± 0.0002 | 1.086 | < 0.001 | yes |
| | Power under load / idle, W | 10.01 / 3.63 | 9.93 / 3.85 | 0.992 / 1.059 | 0.008 / < 0.001 | no / yes |

llama.cpp has n = 5 in every row; n of SLM-OS holds for all rows of its thread count. "Difference shown" follows the rule in [`METHOD.md`](METHOD.md): the values of the boots don't overlap, p < 0.01, and the means differ by at least 3 %. All figures with whole requests and pauses: [`comparison.txt`](comparison.txt).

## Every completed SLM-OS window, nothing dropped, as measured

n = 5 per thread count. llama.cpp has no dropped window, so its figures are the same as above. Full table: [`slmos/every-window.txt`](slmos/every-window.txt).

| Threads | Decode, tok/s | to llama.cpp | First token, ms | ratio | Energy per token, J | ratio | above idle, J | ratio |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 44.94 ± 0.35 | -2.9 %, not shown | 1397.3 ± 13.4 | 1.650 | 0.1822 ± 0.0011 | 1.121 | 0.0764 ± 0.0008 | 1.053 |
| 2 | 69.43 ± 1.18 | -2.2 %, not shown | 918.6 ± 13.6 | 2.099 | 0.1457 ± 0.0016 | 1.138 | 0.0763 ± 0.0006 | 1.075 |
| 3 | 84.84 ± 2.31 | -1.4 %, not shown | 786.6 ± 7.2 | 2.618 | 0.1384 ± 0.0014 | 1.151 | 0.0808 ± 0.0005 | 1.094 |
| 4 | 86.26 ± 0.30 | +4.1 %, shown | 773.0 ± 10.2 | 3.266 | 0.1465 ± 0.0005 | 1.129 | 0.0897 ± 0.0005 | 1.084 |

**The two tables agree in every conclusion.** This table doesn't depend on the two changes of the rule.

## Which boots count, and the test of the changed rule

Slow replies of the firmware (#1732) cost SLM-OS about 0.1 s each. The method counts them twice, from the prompts' times and on the console. If the numbers agree, the boot is confirmed, and slow replies are taken off before a window is judged.

| Boot | Late replies by the times / on the console | | Windows not counted |
|---|---:|---|---|
| k1 | 196 / 196 | confirmed, but the rule was fitted on it | |
| k2 | 211 / 211 | confirmed, but the rule was fitted on it | |
| k3 | 162 / 163 | **not confirmed** | 1 thread |
| k4 | 104 / 104 | **confirmed** | |
| k5 | 132 / 133 | **not confirmed** | 3 and 4 threads |

- **The rule was changed twice during the series, after data had been seen:** a second message type counts (after k1), and the limit for decodes is wider (after k2). The second change was fitted on k1 and k2, so only k3, k4 and k5 test it. **One of the three is confirmed.**
- **The one missing reply in k3 and in k5 has a likely place.** In each of these boots exactly one prompt spent 120 and 124 ms outside the time that `slm` reports; all other prompts of the five boots stay at or below 41 ms ([`slmos/late-outside-times.txt`](slmos/late-outside-times.txt)). A late reply there is on the console but in none of the two times. Counted in, by calculation only, both boots would be confirmed. The rule was not changed for it.
- **Without the late replies,** calculated on the three confirmed boots, SLM-OS decodes at 45.16, 70.18, 87.27 and 86.52 tok/s with 1 to 4 threads: 2.4 % and 1.1 % slower, 1.4 % and 4.4 % faster than llama.cpp. Only the last one is a difference shown. First token: 1342.8, 864.2, 713.9 and 719.0 ms.

**Late replies are not more frequent per prompt than in the last series.** With 1 thread 58 of 95 prompts (61 %) had at least one, 0.75 per prompt. In `../pi5-cpu-final/` it was 66 of 95 (69 %), 0.95 per prompt. A boot has more of them here because it has about 180 prompts instead of 19. All counts: [`slmos/late-rates.txt`](slmos/late-rates.txt).

| Prompts with (heating and window) | prompts | first token late | decode late | at least one | late replies per prompt |
|---|---:|---:|---:|---:|---:|
| 1 thread | 95 | 53 | 9 | 58 (61 %) | 0.75 |
| 2 threads | 143 | 77 | 29 | 92 (64 %) | 0.95 |
| 3 threads | 172 | 120 | 54 | 123 (72 %) | 1.45 |
| 4 threads | 175 | 102 | 11 | 109 (62 %) | 0.70 |
| 4 threads, preheating | 320 | 195 | 16 | 197 (62 %) | 0.71 |

- **First tokens are late in every boot at every setting. Late decodes come in blocks:** in one boot a setting has many, in the next none (3 threads: 24 of 34 in k1, 19 of 34 in k2, 0 in k3 and k4, 11 of 34 in k5).
- **They make most of the spread of SLM-OS's decode figures.** The fast levels of its five boots differ by at most 0.05 %. The cause of the blocks is not known.

## How far this goes

- **Decode with 1 thread sits at the 3 % limit.** Counted: 2.6 % slower, not shown. `../pi5-cpu-final/` had 3.4 % slower, shown. c5's fast level is 1.4 % above that of the other llama.cpp boots; by the method it is reported and stays in. Without c5 it would be 2.8 % with the counted windows (not shown) and 3.1 % with every window (shown) ([`decode-1-thread-c5.txt`](decode-1-thread-c5.txt)). In all these cases SLM-OS is slower and the boots don't overlap.
- **c5 is the only boot with a conspicuous fast level** ([`fast-levels.txt`](fast-levels.txt)). The cause is not known. Its lowest reading in the window was 41.7 °C; c2 went down to 41.1 °C and was not slow. The other thread counts of c5 are level.
- **The first-token timers cover different work.** SLM-OS includes tokenizing; llama.cpp's server leaves it out, and HTTP too. Its client on the board saw 1.3 to 1.5 ms more.
- **The energy covers whole requests with the pauses between them.** A pause is 50 to 69 ms on SLM-OS (`slm reset` over telnet from the lab host) and 4 ms on llama.cpp (client on the board).
- **Without the fan's watt the ratios stay the same.** Calculated, not measured, from a single pass that gave 0.97 to 1.02 W: 0.138, 0.112, 0.107 and 0.117 J per token for llama.cpp, 0.154, 0.128, 0.123 and 0.132 for SLM-OS, ratios 1.119, 1.136, 1.148 and 1.129 ([`without-fan.txt`](without-fan.txt)).
- **Both sides generate 256 tokens, but not the same text.**
- **Not compared:** an image with itself (#1840). One board, one model, one prompt. The accuracy of the outlet meter was not checked.

## Conditions

| | llama.cpp | SLM-OS |
|---|---|---|
| Fan, rpm | 8532 to 8886, PWM 255 at every reading that holds it | 8615 to 8836, read after each boot's driver had ended |
| Start of the boot, °C (band 31 to 35) | 31.2 to 31.8 | 31.2 to 31.7 |
| Highest temperature with 1 / 2 / 3 / 4 threads, °C | 43.9-46.1 / 49.9-51.6 / 55.4-57.1 / 57.6-59.3 | 46.6-50.4 / 49.3-50.4 / 53.7-55.4 / 57.0-59.8 |
| Outlet off before the boot | 5 min 13 s to 5 min 20 s | 5 min 10 s to 5 min 18 s |

Every window came after 60 s of preheating with 4 threads, because both sides decode more slowly with 1 thread once the chip has been warm (SLM-OS 1.1 %, llama.cpp 0.6 % in the probe boots) (#1837). All ten boots ran to their end. Three SLM-OS windows are not counted (table above); no boot was discarded or replaced. Two short boots to warm the board up, before c2 and before k3, are not counted.

## Files

- [`METHOD.md`](METHOD.md), [`LOG.md`](LOG.md): the method with both amendments, and the log of every boot.
- `llama/`, `slmos/`: per boot the events, every request and reading, console and telnet output, fan readings, the power windows, and `summary.txt`.
- `slmos/summary-k1-by-the-rule.txt`, `summary-k1-k2-two-tags.txt`, `summary-k1-k2-candidate.txt`, `summary-interim.txt`: what the earlier states of the rule gave.
- `comparison.txt`, `fast-levels.txt`, `without-fan.txt`, `decode-1-thread-c5.txt`: from `tools/compare.py` and `tools/extra_figures.py`. The second one was written after the data had been seen.
- `probe/`: the probe boots for the start band, the preheating and the fan's power (not counted).
- `tools-test.txt`: the owner's run of `test_tools.py` before the series (47 of 47), with `rules.py` as it was then.
