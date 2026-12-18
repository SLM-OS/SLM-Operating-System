# D1 power add-on: wall power and energy

Wall-plug power of SLM-OS and of Linux on the same boards, jetson-nano-1 and
pi-5-2, 2026-12-15 UTC. The results are in
[`results.md`, "Power and energy"](../../results.md#power-and-energy).

| File | Content |
|---|---|
| [`METHOD.md`](METHOD.md) | What was measured and how, and the comparison rule; written before the counted runs |
| [`LOG.md`](LOG.md) | What happened, with every deviation and discarded window |
| [`summary.txt`](summary.txt) | Every figure: mean, sample standard deviation, n, range, worst coverage, longest gap, and the comparisons |
| [`windows.csv`](windows.csv) | One line per measured window: limits, readings, coverage, gaps, joules, watts, tokens, J/token |
| `raw/power/samples-*.json` | labctl `power_samples` replies with every reading, copied from the session log by `tools/collect.py` |
| `raw/power/window-*.json` | labctl's own energy for three windows (two pilots, one counted), to check the integration |
| `raw/windows.jsonl` | Window limits (lab-host clock), per-request token counts and times; discarded windows are marked `void` |
| `raw/calls.jsonl` | Every power, serial-capture and `power_watch`/`power_read` labctl call: when sent, when answered, claim stamp, `server_time` in the reply |
| `raw/boots.jsonl` | Cold-boot windows derived from `calls.jsonl`, with the time the board had been off |
| `raw/cold-boots.log` | Output of the BootNext step and of the BootNext/BootOrder check before and after each SLM-OS cold boot |
| `raw/state-*.txt` | Clocks, power mode, temperatures, model output per cycle |
| `warm-reset/` | The pilots that showed SLM-OS decoding slower after a warm reset (#1541); not used for any figure |
| `images/`, `boards/` | Image hashes and build command; jetson-nano-1's boot state before and after (identical) |
| `tools/` | The scripts that ran the windows and the analysis |

Recompute everything from the raw files:

```bash
cd docs/evidence/d1-power
python3 tools/boots.py raw && python3 tools/analyze.py raw | diff - summary.txt
```

**Power mode and clocks.** jetson-nano-1 is flashed as Super (device tree
`p3768-0000+p3767-0005-super`; `evidence/bench-1394/nano1-fix-boot1.txt` says
otherwise and is wrong). As found, and by default, SD Linux runs nvpmodel mode 1,
25W: GPU 306-918 MHz, EMC 2133 MHz, CPU up to 1344 MHz. The matched-clock rows use
MAXN_SUPER with `jetson_clocks`: GPU 1020 MHz, EMC 3199 MHz, CPU 1728 MHz, the
clocks SLM-OS reports. These are the requested rates on both sides.

**Owner exception.** The Jetson's SLM-OS cold boots used a BootNext set by hand
(`efibootmgr --bootnext`, `tools/cold_bootnext.sh`) under a one-off exception
granted by the owner for this session, because `jetson-uefi-deploy.sh` then always
rebooted after setting it. The script does this step now
(`--session --no-reboot`, #1539): use it, not `tools/cold_bootnext.sh`, which is
kept as the record of this run.
