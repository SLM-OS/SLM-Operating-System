# #1715 with the #1681 stack merged in: final run

Written 2026-12-22, before any board run of these images. Image, sha and contents: `IMAGE.txt`.
Setup, `$I`, `$SH`, `$T`, `$PR`, `$Q`, `$L` as in `../1715/CHECKS.md`, with
`RAW_1488=$I/1715-merged/raw`. The bars are the old ones.

New in this image besides #1715: #39's clock governor (#1714), late BPMP replies (#1718), stricter
model loaders (#1721, #1724), and the CPU work of #1681. A failure in loading, opcheck or the texts can
therefore come from the loaders too. CPU 1728 MHz, GPU 1020 MHz and EMC 3199 MHz in fixed mode are
the clocks of the earlier runs, so those compare.

## Every boot, first and last

```bash
$SH $RAW_1488/clocks-<boot>-start.txt 60 "kernel status" "clocks fixed" "clocks"
... the boot's checks ...
$SH $RAW_1488/clocks-<boot>-end.txt 60 "clocks"
```

`clocks fixed` comes before `slm load` and before `run_cycle.py`, which does not give it. The mode
lasts until a reboot or `clocks auto`.

PASS, at the start and at the end:
- `kernel status` has the sha of `IMAGE.txt`, without `-dirty`;
- `clocks fixed` does not print `FAILED`; `clocks` prints `mode       fixed, 0 clock changes`;
- `cpu ran at` about 1728 on all six cores, emc 3199 MHz, gpc0clk and gpusysclk 1020 MHz, `0 drops`.

Clock changes or other rates at the end: the boot's times don't count, its results do.

Also no `[ERROR]` line outside the deploy skill's list, and none of `no #1166 prefill matmuls in the
operator library`, `no slm_mm_q6k_hmma_b1s`, `no HMMA GQA kernel`.

## Order

| Boot | Image | Checks | Stop here if |
|---|---|---|---|
| B | `slmos.bin` | 1, 3, 4 | 1 fails |
| A | `slmos-golden.bin` | 2 | it fails |
| C1, C2 | `slmos.bin` | 5, 6, 3 again, then 7 | |

C1 and C2 are fresh boots with nothing before the speed run but the clock commands.

## 1. opcheck and the descriptor (boot B)

Commands as in `../1715/CHECKS.md` check 1: Qwen first, then Llama. Start `serial_capture` before.

```bash
python3 $I/1715/check_1715.py opcheck <boot B serial logs, in order>
python3 $I/1715-merged/check_merged.py smcfg <the same logs>
```

PASS: `slm gpu opcheck: 0 failed` for both, no fault or timeout line, both scripts PASS. The second
wants `smcfg 17/34/42` on exactly the `slm_mm_q4k_hmma_ahead` launches (9 to 64 rows: mm_q, mm_o,
mm_gate, mm_down_alt, and Llama's mm_k) and `0/0/0` on every other line.

## 2. Goldens (boot A), required

They have never run with the descriptor fields set.

```bash
$SH $RAW_1488/golden.txt 600 "slm gpu golden" "slm gpu golden batch" \
    "slm load $Q" "slm golden 0" "slm golden 0 batch" "slm golden 0 drop-bias"
```

PASS: the first four print `PASS`; `drop-bias` prints `FAIL` and `restored: yes`. `FAIL, the check did
not run` is a failed check. `slm gpu golden` uses the small test model built into the image.

**Llama has no golden.** The only real-model record in the tree is Qwen's
(`scripts/fixtures/slm/qwen25_real_golden.rec`), and Llama has no Q/K/V bias to drop. Do not run
`slm golden` on it: the token ids are Qwen's. For Llama, checks 1, 3 and 5 stand in. The Llama
fixture test (`fixture-check-llama`) is no substitute: its matmuls have N of at most 256, so it never runs the `_ahead` kernel, and it
is in the test kernel only.

## 3. outcheck (boots B, C1, C2)

`slm outcheck <handle>`, both models. PASS: `PASS (identical)`. A near-tie is reported with its margin.

## 4. Recovery after a hang (boot B, last)

As `../1715/CHECKS.md` check 5. Also: `clocks` after it still shows fixed mode, 0 changes, GPU 1020 MHz.

## 5. Six texts (C1, C2)

As `../1715/CHECKS.md` check 6: `d30e2f934a77`, `11c9968c565a`, `52986460b13f` (Qwen p1, L512, L2048),
`29cd0f4c4f51`, `8d397a54504c`, `78c15e274128` (Llama).

## 6. Speed (C1, C2)

```bash
python3 $T/run_cycle.py slmos <ip> <n>       # n = 1, 2
python3 $I/1715/check_1715.py speed $RAW_1488
python3 $I/1715-merged/check_merged.py speed $RAW_1488
```

| Series | First token, ms: 4715629d | Bar | Decode, tok/s: 4715629d | Bar |
|---|---|---|---|---|
| Qwen p1 | 55 | 60 | 62.61 | 62.29 |
| Qwen L512 | 374 | 421 | 61.84 | 61.54 |
| Qwen L2048 | 1545 | 1732 | 58.92 | 58.64 |
| Llama p1 | 56 | 66 | 80.06 | 79.67 |
| Llama L512 | 226 | 307 | 79.23 | 78.83 |
| Llama L2048 | 936 | 1260 | 76.25 | 75.86 |

`check_1715.py` decides on the bars. `check_merged.py` compares the first token with 4715629d: more
than 2 % off (1 ms at p1) is not a failed bar, but it is reported as a change that came with the merge. The
"predicted" figures `check_1715.py` prints are those of 2026-12-22, before the first board run.

## 7. One prompt in auto mode (C1, C2, last)

What the default gives. No bar; the first token is reported next to the `clocks fixed` one of the same
boot. `run_cycle.py` leaves the last model (Llama) loaded in handle 0 and its session closed.

```bash
$SH $RAW_1488/auto-<n>a.txt 120 "slm launch 0 --ctx 4096 --sampler greedy --seed 1 --gpu on" \
    "@prompt:$PR/L512.txt:256" "slm reset 0" "clocks auto"
sleep 10
$SH $RAW_1488/auto-<n>b.txt 120 "clocks" "@prompt:$PR/L512.txt:256" "clocks" "slm reset 0" \
    "clocks fixed" "clocks" "@prompt:$PR/L512.txt:256" "slm close 0"
```

The `clocks` after the sleep should show auto mode and `clocks lowered`; if not, report its `because`
line. The first prompt is a warm-up in fixed mode. The auto prompt must give the same text as the fixed
one. Then fixed mode reads back as at the start: `mode       fixed, 0 clock changes`,
1728 / 1020 / 3199 MHz. The end check of the boot comes before this one, since `clocks auto` ends the
series' fixed mode.

## On the host, by builder C

`make test`, `make test-mm-bs16-emu`, and the SASS of all 36 kernels against `MANIFEST.json`:
results in `IMAGE.txt`.

## Not run

- The console line and the fallback to `_bs` with an older operator library: it needs a third image
  with old shaders. A kernel test covers the choice.
- Auto mode beyond check 7. Every other figure is under `clocks fixed`.

## Bring back

Boot logs, all serial output, `$RAW_1488/` whole, the output of the four script runs, and per check PASS
or FAIL with the line that shows it. Host names and MAC addresses are replaced in copies to be committed.
