# #39: power of the clock governor on the Jetson

Wall-plug power, decode speed and energy per token of jetson-nano-1 before and
after the clock governor (#1714), and of Linux on the same board in the same
session, 2026-12-23 UTC. The results are in
[`results.md`, "Power and energy"](../../../results.md#power-and-energy).

| File | Content |
|---|---|
| [`METHOD.md`](METHOD.md) | What was measured and how, and the comparison rule; written before the counted runs |
| [`LOG.md`](LOG.md) | What happened, with every deviation and the rule for the repeats |
| [`summary.txt`](summary.txt) | Every figure and every comparison |
| [`windows.csv`](windows.csv) | One line per counted window |
| `raw/windows.jsonl` | Window limits and token counts, one line per window. `void`: not counted; `redo`: from a repeat boot, counted in place of a voided one |
| `raw/state-*.txt` | Clocks, power mode, temperatures and model output before and after the windows. The repeat boots are appended to cycle 1's files |
| `raw/power/samples-*.json` | labctl `power_samples` replies with every reading |
| `raw/power/window-*.json` | One labctl reply without readings, for a check of the meter |
| `raw/calls.jsonl` | Every power and serial-capture labctl call of the session; `sent` is when the message with the call was written, `result_at` when the answer came, so off times follow from `result_at` |
| `tools/` | The scripts that ran the windows, collected the replies and made the analysis |

Labels: `slmos-before`, `slmos-after` (default mode, `clocks auto`), `slmos-fixed`
(the same boot after `clocks fixed`), `linux-25w` and `linux-maxn` (MAXN_SUPER with
`jetson_clocks`), the last two alone or with the runtime.

Recompute everything from the raw files:

```bash
cd docs/evidence/clocks-39/power
python3 tools/analyze_39.py raw | diff - summary.txt
```

Images, built with `NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON`:

| Label | Commit | sha256 of `slmos.bin` |
|---|---|---|
| before | `75359df4` | `609ed76fa3556e794ae69fb887e57b68466093b654241a3240b3d4ed74d358fc` |
| after, fixed | `af7d7d1a` (same tree as `main` `bf4ad37a`) | `a649e4f287b4c32a21d0cf7a0479a346932c0e6ff374a06fb9a3bb93106ded5a` |
