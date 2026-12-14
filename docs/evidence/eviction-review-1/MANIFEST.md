# eviction-review-1 evidence

Report: [`docs/archive/structural/eviction-review-1.md`](../../archive/structural/eviction-review-1.md).
All dates are 2026-12-14 (UTC).

## Code

| what | where | merged as |
|---|---|---|
| #1442 fix | PR #1522, branch `eviction-1442-determinism` | `11ffd8be` |
| replay harness, research baselines, `Permuted` control, first_candidate audit test | PR #1531, `runtime/src/mm/eviction/research.rs`, `runtime/src/mm/weight_cache.rs` | `1b040312` |
| learned-decision audit test (`audit_learned_decisions`) | PR #1532 | `b13a2637` |
| `bench eviction-decide` | PR #1525, branch `eviction-decide-bench` @ `4a1dd99f` | `829a97a0` |
| `slm trace` recorder | PR #1526, branch `slm-access-trace` @ `373a71d8` | `2c142bee` |

Host replays ran from branch `eviction-review-harness`. The first full run was at `de620a65`. The control and real-trace runs were at the working tree that became `316c0a7d`: the `Permuted` wrapper was present, and the commit only added it and the audit test. The policy code in all of these is identical to main `11ffd8be`. The runs were host builds: `cargo test --release --target x86_64-unknown-linux-gnu --features slm,ai_eviction_models`, toolchain 1.94.1 (`rust-toolchain.toml`).

## Runs

Each row's command is relative to this directory. `<work>` is a scratch directory.

| run | output | command | seeds | build / board |
|---|---|---|---|---|
| literature families | `results/families.csv`, `.index.json`, `.trace-sha256.txt` | `./run_eval.sh <work> families` | 1001-1010 per point (Python `random.Random(seed)`) | host, harness branch |
| page-sim instances | `results/pagesim.csv` (+ index with `records_sha256` and `draw`, hashes) | `PAGESIM=~/projects/slm-os-page-sim ./run_eval.sh <work> pagesim` (round 2: regenerated with the duplicate/training-trace rejection) | 2001-2010; parameter jitter `random.Random(f"{scenario}/{seed}")`, redrawn on a duplicate; page-sim at `485e2c2` | host |
| train-exact | `results/train.csv` | `./run_eval.sh <work> train` | 42 (the embedded `runtime/src/mm/eviction_trace.bin`) | host |
| real traces | `results/real.csv` (+ index, hashes; the converter's per-model summary is printed at the start of the run) | `./run_eval.sh <work> real` | none (deterministic); `random` policy seeded per trace by the harness | host |
| candidate-order control | `results/perm.csv`, job list `results/perm.manifest.tsv` (page-sim traces from the first set, `<work>/traces-pagesim-r0`) | `EVAL_MANIFEST=<perm.manifest.tsv with <work> filled in> EVAL_OUT=results/perm.csv cargo test -q --release --target x86_64-unknown-linux-gnu --features slm,ai_eviction_models -- --ignored --exact mm::weight_cache::tests::eviction_review_eval --test-threads=1` (from `runtime/`) | as the traces it lists | host |
| baseline cross-check | `results/check_baselines.txt` | `python3 check_baselines.py <work>/traces-families:families <work>/traces-pagesim:pagesim <work>/traces-train:train <work>/traces-real:real` (per pool) | — | host, `reference/refsim.py` |
| candidate-order control, order-free rows | `results/perm-order-free.csv` | as the control, job list `results/perm.manifest.tsv` with policies `lru,lru@rev,belady,belady@rev,belady@shuf` | as listed | host |
| learned-decision audit | `results/learned-decisions.csv`, `results/learned-decisions.md` | `AUDIT_MANIFEST=<list> AUDIT_OUT=results/learned-decisions.csv cargo test --release ... -- --ignored --exact mm::weight_cache::tests::audit_learned_decisions` (PR #1532); list = control traces (page-sim from `traces-pagesim-r0`) + family seed 1001 + real, policies `mlp,xgboost`; then `python3 analyze_decisions.py` | — | host |
| statistics | `results/analysis.md`, `results/differences.csv`, `results/real-analysis.md` | `python3 analyze.py real > results/real-analysis.md`, then `python3 analyze.py families pagesim train > results/analysis.md` (each run rewrites `differences.csv`; the committed one is from the second) | — | — |
| control summary | `results/perm-summary.md` | `python3 analyze_perm.py` (reads `perm.csv` and `perm-order-free.csv`) | — | — |
| break-even | `results/breakeven.md` | `python3 breakeven.py` | — | inputs from `decide/` |
| first_candidate excerpt | `audit/first_candidate_excerpt.txt` | `AUDIT_OUT=... AUDIT_SCENARIO=0 cargo test ... -- --ignored --exact mm::weight_cache::tests::audit_first_candidate_excerpt` | embedded seed 42 | host |
| training-trace overlap | `audit/trace_overlap.txt` | `<page-sim>/.venv/bin/python audit/trace_overlap.py <page-sim> <slm-os checkout>` | 42, 123, 456, 789, 1337 | page-sim `485e2c2` |
| #1442 hardware check | `hw-1442/` | see `hw-1442/MANIFEST.md` | — | pi-5-2 and jetson-nano-1, image of `21b1d25f` |
| decision cost, Jetson | `decide/jetson-nano-1.txt` | `bench eviction-decide`, `--cands 256 --iters 5000`, `--cands 8` | candidate seed `0x5EED_1442` | jetson-nano-1, UEFI-direct session boot, image `03949483` (main `11ffd8be` + `4a1dd99f` + `373a71d8`), `SESSION.efi` sha256 `2f903c496fbb747e` |
| decision cost, Pi 5 | `decide/pi-5-2.txt` | `bench eviction-decide --file /mnt/files/evr1-fill4m.bin`, `--cands 256 --iters 5000`, `--cands 8` | as above | pi-5-2, image `03949483`, `kernel_2712.img` sha256 `5fc7557c463718af` |
| real-trace capture | `real/sat/*.sat`, `real/capture-log.txt` | `slm trace start` / `slm prompt` / `slm trace save` (transcribed in the log, with annotations marked) | sampler seed 1 | jetson-nano-1, image `03949483` |

Real-trace files:

| file | bytes | sha256 |
|---|---|---|
| `real/sat/qwen2.5-1.5b.sat` | 1,053,568 | `070119d9b802fa1ddd1a2b6907e5bb0eb8ad1de909ae740b26d788fea9e741d6` |
| `real/sat/llama-3.2-1b.sat` | 543,568 | `20aea03a0fd181eb270fcd74e2eb906915d74206eead526d6a3e2aa2d3d57cd9` |

## Layout

- `generators/`: `evt1.py` (EVT1 writer), `gen_families.py`, `gen_pagesim.py`
- `reference/`: `refsim.py` (independent simulator), `hand_traces.md`
- `real/sat_to_evt.py`: SAT1 → EVT1 at four cache fractions
- `run_eval.sh`, `analyze.py`, `analyze_perm.py`, `check_baselines.py`, `breakeven.py`
- `audit/`, `decide/`, `hw-1442/`, `real/`, `results/`: outputs, as above

The report is built by `python3 assemble_report.py` from `report-template.md`, `report-parts/` and the `results/*.md` tables above.

**Round-2 note.** The first page-sim set (`traces-pagesim-r0`) is what `generators/gen_pagesim.py` at `1b040312` (PR #1531) produces: no duplicate rejection, `mixed_priority`/`gpu_contention` with `num_inferences` 3-7. Its results (`pagesim.csv`, index and hashes of the first evaluation) are in this directory's history at commit `01f07990` on branch `eviction-review-report`. The permutation control and the decision audit use that set.
