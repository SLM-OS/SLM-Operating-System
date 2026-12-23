# #1715 on hardware: prefill matmuls that stage x and weights in shared memory

Written 2026-12-22, before the image existed and before any SLM-OS run of these kernels. Bars and
predictions stay as they are after the first boot. `CHECKS-817a9ccd.md` is the plan this replaces.

Board: jetson-nano-2, cold power-on boots only. Image, sha and flags: `IMAGE.txt`.

Q4_K matmuls at 9 to 64 rows with N > 256 now run `slm_mm_q4k_hmma_ahead`, Q6_K ones
`slm_mm_q6k_hmma_bs16`. Decode kernels do not change. "Before" is main with #1710, #1711 and #1712:
image b8727e3e, one boot for checks and one for speed, 2026-12-22 (`../1711-merged/raw`,
`../../bench/results/1711-merged-slmos`). Main has since
gained #1647 (file and SSH errors). `IMAGE.txt` says whether #1718 is in; it changes only how BPMP
replies are matched. If #39's clock governor is in the image too, `IMAGE.txt` says so, and
`clocks fixed` comes first on every boot; otherwise "before" does not compare.

The JetPack benchmark (`ahead2`) has run and said `KEEP`. It is not repeated here.

## Order, and where to stop

| Boot | Image | Checks | Stop here if |
|---|---|---|---|
| B | `slmos.bin` | 1, 2, 4, 5 | 1 fails: no other boot is worth its time |
| A | `slmos-golden.bin` | 3 | it fails |
| C1, C2 | `slmos.bin` | 6, 7 and 4 again | |

A failed check is reported, not replaced by another boot. Check 2 failing alone does not stop the
other boots: it says why the prediction will miss. C1 and C2 are fresh boots with nothing before
the speed run but `kernel status` and `clocks`.

**Every boot must show**
- `kernel status` with the sha in `IMAGE.txt`, without `-dirty`;
- `clocks` with emc 3199 MHz, gpc0clk 1020 MHz and `0 drops`, before and after;
- no `[ERROR]` line outside the deploy skill's list;
- none of these console lines, which mean an older operator library: `no #1166 prefill matmuls in
  the operator library`, `no slm_mm_q6k_hmma_b1s`, `no HMMA GQA kernel`. A boot with one of them
  tested other kernels and does not count.

Start `serial_capture` before `slm gpu opcheck`: its lines go to the console only. In the last run
the capture began a few lines late; checks 1 and 2 need the lines from 9 rows on.

## Setup

```bash
I=/tmp/claude-1000/s/108305706556/scratchpad/images
export RAW_1488=$I/1715/raw; mkdir -p $RAW_1488
export PYTHONDONTWRITEBYTECODE=1
T=$I/tools/docs/evidence/gpu-speed-1488/tools
SH="python3 $I/tools/scripts/bench/slmos_shell.py <ip>"
PR=$I/tools/scripts/bench/prompts
Q=/boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
L=/boot/models/llama-3.2-1b-instruct-q4_k_m.gguf
```

Deploy with `scripts/jetson-uefi-deploy.sh --session --no-reboot <ip> $I/1715/<image>` from the
#1715 worktree; then `power_off`, at least 45 s, `power_on`.

## 1. 44 KB and 24 KB of shared memory: right results (boot B, first)

SLM-OS has run no kernel with more than 16 KB of shared memory per CTA. The Q4_K kernel takes
44 KB, the Q6_K one 24 KB. If the launch descriptor did not give them that much, the results would
be wrong or the step would fault or time out.

```bash
$SH $RAW_1488/opcheck-qwen.txt 600 "slm load $Q" "slm gpu opcheck 0"
$SH $RAW_1488/opcheck-llama.txt 600 "slm load $L" "slm gpu opcheck 1"
```

PASS: `slm gpu opcheck: 0 failed` for both, no fault or timeout line, and `ok` on every `mm_*` line
at 9, 63 and 64 rows. `mm_* vs q8k rows=1 BAD` lines are information and do not count.

## 2. Two CTAs per SM (boot B, the same lines)

```bash
python3 $I/1715/check_1715.py opcheck <boot B serial logs, in order>
```

opcheck times each matmul alone. For the old kernels its times were within 6 % of the JetPack
benchmark's on every shape (240 and 240.8 us for 2048 x 2048), so the two can be compared.

Times at 64 rows, us:

| Model | Tensor | Type, K x N | Before | Predicted | Bar | One CTA per SM: at least about |
|---|---|---|---|---|---|---|
| Qwen | mm_q, mm_o | Q4_K 1536 x 1536 | 107 | 80 | 88 | 101 |
| Qwen | mm_gate | Q4_K 1536 x 8960 | 501 | 338 | 372 | 454 |
| Qwen | mm_down | Q6_K 8960 x 1536 | 864 | 708 | 778 | 1065 |
| Llama | mm_q, mm_o | Q4_K 2048 x 2048 | 240 | 104 | 115 | 135 |
| Llama | mm_gate | Q4_K 2048 x 8192 | 631 | 388 | 426 | 538 |
| Llama | mm_down | Q6_K 8192 x 2048 | 1349 | 624 | 687 | 974 |
| Llama | mm_k | Q4_K 2048 x 512 | 108 | 67 | 74 | control: 4 CTAs for 8 SMs |

- **Bar:** 1.10 times the benchmark's median. Also, every one of these must be below "before" at 9,
  63 and 64 rows. Qwen's mm_k (N = 256) keeps its old kernel: 82 us as before.
- **Reading it.** All within the bar: SLM-OS runs two CTAs per SM, as JetPack does. mm_k within its
  bar but mm_q, mm_o and mm_gate at or above the last column: only one fits. mm_k over its bar as
  well: something else is slower than under JetPack, and this check does not say what.
- **The last column is an estimate, not a measurement:** the number of rounds of 8 CTAs, times the
  benchmark's time for the 2048 x 512 shape of the same type, scaled by K. More CTAs at once share
  the same memory, so the real time would be higher.
- **If only one fits,** the first thing to look at is the launch descriptor. SLM-OS sets
  `SHARED_MEMORY_SIZE` and leaves the `MIN_`, `TARGET_` and `MAX_SM_CONFIG_SHARED_MEM_SIZE` fields
  at 0. Mesa's NVK sets all three from the CTA's shared memory and the CTAs that fit an SM. With
  them at 0, two CTAs of 16 KB do run at once: the old kernel's times show it. Two of 44 KB are
  untested. This is a lead, not a finding.

## 3. Goldens (boot A)

```bash
$SH $RAW_1488/golden.txt 600 "slm gpu golden" "slm gpu golden batch" \
    "slm load $Q" "slm golden 0" "slm golden 0 batch" "slm golden 0 drop-bias"
```

PASS: the first four checks print `PASS`; `drop-bias` prints `FAIL` and `restored: yes`. `FAIL, the
check did not run` is a failed check. Batch mode is the one that runs the new kernels.

## 4. GPU against CPU output (boots B, C1, C2)

`slm outcheck <handle>` for both models. PASS: `PASS (identical)`, as before. `PASS (near-tie)`
passes; report the margin.

## 5. Recovery after a hang (boot B, last)

```bash
$SH $RAW_1488/hang.txt 120 "slm gpu inject hang" \
    "slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on" "@prompt:$PR/L512.txt:256" \
    "slm reset 0" "@prompt:$PR/L512.txt:256" "slm close 0"
python3 $I/tools/texts.py $RAW_1488/hang.txt
```

Handle 0 is Qwen. PASS: one 5 s step timeout, `[gpu] channel recovered`, `[slm] GPU step timed out;
the channel was recovered, the program rebuilt and N tokens replayed on the GPU`; no `channel DEAD`,
no `GPU program failed`; the second prompt has no timeout and gives check 6's text for Qwen L512.

## 6. Same text (C1, C2)

`python3 $I/tools/texts.py $RAW_1488/slmos-?.txt` after check 7's runs.

| Model | Prompt | Text hash | Tokens | Stop |
|---|---|---|---|---|
| qwen | p1.txt | `d30e2f934a77` | 256 | max |
| qwen | L512.txt | `11c9968c565a` | 113 | eos |
| qwen | L2048.txt | `52986460b13f` | 256 | max |
| llama | p1.txt | `29cd0f4c4f51` | 256 | max |
| llama | L512.txt | `8d397a54504c` | 177 | eos |
| llama | L2048.txt | `78c15e274128` | 158 | eos |

PASS: the same hashes. The new kernels round differently from the old ones, so a near-tie can flip.
If a text differs: checks 1, 3 and 4 must pass and the text must be the same in every run and on
both boots. Then report both texts to main, as neither pass nor fail.

## 7. Speed (C1, C2)

```bash
python3 $T/run_cycle.py slmos <ip> <n>       # n = 1, 2
python3 $I/1715/check_1715.py speed $RAW_1488
```

Median of runs 2 to 6, each boot on its own. "Before" is one boot.

| Series | First token, ms: before | Predicted | Bar | Decode, tok/s: before | Bar |
|---|---|---|---|---|---|
| Qwen p1 | 68 | 53 | 60 | 62.60 | 62.29 |
| Qwen L512 | 481 | 361 | 421 | 61.85 | 61.54 |
| Qwen L2048 | 1972 | 1492 | 1732 | 58.93 | 58.64 |
| Llama p1 | 76 | 53 to 56 | 66 | 80.07 | 79.67 |
| Llama L512 | 387 | 203 to 227 | 307 | 79.23 | 78.83 |
| Llama L2048 | 1579 | 843 to 939 | 1260 | 76.24 | 75.86 |

- **First token.** Prediction: "before" minus 15 ms (Qwen) or 20 to 23 ms (Llama) for each of 1, 8
  and 32 prompt steps. It assumes two CTAs per SM. Bar: half of the predicted gain, taking Llama's
  smaller figure. A result more than 5 % outside the prediction is reported as unexplained, also
  when it passes, unless check 2 explains it.
- **Decode must not fall.** Bar: 99.5 % of "before"; a series repeated within 0.3 % in the
  five-boot baseline. Predicted: no change, since the decode kernels' SASS is identical.
- **With one CTA per SM** the first-token bars are expected to fail. The gain on Qwen could then be
  close to nothing: the estimates for its Q4_K matmuls are only 6 to 9 % below "before", and they
  are lower limits.

## Bring back

Boot logs, all serial output, `$RAW_1488/` whole, the output of both `check_1715.py` commands, and
per check PASS or FAIL with the line that shows it. Replace host names and MAC addresses in the
copies to be committed. No boot, timer, interrupt, scheduler or SMP code changed, so the checklist
does not ask for a 10-boot series; that is main's call.
