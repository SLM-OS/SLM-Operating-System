# One and two CPUs on a Pi 5, after the merge of #1633 (#1170)

pi-5-1, 2026-12-22 (UTC), SmolLM2-135M, greedy, context 4096, 2.4 GHz during
prompts. The board was on a generic 5 V / 3 A (15 W) USB-C supply, so nothing
was run with more than two threads.

| Image | sha256 | Cold boots |
|---|---|---|
| `main` 50548717 | `30c8f2bb88bdf92a...` | 2 (`b1`, `b4`) |
| branch 913a45c9 | `1049e38264cec467...` | 2 (`b2`: the model did not load; `b3`) |

`-console.txt` is the telnet text of a boot, `-summary.txt` what the driver
`par_run2.py` printed. `main-texts.json` holds the four texts of `main` that the
branch is compared with.

## Speed

Decode, tok/s, prompt `p1`, 256 tokens. Each row is five timed prompts after a
discarded one, all in one boot, so these are not n=5 cold boots.

| Image, threads | Five prompts | Median | TTFT, ms |
|---|---|---|---|
| `main`, 1 (`b1`) | 44.70 43.14 44.70 44.70 44.69 | 44.70 | 1346-1450 |
| `main`, 1 (`b1`) | 44.69 44.69 44.71 44.69 44.71 | 44.69 | 1345-1447 |
| `main`, 1 (`b4`) | 44.74 44.75 44.73 44.74 44.73 | 44.73 | 1343-1447 |
| `main`, 1 (`b4`) | 44.73 44.74 44.73 44.72 44.72 | 44.73 | 1345-1450 |
| branch, 1 (`b3`) | 42.57 44.09 44.10 42.60 44.12 | 44.09 | 1361-1464 |
| branch, 1 (`b3`) | 43.62 43.61 43.61 43.61 43.62 | 43.61 | 1373-1478 |
| branch, 2, spin (`b3`) | 65.63 65.62 69.24 69.23 65.60 | 65.63 | 868-972 |
| branch, 2, WFE (`b3`) | 69.07 68.80 68.49 68.39 68.41 | 68.49 | 868-978 |

The other prompts, one run each, against `main` `b1`:

| Prompt | Tokens | `main`, 1 | branch, 1 | branch, 2, spin |
|---|---|---|---|---|
| `p1` | 256 | 44.725 | 43.605 (-2.5 %) | 68.437 (1.53 times) |
| `p2` | 256 | 45.803 | 44.724 (-2.4 %) | 69.373 (1.51 times) |
| `p3` | 256 | 45.740 | 44.656 (-2.4 %) | 69.338 (1.52 times) |
| `L512`, after a 512-token prompt | 128 | 38.791 | 37.788 (-2.6 %) | 58.000 (1.50 times) |

- **Two threads decode 256 tokens at 65.6-69.4 tok/s, 1.47 to 1.55 times the
  44.7 of `main`.** That is every such run of the one boot with two threads.
  The five spin prompts fall on two levels, about 65.6 and 69.2, with nothing
  between; the longer runs below gave 68.4-68.6. The two levels are not
  explained. For the 512-token prompt the first token comes after 8.5 s instead
  of 12.8 s (one run each).
- **One thread was 2.4-2.6 % slower than `main` on every prompt** of the table
  above. This is one boot of the branch, on image 913a45c9, which is older than
  the direct calls of the dot kernels (77a84663). The boot means of one image
  spread from 43.23 to 44.41 tok/s in [#1633](../../neon-rest-1633/README.md),
  so a boot can differ by as much without a change to the code. Five boots per
  image, on the final head, will decide.
- **Spin against WFE: no difference shown.** WFE was ahead in the five prompts,
  spin by 0.2 % in the longer run.

## Energy at the wall plug

**Preliminary: measured on the generic 15 W charger.** The figures include its
losses and can't be compared with later ones on the official 27 W supply. Energy
will be measured again after the change of the supply.

Prompts without a pause; energy includes the prefill of each prompt and the
losses of the supply.

| Image, threads | Window, s | Tokens | Decode, tok/s | Mean, W | J per token |
|---|---|---|---|---|---|
| `main`, 1 (`b1`) | 80.2 | 2816 | 44.73 | 8.75 | 0.249 |
| `main`, 1 (`b4`) | 79.1 | 2816 | 44.33 | 8.92 | 0.251 |
| branch, 1 | 80.4 | 2816 | 43.62 | 8.92 | 0.255 |
| branch, 2, spin | 75.4 | 4096 | 68.55 | 10.62 | 0.196 |
| branch, 2, WFE | 75.7 | 4096 | 68.41 | 10.58 | 0.196 |

Idle: `main` 5.75 W (`b1`) and 5.76 W (`b4`), each over 74 s with the model
loaded. Branch 5.74 W over 80 s before any worker existed (`b2`), and 5.80 W
over 54 s with one sleeping worker (`b3`). The window noted in
`b3-branch-summary.txt` is longer, but the stop test overlapped both its ends;
only 10:39:58 to 10:40:52 was quiet.

`power-samples.csv` has every reading of the plug in these windows, 1376 in all,
and `power-windows.csv` what labctl computed from them (energy, mean, lowest and
highest power, coverage 1.0 in each). They were read back from labctl's records
after the runs. The plug's network address was left out; times and values are
unchanged. Energy is the sum of each reading times the seconds until the next
one, which gives labctl's figures to within 0.4 %. The idle figures are parts of
the stored windows: `b1` from 10:17:50 and `b4` from 10:49:15, both without the
10 to 11 s after the last prompt, and `b3` as given above.

The throttle word was 0x0 in every reading. The highest temperature read was
52.6 °C.

## Same text, stop, kill, closed connection

- Four prompts (three of 256 tokens, and 128 tokens after a 512-token prompt)
  gave the text of `main` at one and at two threads.
- With two threads: `slm stop` and a kill in prefill and in decode, and a telnet
  connection closed in prefill and in decode. After each of the six, a prompt
  gave the right text. No worker was lost and no loop was redone.

## The boot that did not load the model

In `b2` the SD card stopped answering during the first `slm load`
([#1663](https://github.com/SLM-OS/SLM-Operating-System/issues/1663), seen
before on another branch). No worker had been started on that boot. The console
was not recorded at that moment, so the first error is lost. No cause is shown.
The same image loaded on its next cold boot. The counts, 1 of 2 loads failed on
the branch and 0 of 2 on `main`, show no difference between the images. Later
failures and all counts: [`../sd-alternating/`](../sd-alternating/README.md).

## Not done

Three and four threads and energy on the official 27 W supply, a 10-minute run
and the 10-boot series. Five cold boots per setting were measured later [on
pi-5-2](../speed-pi-5-2/README.md), which also shows where the levels of two
threads come from there; a series on this board was [stopped at boot
5](../speed-4f933bc2/README.md) by SD card failures. A [Jetson
check](../jetson/README.md) was made later the same day.
