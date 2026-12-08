# #1431 evidence: Llama-3.2-1B wrong on the GPU program

Board: jetson-nano-2, UEFI-direct. Model: `llama-3.2-1b-instruct-q4_k_m.gguf` on
the NVMe ESP (`/boot/models/`), sha256 `6f85a640...`, the #1414 pin.

## Step 1: localization (fix not applied)

`step1-actdiff-unfixed.txt` holds the raw serial capture of `slm gpu actdiff 0 0` on
image 559403e6 (f9fb29b2 plus the verb, no fix) and the `slm outcheck` FAIL that
reproduces D1.

- Layer 0 at position 11 of the outcheck prompt matches through the embedding, the
  attention RMSNorm and the Q, K and V projections (cosine 0.999995 or better).
- `rope_q` is the first op that diverges (cosine 0.706), and `rope_k` diverges too
  (0.773). Every later op inherits the error.
- The GPU's `rope_q` output equals the CPU path's pre-RoPE Q rotated with half-split
  pairs (cosine 0.999997). Rotated with interleaved pairs it does not (0.706).
- Cause: the plan carried no pairing, and `slm_rope` always pairs `(i, i + hd/2)`
  (GGML NEOX). `llama` GGUFs are converted for `(2i, 2i + 1)` (GGML NORM), as
  `RopePairing::for_arch` already said for the CPU path (#1156).
- Trigger: architecture `llama` at any position above 0, since position 0 is the
  identity rotation. Layer 0 agrees through Q, K and V, which clears the head size,
  the missing biases and the quant mix up to that point. The later candidates (GQA,
  the tied head, the vocabulary) are cleared by the fixed program's outcheck: 16 of
  16 picks identical on three boots (bar (a)).

## Step 2: support, not refusal

Llama is supported. The fix is small and keeps Qwen's program unchanged:

- a second kernel, `slm_rope_norm`, with the same ABI as `slm_rope`;
- the plan passes the model's pairing in the RoPE op's `scal[0]`;
- `slm_prog_op_sass` selects the kernel from that flag and refuses unknown bits.

`slm_rope` is byte-identical: the regenerated `MANIFEST.json` gains one entry, and
no existing sha256 changes. Llama 3's `rope_freqs` factors are applied in the
shared RoPE table, on the CPU path and the GPU program alike, after being
validated at load.

**The CPU path changed too, for `rope_freqs`.** Before this change neither path
applied Llama 3's `rope_freqs.weight`. The factors are now validated at load and
applied in the shared `RopeTable`, dividing each pair's angle by its factor, as ggml's
`rope_cache_init` does (`theta / ff`). The CPU path's Llama logits therefore move. On
the outcheck prompt the picks are unchanged and the CPU top-2 margins shift by up to
0.19: step 12 goes from 0.055 to 0.142 (Step 1 capture against `B-boot*.txt`). Both
paths share the table, so `slm outcheck` cannot check this part; the independent check
is the Llama fixture against `naive_ref`, which applies the factors itself (R2 below).
No llama.cpp first-step comparison on the real Llama GGUF was made for this issue.

**A known Llama difference not fixed here: RMSNorm epsilon (#1468).** The CPU path
and the program hard-code 1e-6, and Llama-3.2 GGUFs specify 1e-5. Both paths share
the error, so outcheck cannot see it, and the Llama fixture sets 1e-6 so that it
tests the RoPE paths and nothing else. Until #1468 is fixed, "Llama correct on the
GPU program" means the program agrees with the CPU path and with the naive
reference at 1e-6, not with llama.cpp.

## Step 3: the Llama-shaped fixture

`build_llama_program_test_fixture` (seed `0x143c`): arch `llama`, head dim 64, four
query heads per KV head, no Q/K/V biases, tied Q6_K head, `rope_freqs` in [0.1, 1).
It is checked against `naive_ref` (which reads the arch and `rope_freqs` itself and
shares no code with the program or `RopeTable`) with the qwen2 fixture's gap
precondition (0.2) and comparator (0.1).

`fail-before-pass-after.txt` holds the host runs:

| Tree | Llama fixture | Program vs naive, first-step logits | Failure bits |
|---|---|---|---|
| fix reverted (R1: RoPE always half-split) | FAIL | 22.63 | 0x4c: PROG_LOGITS, PROG_TOKENS, PROG_CPU_TOKENS |
| fix reverted (R2: `rope_freqs` ignored) | FAIL | 20.61 (naive vs CPU 20.54) | 0x8d: CPU_REFERENCE, PROG_LOGITS, PROG_TOKENS, NAIVE_VS_CPU |
| fixed (18dbd460) | PASS | 0.028 | 0 |

The qwen2 fixture passes on all three trees (11280 micro). The "before" runs revert
one piece each; f9fb29b2 lacks both, and either one alone fails the check.

Not covered by the fixture: more than one KV head (Llama-3.2-1B has 8), RoPE with
more than one row per launch (batched prefill, B > 1), more than one block, and
real `rope_freqs` values at long context (the seeded factors are chosen so that
every pair moves within 11 positions). `slm gpu opcheck` checks `slm_rope_norm`
against its CPU reference on the model's shapes, B > 1 included, but it was not run
on the board for this issue. The same check runs in the
kernel suite (`test_slm_launch_llama_fixture_reference_output`); the hardware runs of
that test, with and without the fix, are under "Bar (c)".

## Hardware bar (jetson-nano-2, UEFI-direct, 2026-12-08)

Images: A = f9fb29b2 production (sha256 `808db830111c2fc7`, the unfixed baseline);
B = 18dbd460 production (`089409b5bc50a77f`); C = 18dbd460 SASS test kernel
(`ae4e17ff7908b081`); D = C with the plan's pairing reverted (R1, `d4b9de322441a496`).
Shell over the labctl serial console. Decode: `slm launch <h> --ctx 4096 --sampler
greedy --seed 1 --gpu on`, then `slm prompt 0 --raw --max 256` with `p1.txt` (Qwen)
or `llama32/p1.txt` (Llama), `slm reset 0` between runs (the D1 method; D1 drove the
shell over TCP, and printing over the UART costs about 0.5 %).

### Bar (a): Llama-3.2-1B on B, 3 boots (`B-boot1.txt`, `B-boot2.txt`, `B-boot3.txt`)

| Boot | `slm outcheck` | First-step logits GPU vs CPU | Decode tok/s |
|---|---|---|---|
| 1 (BootNext) | PASS (identical), 16/16 | max 0.3733, RMS 0.0761, cos 0.999476 | 57.795, 57.797 |
| 2 (cold) | PASS (identical), 16/16 | max 0.3733, RMS 0.0761, cos 0.999476 | 57.892, 57.883 |
| 3 (cold) | PASS (identical), 16/16 | max 0.3733, RMS 0.0761, cos 0.999476 | 57.825, 57.810 |

Picks: " Berlin. The capital of Italy is Rome. The capital of Japan is Tokyo." Before
the fix the same check failed at step 0 (`step1-actdiff-unfixed.txt`).

Tolerance for the first-step logits: 1.5 (`GOLDEN_LLAMA_TOLERANCE`), set when the
run was planned. It is a check on the evidence; outcheck itself prints the line and
judges the picks only. The CPU path quantizes activations to Q8_K before each matmul, and the
GPU program keeps them in FP16, so the two differ by the Q8_K rounding that
`GOLDEN_LLAMA_TOLERANCE` bounds (up to about 1.43 measured on `tiny_qwen2`). The
measured 0.373 is a quarter of it. The control is Qwen on the same boots: 0.370,
cos 0.999664. The program has run correctly on Qwen since #1336, so a gap of the
same size is that rounding and not a model-specific error. The wrong pairing gave
a cosine of 0.706 at layer 0's `rope_q` alone. The 1.5 comes from a different
comparison (the program against llama.cpp on `tiny_qwen2`), so it is used here by
analogy. The stronger support is the Qwen control, and 1.5 would not protect a pick:
the smallest CPU top-2 margin in the run is 0.142 (step 12).

### Bar (b): Qwen2.5-1.5B unchanged

| Image | Boots | `slm outcheck` | First-step max / cos | Decode tok/s (p1, 256) |
|---|---|---|---|---|
| A (baseline) | 1 | not run | not printed (A lacks the line) | 53.660, 53.669, 53.668 (mean 53.666) |

(The production-image files `A-qwen.txt` and `B-boot*.txt` are the relevant lines
copied from the serial captures, with notes in parentheses; the shell echo and the
generated text are left out. Boot 3's verdict line was cut off by the capture
pattern; its picks and logits line are complete.)
| B (fix) | 2 | PASS (identical) both | 0.3701 / 0.999664 both | 53.746, 53.744, 53.745, 53.744 (mean 53.745) |

B is 0.15 % faster than A (within run-to-run spread, and inside the 2 % bar).
Output bytes are identical (1376). The Qwen program is unchanged: launches=423,
barriers=310 on both images, and `slm_rope` is byte-identical in `MANIFEST.json`.

### Bar (c): 3 UEFI suite boots of C, plus one of D (`suite-classify.txt`, `suite-extract.txt`)

| Boot | Summary | Outside the Jetson list | Llama fixture |
|---|---|---|---|
| C1 (cold) | 9 failures, all listed (#1267, #1268, #1269, #1270 x3, #1271 x3) | none | PASS, 0x0, program vs naive 0.0275 |
| C2 (cold) | the same | none | PASS, 0x0, 0.0275 |
| C3 (cold) | the same | none | PASS, 0x0, 0.0275 |
| D (fix reverted, session boot) | 10 failures | `test_slm_launch_llama_fixture_reference_output` | FAIL, 0x4c, program vs naive 22.64 |

`classify.sh` on C1-C3 exits 0. The qwen2 fixture passes on all four boots
(program vs naive 0.0118). D's 22.64 on the GPU matches the host R1 figure of 22.63
on the soft program.
