# Log of the prefill matmul work (#1744)

Times are UTC, from labctl's clock.

## JetPack bench 1, 2026-12-23 (`jetpack-1/`)

- Kernels and METHOD.md committed as `bb0f5cf65` before the board was powered on.
- 14:10: first power-on. The boot menu lost the `Down` key and the board booted
  its default SLM-OS; one power cycle later it was at SD Linux.
- SD Linux was at 25W. MAXN_SUPER and `jetson_clocks` set, GPU 1020 MHz and EMC
  3199 MHz before and after both runs. Put back to 25W, bench files removed, board
  off at 14:15, as found.
- `r1-env.log` starts with a wrong date: SD Linux had not set its clock yet.
- Both runs: 704 of 704 checks passed, and the deliberately wrong launch failed.
- Kernels in use today had the sha256 of `MANIFEST.json`.

### Result (measured; `jetpack-1/pick.txt`, columns from run 1, times from run 2)

Qwen2.5-1.5B, ms of a prompt step per 64 rows:

| shape | now | chosen, 256 rows | predicted |
|---|---|---|---|
| gate, up | 19.1 | 15.2 | 16.2 |
| down, Q6_K | 9.8 | 5.9 | 5.6 to 6.2 |
| down, Q4_K | 5.7 | 3.5 | 4.1 |
| q, o | 4.4 | 2.8 | 2.8 |
| k, v | 4.6 | 0.8 | 0.8 |
| sum | 43.6 | 28.2 | 29.5 to 30.1 |

| rows | Qwen now | Qwen chosen | Llama now | Llama chosen |
|---|---|---|---|---|
| 64 | 43.8 | 35.7 | 26.1 | 23.7 |
| 128 | 43.6 | 29.6 | 26.2 | 21.9 |
| 256 | 43.6 | 28.2 | 26.3 | 21.1 |
| 512 | 43.5 | 27.4 | 26.3 | 20.2 |

The rule of METHOD.md says go at 128 and at 256 rows: checks pass, the sum is at
or under 30.5, and no shape is slower at 64 rows.

`now` is 43.6 ms here and 41.9 ms in the profile on SLM-OS. The difference is not
explained; the bench scrubs the L2 before every launch, which a prompt step does
not.

### A simpler launch rule

Chosen after seeing the data, read from run 2: 16-tile CTAs with 6 warps for
N > 512 and more than 64 rows in the last CTA row, otherwise 8-tile CTAs with 8
warps, x groups as neighbours. Qwen 37.9 / 29.8 / 28.2 / 27.4 and Llama
24.0 / 22.9 / 21.2 / 20.3 ms at 64 / 128 / 256 / 512 rows. The kernels that split
the Q6_K scale (`pf8s`, `pf16s`) were slower than the others for every down
projection at 256 rows and are dropped.

## First SLM-OS run, 2026-12-23 (`slmos-1/`)

Plan and bars: METHOD-slmos-1.md. jetson-nano-2, one cold boot for each image:
`main` `4eb0b1e38`, `new` `9f53b9b4a`.

The first series on `new` (`slmos-1/new-void-auto-clocks/`) is void: the script
sent `clocks fixed` before the shell answered, so it ran in auto mode. The series
was repeated on the same boot with the clocks checked (`slmos-1/new/`). The void
figures were within 1 % of the repeated ones and are not used.

### Result (measured, `clocks fixed`, 0 changes before and after)

First token in ms, two runs each:

| Model | Tokens | main | predicted | new |
|---|---|---|---|---|
| Qwen | 64 | 54 | 50 | 45, 46 |
| Qwen | 512 | 374 | 251 to 268 | 252, 253 |
| Qwen | 2048 | 1545 | 1053 to 1124 | 1038, 1038 |
| Llama | 66 | 56 | 54 to 60 | 50, 50 |
| Llama | 512 | 226 | 185 to 191 | 188, 188 |
| Llama | 2048 | 935 | 772 to 795 | 781, 781 |

Every bar is met. Qwen at 64 and 2048 tokens and Llama at 66 came out faster than
predicted. Decode is that of main: 62.57 / 61.79 / 58.90 tok/s on Qwen and 80.14 /
79.30 / 76.32 on Llama. Session arena for Qwen at `--ctx 4096`: 132 MB (131
predicted, 118 on main).

Checks on `new`: `slm gpu opcheck 0` 0 failed for both models at every row count
(run after the timed series), with SM_CONFIG 17/34/42 on pf8 and 26/42/42 on pf16;
the 24 odd-length texts and the benchmark texts equal those of main.
`nvgpu cold race 400` beside Llama prompts of 2048 tokens: 1600 results, 0 wrong,
the slowest round 103 ms. A prompt step of 256 rows takes up to 91 ms on Llama and
120 ms on Qwen at position 0, and the others wait for it. `slm gpu inject hang`:
the prompt went on after the recovery and gave main's text, and the next prompts
ran at full speed.

### What the sweep changed

pf is faster than the kernels of main at every measured length from 9 to 64. Two
lengths were slower than on main: Llama at 65 tokens (45.7 against 38.7 ms) and at
129 (69.3 against 65.6). So the cutting rule of METHOD-slmos-1.md applies.

opcheck also showed that pf8 at 9 rows beats b8 at 2 rows for Q6_K ffn_down (385
against 520 us on Qwen, 445 against 842 on Llama), so pf8 now takes 2 to 8 rows as
well, up to N = 2048. That is not in METHOD-slmos-1.md: it was found in the data.
It makes a short last step cheaper, which changes the choice of the rule. The
table has the worst loss in ms against the best cut, over the measured lengths,
from the sweep with f(2..8) lowered by what opcheck gives (2.2 ms on Qwen, 5.8 on
Llama, derived):

| Cut at 64 or 128 | Qwen | Llama |
|---|---|---|
| never | 19.0 | 7.5 |
| 65, 129 | 7.9 | 2.3 |
| 65, 129 to 136 | 3.4 | 2.3 |
| 65, 129 to 144 | 2.9 | 3.6 |
| 65, 129 to 192 | 1.1 | 3.9 |
| 65, 129 to 136, 193 | 3.7 | 0.7 |

No rule keeps both models within 1 ms, so the third row is taken: the smallest
worst loss.

## Second SLM-OS run, 2026-12-23 (`slmos-2/`)

Plan and bars: METHOD-slmos-2.md. Image `62dea636b` (origin/main `c7d186879`
merged in), one cold boot, `clocks fixed`, 0 changes. GPU ms of the prompt:

| Tokens | Qwen main | predicted | Qwen | Llama main | predicted | Llama |
|---|---|---|---|---|---|---|
| 2 | 28.6 | 26.4 | 27.6 | 24.4 | 18.7 | 20.3 |
| 8 | 29.4 | 27.2 | 27.8 | 25.1 | 19.3 | 20.5 |
| 65 | 59.6 | 52.2 | 50.3 | 38.7 | 38.4 | 36.1 |
| 129 | 104.0 | 78.1 | 76.3 | 65.6 | 62.0 | 59.7 |
| 130 | 117.3 | 89.2 | 88.6 | 78.1 | 68.7 | 68.1 |
| 136 | 118.4 | 90.0 | 89.1 | 78.8 | 69.3 | 68.4 |

No measured length is slower than on main by more than 0.1 ms. The benchmark
prompts, decode and the texts are those of the first run.

Two bars of METHOD-slmos-2.md were not kept as written:

- `slm gpu opcheck` was not run on this boot. Boot B of the third run covers it, on
  an image whose GPU kernels and launch rule are the same.
- "Every other length within 1 % or 1 ms of `slmos-1/new/`" was missed at 2 tokens
  (Llama), 4, 8 and 321 (both) and 264 (Llama). All are faster, by 1.2 to 9.6 ms: the
  bar forgot that a short last step also ends longer prompts.

Two predictions missed. Llama at 65 and 129 tokens is 2.3 ms faster than
predicted, outside the 2 ms band: a step that isn't the prompt's last leaves out
the LM head (#1166), 1.9 ms on Qwen and 2.2 on Llama, and the prediction counted
it for both parts. The gain at 2 to 8 rows is about half of the one predicted for
Qwen and 70 % for Llama.

The rule applied again, with the LM head counted once (`slmos-2/cut_rule.txt`),
worst loss in ms:

| Cut at 64 or 128 | Qwen | Llama |
|---|---|---|
| never | 20.7 | 9.6 |
| 65, 129 | 8.8 | 4.5 |
| 65, 129 to 136 (this image) | 5.6 | 4.5 |
| 65, 129 to 192 | 3.5 | 4.5 |
| 65, 129 to 193 | 1.1 | 1.7 |

The last one is better by more than 1 ms, so it is taken, and its lengths are
timed in the next run. Expected there (derived): 92.6 to 98 ms for Qwen at 137 to
192 tokens and 111 at 193, and 71 to 75 for Llama at 137 to 192 and 84 at 193.

## Proof runs, 2026-12-23 (`slmos-3/`)

Plan and bars: METHOD-slmos-3.md. Images of `3f480a999`: golden
`017ee0d74d85a569`, production `38120064ef13ddc9` (sha256, first 16 digits).

- **Boot A failed the first time through a build mistake.** The golden options were
  given as make variables, which the Makefile ignores, so the image had no
  fixtures and `slm golden` printed its usage text (`golden-no-fixture.txt`). The
  image was rebuilt with `EXTRA_KERNEL_CMAKE_ARGS` and booted again.
- **Boot A, goldens** (`golden.txt`): `slm gpu golden` PASS (0.021 from the exact
  reference), batch PASS (0.026), `slm golden 0` PASS (0.036), batch PASS (0.036);
  the limit is 0.1 for each. `drop-bias` FAIL and restored, as it must.
- **Boots B and C, speed and texts** (`tools/check_boot.py slmos-1/main slmos-3/B`,
  and `C`): every bar met on both. First token on B and C: Qwen 45 to 46, 252 to
  253 and 1035 to 1038 ms; Llama 50, 188 and 781 ms. None of the 51 lengths is
  slower than on main. Lengths 137, 192 and 193 are within 1 ms of the values
  expected in the entry above. All texts equal main's.
- **Boot B, `slm outcheck`**: PASS (identical) on both models. Its prompt has 12
  tokens, so it covers a short step only.
- **Boot B, race**: 400 rounds beside Qwen prompts of 2048 tokens, 1600 results, 0
  wrong, 0 errors, slowest round 136 ms.
- **Boot B, `slm gpu inject hang`**: the 2048-token prompt gave main's text after
  the recovery; the next two prompts took 1038 and 252 ms to the first token.
- **Boot B, `slm gpu opcheck 0`** (`B/opcheck-serial.txt`): 0 failed on both
  models at all eight row counts. SM_CONFIG 17/34/42 on pf8, 26/42/42 on pf16,
  unset elsewhere. Qwen's `mm_k` is less exact than on b8: largest error 0.25
  against 0.001, within the unchanged limit.

Each board image needed one trip through SD Linux. Afterwards the session slot was
cleared, SD Linux was at 25W, and the board was left off.

## Repeat after merging main, 2026-12-23 (`slmos-4/`)

Plan: METHOD-slmos-4.md. Image of `3ec050bf3` (sha256 `55465b1b75039e45`), which has
main's #1792.

- **Boots D and E**: both reached the prompt in 43 and 38 s of capture with no
  `[ERROR]` line, and `tools/check_boot.py` reports every bar met. Clocks fixed, 0
  changes.
- First token: Qwen 45 to 46, 252 to 253, and 1037 to 1038 (D) or 1033 to 1034 ms (E);
  Llama 50, 188 to 189, and 781 to 782 ms. As expected, within 1 ms of B and C to 512
  tokens and 4 ms at 2048.
- **`slm outcheck` on D**: PASS (identical) on both models.

## Final boots, 2026-12-23 (`slmos-5/`)

Image of `90c597e8f` (sha256 `eb94924ffedd3f9f`), the head after the critic's round 1,
with main up to `4e906643e` (#1793). Bars: those of METHOD-slmos-4.md.

- **Boots F and G**: both reached the prompt with no `[ERROR]` line, `kernel status`
  shows `90c597e8f`, clocks fixed with 0 changes, and `tools/check_boot.py` reports
  every bar met: all texts equal main's.
- First token: Qwen 45 to 46, 252 to 253, and 1037 to 1038 (F) or 1036 ms (G); Llama
  50, 188 to 189, and 781 to 782 ms. Decode: Qwen 62.56 to 62.62, 61.78 to 61.84 and
  58.94 to 59.00 tok/s; Llama 80.04 to 80.15, 79.28 to 79.32 and 76.30 to 76.35.
- **`slm outcheck`**: PASS (identical) on both models, on both boots.
- **`slm gpu opcheck 0` on F** (`F/opcheck-serial.txt`, Llama first): 0 failed on both
  models at all eight row counts, with the largest errors of boot B.

The board was left as before: session slot cleared, 25W on SD Linux, off.

## Repeat after the scheduler changes, 2026-12-23 (`slmos-6/`)

Plan: METHOD-slmos-5.md. Image of `158ed35a3` (sha256 `c418d42a55ccf3de`), with main
up to `55b4e9566` (#1810, #1765, #1808, #1821).

- **Boots H and I**: both reached the prompt in 42 s of capture with no `[ERROR]`
  line, `kernel status` shows `158ed35a3`, clocks fixed with 0 changes, and
  `tools/check_boot.py` reports every bar met: all texts equal main's.
- First token: Qwen 45 to 46, 252 to 253, and 1035 to 1036 (H) or 1038 to 1039 ms (I);
  Llama 50, 188 to 189, and 781 to 782 ms. Decode: Qwen 62.52 to 62.59, 61.81 to 61.94
  and 58.90 to 59.04 tok/s; Llama 79.97 to 80.15, 79.29 to 79.31 and 76.30 to 76.32.
- GPU time of the prompt, all 51 lengths of the sweep: at most 0.6 ms outside the range
  of F and G. The scheduler changes make no difference that these boots show.
- **`slm outcheck`**: PASS (identical) on both models, on both boots.
- **`slm gpu opcheck 0` on H** (`H/opcheck-serial.txt`, Qwen first): 0 failed on both
  models at all eight row counts, and every error is the one of boot F.
- The captures were scrubbed with `check-evidence-scrub.py --fix` before they were
  compared and committed (two MAC addresses per boot capture, and home paths).

The board was left as before: session slot cleared, 25W on SD Linux, off.

## Points left open by the bench, closed

**Rule 1, emulation.** The bench ran at 14:10; the full emulation passed only at
14:29, so the go was provisional until then. With rows 2 and 8 added it passed again
at 16:12: 736 source checks, all mutants fail as they must, and the compiled kernels
have the expected registers and code size. Kernel source and test are unchanged since
(`413c25b83`).

**Rule 3, the simpler launch rule, on data it was not chosen from.** `slm gpu
opcheck` at 64 rows, GPU time in us. Before: image `2f58a9ae` of #1715, 2026-12-22,
which has main's matmul kernels
(`docs/evidence/gpu-speed-1488/prompt-matmul-slmos/merged/`). After: `slmos-1/new` and
`slmos-3/B`. One launch each, so differences of a few us mean nothing:

| Shape | Qwen before | after | Llama before | after |
|---|---|---|---|---|
| `mm_gate` | 330 | 308, 306 | 381 | 354, 357 |
| `mm_down`, Q6_K | 699 | 458, 453 | 607 | 520, 523 |
| `mm_down_alt`, Q4_K | 406 | 332, 322 | 373 | 357, 360 |
| `mm_q` | 80 | 67, 67 | 102 | 96, 97 |
| `mm_o` | 80 | 68, 68 | 104 | 99, 100 |
| `mm_k` | 80 | 52, 52 | 73 | 63, 64 |

No shape is slower at 64 rows.

**Short remainders**, first token in ms, main and boots B to E:

| Tokens | Steps | Qwen main | now | Llama main | now |
|---|---|---|---|---|---|
| 65 | 64 + 1 | 67 | 58 | 43 | 40 |
| 100 | 100 | 94 | 68 | 59 | 52 |
| 129 | 128 + 1 | 112 | 84 | 70 | 64 |
| 200 | 200 | 172 | 123 | 110 | 91 |

**Why the first token beat the prediction.** METHOD-slmos-1.md took 0.86 to 1.0 of the
bench's gain, because #1166 had reached only 0.86. The whole gain arrived: Qwen saves
15.3 ms per 64 tokens at 512 tokens and 15.8 at 2048, the bench promised 15.4. Why
#1166 fell short and this did not is not known.

**Other users of the GPU.** While a step is in flight the scheduler and eviction
dispatches do not wait: they take their CPU fallback at once
(`slm_gpu_try_run_with_input`). MNIST waits with its caller's interrupt state
restored, until the step ends or its 5 s deadline passes (`dispatch_lock_acquire`),
and its own 2 s limit starts after that. That wait is at most one step if it gets the
channel at the next gap: on Qwen 46 ms at 64 rows and position 0 before, 120 ms at 256
rows now. The slowest race round (136 ms) includes the wait and the dispatches; it was
not measured on main. The last step of a 2048-token prompt is the longest: about 138 ms,
53 on main (derived: linear in the position, plus the LM head). A caller of the
blocking dispatch that comes with interrupts masked spins masked for that long. The
cost to the other users is tracked in #1815. What changes for the scheduler and eviction is that more of
their dispatches in a row can fall back to the CPU; that was not counted.

## The outdated test

Between runs 3 and 4 the full QEMU suite found one outdated expectation that the
filtered test runs had missed: `test_slm_prog.c` still expected unset shared memory
fields for a Q6_K matmul of 64 rows. The kernel code was right.

## Files changed after the runs

After runs 1 to 5, `scripts/check-evidence-scrub.py --fix` (#1816) replaced the
home-directory part of 137 paths with `~` in 27 files: the `cmd:` lines of the
`*-bench.txt`, `race.txt`, `hang.txt` and `qwen-outcheck.txt` captures, and one line
each of `tools/boot.sh` and `tools/checks.sh`. Its `--verify` found no other
difference. `check_boot.py` (all seven boots), `pick.py` and `cut_rule.py` print the
same as before. No file listed in `jetpack-1/SHA256SUMS` changed.

`check_boot.py` compares those `cmd:` lines too, so a new capture has to be scrubbed
before it is compared with `slmos-1/main`.
