# SLM-OS Results

What SLM-OS has been measured to do, against Linux on the same boards where a
comparison exists, with the weak results beside the strong ones. Every figure
links to the manifest of the run set that holds its raw output. A manifest
records the image or software versions, board, clocks, power mode, model hash,
command and date, plus the sha256 of every raw file. For the language-model GPU
speeds these are in separate files: conditions in [`METHOD.md`][fb-method] and
[`LOG.md`][fb-log], hashes in [`SHA256SUMS`][fb-sums].

**Campaign.** All figures come from benchmark campaign D1 (phase 1 of the
documentation refresh), measured
2026-12-06/07 on two boards, except the GPU speed figures of
[both language models on the Jetson](#language-model-inference-against-linux-jetson),
measured on jetson-nano-2 on 2026-12-24 (UTC; the figures of the earlier build on
2026-12-23), and most of
[eviction quality](#eviction-quality), from the eviction benchmark review of
2026-12-14. [Power and energy](#power-and-energy) was measured separately on
2026-12-15 and, for the Jetson, 2026-12-23 (UTC).
[Cross-CPU IPC](#cross-cpu-ipc-after-the-wake-interrupt) was measured on
2026-12-15 on two other boards. The CPU-path figures marked #1544 are from 2026-12-19
(UTC, [evidence][m-1544]), those at 2.4 GHz from 2026-12-20
([evidence][m-1544c]). The comparison of
[SmolLM2 on the Pi 5's CPU](#smollm2-135m-on-the-pi-5-against-llamacpp) is from
2026-12-25 under an active cooler ([evidence][m-p5c]), with an earlier one-thread set from
2026-12-24 on the bare chip ([evidence][m-p5f]). These sections give their own method and evidence. The D1 boards:

- **jetson-nano-1**: Jetson Orin Nano Super Developer Kit, 8 GB.
- **pi-5-2**: Raspberry Pi 5 Model B Rev 1.1, 8 GB.

**Build.** SLM-OS at commit `602a5e55`, built with
`make kernel PLATFORM=<board> NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON`.
Those flags add the SSH daemon, the trained scheduler weights and the eviction
models to the image; default builds carry none of them. The image manifests are
in [`images/`][m-img]. On the Jetson, SLM-OS booted UEFI-direct from the NVMe
EFI system partition (ESP), with the GGUF models on the same partition.

**Linux.**

- Jetson: JetPack 6.2.1 (L4T R36.4.7, kernel 5.15.148-tegra) on the SD card;
  llama.cpp `1579b025` built with CUDA 12.6; Ollama 0.40.21 (Ollama's JetPack
  build); ONNX Runtime 1.23.2.
- Pi 5: Raspberry Pi OS (Debian 13, kernel 6.12.75); llama.cpp `1579b025` (CPU);
  ONNX Runtime 1.32.0.

**Method.** Each figure is the median over warm runs, with [min-max] and n; the
first run of each series is discarded. A figure is quotable as a measured median
when it has n ≥ 5 warm runs and, for SLM-OS, at least 3 boots. Figures that miss
that rule are marked **[below method]**, with the shortfall stated, and are
observations, not medians. The full campaign report, with conditions, deviations
and a dissent section, is
[`archive/structural/docs-refresh-1.md`](archive/structural/docs-refresh-1.md).
The harness is under [`../scripts/bench/`](../scripts/bench/), and the raw data
under [`evidence/bench-2026-12/`](evidence/bench-2026-12/).

## Contents

1. [Language-model inference against Linux (Jetson)](#language-model-inference-against-linux-jetson)
2. [Output agreement with llama.cpp](#output-agreement-with-llamacpp)
3. [Llama-3.2-1B against Linux (Jetson)](#llama-32-1b-against-linux-jetson)
4. [Other models, the CPU path and the Pi 5](#other-models-the-cpu-path-and-the-pi-5)
5. [What runs where](#what-runs-where)
6. [Learned kernel policies](#learned-kernel-policies)
7. [Boot time](#boot-time)
8. [Power and energy](#power-and-energy)
9. [Network](#network)
10. [Kernel micro-benchmarks](#kernel-micro-benchmarks)
11. [Code size and test suite](#code-size-and-test-suite)
12. [Not measured](#not-measured)

---

## Language-model inference against Linux (Jetson)

Qwen2.5-1.5B-Instruct and Llama-3.2-1B-Instruct, both Q4_K_M and the same GGUF
files on both OSes (sha256 `6a1a2eb6…` and `6f85a640…`), on **jetson-nano-2**.
Five cold power-on boots per column:

- **SLM-OS now:** commit `429a2dac3`, 2026-12-24, 10:14 to 13:16 (UTC).
- **llama.cpp and Ollama:** 2026-12-24, 10:43 to 16:28 (UTC). The boots took turns
  with SLM-OS's while those ran. Three boots of this set are void and were replaced
  ([below](#linux-control-boots-and-void-runs)).
- **SLM-OS, earlier build:** commit `2f58a9ae`, 2026-12-23 (UTC), the figures this
  page gave until now. It ran on another day, so the comparison with Linux uses the
  new build only.

**The two SLM-OS builds are 32 merged PRs apart**, 28 of which change the kernel, the
runtime or the build files. Three of the 32 were made to shorten the first token
([#1744](https://github.com/SLM-OS/SLM-Operating-System/issues/1744)): prompt steps of
up to 256 tokens (#1811), a last layer computed only where its output is read (#1823)
and less CPU work before the first step (#1824). The pair shows what the builds do, not
what one PR contributed; the three were measured one by one, SLM-OS against SLM-OS
([steps](design/slm-gpu-program.md#matmuls-for-steps-of-up-to-256-rows-1744),
[last layer](design/slm-gpu-program.md#prompt-steps-without-logits-1166),
[CPU work](design/slm-gpu-program.md#the-cpu-before-the-first-step-1744)).

Evidence: [method][fb-method], [result tables][fb-result], [log of
deviations][fb-log], raw files of [SLM-OS][fb-slmos] and [Linux][fb-linux2]. The
earlier build: [tables][gs-after], [log][gs-log].

**Method.** One short prompt (64 tokens for Qwen, 66 for Llama), one of 512 and
one of 2048 tokens. All requests are greedy, with a 4096-token context and at
most 256 output tokens. Each boot sends every prompt six times and the first is
discarded. A figure is the median over five boots of each boot's median, with
[min-max] over the boots. Prompt token counts match on all three runtimes.

**Clocks.** The GPU runs at 1020 MHz, the memory (EMC) at 3199 MHz and the CPUs
at 1728 MHz on both sides. On SLM-OS the shell command `clocks fixed` holds them,
and they were read back before and after every series and energy run; all 85
read-backs matched. On Linux they are the fastest stock mode, MAXN_SUPER plus
`jetson_clocks`, read back in the same way. SLM-OS's
default mode, which lowers the clocks between requests, is
[reported apart](#default-clock-mode).

**How the first token is timed.** The two sides differ, in SLM-OS's favour at
every prompt length. SLM-OS prints the kernel's own timestamp, cut down to whole
milliseconds, so the true time is up to 1 ms longer. On Linux it is the wall time
of an HTTP client on the same board, from the request to the first streamed token,
so it includes HTTP and tokenizing but no network. The servers also report their
own prompt time, which is shorter. From the same requests, in ms (medians over the
five boots):

| Prompt tokens | llama-server: client / own / difference | Ollama: client / own / difference |
|---|---|---|
| Qwen2.5-1.5B, 64 | 52.6 / 51.1 / 1.6 | 59.4 / 54.4 / 5.1 |
| Qwen2.5-1.5B, 512 | 272.1 / 269.0 / 3.1 | 279.9 / 273.2 / 6.7 |
| Qwen2.5-1.5B, 2048 | 1108.0 / 1101.1 / 7.1 | 1123.5 / 1107.5 / 16.4 |
| Llama-3.2-1B, 66 | 41.4 / 40.2 / 1.2 | 47.6 / 43.3 / 4.2 |
| Llama-3.2-1B, 512 | 201.8 / 199.6 / 2.1 | 209.8 / 204.6 / 5.3 |
| Llama-3.2-1B, 2048 | 816.7 / 812.2 / 4.5 | 837.4 / 826.2 / 11.7 |

The difference is the median of the per-boot medians of each request's difference,
so it is not always the difference of the two medians. The tables below use the
client's time. Measured alike, SLM-OS's leads would be smaller by about these
differences plus up to 1 ms, and its one deficit larger.

**Limits.** Against llama.cpp and Ollama, no first-token difference below 1.5 % is
claimed, no decode difference below 0.5 % and no energy difference below 1 %
([why](#linux-control-boots-and-void-runs)), and none where the per-boot values of
the two sides overlap. A first-token lead has to pass one more test, because of the
timing: SLM-OS's median plus 1 ms must be at least 1.5 % below the server's **own**
prompt time.

**SLM-OS is behind llama.cpp on Llama prompts a little over 64 tokens**: 44 against
41.4 ms at 66 tokens in the table below, and also at 80 tokens in the
[measurement of more lengths](#first-token-at-other-prompt-lengths). Against Ollama at 66
tokens nothing is claimed: SLM-OS's 44 ms is below the client's 47.6 ms, but 44 + 1 ms is
4.0 % above Ollama's own prompt time of 43.3 ms.

Time to first token (TTFT), ms. Lower is better; bold marks the best of the
three runtimes. **These prompt lengths are multiples of 64 tokens, except Llama's 66.**
SLM-OS computes prompts in groups of 64 tokens, so at 64 tokens this table shows it at
its best: with two tokens more its lead over llama.cpp on Qwen falls from 32 to 7 %
([all lengths](#first-token-at-other-prompt-lengths)).

| Model | Prompt tokens | SLM-OS, earlier build | SLM-OS now | llama.cpp CUDA (llama-server) | Ollama 0.40.21 | Now against the earlier build | Against llama.cpp | Against Ollama |
|---|---|---|---|---|---|---|---|---|
| Qwen2.5-1.5B | 64 | 55 [55-55] | **36** [36-36] | 52.6 [52.6-52.7] | 59.4 [59.3-59.6] | -35 % | -31.6 % | -39.4 % |
| Qwen2.5-1.5B | 512 | 374 [374-374] | **232** [232-232] | 272.1 [271.8-272.3] | 279.9 [279.6-280.4] | -38 % | -14.7 % | -17.1 % |
| Qwen2.5-1.5B | 2048 | 1546 [1546-1547] | **976** [975-977] | 1108.0 [1105.7-1109.6] | 1123.5 [1123.1-1124.6] | -37 % | -11.9 % | -13.1 % |
| Llama-3.2-1B | 66 | 56 [56-56] | 44 [44-44] | **41.4** [41.3-41.5] | 47.6 [47.3-47.6] | -21 % | **+6.2 %** | not claimed: within the timing difference |
| Llama-3.2-1B | 512 | 226 [226-227] | **172** [172-172] | 201.8 [201.7-202.1] | 209.8 [208.6-214.8] | -24 % | -14.8 % | -18.0 % |
| Llama-3.2-1B | 2048 | 935 [935-936] | **725** [725-726] | 816.7 [815.5-818.4] | 837.4 [836.4-857.6] | -22 % | -11.2 % | -13.4 % |

Against the servers' **own** prompt times, with 1 ms added to SLM-OS's figure, the
percentages are -27.6, -13.4 and -11.3 % (Qwen) and +11.8, -13.3 and -10.6 % (Llama)
for llama.cpp, and -32.0, -14.7 and -11.8 % and +4.0, -15.4 and -12.1 % for Ollama.

Ollama's first token on the 512-token Llama prompt varies from boot to boot, so it is
quoted with its range: 208.6 to 214.8 ms here and 208.3 to 228.9 ms in the other Linux
set. SLM-OS's 172 ms is below the lowest value too.

Decode after the first token, tok/s. Higher is better:

| Model | Prompt tokens | SLM-OS, earlier build | SLM-OS now | llama.cpp CUDA (llama-server) | Ollama 0.40.21 | Now against the earlier build | Against llama.cpp | Against Ollama |
|---|---|---|---|---|---|---|---|---|
| Qwen2.5-1.5B | 64 | 62.63 [62.61-62.64] | **62.58** [62.36-62.60] | 45.11 [45.07-45.13] | 45.29 [45.23-45.29] | -0.1 % | +38.7 % | +38.2 % |
| Qwen2.5-1.5B | 512 | 61.86 [61.82-61.87] | **61.93** [61.83-61.94] | 44.97 [44.94-44.98] | 44.97 [44.96-44.97] | +0.1 % | +37.7 % | +37.7 % |
| Qwen2.5-1.5B | 2048 | 58.94 [58.91-58.95] | **58.91** [58.89-59.02] | 43.72 [43.68-43.78] | 43.89 [43.85-43.92] | 0.0 % | +34.8 % | +34.2 % |
| Llama-3.2-1B | 66 | 80.08 [80.05-80.09] | **80.15** [80.10-80.17] | 67.35 [67.27-67.41] | 67.27 [67.17-67.41] | +0.1 % | +19.0 % | +19.2 % |
| Llama-3.2-1B | 512 | 79.24 [79.21-79.26] | **79.31** [79.27-79.33] | 66.59 [66.56-66.69] | 66.55 [66.45-66.70] | +0.1 % | +19.1 % | +19.2 % |
| Llama-3.2-1B | 2048 | 76.25 [76.24-76.27] | **76.33** [76.29-76.34] | 63.80 [63.74-63.85] | 64.12 [64.03-64.20] | +0.1 % | +19.6 % | +19.0 % |

The percentages are calculated before rounding. SLM-OS and Ollama stop at the end
of the sequence and llama-server does not, so on three prompts the decode rates
cover different lengths. Tokens generated, SLM-OS / Ollama / llama.cpp: Qwen at
512 tokens 113 / 114 / 256, Llama at 512 tokens 177 / 191 / 256, Llama at 2048
tokens 158 / 161 / 256, and 256 each on the others.

**What this supports.**

- **Decode: SLM-OS is faster than llama.cpp and Ollama** on both models at all
  three prompt lengths: by 34 to 39 % on Qwen2.5-1.5B and by 19 to 20 % on
  Llama-3.2-1B, at identical clocks. SLM-OS's own rate is that of the earlier build,
  within 0.1 %.
- **A long context slows decode by a few percent on both sides.** From the short prompt to 2048 tokens
  Llama's decode falls by 4.8 % on SLM-OS and 5.3 % on llama.cpp, Qwen's by 5.9 % and
  3.1 %.
- **First token: SLM-OS leads on five of these six prompts**, by 11 to 32 % against
  llama.cpp and by 13 to 39 % against Ollama. **On the sixth, Llama's 66 tokens, it is
  2.6 to 3.6 ms (6 to 9 %) behind llama.cpp**, and nothing is claimed against Ollama; the
  range comes from SLM-OS's cut-off milliseconds. Over 22 lengths against llama.cpp the
  picture is [the same in kind](#first-token-at-other-prompt-lengths): ahead on Qwen at
  all of them, and on Llama at all but 66, 80 and 96 tokens.
- **Whole request (derived).** The first token plus 255 decode steps at the
  median rates: SLM-OS finishes before llama.cpp and Ollama on every prompt here. Against
  llama.cpp Qwen takes 4.11 s against 5.71 s on the short prompt and 5.30 s against
  6.94 s at 2048 tokens; Llama 3.23 s against 3.83 s and 4.07 s against 4.81 s. On the
  66-token Llama prompt SLM-OS catches up with llama.cpp after two tokens beyond the
  first; on the five others it is ahead from the first token.
- **Output is unchanged.** On every boot SLM-OS wrote the text of the earlier build for
  all six prompts. `slm outcheck` (16 greedy tokens of the
  GPU program against SLM-OS's CPU path) passed for both models on all five boots.
- **The two Linux sets agree.** Each of the 28 comparisons with Linux gives the same
  verdict against this set and against an earlier one of the same day, with the void
  boots left out and with them counted
  ([below](#linux-control-boots-and-void-runs)).
- **Memory bandwidth (derived, not measured traffic).** The bytes SLM-OS's plan
  reads per token, times the decode rate, give 62 GB/s on Qwen and 65 to 67 GB/s on
  Llama, 60 % and 63 to 65 % of the board's nominal 102.3 GB/s (`slm stats --gpu`,
  five boots).
- **The four GPU speed changes already in the earlier build:** only the last prompt step computes the LM head,
  and the SwiGLU and add kernels run in more threads (#1712); the LM head's one-row
  matrix product reads its weights through shared memory (#1710); Llama's attention runs on the tensor
  cores (#1711); the prompt matrix products take 16 weight rows per tile (#1715).
  The [GPU profile][gs-gap] that chose them compares SLM-OS with llama.cpp per
  kernel class, before the changes.
- Ollama matches llama.cpp within 1 % on decode, as expected: it runs llama.cpp.
- **Design behind the decode figure** (recorded in
  [ADR 0003](adr/0003-slm-gpu-graph.md) and
  [ADR 0005](adr/0005-dod6-decode-bandwidth.md), not attributed by this
  measurement): the whole forward pass is one GPU program, a command stream of
  tensor-core (HMMA) kernels built when the session starts and submitted for
  every token, with FP16 activations
  ([ADR 0004](adr/0004-fp16-activations.md)).

**Caveats.**

- **One board.** Every figure in the tables above is from jetson-nano-2. The five
  boots give the spread between boots, not between boards.
- **The Linux runtimes are stock, not tuned to the limit.** llama.cpp ran with
  4 threads, default batch sizes and flash-attention on its default (auto);
  Ollama ran its stock build. A tuned llama.cpp might close part of the decode
  gap. The comparison is against stock llama.cpp and Ollama, not against the
  best possible Linux.
- **llama-bench is a little faster than llama-server.** Without the HTTP server
  the same build decoded about 2.5 % (Qwen) and 2.9 % (Llama) faster in December
  ([Qwen][m-jl], [Llama][m-jl32b], jetson-nano-1). It was not run again, so
  SLM-OS's lead over it is that much smaller than the lead shown here.
- **Linux's default 25W mode was not measured again.** In D1, on jetson-nano-1,
  Qwen decoded there at 40.93 (llama.cpp) and 41.08 tok/s (Ollama; D1 published
  41.25, which counts the first token as well, unlike all other figures here), with a TTFT of
  60.3 / 302.9 / 1225.2 ms and 80.3 / 361.3 / 1307.0 ms at 64 / 512 / 2048 tokens
  ([manifest][m-jl25]).
- **Ollama keeps a prompt cache no option turns off.** Every timed Ollama
  request therefore followed a model unload and a 1-token warm-up.
- **Memory use is not comparable.** In D1 SLM-OS's peak with Qwen was 1184 MB at a
  4096-token context (weights, KV cache and GPU arena; one reading per boot,
  **[below method]**). llama-server's process high-water mark (VmHWM) was
  1,781,748 kB (1.82 GB), a different quantity on unified memory. No "less
  memory" claim is made.
- **Model load.** In D1 `slm load` took 346 ms [344-349] for Qwen (3 boots, one
  load each, **[below method]**). It maps pages the EFI stub already filled from
  the ESP; the ESP read itself was not timed.

### First token at other prompt lengths

The three lengths above say little about the lengths between them, so the first token was
measured at 22 lengths against llama.cpp ([method][fb-len-method],
[tables with the server's own times][fb-len], both sides on 2026-12-24, 17:21 to 17:39
UTC). **This was added after the figures above were known**, because a review pointed out
that SLM-OS led only where the length is a multiple of 64. It replaces none of them.

Same board, SLM-OS image, server settings, clocks and 1.5 % limit as above, but **two cold
boots per side instead of five**, so **[below method]**. A figure is the mean of the two
boots, each the median of five requests with 4 output tokens. Ollama was left out, because
its unload and warm-up before every request would have taken over an hour per boot. Time to
first token, ms:

| Prompt tokens | Qwen: SLM-OS | llama.cpp | Difference | Llama: SLM-OS | llama.cpp | Difference |
|---|---|---|---|---|---|---|
| 32 | **33.0** | 39.7 | -16.9 % | **23.5** | 27.8 | -15.6 % |
| 64 | **36.0** | 52.5 | -31.5 % | **26.0** | 37.6 | -30.9 % |
| 65 | **49.0** | 59.2 | -17.2 % | **35.0** | 41.2 | -15.1 % |
| 66 | **55.0** | 59.3 | -7.2 % | 44.0 | **41.4** | **+6.3 %** |
| 80 | **56.0** | 60.5 | -7.5 % | 44.5 | **42.3** | **+5.3 %** |
| 96 | **58.0** | 66.9 | -13.3 % | 46.0 | 46.6 | not claimed |
| 100 | **58.5** | 74.1 | -21.0 % | **46.0** | 51.2 | -10.2 % |
| 127 | **61.0** | 85.1 | -28.3 % | **48.0** | 58.0 | -17.3 % |
| 128 | **61.0** | 85.0 | -28.2 % | **48.0** | 57.4 | -16.4 % |
| 129 | **74.0** | 99.8 | -25.8 % | **57.0** | 72.1 | -21.0 % |
| 130 | **87.0** | 100.0 | -13.0 % | **65.5** | 72.3 | -9.4 % |
| 160 | **93.0** | 102.5 | -9.2 % | **69.5** | 74.4 | -6.6 % |
| 192 | **96.5** | 114.3 | -15.6 % | **71.5** | 83.3 | -14.2 % |
| 193 | **109.5** | 125.1 | -12.5 % | **81.0** | 90.7 | -10.7 % |
| 256 | **116.5** | 141.9 | -17.9 % | **86.5** | 103.1 | -16.1 % |
| 257 | **129.5** | 168.0 | -22.9 % | **96.0** | 120.0 | -20.0 % |
| 300 | **150.0** | 188.4 | -20.4 % | **109.0** | 134.4 | -18.9 % |
| 512 | **233.0** | 271.8 | -14.3 % | **172.0** | 201.6 | -14.7 % |
| 513 | **246.5** | 287.6 | -14.3 % | **181.0** | 211.3 | -14.3 % |
| 1000 | **471.5** | 536.6 | -12.1 % | **347.0** | 398.1 | -12.8 % |
| 2048 | **982.0** | 1106.0 | -11.2 % | **724.0** | 816.6 | -11.3 % |
| 2049 | **996.0** | 1124.4 | -11.4 % | **734.5** | 827.8 | -11.3 % |

- **On Qwen SLM-OS is ahead at all 22 lengths**, by 7 to 32 %. The lead is smallest at 66
  and 80 tokens.
- **On Llama it is ahead at 19 of 22**, by 7 to 31 %. **It is behind at 66 tokens (6 %) and
  80 (5 %)**, and nothing is claimed at 96. The lengths between 66 and 100 that are not in
  the table were not measured. The Linux times include HTTP and SLM-OS's do not, so the
  true deficits are larger and the leads smaller.
- **A prompt just past a multiple of 64 costs SLM-OS extra time.** From 64 to 66 tokens its
  first token takes 19 ms longer on Qwen and 18 ms on Llama; from 66 to 128 only 6 and 4 ms
  more. Its prompt matrix products compute whole groups of 64 rows, so 66 rows are
  computed as 128. In [a profile][ttft-program-log] of the 66-token Llama prompt (before
  #1824) they took 39.5 of 49 ms, and up to about 17 ms of that went to rows nobody asked
  for (derived). One token over costs less, because the last token then runs as a step of
  its own.
- **llama.cpp's time has steps too**, at other lengths, so the lead does not simply follow
  the multiples of 64: it is larger at 257 tokens than at 256, and the same at 513 and
  2049 as at 512 and 2048.
- The gap on short prompts is tracked in
  [#1166](https://github.com/SLM-OS/SLM-Operating-System/issues/1166).
- **Repeatability.** The lengths this table shares with the main one agree with it within
  0.7 % on both sides. SLM-OS's two boots differ by at most 1 ms up to 300 tokens and by at
  most 0.9 % above. The four output tokens were the same on both sides at every length.

### Energy per token at matched clocks

Wall energy of the whole board at the outlet, not GPU energy, from the same boots
as the speed figures: the short prompt with 256 output tokens, back to back for at
least 60 s. Energy per token is the window's energy over the tokens generated in
it, so prompt processing is included. The idle windows before and after have the
model loaded, the clocks held high and no request running. n = 5 boots, median
[min-max]:

| Model | | SLM-OS, earlier build | SLM-OS now | llama.cpp | Ollama |
|---|---|---|---|---|---|
| Qwen2.5-1.5B | **Energy per token, J** | 0.4433 [0.4417-0.4451] | **0.4403** [0.4396-0.4412] | 0.5249 [0.5242-0.5259] | 0.5218 [0.5208-0.5224] |
| | Power while decoding, W | 27.11 | 27.28 | **23.53** | 23.59 |
| | Idle, model loaded, W | 9.24 | **9.25** | 10.36 | 10.34 |
| Llama-3.2-1B | **Energy per token, J** | 0.3533 [0.3528-0.3539] | **0.3513** [0.3509-0.3523] | 0.3865 [0.3862-0.3909] | 0.3834 [0.3829-0.3836] |
| | Power while decoding, W | 27.53 | 27.74 | **25.85** | **25.85** |
| | Idle, model loaded, W | 9.25 | **9.26** | 10.40 | 10.37 |

- **SLM-OS uses less energy per token than both:** on Qwen 16.1 % less than
  llama.cpp and 15.6 % less than Ollama, on Llama 9.1 % and 8.4 % less.
- **Part of that lead may come from an unexplained rise in power that was seen under Linux
  only.** Between 05:38 and 05:52 (UTC) on 2026-12-24, during the first set of Linux boots,
  the board began to draw about 0.24 W more under Linux, idle and under load, and every
  complete Linux boot since then shows it: idle about 10.4 W instead of 10.2 W. SLM-OS's
  idle power was the same before and after: 9.24 and 9.25 W on 2026-12-23 (earlier build),
  9.25 and 9.26 W now. Its power while decoding is 0.16 to 0.21 W above the earlier build's,
  but the board spends less time between requests in these windows, which accounts for about
  0.14 to 0.19 W of that (derived). The cause of the rise under Linux is not known. The Linux
  boots of this table all ran after it.
- **Against Linux as measured before the rise SLM-OS's lead is smaller.** Against the first
  set of that day, four of whose five counted boots ran before it, the lead is 15.5 %
  (llama.cpp) and 14.9 % (Ollama) on Qwen and 8.2 and 7.6 % on Llama; against the Linux boots
  of [2026-12-22][gs-base] it is 15.1 and 14.6 %, and 7.9 and 7.3 %. This table uses the
  second set because the rule written beforehand says so and because it was measured in the same
  session as SLM-OS, not because it is known to be the fairer one.
- **The two SLM-OS builds are not compared on energy.** They were measured on different
  days, and their energies differ by less than the 1 % limit.
- **Ollama has a small advantage in these windows.** From the second request on it
  reuses part of the prompt from its cache: its own prompt time falls from about 51
  to 25 ms on Qwen and from 36 to 17 ms on Llama. That is about 0.5 % of a
  request's time, so Ollama's energy per token would be about that much higher
  without the cache. SLM-OS and llama.cpp process the whole prompt every time.
- **SLM-OS draws more power while it decodes**, 16 % more than llama.cpp on Qwen and
  7 % more on Llama. The saving comes from finishing sooner.
- **The program that sends the requests runs on different machines.** On Linux it runs on
  the measured board, so its CPU work is in Linux's energy; for SLM-OS it runs on the lab
  host and is in neither figure. This favours SLM-OS by an amount that was not measured.
- **At clocks held high only.** Linux's 25W mode and SLM-OS's default clock mode
  were not part of this energy measurement.
- **Energy figures of the two boards must not be compared directly.**
  jetson-nano-1 uses about 7 % more energy per token than jetson-nano-2 with
  llama.cpp and Ollama too: 0.5537 and 0.5511 J on Qwen at the same matched
  clocks ([Power and energy](#jetson-qwen25-15b), jetson-nano-1) against 0.5183
  and 0.5157 J on jetson-nano-2 on 2026-12-22 ([tables][gs-base]).

### Default clock mode

By default (`clocks auto`) SLM-OS lowers the clocks between requests, here to CPU
729, GPU 306 and EMC 204 MHz, and raises them when a prompt arrives. **This table is
from the earlier build** (`2f58a9ae`, 2026-12-23), the "fixed clocks" columns
included, and was not measured again. It shows what the default mode costs, and its
figures must not be compared with the new ones above. One boot, three requests per row, each
after 10 s idle, so **[below method]**. The Linux columns above were measured at
fixed clocks and are not a comparison for this table either. Energy in this mode was measured on jetson-nano-1 only
([Power and energy](#power-and-energy)).

| Model | Prompt tokens | TTFT, ms | TTFT at fixed clocks | Decode, tok/s | Decode at fixed clocks |
|---|---|---|---|---|---|
| Qwen2.5-1.5B | 64 | 57 [57-59] | 55 | 62.62 [62.61-62.62] | 62.63 |
| Qwen2.5-1.5B | 512 | 380 [379-381] | 374 | 61.85 [61.84-61.85] | 61.86 |
| Llama-3.2-1B | 66 | 65 [63-65] | 56 | 80.07 [80.06-80.07] | 80.08 |
| Llama-3.2-1B | 512 | 232 [232-233] | 226 | 79.23 [79.23-79.24] | 79.24 |

Raising the clocks costs 2 to 9 ms before the first token. Decode is the same.

### Linux control boots and void runs

**The limits** (1.5 % for the first token, 0.5 % for decode, 1 % for energy) come from
the measurement of the earlier build. One Linux boot before its five SLM-OS boots
and one after them were compared with the five Linux boots of the day before. The
largest deviations were 1.24 %, 0.13 % and 0.45 %, and the limits were set above them.
The first-token limit had been 0.5 % in the method written beforehand and was raised
after those boots ([tables][gs-after]). For the new measurement all three were fixed
before the first run.

**The control boot failed one limit, so the second Linux set replaced the first.** Five
Linux boots ran first, between 01:41 and 07:51 (UTC) on 2026-12-24, and SLM-OS's
boots followed. After the second of those a Linux control boot repeated all 28 Linux
figures. 27 were within the limits. llama.cpp's energy per token on Llama was not:
0.3865 against 0.3825 J, +1.03 % at a limit of 1 %. By the rule written beforehand, four
more Linux boots followed, and the five of that session, the control boot included,
replaced the first five for every figure. **The trigger was marginal, and the replacement
raises SLM-OS's energy lead**, by 0.7 to 0.9 percentage points. Both sets are published
([first set][fb-r1], [second set][fb-result]). Between them the medians moved by:

| Second set against the first | Largest difference |
|---|---|
| First token | -2.3 % (Ollama, Llama, 512 tokens); all others within 0.2 % |
| Decode | within 0.1 % |
| Energy, Qwen: llama.cpp / Ollama | +0.8 % / +0.9 % |
| Energy, Llama: llama.cpp / Ollama | +1.0 % / +0.9 % |

**Void boots.** A Linux boot is void if the board's over-current counter (`oc3`) goes
up during a run. That happened on three boots of each set, always in a Llama energy
run. Each void boot was replaced as a whole by a new one, whatever its figures were.
One more boot of the first set was lost when the lab host's network changed.

- The five counted boots of the second set are 1, 4, 6, 7 and 9. Boot 1 ran between
  SLM-OS's second and third boots, the others after its last.
- **SLM-OS cannot read this counter**, so an event during its boots would have gone
  unseen. This is a difference between the two sides. The counter rose only in Llama energy
  runs, in 6 of the 16 complete Linux boots, at a board power of 25.6 to 25.9 W. SLM-OS draws
  27.7 W in the same runs, so an unseen event there is at least as likely.
- **All 28 verdicts are the same in four ways of counting**: against either Linux set,
  with the void boots left out or counted ([tables][fb-results]).

**Power windows** with less than 90 % coverage are void too, because the outlet meter
sometimes stops reading for a few seconds. In the SLM-OS boots and the second Linux
set there were none. In the first set eleven were repeated on the same boot, nine of
them while the lab host's network was congested ([log][fb-log]).

### Benchmark from cold power-on boots only (#1541)

**Rule for GPU benchmarks: a cold power-on boot, then `clocks fixed`, then read
the clocks back.** In December SLM-OS decoded 6-10 % slower on some boots after a
warm reset from SD Linux than after a cold power-on
([#1541](https://github.com/SLM-OS/SLM-Operating-System/issues/1541)). Those boots
were on jetson-nano-1.

On jetson-nano-2 it did not appear: after five warm resets Qwen decoded at the
cold rate, one of them with December's source and one right after llama.cpp had
run at Linux's highest clocks ([evidence][gs-warm]).

**On jetson-nano-1 the warm boot was slower again**, by 3.1 %, with the same image
on both boots (`2f58a9ae`). One boot each, so this is a pointer, not a
measurement ([evidence][gs-n1]):

| jetson-nano-1, 2026-12-23, one boot each | Cold power-on | Warm reset from SD Linux |
|---|---|---|
| Reset source in the boot log (`rst_source`) | 0x0 | 0xb |
| Qwen decode, 64-token prompt, median of runs 2 to 6, tok/s | 62.82 | 60.88 |
| Run 1 / run 15, tok/s | 62.70 / 62.81 | 60.90 / 60.87 |
| Clocks read back, `slm outcheck` | matched, PASS | matched, PASS |

The loss was constant over 15 runs, where December's grew from 6 to 10 %. The
clocks read back are the requested rates, not measured ones. SD Linux was in its
25W mode before the reset, with Ollama running and no model loaded; December's
power mode is not known. The cause is not known either, so #1541 stays open and
the rule stays.

### Older figures these replace

- **`2f58a9ae`, 2026-12-23, jetson-nano-2:** the "earlier build" columns above. This
  page showed them until 2026-12-24, beside `50548717` of 2026-12-22, the build before
  the four GPU speed changes ([tables of both][gs-after]). That build took 77, 567 and
  2325 ms to the first token on Qwen and 95, 747 and 6214 ms on Llama, and decoded at
  53.66 and 57.86 tok/s after the short prompts.
- **December, jetson-nano-1:** 53.92 tok/s (Qwen) and 57.12 tok/s (Llama), measured on
  2026-12-06/07 and 2026-12-08.

About the December figures:

- **The Llama figures of 2026-12-08 came from three warm resets**, so #1541 may
  have slowed them, and from a build that still split Llama 3 prompts into too
  many tokens ([#1486](https://github.com/SLM-OS/SLM-Operating-System/issues/1486)).
- Their raw data stay in the repository: Qwen boots [1][m-js1], [2][m-js2],
  [3][m-js3] and [Linux][m-jl]; Llama boots [1][m-jsl1], [2][m-jsl2],
  [3][m-jsl3] and [Linux][m-jl32b].

### Reproducing the Jetson figures

- **SLM-OS.** Build with the flags under *Build* above, deploy with
  `scripts/jetson-uefi-deploy.sh` (guide:
  [`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md)), put the GGUF
  under `\slmos\models` on the EFI system partition and power the board on from
  cold. Then in the shell: `clocks fixed`, `clocks` to read them back,
  `slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf`,
  `slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on`, and per run
  `slm reset 0` then `slm prompt 0 --raw --max 256 "<prompt>"`. The prompts are
  in `scripts/bench/prompts/`; `scripts/bench/slmos_shell.py` drives the shell
  over telnet.
- **Linux.** `scripts/bench/jetson-linux-llm.sh` holds the llama-server,
  llama-bench and Ollama commands; the [Linux manifest][m-jl] records how it was
  invoked, and its `env.txt` the power mode and clock snapshots.
  `scripts/bench/llm_http_bench.py` is the HTTP client.

## Output agreement with llama.cpp

Greedy outputs compared token by token against llama-server's greedy run, which
also recorded the top-2 log-probabilities (`scripts/bench/agree.py`). "Agree" is
the number of reference tokens matched byte for byte before the first
divergence. The margin is top-1 minus top-2 log-probability at that step; a
small margin means a near-tie. The Qwen rows are from D1 (SLM-OS boots
[1][m-js1], [2][m-js2], [3][m-js3]; [Linux][m-jl]). The comparison was not
repeated after the GPU speed changes of December 2026, which left SLM-OS's text
unchanged on the prompts measured then (p1 and the two long ones).

| Qwen2.5-1.5B pair | p1 | p2 | p3 |
|---|---|---|---|
| Ollama vs llama.cpp CUDA | 256/256 | 256/256 | 256/256 |
| SLM-OS GPU vs llama.cpp CUDA | 49 (margin 0.161) | 82 (0.006) | 19 (0.035) |
| llama.cpp CPU on the Pi 5 vs llama.cpp CUDA | 55 (0.032) | 111 (0.012) | 19 (0.035) |

| Llama-3.2-1B pair | p1 | p2 | p3 |
|---|---|---|---|
| Ollama vs llama.cpp CUDA | 256/256 | 256/256 | 256/256 |
| SLM-OS GPU vs llama.cpp CUDA, after #1486 (prompts tokenized as llama.cpp's) | 249 (margin 0.049) | 25 (0.049) | 244 (0.039) |
| SLM-OS GPU vs llama.cpp CUDA, after #1468, before #1486 (68-token prompts) | 249 (0.049) | 65 (0.023) | 26 (0.010) |

| SmolLM2-135M pair | p1 |
|---|---|
| SLM-OS CPU (Jetson and Pi 5) vs llama.cpp CUDA, with the kernels of #1544 | 4 (0.095) |
| SLM-OS CPU (Jetson and Pi 5) vs llama.cpp CUDA, D1 build | 13 (0.162) |
| llama.cpp CPU on the Pi 5 vs llama.cpp CUDA | 13 (0.162) |

- **With the NEON kernels of #1544 SmolLM2 leaves llama.cpp's text earlier**, at
  the fifth token instead of the fourteenth: it writes " fundamental" where
  llama.cpp picks " feature". llama.cpp ranks the two first and second, 0.095
  apart with CUDA and 0.017 on the Pi 5's CPU, so this is a near-tie. The new
  kernels round activations to 8 bits, which the D1 build did not do for these
  weight types; that is the probable cause ([evidence][m-1544]).
- SLM-OS diverges from llama.cpp only at low-margin steps (0.006 to 0.16). On p3
  llama.cpp's own CPU build diverges at the same step with the same margin.
- On p1 SLM-OS flips at margin 0.161, a step llama.cpp's CPU build passes. So
  SLM-OS's numerical distance from llama.cpp CUDA is larger than llama.cpp's own
  CPU-to-CUDA distance. This is ordinary numerical difference (SLM-OS keeps
  activations in FP16, [ADR 0004](adr/0004-fp16-activations.md)), not a defect
  shown by this test, but "matches llama.cpp" would be too strong.
- **Llama-3.2-1B, after #1486** ([SLM-OS][m-tok1486], [Linux][m-jl32b]):
  SLM-OS now tokenizes the three prompts to llama.cpp's 66 tokens (the same
  ids: the host tokenizer corpus, `docs/testing.md`; the board's `slm stats`
  prints `tokens_in=66`), so both sides decode from the same input. Every
  divergence is at a low margin (0.039 to 0.049); the smallest margin SLM-OS
  passes before a divergence is 0.008 (p1). The p1 output is byte-identical to
  the run before the fix; p2 diverges earlier (step 25, was 65) and p3 much
  later (step 244, was 26). The reference is the same llama-server recording
  as before (jetson-nano-1, llama.cpp 1579b025, whose tokenizer was always
  right); SLM-OS ran one boot on jetson-nano-2 (image built at 9268e24a,
  whose `runtime/` and `kernel/` equal commit 1ffa6c0e of PR #1494), with
  D1's commands. One boot, not D1's three: the earlier three boots gave the
  same counts on every boot. No llama.cpp CPU run was made for Llama, so
  there is no CPU-to-CUDA baseline for these margins.
- **Llama-3.2-1B, before #1486** ([SLM-OS boots 1][m-jsl1], [2][m-jsl2],
  [3][m-jsl3]): the same counts on all 3 boots, every divergence at a low
  margin (0.010 to 0.049), but for slightly different inputs: SLM-OS split
  Llama 3 prompts with GPT-2's rule (68 tokens for p1 against llama.cpp's 66;
  [#1486](https://github.com/SLM-OS/SLM-Operating-System/issues/1486)).
- For Qwen2.5-1.5B (D1), on the board, `slm outcheck 0` (the GPU program against SLM-OS's own CPU path,
  16 steps) passed on all 3 boots, and `slm gpu opcheck 0` (each GPU op against
  its CPU reference), run on boots 2 and 3 only, reported 0 failures on both. `slm gpu golden`
  printed zero attempts in this campaign and gives no result.

## Llama-3.2-1B against Linux (Jetson)

Llama-3.2-1B is in the [tables above](#language-model-inference-against-linux-jetson)
with Qwen2.5-1.5B: the same board, boots, clocks and method, with the Llama 3
prompt files in `scripts/bench/prompts/llama32/`. In short:

- **Decode is 19 to 20 % faster than llama.cpp and Ollama** at all three prompt lengths:
  80.15, 79.31 and 76.33 tok/s after 66, 512 and 2048 tokens. In December SLM-OS
  was 15 % slower than llama.cpp on the short prompt.
- **Long contexts slow it little.** After a 2048-token prompt it keeps
  95 % of its short-prompt speed, as llama.cpp does (95 %). The build before the four
  GPU speed changes kept 59 %.
- **The first token comes earlier than llama.cpp's after 512 and 2048 tokens**, 172 and
  725 ms against 201.8 and 816.7 ms, **and later after the 66-token prompt**, 44 ms
  against 41.4 ms. Of [22 lengths](#first-token-at-other-prompt-lengths) it is earlier at
  19, later at 66 and 80 tokens, and at 96 nothing is claimed.
- **Energy per token is 9.1 % below llama.cpp's and 8.4 % below Ollama's**, or 8.2 and
  7.6 % against the first Linux set
  ([Energy per token at matched clocks](#energy-per-token-at-matched-clocks)).
- **The decode drift of December did not appear:** the last run of each series is
  within 0.1 % of the first counted one in the median over the boots.
- Prompt token counts now match llama.cpp's (66 on the board, `slm stats`), since
  the tokenizer fix of
  [#1486](https://github.com/SLM-OS/SLM-Operating-System/issues/1486).

## Other models, the CPU path and the Pi 5

| Model or path | SLM-OS | llama.cpp on the same board | Manifest |
|---|---|---|---|
| Llama-3.2-1B-Instruct Q4_K_M, GPU program (Jetson) | D1: **output wrong from the first token** (`slm outcheck` FAIL at step 0, CPU top-2 margin 4.4; [#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431)), so its D1 speed (57.9 tok/s) supports no claim. Fixed since (#1431, #1468): 80.15 tok/s decode on 2026-12-24, [Llama-3.2-1B against Linux](#llama-32-1b-against-linux-jetson) | CUDA: tg256 69.4 tok/s, TTFT 41.1 ms (D1) | D1: [SLM-OS][m-js1], [Linux][m-jl32]; now: [tables][fb-result] |
| Llama-3.2-1B, CPU path (Jetson) | correct output; 0.474 tok/s, TTFT 142.5 s (n=5, **[below method]**: 1 boot) | `-t 1` 5.82 tok/s; `-t 6` 29.5 tok/s | same |
| SmolLM2-135M-Instruct Q4_K_M, GPU | **no GPU program**: hidden size 576 is not a multiple of 256, so `--gpu auto` runs the CPU path | CUDA: tg256 197.5 tok/s | [Linux][m-jlsmol] |
| SmolLM2-135M, CPU path, one thread (Jetson) | With the kernels of #1544 (**[below method]**: 1 boot): **31.67 tok/s** over 256 tokens (n=3), 36.65 over 16 (n=5), TTFT 1.65 s; D1: 2.744 tok/s over 16, TTFT 22.9 s (n=15, 3 boots). Decode slows as the context grows | `-t 1` 40.6 tok/s over 128 tokens | SLM-OS: [#1544][m-1544], D1 Jetson boots [1][m-js1], [2][m-js2], [3][m-js3]; [Linux][m-jlsmol] |
| Qwen2.5-1.5B, CPU path, one thread (Jetson) | **3.10 tok/s**, TTFT 20.5 s (n=5, **[below method]**: 1 boot) with the kernels of #1544; D1: 0.395 tok/s [0.395-0.396], TTFT 160.8 s (n=6) | `-t 1` 4.80 tok/s (decode); `-t 6` 23.45 tok/s | SLM-OS: [#1544][m-1544], D1 Jetson boots [1][m-js1], [2][m-js2], [3][m-js3]; [Linux][m-jl] |
| Qwen2.5-1.5B on the Pi 5 | **does not run** (see below) | `-t 4`: tg128 10.75 tok/s (board thermally throttled) | [Linux][m-pl] |
| SmolLM2-135M, CPU path, one / two / three (SLM-OS's default) / four threads (Pi 5, active cooler, 27 W supply) | **45.08 / 69.43 / 85.38 / 86.38 tok/s**, TTFT 1401 / 919 / 785 / 773 ms (n=4 / 5 / 4 / 4 cold boots, 2026-12-25, commit `4e526d56c`) | llama-server `-t 1` to `-t 4` **46.26 / 70.96 / 86.04 / 82.86 tok/s**, TTFT 847 / 438 / 300 / 237 ms without tokenizing (n=5 cold boots) | [evidence][m-p5c] |
| The same, one thread, bare chip without heatsink or fan (Pi 5, 27 W supply) | 44.87 ± 0.44 tok/s, TTFT 1413 ms (n=5 cold boots, 2026-12-24, commit `4e526d56c`) | llama-server `-t 1` 46.45 ± 0.10 tok/s, TTFT 847 ms without tokenizing (n=5 cold boots) | [evidence][m-p5f] |
| SmolLM2-135M, CPU path, one thread (Pi 5), earlier builds, on a 15 W charger | 33.70 tok/s, TTFT 1.5-1.6 s (n=5 cold boots, 2026-12-20) at 2.4 GHz; 21.34 tok/s, TTFT 2.37 s (n=5 cold boots) at 1.5 GHz; D1: 1.470 tok/s, TTFT 40.7 s (n=5, **[below method]**: 1 boot) | llama-server `-t 1` 46.40 tok/s; llama-bench `-t 1` 52.7, `-t 4` 75.4 tok/s (all at 2.4 GHz; four threads throttled) | [2.4 GHz][m-1544c], [1.5 GHz][m-1544], [D1 SLM-OS][m-ps], [Linux][m-pl] |
| MNIST CNN, CPU ONNX engine (`model bench mnist 200`) | Jetson 1970 µs [1959-2004] (n=9, 3 boots); Pi 5 3537 µs (n=7, **[below method]**: 2 boots) | ONNX Runtime, same model: Jetson 158.9 µs one thread, 87.0 µs default; Pi 5 136.0 / 68.5 µs | SLM-OS: Jetson boots [1][m-js1], [2][m-js2], [3][m-js3], [Pi 5][m-ps]; ONNX Runtime: [Jetson][m-jl] (`ort-mnist.txt`), [Pi 5][m-pl] (`ort-mnist.txt`) |

- **D1's GPU results cover Qwen2.5-1.5B only.** Llama-3.2-1B's GPU program was
  wrong during D1 and was fixed afterwards (#1431, #1468). The current GPU
  figures of both models are from 2026-12-24
  ([Language-model inference](#language-model-inference-against-linux-jetson)).
- **On the Pi 5 the CPU path decodes about as fast as llama.cpp, but its first token
  takes 1.65 to 3.27 times as long** (one to four threads, 2.4 GHz; decode 2.6 to 2.9 %,
  2.2 % and 0.8 to 1.4 % slower with one to three threads, not shown as differences, and 4.1 to
  4.2 % faster with four;
  [below](#smollm2-135m-on-the-pi-5-against-llamacpp)). D1's build was 12 times
  slower on the Jetson for Qwen, and 32 times on the Pi 5. Three changes closed
  most of the Pi 5 gap, two of
  [#1544](https://github.com/SLM-OS/SLM-Operating-System/issues/1544) and one of
  [#1633](https://github.com/SLM-OS/SLM-Operating-System/issues/1633):
  - **NEON kernels, 14.5 times faster** ([evidence][m-1544]). 89.5 % of
    SmolLM2's weights (Q5_0, Q8_0 and Q6_K) had none, and the existing Q4_K
    kernel loaded its vectors byte by byte.
  - **The clock, 1.58 times faster** ([evidence][m-1544c]). SLM-OS used to stay
    at the firmware's 1.5 GHz and now asks for 2.4 GHz while a prompt runs.
    **Sustained decode:** a 10-minute single-thread decode held 2.4 GHz
    without throttling (peak 71.9 °C, 74.1 °C with an earlier build, still
    rising by 0.2 to 0.4 °C per minute at the end; the room temperature was
    not recorded). The firmware starts throttling at about 80 °C, so a longer
    run or a warmer room may throttle.
  - **NEON for the rest of the forward pass, 1.31 times faster**
    ([evidence](evidence/neon-rest-1633/README.md)). Attention, SiLU, softmax,
    the norms and RoPE were still scalar; with their kernels pi-5-1 decodes at
    43.8 tok/s instead of 33.4.
- **Several threads on the Pi 5** (SmolLM2,
  [#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170)). Three are
  the default. On pi-5-1 with a 27 W supply one to four threads decoded at
  43.70 ± 0.53, 67.96 ± 0.96, 85.98 ± 0.40 and 86.04 ± 1.10 tok/s (five cold
  boots; [evidence](evidence/cpu-par-1170/pi-5-1-27w/README.md)). llama.cpp was
  not run on that board; the comparison is from pi-5-2
  ([below](#smollm2-135m-on-the-pi-5-against-llamacpp)). An earlier pair of images on
  pi-5-2, with a 15 W charger, gave 66.15 ± 1.59 tok/s with two threads against
  44.25 ± 0.31 with one (five cold boots each;
  [evidence](evidence/cpu-par-1170/speed-pi-5-2/README.md)). Most of the spread
  is delays of 0.1 s while the clock governor waits for a slow firmware reply.
  They occur in every setting, `main` included, but were more frequent with two
  threads on three of the five boots; the cause is not known
  ([#1732](https://github.com/SLM-OS/SLM-Operating-System/issues/1732)). Without
  decode delays it is 68.23 against 44.50, 1.53 times. pi-5-1 gave 67.87 ± 1.14
  against 44.35 ± 0.53, 1.53 times (four cold boots each;
  [evidence](evidence/cpu-par-1170/pi-5-1-after-reseat/README.md)). With one
  thread the change costs 0.5 % on pi-5-2 and 1.6 % on pi-5-1, on requests
  without a delay. The energy per token on pi-5-1 with the 27 W supply was
  0.2513, 0.1941, 0.1778 and 0.1876 J with one to four threads, on one boot. The
  boards are not comparable in energy: pi-5-2 took 0.1603 J with one thread as a bare chip, and why
  pi-5-1 draws so much more was not looked into. On a
  15 W supply the board reported under-voltage with three and four
  ([preliminary run](evidence/cpu-par-1170/preliminary-pi5/README.md)).
- **Several CPUs on the Jetson, a check of one boot, below method:**
  Qwen2.5-1.5B decoded at 3.35 tok/s with one thread, 5.93 with two, 10.06 with
  four and 14.81 with six (n=3 prompts of 64 tokens each), with the same text
  ([evidence](evidence/cpu-par-1170/jetson/README.md)). The default there is
  still one thread. Power was not measured.
- **No CPU prefill comparison exists** on the Jetson: the llama.cpp `-ngl 0`
  runs used the CUDA build, which offloads prompt evaluation to the GPU, so only
  their decode figures are CPU figures.
- **ONNX Runtime is 12 to 26 times faster** than SLM-OS's CPU ONNX engine on
  MNIST with one thread, and 23 to 52 times faster with its default thread
  count. The Pi 5 MNIST figure being slower than the Jetson's is not explained
  yet.
- **Qwen2.5-1.5B does not run on the Pi 5.** The Pi has no firmware model
  delivery (that is the Jetson's UEFI path,
  [ADR 0002](adr/0002-uefi-model-delivery.md)), its 512 MB weight pool is
  smaller than the model's 1065 MB of weights, and uploading over the network
  stalls ([#1425](https://github.com/SLM-OS/SLM-Operating-System/issues/1425)).
- The Pi OS Qwen run reached 84 °C and reported throttling, so it understates an
  actively cooled Pi 5.

### SmolLM2-135M on the Pi 5 against llama.cpp

Measured on 2026-12-25 (UTC) on pi-5-2 **with an active cooler, its fan at full speed on
both sides, on a 27 W supply**: SLM-OS at commit `4e526d56c`, llama.cpp `1579b025`'s
llama-server on Raspberry Pi OS, a 64-token prompt and 256 generated tokens, greedy, up to
2.4 GHz on both sides. Five cold boots per side, alternating, each with one to four
threads; mean ± sd over the boots. Every boot started its load at 31 to 32 °C; none
reported throttling, and the highest temperature was 59.8 °C ([evidence][m-p5c]).
llama.cpp has n = 5 in every row; SLM-OS has 4, 5, 4 and 4 with one to four threads.

| Threads | Measure | SLM-OS | llama.cpp | SLM-OS / llama.cpp | Difference shown |
|---:|---|---:|---:|---:|---|
| 1 | Decode, tok/s | 45.08 ± 0.16 | 46.26 ± 0.26 | 0.974 | no |
| 1 | First token, each side's own timer, ms | 1401 ± 13 | **847 ± 2** | 1.65 | yes |
| 1 | Energy per token at the wall, J | 0.1818 ± 0.0009 | **0.1624 ± 0.0003** | 1.12 | yes |
| 2 | Decode, tok/s | 69.43 ± 1.18 | 70.96 ± 0.07 | 0.978 | no |
| 2 | First token, ms | 919 ± 14 | **438 ± 1** | 2.10 | yes |
| 2 | Energy per token, J | 0.1457 ± 0.0016 | **0.1280 ± 0.0005** | 1.14 | yes |
| 3 (SLM-OS's default) | Decode, tok/s | 85.38 ± 2.28 | 86.04 ± 0.18 | 0.992 | no |
| 3 | First token, ms | 785 ± 7 | **300.4 ± 0.3** | 2.61 | yes |
| 3 | Energy per token, J | 0.1383 ± 0.0015 | **0.1202 ± 0.0005** | 1.15 | yes |
| 4 | Decode, tok/s | **86.38 ± 0.17** | 82.86 ± 0.09 | 1.042 | yes |
| 4 | First token, ms | 773 ± 12 | **236.7 ± 0.5** | 3.27 | yes |
| 4 | Energy per token, J | 0.1467 ± 0.0003 | **0.1298 ± 0.0005** | 1.13 | yes |

"Difference shown" follows a rule set before the boots: the values of the boots don't
overlap, Welch's p is below 0.01, and the means differ by at least 3 %.

- **Decode with one to three threads: no difference shown, but one thread sits at the
  3 % limit.** SLM-OS was slower with one thread in every way of counting, by 2.4 % (slow
  firmware replies taken off, three boots) to 3.1 %.
  One llama.cpp boot (c5) ran 1.4 % slower with one thread than the other four, for an unknown
  reason. It stays in, as the method says; with that boot left out and every SLM-OS
  window counted, the difference is 3.1 % and would count as shown.
- **The first token is where SLM-OS is clearly behind, and more threads help it less.**
  From one to four threads it falls from 1401 to 919, 785 and 773 ms, llama.cpp's from
  847 to 438, 300 and 237 ms. Why is not known and is tracked in
  [#1849](https://github.com/SLM-OS/SLM-Operating-System/issues/1849). SLM-OS's timer
  includes tokenizing, which llama-server's leaves out; llama.cpp's client on the board
  saw 1.3 to 1.5 ms more than its server.
- **The fan's power, about 1.0 W, is in every energy figure of both sides.** SLM-OS doesn't
  drive the fan, so it runs at full speed; on Raspberry Pi OS it was held there. Raspberry
  Pi OS as it comes would run it slower or not at all, so its energy in everyday use is
  lower by up to that watt.
- **Two rule changes after data had been seen, without independent confirmation.** Slow
  firmware replies of about 0.1 s
  ([#1732](https://github.com/SLM-OS/SLM-Operating-System/issues/1732)) are in SLM-OS's
  figures. They are also counted on the console, and a boot whose two counts agree is
  confirmed. How they are counted was changed after the first SLM-OS boot (k1) and again
  after the second (k2), and the counted figures rest on these two. Of the three later
  boots, k4 is confirmed, but would be without the changes too; k3 and k5 are not, by one
  reply each.
- **The three windows not counted are the slowest SLM-OS ones of their thread count,** one
  each with one, three and four threads, so leaving them out favours SLM-OS. An unconfirmed boot is
  judged on its times as measured, and there slow replies look like a slowdown. **With every
  completed SLM-OS window,** nothing dropped (n = 5 each), decode is 44.94, 69.43, 84.84 and
  86.26 tok/s: 2.9, 2.2 and 1.4 % slower than llama.cpp with one to three threads and 4.1 %
  faster with four. Every verdict in the table stays the same.
- **Under the rule as it was before the boots** only k4 is confirmed, and SLM-OS has 3, 3, 2
  and 4 windows. Decode is then 2.4 and 1.0 % slower with one and two threads, 1.5 % faster
  with three and 4.2 % faster with four, again with the same verdicts in the table. The changes moved
  the decode figures against SLM-OS, not for it.

**One thread on the bare chip,** without heatsink or fan, same board, supply and builds,
2026-12-24, five cold boots per side ([evidence][m-p5f]). Its energy is not comparable
with the table above, which includes the fan:

| Threads | Measure | SLM-OS | llama.cpp | SLM-OS / llama.cpp | Difference shown |
|---:|---|---:|---:|---:|---|
| 1 | Decode, tok/s | 44.87 ± 0.44 | **46.45 ± 0.10** | 0.966 | yes |
| 1 | First token, each side's own timer, ms | 1413 ± 7 | **847 ± 2** | 1.67 | yes |
| 1 | Energy per token at the wall, J | 0.1603 ± 0.0014 | **0.1422 ± 0.0007** | 1.13 | yes |

- **Why only one thread:** on the bare chip llama.cpp's last requests with two threads
  became up to 2.7 % slower at about 80 °C, in both boots tried, and four threads reached
  the firmware's temperature limit (81.8 °C) in about a minute. The slowdown with two
  threads set no throttle flag and its cause is not proven; it is treated as throttling, and
  both runs were discarded, by a rule added after the first of the two boots had been seen.
- **Boots:** one SLM-OS boot was void, because the board never cooled into the start
  band, and was replaced. Another counts only because confirmed slow replies are taken
  off before a window is checked for a step; without it SLM-OS's mean is 45.03 tok/s.
- **The sides ran about eight hours apart,** not alternating.

## What runs where

Status on `main` at the D1 commit. The per-capability fact sheets
([`fact-sheets/README.md`](fact-sheets/README.md)) carry the full matrix and the
reasons for every gap.

| Capability | QEMU ARM64 | Raspberry Pi 5 | Jetson Orin Nano | x86-64 (QEMU, bare-metal PC) |
|---|---|---|---|---|
| Boot to shell | ✅ | ✅ SD card | ✅ UEFI-direct only ([ADR 0018](adr/0018-jetson-uefi-direct-only.md)) | ✅ GRUB Multiboot2 |
| SMP, hardware-timer preemption | ✅ 4 cores | ✅ 4 cores | ✅ 6 cores, 2 clusters | ✅ |
| Networking | ✅ virtio-net | 🟡 MACB: DHCP and shell work, bulk traffic collapses (#1425) | ✅ USB Ethernet (usb0) and the onboard RJ45 (RTL8168H on PCIe) | 🟡 virtio-net in QEMU; no driver for the PC's NIC ([#243](https://github.com/SLM-OS/SLM-Operating-System/issues/243)) |
| Persistent storage | ❌ RAM-backed | ✅ since 2026-12-16 ([#1551](https://github.com/SLM-OS/SLM-Operating-System/issues/1551)): `/mnt/files` is on the SD card ([`filesystem.md`](filesystem.md#what-survives-a-reboot)). At the D1 commit it was RAM-backed, and only the policy autoload store and staged kernels used the card | ❌ RAM-backed; models read from the ESP at boot | ❌ RAM-backed |
| Generative SLM, CPU path | ✅ small models (1 GB guest RAM; not measured in D1) | 🟡 SmolLM2-135M measured; Qwen2.5-1.5B does not fit | ✅ Qwen2.5-1.5B, Llama-3.2-1B, SmolLM2-135M | 🟡 SSE, not the primary target |
| Generative SLM, GPU | — | — | ✅ Qwen2.5-1.5B (one GPU program for the whole forward pass); Llama-3.2-1B since #1431 | ❌ blocked ([#185](https://github.com/SLM-OS/SLM-Operating-System/issues/185)) |
| Camera | — | — | ✅ IMX219 | — |
| Learned-policy framework (trained models only with `AI_WEIGHTS=real EVICTION_MODELS=ON`) | ✅ (`AI_SCHED=ON`) | ✅ framework on by default | ✅ framework on by default; MLPs can run on the GPU | ✅ (`AI_SCHED=ON`) |
| Hailo-8L NPU (Pi 5 AI HAT+) | — | ❌ inference never completes; [shelved](hailo.md) | — | — |

Camera and the RJ45 work on main but were not re-measured in D1 (the RJ45 of
jetson-nano-1 has no cable).

## Learned kernel policies

SLM-OS makes its scheduling and page-eviction policies pluggable and ships
learned ones beside classical ones. The research question is whether a learned
policy does better than a classical one inside a kernel. For eviction the
answer, for the shipped models, is no: they lose to simple policies away from
their training scenarios. For scheduling the measurements cannot separate the
policies from noise.

**Which build carries trained models.** Only images built with
`AI_WEIGHTS=real EVICTION_MODELS=ON`. Default builds carry synthetic scheduler
weights (`AI_WEIGHTS ?= synthetic`) and no eviction models
(`EVICTION_MODELS ?= OFF`). Even in a "real" build the PPO scheduler actor is
synthetic: no trained PPO weights exist. Models in the D1 image
([manifest][m-x3]):

| Model | Size |
|---|---|
| Scheduler MLP (`ai_mlp`) | 132,010 parameters (528,040 bytes FP32) |
| Scheduler PPO actor (`ai_ppo`) | 132,010 parameters, synthetic |
| Eviction MLP (`mlp`) | 4,417 parameters (4,417 bytes INT8 on the CPU; 17,668 bytes FP32 for the GPU) |
| Eviction XGBoost (`xgboost`) | 16 trees, 809 splits, compiled to code |

### Eviction quality

The eviction figures come from the eviction benchmark review of 2026-12-14
([eviction-review-1][evr]), not from D1. It tested the shipped policies and
weights, unchanged, against simple ones with a method fixed before any result
was seen:

- held-out and out-of-distribution results are reported apart from
  in-distribution ones;
- a policy is called **better** or **worse** only where a 95 % interval of
  its fault-rate difference against the best simple policy excludes zero;
- the best simple policy at each point is the one with the lowest mean fault
  rate among lru, lfu, arc, arc_ref (ARC as published), clock, random,
  first_candidate and load_mru ("evict the newest load");
- differences are paired by seed (or trace) within each point; the
  Bonferroni column repeats the test at 0.05 divided by the number of
  comparisons in the set (60 for the literature families, 32 for the
  page-sim instances);
- the lru, lfu, clock, arc_ref, load_mru and Bélády results were checked
  against an independent simulator (2,952
  comparisons, 0 mismatches, [check][evr-chk]);
- the replays ran on the host, through the kernel's own replay code
  (`runtime/src/mm/weight_cache.rs`, real `model_mem` pools and each
  policy's real `select_victim`), with a 64-block weight pool and a
  32-block workspace pool.

Terms used below: the **learned** policies are XGBoost and the MLP, and
**CACHEUS** is the shipped ensemble over those two. The **SLM heuristic**
is a classical policy, shown for reference; it is not in the best-simple
pool, and in the replay it behaves as LRU. A literature family has three
**points** (three values of its parameter: loop length, scan size, Zipf
skew, phase length or tenant mix), each with 10 seeds.

Commands, builds, boards and seeds for every run are in the
[evidence manifest][evr-m].

**Result: as shipped, learned eviction does not beat simple eviction.** Out
of distribution XGBoost, the MLP and CACHEUS each fault more than the best
simple policy at every point. On hot_swap and gpu_contention, the scenarios
left out of the training rows, no difference is shown in the pooled
comparison. In distribution they win four scenarios, all of them scenarios
the winning model was trained or tuned on. The older
"7 of 8 against LRU, LFU and ARC" result was measured on the training traces
themselves.

Mean difference in fault rate against the best simple policy (learned minus
best simple; negative = fewer faults), pooled over each split, 95 % interval
over traces ([analysis][evr-an]):

| Split | Traces | Best simple, mean | XGBoost | MLP | CACHEUS | SLM heuristic | Bélády (optimum) |
|---|---|---|---|---|---|---|---|
| Out of distribution: loops, scans, Zipf, phase shifts, mixed working sets (5 families × 3 points × 10 seeds) | 150 | 0.370 | +0.259 [+0.230, +0.287] | +0.156 [+0.127, +0.184] | +0.259 [+0.230, +0.287] | +0.227 [+0.187, +0.266] | −0.058 [−0.067, −0.049] |
| Fresh instances of the other six scenarios (10 new seeds each, parameters jittered, none equal to a training trace) | 60 | 0.465 | +0.020 [−0.004, +0.043] | +0.072 [+0.020, +0.123] | +0.019 [−0.005, +0.043] | +0.290 [+0.223, +0.358] | −0.050 [−0.064, −0.035] |
| hot_swap and gpu_contention, left out of the training rows, fresh instances | 20 | 0.669 | −0.007 [−0.020, +0.005] | −0.000 [−0.000, +0.000] | −0.006 [−0.017, +0.005] | +0.083 [+0.069, +0.098] | −0.076 [−0.103, −0.048] |

XGBoost and CACHEUS have identical cells in the first row: out of
distribution CACHEUS follows its XGBoost expert. The third row is held out
only for the MLP: XGBoost's tree count (16 of 200)
was chosen on all eight scenarios, and CACHEUS's learning rate, window and
expert pool were swept over hot_swap and gpu_contention too
([review §2.3][evr]). In the second row, adversarial and multimodel_skew are
out of distribution for the MLP, whose training data predates both. The
headroom under this comparator is small: Bélády's optimum is only 0.050 to
0.076 below the best simple policy in the in-distribution rows and 0.058 out
of distribution, on average, so no policy could gain more than that on
average.

Verdicts per point at 95 % (better / no difference shown / worse), and how
many survive the Bonferroni correction:

| Policy | Literature families (15 points) | Page-sim scenarios, fresh instances (8) | Surviving Bonferroni |
|---|---|---|---|
| XGBoost | 0 / 0 / 15 | 3 / 3 / 2 | worse on 14 of 15 points; better on 2 scenarios |
| MLP | 0 / 0 / 15 | 2 / 5 / 1 | worse on 12 of 15 points; better on 1 scenario |
| CACHEUS | 0 / 0 / 15 | 3 / 2 / 3 | worse on 14 of 15 points; better on 2 scenarios |
| SLM heuristic (classical) | 0 / 0 / 15 | 0 / 0 / 8 | worse on 15 of 15 points |

For the MLP the eight page-sim scenarios mix three regimes: two held out
(hot_swap, gpu_contention: no difference shown on either), two out of
distribution (adversarial: no difference; multimodel_skew: worse) and four
trained (better on burst_load and mixed_priority, no difference on the
other two).

The four in-distribution wins, with the gain as a share of the best simple
policy's fault rate, at the point estimate and at the interval's end nearest
zero:

| Scenario | Best simple (fault rate) | Policy | Gain | Absolute | Survives Bonferroni | Held out for this policy |
|---|---|---|---|---|---|---|
| burst_load | random (0.403) | XGBoost, MLP, CACHEUS | 17.4-17.8 % (8.9-9.0 %) | about 7 points | yes | no |
| adversarial | load_mru (0.235) | XGBoost, CACHEUS | 3.4-3.5 % (2.5 %) | 0.8 points | yes | no |
| hot_swap | first_candidate (0.675) | XGBoost, CACHEUS | 3.6-4.2 % (1.4-1.9 %) | 2.4-2.8 points | no | no (used to choose XGBoost's tree count; CACHEUS tuned on it) |
| mixed_priority | first_candidate (0.536) | MLP | 0.24 % (0.06 %) | 0.13 points | no | no |

What these show:

- **Out of distribution the learned policies lose everywhere,** in some
  places to random eviction: on Zipf (α = 1.0) XGBoost faults on 0.770 of
  accesses against random's 0.484, and on the phase family (P = 3000) the MLP on
  0.972 against random's 0.584 ([analysis][evr-an]).

Measured behaviour, defects and candidate causes, kept apart:

- **Measured: the MLP behaves as "evict the most recently loaded block".**
  It picks that block in 99.7 % of its decisions on the page-sim instances
  and in 100 % on the real traces below. Its top score is almost never tied
  (1 of 596,231 decisions), so the choice comes from its scores, not from
  falling through to the first candidate ([decision audit][evr-ld]). Which
  input drives it was not isolated; the review points to `time_since_load`.
  Whether the rule was learned from loop-shaped training traces or follows
  from the zeroed inputs is not known.
- **Measured: a trivial policy matches it.** `first_candidate` evicts candidate 0, and
  under the first-fit allocator, once the pool is full, candidate 0 is the
  block loaded last. On five of the eight scenarios the MLP's mean fault rate
  is within 0.0005 of first_candidate's.
- **Measured: on multimodel_skew XGBoost, the MLP, CACHEUS and the SLM
  heuristic are all worse than LFU,** and the MLP faults on 98 % of
  accesses.
- **Defect, candidate cause: the models never see 8 of their 27 inputs.** Features 19-26 are fixed at
  0 in the kernel's feature extractor in every SLM-OS build
  (`runtime/src/mm/eviction/features.rs:416-423`); the models were trained
  with them populated. The replay also gives every block the same priority
  and no GPU mapping, so mixed_priority and gpu_contention lose the property
  they are named for. Every kernel-side eviction figure in the project has
  the first gap. The review cannot say how the same models would do with
  every feature populated, so how much of the loss this gap explains is not
  known.
- **Defect: candidate order leaks into XGBoost's choice.** Its top score is tied in
  22 % of in-distribution decisions and a tie goes to the first candidate;
  shuffling the candidate list moves its fault rate by up to 30 points on one
  trace ([#1527](https://github.com/SLM-OS/SLM-Operating-System/issues/1527)).
  The shipped `arc` sees only faults and keys its ghost lists on slot ids, so
  in the replay it is not ARC as published
  ([#1528](https://github.com/SLM-OS/SLM-Operating-System/issues/1528));
  `arc_ref` is the published algorithm.

Limits of the review, from its dissent section ([review §12][evr]):

- The best simple policy is chosen per point after the fact; a deployed
  system runs one policy. Against LRU alone, the shipped default, XGBoost
  has the lower mean fault rate on every page-sim scenario except
  multimodel_skew. Out of distribution the review gives no pooled
  comparison against one fixed policy; its per-point tables show XGBoost
  below LRU on the loop and scan families and on one of the three mixed
  points, and above it on Zipf, phase and the other two mixed points.
  The review answers "does learning beat the best simple choice",
  not "does learning beat the default".
- `arc_ref` and `load_mru` are research baselines, not shipped policies.
- It measures the shipped models with the inputs the kernel gives them, so it
  cannot say how the same models would do with every feature populated.
- Intervals rest on 10 seeds per point and a t approximation.

**The eight embedded traces are the training traces.** `bench eviction-e2e`
replays eight traces built into the image. Six of page-sim's eight
generators draw no random numbers, and seven of the eight embedded traces are
byte-identical to a training trace ([overlap audit][evr-to]). The D1 run of
that bench (fault %, weight pool 128 MB, workspace 64 MB; identical on all
six boots: Jetson [1][m-js1], [2][m-js2], [3][m-js3], [Pi 5][m-ps]) is
therefore a training-set score (for the MLP on five of the eight: its
training data has no adversarial rows and predates multimodel_skew, and
gpu_contention matches no training seed. Here a training trace is a trace in
the generated training dataset; one of the MLP's five, hot_swap, is a
scenario whose rows were left out of its fitting), kept here because it is the figure the
project quoted before the review:

| Policy | single_inference | multi_model | hot_swap | burst_load | mixed_priority | gpu_contention | adversarial | multimodel_skew |
|---|---|---|---|---|---|---|---|---|
| lru (default; `slm` gives the same) | 79 | 82 | 75 | 54 | 86 | 72 | 100 | 75 |
| lfu | 79 | 82 | 75 | 54 | 86 | 72 | 100 | 50 |
| arc | 79 | 81 | 75 | 46 | 76 | 72 | 5 | 59 |
| first_candidate (trivial classical) | 55 | 69 | 69 | 66 | 56 | 66 | 4 | 51 |
| xgboost (learned) | 55 | 69 | 67 | 32 | 51 | 67 | 2 | 62 |
| mlp (learned) | 55 | 69 | 69 | 32 | 56 | 66 | 4 | 98 |
| cacheus (ensemble) | 55 | 69 | 67 | 32 | 50 | 67 | 2 | 59 |

The page-sim simulator gives some of the same cells differently (XGBoost on
multimodel_skew: 50.6 % in the simulator, 62.7 % in the kernel;
[#1530](https://github.com/SLM-OS/SLM-Operating-System/issues/1530)); D1's
simulator run is in its [manifest][m-pagesim]. The two are not mixed here.

**Real inference traces.** `slm trace` (#1526) recorded every weight-tensor
read and KV-cache access of a 96-token decode of Qwen2.5-1.5B and of
Llama-3.2-1B on jetson-nano-1 (CPU path, one prompt, sampler seed 1;
[capture log][evr-cap]). Each trace was replayed with both pools at 25, 50,
75 and 90 % of its distinct 2 MiB blocks: one trace per point, so no
intervals and no verdicts ([real-trace analysis][evr-real]).

- The MLP's fault rate equals load_mru's on all eight points.
- XGBoost is below the best simple policy on two of eight (Qwen at 50 %:
  0.456 against 0.486; at 90 %: 0.074 against 0.076) and above it on six, by
  up to 0.17. CACHEUS is below on one, the SLM heuristic on none.
- The best simple policy changes with the cache size: `arc` or `arc_ref`
  at 25 % (and `arc_ref` on Llama at 50 %), evict-newest (load_mru or
  first_candidate) everywhere else.
- **Caveat:** SLM-OS does not demand-page weights
  ([#980](https://github.com/SLM-OS/SLM-Operating-System/issues/980)). These
  are the access sequences a 2 MiB pager would be asked for, not faults that
  happened. Decode reads every weight once per token, so a decode trace is a
  loop by construction, which favours evict-newest; a prefill-heavy,
  multi-request or GPU trace could rank the policies differently.

**Decision cost and break-even.** `bench eviction-decide` (#1525) times
20,000 individual decisions per policy (5,000 at 256 candidates) over fixed candidate sets
([Jetson][evr-dj], [Pi 5][evr-dp]). p50 at 64 candidates, the weight pool's
size in the replay; the timer floor (32 ns on the Jetson, 19 ns on the Pi 5)
is included:

| Policy | jetson-nano-1 | pi-5-2 |
|---|---|---|
| first_candidate | 32 ns | 19 ns |
| lru | 96 ns | 148 ns |
| lfu | 96 ns | 204 ns |
| arc | 1.50 µs | 2.89 µs |
| slm | 1.89 µs | 3.56 µs |
| xgboost | 18.1 µs | 31.6 µs |
| mlp | 18.1 µs | 31.7 µs |
| cacheus | 37.3 µs | 65.0 µs |

A fault was costed as the fill of one 2 MB block: a RAM copy takes 1.22 ms
on the Jetson and 2.80 ms on the Pi 5 (p50), and a read through littlefs
over RAM 5.23 ms on the Pi 5. Each eviction serves one fault, so a learned
policy pays for itself only if it cuts faults by at least
1 − (fill + d_simple) / (fill + d_learned) ([break-even][evr-be]), where
d_simple is the cheapest of first_candidate, lru and lfu. At 64 candidates,
the weight pool's size in the replay, that is 1.1-1.5 % for XGBoost and the
MLP and 2.3-3.0 % for CACHEUS; at 256 candidates it rises to 5.3-7.3 % and
10.3-13.8 %. The measured wins against the 64-candidate thresholds:

- burst_load clears it for all three, even at the interval's conservative
  end (about 9 %).
- XGBoost clears it at the conservative end on adversarial (2.5 %) and
  hot_swap (1.9 %); the hot_swap win does not survive Bonferroni, and
  hot_swap was used to choose XGBoost's tree count.
- CACHEUS clears it on adversarial and hot_swap at the point estimate; at
  the conservative end only on the Pi 5's adversarial.
- The MLP's mixed_priority gain (0.24 %) does not clear it.

A RAM copy is the cheapest fault there is, so these thresholds are the
strictest case for the learned policies; an SD or NVMe reload, not measured
because the VFS has no raw block read, would make the decision cheaper still
by comparison. At 64 candidates, decision cost is not what holds learned
eviction back; fault quality is. At 256 candidates only burst_load's wins
would clear the threshold, and CACHEUS's not at its conservative end. All of
this is a cost model: production images have no weight pager, so no fault occurs
in their inference (#980). The pressure runs below measured real faults with a
measurement build.

**`bench eviction` is deterministic since #1522.** Before it, XGBoost gave
214 faults on some boots and 108 on others
([#1442](https://github.com/SLM-OS/SLM-Operating-System/issues/1442)). With
the fix every row was identical on three boots of each board: lru 164, lfu
97, arc 286, slm 164, xgboost 124, mlp 101, cacheus 124
([hardware check][evr-hw]).

**Next.** The fair test of learned eviction, rather than of the shipped
models, is
[#1534](https://github.com/SLM-OS/SLM-Operating-System/issues/1534):
populate every input, fix the comparison defects (#1524, #1527, #1528),
retrain on a documented split that includes the literature families and real
traces, evaluate with the review's harness (best simple policy, LRU and
Bélády, at least 10 independent seeds, a Bonferroni or similar correction),
and promote a policy only if it beats the best simple policy on held-out and
out-of-distribution traces, with intervals excluding zero, and pays for its
decision cost. It is deferred, by the owner's decision of 2026-12-14, until
SLM-OS is more mature and stable.

**A pressure scenario with real inference (#1534 step 0, 2026-12-24).** Three
models take turns on the CPU path and share one weight pool (`slm pager`,
measurement builds only). n=5 cold boots per board, Jetson with `clocks fixed`.
Whole-request speed is generated tokens over the full request time; J/token is
wall energy with prompt processing included, so it does not compare with the
decode-only figures elsewhere on this page. Each row is the best of the policies
run at that pool size (`lru`, `lfu`, `first_candidate`).

| Board, pool | Policy | Evictions/s | Request speed against no pager | J/token (no pager) | Optimal policy would save |
|---|---|---|---|---|---|
| Pi 5, any one model fits | lru | 21.0 | −4.6 % | 0.316 (0.302) | 0.4 % of the run |
| Jetson, any one model fits | lru | 17.2 | −20.3 %, of which 17-18 % is the pager itself | 3.145 (2.636) | 0.3 % |
| Pi 5, just under the largest model | lru | 437 | −79 % | 1.230 (0.302) | 70.7 % |
| Jetson, just under the largest model | first_candidate | 526 | −71.5 % | 7.319 (2.636) | 54.1 % |

With a RAM copy as the fill (1.2 to 1.7 ms per fault), eviction policy matters
here only when the pool is smaller than the largest model. If any one model fits,
it takes a slower fill: from the Pi 5's SD card an optimal policy would save
9.8 % of the run, and the worst Jetson trace reaches 5 % at 1.7 ms per fault
(NVMe is estimated at 1.4 ms).

In the smaller pool the shipped `arc`, which no board ran, would do much better than
the policies in the table: modelled offline, it is the best shipped simple policy on
eight or nine of ten traces, depending on timing. Against the best one an optimal
policy would save about 15 % of the run on the Pi 5 and 10 to 32 % on the Jetson, by
trace (estimate). A hand-written rule (idle models' blocks first, then the running
model's most recently used) takes 88 % of that gain on the Pi 5. On the Jetson it is
worse than `first_candidate` on one of five traces and, by the model, worse than `arc`
on up to two more. A rule that also uses the model's fixed read order closes at least
98 % of the gap between the best shipped policy and perfect eviction on all ten traces
in offline replay
([replay](evidence/eviction-pressure-1534/results/schedule-aware.md)), so a learned
policy would have to beat that rule. Neither rule is in SLM-OS. The fill is a RAM copy,
so no memory is saved, and the Jetson's GPU path can't page at all. Until 2026-12-24
this section used wrong figures for `arc`
([results, traces, limits and the correction](evidence/eviction-pressure-1534/README.md)).

What the second attempt would settle: whether retrained models with every input populated
beat the per-point best simple policy away from their training data. What it
would not settle on its own: which of the review's candidate causes
mattered, because it changes the inputs, the harness and the weights
together. Whether learning helps under real paging needs the traces of the
pressure scenario above, or demand paging (#980). The per-point best simple policy is a
higher bar than any single deployable policy, so the comparison against
LRU is reported beside it.

### Scheduling

Decision latency, `bench sched-policy`, 1000 decisions (Jetson boots [1][m-js1], [2][m-js2], [3][m-js3],
[Pi 5][m-ps]):

| Policy | Jetson | Pi 5 |
|---|---|---|
| `ai_mlp` on the CPU, trained weights | 30.36 µs [30.33-30.38] (n=15) | 39.28 µs [39.25-39.33] (n=15) |

The GPU-backed `ai_mlp` was timed over a single dispatch, which is not a
figure. The bench has no latency mode for the heuristic or `ai_ppo`.

Scheduling quality, `bench sched-policy --workload W --all`: deadline-miss %
per run, median [min-max]; Jetson n=18 (n=24 for `ai_mlp` mixed), Pi 5 n=14.

| Workload | heuristic | ai_mlp | ai_ppo | ai_xgb (cascade not confirmed staged, see below) |
|---|---|---|---|---|
| mixed, Jetson | 59.4 [6.2-100] | 37.5 [0-62.5] | 53.1 [0-100] | 31.2 [0-87.5] |
| mixed, Pi 5 | 81.2 [12.5-100] | 31.2 [0-93.7] | 53.1 [0-93.7] | 93.7 [31.2-100] |
| deadline-heavy, Jetson | 100 [0-100] | 100 [62.5-100] | 27.1 [8.3-100] | 22.9 [4.1-100] |
| latency-sensitive, Jetson | 87.4 [8.3-100] | 100 [12.5-100] | 62.4 [25-100] | 100 [100-100] |
| cpu-bound (no deadlines; outside the training distribution), Jetson, tasks/s | 852 [799-918] | 798 [764-1268] | 1174 [842-1220] | 965 [878-1175] |
| cpu-bound, Pi 5, tasks/s | 703 [702-704] | 807 [802-918] | 635 [615-1093] | 1034 [952-1128] |

- **Deadline misses do not distinguish the policies.** Nearly every cell spans
  most of 0-100 %, and the run-to-run spread is larger than any difference
  between medians, on both boards.
- **Throughput on cpu-bound** overlaps across all four policies on the Jetson.
  On the Pi 5 the heuristic, `ai_mlp` and `ai_xgb` ranges are disjoint (703,
  807 and 1034 tasks/s), but what `ai_xgb` executes in these runs was not
  established, since `bench sched-policy` reports no XGBoost cascade staged on
  this image, and one board's throughput difference on one workload does not
  make a scheduling result.
- Whether a learned scheduler helps is open; a lower-noise workload bench is
  the next step.

### Work stealing

`bench stealing`: 16 tasks queued to CPU 1 (Jetson boots [1][m-js1], [2][m-js2], [3][m-js3], [Pi 5][m-ps]).

| | Jetson | Pi 5 |
|---|---|---|
| Burst wall time | 9994 µs [9018-14156] (n=15, 3 boots) | 17385 µs [16246-24752] (n=5, **[below method]**: 1 boot) |
| Tasks moved off CPU 1 | 10 [10-13] | 10 [10-14] |
| `--sustain`: share of work done off CPU 1 | 80.4 % [79.9-81.3] (n=6) | n=2, not quotable |

Not measured, for lack of a harness: GPU eviction latency on the UEFI-direct
boot (the e2e replay does not route through the GPU dispatcher; #1358) and
XGBoost bit-equality on the UEFI-direct image. Per-decision eviction latency
on the CPU is in [eviction quality](#eviction-quality).

## Boot time

Power-on to console prompt is labctl `boot_test`'s duration, from power-on to
the prompt on the serial console. Power-on to network is from labctl
`power_on` to the first successful connection by a poller with about 1.6 s
resolution. The same method is used for both OSes on a board
([manifest][m-boot]).

| Board | OS | Power-on → console prompt | Power-on → network |
|---|---|---|---|
| Jetson | **SLM-OS** (UEFI-direct, NVMe ESP, Qwen GGUF read at boot) | **39.1 s** [39.0-39.3] (n=7) | telnet 45.8 s [45.6-46.7] (n=5) |
| Jetson | JetPack 6.2.1 (SD card, 25W) | `login:` 52.6 s [50.9-53.1] (n=5) | ssh 53.9 s [52.8-54.4] (n=5) |
| Pi 5 | **SLM-OS** (SD card) | **13.65 s** [13.6-14.1] (n=6) | telnet 16.4 s [16.4-17.4] (n=5) |
| Pi 5 | Raspberry Pi OS (SD card) | not measurable (Pi OS prints nothing on the lab UART) | ssh 24.4 s [24.3-25.4] (n=5) |

- On the Jetson SLM-OS reaches its shell 13.5 s before JetPack's login prompt
  and accepts a network connection 8 s before JetPack's sshd. **The Jetson
  comparison is not storage-matched**: SLM-OS loads from NVMe, JetPack from the
  SD card. About 30 s of NVIDIA boot firmware (the MB1 and MB2 stages, then UEFI) is
  common to both: an estimate from JetPack's `systemd-analyze` (20.3 s
  [20.0-21.1], n=4, **[below method]**), and the UEFI stage may differ between
  the NVMe and SD-card paths. After the firmware hands over, SLM-OS takes
  roughly 7-9 s, including reading the 1 GB model, and JetPack roughly
  20-23 s.
- On the Pi 5 SLM-OS accepts a network connection 8 s before Pi OS. SLM-OS's
  figure is its telnet server and Pi OS's is sshd, which does more work at
  start-up.
- The console run counts (7 and 6) fall short of the planned 10, though the
  spread is 0.3 s and 0.5 s. A boot without models on the ESP was not measured.

## Power and energy

Wall-plug power of the whole board, measured with the lab's HS300 outlet meter
through labctl: jetson-nano-1 on 2026-12-23 (UTC), with the clock governor of
[#39](https://github.com/SLM-OS/SLM-Operating-System/issues/39)
([`evidence/clocks-39/power/`][pw-39]), and pi-5-2 and the energy of the Jetson's
cold boots on 2026-12-15 ([`evidence/d1-power/`][pw]), except the Pi 5
columns marked #1544. The readings include the board's power supply and that
supply's losses, the fan, the storage and the USB devices, so they are not
comparable with the on-board VDD_IN readings above. Each figure is mean ± sample
standard deviation over n windows, one per cold boot. Each evidence directory
holds the method, the raw readings and the analysis.

**Conditions.** All SLM-OS images carry D1's build flags, except those of the
Pi 5 columns marked #1544 (conditions below that table). The Jetson images are
commit `75359df4`, the last on `main` without the clock governor, and
`af7d7d1a`, whose source tree is that of `bf4ad37a`, the governor's merge (#1714).
Both are older than #1715, which made prompts faster. The 2026-12-15 figures are
from a rebuild of D1's commit `602a5e55`. The Jetson windows are at least 60 s
long. A Jetson decode window repeats the 64-token
prompt p1 with 256 output tokens, back to back. Energy per token is the window's
energy over the tokens generated in it, so prompt processing is included;
decoding fills 98 % of SLM-OS's window and 99 % of Linux's. The idle-subtracted
row takes off the mean of the two idle windows, model loaded, just before and
just after the decode window.

### Jetson, Qwen2.5-1.5B

SLM-OS lowers its clocks when nothing needs them and raises them for a prompt
([clock governor](jetson-bringup.md#clock-governor-39)). In that default mode
(`clocks auto`) it idles at CPU 729, GPU 306 and EMC 204 MHz and decodes at CPU
1728, GPU 1020 and EMC 3199 MHz. `clocks fixed` holds the high clocks, as every
build before the governor did. The clocks were read around the windows, not during
default-mode decoding, where the governor's change counter and a decode speed equal
to `clocks fixed` show the raise.

Linux was measured in two modes on the same boots: the board's default 25W mode,
with dynamic clocks (GPU up to 918 MHz, EMC 2133 MHz, CPU up to 1344 MHz), and
MAXN_SUPER with `jetson_clocks`, which holds the clocks of `clocks fixed`
(matched clocks).

n = 5 cold boots for every figure, with the boots of the two SLM-OS builds and of
Linux interleaved. "—" means not measured. Bold marks the best value in a row, and
every value from which no difference to it is shown.

| | SLM-OS, default mode | SLM-OS, `clocks fixed` | SLM-OS before the governor | llama.cpp, 25W | Ollama, 25W | llama.cpp, matched clocks | Ollama, matched clocks |
|---|---|---|---|---|---|---|---|
| Idle at the prompt, no model loaded (one Linux window per mode) | **6.60 ± 0.08 W** | — | 9.91 ± 0.07 W | 7.78 ± 0.05 W | same | 10.46 ± 0.01 W | same |
| Idle, model loaded | **6.73 ± 0.01 W** | 9.99 ± 0.07 W | 9.99 ± 0.07 W | 7.84 ± 0.03 W | 7.84 ± 0.02 W | 10.52 ± 0.01 W | 10.53 ± 0.01 W |
| Mean power while decoding | 29.61 ± 0.07 W | 29.72 ± 0.08 W | 29.67 ± 0.09 W | **22.26 ± 0.03 W** | 22.49 ± 0.02 W | 24.93 ± 0.01 W | 25.03 ± 0.01 W |
| Decode speed in these windows, tok/s | 62.78 | **62.79** | **62.80** | 40.75 | 41.28 | 45.27 | 45.49 |
| **Energy per token, J** | **0.4800 ± 0.0009** | **0.4820 ± 0.0011** | **0.4825 ± 0.0018** | 0.5496 ± 0.0008 | 0.5460 ± 0.0005 | 0.5537 ± 0.0005 | 0.5511 ± 0.0003 |
| Energy per token, idle subtracted, J | 0.3708 ± 0.0007 | **0.3200 ± 0.0008** | **0.3201 ± 0.0005** | 0.3561 ± 0.0008 | 0.3558 ± 0.0004 | **0.3200 ± 0.0005** | **0.3193 ± 0.0005** |

| 2026-12-15 | SLM-OS (NVMe) | SD Linux (SD card, 25W mode) |
|---|---|---|
| Energy of one cold boot, power-on to console prompt (n=5 each) | **431 ± 6 J** | 575 ± 8 J |

- **SLM-OS now idles below Linux in its default mode,** by 1.2 W (15 %), and
  3.3 W (33 %) below its own level before the governor. Linux at matched clocks
  idles 3.9 W higher.
- **Energy per token is 12-13 % below llama.cpp's and Ollama's,** in either Linux
  mode. SLM-OS draws 18-19 % more power than Linux at matched clocks and
  32-33 % more than in the 25W mode, and finishes sooner: it decodes 38-39 % and
  52-54 % faster.
- **The governor saves idle power, not decode energy.** While a prompt runs the
  clocks are the same with and without it, and no difference in energy per token
  or decode power is shown.
- **Decode speed is the same to within 0.02 tok/s (0.03 %).** The default mode's five
  boots all read lower than the five before the governor, so by the rule used here
  that is a difference, but it is not shown once the voided windows with full
  coverage are counted too. In `clocks fixed` none is shown.
- **The first prompt after an idle spell waits about 2 ms longer** with this
  64-token prompt: 71.2 ± 0.4 ms
  to the first token against 69.0 ms before the governor. Later prompts take
  68 ms on both, and every prompt does in `clocks fixed`. SLM-OS prints whole
  milliseconds. #1715 has since made prompts faster; present times are under
  [Language-model inference](#language-model-inference-against-linux-jetson).
- **With idle power subtracted, SLM-OS and Linux are level at matched clocks,** and
  the default mode uses 16 % more than that. Decoding did not get more expensive:
  the idle power taken off is 3.3 W smaller. That row suits runs at the same
  clocks only.
- **Power still rose slowly during the decode windows**, by 1.1-2.0 % from the
  first to the last third on SLM-OS and by 0.2-0.8 % on Linux. SLM-OS's advantage
  is 11.8 % or more in every third.
- **Do not compare these figures with jetson-nano-2's**
  ([energy at matched clocks](#energy-per-token-at-matched-clocks)): this board
  uses about 7 % more energy per token under Linux too.
- **Earlier Jetson power figures.** Before the fixes of
  [#1543](https://github.com/SLM-OS/SLM-Operating-System/issues/1543) (GPU clock
  gating, sleeping input waits, sleeping GPU waits) SLM-OS idled at 13.03 W and
  used 0.5963 J per token on this board; after them, on 2026-12-22, 9.84 W and
  0.5458 J ([evidence][pw-1543]). The GPU speed changes made after that lowered the
  energy per token further, before the governor.
- **A cold boot to the prompt takes 25 % less energy on SLM-OS**, because it is
  shorter: mean power over the two windows does not differ measurably (10.1 W).
  The windows, 42.7 s and 57.0 s, run from the power-on command, so they include
  2-7 s before the outlet switches on and are longer than the
  [Boot time](#boot-time) figures.
  As under [Boot time](#boot-time), the storage is not matched. This was not
  measured again after #1543 or #39.
- **Cold boots only.** After a warm reset from SD Linux, SLM-OS decoded 6-10 %
  slower on this board
  ([#1541](https://github.com/SLM-OS/SLM-Operating-System/issues/1541)), so
  every window follows a cold power-on. In the 2026-12-15 session those
  boots used a hand-set BootNext under a one-off owner exception; the later ones
  used `jetson-uefi-deploy.sh --session --no-reboot`
  ([#1539](https://github.com/SLM-OS/SLM-Operating-System/issues/1539)).
- **Meter gaps.** Coverage was at least 90 % in every window used, on both boards. In
  the 125 Jetson windows of 2026-12-23 the longest gap between readings was 5.9 s,
  and 25 of them have a gap over 2 s. In the 152 windows of 2026-12-15 (both boards,
  boots included) coverage was at least 96.9 %, the longest gap was 2.3 s, and 9
  have a gap over 2 s. The 85 Jetson windows of 2026-12-22 (#1543) have at least
  95.2 % and a longest gap of 2.9 s, and the Pi 5's #1544 windows have 100 %. Five
  windows of 2026-12-23 fell below 90 %. They were repeated on new cold boots, four of them
  together with the five sound windows of their groups of three, by a rule the
  [log](evidence/clocks-39/power/LOG.md) records as written before the repeats.
  With every window of at least 90 % coverage counted, the voided ones included,
  every comparison but the decode speed above keeps its result.
- **Order within a boot.** `clocks fixed` was measured after the default mode on the
  same boots, with the chip about 4 °C warmer, and Linux at matched clocks after
  the 25W mode.
- Ollama reuses its prompt cache in these windows, which D1's timed requests
  avoided. That saves it at most about 1 % of the work.

### Raspberry Pi 5

**Now, on a 27 W supply with an active cooler** (2026-12-25, pi-5-2, fan at full speed on
both sides, SmolLM2-135M, five cold boots per side,
[method and limits](#smollm2-135m-on-the-pi-5-against-llamacpp),
[evidence][m-p5c]). **About 1.0 W of every figure is the fan.** Raspberry Pi OS as it comes
would run it slower or not at all, so its power in everyday use is lower by up to that:

| Threads | | SLM-OS `4e526d56c` | llama.cpp on Raspberry Pi OS | Ratio |
|---:|---|---:|---:|---:|
| 1 | Idle, model loaded | 3.794 ± 0.003 W | **3.617 ± 0.006 W** | 1.049 |
| 1 | Mean power over whole requests | 6.532 ± 0.032 W | 6.535 ± 0.024 W | 0.999 |
| 1 | **Energy per token** | 0.1818 ± 0.0009 J | **0.1624 ± 0.0003 J** | 1.119 |
| 1 | Energy per token above idle | 0.0762 ± 0.0008 J | **0.0725 ± 0.0001 J** | 1.051 |
| 2 | Idle, model loaded | 3.820 ± 0.002 W | **3.622 ± 0.008 W** | 1.055 |
| 2 | Mean power over whole requests | 8.019 ± 0.052 W | 8.122 ± 0.031 W | 0.987 |
| 2 | **Energy per token** | 0.1457 ± 0.0016 J | **0.1280 ± 0.0005 J** | 1.138 |
| 2 | Energy per token above idle | 0.0763 ± 0.0006 J | **0.0709 ± 0.0004 J** | 1.075 |
| 3 (SLM-OS's default) | Idle, model loaded | 3.834 ± 0.004 W | **3.628 ± 0.005 W** | 1.057 |
| 3 | Mean power over whole requests | 9.255 ± 0.098 W | 9.417 ± 0.039 W | 0.983 |
| 3 | **Energy per token** | 0.1383 ± 0.0015 J | **0.1202 ± 0.0005 J** | 1.150 |
| 3 | Energy per token above idle | 0.0810 ± 0.0003 J | **0.0739 ± 0.0005 J** | 1.096 |
| 4 | Idle, model loaded | 3.847 ± 0.007 W | **3.632 ± 0.005 W** | 1.059 |
| 4 | Mean power over whole requests | 9.929 ± 0.031 W | 10.014 ± 0.039 W | 0.992 |
| 4 | **Energy per token** | 0.1467 ± 0.0003 J | **0.1298 ± 0.0005 J** | 1.130 |
| 4 | Energy per token above idle | 0.0899 ± 0.0002 J | **0.0827 ± 0.0005 J** | 1.086 |

- **SLM-OS uses 12 to 15 % more energy per token, and 5 to 10 % more above idle.** A
  request takes longer, at about the same power: the first token comes later, and its shell
  is driven over the network, with 50 to 69 ms between requests against 4 ms for
  llama.cpp's client on the board.
- **SLM-OS idles about 0.2 W (5 to 6 %) higher** with the model loaded.
- **No difference in power under load is shown** by the 3 % rule.

**The same on the bare chip,** without heatsink or fan (2026-12-24, 27 W supply, one
thread, five cold boots per side, [evidence][m-p5f]). The fan's power is missing here, so
these figures are not comparable with the table above:

| | SLM-OS `4e526d56c` | llama.cpp on Raspberry Pi OS |
|---|---:|---:|
| Idle, model loaded | 2.950 ± 0.018 W | **2.727 ± 0.003 W** |
| Mean power over whole requests | 5.726 ± 0.014 W | 5.742 ± 0.026 W |
| **Energy per token** | 0.1603 ± 0.0014 J | **0.1422 ± 0.0007 J** |
| Energy per token above idle | 0.0777 ± 0.0010 J | **0.0747 ± 0.0006 J** |

- **SLM-OS uses 12.7 % more energy per token,** at the same power under load, because
  a request takes 0.82 s longer: 0.57 s to the first token, 0.19 s of decode and
  0.06 s of pause between requests (its shell is driven over the network, llama.cpp's
  client runs on the board). Above idle it uses 4.1 % more.
- **SLM-OS idles 0.22 W (8 %) higher** with the model loaded.
- Energy with one to four threads on the other board, SLM-OS only and not comparable
  with these tables: [above](#other-models-the-cpu-path-and-the-pi-5).

**Before, on a generic 15 W charger.** The tables and notes from here on were measured
from 2026-12-15 to 2026-12-20. The supply's own losses are in every figure, so they
are not comparable with the ones above.

| | SLM-OS | Raspberry Pi OS |
|---|---|---|
| Idle, no model loaded | 3.32 ± 0.02 W (n=7) | **3.00 ± 0.01 W** (n=5) |
| Energy of one cold boot, power-on to first network connection | **43 ± 2 J** (n=7) | 74 ± 2 J (n=6) |

| SmolLM2-135M on the CPU | SLM-OS, 1 thread, #1544, 2.4 GHz (n=5) | SLM-OS, 1 thread, #1544, 1.5 GHz (n=5) | SLM-OS before (n=3) | llama.cpp, 1 thread (n=3) | llama.cpp, 4 threads (n=3) |
|---|---|---|---|---|---|
| Decode speed, tok/s | 33.70 | 21.34 | 1.47 | 46.40 | **82.30** |
| Mean power over whole requests | 6.17 ± 0.02 W | 4.28 ± 0.01 W | **3.73 ± 0.01 W** | 6.39 ± 0.04 W | 10.77 ± 0.06 W |
| **Energy per token, J** | 0.2215 ± 0.0003 | 0.2399 ± 0.0004 | 3.120 ± 0.005 | 0.1583 ± 0.0009 | **0.1406 ± 0.0006** |
| Energy per token, idle subtracted, J | 0.0991 ± 0.0002 | **0.0490 ± 0.0003** | 0.280 ± 0.004 | 0.0825 ± 0.0007 | 0.1005 ± 0.0006 |

- **SLM-OS idled 0.32 W (11 %) higher** than Pi OS and boots to the network on
  42 % less energy, from the same SD card. Its end point is a telnet server and
  Pi OS's is sshd, which does more at start-up. The idle figure is older than
  PR #1658, which also changed the telnet input wait on the Pi 5, and was not
  measured again.
- **SLM-OS's CPU inference used 1.4 times llama.cpp's energy per token** at one
  thread and the same clock, 2.4 GHz, and 1.6 times llama.cpp's on four threads.
  With idle power subtracted it used 1.2 times at one thread. Before the NEON
  kernels of [#1544](https://github.com/SLM-OS/SLM-Operating-System/issues/1544)
  it used 20 and 22 times.
- **The higher clock saves energy for the whole board, 8 % per token,** because
  the board finishes sooner. The idle-subtracted figure doubles, so the CPU's own
  work costs more at 2.4 GHz.
- **The raised clock leaves no lasting increase in idle power**
  ([evidence][m-1544c]). SLM-OS raises the clock only while a prompt runs. Idle
  power after a 2.4 GHz decode was 40.5 ± 4.0 mW above its level before it at
  20 s and 22.7 ± 9.5 mW at about 4 minutes (n=5), against 22.5 ± 2.6 mW at 20 s
  after a 1.5 GHz decode, while the board cooled. After 7 to 13 minutes it was 13 mW
  above at 2.4 GHz and 15 mW at 1.5 GHz (one boot each, 0.4 %), of which a slow
  rise already under way before the decode can explain about 12.
- **When and how the columns were measured.** The 2.4 GHz column is from
  2026-12-20 ([evidence][m-1544c]), the 1.5 GHz one from 2026-12-19
  ([evidence][m-1544]) and the others from 2026-12-15, all with the same board,
  outlet, model, prompt and analysis. The two #1544 columns use images with
  default flags (PR #1637 and PR #1632), and their windows hold eight and five
  requests after a discarded first one, where the old build's held a single
  214 s request.
  Every window holds whole requests, prompt processing included: 18 % of
  SLM-OS's window at 2.4 GHz, 17 % at 1.5 GHz and 19 % before, and 13 % and 7 %
  of llama.cpp's. Pi OS ran its default `ondemand` governor, and the clock read
  2.4 GHz right after each load. At four threads it throttled at 77 °C, so decoding fell from 83 to
  78-79 tok/s in the last few requests of each window.
- The llama.cpp speeds are llama-server's over whole requests' decode steps, not
  the llama-bench figures (52.7 and 75.4 tok/s) in
  [the D1 table](#other-models-the-cpu-path-and-the-pi-5), and they differ from
  them in both directions; why was not investigated.
- Qwen2.5-1.5B does not load on SLM-OS on the Pi 5, so it has no Pi figure.

**Limits.** Wall-plug power only. The meter delivered about 2.4 readings/s with
one board watched and about 1.7 to 1.8 each with both watched, so short peaks are
not resolved. The HS300 is a
consumer meter whose absolute accuracy was not checked; the comparisons are
between readings of the same outlet. One board and one power supply per platform,
and one prompt per model. On-board power sensors under SLM-OS are
[#1465](https://github.com/SLM-OS/SLM-Operating-System/issues/1465).

## Network

jetson-nano-1's RJ45 has no cable, so both OSes were measured on usb0: the same
RTL8153 USB gigabit adapter behind a USB 2.0 hub. The client is an x86-64 PC on
the same switch running iperf 3.16; each mode ran 6 × 20 s, first run
discarded. Manifests: SLM-OS under each [Jetson boot][m-js1] (`iperf-usb0/`),
[Linux usb0][m-nlu], [Linux ping][m-nlp], [Pi OS][m-npo], [Pi SLM-OS][m-nps].

| Board, link | Mode | SLM-OS (3 boots, n=5 each) | Linux | Result |
|---|---|---|---|---|
| Jetson usb0 | TCP to board | 338.9 / 339.5 / 338.9 Mbit/s | 355.4 [355.3-355.5] | Linux 5 % faster |
| Jetson usb0 | TCP from board | 326.5 / 327.6 / 326.2 | 346.6 [345.3-348.0] | Linux 6 % faster |
| Jetson usb0 | UDP from board | 370.6, 0 % loss | 337.0, 0 % loss | SLM-OS 10 % faster |
| Jetson usb0 | UDP to board | 339.8, 0 % loss (client could send only about 340) | 366.9 received, 67 % loss | not comparable |
| Pi 5 eth0 (MACB) | TCP to board | **0.01-0.05 Mbit/s** on the runs that completed (#1425) | 941.5 | SLM-OS's Pi 5 Ethernet does not carry bulk traffic |
| Pi 5 eth0 (MACB) | TCP from board | **every run failed** | 936.5 | |
| Pi 5 eth0 (MACB) | all modes (TCP and UDP) | 15 of 19 attempted runs failed | 0 failed | |

- TCP to the board is flat at 338.9-339.5 Mbit/s on every SLM-OS run, which points to
  a receive ceiling in SLM-OS.
- Ping latency: one series per condition, and SLM-OS's two series differ by 5.6
  times (49.2 ms and 8.8 ms average), so no latency claim is made.
- The onboard RJ45 (RTL8168H, eth0) was measured on jetson-nano-2 when its
  driver landed (#25), at or above stock Linux; that run predates D1 and is
  recorded in [`evidence/nic-25/`](evidence/nic-25/), not here.

## Kernel micro-benchmarks

SLM-OS uses the `bench` verbs as corrected in #1417 (before that, `bench
context` timed a scheduler call that did not switch, #1394). Linux uses
`scripts/bench/linux-kbench.c`, run as root under SCHED_FIFO, with the same
counter (CNTVCT), iteration counts and one sample per event. CPU clocks: Jetson
1728 MHz on both OSes; Pi 5 2400 MHz on Pi OS. SLM-OS raises the Pi 5's
clock only during SLM prompts; otherwise it read 1500 MHz on 2026-12-19
([evidence][m-1544]; it was not read during D1), so the Pi 5 comparison is
probably at unequal clocks.

**These comparisons favour SLM-OS by construction.** SLM-OS's benchmark tasks
are kernel tasks that switch without a system call; Linux's are user threads
that pay system-call entry and exit. Each ratio compares "an SLM-OS kernel-task
switch" with "a Linux user-thread yield", which is the relevant comparison for
an OS that runs its workloads as kernel tasks, but not a statement that the
same scheduler work costs less.

| Event | SLM-OS Jetson (n=6, 3 boots) | Linux Jetson | SLM-OS Pi 5 (n=6, 3 boots) | Linux Pi 5 | Same event? |
|---|---|---|---|---|---|
| Yield-driven switch, two tasks on one CPU (`bench context`) | p50 160 ns | p50 896 ns | p50 241 ns | p50 519 ns | Partly: kernel tasks without a syscall vs user threads with one |
| Blocking round trip, same CPU (`bench ipc same`; Linux pipe) | p50 640 ns | p50 5536 ns | p50 888 ns | p50 2667 ns | Partly: kernel tasks without a syscall vs user threads with one, and a message queue vs a pipe |
| Blocking round trip, cross CPU (`bench ipc cross`) | p50 1584 ns, **mean 2.95 ms** | p50 8384 ns | **p50 10.0 ms** | p50 4222 ns | Partly (kernel tasks vs user threads; queue vs pipe). Measured when SLM-OS waited for a timer tick to wake the other CPU ([#1396](https://github.com/SLM-OS/SLM-Operating-System/issues/1396), since changed to an interrupt): no claim. [Re-measured after the change](#cross-cpu-ipc-after-the-wake-interrupt) |
| Timer tick lateness (`bench irq`) | p50 416 ns | — | p50 638 ns | — | No Linux harness |
| Buffer write / read, 4 KiB × 1000 (`bench shared`) | 12849 / 11184 MiB/s | 12847 / 11004 | 7314 / 7105 | 10135 / 11253 | Yes: equal on the Jetson; SLM-OS 28-37 % slower on the Pi 5 |

Manifests: SLM-OS Jetson boots [1][m-js1], [2][m-js2], [3][m-js3], [Jetson Linux][m-jl] (`linux-kbench.txt`),
[Pi SLM-OS][m-ps], [Pi Linux][m-pl] (`kbench-root.txt`). The context-switch
figures agree with the ledger in [`perf/context-switch.md`](perf/context-switch.md)
(162.5 / 236.3 ns mean, 2026-12-06).

Image sizes: the Jetson D1 image is 9,521,664 bytes and the Pi 5 image 8,431,600
bytes ([manifest][m-img]).

### Cross-CPU IPC after the wake interrupt

Since #1396 (PR #1545), queueing work to an idle CPU sends it an interrupt. Before, the CPU found
the work at its next timer tick, up to 10 ms later. A blocking round trip between tasks on two CPUs
(`bench ipc cross 1000`) fell from about 10 ms to 2-3 µs:

| Board | Before (`c4890b0e`), p50 per boot | After (`2a2ba085`), p50 per boot | After, worst p99 / worst single trip |
|---|---|---|---|
| jetson-nano-2 | 10.0 ms on 3 of 4 boots, 2.0 µs on 1 | **2.0-2.2 µs** (5 boots) | 2.3 µs / 3.1 µs |
| pi-5-1 | 10.0 ms (3 boots) | **2.9 µs** (3 boots) **[below method]** | 3.0 µs / 4.5 µs |

- **Method.** Production images, cold boots, one run of 1000 round trips per boot, no run discarded,
  2026-12-15. The production code of `2a2ba085` is the code merged to `main`. The Pi 5 figures and
  the "before" column have fewer than 5 runs, so they are below this page's method.
- **The one fast "before" boot was not free of the tick:** its p95 was still 10 ms and its mean
  3.65 ms. Why most of its trips were fast was not investigated.
- **Not a comparison with Linux.** Linux was not run on these boards. The Linux pipe figures in the
  table above are from other boards and time a different operation.
- **The same change set made same-CPU IPC slower** and left the context switch no slower (table below).
  The IPC cost comes from the fixes for #1147 and #1241 and was accepted by the project owner;
  [#1546](https://github.com/SLM-OS/SLM-Operating-System/issues/1546) tracks reducing it. The same-CPU
  row in the table above predates it.

Mean of the per-run figures with [min-max]; a run is 1000 switches or round trips on one CPU, from the
same boots as above (one `main` boot on the Jetson is missing: its console input overran):

| Measure | Board | Before (`c4890b0e`) | After (`2a2ba085`) | Change |
|---|---|---|---|---|
| Context switch (`bench context`) | jetson-nano-2 | 160.5 ns [158-165], n=12, 4 boots | 160.3 ns [159-164], n=15, 5 boots | -0.1 % |
| Context switch (`bench context`) | pi-5-1 | 237.8 ns [236-239], n=9, 3 boots | 231.4 ns [231-232], n=9, 3 boots | -2.7 % |
| Round trip, same CPU (`bench ipc same`) | jetson-nano-2 | 619.7 ns [617-624], n=12, 4 boots | 682.7 ns [680-687], n=15, 5 boots | **+10.2 %** |
| Round trip, same CPU (`bench ipc same`) | pi-5-1 | 859.8 ns [859-861], n=5, 3 boots | 919.0 ns [914-925], n=6, 3 boots | **+6.9 %** |

Evidence: per-boot figures for the [Jetson][xc-j] and [Pi 5][xc-p], console output for the
[Jetson][xc-js] and [Pi 5][xc-ps], and the [image manifest][xc-m].

## Code size and test suite

| Figure | Value | Manifest |
|---|---|---|
| Authored lines (cloc over git-tracked files; kernel, runtime, tests and tooling) | **284,682**: C 184,089; Rust 41,523; C headers 20,509; Python 14,638; shell 8,507; CUDA 7,516; Lua 2,477; assembly 2,378; CMake 1,860; make 1,185 | [loc][m-loc] |
| Vendored lines, counted separately (`kernel/lib/`: FatFs, libfdt, LittleFS, Lua, lwIP, nanopb, wolfCrypt, wolfSSH, md5.c) | 321,500 | [loc][m-loc] |
| Generated lines (compiled weight tables) | 102,298 | [loc][m-loc] |
| QEMU test suite, ARM64 (`make test`) | 119 suites, 2870 tests: 2846 passed, 1 failed (`test_litmus_patterns_pass`, a known flaky test, #1230, since fixed in the test by #1443), 23 ignored | [tests][m-tests] |
| QEMU test suite, x86-64 (`make test PLATFORM=X86_64`) | 76 suites, 1771 tests: 1756 passed, 0 failed, 15 ignored | [tests][m-tests] |

`scripts/bench/loc.sh` lists the vendored and generated paths. The test counts
are at `602a5e55`; the suite has grown since. On-hardware suite counts per
board were not part of D1.

## Not measured

- **On-board rail power under SLM-OS** (#1465).
  [Power and energy](#power-and-energy) is wall power only.
- **Jetson RJ45 in D1**, the **Pi OS console boot time**, **x86-64 boot time**
  and **Linux kernel image sizes**.
- **Qwen2.5-1.5B on the Pi 5** (does not load) and **Pi 5 Ethernet throughput**
  (#1425).
- **GPU figures for SmolLM2** (no GPU program).
- **SLM-OS's default clock mode with the present build**, and an over-current event
  during an SLM-OS boot (SLM-OS cannot read the counter).
- **The GPU speed changes against llama-bench**, and against Linux's 25W mode for
  Llama-3.2-1B and for prompts over 64 tokens. SLM-OS's energy per token in its
  default clock mode was measured for Qwen2.5-1.5B only
  ([Power and energy](#power-and-energy)).
- **CPU prefill against llama.cpp** (llama.cpp's runs offloaded it).
- **One-way cross-CPU wake latency** (only the IPC round trip above was timed) and Linux
  counterparts for `bench irq`.
- **GPU eviction latency and XGBoost bit-equality** on hardware (no
  harness). Per-decision CPU eviction latency was measured by the eviction
  review (#1525).

The campaign report's section 12 gives the reason for each.

[m-1544]: evidence/neon-decode-1544/README.md
[m-1544c]: evidence/cpu-clock-1544/README.md
[m-p5f]: evidence/pi5-cpu-final/README.md
[m-p5c]: evidence/pi5-cpu-cooler/README.md
[fb-method]: evidence/ttft-1744/final/METHOD.md
[fb-log]: evidence/ttft-1744/final/LOG.md
[fb-sums]: evidence/ttft-1744/final/SHA256SUMS
[fb-result]: evidence/ttft-1744/final/result/linux-2.txt
[fb-r1]: evidence/ttft-1744/final/result/linux.txt
[fb-results]: evidence/ttft-1744/final/result/
[fb-slmos]: evidence/ttft-1744/final/slmos/
[fb-linux2]: evidence/ttft-1744/final/linux-2/
[fb-len-method]: evidence/ttft-1744/final/METHOD-lengths.md
[fb-len]: evidence/ttft-1744/final/lengths/tables.txt
[ttft-program-log]: evidence/ttft-1744/program/LOG.md#where-llamas-48-ms-at-66-tokens-go
[gs-after]: evidence/gpu-speed-1488/after/tables.md
[gs-base]: evidence/gpu-speed-1488/baseline/tables.md
[gs-log]: evidence/gpu-speed-1488/LOG.md
[gs-gap]: evidence/gpu-speed-1488/profile/gap-table.md
[gs-warm]: evidence/gpu-speed-1488/warm-reset/README.md
[gs-n1]: evidence/gpu-speed-1488/warm-reset/nano-1/README.md
[m-img]: evidence/bench-2026-12/images/manifest.json
[m-js1]: evidence/bench-2026-12/jetson-slmos/boot1/manifest.json
[m-js2]: evidence/bench-2026-12/jetson-slmos/boot2/manifest.json
[m-js3]: evidence/bench-2026-12/jetson-slmos/boot3/manifest.json
[m-jl]: evidence/bench-2026-12/jetson-linux/maxn-jc/manifest.json
[m-jl25]: evidence/bench-2026-12/jetson-linux/25w/manifest.json
[m-jl32]: evidence/bench-2026-12/jetson-linux/llama32-maxn-jc/manifest.json
[m-jlsmol]: evidence/bench-2026-12/jetson-linux/smol-maxn-jc/manifest.json
[m-jl32b]: evidence/bench-2026-12/jetson-linux/llama32-1468-maxn-jc/manifest.json
[m-jsl1]: evidence/bench-2026-12/jetson-slmos-llama/boot1/manifest.json
[m-tok1486]: evidence/tokenizer-1486/manifest.json
[m-jsl2]: evidence/bench-2026-12/jetson-slmos-llama/boot2/manifest.json
[m-jsl3]: evidence/bench-2026-12/jetson-slmos-llama/boot3/manifest.json
[m-ps]: evidence/bench-2026-12/pi5-slmos/manifest.json
[m-pl]: evidence/bench-2026-12/pi5-linux/manifest.json
[m-boot]: evidence/bench-2026-12/boot/manifest.json
[pw]: evidence/d1-power/README.md
[pw-1543]: evidence/power-1543/README.md
[pw-39]: evidence/clocks-39/power/README.md
[xc-j]: evidence/sched1-integration/hw/nano2-timing.tsv
[xc-p]: evidence/sched1-integration/hw/pi51-timing.tsv
[xc-js]: evidence/sched1-integration/hw/jetson-nano-2-timing-session.txt
[xc-ps]: evidence/sched1-integration/hw/pi-5-1-timing-session.txt
[xc-m]: evidence/sched1-integration/hw/PROVENANCE.txt
[m-nlu]: evidence/bench-2026-12/net/nano1-linux-usb/manifest.json
[m-nlp]: evidence/bench-2026-12/net/nano1-linux-ping/manifest.json
[m-npo]: evidence/bench-2026-12/net/pi5-pios/manifest.json
[m-nps]: evidence/bench-2026-12/net/pi5-slmos/manifest.json
[m-pagesim]: evidence/bench-2026-12/pagesim/manifest.json
[m-x3]: evidence/bench-2026-12/x3/manifest.json
[m-loc]: evidence/bench-2026-12/loc/manifest.json
[m-tests]: evidence/bench-2026-12/tests/manifest.json
[evr]: archive/structural/eviction-review-1.md
[evr-m]: evidence/eviction-review-1/MANIFEST.md
[evr-an]: evidence/eviction-review-1/results/analysis.md
[evr-chk]: evidence/eviction-review-1/results/check_baselines.txt
[evr-ld]: evidence/eviction-review-1/results/learned-decisions.md
[evr-to]: evidence/eviction-review-1/audit/trace_overlap.txt
[evr-cap]: evidence/eviction-review-1/real/capture-log.txt
[evr-real]: evidence/eviction-review-1/results/real-analysis.md
[evr-dj]: evidence/eviction-review-1/decide/jetson-nano-1.txt
[evr-dp]: evidence/eviction-review-1/decide/pi-5-2.txt
[evr-be]: evidence/eviction-review-1/results/breakeven.md
[evr-hw]: evidence/eviction-review-1/hw-1442/MANIFEST.md

*Last updated: 25 December 2026*
