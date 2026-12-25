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
| `results/shipped-policies.csv` | weight faults of the shipped policy code on the ten traces, from the runtime host test (last command below), sorted. That test's clock stands still, so its `arc` counts are not a board's |
| `results/arc-timed.csv` | faults of the shipped `arc`, modelled with time passing (`arc_shipped.py`; the Pi's 64 blocks also from the SD card): still clock, nominal timing, and the lowest and highest of 33 timings |
| `results/schedule-aware.md` | #1534's training gate: the schedule-aware rule on the ten traces. Tables from the tools, text by hand |
| `results/kernel-policies.csv` | the counts it compares with: the shipped policies except `arc` (`arc-timed.csv`) and `lfu` (counted by the tool), from the same host test, sorted |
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
python3 $E/tools/arc_shipped.py $E/pi-5-2/traces 64,48 1.733 $E/results/shipped-policies.csv
python3 $E/tools/arc_shipped.py $E/pi-5-2/traces 64 1.733 $E/results/shipped-policies.csv 671.013
python3 $E/tools/seed_table.py $E/pi-5-2/traces 64,48 1.733 $E/results/arc-timed.csv
python3 $E/tools/analyze.py $E/jetson-nano-1
python3 $E/tools/replay.py $E/jetson-nano-1/traces/jetson-seed1.sat.xz 512,448 --board $E/jetson-nano-1/arms.jsonl --fault-ms 1.233
python3 $E/tools/arc_shipped.py $E/jetson-nano-1/traces 512,448 1.233 $E/results/shipped-policies.csv
python3 $E/tools/seed_table.py $E/jetson-nano-1/traces 512,448 1.233 $E/results/arc-timed.csv
```

For the training gate (`results/schedule-aware.md`):

```
K=$E/results/kernel-policies.csv; A=$E/results/arc-timed.csv
python3 $E/tools/schedule_aware.py $E/pi-5-2 64,48 $K $A 1.733
python3 $E/tools/schedule_aware.py $E/jetson-nano-1 512,448 $K $A 1.233
for n in 1 2 3 4 5; do python3 $E/tools/why_idle_first.py $E/jetson-nano-1/traces/jetson-seed$n.sat.xz 448; done
python3 $E/tools/tight_pool.py why $E/jetson-nano-1 448
python3 $E/tools/tight_pool.py speed $E/pi-5-2 48 1.733 $A
python3 $E/tools/tight_pool.py speed $E/jetson-nano-1 448 1.233 $A
```

`arc-timed.csv` is the output of the three `arc_shipped.py` commands under one header.
For `shipped-policies.csv`, unpack the ten `*.evt.xz` files and write one line per trace and
pool size to a job file, tab-separated: `<evt file>`, weight blocks (Pi 64 and 48, Jetson 512
and 448), `32`, `1`, `lru,lfu,first_candidate,arc`. Then, in `runtime/`:

```
EVAL_MANIFEST=<job file> EVAL_OUT=<out.csv> cargo test --release --target x86_64-unknown-linux-gnu \
  --features slm,ai_eviction_models -- --ignored --exact \
  mm::weight_cache::tests::eviction_review_eval --test-threads=1
```

The csv keeps the columns scenario (the trace), policy and weight_faults, and adds the pool
size. `kernel-policies.csv` was made the same way, from the same `*.evt.xz`
files, with the policies `lru,first_candidate,slm,xgboost,mlp,cacheus,cacheus_all5` (about 4
hours of CPU time).
