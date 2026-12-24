# Shared board series: #1693 part 1 (#1828) and #1812

One series for two pull requests, run from one tree. This folder holds its captures for
both, so that none is committed twice.

- **Tree:** 5ee6eedaf, which is `main` d146e32f5 with #1828 (e1f92745a), #1812
  (a01e2e45d) and #1827 (19e5b97f4, the change for #1695) merged in.
- **The tree is not what merges.** #1827 needs a fix and does not merge with the other
  two. Its code was in every series image, so a result here belongs to the three changes
  together. One further boot per board, on the exact commit to be merged, covers the
  combination without it; its captures are added here. #1827's own session tests are not
  in this folder.
- **In `main` since the series tree:** #1825 (ae8957ea9). The default Pi 5 and Jetson
  images of d146e32f5 and ae8957ea9, built in paths of equal length, have identical
  `.text` and `.data`; `.rodata` has the same size and differs in 453 and 455 bytes
  (build id, build paths, and small numbers in the form of Rust panic locations).
- **Plain main:** d146e32f5.
- **Image hashes:** `IMAGES.txt`.
- **Dates:** the runs on the Pi 5 boards were made on 2026-12-24 UTC, the ones on pi-5-1
  from 01:35 to 03:43.
- **Power supplies:** the owner swapped the supplies of the Pi 5 boards on 2026-12-24 at
  about 04:40 UTC, with the boards idle. Everything in `pi-5-1/` and `pi-5-2/` ran on the
  old ones, generic 5 V / 3 A USB-C chargers (15 W) on both boards. The plan of
  2026-12-22 was the official 27 W supply for both; the report of the swap does not say
  which supplies were fitted. Later runs are not compared with these figures, neither speed nor power.
- **jetson-nano-1:** 2026-12-24, 03:45 to 05:18 UTC.

## Files

`jetson-nano-1/`:

| Files | What | Belongs to |
|---|---|---|
| `F1` to `F10` `-boot.log` | ten cold power-on boots of the production image, console from the firmware to the prompt | both |
| `F10-bench.log`, `O1-bench.log` | `bench context`, `bench ipc` with `clocks fixed` | both |
| `F10-gpu.log`, `O1-gpu.log` | the GPU pipelines against the CPU, `slm outcheck`, one 256-token reply of Qwen2.5-1.5B | #1693 |
| `F10-user.log`, `F10-bulk.out`, `F10-end.log` | user-mode programs, 256 MB each way over `usb0` three times, the state after them | both |
| `O1-*` | one cold boot of plain main after the series | both |
| `T1.log` | test kernel with the tests of #1693 | #1693 |
| `T2.log` | test kernel with #1812's four EL0 tests, and two of #1827 | #1812 |
| `check-*.txt`, `F1-deploy.txt`, `nvpmodel-before.txt` | boot files and settings before and after, the first deploy | both |

| Files in `pi-5-1/` | What | Belongs to |
|---|---|---|
| `F1` to `F10` | ten cold boots of the production image | both |
| `O1` to `O3` | three cold boots of plain main: two before the ten, one at the end | both |
| `*-boot.log`, `*.chk` | console up to the prompt, and the check of it | both |
| `*-measure.log`, `*.out` | `bench context`, `bench ipc`, seven decodes, temperature (`measure.py`) | decodes: #1693; bench: both |
| `*-console-decode.log` | console during `measure.py` | #1693 |
| `F10-run-hello.log`, `F10-checks.log` | user-mode programs and the state after boot 10 | both |
| `T1-12*` | test kernel with the 15 tests of #1693 | #1693 |
| `T1b.log` | the same without `test_cpu_that_is_off_gets_no_tasks` | #1693 |
| `OT1-A*` | test kernel of plain main, the filter of `T1` | #1693 |
| `T2.log` | test kernel with #1812's four EL0 tests, and two of #1827 | #1812 |

`pi-5-2/` has one boot of `T1`, the same image as on pi-5-1.

LAN addresses are replaced by `<board>` and `<gateway>`, MAC addresses by `<mac>`.
`measure.py` is the script that was run, with its paths made relative to the repository.

## jetson-nano-1

- **Boots:** 10 of 10 reached the prompt from a cold power-on with 6 of 6 CPUs and no
  `[ERROR]` line; so did the boot of plain main.
- **GPU, boot 10 and plain main:** both pipelines agree with the CPU, `slm outcheck` is
  identical, and the 256-token reply is the same text.
- **Page tables:** `[EXEC] image 0x80000000-0x835b0000: 1778 mappings, 458 executable in
  the image, 0 outside`, 20 times. Each of the six CPUs was probed ten times, and code ran
  from the image only.
- **T1:** 14 tests pass 10 of 10. The filter's 15th name, `test_cpu_that_is_off_gets_no_tasks`,
  is not in the Jetson's test kernel, so the filter reports it as not found and the
  suite's summary counts one failure.
- **T2:** #1812's four EL0 tests pass 10 of 10.

| One boot per side, `clocks fixed` | Plain main | Series image |
|---|---|---|
| `bench context`, 6 runs, mean | 161.2 ns | 161.5 ns |
| `bench ipc same`, 10 runs, mean (range) | 692.2 ns (690 to 694) | 696.0 ns (695 to 697) |
| `bench ipc cross`, 10 runs, mean | 2088.0 ns | 2076.7 ns |
| Qwen2.5-1.5B on the GPU, one request: first token, decode | 46 ms, 62.665 tok/s | 46 ms, 62.674 tok/s |

`ipc same` is 3.8 ns slower without overlap of the runs. One boot per side does not show
whether that is the image or the boot; on pi-5-1, with three, it was 3.7 ns faster. Later
boots show that it is the image, and that the addresses of code and data explain it:
`../no-execute-1693/ipc-layout/`.

## Boots on pi-5-1

All ten boots of the series image and the three of plain main reached the prompt with
4 of 4 CPUs and no `[ERROR]` line.

## Decodes and slow firmware replies

Seven requests per boot, back to back: SmolLM2-135M Q4_K_M, one prompt, 256 tokens out,
greedy. All 91 replies have the same text, on both images.

A delay is a decode or first-token time at least 80 ms above the base, counted in units
of 100 ms. A line is `mailbox: slow reply to tag` on the console (#1732). The base,
3690 ms for the decode and 870 ms for the first token, was fixed from `O1` and `O2`
before `F1`. The series image is about 27 ms faster than that base, which could have
hidden a single delay below the 80 ms limit; counted against 3660 ms, the fastest
decode of the series image rounded, every number is the same.

"7th" is the time of the seventh decode over the fastest of its boot, whole delays taken
out (101.5 ms each).

| Boot | Fastest decode, ms | Fastest first token, ms | Delays | Lines | 7th, ms |
|---|---|---|---|---|---|
| O1 | 3687 | 868 | 6 | 6 | 3 |
| O2 | 3686 | 869 | 11 | 11 | 2 |
| F1 | 3661 | 863 | 11 | 11 | 35 |
| F2 | 3659 | 863 | 4 | 4 | 36 |
| F3 | 3661 | 863 | 4 | 4 | 25 |
| F4 | 3659 | 863 | 4 | 4 | 25 |
| F5 | 3661 | 863 | 4 | 4 | 28 |
| F6 | 3660 | 863 | 4 | 4 | 15 |
| F7 | 3660 | 863 | 6 | 6 | 26 |
| F8 | 3661 | 863 | 4 | 5 | 23 |
| F9 | 3660 | 863 | 4 | 4 | 31 |
| F10 | 3660 | 863 | 4 | 4 | 40 |
| O3 | 3687 | 869 | 6 | 6 | 5 |

- No boot has more delays than lines, so slow firmware replies account for every delay
  that was counted.
- The fastest decode is 3659 to 3661 ms on the series image and 3686 to 3687 ms on plain
  main, 0.7 % less. The cause was not examined, and this is not claimed as a gain.
- **The seventh decode of the series image is 15 to 40 ms slower than the fastest of its
  boot, on all ten boots; on plain main it is 2 to 5 ms.** Longer runs show the same step
  on plain main, once the board is warm: `../no-execute-1693/drift/` and #1837. Why it
  came by the seventh request on this image and not on plain main is not shown: F8 and O2
  ended at 46.0 and 46.6 C. The throttle word was 0x0 at every reading.

## `bench context 1 1000`, `bench ipc`, pi-5-1

Ten runs per boot; the mean of each boot and of the side, in ns. The boots were chosen
before the series.

| | O1, O2, O3 | Mean | F1, F5, F10 | Mean |
|---|---|---|---|---|
| `bench context` | 234.6, 233.7, 234.0 | 234.1 | 234.0, 234.2, 233.8 | 234.0 |
| `bench ipc same` | 936.0, 937.2, 938.2 | 937.1 | 933.0, 934.7, 932.4 | 933.4 |
| `bench ipc cross` | 2940.8, 2935.2, 2940.6 | 2938.9 | 2943.9, 2940.4, 2938.1 | 2940.8 |

## Test kernels, ten runs per test

| Image | Board | Result |
|---|---|---|
| T1, 15 tests | pi-5-1 | 14 tests pass 10 of 10; `test_cpu_that_is_off_gets_no_tasks` **fails** (3 failed, 7 ignored) |
| T1, plain main | pi-5-1 | that test fails the same way (3 failed, 7 ignored): #1832 |
| T1, 15 tests | pi-5-2 | all 15 pass 10 of 10 |
| T1b, 14 tests | pi-5-1 | all 14 pass 10 of 10 |
| T2, #1812's four EL0 tests | pi-5-1 | all 4 pass 10 of 10 |

- **#1832:** on pi-5-1 a CPU that was turned off does not come back. In each round that
  test runs before `test_ram_is_not_executable_on_any_cpu`, so in T1 the latter had fewer
  CPUs left: it probed CPU 0 ten times, CPU 1 twice, CPU 2 once and CPU 3 not at all. T1b
  was run for that reason. There, and in T1 on pi-5-2, each of the four CPUs was probed
  ten times, and code ran from the image only.
- **Page tables:** `[EXEC] image 0x80000-0x2e98000: 2057 mappings, 558 executable in the
  image, 0 outside` on pi-5-1 (2056 mappings on pi-5-2), 20 times per boot.
- The six TLB tests (`test_remap_*`, `test_sequential_remaps`, `test_rapid_remap_stress`,
  `test_public_remap_invalidates_tlb`) ran on a board for the first time. On plain main
  they are ignored on the Pi 5.
