# SLM-OS Results

What SLM-OS has been measured to do, against Linux on the same boards where a
comparison exists, with the weak results beside the strong ones. Every figure
links to the manifest of the run set that holds its raw output. A manifest
records the image or software versions, board, clocks, power mode, model hash,
command and date, plus the sha256 of every raw file.

**Campaign.** All figures come from benchmark campaign D1 (phase 1 of the
documentation refresh), measured
2026-12-06/07 on two boards, except the
[Llama-3.2-1B GPU section](#llama-32-1b-against-linux-jetson), measured with
the same method on 2026-12-08 at commit `05ea3791`:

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
8. [Network](#network)
9. [Kernel micro-benchmarks](#kernel-micro-benchmarks)
10. [Code size and test suite](#code-size-and-test-suite)
11. [Not measured](#not-measured)

---

## Language-model inference against Linux (Jetson)

Qwen2.5-1.5B-Instruct Q4_K_M, the same GGUF file on both OSes (sha256
`6a1a2eb6…`), on jetson-nano-1. Three 64-token prompts (p1-p3), plus a
512-token and a 2048-token prompt. All runs were greedy (temperature 0), asked
for 256 output tokens, with a 4096-token context. Prompt token counts match on
all three runtimes. On the 512-token prompt SLM-OS stops at end-of-sequence
after 113 tokens and Ollama after 114, while llama-server ignores it and decodes
256, so decode figures after that prompt cover different lengths.

**Clocks.** SLM-OS runs the GPU at 1020 MHz, the memory (EMC) at 3199 MHz and
the CPUs at 1728 MHz. Those are exactly the clocks Linux reaches in its fastest
stock mode, MAXN_SUPER plus `jetson_clocks`. The matched-clock comparison and
the fastest-stock-Linux comparison are therefore the same Linux run. The board's
default 25W mode, with dynamic clocks, is reported beside it.

| | SLM-OS GPU program | llama.cpp CUDA (llama-server) | Ollama 0.40.21 |
|---|---|---|---|
| **Decode, tok/s, 64-token prompt (p1)** | **53.92** [53.90-53.94] (n=21, 3 boots) | 45.26 [45.25-45.27] (n=5) | 45.59 [45.57-45.65] (n=5) |
| Decode, p2 / p3 | 53.92 / 53.91 (n=15 each) | 45.25 / 45.27 | 45.58 / 45.58 |
| **Time to first token (TTFT), 64-token prompt** | 76 ms [76-77] | **52.4 ms** [52.3-56.5] | 59.4 ms [58.9-60.1] |
| TTFT, 512-token prompt | 564 ms [564-564] (n=15) | **270.0 ms** [270.0-270.3] | 279.0 ms [277.7-374.9] |
| TTFT, 2048-token prompt | 2314 ms [2313-2314] (n=15) | **1100.4 ms** [1099.6-1100.8] | 1117.1 ms [1115.7-1119.7] |
| Decode after the 512 / 2048-token prompt | **53.34** (113 tokens) / **51.17** | 45.12 (256 tokens) / 43.85 | 45.51 (114 tokens) / 44.20 |
| Board input power during decode (VDD_IN) | not measured (see below) | 18.8 W [18.7-18.8] | 18.6 W [18.6-18.8] |
| *25W mode (board default): decode p1* | — | 40.93 [40.92-40.94] | 41.25 [41.19-41.28] |
| *25W mode: TTFT 64 / 512 / 2048* | — | 60.3 / 302.9 / 1225.2 ms | 80.3 / 361.3 / 1307.0 ms |
| Manifest | [boot 1][m-js1], [boot 2][m-js2], [boot 3][m-js3] | [MAXN_SUPER + jetson_clocks][m-jl], [25W][m-jl25] | same as llama.cpp |

llama-bench, the same llama.cpp build without the HTTP server, gives tg256
46.39 tok/s [46.38-46.40], and tg128 46.14 / 44.80 tok/s at depth 512 / 2048
([manifest][m-jl]).

**What this supports.**

- **Decode: SLM-OS is 16-19 % faster than llama.cpp** at identical clocks: 19 %
  against llama-server (45.26 tok/s, the same request shape) and 16 % against
  llama-bench (46.39 tok/s). It is 18 % faster than Ollama. After a 2048-token
  prompt the lead is 17 % against llama-server and 14 % against llama-bench at
  depth 2048.
- **Time to first token: SLM-OS is slower.** It takes 1.45 times llama.cpp's
  TTFT at 64 prompt tokens and 2.1 times at 512 and 2048. Its prefill runs at
  939 tok/s (64 tokens) and 894 tok/s (2048 tokens) by `slm stats`, against
  llama-bench's 1375 tok/s (pp64) and 1872 tok/s (pp2048): about two thirds of
  llama.cpp's speed at 64 tokens and about half at 2048.
- **Whole request.** For 64 prompt tokens and 256 output tokens (the first
  token, then 255 decode steps at the median rates), SLM-OS finishes in about
  4.81 s (76 ms + 4.73 s) and llama.cpp in about 5.69 s (52 ms + 5.63 s). At 2048
  prompt tokens the slower prefill more than cancels the decode lead, and
  **llama.cpp finishes first**: 6.92 s against 7.30 s. "Faster than llama.cpp"
  holds for decode, not for every request.
- **Memory bandwidth (derived, not measured traffic).** SLM-OS's plan reads
  0.988 GB per token (weights and KV cache). Multiplied by the measured decode
  rate that is 53.2 GB/s, 52.1 % of the board's nominal 102.3 GB/s peak
  (`slm stats --gpu`, "derived from plan bytes per pass"). The same bytes at
  llama.cpp's rate would be 44.7 GB/s. Neither side's memory traffic was
  measured.
- Ollama matches llama.cpp within 1 % on decode, as expected: it runs llama.cpp.
- **Design behind the decode figure** (recorded in
  [ADR 0003](adr/0003-slm-gpu-graph.md) and
  [ADR 0005](adr/0005-dod6-decode-bandwidth.md), not attributed by this
  campaign): the whole forward pass is one GPU program, a command stream of
  tensor-core (HMMA) kernels built when the session starts and submitted for
  every token, with FP16 activations
  ([ADR 0004](adr/0004-fp16-activations.md)).

**Caveats.**

- **One board, one campaign.** Every Jetson figure is from jetson-nano-1. An
  earlier run on jetson-nano-2 (2026-12-04) gave 53.56-53.79 tok/s, so boards or
  images differ by about 0.5 %. The 19 % decode margin is far outside that.
- **The Linux runtimes are stock, not tuned to the limit.** llama.cpp ran with
  4 threads, default batch sizes and flash-attention on its default (auto);
  Ollama ran its stock build. A tuned llama.cpp might close part of the decode
  gap. The comparison is against stock llama.cpp and Ollama, not against the
  best possible Linux.
- **TTFT is measured differently on the two sides, to Linux's disadvantage.**
  SLM-OS's TTFT is the kernel's own timestamp; Linux's is HTTP wall time from
  request to first streamed token. llama-server's internal prompt time is
  1.5 ms shorter than its wall TTFT at 64 tokens and 6.6 ms shorter at 2048, so
  a like-for-like stamp would widen SLM-OS's TTFT gap slightly.
- **Ollama keeps a prompt cache no option turns off.** Every timed Ollama
  request therefore followed a model unload and a 1-token warm-up.
- **Power is not measured for SLM-OS.** SLM-OS reads no power-rail sensor
  (`slm stats --power` prints `n/a`), and the lab's power plugs do not report
  power yet: metering is in progress as
  [labctl#94](https://github.com/johnjezl/Embedded-Lab-Control/issues/94).
  Linux's figure comes from `tegrastats` and includes a full OS idling at 7.5 W.
  There is no energy-per-token comparison, and nothing here supports a claim
  about efficiency.
- **Memory use is not comparable.** SLM-OS's peak is 1184 MB at a 4096-token
  context (weights, KV cache and GPU arena; one reading per boot, **[below
  method]**). llama-server's process high-water mark (VmHWM) is 1,781,748 kB (1.82 GB), a different
  quantity on unified memory. No "less memory" claim is made.
- **Model load.** `slm load` takes 346 ms [344-349] (3 boots, one load each,
  **[below method]**). It maps pages the EFI stub already filled from the ESP;
  the ESP read itself was not timed.

### Reproducing the Jetson figures

- **SLM-OS.** Build with the flags under *Build* above, deploy with
  `scripts/jetson-uefi-deploy.sh` (guide:
  [`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md)), put the GGUF
  under `\slmos\models` on the EFI system partition, then in the shell:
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
small margin means a near-tie. Manifests as in the inference table.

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
| SLM-OS CPU (Jetson and Pi 5) vs llama.cpp CUDA | 13 (0.162) |
| llama.cpp CPU on the Pi 5 vs llama.cpp CUDA | 13 (0.162) |

- The SmolLM2 row predates #1486, which also moved SmolLM2 to llama.cpp's
  `smollm` split; p1 tokenizes the same before and after (host tokenizer
  corpus), so the row stands. Not re-run on a board.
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

Measured on 2026-12-08 on jetson-nano-1, after #1468 (SLM-OS 05ea3791), with
D1's method: the same harness, the Llama 3 prompt files in
`scripts/bench/prompts/llama32/` (p1-p3 and the 512- and 2048-token prompts),
greedy decoding, 256 tokens, context 4096, the clocks matched as for Qwen (GPU
1020 MHz, EMC 3199 MHz, CPU 1728 MHz; Linux in MAXN_SUPER with
`jetson_clocks`), the first run of each series dropped, and SLM-OS over 3
boots. Every side ran the same GGUF (`llama-3.2-1b-instruct-q4_k_m.gguf`,
sha256 `6f85a640…`). Manifests: SLM-OS boots [1][m-jsl1], [2][m-jsl2],
[3][m-jsl3]; [Linux][m-jl32b]. The medians are printed by
`scripts/bench/summarize-llama-1468.sh`
([output](evidence/bench-2026-12/jetson-slmos-llama/summary-llama-1468.txt)).

| | SLM-OS GPU program | llama.cpp CUDA (llama-server) | Ollama 0.40.21 |
|---|---|---|---|
| Decode, tok/s, short prompt (p1) | 57.12 [55.40-57.49] (n=18, 3 boots) | 67.52 [67.51-67.53] (n=5) | **67.81** [67.71-67.96] (n=5) |
| TTFT, short prompt | 96 ms [96-96] (68 tokens, before #1486) | **41.2 ms** [41.2-45.5] (66 tokens) | 47.0 ms [46.9-47.2] |
| TTFT, 512-token prompt | 832 ms [831-832] (n=15; 540 tokens, host tokenizer, before #1486) | **200.7 ms** [200.7-201.2] | 207.9 ms [207.1-238.0] |
| TTFT, 2048-token prompt | 8174 ms [8164-8177] (n=15; 2280 tokens, before #1486) | **813.2 ms** [812.8-813.3] | 832.8 ms [830.9-835.3] |
| Decode after the 2048-token prompt | 32.42 [32.42-32.42] | 63.19 [63.18-63.36] | **64.79** [64.62-64.89] |
| Board input power during decode, short prompt | not measured | 20.8 W (`tegrastats` VDD_IN) | 20.6 W |

llama-bench gives tg256 69.47 tok/s and pp2048 813.1 ms.

- **SLM-OS is slower than llama.cpp on Llama-3.2-1B**, unlike Qwen2.5-1.5B:
  decode is 15 % below llama-server, 16 % below Ollama and 18 % below
  llama-bench. Time to first token is 2.3 times llama.cpp's at the short
  prompt, 4.1 times at 512 tokens and 10 times at 2048.
- **Decode drifts down within a boot.** On every boot the short-prompt decode
  falls with run order, not with the prompt: from 56.8-57.6 tok/s on the first six
  p1 runs to 55.4-55.5 on the last (the p1 run of the `stats` block, after p2
  and p3), so the p2 and p3 medians are lower. The p1 median is the D1 rule's
  figure; at the late-run speed the gap to llama-server is 18 %. D1's Qwen runs
  showed no such drift (53.90-53.94). Not investigated.
- **Long contexts slow it sharply.** Prefill runs at about 280 tok/s over the
  2280-token prompt (`slm stats`), against 2519 tok/s for llama.cpp, and
  decode after that prompt falls to 32.4 tok/s, 43 % below its short-prompt
  speed; llama.cpp loses 6 %. Qwen2.5-1.5B loses 5 % over the same range
  ([#1488](https://github.com/SLM-OS/SLM-Operating-System/issues/1488)).
- **These SLM-OS figures predate the tokenizer fix and were not re-measured.**
  They were measured with SLM-OS splitting Llama 3's `llama-bpe` with GPT-2's
  rule ([#1486](https://github.com/SLM-OS/SLM-Operating-System/issues/1486)):
  p1 was 68 tokens on SLM-OS and 66 on llama.cpp, the 512-token prompt 540 and
  the 2048-token prompt 2280 (p1 and 2280 from the board's `slm stats`, 540
  from SLM-OS's tokenizer run on the host:
  [`host-tokenizer-1486.txt`](evidence/bench-2026-12/jetson-slmos-llama/host-tokenizer-1486.txt)),
  so its long-prompt TTFTs cover 5 % and 11 % more tokens; per token, its
  2048-token prefill is still about 9 times slower. Since the fix SLM-OS
  tokenizes them to 66, 512 and 2048, llama.cpp's counts (66 on the board,
  [evidence][m-tok1486]; 512 and 2048 from the host tokenizer corpus,
  `docs/testing.md`); the decode and time-to-first-token rows above
  stay as measured. Only the greedy agreement was re-measured
  ([Output agreement](#output-agreement-with-llamacpp)).
- **Stop at EOS.** On the long prompts SLM-OS and Ollama stop at the
  end-of-turn token (SLM-OS after 147 and 159 tokens, Ollama after 191 and
  161); llama-server runs to 256 (`ignore_eos`). Decode after a long prompt is
  the rate over those tokens.
- `slm outcheck 0` passed (16 of 16 identical) on all 3 boots, and every load
  printed `rms_norm_eps=1.00e-05 (from llama.attention.layer_norm_rms_epsilon)`.
- **Power.** Wall power was not measured: labctl's power tools
  ([labctl#94](https://github.com/johnjezl/Embedded-Lab-Control/issues/94)) have
  not landed. The Linux figures are the on-board `tegrastats` reading, as in
  the Qwen table.

## Other models, the CPU path and the Pi 5

| Model or path | SLM-OS | llama.cpp on the same board | Manifest |
|---|---|---|---|
| Llama-3.2-1B-Instruct Q4_K_M, GPU program (Jetson) | D1: **output wrong from the first token** (`slm outcheck` FAIL at step 0, CPU top-2 margin 4.4; [#1431](https://github.com/SLM-OS/SLM-Operating-System/issues/1431)), so its D1 speed (57.9 tok/s) supports no claim. Fixed since (#1431, #1468): measured with D1's method in [Llama-3.2-1B against Linux](#llama-32-1b-against-linux-jetson), 57.12 tok/s decode | CUDA: tg256 69.4 tok/s, TTFT 41.1 ms (D1) | D1: [SLM-OS][m-js1], [Linux][m-jl32] |
| Llama-3.2-1B, CPU path (Jetson) | correct output; 0.474 tok/s, TTFT 142.5 s (n=5, **[below method]**: 1 boot) | `-t 1` 5.82 tok/s; `-t 6` 29.5 tok/s | same |
| SmolLM2-135M-Instruct Q4_K_M, GPU | **no GPU program**: hidden size 576 is not a multiple of 256, so `--gpu auto` runs the CPU path | CUDA: tg256 197.5 tok/s | [Linux][m-jlsmol] |
| SmolLM2-135M, CPU path, one thread (Jetson) | 2.744 tok/s, TTFT 22.9 s (n=15, 3 boots) | `-t 1` 40.6 tok/s | SLM-OS: Jetson boots [1][m-js1], [2][m-js2], [3][m-js3]; [Linux][m-jlsmol] |
| Qwen2.5-1.5B, CPU path, one thread (Jetson) | 0.395 tok/s [0.395-0.396], TTFT 160.8 s (n=6) | `-t 1` 4.80 tok/s (decode); `-t 6` 23.45 tok/s | SLM-OS: Jetson boots [1][m-js1], [2][m-js2], [3][m-js3]; [Linux][m-jl] |
| Qwen2.5-1.5B on the Pi 5 | **does not run** (see below) | `-t 4`: tg128 10.75 tok/s (board thermally throttled) | [Linux][m-pl] |
| SmolLM2-135M, CPU path (Pi 5) | 1.470 tok/s, TTFT 40.7 s (n=5, **[below method]**: 1 boot) | `-t 1` 52.7 tok/s; `-t 4` 75.4 tok/s | [SLM-OS][m-ps], [Linux][m-pl] |
| MNIST CNN, CPU ONNX engine (`model bench mnist 200`) | Jetson 1970 µs [1959-2004] (n=9, 3 boots); Pi 5 3537 µs (n=7, **[below method]**: 2 boots) | ONNX Runtime, same model: Jetson 158.9 µs one thread, 87.0 µs default; Pi 5 136.0 / 68.5 µs | SLM-OS: Jetson boots [1][m-js1], [2][m-js2], [3][m-js3], [Pi 5][m-ps]; ONNX Runtime: [Jetson][m-jl] (`ort-mnist.txt`), [Pi 5][m-pl] (`ort-mnist.txt`) |

- **D1's GPU results cover Qwen2.5-1.5B only.** Llama-3.2-1B's GPU program was
  wrong during D1 and was fixed afterwards (#1431, #1468); its GPU figures come
  from the D1-method run of 2026-12-08
  ([Llama-3.2-1B against Linux](#llama-32-1b-against-linux-jetson)).
- **The CPU path is far slower than llama.cpp**: 12 times slower than
  llama.cpp's single-thread decode on the Jetson for Qwen, and 36 times on the
  Pi 5 for SmolLM2 (one-boot figure, [below method]). SLM-OS's CPU forward pass
  is single-threaded
  ([#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170)). No CPU
  prefill comparison exists: the Jetson llama.cpp `-ngl 0` runs used the CUDA
  build, which offloads prompt evaluation to the GPU, so only their decode
  figures are CPU figures.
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

## What runs where

Status on `main` at the D1 commit. The per-capability fact sheets
([`fact-sheets/README.md`](fact-sheets/README.md)) carry the full matrix and the
reasons for every gap.

| Capability | QEMU ARM64 | Raspberry Pi 5 | Jetson Orin Nano | x86-64 (QEMU, bare-metal PC) |
|---|---|---|---|---|
| Boot to shell | ✅ | ✅ SD card | ✅ UEFI-direct only ([ADR 0018](adr/0018-jetson-uefi-direct-only.md)) | ✅ GRUB Multiboot2 |
| SMP, hardware-timer preemption | ✅ 4 cores | ✅ 4 cores | ✅ 6 cores, 2 clusters | ✅ |
| Networking | ✅ virtio-net | 🟡 MACB: DHCP and shell work, bulk traffic collapses (#1425) | ✅ USB Ethernet (usb0) and the onboard RJ45 (RTL8168H on PCIe) | 🟡 virtio-net in QEMU; no driver for the PC's NIC ([#243](https://github.com/SLM-OS/SLM-Operating-System/issues/243)) |
| Persistent storage | ❌ RAM-backed | ✅ SD card (FAT32, LittleFS image) | ❌ RAM-backed; models read from the ESP at boot | ❌ RAM-backed |
| Generative SLM, CPU path | ✅ small models (1 GB guest RAM; not measured in D1) | 🟡 SmolLM2-135M measured; Qwen2.5-1.5B does not fit | ✅ Qwen2.5-1.5B, Llama-3.2-1B, SmolLM2-135M | 🟡 SSE, not the primary target |
| Generative SLM, GPU | — | — | ✅ Qwen2.5-1.5B (one GPU program for the whole forward pass); Llama-3.2-1B since #1431 | ❌ blocked ([#185](https://github.com/SLM-OS/SLM-Operating-System/issues/185)) |
| Camera | — | — | ✅ IMX219 | — |
| Learned-policy framework (trained models only with `AI_WEIGHTS=real EVICTION_MODELS=ON`) | ✅ (`AI_SCHED=ON`) | ✅ framework on by default | ✅ framework on by default; MLPs can run on the GPU | ✅ (`AI_SCHED=ON`) |
| Hailo-8L NPU (Pi 5 AI HAT+) | — | ❌ inference never completes; path frozen ([ADR 0017](adr/0017-hailo-path.md)) | — | — |

Camera and the RJ45 work on main but were not re-measured in D1 (the RJ45 of
jetson-nano-1 has no cable).

## Learned kernel policies

SLM-OS makes its scheduling and page-eviction policies pluggable and ships
learned ones beside classical ones. The research question is whether a learned
policy does better than a classical one inside a kernel. The measurements
below answer it narrowly and leave most of it open.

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

`bench eviction-e2e`: fault % over SLM-OS's eight embedded traces, weight pool
128 MB, workspace 64 MB. Lower is better. Every cell was identical on all six
boots (three per board), so this bench has no run-to-run noise. Manifests:
Jetson boots [1][m-js1], [2][m-js2], [3][m-js3], [Pi 5][m-ps].

| Policy | single_inference | multi_model | hot_swap | burst_load | mixed_priority | gpu_contention | adversarial | multimodel_skew |
|---|---|---|---|---|---|---|---|---|
| lru (default; `slm` gives the same) | 79 | 82 | 75 | 54 | 86 | 72 | 100 | 75 |
| lfu | 79 | 82 | 75 | 54 | 86 | 72 | 100 | 50 |
| arc | 79 | 81 | 75 | 46 | 76 | 72 | 5 | 59 |
| first_candidate (trivial classical) | 55 | 69 | 69 | 66 | 56 | 66 | 4 | 51 |
| xgboost (learned) | 55 | 69 | 67 | 32 | 51 | 67 | 2 | 62 |
| mlp (learned) | 55 | 69 | 69 | 32 | 56 | 66 | 4 | **98** |
| cacheus (ensemble) | 55 | 69 | 67 | 32 | 50 | 67 | 2 | 59 |

A host simulator (slm-os-page-sim `485e2c2`, 5 seeds per cell) adds the offline
optimum, Bélády ([manifest][m-pagesim]):

| Policy | adversarial | burst_load | gpu_contention | hot_swap | mixed_priority | multi_model | multimodel_skew | single_inference |
|---|---|---|---|---|---|---|---|---|
| Bélády (offline optimum) | 2.8 | 31.9 | 64.6 | 62.5 | 45.3 | 58.6 | 50.6 | 55.3 |
| LRU (= ARC = SLM heuristic here) | 100.0 | 54.1 | 72.8 | 75.9 | 86.5 | 82.1 | 75.0 | 79.1 |
| XGBoost | 3.0 | 40.2 | 66.9 | 69.0 | 56.2 | 69.7 | 50.6 | 66.6 |
| MLP | 3.9 | 31.9 | 66.7 | 69.2 | 56.3 | 70.0 | 98.5 | 55.5 |
| CACHEUS | 15.7 | 45.4 | 72.8 | 69.2 | 70.5 | 75.9 | 50.6 | 67.1 |

What these show:

- The learned policies (XGBoost, MLP) and the CACHEUS ensemble fault less than
  the best of LRU, LFU and ARC on seven of eight scenarios: by 5 to 26 points
  on six, and by only 1 to 3 points on adversarial, where ARC is already at 5 %.
  They fault more on multimodel_skew.
- **A trivial classical policy matches most of that gain.** `first_candidate`
  equals the MLP on six of the eight scenarios (single_inference, multi_model,
  hot_swap, mixed_priority, gpu_contention, adversarial) and beats both learned
  policies on multimodel_skew. Only burst_load shows a clear learned advantage
  over it (32 against 66). The data supports "learned policies beat LRU, LFU and
  ARC on these traces", not "learned policies beat classical eviction".
- **The MLP fails out of distribution.** On multimodel_skew it faults on 98 % of
  accesses, against LRU's 75 % and the optimum's 50.6 %, on the board and in the
  simulator alike. Where it does fit the traces it reaches the optimum on
  burst_load (31.9 %) and comes within 0.2 points of it on single_inference.
- The traces are synthetic and were built by the same project that trained the
  models. No real workload trace has been replayed.
- The simulator and the kernel replay different trace implementations and
  disagree in several cells (ARC, XGBoost, CACHEUS); their numbers are not mixed.
- The older `bench eviction` verb gives XGBoost 214 faults on some boots and 108
  on others, state the bench does not reset
  ([#1442](https://github.com/SLM-OS/SLM-Operating-System/issues/1442)); one run
  of it cannot rank XGBoost.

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

| Workload | heuristic | ai_mlp | ai_ppo | ai_xgb |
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

Not measured, for lack of a harness: per-policy `select_victim` latency on
hardware, GPU eviction latency (the e2e replay does not route through the GPU
dispatcher), and XGBoost bit-equality on the UEFI-direct image.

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
1728 MHz on both OSes, Pi 5 2400 MHz.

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
| Blocking round trip, cross CPU (`bench ipc cross`) | p50 1584 ns, **mean 2.95 ms** | p50 8384 ns | **p50 10.0 ms** | p50 4222 ns | Partly (kernel tasks vs user threads; queue vs pipe). SLM-OS waits for a timer tick to wake the other CPU ([#1396](https://github.com/SLM-OS/SLM-Operating-System/issues/1396)): a known defect, no claim |
| Timer tick lateness (`bench irq`) | p50 416 ns | — | p50 638 ns | — | No Linux harness |
| Buffer write / read, 4 KiB × 1000 (`bench shared`) | 12849 / 11184 MiB/s | 12847 / 11004 | 7314 / 7105 | 10135 / 11253 | Yes: equal on the Jetson; SLM-OS 28-37 % slower on the Pi 5 |

Manifests: SLM-OS Jetson boots [1][m-js1], [2][m-js2], [3][m-js3], [Jetson Linux][m-jl] (`linux-kbench.txt`),
[Pi SLM-OS][m-ps], [Pi Linux][m-pl] (`kbench-root.txt`). The context-switch
figures agree with the ledger in [`perf/context-switch.md`](perf/context-switch.md)
(162.5 / 236.3 ns mean, 2026-12-06).

Image sizes: the Jetson D1 image is 9,521,664 bytes and the Pi 5 image 8,431,600
bytes ([manifest][m-img]).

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

- **SLM-OS board power.** No rail sensor is read and the lab plugs do not meter
  yet (labctl#94).
- **Jetson RJ45 in D1**, the **Pi OS console boot time**, **x86-64 boot time**
  and **Linux kernel image sizes**.
- **Qwen2.5-1.5B on the Pi 5** (does not load) and **Pi 5 Ethernet throughput**
  (#1425).
- **GPU figures for SmolLM2** (no GPU program). Llama-3.2-1B's GPU figures
  were measured after D1 (see above); its wall power was not (labctl#94).
- **CPU prefill against llama.cpp** (llama.cpp's runs offloaded it).
- **Cross-CPU wake latency** (#1396) and Linux counterparts for `bench irq`.
- **Per-policy eviction latency, GPU eviction latency and XGBoost
  bit-equality** on hardware (no harness).

The campaign report's section 12 gives the reason for each.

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
[m-nlu]: evidence/bench-2026-12/net/nano1-linux-usb/manifest.json
[m-nlp]: evidence/bench-2026-12/net/nano1-linux-ping/manifest.json
[m-npo]: evidence/bench-2026-12/net/pi5-pios/manifest.json
[m-nps]: evidence/bench-2026-12/net/pi5-slmos/manifest.json
[m-pagesim]: evidence/bench-2026-12/pagesim/manifest.json
[m-x3]: evidence/bench-2026-12/x3/manifest.json
[m-loc]: evidence/bench-2026-12/loc/manifest.json
[m-tests]: evidence/bench-2026-12/tests/manifest.json

*Last updated: 7 December 2026*
