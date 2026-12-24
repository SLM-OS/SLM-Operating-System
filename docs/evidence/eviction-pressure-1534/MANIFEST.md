# eviction-pressure-1534 evidence

Results: [README.md](README.md). All runs 2026-12-23 and 2026-12-24 (UTC).

| Path | What |
|---|---|
| `METHOD.md`, `LOG.md` | the method, committed before the counted runs, and its later changes |
| `<board>/arms.jsonl` | one line per arm and counted boot: time window, every request, pager counters |
| `<board>/text-<boot>.jsonl` | the text of every request |
| `<board>/state-pressure-<boot>.txt` | shell output around every arm: image, `clocks`, `slm pager stats` |
| `<board>/power/<boot>-<arm>.json` | labctl's `power_samples` reply for the arm's window |
| `<board>/boot-logs/boot-<boot>.log` | serial console, power-on to the prompt |
| `<board>/traces/*.sat.xz` | `slm trace` recordings, SAT1 version 2, seeds 1 to 5 |
| `<board>/traces/*.evt.xz` | the same as EVT1 replay traces (`scripts/slm-trace-to-evt.py`), the format of the training step |
| `<board>/traces/traces.jsonl` | the traced runs: seconds, tokens, pager counters |
| `<board>/trial/` | trial boots, not counted |
| `<board>/final-image/` | check of the final image, not counted |
| `results/` | output of the tools below |
| `SHA256SUMS` | every file here but itself |

MAC addresses and home paths are scrubbed.

| Image | Commit | sha256 |
|---|---|---|
| counted, Jetson | `9b8524955` | `d4cec7f7beff4cad` |
| counted, Pi 5 | `9b8524955` | `4ec84346ad4b95cb` |
| final, Jetson | `72619dbd3` | `d6b5a74a9c60b280` |
| final, Pi 5 | `72619dbd3` | `732cc7da7209514a` |

All four: `WEIGHT_PAGER=ON`, otherwise default options.

To repeat the analysis, from the repository root:

```
E=docs/evidence/eviction-pressure-1534
python3 $E/tools/analyze.py $E/pi-5-2
python3 $E/tools/replay.py $E/pi-5-2/traces/pi-seed1.sat.xz 160,64,48 --board $E/pi-5-2/arms.jsonl --fault-ms 1.733
python3 $E/tools/seed_table.py $E/pi-5-2/traces 64,48 1.733
python3 $E/tools/analyze.py $E/jetson-nano-1
python3 $E/tools/replay.py $E/jetson-nano-1/traces/jetson-seed1.sat.xz 512,448 --board $E/jetson-nano-1/arms.jsonl --fault-ms 1.233
python3 $E/tools/seed_table.py $E/jetson-nano-1/traces 512,448 1.233
```
