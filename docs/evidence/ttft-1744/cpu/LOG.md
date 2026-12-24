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
  That third injection was on Qwen only: on Llama the recovery in this boot is inferred from
  the lost time and the text, not seen on the console.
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

## 2026-12-24, jetson-nano-2: the four boots, A1 B1 B2 A2 (`proof/`)

Cold power-on each, `clocks fixed`, 0 clock changes, no `[ERROR]` line at boot. Medians of
12 runs (two boots of six), range in brackets (`tools/ab_table.py`):

| | First token A, ms | First token B, ms | Decode A, tok/s | Decode B, tok/s | Decode B against A |
|---|---|---|---|---|---|
| Qwen 64 | 45 [45-46] | 37 [37-38] | 62.569 [62.251-62.597] | 62.596 [62.320-62.616] | +0.04 % |
| Qwen 512 | 251 [251-252] | 241 [240-241] | 61.908 [61.822-61.945] | 61.844 [61.822-61.930] | -0.10 % |
| Qwen 2048 | 1035 [1035-1036] | 1013 [1012-1016] | 59.011 [58.988-59.028] | 59.021 [58.928-59.048] | +0.02 % |
| Llama 66 | 50 [50-50] | 46 [46-46] | 80.120 [79.980-80.158] | 80.136 [79.866-80.177] | +0.02 % |
| Llama 512 | 188 [188-189] | 183 [182-183] | 79.292 [79.265-79.313] | 79.327 [79.298-79.424] | +0.04 % |
| Llama 2048 | 781.5 [781-782] | 770 [770-772] | 76.310 [76.294-76.341] | 76.429 [76.412-76.442] | +0.16 % |

- All bars for B met. No drop in decode under the committed rule. The first run or two of
  p1 after a launch are slower on main as well (62.25 and 62.34 on A1), which is what the
  development boots had shown.
- `check_boot.py --checks` on B1: no FAIL. The 12 texts equal #1811's, `slm outcheck` PASS
  on both models, and the prompt after a hang runs at full speed.
- Recovery on the GPU after one hang, Llama, on B2 with the console captured
  (`B2/llama-hang-serial.txt`): the channel recovered at level 2, the program rebuilt, 512
  tokens replayed on the GPU in 311 ms. In B1 it was again inferred from the lost time.

### The fallback to the CPU (`B1-checks/`)

Run under the first version of the rule in `METHOD-proof.md`; to be repeated under the
strict one.

- On both models the console shows two hangs, two recoveries, then `GPU program failed (GPU
  step timed out; channel recovered); session continues on the CPU, replaying 64 tokens`
  (66 on Llama), and `slm stats` shows CPU tokens (`fallback-serial.txt`).
- Qwen: the 32 tokens' text equals the `--gpu cpu` session's.
- Llama: it doesn't, from the first token on: "I'd be happy to" against "Let's dive into". The
  GPU had sampled the first token before the failure. The CPU alone, given p1 and "I", then
  gives exactly the fallback's text (`llama-cpu-after-I.txt`), so the strict rule holds.
- A review read this as a failure of the first prompt step, which would make all 32 tokens
  the CPU's. The board shows otherwise: the hang is in the first decode step, the first
  token comes at the usual time, and all prompt tokens are replayed. **A GPU failure in
  the first prompt step has no proof on the board, only host tests.**

### The two first tokens on Llama (`outcheck-p1/`)

A diagnostic image (11a89331c, not for main; built from B with `slm outcheck` on p1, and the
prompt also in batches as a session runs it) printed the logits:

| | "I" (40) | "Let's" (10267) | Picks |
|---|---|---|---|
| GPU, prompt in batches | 25.386 | 25.208 | "I" by 0.178 |
| GPU, one token at a time | 25.378 | 25.206 | "I" by 0.172 |
| CPU path | 25.334 | 25.382 | "Let's" by 0.049 |

- The CPU's margin, 0.049, is under `slm outcheck`'s 0.2, so its verdict is PASS (near-tie).
- Main picks the same two: on A2, "I" on the GPU (`A2/llama-bench.txt`) and "Let's" with
  `--gpu cpu` (`A2/llama-cpu-p1.txt`). The image before #1811 also picks "I" on the GPU
  (`../kernels/slmos-1/main`); its CPU path was not captured.
- The 0.2 is explained by both sides being within 0.1 of an exact reference. The logits of
  the two paths differ by more than that explains: 0.175 on "Let's" and at most 0.53 over
  the vocabulary (rms 0.083); on Qwen at most 0.38. The CPU path is not that exact
  reference, so this doesn't say which side is off. It is the same on main.

The board was left off, session slot cleared, 25W, `--check` output equal to before.

## Host: time of the tokenizer (`host/tokenizer-report.txt`)

Three runs of `tokenizer_diff::report`, release profile, on a loaded host (load average 18 on
a four-core i7-6700). Median of the three, us a token, main's encoder against the new one:

| | 64 or 66 tokens | 512 | 2048 |
|---|---|---|---|
| Qwen | 4.50 to 0.39 | 4.00 to 0.31 | 3.98 to 0.31 |
| Llama | 0.84 to 0.53 | 1.39 to 0.25 | 1.62 to 0.24 |

These depend on what else the host runs. Figures quoted before this file existed (7.4 to
0.51 and 2.7 to 0.39 at 2048 tokens) had no raw output; a reviewer's rerun gave 4.15 to 0.30
and 1.64 to 0.23.

## 2026-12-24, host: main with the weight pager merged in (6a86429f2)

Main ae8957ea9 brought the weight pager (#1534), which changes `step()` in `decoder.rs` too.
`make runtime-test` on the merge: 489 passed, 0 failed, 16 ignored with `slm`; 537 passed,
0 failed, 19 ignored with `slm,ai_eviction_models,weight_pager`.

`a_session_that_left_the_gpu_can_page` (`pager_tests.rs`) is new: a GPU step fails, the session
goes on on the CPU, the pager is turned on, and the next prompt pages. Whether it can fail:

| `step()` | Result |
|---|---|
| the pager's line switched off (`false &&`, not committed) | FAILED at the read that fails: 4 tokens and `MaxTokens` instead of none and `NoLogits`, so the prompt went on after the error |
| as committed | ok, and the whole feature set again 537 passed, 0 failed |

The break shows the part with the failed read. That the paged tokens equal the resident ones was
not broken on purpose. A review found that the test's last assertion, that the failed token is not
in the cache, held without the roll-back it seemed to check. It is gone;
`a_passing_sd_error_ends_the_prompt` checks that.

## 2026-12-24: main with #1823 merged in, before the last boots

Main eecef182b is in the head. No figure with both changes has been measured at this point; the
bars for the confirming boots are in `METHOD-proof.md`. For the Pi 5 run image A is that main
commit, and its default thread count there is 2 (`kernel/include/config.h`).

## Pi 5: not run yet

The Review-2 session reports, from the owner, that the Pi 5 power supplies were swapped on
2026-12-24 at about 04:40 UTC. Not checked here. No figure of this work was taken on a Pi 5 before
that. `METHOD-pi5.md` says what follows from it.
