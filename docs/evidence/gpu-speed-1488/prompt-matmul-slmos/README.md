# Prefill matmuls on SLM-OS: raw logs (#1166, PR #1715)

jetson-nano-2, UEFI-direct, cold power-on boots, 2026-12-22 23:20 to 2026-12-23 01:00 UTC. EMC
3199 MHz and GPC 1020 MHz, no clock governor in any image. The tables made from these files are in
`docs/design/slm-gpu-program.md`, "Prefill matmuls with 16 rows per tile". MAC addresses are
replaced by `MAC`; nothing else in the logs is changed. The address 10.0.2.15 is a built-in default.

**None of these images has the PR's final head.** They were built before main's later changes were
merged in. A run on the final head is a separate directory.

| Directory | Commit | Image sha256 | What it is | Boots |
|---|---|---|---|---|
| `first-version/` | `66a6f450` | `9fb78402...`; goldens `5fa6a29d...` | both kernels, shared memory configuration fields left at 0 | B (checks), A (goldens), C1 (speed) |
| `experiment/` | `776e93f7` | `a5c32ba2...` | the same plus a switch for the fields | X |
| `final-form/` | `4715629d` | `0e50bfa5...` | the fields set for launches over 32 KB of shared memory, no switch | B (checks), C1 (speed) |

`66a6f450` and `4715629d` are on the PR's branch. `776e93f7` is not: `experiment/776e93f7.diff` is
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
| Goldens: pass, `drop-bias` fails as it must | `first-version/golden.txt` |
| Recovery after a hang | `first-version/outcheck-hang-B.txt`, `final-form/hang.txt` |

`CHECKS.md` in each directory holds the predictions and bars, written before the boots it describes,
except that `final-form/CHECKS.md` had its check 4 corrected afterwards. The scripts are the ones that
made the `check-*.txt` files, for example:

```bash
python3 first-version/check_1715.py opcheck final-form/serial-B/serial-005033.txt
python3 first-version/check_1715.py speed final-form
python3 experiment/check_smcfg.py experiment/serial-all/*.txt
```

`check_1715.py speed` prints the first prediction, not the final form's; that one is in
`final-form/CHECKS.md`.

## Not covered

- Each speed figure is one boot. "Before" figures come from `../gqa-hd64/merged/`.
- The goldens have not run with the fields set.
- Predictions missed: Qwen's first token by about 3 % in the final form, and both models' in the
  first version. #1744 has the open questions.
- `final-form/profile.txt` and `profile2.txt` give no time per kernel for a prompt step.
