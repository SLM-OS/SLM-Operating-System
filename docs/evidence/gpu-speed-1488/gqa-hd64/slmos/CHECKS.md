# #1711 on SLM-OS: checks and pass bars

Written 2026-12-22, before any run of these images. Bars are not changed after
a run starts. A missed bar is a result: it is reported, not rerun until it
passes. A crash, an unlisted `[ERROR]` or a failed output check stops the boot
after its diagnostics are saved.

Amended 2026-12-22 18:06Z, still before any run (main's orders): two speed boots
(A and A', n=2 beside each figure), and A10 at #1488's prompt lengths.

Board: jetson-nano-2, three cold power-on boots (at least 45 s off before each),
through the session slot. `$I` = this directory, `$W` = the #1711 worktree,
`IP` = 192.168.4.5 (from the baseline scripts; confirm on SD Linux).

| Boot | Image | For |
|---|---|---|
| A | `slmos-1711.bin` | everything except the fixture check |
| A' | `slmos-1711.bin` | A1, A2 and A3 again (cycle number 2), nothing else |
| B | `slmos-1711-fixture-test.bin` | the suite's fixture checks, which exist only in a test kernel |

Hashes and git shas: `SHA256SUMS`, `IMAGES.txt`.

**Before.** Speed: the five-boot baseline on main `50548717` (2026-12-22).
Per-kernel times: one boot of `2890aaf4` (the same main plus print-only
changes). The baseline scripts are in `baseline-tree/`, exported unmodified
from the commit in `baseline-tree.sha`. Their output goes to `raw/`.

"Serial" = labctl `serial_send` with `capture_until="slmos>"`. "TCP" = from the
host. Prints of the GPU program (opcheck lines, profile, refusals) reach the
serial console only.

## Per boot: deploy

1. On SD Linux: `scripts/jetson-uefi-deploy.sh --check $IP` (keep), then
   `scripts/jetson-uefi-deploy.sh --session --no-reboot $IP $I/<image>`.
2. Ping stopped + 8 s, `power_off`, at least 45 s, `power_on`,
   `serial_capture(until_pattern="slmos>")`; save the whole boot log in `raw/`.
3. After the last boot: `--session-clear $IP`, `--check` equal to step 1.

## Boot A

### A1. Image and boot

Serial: `kernel status`, `cpu`, `clocks`, `slm gpu`, `thermal`

Pass: the sha is the image's (`IMAGES.txt`), not `-dirty`; GPC 1020 MHz, EMC
3199 MHz, all six cores at 1728 MHz (as the baseline boots); no `[ERROR]` line
that is not on the deploy skill's list for a production Jetson image (that
list is empty, so: none).

### A2. Speed, unprofiled, both models (first, on the fresh boot)

TCP, detached, about 15 min. This is the baseline's own script, so the run order is
the same: Qwen then Llama; p1, L512, L2048; six runs each at 256 tokens, the first
of each dropped; then its energy window and `slm outcheck`.

```
cd $I && RAW_1488=$I/raw PYTHONDONTWRITEBYTECODE=1 \
  python3 baseline-tree/docs/evidence/gpu-speed-1488/tools/run_cycle.py slmos $IP 1 > raw/run_cycle.log 2>&1
```

Median of runs 2 to 6. "Before" is the median of the five boots' medians.

| Llama | Before | Predicted | Pass bar |
|---|---|---|---|
| TTFT p1, ms | 95 | 86-90 | <= 95 |
| TTFT L512, ms | 747 | 440-480 | <= 520 |
| TTFT L2048, ms | 6214 | 1800-2000 | <= 2300 |
| decode p1, tok/s | 57.86 | 61-62 | >= 59 |
| decode L512, tok/s | 50.39 | 61-62.5 | >= 57 |
| decode L2048, tok/s | 33.94 | 60-61 | >= 55 |

| Qwen (control: its kernels did not change) | Before | Pass bar |
|---|---|---|
| TTFT p1 / L512 / L2048, ms | 77 / 567 / 2325 | within 1 % (p1: within 1 ms) |
| decode p1 / L512 / L2048, tok/s | 53.66 / 53.09 / 50.93 | within 1 % |

If the control misses its bar, the Llama speeds of this boot are not used until
the cause is known. Two boots: every boot's median must meet the bar. The
figures for `docs/results.md` come from the final five-boot measurement. The
energy windows have no bar here. Generated token counts are recorded (before:
Qwen 256, 113, 256; Llama 256, 177, 158); a different count is reported, because
the decode average then covers other positions.

### A3. outcheck, both models

Run by A2's script at the end of each model (`raw/state-slmos-1.txt`,
`raw/slmos-1.txt`).

Pass, each model: `PASS (identical)` or `PASS (near-tie)`. Expected: identical.
From the serial console, if captured: first-step logits max|d| under 1.5.

### A4. opcheck, both models

A2 leaves Llama loaded as handle 0. Serial:

```
slm list
slm gpu opcheck 0
slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
slm gpu opcheck 1
```

Pass: `slm gpu opcheck: 0 failed` for both, and a `gqa` line for Llama at every
row count printed. This covers 16 to 80 positions only; A8 covers long context.

### A5. The new kernels run

Serial: `slm gpu opts wfi lean`, `slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on`

Pass: `backend=GPU program(...)`, and no `GQA runs on slm_gqa_w8` line here or
anywhere in the boot's serial log. `slm stats 0 --gpu` shows attention on the
tensor cores.

Then TCP: `python3 checks_1711.py $IP ref 0` (the reference text for A7).
Serial: `slm close 0`.

### A6. Fix-proof: attention per step, before and after

Serial, then TCP, then serial, twice:

```
slm gpu opts wfi lean profile
slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on
    TCP: python3 checks_1711.py $IP prof 0
slm gpu profile 0
    TCP: python3 checks_1711.py $IP proflong 0
slm gpu profile 0
slm close 0
slm gpu opts wfi lean
```

The last line matters: the profile setting persists across launches.

| `Gqa` line or step, ms | Before | Predicted | Pass bar |
|---|---|---|---|
| decode step after p1 (16 launches) | 0.544 | 0.16-0.22 | <= 0.35 |
| decode step after L2048 (16 launches) | 13.129 | 0.85-0.95 | <= 1.5 |
| last prompt step of L2048, 64 rows, whole step | 331.8 | 62-66 | <= 75 |

The p1 "before" was taken after a 62-token prompt; p1 is a few positions longer.
This image prints per-kernel times for the decode step only (the prompt-step
table is on the #1541 branch), so the prompt step is compared as a whole.
Before, attention was 272.0 of its 331.8 ms; the other 59.8 ms are kernels this
PR does not change. Attention after = whole step - 59.8.
Other kernels' decode lines: within 5 % of before (control), for lines over 1 ms.

### A7. Hang during a Llama prompt

```
serial: slm gpu inject hang
serial: slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on
TCP:    python3 checks_1711.py $IP hang 0
serial: nvgpu cold recover status
serial: slm close 0
```

Pass: the serial log has `[gpu] channel recovered` and `[slm] GPU step timed
out; the channel was recovered, the program rebuilt and N tokens replayed on
the GPU`; both runs print the same 64-token text as `ref`; the second run
has no timeout; no `[gpu] channel DEAD`.
`[ERROR]` lines and fault dumps from the injected hang itself are expected;
they are listed in the report.

### A8. Past 2048 positions, up to the 4096 context

```
TCP: python3 checks_1711.py $IP longgpu 0
TCP: python3 checks_1711.py $IP full 0
TCP: python3 checks_1711.py $IP longcpu 0      (last: the slow one)
     python3 checks_1711.py - longcmp 0
```

- **Against the CPU path.** L2048, then L512 in the same session: about 2560
  prompt tokens, then 16 greedy tokens, on the GPU program and on `--gpu cpu`.
  It runs both new kernels past 2048 positions.
  Pass: the 16 tokens' text is identical.
  If it differs, the check has **not passed**. The two paths round differently,
  so a near-tie can differ harmlessly, but the shell prints no margin here. The
  PR then stays a draft until the CPU margin at the first different token has
  been measured, with outcheck's rule (under 0.2 is a near-tie).
- **Time.** The CPU path runs at about 3-4 tok/s (Qwen measured 3.1; Llama on
  this code not measured), so this is expected to take 12 to 20 min. The script
  stops at 25 min per prompt. If it stops, or if main does not want the board
  held that long, use instead: the CUDA bench on this board (the same SASS at 4096
  positions against the exact reference: 0 of 118 checks failed, 2026-12-22)
  plus the `full` run below. That is weaker: no SLM-OS output is compared with
  the CPU path past 2048. The report says so.
- **To the end of the context (`full`).** L2048, then L512 three times, then up
  to 600 tokens. Pass: it stops with `context full` near 4096, with no timeout, no
  fallback to the CPU (`slm stats 0`) and no `[ERROR]`. The end of the text is
  read for obvious garbage (repeated single tokens, broken characters).
  Greedy text over repeated input may loop; a loop alone is not a failure.

### A10. #1488's prompt lengths (68, 540 and 2280 tokens)

```
TCP: python3 checks_1711.py $IP lens 0
```

`prompts/llama-T{68,540,2280}.txt`, exact counts by llama-tokenize. 32 greedy
tokens each on the GPU program; then 68 and 540 again on `--gpu cpu`. 2280 has
no CPU half: A8 compares longer context with the CPU path.

| Tokens | #1488's figures: TTFT, decode | Pass bar |
|---|---|---|
| 68 | 96 ms, 57.1 tok/s | TTFT <= 96, decode >= 59 |
| 540 | 832 ms, 50.2 tok/s | TTFT <= 560, decode >= 57 |
| 2280 | 8174 ms, 32.4 tok/s | TTFT <= 2600, decode >= 55 |

#1488's figures are from jetson-nano-1 and other text, so only the size of the
change is compared. Texts at 68 and 540: identical to the CPU path. A
difference counts as a near-tie only if the CPU margin there is under 0.2
(measured on the host with the same CPU path); otherwise it fails. The context counter of `slm stats 0` proves
the prompt length.

A fallback line, any outcheck mismatch, a GPU fault past 2048 positions, or a
Qwen slowdown (A2's control) fails the PR.

### A9. End

Serial: `thermal`, `clocks`, `kernel status`. Pass: clocks as in A1, no new
`[ERROR]`.

## Boot B: the fixture checks

The filtered suite runs at boot. Capture the whole log.

Pass:
- `[FILTER]` names the two tests, and both print `[PASS]`:
  `test_slm_launch_fixture_reference_output`,
  `test_slm_launch_llama_fixture_reference_output`.
- `[fixture-check-llama]`: `rc=0 failures=0x0`, the program ran (it is not "no
  backend"), and `program_max_abs` is at most 100000 micro (0.1).
- No unlisted `[ERROR]`.

This is the check of the head dim 64 kernels against a reference that shares
no code with them.

## Order and time

A1, A2 (with A3), A4, A5, A6, A7, A10, A8, A9, then boot A', then boot B. Boot A: about 30 min
without the CPU half of A8, about 45-50 min with it. Boot B: about 8 min with
its trip through SD Linux.


### A11. The end of the context (added 2026-12-22 19:54Z, before it was run; run in boot A')

Boot A's `full` run ended with the model's own end token at position 3762, so its bar (`context
full` near 4096) was not met. This run cannot end that way before the limit is close:

```
TCP: python3 checks_1711.py $IP edge 0
```

L2048 then L512 four times is 2048 + 4 x 511 = 4092 prompt tokens in a 4096 context, then up to 64
tokens. Pass: stops with `context full`, `kv_used` 4092 or more, no timeout, no fallback to the CPU
in `slm stats 0`, no `[ERROR]`. If the model ends its answer within the first 4 tokens the check is
not met, and is reported so. Decoding between 3762 and 4092 is not covered by it.
