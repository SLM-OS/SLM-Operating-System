# #1711 with #1710 and #1712 merged in, jetson-nano-2: confirmation run

Written 2026-12-22, before the image existed. Its sha256, git sha and flags go in `IMAGE.txt`.

The full run passed on 58acead1 (`docs/evidence/gpu-speed-1488/gqa-hd64/slmos/` in the PR). This
image adds #1710 and #1712, so it gets one boot for the checks and one for speed. A missed bar is a
failure: report it, no second boot to replace it.

Deploy and cold-boot from the session slot, as for 58acead1. On each boot: `kernel status` shows
the sha in `IMAGE.txt` without `-dirty`; `clocks` reads emc 3199 MHz, gpc0clk 1020 MHz, `0 drops`;
no `[ERROR]` line outside the deploy skill's list. No `clocks fixed` unless `IMAGE.txt` says the
image has #39's clock governor.

## Boot A: opcheck, outcheck, 540 tokens

    slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
    slm gpu opcheck 0
    slm outcheck 0
    slm load /boot/models/llama-3.2-1b-instruct-q4_k_m.gguf
    slm gpu opcheck 1
    slm outcheck 1
    host: python3 checks_1711.py <ip> lens 1
    host: python3 checks_1711.py <ip> gputexts 1

| Check | Pass |
|---|---|
| opcheck, both models | `0 failed` |
| `lm_head rows=1` time, both | 1800 to 2300 us: #1710's kernel ran |
| `gqa rows=64` time, both | at most 100 us: the tensor-core pair ran (58acead1: 32 to 34; `slm_gqa_w8` on Llama: 568) |
| outcheck, both models | `PASS (identical)` |
| 540 tokens, 32 greedy | GPU text identical to the CPU path's |
| 68 tokens and A8's 2559 tokens, GPU only | the same texts as 58acead1 (`ref/`): " a detailed overview" and "The SLM-OS" |
| fallback | no `slm_gqa_w8` line and no `no slm_mm_q6k_hmma_b1s` line on either boot |

`mm_* vs q8k rows=1 BAD` lines are information and do not count. `slm outcheck` cannot take the
2559-token prompt of check A8 (its prompt and its 128-position context are constants), so A8's
comparison with the CPU is not repeated here (#1720); its GPU text is.

## Boot 1: speed

    export RAW_1488=<results>/1711-merged-slmos
    python3 docs/evidence/gpu-speed-1488/tools/run_cycle.py slmos <ip> 1
    python3 confirm.py $RAW_1488 ../1711/raw/slmos-1.txt <boot A serial logs>

Bars: decode at least 99.5 % of the better of #1710's confirmation and #1711's two boots; first
token at most 1 ms above the better of the two.

| Series | Decode, tok/s: bar | predicted | First token, ms: bar | predicted |
|---|---|---|---|---|
| Qwen p1 | 62.28 | 62.6 | 69 | 68 |
| Qwen L512 | 61.51 | 61.8 | 482 | 481 |
| Qwen L2048 | 58.62 | 58.9 | 1974 | 1973 |
| Llama p1 | 72.86 | 80.1 | 84 | 76 |
| Llama L512 | 61.34 | 79.2 | 460 | 388 |
| Llama L2048 | 59.42 | 76.3 | 1873 | 1564 |

Texts: the same six as the baseline's. The outcheck lines of `state-slmos-1.txt` must say
`PASS (identical)`.

**Prediction.** The PRs change different kernels, so their savings per token should add:
time = (#1710's confirmation) - (baseline - #1711), in ms per token for decode and in ms for the
first token. For Llama p1: 13.66 - (17.28 - 16.12) = 12.49 ms, 80.1 tok/s. Qwen's attention is
unchanged by #1711, so Qwen should repeat #1710's confirmation. The prediction is not a bar. A
Llama figure more than 3 % away from it is reported as unexplained, even when the bar passes.

## Bring back

Boot logs, boot A's serial output, `$RAW_1488/` whole and the output of `confirm.py`. The boot
logs hold a MAC address: scrub the committed copies.
