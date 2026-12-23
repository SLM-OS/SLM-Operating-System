# GPU inference speed on the Jetson: evidence (#1488, #1541)

Measurements on jetson-nano-2 from 2026-12-22 (UTC). `METHOD.md` was written
before the first counted run; `LOG.md` lists every deviation, dated.

| Path | Content |
|---|---|
| `METHOD.md` | board, software, clocks, run order, windows, statistics |
| `LOG.md` | images and their hashes, deviations, faults found on the way |
| `baseline/tables.md` | time to first token, decode, drift and energy: SLM-OS, llama.cpp, Ollama |
| `baseline/runs.csv` | every request in order, with the GPU temperature before and after |
| `baseline/windows.csv` | every power window: watts, energy, coverage |
| `baseline/raw/` | server replies, shell output, boot logs, clocks and state per boot, power samples |
| `after/tables.md` | the final measurement after the speed changes, against the baseline, llama.cpp and Ollama |
| `after/runs.csv`, `after/windows.csv`, `after/raw/` | its requests, power windows and raw files, as for the baseline |
| `profile/gap-table.md` | GPU time per kernel class, llama.cpp against SLM-OS |
| `profile/llamacpp/`, `profile/slmos/` | the records behind it |
| `warm-reset/` | #1541: cold power-on boots against warm resets; `warm-reset/nano-1/` has one of each on jetson-nano-1 |
| `SHA256SUMS` | hashes of the raw files and CSVs in `baseline/`, `after/`, `profile/`, `warm-reset/` and `boards/`, made after the MAC address was masked; check with `sha256sum -c SHA256SUMS` in this directory |
| `boards/` | the board's boot state before and after |
| `tools/` | the scripts that ran the boots and made the tables |
| `prompt-waste-board/` (PR #1712), `lm-head-*/` (PR #1710), `gqa-hd64/` (PR #1711), `prompt-matmul-*/` (PR #1715) | the evidence of the four speed changes, measured by themselves |

## Making the tables again

```bash
python3 docs/evidence/gpu-speed-1488/tools/baseline_tables.py
python3 docs/evidence/gpu-speed-1488/tools/baseline_tables.py docs/evidence/gpu-speed-1488/after/raw
python3 docs/evidence/gpu-speed-1488/tools/coverage.py docs/evidence/gpu-speed-1488/after/raw
python3 docs/evidence/gpu-speed-1488/tools/gap_table.py
```

`baseline_tables.py` reads `baseline/raw/`, writes `runs.csv` and `windows.csv`
and prints the tables. Windows named in `baseline/raw/void.txt`, and windows
with less than 90 % coverage, are left out and reported.

## Reading the figures

- Time to first token is SLM-OS's own timestamp on SLM-OS and the client's wall
  time on Linux. The client runs on the board and talks to the server over
  loopback, so its HTTP and tokenizing time is counted, but no network time.
- Energy is wall energy for the whole board, from the outlet, not GPU energy.
- SLM-OS and Ollama stop at the end of the sequence and llama-server does not,
  so the generated token counts differ for some prompts (`runs.csv`).
- One board, except `warm-reset/nano-1/`. The five boots give the spread between boots, not between boards.
