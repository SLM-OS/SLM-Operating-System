# Documentation refresh, phase D1: benchmark campaign (2026-12-06/07)

D1 measured the numbers the refreshed docs (D2) will state, on jetson-nano-1 and pi-5-2, at
SLM-OS 602a5e55. Each figure below is the median over warm runs, with [min-max] and n. The
first run of each series is discarded. Each figure links the manifest of the run set that
holds its raw output. The manifest records the image or software versions, board, clocks,
power mode, model hash, command and date, plus the sha256 of every raw file.

The raw data is under [`docs/evidence/bench-2026-12/`](../../evidence/bench-2026-12/), and
the harness is under [`scripts/bench/`](../../../scripts/bench/). Most medians in this
document are printed by `scripts/bench/summarize-d1.sh`, whose output at the time of writing
is [`docs/evidence/bench-2026-12/summaries.txt`](../../evidence/bench-2026-12/summaries.txt).
The rest come from the named script or raw file in the row: `agree.py` (§4),
`pagesim_table.py` (§10), the ONNX Runtime and K8 raw logs, and arithmetic stated in the
row (Q5, energy per token).

**Quotability.** Rule: a quotable figure needs n ≥ 5 warm runs and, for SLM-OS, ≥ 3 boots.
A figure marked **[below method]** misses that rule, with the shortfall stated beside it. D2
may cite such a figure only as an observation with its n, not as a measured median.

The plan this follows is [`docs-refresh-0.md`](docs-refresh-0.md) §7, whose row IDs (Q1,
L3, B2, ...) are used here. This document edits no user-facing doc; D2 writes those.

## Contents

1. Headline: Qwen2.5-1.5B on the Jetson
2. Conditions and deviations from the D0 plan
3. Qwen2.5-1.5B, SLM-OS against Linux (Q, L)
4. Output agreement (Q6, L4)
5. Other models (M1, M2); 5b. Llama-3.2-1B on the GPU after #1468
6. Pi 5 (P1-P3, M3)
7. Boot time (B1-B3)
8. Network (N1-N6)
9. Kernel micro-benchmarks and their Linux counterparts (K)
10. Learned policies (R1-R9)
11. README-only numbers (X1, X2, O1)
12. Not measured, and why
13. Issues filed or updated
14. Board changes and power-on behaviour
15. Dissent

## 1. Headline: Qwen2.5-1.5B on the Jetson

jetson-nano-1 ran the same GGUF (sha256 `6a1a2eb6…`) and the same three 64-token prompts
(p1-p3), plus 512- and 2048-token prompts. All runs were greedy (temperature 0),
256 tokens, context 4096. Token counts match on all three runtimes (64, 512, 2048).

SLM-OS runs at GPU 1020 MHz, EMC 3199 MHz and CPU 1728 MHz. Those are exactly the clocks
Linux reaches in its fastest stock mode (MAXN_SUPER plus `jetson_clocks`). So the
matched-clock comparison and the fastest-stock-mode comparison are the same Linux run, and
the board's default 25W mode is reported beside it.

| | SLM-OS GPU program | llama.cpp CUDA (llama-server) | Ollama 0.40.21 |
|---|---|---|---|
| **Decode, tok/s, 64-token prompt (p1)** | **53.92** [53.90-53.94] (n=21, 3 boots) | 45.26 [45.25-45.27] (n=5) | 45.59 [45.57-45.65] (n=5) |
| **TTFT, 64-token prompt** | 76 ms [76-77] | **52.4 ms** [52.3-56.5] | 59.4 ms [58.9-60.1] |
| TTFT, 512 tokens | 564 ms [564-564] (n=15) | **270.0 ms** [270.0-270.3] | 279.0 ms [277.7-374.9] |
| TTFT, 2048 tokens | 2314 ms [2313-2314] (n=15) | **1100.4 ms** [1099.6-1100.8] | 1117.1 ms [1115.7-1119.7] |
| Decode after the 2048-token prompt | **51.17** [51.16-51.18] | 43.85 [43.84-43.86] | 44.20 [44.19-44.27] |
| Board input power during decode (VDD_IN) | not measurable (§12) | 18.8 W [18.7-18.8] | 18.6 W [18.6-18.8] |
| *25W mode (board default, dynamic clocks): decode p1* | — | 40.93 [40.92-40.94] | 41.25 [41.19-41.28] |
| *25W: TTFT 64 / 512 / 2048* | — | 60.3 / 302.9 / 1225.2 ms | 80.3 / 361.3 / 1307.0 ms |
| *25W: power during decode* | — | 16.8 W | 16.7 W |

Manifests: [SLM-OS boot 1](../../evidence/bench-2026-12/jetson-slmos/boot1/manifest.json),
[boot 2](../../evidence/bench-2026-12/jetson-slmos/boot2/manifest.json),
[boot 3](../../evidence/bench-2026-12/jetson-slmos/boot3/manifest.json);
[Linux MAXN_SUPER + jetson_clocks](../../evidence/bench-2026-12/jetson-linux/maxn-jc/manifest.json);
[Linux 25W](../../evidence/bench-2026-12/jetson-linux/25w/manifest.json).

What the headline supports:

- SLM-OS decodes Qwen2.5-1.5B **16-19 % faster** than llama.cpp at the same clocks: 19 %
  against llama-server (45.26 tok/s, the same request shape) and 16 % against llama-bench
  tg256 (46.39 tok/s, no server). It is 18 % faster than Ollama (45.59). After a 2048-token
  prompt the margin is 17 % against llama-server (51.17 against 43.85) and 14 % against
  llama-bench at depth 2048 (44.80).
- SLM-OS's **TTFT is worse**: 1.45 times llama.cpp's at 64 tokens, and 2.1 times at 512 and
  at 2048 tokens. At equal prompt lengths its prefill runs at 939 tok/s (64 tokens) and 894
  tok/s (2048), against llama-bench's 1375 tok/s (pp64) and 1872 tok/s (pp2048). The docs may say "beats" only for decode.
- Ollama matches llama.cpp to within 1 % on decode. Its TTFT is behind llama.cpp's by 13 / 3 /
  1.5 % at 64 / 512 / 2048 tokens at MAXN, and by 33 / 19 / 7 % in 25W mode.

## 2. Conditions and deviations from the D0 plan

**Boards.** The work used jetson-nano-1 (Jetson Orin Nano Engineering Reference Developer
Kit Super, 8 GB) and pi-5-2 (Raspberry Pi 5 Model B Rev 1.1, 8 GB), as the D1 brief set.
D0 §7.1 named jetson-nano-2, so every Jetson figure here is from nano-1. The earlier nano-2
figures (P6) are therefore not directly comparable; the decode figure agrees with them
(53.56-53.79 there, 53.90-53.94 here).

**Images.** All SLM-OS images were built at 602a5e55 with no modified tracked files; the
build manifests are in [`images/`](../../evidence/bench-2026-12/images/manifest.json). The
boot banners read `602a5e55-dirty`, because the build stamp
(`cmake/gen_build_info.cmake`) counts untracked files. At build time the only untracked
paths were this campaign's own `scripts/bench/`, `docs/evidence/bench-2026-12/` and this
document, none of which the kernel build reads. A rebuild of `jetson-d1` from a fresh
checkout of 602a5e55 is byte-identical to the D1 image once the embedded build path and
build time are neutralised (`scripts/bench/bincmp.py`: 0 differing bytes; shader sha256
identical), so no untracked file was compiled in:
[`images/clean-rebuild.txt`](../../evidence/bench-2026-12/images/clean-rebuild.txt). The
Pi 5 image came from the same tree in the same run and was not rebuilt.

- Jetson ran `jetson-d1`: `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON AI_WEIGHTS=real
  EVICTION_MODELS=ON`, bin sha256 `58dea8d1…`. It booted UEFI-direct from
  `\EFI\BOOT\BOOTAA64.efi` on the NVMe ESP, with the GGUFs under `\slmos\models`.
- Pi 5 ran `pi5-d1`: the same flags with `PLATFORM=RASPI5`.
- `AI_WEIGHTS=real` links the trained scheduler MLP. The PPO actor stays synthetic, because
  no `ai_weights_ppo_real.c` exists.
- WORK_STEALING is on by default on Jetson: the `jetson-d1-ws` image differs from
  `jetson-d1` only in 12 build-stamp bytes, so it was not needed.

**Linux.**

- Jetson: JetPack 6.2.1 (L4T R36.4.7, kernel 5.15.148-tegra) on the SD card; llama.cpp
  1579b025 built with CUDA 12.6; Ollama 0.40.21 (Ollama's own JetPack build); ONNX Runtime
  1.23.2.
- Pi: Raspberry Pi OS (Debian 13, kernel 6.12.75+rpt-rpi-2712); llama.cpp 1579b025 (CPU);
  ONNX Runtime 1.32.0.

The same llama.cpp commit runs on both boards.

**Method.**

- llama-bench: `-r 6`.
- llama-server and Ollama: `scripts/bench/llm_http_bench.py`, 6 runs per prompt, `ignore_eos`
  where the API allows it.
- Ollama: `raw: true`, `top_k 1`, `num_ctx 4096`, and every layer on the GPU (`ollama ps`:
  100 % GPU).
- **Ollama keeps a host-RAM prompt cache that no option turns off**, so every Ollama run unloads the model
  (`keep_alive: 0`), sends a 1-token warm-up and then the timed request. The first attempt,
  without the unload, measured cached TTFTs of about 25 ms and is kept under
  `jetson-linux/maxn-jc/superseded/`, unused.
- SLM-OS: `scripts/bench/slmos_shell.py` over the telnet shell. Each run is `slm reset 0`
  plus `slm prompt 0 --raw --max 256`, and the long prompts are sent whole on one line
  (`SHELL_MAX_LINE` 32768).
- TTFT: SLM-OS's figure is the kernel's own `[slm] ttft=`. Linux's is wall time from the
  HTTP request to the first streamed token, which adds HTTP overhead to Linux's side only.

**Clocks.**

- SLM-OS: every block records `cpu`, `clocks` and `slm gpu`.
  - CPU: NDIV 135 = 1728 MHz on all six cores.
  - EMC: 3199 MHz under the BPMP bandwidth-manager floor, with 0 drops on every boot.
  - GPC: 1020 MHz.
- Linux: `env.txt` snapshots the clocks before and after every part. Under MAXN_SUPER +
  `jetson_clocks` they are GPU 1020 MHz fixed, EMC 3199 MHz and CPU 1728 MHz.
- 25W: GPU 306-918 MHz, CPU up to 1344 MHz and EMC up to 3199 MHz, all dynamic.

**Boot timing.** Two quantities are timed, each with its own method:

- *Power-on → console prompt*: labctl `boot_test`, whose duration runs from power-on to the
  pattern on the serial console.
- *Power-on → network*: labctl `power_off`, at least 45 s off, `scripts/bench/boot_net_time.py`
  started, then labctl `power_on`. The poller tries ping and the TCP port in a loop. While
  the board is down each try blocks on `ping -W1` and a 0.5 s connect, so its resolution is
  about 1.6 s; the times below carry that granularity. Power-on is
  the claim renewal stamped by that call (`expires_at` − 1800 s), and the poller started
  0.01-0.24 s before it on every boot.
- A first attempt derived power-on from `boot_test`'s end time and duration. Its result
  drifted by up to 10 s (JetPack's ping arrived 50-61 s after "power-on", while `login:`
  came at 51-53 s), so its network columns (`boot/boots.tsv`) are superseded by
  `boot/pon.tsv`.

**Linux kernel benchmarks** ran as root under SCHED_FIFO. A first Pi OS run without root is
kept as `pi5-linux/superseded/` and not used.

**Thermal caveat (Pi 5).** During the Qwen llama-server runs on Pi OS the Pi reached 84 °C
and reported `get_throttled 0xe0008` (`pi5-linux/qwen/env.txt`). Its Qwen figures are
therefore a throttled-board result. SmolLM2 and the kernel runs did not throttle.

## 3. Qwen2.5-1.5B, SLM-OS against Linux (Q, L)

All on jetson-nano-1. "Linux" is MAXN_SUPER + `jetson_clocks` unless the row says 25W.

| Row | Measure | SLM-OS | Linux | Claims this supports |
|---|---|---|---|---|
| Q1 / L1 / L3 | Decode tok/s, p1 / p2 / p3 | 53.92 / 53.92 / 53.91, [53.90-53.94] (n=21/15/15) [m1](../../evidence/bench-2026-12/jetson-slmos/boot1/manifest.json) [m2](../../evidence/bench-2026-12/jetson-slmos/boot2/manifest.json) [m3](../../evidence/bench-2026-12/jetson-slmos/boot3/manifest.json) | llama-server 45.26 / 45.25 / 45.27; Ollama 45.59 / 45.58 / 45.58; llama-bench tg256 46.39 [46.38-46.40] [m](../../evidence/bench-2026-12/jetson-linux/maxn-jc/manifest.json) | SLM-OS decode is 19 % above llama.cpp, 18 % above Ollama at identical clocks |
| Q2 / L1 | TTFT, 64 tokens | 76 ms [76-77]; prefill 68 ms (939 tok/s, `slm stats`) | llama-server 52.4 ms (prefill 50.9); Ollama 59.4 ms (prompt eval 54.4); llama-bench pp64 46.6 ms | SLM-OS TTFT is 45 % above llama.cpp's |
| Q3 / L2 / L3 | TTFT, 512 / 2048 tokens | 564 / 2314 ms; prefill 2290 ms at 2048 (894 tok/s) | llama-server 270.0 / 1100.4 ms; Ollama 279.0 / 1117.1 ms; llama-bench pp512 264.4 ms, pp2048 1093.9 ms | Long-prompt TTFT is 2.1 times llama.cpp's: prefill is SLM-OS's weak side |
| Q4 / L2 | Decode after 512 / 2048 prompt tokens | 53.34 [53.33-53.35] / 51.17 [51.16-51.18] | llama-server 45.12 / 43.85; Ollama 45.51 / 44.20; llama-bench tg128 at depth 512 / 2048: 46.14 / 44.80 | The decode lead holds at depth (17-18 %) |
| Q5 / L8 | Decode DRAM bandwidth | 53.2 GB/s = 52.1 % of 102.3 GB/s (`slm stats --gpu`; plan bytes 942 MiB = 0.988 GB per token, weights + KV) | same bytes × 45.26 tok/s = 44.7 GB/s = 43.7 % (ADR 0005 method; arithmetic, not measured on Linux) | SLM-OS moves the same bytes per token 19 % faster |
| Q7 / L6 | CPU path, single thread, p1 | 0.395 tok/s [0.395-0.396], TTFT 160.8 s (n=6, 16 tokens) | llama-bench `-ngl 0 -t 1`: tg128 4.80 tok/s; `-t 6`: 23.45 tok/s (decode only, see note) | SLM-OS's CPU-path decode is 12 times slower than llama.cpp's single-thread decode (#1170) |
| Q8 | Model load | `slm load` 346 ms [344-349] (n=3 boots; zero-copy from the pages the EFI stub filled) | — | Load time; the ESP read itself was not captured (§12) |
| Q9 / L7 | Peak memory | 1184 MB at `--ctx 4096`, 1084 MB at `--ctx 512` (weights + KV + GPU arena) | llama-server VmHWM 1.78 GB (process RSS, unified memory) | Not the same quantity: no "less memory" claim |
| L5 | Power | not measurable | VDD_IN during decode: llama.cpp 18.8 W, Ollama 18.6 W; idle 7.5 W. 25W mode: 16.8 / 16.7 W, idle 6.5 W | Linux energy per decoded token is 0.42 J (llama.cpp) and 0.41 J (Ollama) |
| Q6a | `slm outcheck 0` | PASS (identical), 12 prompt tokens, 16 steps, all 3 boots | — | GPU program matches SLM-OS's CPU path |
| Q6c | `slm gpu opcheck 0` | 0 failed (boots 2, 3) | — | Every op within tolerance |

Notes:

- **The llama.cpp CPU prefill figures are not CPU figures** and are not quoted. The Jetson
  llama-bench `-ngl 0` runs used the CUDA build (records show `"backends": "CUDA"`,
  `no_op_offload 0`), which offloads batched prompt evaluation to the GPU: one thread gives
  435 tok/s pp64 against 4.80 tok/s decode, while the CPU-only Pi build gives 16.8 against
  7.9. Only the tg128 (decode) values of the `bench-cpu-*` records are CPU figures. This
  applies to every Jetson `bench-cpu-*` file (MAXN, 25W, SmolLM2, Llama-3.2). A CPU prefill
  comparison needs a re-run with `--no-op-offload 1` or a CPU-only build.
- Q8 is n=3, one cold load per boot **[below method]**; Q9 is one reading per context size
  per boot **[below method]**; both are single readings of a deterministic quantity (the
  three load times agree within 5 ms, the peak memory is identical on all boots).
- Q6d: `slm gpu golden` was run (boot 1) but printed zero attempts for every op, so it gives
  no result.
- On the 512-token prompt SLM-OS stops at end-of-sequence after 113 tokens and Ollama
  after 114, so both decode figures there cover about 113 tokens. llama-server ignores EOS
  and decodes 256.
- llama-server's VmHWM counts the process's resident pages; on the Jetson's unified memory
  the CUDA allocations are part of it, but not necessarily all of them.

## 4. Output agreement (Q6, L4)

`scripts/bench/agree.py`. The reference is llama-server's greedy run with top-2
log-probabilities. "Agree" is the number of reference tokens matched byte for byte before
the first divergence. The margin is top-1 minus top-2 log-probability at that step; it
equals the logit margin, and a small one means a near-tie.

| Pair (Qwen2.5-1.5B) | p1 | p2 | p3 |
|---|---|---|---|
| Ollama vs llama.cpp CUDA | 256/256 | 256/256 | 256/256 |
| SLM-OS GPU vs llama.cpp CUDA | 49 (margin 0.161) | 82 (0.006) | 19 (0.035) |
| llama.cpp CPU on Pi 5 vs llama.cpp CUDA | 55 (0.032) | 111 (0.012) | 19 (0.035) |

| Pair (SmolLM2-135M) | p1 |
|---|---|
| SLM-OS CPU (Jetson and Pi 5) vs llama.cpp CUDA | 13 (0.162) |
| llama.cpp CPU on Pi 5 vs llama.cpp CUDA | 13 (0.162) |

What this supports:

- Ollama is llama.cpp: their greedy outputs are identical.
- SLM-OS diverges from llama.cpp at low-margin steps (0.006-0.16). On p2 and p3 the
  margins (0.006, 0.035) are near-ties, and on p3 llama.cpp's own CPU build diverges at the
  same step with the same margin.
- On p1 SLM-OS flips at a margin of 0.161 (step 49), a step that llama.cpp's CPU build
  passes; that build diverges later, at 0.032 (step 55). So SLM-OS's numerical difference
  from llama.cpp CUDA is larger than llama.cpp's CPU-vs-CUDA difference.
- This is evidence of ordinary numerical difference, not of a defect: no divergence happens
  at a confident step, and SLM-OS's own outcheck passes. It does not show that SLM-OS is as
  close to the reference as llama.cpp's other backends.

## 5. Other models (M1, M2)

**SmolLM2-135M-Instruct Q4_K_M** (sha256 `8030f045…`):

| | SLM-OS (Jetson) | SLM-OS (Pi 5) | llama.cpp (Jetson, MAXN + jc) | llama.cpp (Pi 5) |
|---|---|---|---|---|
| GPU | **no GPU program**: hidden size 576 is not a multiple of 256; `--gpu on` refuses and `--gpu auto` runs the CPU path | — | tg256 197.5 tok/s; pp64 11.9 ms; server TTFT p1 17.6 ms, decode 187.0 | — |
| CPU, single thread | 2.744 tok/s, TTFT 22.9 s (n=15, 3 boots, 16 tokens) | 1.470 tok/s, TTFT 40.7 s (n=5, one boot, 256 tokens) **[below method: 1 boot]** | `-t 1` tg128 40.6 tok/s | `-t 1` tg128 52.7 tok/s; server `-t 4` decode 66.6, TTFT 331 ms |

Manifests: [Jetson SLM-OS](../../evidence/bench-2026-12/jetson-slmos/boot1/manifest.json),
[Pi SLM-OS](../../evidence/bench-2026-12/pi5-slmos/manifest.json),
[Jetson Linux](../../evidence/bench-2026-12/jetson-linux/smol-maxn-jc/manifest.json),
[Pi Linux](../../evidence/bench-2026-12/pi5-linux/manifest.json).

**Llama-3.2-1B-Instruct Q4_K_M** (sha256 `6f85a640…`):

- SLM-OS's GPU program accepts it and runs it at 57.9 tok/s (TTFT 96 ms, 904 MB peak).
- **Its output is wrong from the first token** ("A a a a in in …"): `slm outcheck` reports
  FAIL at step 0 with a CPU top-2 margin of 4.4. Filed as **#1431** (P1).
- SLM-OS's CPU path is correct ("I'd be happy to explain how virtual memory works…",
  matching llama.cpp) but runs at 0.474 tok/s, TTFT 142.5 s (n=5, one boot) **[below method: 1 boot]**.
- llama.cpp CUDA: tg256 69.4 tok/s, server decode 67.6, TTFT 41.1 ms. CPU `-t 1` gives 5.82
  tok/s and `-t 6` gives 29.5. [m](../../evidence/bench-2026-12/jetson-linux/llama32-maxn-jc/manifest.json)
- Recommendation for D2: until #1431 is fixed, docs say Llama-3.2-1B runs on SLM-OS's CPU
  path only. They do not list it as a GPU model.

The Llama 3.2 prompts (`scripts/bench/prompts/llama32/`) carry a literal
`<|begin_of_text|>` for SLM-OS, which adds no BOS, and omit it for llama-server, which adds
BOS itself.

## 5b. Llama-3.2-1B on the GPU after #1468 (2026-12-08)

Added after D1, once #1431 (RoPE) and #1468 (RMSNorm epsilon read from the GGUF) had
merged. Same method as §1-§4: jetson-nano-1, the same harness, greedy, 256 tokens, context
4096, matched clocks (Linux MAXN_SUPER + `jetson_clocks`; SLM-OS GPU 1020 / EMC 3199 / CPU
1728 MHz, from each block's `cpu` and `clocks` output), first run of each series dropped, n ≥
5, SLM-OS over 3 boots of image 05ea3791 (bin sha256 `dbc1a0b8…`). The GGUF is the #1414 pin
(sha256 `6f85a640…`, 807,694,464 bytes) on every side; Ollama's blob has the same hash.

Harness changes: `bench_prompts.py --chat llama3` built 512- and 2048-token Llama 3 prompts
(`L512`, `L2048`, with and without the literal BOS; 512 and 2048 tokens by llama.cpp's count
including BOS). `slmos-qwen-block.sh` takes `PROMPT_DIR` and an `outcheck` part;
`jetson-linux-llm.sh` takes `OLLAMA_MODEL`. The D1 short prompts p1-p3 are 66 tokens with
BOS on llama.cpp, not 64; they were kept unchanged.

| | SLM-OS GPU program | llama.cpp CUDA (llama-server) | Ollama 0.40.21 |
|---|---|---|---|
| Decode, tok/s, p1 | 57.12 [55.40-57.49] (n=18, 3 boots) | 67.52 [67.51-67.53] (n=5) | **67.81** [67.71-67.96] (n=5) |
| Decode, p2 / p3 | 56.37 / 55.73 (n=15 each) | 67.47 / 67.28 | 67.75 / 67.86 |
| TTFT, p1 | 96 ms [96-96] | **41.2 ms** [41.2-45.5] | 47.0 ms [46.9-47.2] |
| TTFT, 512-token prompt | 832 ms [831-832] (n=15) | **200.7 ms** [200.7-201.2] | 207.9 ms [207.1-238.0] |
| TTFT, 2048-token prompt | 8174 ms [8164-8177] (n=15) | **813.2 ms** [812.8-813.3] | 832.8 ms [830.9-835.3] |
| Decode after the 512 / 2048-token prompt | 50.24 (147 tokens) / 32.42 (159) | 66.21 / 63.19 (256 each) | **67.15** (191) / **64.79** (161) |
| Board input power during decode, p1 (VDD_IN) | not measurable (§12) | 20.8 W [20.8-20.8] | 20.6 W [20.3-20.7] |

llama-bench: tg256 69.47 tok/s; pp64 33.7 ms, pp512 198.4 ms, pp2048 813.1 ms; tg128 at depth
512 / 2048: 68.57 / 65.91 tok/s. llama-server VmHWM 1,720,492 kB.

Manifests: [SLM-OS boot 1](../../evidence/bench-2026-12/jetson-slmos-llama/boot1/manifest.json),
[2](../../evidence/bench-2026-12/jetson-slmos-llama/boot2/manifest.json),
[3](../../evidence/bench-2026-12/jetson-slmos-llama/boot3/manifest.json),
[Linux](../../evidence/bench-2026-12/jetson-linux/llama32-1468-maxn-jc/manifest.json). The
medians are printed by `scripts/bench/summarize-llama-1468.sh`, whose output is
[`summary-llama-1468.txt`](../../evidence/bench-2026-12/jetson-slmos-llama/summary-llama-1468.txt).

**Agreement** (`agree.py` against llama-server's top-2 run):

| Llama-3.2-1B pair | p1 | p2 | p3 |
|---|---|---|---|
| Ollama vs llama.cpp CUDA | 256/256 | 256/256 | 256/256 |
| SLM-OS GPU vs llama.cpp CUDA (each of 3 boots) | 249 (margin 0.049) | 65 (0.023) | 26 (0.010) |

- `slm outcheck 0` passed (identical, 16 steps) on all 3 boots; every load printed
  `rms_norm_eps=1.00e-05 (from llama.attention.layer_norm_rms_epsilon)`.
- **Deviation: the prompts are not token-matched.** SLM-OS's tokenizer uses the GPT-2 split
  for Llama 3's `llama-bpe` pre-tokenizer (**#1486**, filed here): `slm stats` shows p1 as 68
  tokens (llama.cpp 66: each `\n\n` after a header followed by text is two tokens, 198 198,
  instead of 271) and the 2048-token prompt as 2280; SLM-OS's tokenizer run on the host gives 540 for the
  512-token prompt and shows the 198 198 split
  ([`host-tokenizer-1486.txt`](../../evidence/bench-2026-12/jetson-slmos-llama/host-tokenizer-1486.txt)).
  Image, model and ESP before/after outputs:
  [`lab-notes.txt`](../../evidence/bench-2026-12/jetson-slmos-llama/lab-notes.txt). The TTFTs at 512 and 2048 therefore cover 5 % and 11 % more tokens on
  SLM-OS, and the agreement compares outputs for slightly different inputs. All divergences
  are at margins of 0.010-0.049. No llama.cpp CPU run was made for Llama, so there is no
  CPU-to-CUDA baseline for these margins (as §4 had for Qwen).
- **SLM-OS is slower than llama.cpp on Llama**, unlike Qwen: decode is 15 % below
  llama-server, 16 % below Ollama and 18 % below llama-bench; TTFT is 2.3, 4.1 and 10 times
  llama.cpp's at the three prompt lengths.
- **Decode drifts down within a boot**: on every boot the short-prompt decode falls with run
  order (56.8-57.6 tok/s on the first six p1 runs, 55.4-55.5 on the last, the `stats` block's p1
  after p2 and p3), so the p2 / p3 medians reflect run order, not the prompt. At the late-run
  speed the gap to llama-server is 18 %. Qwen showed no such drift (§1). Not investigated.
- **Long contexts slow it sharply** (**#1488**, filed here): over the 2280-token prompt the
  prefill rate is about 280 tok/s (`slm stats`: 2280 tokens in 8145 ms) against 2519 tok/s
  for llama.cpp, and decode afterwards is 43 % below the short-prompt speed (llama.cpp 6 %,
  SLM-OS on Qwen 5 %).
- **Stop at EOS.** SLM-OS and Ollama stop at the end-of-turn token on the long prompts;
  llama-server runs to 256 (`ignore_eos`). The decode-after figures are over the token counts
  shown.
- **Power.** The wall-power add-on needs labctl's power tools (labctl#94), which are still
  open, so it was skipped. The Linux figures are `tegrastats` VDD_IN, as in §1.
- **Prefill, short prompt.** `slm stats` after p1 reports 68 tokens in 91 ms (745 tok/s);
  llama-server's prefill is 40.0 ms for 66 tokens.

## 6. Pi 5 (P1-P3, M3)

| Row | Measure | SLM-OS | Linux | Claims this supports |
|---|---|---|---|---|
| P1 | Qwen2.5-1.5B | **does not run**: the Pi has no UEFI model delivery, `slm xload` over telnet stalls (#1425), and the 512 MB weight pool is smaller than the 1065 MB of weights | llama.cpp `-t 4`: tg128 10.75 tok/s, pp64 1073 ms; server decode 9.26 tok/s, TTFT 1455 ms (throttled, §2) [m](../../evidence/bench-2026-12/pi5-linux/manifest.json) | The fact sheets' "SLM on Pi 5 ✅" holds for SmolLM2 only |
| P1 | SmolLM2-135M | 1.470 tok/s, TTFT 40.7 s (CPU path; 1 boot, **[below method]**) [m](../../evidence/bench-2026-12/pi5-slmos/manifest.json) | llama.cpp `-t 1` 52.7 tok/s; `-t 4` 75.4 tok/s | SLM-OS's CPU-path decode is 36 times slower per thread on the Pi (#1170; one-boot figure, [below method]) |
| P3 / M3 | MNIST CNN, CPU, `model bench mnist 200` | Pi 5: 3537 µs [3536-3568] (n=7, 2 boots, **[below method: 2 boots]**); Jetson: 1970 µs [1959-2004] (n=9, 3 boots) | ONNX Runtime CPU, same model (sha256 `5c688690…`): Pi 136.0 µs single-thread, 68.5 µs default threads (warm runs 2-6); Jetson 158.9 / 87.0 µs | ONNX Runtime is 12-26 times faster than SLM-OS's CPU ONNX engine; no "faster than" claim for MNIST |

The Pi 5 MNIST figure is 7 times the 0.483 ms D0 cites (no sha, no provenance) and slower
than the Jetson's despite the Pi's faster cores. D1 did not establish why; D2 should not
quote the old 0.483 ms, and the gap is worth an issue before the Pi figure is used.

## 7. Boot time (B1-B3)

Same power-on method for both OSes on a board.

| Board | OS | Power-on → console prompt | Power-on → network (ping / TCP shell) | Claims this supports |
|---|---|---|---|---|
| jetson-nano-1 | SLM-OS (UEFI-direct, NVMe ESP, Qwen GGUF on the ESP) | `slmos>` 39.1 s [39.0-39.3] (n=7) | telnet 2323 45.8 s [45.6-46.7] (n=5) | |
| jetson-nano-1 | JetPack 6.2.1 (SD card, 25W) | `login:` 52.6 s [50.9-53.1] (n=5) | ping 52.2 s, ssh 53.9 s [52.8-54.4] (n=5) | SLM-OS reaches its shell 13.5 s before JetPack's login prompt and its network 8 s before JetPack's ssh |
| pi-5-2 | SLM-OS (SD card p1) | `slmos>` 13.65 s [13.6-14.1] (n=6) | telnet 2323 16.4 s [16.4-17.4] (n=5) | |
| pi-5-2 | Raspberry Pi OS (SD card p2/p3) | not measurable: Pi OS prints nothing on the labctl UART | ping and ssh 24.4 s [24.3-25.4] (n=5); `systemd-analyze` 12.4 s (kernel 2.8 + userspace 9.6) | SLM-OS's network comes up 8 s before Pi OS's |

Manifest: [boot](../../evidence/bench-2026-12/boot/manifest.json); the medians come from `scripts/bench/pon-calc.py` (network) and the `boot_test` durations (console), both printed at the end of `summaries.txt`.

- JetPack's `systemd-analyze` reports 20.3 s median [20.0-21.1] (n=4 boots, **[below
  method]**). It excludes the roughly 30 s of firmware (MB1/MB2/UEFI) that both OSes pay.
- The Jetson comparison is not storage-matched: SLM-OS loads from the NVMe ESP (with the
  Qwen GGUF read during boot) and JetPack from the SD card.
- B1 asked for ≥10 runs with and without models on the ESP; D1 has n=7 (Jetson) and n=6
  (Pi 5), with models only. The spread is 0.3 s and 0.5 s, so the medians are usable, but
  the run count is **[below method]** for B1/B3 and the no-models case was not measured.
- The Jetson console figures were transcribed from the `boot_test` results into
  `boot/boots.tsv`; the raw `boot_test` output is kept only for pi-5-2.
- On the Jetson, SLM-OS reaches its telnet shell 6.7 s after its console prompt, because of
  DHCP on usb0.
- Six of the seven Jetson console runs used labctl's 15 s cycle delay. The 45 s minimum
  applies after an OS poweroff, and SLM-OS has none.

## 8. Network (N1-N6)

**jetson-nano-1 has no cable on its RJ45**, so eth0 (RTL8168H on PCIe C8) was not measured.
Both OSes were measured on usb0, the same RTL8153 USB GbE adapter behind a USB 2.0 hub.

- The client is test-pc (iperf 3.16), on the same switch, on the same day.
- Each mode ran 6 × 20 s with `-O 2`, and the first run is discarded.
- The UDP figure is the rate received. The client offered 950 Mbit/s, but against SLM-OS
  it managed to send only about 340 Mbit/s (`sum_sent`), so SLM-OS's "0 % loss" to the board
  is at a throttled send rate. TCP to the board is flat at 338.9 Mbit/s on every run, which
  points to a receive ceiling.
- `remote_cpu_pct` is the board's own iperf3 CPU figure. SLM-OS reports the shell task's
  share of one core, and Linux reports process CPU, so the two are not comparable.

| Board, link | Mode | SLM-OS (3 boots, n=5 each) | Linux | Claims this supports |
|---|---|---|---|---|
| nano-1 usb0 | TCP to board | 338.9 / 339.5 / 338.9 Mbit/s | 355.4 [355.3-355.5] (1351 retransmits) | Linux is 5 % faster to the board |
| nano-1 usb0 | TCP from board | 326.5 / 327.6 / 326.2 | 346.6 [345.3-348.0] | Linux is 6 % faster from the board |
| nano-1 usb0 | UDP to board | 339.8, 0 % loss | 366.9 received, 67 % loss | |
| nano-1 usb0 | UDP from board | 370.6, 0 % loss | 337.0, 0 % loss | SLM-OS sends UDP 10 % faster |
| nano-1 usb0 | ping RTT, 100 × 0.2 s | boot 2: 49.2 ms avg (5.7-181); boot 3: 8.8 ms avg (1.7-17.3) | 8.9 ms avg (1.6-124) | One series per condition **[below method]**; SLM-OS's two series differ 5.6 times, so no latency claim |
| pi-5-2 eth0 (MACB) | TCP to / from board | **0.01-0.05 Mbit/s, 15 of 19 runs failed** (#1425) | 941.5 / 936.5 | SLM-OS's Pi 5 Ethernet does not carry bulk traffic |
| pi-5-2 eth0 | UDP to / from board | 11.3 Mbit/s with 98.9 % loss (1 run); the rest failed | 950.0 / 950.0, 0 % loss | |

Manifests: SLM-OS iperf under each
[jetson-slmos/bootN](../../evidence/bench-2026-12/jetson-slmos/boot1/manifest.json) (`iperf-usb0/`);
[Linux usb0](../../evidence/bench-2026-12/net/nano1-linux-usb/manifest.json),
[Linux ping](../../evidence/bench-2026-12/net/nano1-linux-ping/manifest.json),
[Pi OS](../../evidence/bench-2026-12/net/pi5-pios/manifest.json),
[Pi SLM-OS](../../evidence/bench-2026-12/net/pi5-slmos/manifest.json).

- SLM-OS's boot-2 ping ran straight after its iperf matrix and extras block; boot 3, run the
  same way, matched Linux. Boot 2 is reported, not dropped.
- The RJ45 figures in CLAUDE.md (941.5 / 940.6 Mbit/s, nano-2) were not re-measured here.

## 9. Kernel micro-benchmarks and their Linux counterparts (K)

SLM-OS uses the `bench` verbs corrected in #1417. Linux uses `scripts/bench/linux-kbench.c`
as root with SCHED_FIFO, the same counter (CNTVCT), the same iteration counts and one
sample per event. The Jetson runs at CPU 1728 MHz on both OSes; the Pi at 2400 MHz.

| Event | SLM-OS Jetson (n=6, 3 boots) | Linux Jetson | SLM-OS Pi 5 (n=6, 3 boots) | Linux Pi 5 | Same event? | Claims this supports |
|---|---|---|---|---|---|---|
| Yield-driven switch between two tasks pinned to one CPU (`bench context` / `yield`) | p50 160 ns [160-160] | p50 896 ns [864-896] | p50 241 ns [241-241] | p50 519 ns [519-519] | **Partly**: same pattern, but SLM-OS's kernel tasks yield without a syscall, while Linux's user threads pay syscall entry and exit | SLM-OS switches 5.6 times (Jetson) and 2.2 times (Pi) faster for this event |
| Blocking round trip, same CPU (`bench ipc same` / pipe) | p50 640 ns [640-672] | p50 5536 ns | p50 888 ns [871-889] | p50 2667 ns | **Partly**: the same round-trip shape, through different primitives (SLM-OS message queue vs Linux pipe) | Round trip is 8.7 / 3.0 times shorter, primitive-for-primitive, not system-call-for-system-call |
| Blocking round trip, cross CPU (`bench ipc cross` / pipe) | p50 1584 ns [1184-1984], **mean 2.95 ms** | p50 8384 ns | **p50 10.0 ms** (every sample) | p50 4222 ns | Partly | No claim: SLM-OS's cross-CPU wake waits for a tick (#1396), 10 ms on Pi 5 |
| Timer tick lateness (`bench irq`) | p50 416 ns [416-448] | — | p50 638 ns [574-740] | — | **No Linux counterpart** (no harness) | SLM-OS figure only |
| Buffer write / read, 4 KiB × 1000 (`bench shared` / `shared`) | 12849 / 11184 MiB/s | 12847 / 11004 MiB/s | 7314 / 7105 MiB/s | 10135 / 11253 MiB/s | Yes | Equal on Jetson; SLM-OS is 28-37 % slower on Pi 5 |

Manifests: [Jetson SLM-OS](../../evidence/bench-2026-12/jetson-slmos/boot1/manifest.json),
[Jetson Linux](../../evidence/bench-2026-12/jetson-linux/maxn-jc/manifest.json) (`linux-kbench.txt`),
[Pi SLM-OS](../../evidence/bench-2026-12/pi5-slmos/manifest.json),
[Pi Linux](../../evidence/bench-2026-12/pi5-linux/manifest.json) (`kbench-root.txt`).

- The SLM-OS context-switch figure (160 ns Jetson, 241 ns Pi 5) agrees with the
  2026-12-06 baseline cited in the ADR 0007 amendment (162 / 236 ns).

K8, compute benches on Jetson (boots 2 and 3, `slmos-extras-block.sh`):

All K8 rows are one run on each of two boots (the two agree), **[below method]**.

| Bench | Result |
|---|---|
| `bench matmul 100` | 1025 µs avg, 4.09 GFLOPS |
| `bench conv` | 628 µs avg |
| `bench quant` (matmul / int8 quantise sub-benches) | 4.09 GFLOPS, 0.249 GFLOPS, 1.67 GOPS |
| `bench gpu` | alloc 992 ns, clean 320 ns, invalidate 736 ns, integrity PASS |

K6 (image sizes): `jetson-d1.bin` is 9,521,664 bytes and `pi5-d1.bin` 8,431,600 bytes
(text, data and bss are in the image manifests). The JetPack and Pi OS kernel `Image` sizes
were not collected.

## 10. Learned policies (R1-R9)

Images built with `AI_WEIGHTS=real EVICTION_MODELS=ON`. Jetson results come from three
boots and Pi 5 results from three boots (Pi policy boots 7-9).

**R2, eviction quality, `bench eviction-e2e`.** Each cell is the fault % over SLM-OS's
embedded traces; weight pool 128 MB, workspace 64 MB.

| Policy | single_inference | multi_model | hot_swap | burst_load | mixed_priority | gpu_contention | adversarial | multimodel_skew |
|---|---|---|---|---|---|---|---|---|
| lru (= slm) | 79 | 82 | 75 | 54 | 86 | 72 | 100 | 75 |
| lfu | 79 | 82 | 75 | 54 | 86 | 72 | 100 | 50 |
| arc | 79 | 81 | 75 | 46 | 76 | 72 | 5 | 59 |
| first_candidate | 55 | 69 | 69 | 66 | 56 | 66 | 4 | 51 |
| xgboost | 55 | 69 | 67 | 32 | 51 | 67 | 2 | 62 |
| mlp | 55 | 69 | 69 | 32 | 56 | 66 | 4 | **98** |
| cacheus | 55 | 69 | 67 | 32 | 50 | 67 | 2 | 59 |

- Every cell is identical on all six boots (both boards, three each), so the noise floor of
  this bench is zero.
- Manifests: [Jetson](../../evidence/bench-2026-12/jetson-slmos/boot1/manifest.json),
  [Pi 5](../../evidence/bench-2026-12/pi5-slmos/manifest.json).

**R2 and Bélády, host simulator.** slm-os-page-sim 485e2c2, `scripts/benchmark.py --seeds
5`: 8 policies × 8 scenarios × 5 seeds. Fault %, mean over seeds; the standard deviation is
0 except where shown.

| Policy | adversarial | burst_load | gpu_contention | hot_swap | mixed_priority | multi_model | multimodel_skew | single_inference |
|---|---|---|---|---|---|---|---|---|
| Bélády (offline optimum) | 2.8 | 31.9 | 64.6 ±0.2 | 62.5 | 45.3 | 58.6 ±0.2 | 50.6 | 55.3 |
| LRU = ARC = SLM heuristic | 100.0 | 54.1 | 72.8 | 75.9 | 86.5 | 82.1 | 75.0 | 79.1 |
| LFU | 100.0 | 54.1 | 72.8 | 75.9 | 86.5 | 82.1 | 50.6 | 79.1 |
| XGBoost | 3.0 | 40.2 | 66.9 | 69.0 | 56.2 | 69.7 ±0.2 | 50.6 | 66.6 |
| MLP | 3.9 | **31.9** | 66.7 ±0.1 | 69.2 | 56.3 | 70.0 ±0.2 | **98.5** | **55.5** |
| CACHEUS | 15.7 | 45.4 | 72.8 | 69.2 | 70.5 | 75.9 ±1.4 | 50.6 | 67.1 |

[manifest](../../evidence/bench-2026-12/pagesim/manifest.json); `scripts/bench/pagesim_table.py` prints the table.

What R2 supports:

- The learned eviction policies cut faults substantially against LRU/LFU/ARC on six of eight
  scenarios. **But most of that gain is matched by `first_candidate`, a trivial classical
  policy** (`runtime/src/mm/eviction/registry.rs`): it equals MLP on single_inference,
  multi_model, hot_swap, mixed_priority, gpu_contention and adversarial (55/69/69/56/66/4),
  and beats MLP and XGBoost on multimodel_skew (51 against 98 and 62). Only burst_load (32
  against 66) shows a clear learned advantage over it; XGBoost and CACHEUS also edge it by
  2-6 points on hot_swap, mixed_priority and adversarial. The claim the data supports is "learned
  policies beat LRU/LFU/ARC on these traces", not "learned policies beat classical
  eviction".
- MLP matches the offline optimum on burst_load (31.9 % both) and comes within 0.2 points of
  it on single_inference.
- MLP fails on multimodel_skew: 98-98.5 % faults against LRU's 75 % and Bélády's 50.6 %.
  That is **R9's OOD result**, the same on the hardware and in the simulator.
- The simulator and the kernel disagree in several cells: ARC (simulator identical to LRU;
  kernel better on burst, adversarial and skew), XGBoost (burst 40.2 against 32, skew 50.6
  against 62) and CACHEUS (adversarial 15.7 against 2, mixed_priority 70.5 against 50). The
  two replay different trace implementations; D2 must not mix their numbers.

**`bench eviction` (#117)** gives lfu 97 / 368 faults, lru/mlp/slm 164, arc 286. **xgboost
gives 214 on four boots and 108 on two** (Pi boots 8-9), and cacheus gives 160 or 164: state
the bench does not reset. Filed as **#1442**; until it is fixed, a single run cannot rank
xgboost.

**R4, scheduler decision latency (`bench sched-policy`, 1000 decisions).**

| Policy | Jetson | Pi 5 |
|---|---|---|
| cpu-mlp, trained weights | 30.36 µs [30.33-30.38] (n=15) | 39.28 µs [39.25-39.33] (n=15) |
| ai_mlp on the GA10B (`gpu use sched on`) | 138 µs over **1** dispatch (first 423 µs); n=1 is not a figure | — |

- `ai_xgb` reports "no cascade active". Staging one needs a model file
  (`slm.sched_model_stage`), and none is on the UEFI-direct image.
- `bench sched-policy` has no heuristic or `ai_ppo` latency mode.

**R5 and R8, scheduling quality (`bench sched-policy --workload W --all`).** Deadline-miss %
per run, median [min-max]; Jetson n=18 (n=24 for ai_mlp mixed), Pi n=14.

| Workload | heuristic | ai_mlp | ai_ppo | ai_xgb |
|---|---|---|---|---|
| mixed, Jetson | 59.4 [6.2-100] | 37.5 [0-62.5] | 53.1 [0-100] | 31.2 [0-87.5] |
| mixed, Pi 5 | 81.2 [12.5-100] | 31.2 [0-93.7] | 53.1 [0-93.7] | 93.7 [31.2-100] |
| deadline-heavy, Jetson | 100 [0-100] | 100 [62.5-100] | 27.1 [8.3-100] | 22.9 [4.1-100] |
| latency-sensitive, Jetson | 87.4 [8.3-100] | 100 [12.5-100] | 62.4 [25-100] | 100 [100-100] |
| cpu-bound (OOD), Jetson, tasks/s | 852 [799-918] | 798 [764-1268] | 1174 [842-1220] | 965 [878-1175] |
| cpu-bound (OOD), Pi 5, tasks/s | 703 [702-704] | 807 [802-918] | 635 [615-1093] | 1034 [952-1128] |

What R5/R8 support:

- **Nothing about which scheduler is better.** Nearly every cell spans most of 0-100 %. The
  run-to-run spread (the noise floor, R8) is larger than any difference between the
  medians, on both boards.
- cpu-bound has no deadlines (0 % misses for every policy). Its tasks/s ranges overlap
  across policies on the Jetson; on the Pi 5 the heuristic, ai_mlp and ai_xgb ranges do
  not overlap (see Corrections).
- The workload bench runs `ai_xgb` although `bench sched-policy` reports no cascade staged.
  What ai_xgb executes in these runs was not established.

**R7, work stealing (`bench stealing`, 16 tasks queued to CPU 1).**

| | Jetson | Pi 5 |
|---|---|---|
| Burst wall time | 9994 µs [9018-14156] (n=15, 3 boots) | 17385 µs [16246-24752] (n=5, 1 boot, **[below method]**) |
| Burst tasks moved off CPU 1 | 10 [10-13] | 10 [10-14] |
| `--sustain`: tasks completed | 1133 [1130-1135] (n=6) | 390 [389-391] (n=2) |
| `--sustain`: share off CPU 1 | 80.4 % [79.9-81.3] (n=6) | 70.8 % [70.2-71.3] (**n=2**) |

- The Pi sustain figure has fewer than 5 runs and must not be quoted as a measured median.

**R3, GPU eviction.**

- With `gpu use eviction on` and `eviction policy mlp`, `bench eviction-e2e` made **0** GPU
  dispatch attempts: the e2e replay does not route through the GPU dispatcher.
- `nvgpu cold check` passes bit-level for the eviction pipeline (score `0x3f2c7335` against
  `0x3f2c7334`, within 1e-4). For the scheduler pipeline it prints "no reference" under real
  weights.
- So no GPU eviction latency was measured. **Missing harness**: a bench that drives
  `select_victim` through the GA10B pipeline and reports per-decision latency and the
  GPU-served ratio.

**R1, `select_victim` latency per policy.**

- `eviction stats` reports one running average across whatever ran: 579 µs on Jetson, with
  a minimum of 0 on fresh boots. That is not a per-policy figure.
- **Missing harness** on hardware: per-policy select latency exists only in the test kernel's
  `[BENCH]` lines (QEMU), which are not hardware figures.

**R6, XGBoost bit-equality.**

- `bench xgb-equiv` needs test-vector files on a FAT volume and a staged cascade. The
  UEFI-direct Jetson has no boot volume ("boot volume: unavailable").
- Not measured. **Missing harness**: the vectors embedded in the image, or delivered through
  the ESP like the models.

## 11. README-only numbers (X1, X2, O1)

| Row | Figure | Value | Manifest |
|---|---|---|---|
| O1 | QEMU test suite, ARM64 (`make test`) | 119 suites, 2870 tests: 2846 passed, 1 failed (`test_litmus_patterns_pass`, the known flake #1230), 23 ignored | [tests](../../evidence/bench-2026-12/tests/manifest.json) |
| O1 | QEMU test suite, x86-64 | 76 suites, 1771 tests: 1756 passed, 0 failed, 15 ignored | same |
| X1 | Per-board on-hardware test count | not run (hardware test suites were outside D1's board time) | — |
| X2 | Authored code lines (cloc, git-tracked) | **284,682**: C 184,089; Rust 41,523; headers 20,509; Python 14,638; shell 8,507; CUDA 7,516; Lua 2,477; assembly 2,378; CMake 1,860; make 1,185 | [loc](../../evidence/bench-2026-12/loc/manifest.json) |
| X2 | Vendored (`kernel/lib/`: FatFs, libfdt, LittleFS, Lua, lwIP, nanopb, wolfCrypt, wolfSSH, md5.c) | 321,500 | same |
| X2 | Generated (weight tables) | 102,298 | same |
| X3 | Trained models in the image | scheduler MLP 132,010 parameters (528,040 B fp32), PPO actor 132,010 (synthetic), eviction MLP 4,417 (int8 4,417 B CPU path; fp32 17,668 B for the GA10B), eviction XGBoost 16 trees / 809 splits compiled to code, MNIST CNN 26,143 B ONNX | [x3](../../evidence/bench-2026-12/x3/manifest.json) |

`scripts/bench/loc.sh` lists the vendored and generated paths, and
`scripts/bench/policy_bytes.py` counts the tables.

## 12. Not measured, and why

- **Board power under SLM-OS (Q10).** SLM-OS reads no rail sensor: `slm stats --power` prints
  "n/a (no rail sensor is read)". labctl's power plugs report no power either. Linux power
  comes from `tegrastats` VDD_IN, so there is no SLM-OS energy-per-token figure.
- **Jetson eth0 (N1, N2, N4).** nano-1's RJ45 has no cable, and the brief limited D1 to
  nano-1 and pi-5-2.
- **Pi 5 Qwen on SLM-OS (P1).** It cannot load (§6).
- **Pi 5 Ethernet on SLM-OS (N5).** The link carries almost nothing (#1425).
- **Pi OS console boot time (B3).** Pi OS prints nothing on the labctl UART; its network
  time is given instead.
- **ESP model read time (Q8).** The EFI stub's read timing goes to the boot console, which
  was not captured during the timed boots.
- **x86-64 boot (B4)** and the **Linux kernel `Image` sizes (K6).** Out of D1's two boards
  and time.
- **K2 Linux counterpart, K5 (cross-CPU wake latency), and bench `deadline` / `isolate`.**
  No harness on the Linux side; K5 is #1396.
- **R1, R3, R6.** The harnesses are missing; see §10.
- **SLM-OS SmolLM2 on the GPU.** There is no GPU program for hidden size 576.
- **Llama-3.2 GPU figures.** The output was wrong during D1 (#1431), so D1's speed supports no
  claim; §5b measures it after the fix. Its wall power was not measured (labctl#94).
- **On-hardware test counts (X1).** Not run.
- **D0 §7 rows not attempted in D1**, each for the reason given:
  - O2 (`boot_test` reliability ≥ 10 on the D1 image): the B1/B3 boots (7 Jetson, 6 Pi, all
    passed) are the only data; no ≥ 10 run was made.
  - O3 (camera), O4 (PMU probe), O5 (x86-64 boot, suite on hardware, NIC): outside the two
    boards' measurement time; O5 is off the two-board scope.
  - K4 Unix-socket round trip: `linux-kbench.c` implements yield and pipe only.
  - L7 Ollama RSS and GPU memory: not captured (only llama-server VmHWM).
  - M1 p2/p3 for SmolLM2 on SLM-OS (CPU path, p1 only, for time) and SmolLM2 on Ollama.
  - M3 GPU fastpath latency and `bench infer-stress`: not run.
  - Q4 1900-token generation: not run.
  - Q6b divergence on the 512/2048-token prompts: `agree.py` was run on p1-p3 only.
  - Q6d `slm gpu golden`: ran, printed no attempts (§3).
  - L1 re-run at llama.cpp ca89968a: D1 used 1579b025 on both boards instead.
  - R9 training distributions: the OOD result is shown (multimodel_skew, cpu-bound), but
    the training sets were not documented here.
  - B1 without models on the ESP (§7).

## 13. Issues filed or updated

- **#1431** (new, P1-high): GPU program gives wrong output for Llama-3.2-1B (outcheck FAIL at
  step 0, margin 4.4); the CPU path is correct.
- **#1486** (new, after D1, P1-high): Llama 3's `llama-bpe` pre-tokenizer falls back to GPT-2,
  so Llama prompts tokenize differently from llama.cpp (§5b).
- **#1488** (new, after D1, P2-medium): Llama-3.2-1B's GPU program slows down sharply with
  context (§5b).
- **#1442** (new, P3-low): `bench eviction` xgboost 214 vs 108 faults across boots of the same
  image.
- **#1425** (filed earlier in D1, P2-medium): Pi 5 eth0 bulk RX collapses (iperf3 about 0
  Mbit/s, xload stalls).
- **#1170** (updated): the measured per-thread CPU-path decode gap against llama.cpp `-t 1`:
  12 times on the Jetson; 36 times on the Pi 5 from a one-boot figure [below method].

## 14. Board changes and power-on behaviour

**jetson-nano-1** started on, in SD Linux, and ends on, in SD Linux. A plain power cycle
boots SD Linux (BootCurrent 0001), as before D1, and BootOrder was not changed.

- During D1, `\EFI\BOOT\BOOTAA64.efi` (the D1 image), `smollm2-135m…gguf` and
  `llama-3.2-1b…gguf` were put on the NVMe ESP with `scripts/jetson-uefi-deploy.sh --put`,
  and removed with `--rm`. The ESP passed fsck before and after each write.
- nvpmodel is back at 25W, the default. `jetson_clocks` was cleared by reboot.
- An Ollama systemd drop-in was added and then removed. An iperf3 server was started and
  stopped, and the RJ45 interface was brought up and down once.
- Left on the SD Linux root filesystem:
  - `/root/d1/`: the harness, results, the three GGUFs, a Python venv with onnxruntime
    1.23.2, and the llama.cpp 1579b025 build;
  - Ollama 0.40.21, installed as a service, with the `qwen-d1` model created from the GGUF;
  - the apt package `python3-venv`.

**After D1, the §5b Llama run (2026-12-08):**

- jetson-nano-1 started on, in SD Linux, and ends on, in SD Linux; a plain power cycle still
  boots SD Linux, and BootOrder was not changed. Its ESP's `SLMOS.efi` was replaced by the
  05ea3791 image (backup kept), booted three times with BootNext, and restored (sha256
  `2344cca7…` before and after); `llama-3.2-1b…gguf` was put on the ESP and removed. The
  ESP passed fsck before and after each write. nvpmodel was set to MAXN_SUPER by the Linux
  run and back to 25W; `jetson_clocks` was cleared by a reboot.
- Left on its SD Linux root filesystem: the Ollama model `llama32-1b-d1` and
  `/root/d1/Modelfile.llama32`; the updated harness in `/root/d1/bench/` (original kept as
  `jetson-linux-llm.sh.d1`) with the new prompt files; the results in
  `/root/d1/results/llama32-1468-maxn-jc/` and `/root/d1/results-llama32-1468.log`; and the
  helper files `mkprompts-1468.sh`, `ntok-1468.py` and `llama-tok-1468.log` in `/root/d1/`.

**pi-5-2** started off, with SLM-OS as the card's default, and ends off, with SLM-OS as the
card's default.

- p1's `kernel_2712.img` was replaced by the D1 image, and then restored from the kept
  original.
- `autoboot.txt` was enabled so Pi OS would boot, then renamed back to
  `autoboot.txt.disabled`. One boot after the restore reached `slmos>` in 12.2 s.
- Left on Pi OS: `~/d1/`, holding the harness, results, the llama.cpp 1579b025 build,
  SmolLM2 and MNIST models, and a venv with onnxruntime 1.32.0; and the apt packages
  `iperf3` and `python3-venv`.

**test-pc** (iperf client): `/root/d1-bench/` holds the iperf harness and results.

No BL31/TF-A was flashed, and no `files.lfs` was read through labctl.

## 15. Dissent

Arguments against reading the headline too strongly, and what this campaign did not
settle:

- **One board, one day.** Every Jetson figure is from jetson-nano-1. The SLM-OS decode
  spread is tiny (53.90-53.94 over three boots), but nano-2's 53.56-53.79 (P6) shows
  board-to-board or image-to-image differences of about 0.5 %. The 19 % decode margin is far
  outside that; small margins elsewhere (shared-memory throughput, usb0 TCP) are not.
- **Decode is not the whole story.** For an interactive request of 64 prompt tokens and 256
  output tokens:
  - SLM-OS finishes in about 76 ms + 4.73 s = 4.81 s;
  - llama.cpp in about 52 ms + 5.64 s = 5.69 s.
  At 2048 prompt tokens, SLM-OS's longer prefill eats most of the lead: 2.31 + 4.98 = 7.29 s
  against 1.10 + 5.84 = 6.94 s, so **llama.cpp finishes first**. "Faster than llama.cpp"
  needs that qualifier.
- **TTFT methods differ in Linux's disfavour,** and SLM-OS is still behind. SLM-OS's TTFT
  is an in-kernel stamp, and Linux's is HTTP wall time including the client; llama-server's
  internal prompt time is 1.5 ms shorter than its wall TTFT at 64 tokens and 6.6 ms at
  2048. A like-for-like stamp would
  widen SLM-OS's TTFT gap slightly, not close it.
- **The Linux runtimes are not tuned to the limit.** llama.cpp ran `-t 4` with default batch
  sizes and flash-attention left at its default (`flash_attn -1`, auto, in the llama-bench
  records), and Ollama ran its stock build. A
  tuned llama.cpp might close part of the decode gap. The figures compare SLM-OS with stock
  llama.cpp and Ollama, not with the best possible Linux.
- **Power is one-sided.** Without an SLM-OS power figure, nothing here supports a claim
  about efficiency. The Linux figure (18.8 W board input) includes a full OS idling at
  7.5 W.
- **The kernel micro-benchmarks favour SLM-OS by construction.** Its tasks are kernel tasks;
  Linux's are user threads crossing the syscall boundary. The ratios measure "an SLM-OS
  kernel task switch against a Linux user-thread yield", which is the honest comparison for
  an OS that runs its workloads as kernel tasks. They are not a statement that the same
  scheduler work costs less.
- **The learned-scheduler results are noise.** Nothing in R5 distinguishes the policies;
  D2 should say so rather than quote medians.
- **The learned-eviction results are clean but narrow.** The e2e bench and the simulator
  replay synthetic traces built by the same project that trained the models. The
  multimodel_skew failure shows how quickly that breaks. No real workload trace was
  replayed.
- **Thermal state on the Pi.** The Pi OS Qwen runs throttled (§2), so they understate an
  actively cooled Pi 5. No SLM-OS Qwen figure exists there to compare with anyway.
- **Learned eviction is mostly matched by a trivial policy.** `first_candidate` ties the
  learned policies on six of eight e2e scenarios (§10). The headline-friendly comparison
  against LRU overstates what learning adds.
- **SLM-OS's numerics are further from llama.cpp CUDA than llama.cpp's CPU build is** on p1
  (§4). No test here shows that matters for output quality, but "agrees with llama.cpp" is
  too strong.
- **The llama.cpp CPU prefill figures were offloaded to the GPU** (§3 note), so no CPU
  prefill comparison exists; the #1170 gap is a decode gap.
- **The Jetson boot comparison mixes storage** (NVMe ESP against SD card, §7).
- **Pi 5 boot comparison.** SLM-OS's "16.4 s to network" uses its telnet shell and Pi OS's
  "24.4 s" uses sshd. Both are "a remote shell accepts a connection", but sshd does more
  work at start-up.

## Corrections

**2026-12-08** (found by the fact critic of docs batch 1, PR #1466; values from
[`summaries.txt`](../../evidence/bench-2026-12/summaries.txt)):

- §3 Q7: the SLM-OS CPU-path decode median for Qwen2.5-1.5B is **0.395** tok/s
  [0.395-0.396] (n=6; warm runs 0.395, 0.395, 0.396, 0.396, 0.395, 0.395), not
  0.396. The "12 times slower" ratio is unchanged (4.80 / 0.395 = 12.2).
- §10 R5/R8: the cpu-bound tasks/s ranges do **not** all overlap on the Pi 5.
  Heuristic 703 [702-704], ai_mlp 807 [802-918] and ai_xgb 1034 [952-1128] are
  disjoint; ai_ppo 635 [615-1093] overlaps them (n=14). On the Jetson all four
  overlap. "Nothing about which scheduler is better" holds for the deadline-miss
  results; the cpu-bound throughput differs for three of the four policies on
  the Pi 5 only (one board, n=14; the Jetson does not reproduce it), with the
  caveat that what ai_xgb executes in these runs was not established.
