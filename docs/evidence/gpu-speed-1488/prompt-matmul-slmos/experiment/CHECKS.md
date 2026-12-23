# Experiment: shared memory configuration in the launch descriptor (#1166)

Written 2026-12-22, before the image was built and before any board run of it. The predictions stay
as they are. Image, sha and flags: `IMAGE.txt`. This is #1715's 66a6f450 plus one commit; it is not
part of #1715.

**Question.** `slm_mm_q4k_hmma_ahead` (44 KB of shared memory per CTA) runs at the times of one CTA
per SM. Is that because SLM-OS leaves three QMD fields at 0, `MIN_`, `TARGET_` and
`MAX_SM_CONFIG_SHARED_MEM_SIZE`?

**Switch.** `slm gpu opts wfi lean` is today's descriptor, bit for bit. `slm gpu opts wfi lean
smcfg-all` sets the three fields on every launch of the SLM program by NVK's rule. The setting holds
until the next `slm gpu opts`, for opcheck and for the next `slm launch`. Every opcheck line ends
with the fields read back from the descriptor: `smcfg 0/0/0` off, `17/34/42` for the 44 KB kernel
on. Opening a program with it on prints `[slm-prog] smcfg-all: ...`.

## 1. opcheck, off and on in turn (one cold boot, nothing before it but `kernel status` and `clocks`)

Start `serial_capture` first; opcheck's lines go to the console only. Setup lines as in
`../1715/CHECKS.md`, with `RAW_1488=$I/1715-smcfg/raw`.

```bash
OFF="slm gpu opts wfi lean"; ON="slm gpu opts wfi lean smcfg-all"
$SH $RAW_1488/smcfg-qwen.txt 600 "slm load $Q" "$OFF" "slm gpu opcheck 0" "$ON" "slm gpu opcheck 0" \
    "$OFF" "slm gpu opcheck 0" "$ON" "slm gpu opcheck 0"
$SH $RAW_1488/smcfg-llama.txt 600 "slm load $L" "$OFF" "slm gpu opcheck 1" "$ON" "slm gpu opcheck 1" \
    "$OFF" "slm gpu opcheck 1" "$ON" "slm gpu opcheck 1"
python3 $I/1715-smcfg/check_smcfg.py <serial logs, in order>
```

**Then the same with `smcfg`, always,** whatever `smcfg-all` showed: it is the preferred production
form. Same commands with `ON="slm gpu opts wfi lean smcfg"`, into `smcfg-big-qwen.txt` and
`smcfg-big-llama.txt`, and `check_smcfg.py` on those serial logs alone (it takes 8 runs at a time).
It sets the fields only on launches over 16 KB: the 44 KB and 24 KB matmuls of #1715. Same
predictions for the matmuls below; every other line shows `smcfg 0/0/0` and stays as off.

Stop if an opcheck fails or a step times out with the setting on: report it, and run nothing more
with it on. The operator library, MNIST, scheduler and eviction launches never get the fields.

**Prediction, 64 rows, us.** It rests on one inference: with the fields at 0 an SM gives shared
memory 64 KB, so two CTAs of 24 KB fit and two of 44 KB do not.

| Model | Tensor | Off | On | |
|---|---|---|---|---|
| Qwen | mm_q, mm_o | 107, 106 | 80 | |
| Qwen | mm_gate | 446 | 338 | |
| Qwen | mm_down_alt (Q4_K 8960 x 1536) | 624, estimate | 394 | never timed on SLM-OS |
| Llama | mm_q, mm_o | 137, 139 | 104 | |
| Llama | mm_gate | 513 | 388 | |
| Llama | mm_down_alt (Q4_K 8192 x 2048) | 548, estimate | 362 | never timed on SLM-OS |
| both | mm_down (Q6_K, 24 KB) | 703, 605 | same | two CTAs fit already |
| Llama | mm_k | 72 | same | 4 CTAs for 8 SMs |
| both | the matmuls that keep `_bs` (16 KB), gqa, rmsnorm, embed, add, swiglu, rope | as boot B | same | |

"Off" is boot B of 66a6f450, or that scaled by K. "On" is the JetPack benchmark.

**Reading it** (`check_smcfg.py` prints this):
- *The cause:* mm_q, mm_o and mm_gate of both models within 1.10 x "on".
- *Not the cause:* all six stay within 5 % of off, with `17/34/42` in the lines. Then the 64 KB
  inference is wrong too, or the fields do not work as NVK uses them.
- *Mixed:* anything else. If Q6_K `mm_down` also gets faster, the inference is wrong even
  if the fields help.
- No prediction for `lm_head` and the one-row Q6_K `mm_down`. Their kernel wants up to 28 CTAs of
  3.75 KB on an SM, 105 KB; about 17 fit in 64 KB. More could fit, but less L1 is left for data.
  These lines decide whether decode can use the setting.
- A kernel counts as changed when both on runs lie outside both off runs by over 3 % and 1 us.
  opcheck prints whole microseconds, so for the short one-row lines it can't show less than that.

## 2. Prompts at L512, same boot

opcheck times one launch at a time. In a real step, consecutive launches want different amounts of
shared memory, and an SM may have to drain before it changes. Only checks 2 and 3 would show that.

For each model, off, on, off, on: the `opts` line, then `slm launch <handle> --ctx 4096 --sampler greedy
--seed 1 --gpu on`, `@prompt:$PR/L512.txt:256` three times with `slm reset <session>` between, then
`slm close <session>`. Report the first token of runs 2 and 3.

| Series | Before #1715 | Off | On | If not the cause |
|---|---|---|---|---|
| Qwen L512 first token, ms | 481 | 444 | 358 | 444 |
| Llama L512 first token, ms | 387 | 252 | 200 | 252 |

These are "before" minus the opcheck differences times the launches of 8 prompt steps. The hang
check of 66a6f450 gave 444 and 445 for Qwen, which fits "off". The texts must be the same as in
`../1715/CHECKS.md` check 6 in both settings.

## 3. Decode, same boot

Decode rate of the same launches plus `p1.txt`: for each model, off, on, off, on, six runs of
`@prompt:$PR/p1.txt:256` per launch, median of runs 2 to 6.

- **Limit:** each on median at least 99.5 % of the median of the off launch before it. If the two
  off medians differ from each other by more than 0.5 %, the comparison can't show the limit: say so.
- **No prediction.**
- **If it fails with `smcfg-all`:** repeat checks 2 and 3 with `ON="slm gpu opts wfi lean smcfg"`,
  which sets the fields only on launches over 16 KB. No one-row kernel is over 16 KB, so decode's
  descriptors are then the same as off, and the prediction is no change in decode.
  The predictions of check 2 stay the same.

## 4. Per-kernel time in a decode step (optional, same boot)

`slm gpu opts wfi lean profile` and `slm gpu opts wfi lean profile smcfg-all`, then `slm launch`, a
short prompt and `slm gpu profile <session>`. It covers decode only: the prompt step has no
per-kernel profile, so `mm_down_alt` above is the only direct time for the Q4_K `ffn_down`.
