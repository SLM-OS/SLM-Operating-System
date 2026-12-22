# #1543: idle and decode power of SLM-OS on the Jetson

Wall-plug power of jetson-nano-1 before and after the three #1543 changes, and
of Linux on the same board in the same session, 2026-12-21 and 2026-12-22 UTC. The
results are in
[`results.md`, "Power and energy"](../../results.md#power-and-energy).

| Change | PR | `main` commit |
|---|---|---|
| GPU clock gating (BLCG, SLCG) switched on after the bring-up | #1660 | `2101fa74` |
| Shell input waits sleep, so CPU 0 idles | #1658 | `4e961877` |
| The GPU wait sleeps in WFE instead of spinning | #1662 | `21e7ae20` |

| File | Content |
|---|---|
| [`METHOD.md`](METHOD.md) | What was measured and how, and the comparison rule; written before the counted runs |
| [`LOG.md`](LOG.md) | What happened, with every deviation |
| [`summary.txt`](summary.txt) | Every figure of the counted cycles, and the comparisons |
| [`windows.csv`](windows.csv) | One line per counted window |
| `raw/windows.jsonl`, `raw/state-*.txt` | Window limits and token counts; clocks, power mode, temperatures and model output per cycle |
| `raw/power/samples-*.json` | labctl `power_samples` replies with every reading |
| `raw/power/window-*.json` | labctl's own energy for the short windows of the cause search and the PR checks |
| `raw/calls.jsonl` | Every power and serial-capture labctl call of the session; `sent` is when the message with the call was written, `result_at` when the answer came, so off times follow from `result_at` |
| `raw/boots/` | Console logs of the counted SLM-OS boots, and of the repeat of cycle 5's "before" boot |
| `raw/redo-1/`, `raw/redo-5/` | All windows of the two repeat boots; the ones that count are also in `raw/windows.jsonl` (`LOG.md`) |
| `raw/redo-25w/` | State files and windows of the five boots in the 25W mode (`LOG.md`) |
| `raw/after-checks.jsonl` | Build, clock gating, GPU wait and output check after each "after" boot |
| `raw/causes/` | The search for the causes: what differed between SLM-OS and Linux, and the effect of switching each cause by hand |
| `raw/pr1660/`, `raw/pr1660-r2/`, `raw/pr1658/`, `raw/pr1662/` | Hardware checks of each PR: power, speed, injected GPU failures, input and uploads |
| `raw/series-1660/`, `raw/series-1658/`, `raw/series-1662/` | Console logs of each PR's ten cold boots |
| `tools/` | The scripts that ran the windows, the checks and the analysis |

Recompute everything from the raw files:

```bash
cd docs/evidence/power-1543
python3 tools/analyze.py raw | diff - summary.txt
```

Images, built with `NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON`:

| Label | Commit | sha256 of `slmos.bin` |
|---|---|---|
| before | `38222948` | `e03fd53f212753c80e602063e5b70234c63d2b4db553217c4f0cf051ca43e093` |
| after, cycles 1 and 2 | `9f0aa24d` (local merge; see `LOG.md`) | `b58ec1643a8fd495447fdc0dccbd295a05a47cb09308ee34ae05172435b6d96b` |
| after, cycles 3 to 5 | `977a5d31` (same tree as `main` `21e7ae20`) | `9f9ad6944d851f37d1dd53be40bcb6bf2123f94691552dec9282f940146edd1f` |
