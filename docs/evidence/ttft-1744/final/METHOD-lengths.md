# First token at other prompt lengths (#1744)

Written on 2026-12-24 (UTC), before the first boot of this measurement and **after the
main figures were known**. It is an addition, made because a reviewer of the results
found this: SLM-OS leads on prompts of 64, 512 and 2048 tokens, all multiples of the 64
rows its prompt matmuls compute at a time, and is behind llama.cpp on the only length
that is not one, 66. An earlier sweep of SLM-OS alone
(`../confirm/1823/boot1/sweep.jsonl`) has a step just past 64 tokens. So the main lengths
may show SLM-OS at its best. This measurement shows other lengths on both sides.

It replaces none of the main figures ([`METHOD.md`](METHOD.md)). It is a measurement of
two boots per side, below the five of the main one, and is published as such.
Deviations go to [`LOG.md`](LOG.md).

## What runs

- **Board and software**: jetson-nano-2; SLM-OS the image of the five main boots (commit
  `429a2dac3`, sha256 `a2d0e634503e62f16ea5eba548f0fb792517637923696e86aec9c7530e5b019d`,
  checked before each boot); llama.cpp `1579b025` with the server settings and GGUF files
  of the main runs.
- **Ollama is left out.** Its client unloads and warms up the model before every request,
  which took about 16 s per request in the main runs. The 264 requests of a boot would
  take about 70 minutes; the limit set for a boot was about 25. So nothing here is a
  statement about Ollama.
- **Lengths**, for both models: 32, 64, 65, 66, 80, 96, 100, 127, 128, 129, 130, 160, 192,
  193, 256, 257, 300, 512, 513, 1000, 2048 and 2049 tokens. None was dropped or changed.
  All are published, whatever they show.
- **Prompts** (`lengths/prompts/`): the document and chat template of the main prompts, cut
  to exactly the length with llama.cpp's tokenizer on the lab host
  (`tools/lengths_prompts.py`). At 64 (Qwen), 66 (Llama), 512 and 2048 tokens they are the
  main prompts themselves. Both sides get the same text; for Llama the server adds the
  first token `<|begin_of_text|>` itself, and SLM-OS's prompt contains it.
- **Requests**: six per length, one after the other, each with 4 output tokens. The first is
  left out, so five count. Greedy, context 4096.
- **Nothing is reused between requests**: `slm reset` on SLM-OS; `cache_prompt` false on
  the server. SLM-OS's `tokens_in` and the server's own `prompt_n` must equal the length
  for every request.
- **No energy windows.** `slm outcheck` once per model and SLM-OS boot.

## Boots

Two cold power-on boots per side, each after at least 45 s with the outlet off, in the
order SLM-OS 1, Linux 1, Linux 2, SLM-OS 2. Qwen, then Llama. The lengths go up on boot 1
and down on boot 2 of each side, so that a drift within a boot does not follow the length.

Clocks as in the main runs: Linux MAXN_SUPER with `jetson_clocks`, the power mode noted
as booted and 25W restored at the end; SLM-OS `clocks fixed`. Both are read back before and
after every length.

## Statistic and claims

A boot's figure is the median of its five counted requests; a side's figure is the mean of
its two boots, shown with both. The times are those of the main runs: SLM-OS's own stamp in
whole milliseconds, and on Linux the client's time, with the server's own prompt time beside
it.

- **SLM-OS ahead**: the boots of the two sides do not overlap, SLM-OS is at least 1.5 % below
  the client's time, and SLM-OS plus 1 ms is at least 1.5 % below the server's own prompt
  time.
- **SLM-OS behind**: the boots do not overlap and SLM-OS is at least 1.5 % above the
  client's time. The client's time includes HTTP and SLM-OS's does not, so the real deficit
  is larger than shown.
- Everything else: **not claimed**.

## Void runs

Nothing is void because of its value. A boot is void, and is repeated as a whole under the
next free number with the same order of lengths, if

- it was not a cold power-on boot, ran another image, or its script did not finish;
- a clock or power mode read-back differs, or a token count differs from the length;
- on Linux, a throttle or over-current counter went up during the runs. SLM-OS cannot read
  that counter, as in the main runs;
- on SLM-OS, `slm outcheck` fails, an `[ERROR]` line appears, or a prompt's text changes
  between requests or boots. These stop the measurement and are reported first.

At most two Linux boots are replaced. If a further one is void, its figures are published
marked as void and nothing is claimed from them. Void data stay in `lengths/raw/`. A
difference between the four output tokens of SLM-OS and of llama.cpp is reported and voids
nothing: the two are known to differ at steps where two tokens are nearly equally likely.
