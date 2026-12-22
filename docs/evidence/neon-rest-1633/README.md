# CPU decode with NEON kernels for the rest of the step (#1633)

SmolLM2-135M-Instruct Q4_K_M on pi-5-1, one thread, 2.4 GHz, before and after
the kernels for KV-cache attention, SiLU, softmax, RoPE, RMSNorm, the SwiGLU
product and the residual adds. Measured 2026-12-22 (UTC).

| Pi 5, SmolLM2-135M | `main` a756753f | #1633, 80fbf58d |
|---|---|---|
| Decode, tok/s, mean of 3 cold boots ± sd | 33.44 ± 0.10 | **43.82 ± 0.59** |
| Boot means | 33.49, 33.49, 33.32 | 44.41, 43.82, 43.23 |
| Median request (n=15) | 33.49 | 44.42 |
| Slowest and fastest request | 32.62, 33.50 | 41.44, 44.44 |
| Time to first token, 64-token prompt, median | 1506 ms | 1354 ms |

The mean is 1.31 times `main`'s. llama.cpp on one thread reached 46.40 tok/s in
the [D1 add-on](../d1-power/METHOD.md) (pi-5-2, n=3), 1.06 times the new mean;
that run was not repeated here, and it is another board.

**The spread of the new image is not noise around one value.** Requests take
one of a few durations: 5.76 s, or about 0.2 s or 0.4 s more. Some also have a
time to first token about 0.1 s longer. Both happen on `main` too:

| Requests hit, of 21 (3 boots, discarded and profiled ones included) | `main` | #1633 |
|---|---|---|
| Slow decode | 2 | 7 |
| Long time to first token | 4 | 6 |

The mechanism therefore already exists on `main`. Whether the branch is hit more
often is neither shown nor excluded: the counts are small and clustered by boot.
The cause is unknown
([#1667](https://github.com/SLM-OS/SLM-Operating-System/issues/1667)). The means
above include the slow requests.

**After two later merges of `main`, one boot each.** One cold boot is a check, not
a new figure for the tables above, which don't include these two:

| | 387fd3fc | 525bdddc, the final code |
|---|---|---|
| `main` merged in | df6b27d4 | 5405aade |
| Five timed requests, tok/s | 41.28, 44.23, 42.69, 44.21, 44.21 | 43.21, 44.72, 44.76, 43.20, 44.76 |
| Mean, tok/s | 43.33 | 44.13 |
| Time to first token | 1357 to 1359 ms | 1345 to 1449 ms |
| Slow decode, of the boot's 7 requests | 2 | 2 |
| Long time to first token, of 7 | 0 | 4 |
| Text against 80fbf58d's | identical | identical |
| `[ERROR]` lines, power-on to DHCP lease | 0 | 0 |
| Captures | [console](raw/head-boot1-console.txt), [run](raw/head-boot1.txt) | [console](raw/head-boot2-console.txt), [run](raw/head-boot2.txt) |

The firmware's throttle word was 0x0 before, during and after the 525bdddc run,
its "since boot" bits included. Under-voltage and throttling therefore don't
explain that boot's slow requests. The merges did not change
`runtime/src/inference/`, so the self-test on the A76 was not repeated.

An earlier build of the branch (e57c0e1a, one boot, five requests) decoded at
44.99 tok/s. Its kernels are the same source; the difference of 1.3 % to the
undisturbed requests of 80fbf58d is unexplained. Code placement is a candidate
and was not tested.

## Where the time goes

Milliseconds per token from `slm stats --profile` in the plain images, the third
boot of each, 319 tokens:

| Class | `main` | #1633 |
|---|---|---|
| matmul-mlp, SwiGLU included | 14.37 | 13.22 |
| gqa (KV-cache attention) | 6.49 | 1.92 |
| matmul-attn | 3.88 | 3.90 |
| lm_head | 2.72 | 2.73 |
| rmsnorm | 0.36 | 0.18 |
| rope | 0.35 | 0.02 |
| add | 0.16 | 0.02 |

RMSNorm, RoPE and the adds save 0.18, 0.33 and 0.14 ms of a 30 ms step. Each is
small but repeats on every boot, so all three kernels stayed.

Images with timers around the loops ([`main`](profile/timers.diff),
[branch](profile/timers-branch.diff), one boot each) split the classes further.
The slots are described at the top of each diff:

| Loop, ms per token | `main` | #1633 |
|---|---|---|
| KV dot products | 3.68 | 0.91 |
| KV weighted sums, rounding to FP16 included | 2.10 | 0.83 |
| Softmax | 0.75 | 0.22 |
| SwiGLU element-wise, SiLU included | 0.94 | 0.18 |
| Q6_K rows | 4.82 | 4.46 |
| Q5_0 rows | 11.02 | 11.02 |
| Q4_K rows | 1.24 | 1.23 |
| Q8_0 rows and LM head | 2.93 | 2.86 |

Still scalar: the Q8_K activation quantiser. All widening and quantising of
activations together takes 0.34 ms per token.

Two readings of the first timing image were open and are explained by the stalls
of #1667. Its 1.60 s time to first token, against 1.50 s, also appears in plain
`main` (4 of 21 requests). Its matmul-attn average is 0.31 ms above the last
token's 3.90 ms, which is 99 ms over 319 tokens.

## The generated text changes

The answer to prompt p1 differs from `main`'s from generated token 4 (counted
from 0): "Virtual memory is a **fundamental** concept" becomes "a **feature** of
operating systems". On the x86-64 host, `main`'s margin between the two words is
0.195 logits, and the branch has 0.158 the other way. Every boot of an image
gave the same text.

Which kernels change results against `main`:

| Kernel | Against `main` |
|---|---|
| KV dot, KV weighted sum, RoPE, residual add, SiLU, SwiGLU product, Q6_K dot | the same bits |
| RMSNorm | the sum of squares runs in eight lanes, so another order of additions |
| Softmax | new `exp`; the sum runs in four lanes |

So the change of text comes from the softmax and RMSNorm. SiLU uses the new `exp`
too, but rounds its result to FP16: compared with `main`'s formula and
`libm::expf` on the x86-64 host, all 65,536 FP16 inputs gave the same bits (a
throwaway test, not in the tree).

The new `exp` is within 1 ULP of `libm::expf` wherever the result is a normal
number. The host test `exp_is_close_to_libm_for_every_input` (ignored by
default, 16.5 s) checks every F32 input from 2^-26 to 128 in magnitude and every
4099th outside, where the result is 1, 0, infinity or NaN. For `x` below about
-87.34 the true result is subnormal or smaller and the new `exp` returns 0, less
than 2^-126 off. On ARM64 and x86-64 every result is that of the scalar
reference, bit for bit.

**On this prompt, `main` and the branch are equally close to llama.cpp.**
Teacher-forced on llama.cpp's own 200 tokens, x86-64 host:

| | `main` | #1633 |
|---|---|---|
| Mean rms logit error, 200 generated steps | 0.2408 | 0.2404 |
| Median rms logit error | 0.1975 | 0.2022 |
| Largest logit error, 263 steps | 3.14 | 2.60 |
| Steps where the first choice differs from llama.cpp's | 4 | 4 |
| First such step | 4 | 13 |

This is one prompt and one model. It does not show that quality is unchanged in
general.

## One boot per image on a Jetson

The same code is in the Jetson image. jetson-nano-2 (Cortex-A78AE at 1728 MHz)
ran Qwen2.5-1.5B-Instruct Q4_K_M once per image, each from a cold power-on, with
prompt p1, 64 tokens in and 64 out. **One boot is a check, not a benchmark
figure.**

| | `main` 5405aade | #1633, 525bdddc |
|---|---|---|
| CPU decode, three timed requests, tok/s | 3.091, 3.090, 3.091 | 3.358, 3.358, 3.358 |
| CPU time to first token, ms | 20446, 20446, 20448 | 18955, 18952, 18951 |
| GPU decode, three timed requests, tok/s | 53.56, 53.56, 53.55 | 53.81, 53.82, 53.80 |
| `slm outcheck`, 16 greedy tokens, GPU against CPU | PASS, identical | PASS, identical |
| CPU text against GPU text, 64 tokens | differ from token 49 | identical |
| `[ERROR]` lines, power-on to DHCP lease, and in the run | 0 | 0 |
| Captures | [console](raw/jetson-main-console.txt), [run](raw/jetson-main.txt) | [console](raw/jetson-branch-console.txt), [run](raw/jetson-branch.txt) |

**The CPU text changes here too,** from generated token 49 (counted from 0):
"The **page** tables are maintained by the kernel" becomes "The **hardware** and
kernel work together". The GPU text is the same on both images, and is the
branch's CPU text. The two words are nearly tied at that token:

| x86-64 host, same prompt | First choice | Margin to the other word, logits |
|---|---|---|
| `main` | page | 0.040 |
| #1633 | hardware | 0.068 |
| llama.cpp | page | 0.037 |

The host gives the text of the board's CPU requests on both versions, so these
margins apply to the board. The cause is the one above: softmax and RMSNorm round
differently, and here that is enough to swap two words. On this prompt `main`
follows llama.cpp's text for longer, up to token 52 against 49. The logit errors
against llama.cpp were not measured for this model.

**NEON against scalar on the A78AE:**
[`raw/jetson-test-console.txt`](raw/jetson-test-console.txt), the test kernel of
525bdddc, 1,442,090 comparisons, no mismatch. That boot was a warm reboot from
Linux; the self-tests compare bits, not time. Its one failing test is the
`stats: counters populated` explained below.

## Checks

- **NEON against scalar on the Pi 5's Cortex-A76:**
  [`raw/selftest-a76.txt`](raw/selftest-a76.txt), 1,442,090 comparisons, no
  mismatch. The one `[FAIL]` line there, `stats: counters populated`, comes from
  the test filter: the tests that fill those counters did not run.
- **Fix-proof** ([`fix-proof/`](fix-proof/)): the whole test kernel in QEMU with
  two kernels broken at a time. Mutation 1 (a wrong register in the KV dot, a
  missing rounding in SwiGLU): 811 and 8086 mismatches. Mutation 2 (one fused
  multiply-add in the weighted sum and one in RoPE): 368 and 319. Unbroken: 0.
  The three network failures in all three files come from starting QEMU without
  the network card that `make test` attaches.
- The first version of the self-test let mutation 2 pass, because it compared
  after rounding to FP16. The cancelling inputs were added for that.

## Method

- Images: default `make kernel PLATFORM=RASPI5`. sha256 `d0e0ad27...` (`main`),
  `8e5b0502...` (80fbf58d), `b80ca4e6...` (e57c0e1a), `45ea1d22...` (387fd3fc),
  `f2127bde...` (525bdddc). The timing images are `3a32f868...` and `a8713378...`.
- Each boot: at least 25 s without power, power on, the model loaded from the
  card, `--ctx 4096 --sampler greedy --seed 1 --gpu cpu`, one request discarded,
  five timed, one profiled ([`tools/pi_run.py`](tools/pi_run.py)). Prompt p1 of
  D1, 64 tokens in and 256 out. The clock read 2400 MHz with no throttling in
  every run.
- The model was in a LittleFS image on the card
  ([`tools/mkstore.sh`](tools/mkstore.sh)), because the board had no network
  cable when the work began. [`tools/qemu-store.sh`](tools/qemu-store.sh) checked
  that image in QEMU first ([log](store/qemu-load.txt)).
- **One boot gave no measurement:** the first boot of e57c0e1a failed to read
  the model, and the SD card stayed stuck until the power was cut
  ([capture](raw/new1-boot1-sd-read-failed.txt),
  [#1663](https://github.com/SLM-OS/SLM-Operating-System/issues/1663)).
- Accuracy: `slm-golden-driver greedy` (llama.cpp 1579b025, x86-64) on the prompt
  ids of [`accuracy/p1-ids.txt`](accuracy/p1-ids.txt) for 200 tokens, then the
  ignored host test `golden_real_model_numerics` on `main` (56f2eb29) and on the
  branch (e57c0e1a with timers, which do not change results). The margins come from
  the throwaway test in
  [`accuracy/top2-test.rs.txt`](accuracy/top2-test.rs.txt).
- Jetson: default `make kernel PLATFORM=JETSON_ORIN_NANO`, sha256 `287a1a71...`
  (`main`) and `90c1082e...` (525bdddc), test kernel `f967431e...`. Started from
  the one-shot session slot of `scripts/jetson-uefi-deploy.sh`, at least 45 s
  without power before the two timed boots, the model from the NVMe ESP,
  [`tools/jetson_run.py`](tools/jetson_run.py). The margins are in
  [`main`](accuracy/top2-qwen-main.txt), [branch](accuracy/top2-qwen-branch.txt)
  and [llama.cpp](accuracy/top2-qwen-llama-cpp.txt): the throwaway test with 64
  output tokens, and `slm-golden-driver greedy`.
- [`tools/compare_text.py`](tools/compare_text.py) compares the texts of two
  captures. The board's address is replaced by `<board>` in the captures.
