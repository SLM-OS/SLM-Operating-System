# Prefill matmuls on SLM-OS: raw logs (#1166, PR #1715)

jetson-nano-2, UEFI-direct, cold power-on boots, 2026-12-22 23:20 to 2026-12-23 01:00 UTC. EMC
3199 MHz and GPC 1020 MHz, no clock governor in the first three images. `merged/` was run later, from
02:38 UTC on 2026-12-23, with the governor in the image and `clocks fixed` given first on every boot.
The tables made from these files are in
`docs/design/slm-gpu-program.md`, "Prefill matmuls with 16 rows per tile". MAC addresses are
replaced by `MAC`; nothing else in the logs is changed. The addresses 10.0.2.x are built-in defaults.

**`merged/` is the final board run. The commit tested is `2f58a9ae`.** The first three images were
built before main's later changes were merged in.

| Directory | Commit | Image sha256 | What it is | Boots |
|---|---|---|---|---|
| `first-version/` | `66a6f450` | `9fb78402...`; goldens `5fa6a29d...` | both kernels, shared memory configuration fields left at 0 | B (checks), A (goldens), C1 (speed) |
| `experiment/` | `776e93f7` | `a5c32ba2...` | the same plus a switch for the fields | X |
| `final-form/` | `4715629d` | `0e50bfa5...` | the fields set for launches over 32 KB of shared memory, no switch | B (checks), C1 (speed) |
| `merged/` | `2f58a9ae` | `53b0797a...`; goldens `1ad33011...` | the final form with #1681's stack merged in, the clock governor (#39) included | B (checks), A (goldens), C1, C2 (speed) |

`66a6f450`, `4715629d` and `2f58a9ae` are on the PR's branch. `776e93f7` is not: `experiment/776e93f7.diff` is
its difference from `66a6f450`. Full hashes and build flags: each `IMAGE.txt`.

## Which file gives which figure

| Figure | File |
|---|---|
| Kernel times with the fields at 0, first version | `first-version/check-opcheck.txt`, from `first-version/serial-B/serial-232620.txt` |
| First token and decode, first version: misses all three Qwen bars | `first-version/check-speed.txt`, from `slmos-runs.jsonl` |
| Kernel times with the fields off, on, off, on | `experiment/check-smcfg-all.txt` (every launch) and `check-smcfg-big.txt` (launches over 16 KB), from `serial-all/` and `serial-big/` |
| First token and decode with the fields off and on (`smcfg-all` only, no 2048-token prompt) | `experiment/check-prompts.txt`, from `prompts-*.txt` |
| Kernel times, final form | `final-form/check-opcheck.txt`, from `final-form/serial-B/serial-005033.txt` |
| First token and decode, final form | `final-form/check-speed.txt`, from `slmos-runs.jsonl` |
| Goldens: pass, `drop-bias` fails as it must | `first-version/golden.txt`; with the fields set `merged/golden.txt` |
| Recovery after a hang | `first-version/outcheck-hang-B.txt`, `final-form/hang.txt`, `merged/hang.txt` |
| Kernel times and descriptor fields, final board run | `merged/check-opcheck.txt`, from `merged/serial-B/serial-024041.txt` |
| First token and decode, final board run, two boots | `merged/check-speed.txt` and `check-merged-speed.txt`, from `slmos-runs.jsonl` |
| The six texts, every run of both boots | `merged/check-texts.txt` |
| One prompt with the default clocks | `merged/auto-1b.txt`, `merged/auto-2b.txt` |
| Clocks before and after each boot's checks | `merged/clocks-*.txt` |

`CHECKS.md` in each directory holds the predictions and bars, written before the boots it describes,
except that `final-form/CHECKS.md` had its check 4 corrected afterwards. The scripts are the ones that
made the `check-*.txt` files, for example:

```bash
python3 first-version/check_1715.py opcheck final-form/serial-B/serial-005033.txt
python3 first-version/check_1715.py speed final-form
python3 first-version/check_1715.py speed merged
python3 merged/check_merged.py smcfg merged/serial-B/serial-024041.txt
python3 merged/check_merged.py speed merged
python3 experiment/check_smcfg.py experiment/serial-all/*.txt
```

`check_1715.py speed` prints the first prediction, not the final form's; that one is in
`final-form/CHECKS.md`.

## Not covered

- Each speed figure is one boot, except `merged/`, which has two. "Before" figures come from
  `../gqa-hd64/merged/`.
- Llama has no real-model golden; the tree has one for Qwen only. The fallback to the older kernels
  with an older operator library was not run on a board.
- `merged/`, boot C1: Qwen's decode after the 64-token prompt is 62.42 tok/s, 0.3 % below boot C2 (62.63),
  in all runs. It passes its bar (62.29). The cause is not known.
- Before boot C1 the board's power plug timed out on one power-off and one power-on command, and
  neither was sent. The board was halted and had not booted. The power-off was repeated, the board
  stayed off for 50 s and then booted. No boot was discarded or replaced.
- Predictions missed: Qwen's first token by about 3 % in the final form, and both models' in the
  first version. #1744 has the open questions.
- `final-form/profile.txt` and `profile2.txt` give no time per kernel for a prompt step.
