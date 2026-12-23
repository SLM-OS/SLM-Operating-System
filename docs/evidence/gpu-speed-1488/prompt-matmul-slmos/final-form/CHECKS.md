# #1715 with the shared memory configuration, production form

Written 2026-12-23 (UTC), before any board run of this image and after the experiment 776e93f7.
Predictions stay as they are. Image, sha and flags: `IMAGE.txt`. If main is merged first, the image
is rebuilt and these checks run on the new one; the bars do not change.

What is new since 66a6f450: launches with over 32 KB of shared memory per CTA (the Q4_K prefill
matmuls, `slm_mm_q4k_hmma_ahead`) carry three more descriptor fields. No switch. Every other
launch's descriptor is the same bits as before.

`$I`, `$SH`, `$T`, `$PR`, `$Q`, `$L` as in `../1715/CHECKS.md`, with `RAW_1488=$I/1715-prod/raw`.

## 1. opcheck (boot B)

Commands and PASS as in `../1715/CHECKS.md` checks 1 and 2, with `check_1715.py opcheck`, whose bars
stay. Also: `smcfg 17/34/42` on mm_q, mm_o, mm_gate and mm_down_alt at 9, 63 and 64 rows, and on
Llama's mm_k; `smcfg 0/0/0` on every other line.

| 64 rows, us, predicted | Qwen | Llama |
|---|---|---|
| mm_q, mm_o | 80 | 104 |
| mm_gate | 332 | 380 |
| mm_down_alt | 406 | 373 |
| mm_down (Q6_K), as before | 700 | 604 |
| mm_k, as before | 81 | 72 |

## 2. Goldens, outcheck, hang

As `../1715/CHECKS.md` checks 3, 4 and 5. The golden image is built with the final head. outcheck
and the goldens have not run with the fields set yet; the experiment left them out.

## 3. Texts and speed (one cold boot for the speed run, nothing before it)

As `../1715/CHECKS.md` checks 6 and 7: `run_cycle.py slmos`, then `check_1715.py speed $RAW_1488`.
That script also prints the first prediction of 2026-12-22 (361, 203 to 227 and so on); the
prediction for this image is this one.

| First token, ms | 66a6f450 | Predicted | Bar |
|---|---|---|---|
| Qwen p1 | 63 | 53 | 60 |
| Qwen L512 | 442 | 362 | 421 |
| Qwen L2048 | 1820 | 1500 | 1732 |
| Llama p1 | 62 | 56 | 66 |
| Llama L512 | 275 | 224 | 307 |
| Llama L2048 | 1130 | 925 | 1260 |

Prediction: 66a6f450's time minus 10.0 ms (Qwen) or 6.4 ms (Llama) for each of 1, 8 and 32 prompt
steps. The two figures are the opcheck differences of the experiment times the launches of a step,
Q6_K unchanged. The same sum with Q6_K's loss gives 366 and 230 ms at L512 for `smcfg-all`; the
experiment measured 366 and 229. More than 2 % off (or 1 ms at p1) is unexplained and gets reported.

Decode: no change, bars as before. `smcfg-all` left it within 0.05 % on both models.

## 4. Dropped: profile of a prompt step

`slm gpu profile` splits only the decode step by kernel. For prompt steps it prints GPU totals. An
earlier version of this section said otherwise; that was wrong. The check ran once (2026-12-23) and
gave no split. The older table with one (`lm-head-profile/serial-profiles.txt`) came from a
diagnostic image.
