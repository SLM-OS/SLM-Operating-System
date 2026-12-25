# Last boots before #1828 and #1812 merged

Three boots per board on 2026-12-24 (UTC), on the commit that was going to merge: plain
`main`, then the production image, then the test image. They cover what the series in `..`
could not, because its tree also held the change of #1827.

- **Plain main:** a299f0c23.
- **Tested commit:** f26311a6e, the head of #1812 with `main` a299f0c23 and #1828
  (2393f717e) merged in. Its tree is de519bac1948.
- **Plan, limits and log:** `LAST-BOOTS.md`, as it was during the runs. It was written in
  steps; a later section replaces what it names in the earlier ones. The limits for a
  production boot were written after the boot of plain main and before the production boot.
- **Image hashes:** `IMAGES.txt`. The binaries are not kept here.

## Results

| pi-5-1, 3 threads, 12:10 to 12:33 | P0, plain main | P1, production | Limit |
|---|---|---|---|
| Decode of 256 tokens, before the warm step (#1837) | 2874 ms | 2876 ms | 2888.4 ms |
| First token, before it | 703 ms | 700 ms | 710.0 ms |
| Decode, after it | 2910 ms | 2911 ms | 2924.5 ms |
| First token, after it | 712 ms | 709 ms | 719.1 ms |

The figures are the fastest of each state, with the delays that the console reports as
slow replies (#1732) taken off. All 32 texts equal the reply of the series.

| jetson-nano-1, Llama-3.2-1B on the CPU, 12:35 to 13:16 | J0, plain main | J1, production |
|---|---|---|
| 1 thread: first token, decode | 16984 ms, 3.856 tok/s | 16983 ms, 3.857 tok/s |
| 2 threads | 9499 ms, 6.899 tok/s | 9497 ms, 6.900 tok/s |
| 4 threads | 5461 ms, 12.013 tok/s | 5455 ms, 12.025 tok/s |
| 6 threads | 3697 ms, 17.693 tok/s | 3693 ms, 17.710 tok/s |

- **GPU, J0 and J1:** Qwen2.5-1.5B and Llama-3.2-1B at three prompt lengths are within the
  limits and the texts equal the stored ones; `slm outcheck` is identical and
  `slm gpu opcheck` has 0 failures on both models (`J1-eval.txt`, `J0/`, `J1/`).
- **Beside user programs, J1:** 66 runs of `hello` during a prompt at 4 and one at 6
  threads ended with code 0, and both texts are equal. The speed has no limit there.
- **Test kernel, P2 and J2:** #1812's four EL0 tests pass 10 of 10 on each board.
- **`[ERROR]` lines:** none in a boot of either board.

Not shown: the throttle word of P2 was not read in full, because the capture stopped after
its first character. In P0 and P1 it was 0x0 at every reading.

## Files

| Path | What |
|---|---|
| `pi-5-1/P0*`, `P1*` | console to the prompt (`-boot.log`) and its check (`.chk`), the run (`-run.log`, `.out`), its 16 texts, the console beside it (`-console.log`) |
| `pi-5-1/P1-eval.txt` | output of `pi_last_eval.py check` |
| `pi-5-1/P2-boot.log` | the test kernel |
| `pi-5-1/card-*.txt` | the files on the card before and after; size and time, sorted by name |
| `pi-5-1/void-P0/` | **void, not counted:** the first P0. The console capture ran before the requests, not beside them, so P0 was run again. No limit comes from it |
| `jetson-nano-1/J0*`, `J1*` | console, bench (`-bench.log`), GPU part (`J0/`, `J1/`), CPU part (`-cpu/`, `-cpu.out`, `-cpu-console.txt`), limits and evaluations |
| `jetson-nano-1/J2-boot.txt` | the test kernel |
| `jetson-nano-1/check-*`, `deploy-*` | boot files and settings before each boot and at the end, the deploys |
| `not-counted-7cc29c6e5/` | **not counted:** J0 to J2 of 10:47 to 11:17 on 429a2dac3 and 7cc29c6e5. They passed, but `main` then moved to a299f0c23, and the three boots were run again on f26311a6e. No limit comes from them |
| `tools/` | the scripts that measured (`pi_last.py`, `jcpu.py`, `jb.py`) and evaluated (`*_eval.py`) |

`J0/`, `J1/` start with the output of `../../ttft-1744/program/tools/boot.sh`.

The evaluations can be repeated from this folder; each prints the stored file again:

```bash
python3 tools/pi_last_eval.py check pi-5-1/P0-run.log pi-5-1/P0-console.log pi-5-1/P1-run.log pi-5-1/P1-console.log
python3 tools/last_eval.py check jetson-nano-1/J0 jetson-nano-1/J1 ../../ttft-1744/kernels
python3 tools/jcpu_eval.py check jetson-nano-1/J0-cpu jetson-nano-1/J1-cpu jetson-nano-1/J1-cpu-console.txt
```

LAN addresses are replaced by `<board>`, MAC addresses by `<mac>`, and the path of the
source tree by `<tree>`. The scripts are those that were run, with their paths made
relative to the repository. `LAST-BOOTS.md` also names helper scripts for building and
deploying that are not kept here.
