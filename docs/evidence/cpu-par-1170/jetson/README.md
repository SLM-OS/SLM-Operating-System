# The forward pass on several CPUs: Jetson check

jetson-nano-2 (Orin Nano Super, six Cortex-A78AE, nvpmodel 25W), 2026-12-22.
Three cold boots, each at least 45 s after power-off, through the one-shot
session slot. **One boot per image: these are check figures, not a benchmark.**
They do not set a default. The Jetson default stays one thread.

| Image | Commit | sha256 | Files |
|---|---|---|---|
| `main` | c62cbab3 | `f279dbcd2d42b105...` | `boot-main.txt`, `main-prompts.txt`, `main-summary.txt` |
| branch | dddced48 | `39d5bc92162d36cd...` | `boot-branch.txt`, `branch-prompts.txt`, `branch-rest-prompts.txt`, their summaries, `branch-console-during-prompts.txt` |
| test kernel of the branch | dddced48 | `8a4327eab12c96b7...` | `boot-test.txt`, `ktest-*.txt` |

## Speed and text

Qwen2.5-1.5B-Instruct Q4_K_M from `/boot/models`, prompt
`scripts/bench/prompts/p1.txt`, 64 tokens, greedy, `--ctx 4096`. Per setting one
request is thrown away and three are timed; the table has their means. The three
decode rates of a CPU setting differ by at most 0.002 tok/s.

| Image, threads | Decode, tok/s | Against one thread of the branch | Time to first token, ms |
|---|---|---|---|
| `main` | 3.358 | | 18953 |
| branch, default (1) | 3.348 | 1 | 19013 |
| branch, 2 | 5.930 | 1.77 | 10745 |
| branch, 4 | 10.057 | 3.00 | 6344 |
| branch, 4, `slm threads wait wfe` | 10.056 | 3.00 | 6345 |
| branch, 6 | 14.808 | 4.42 | 4301 |
| `main`, GPU program | 53.840 | | 77 |
| branch, GPU program | 53.839 | | 77 |

- **Text:** the same in every CPU request, at every thread count, on both images.
  The GPU text is the same on both images. `slm outcheck` passes on both.
- **Default against `main`:** 0.3 % slower in this one boot. That is no
  evidence for or against a difference.
- **More threads than CPUs:** `--threads 64` prints `threads=64(6 CPUs
  available)`; no prompt was run with it. With 6, all six CPUs take part.
- **Spin against WFE:** no difference in speed. The power was not measured.
- **Stop and kill with 4 threads,** in prefill and in decode: the next prompt
  gives the right text each time. The kill in prefill was done twice (see
  below). No loop was redone.
- **Clocks and heat:** all six CPUs were set to 1728 MHz in every reading of
  `cpu`, one of them during a request of each setting. That is the requested
  clock, not a measured one. The highest temperature read was 55.5 °C, in a GPU
  run, and 54.8 °C in the CPU runs.

## Pool tests on six real cores

QEMU does not show the weak memory ordering of real cores, so the pool tests
ran here too: each test 10 times, from the shell with `ktest`.

| Wait mode | Tests | Runs | Passed |
|---|---|---|---|
| spin (`ktest-spin-1.txt`, `ktest-spin-2.txt`) | 32 | 320 | 320 |
| WFE (`ktest-wfe-1.txt`, `ktest-wfe-2.txt`) | 31 | 310 | 310 |

The two tests that kill workers at random killed 5996 of them in these 40 runs.
The test left out in WFE mode, `test_logits_same_bits_for_any_threads`, runs
both modes by itself. A pass does not prove that the ordering is right: it shows
that these runs did not hit an error.

## What went wrong in the run itself

- **The test kernel ran no test at boot.** Its build-time filter named 32 tests
  and the limit is 16, so the boot reported `unparseable test filter` and one
  failure. The tests were then run with `ktest` in two groups on that boot.
- **The first branch script was stopped** after the kill in prefill. A killed
  telnet shell leaves its TCP connection open, and the script would have waited
  300 s for it (noted on #1695). The rest ran on the same boot with a shorter
  limit (`branch-rest-*`), starting with the prompt after that kill.

## Console

No `[ERROR]` line in any file here. The boots of `main` and of the branch print
the same warnings. The serial console was recorded during both boots, but during
the prompts only on the branch, with gaps of up to about two minutes between
the captures.

## Not covered

Repeated boots, power, long runs, other models, and the 10-boot series.

## The board and the files

`check-before.txt` and `check-after.txt` are the same: the installed images, the
boot order and the power mode are as found. `jetson_par.py` is the prompt
script; `texts.json` has the texts of `main`.

In the console files, network addresses are replaced by `<ip>`, `<mac>` or
`<board>`, and the boot files start at the SLM-OS banner. The first line of
each `ktest` file is the echo of the long command, garbled by the serial
console; the `[FILTER]` line below it shows that the kernel received the names
correctly.
