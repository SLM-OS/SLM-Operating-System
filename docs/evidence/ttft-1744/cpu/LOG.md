# Log: CPU time before the first prompt step (#1744)

## 2026-12-23, jetson-nano-2: two development boots (`METHOD-dev.md`)

One cold power-on boot per image, so these are not the PR's figures. Clocks fixed, 0
changes in both. No `[ERROR]` line at boot.

### diag, image db2c5ded5 (`diag.patch`), `slmos-diag/`

The image prints its lines on the serial console only, so the prompts were run a second
time on the same boot with the console captured (`tools/split.sh`, `split-serial.txt`).

| ms | Qwen 64 | 512 | 2048 | Llama 66 | 512 | 2048 |
|---|---|---|---|---|---|---|
| Tokenizing (second run of the two) | 0.08 | 0.41 | 1.29 | 0.10 | 0.34 | 0.98 |
| Tokens to the first step | 0.003 | 0.002 | 0.002 | 0.002 | 0.002 | 0.002 |
| The scratch, not made any more | 7.03 | 6.99 | 7.00 | 3.73 | 3.76 | 3.73 |
| of which the RoPE table | 6.85 | 6.84 | 6.84 | 3.58 | 3.60 | 3.61 |

Against the predictions:

1. The RoPE table is 97 % of the scratch on Qwen and 96 % on Llama: as predicted. The whole
   scratch on Qwen is 7.0 ms, **under the predicted 7.4 to 8.2**. The profile measured 7.89 ms
   from the tokens to the first step on main, so about **0.9 ms of that is unexplained**. The
   gap is gone (2 to 3 us now), but what the 0.9 ms was is not known.
2. Tokens to the first step under 0.3 ms: met.
3. Tokenizing on Qwen: met (0.41 to 0.47 ms at 512 tokens, 1.29 to 1.44 at 2048).

`check_boot.py`: one miss, the first run of p1 on Qwen at 62.206 tok/s (bar 62.29); the
second gave 62.394. Everything else in, and the 12 texts equal #1811's.

### dev, image 9dc4a600d, `slmos-dev/`

| | Qwen 64 | 512 | 2048 | Llama 66 | 512 | 2048 |
|---|---|---|---|---|---|---|
| First token, ms (two runs) | 38, 37 | 241, 241 | 1016, 1016 | 46, 46 | 183, 183 | 772, 772 |
| #1811 | 45 | 252 | 1033 to 1038 | 50 | 188 | 781 |
| Decode, tok/s | 62.38, 62.53 | 61.83, 61.85 | 58.94, 58.94 | 80.15, 80.15 | 79.31, 79.31 | 76.34, 76.34 |

- All first-token and decode bars met; 12 of 12 texts equal #1811's; `slm outcheck` PASS
  (identical) on both models.
- `slm gpu inject hang` on both models: the text is the usual one and the next prompt runs at
  full speed. `check.txt` has two FAIL lines for this: the tool looked for the recovery's
  message in the telnet session, but it goes to the serial console. A third injection with
  the console captured (`qwen-hang2*.txt`) shows it: channel recovered at level 2, the program
  rebuilt and 512 tokens replayed on the GPU in 374 ms. The tool now looks at the lost time.
- The fallback to the CPU did not run in these boots.
- Decode of p1 on Qwen was lower than the 62.63 quoted for main in all four runs of the two
  images; #1811's own boots gave 62.51 to 62.60. `METHOD-proof.md` compares the images directly.

The board was left off, session slot cleared, 25W, `--check` output equal to before.

## The boots that count (`METHOD-proof.md`): the images

Written before the first of them.

| | Commit | sha256 of `slmos.bin` |
|---|---|---|
| A | main 177729973 (#1811 and the scheduler changes #1765, #1808, #1821) | `ed44cb3c11349759aec653f693e48f64fa79dd7049876847e8874731ca327334` |
| B | 37f9fb1ac, the PR on that main | `46fbe4fd6c793ade368e959df07d1aea6f3cd12e00b907ff410cc9de52064864` |

Both: `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON AI_WEIGHTS=real EVICTION_MODELS=ON`.
