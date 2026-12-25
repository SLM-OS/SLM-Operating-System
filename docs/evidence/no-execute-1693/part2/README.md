# Board series of part 2: code read-only, constants and data not executable (PR #1843)

2026-12-24 (UTC), 15 cold boots per board: `main` a595a9832 (image O) and the pull
request's head 483afc296 (N, S, T1, T2). `SERIES-PART2.md` is the plan and the log, as they
were during the runs; the limits for N1 were written before N1 booted. Image hashes:
`IMAGES.txt`; image S (`NET_SSHD=ON`): jetson-nano-1 `ad3a6a2adac93469`, pi-5-1
`01a99037216654b0`.

## Result

| Board | Passed | Failed |
|---|---|---|
| jetson-nano-1 | 15 of 15 | none |
| pi-5-1 | 14 of 15 | **O2, `main`'s image** |

**O2 on pi-5-1 is a failed boot.** During W its console printed one `[ERROR]` line that is
not on the known list:

`macb.c:1206: TX timed out after 100 ms (slot 12, TSR=0x00000021)`

- It is a transmit timeout of the Ethernet driver, filed as #1846, cause not known. The
  image is plain `main`, and `macb.c` is the same file in the pull request.
- The steps of W themselves all passed, which is why `pi-5-1/O2-w.out` ends with
  `FAILED: 0`. The boot fails by the rule for `[ERROR]` lines.
- The series stopped there. The owner decided on the same day that the 11 boots passed
  before it count and that S, T1 and T2 may run. The line did not come back in them.
- `shutdown` had been sent before the line was read. In S, T1 and T2 the whole console was
  read before it.

| Boot | What ran | jetson-nano-1 | pi-5-1 |
|---|---|---|---|
| C | one careful first boot, not one of the 15 | passed | not planned |
| O1 | `main`: bench, decode, user programs | passed | passed |
| N1 | the same on the head, plus `poke` | passed, all limits met | passed, all limits met |
| N2 to N9 | prompt, `kernel status`, CPUs, canaries | 8 of 8 | 8 of 8 |
| N10 | bench, user programs, W, `poke`; on the Jetson GPU hangs | passed | passed |
| O2 | `main`: bench, W; on the Jetson GPU hangs | passed | **failed, #1846** |
| S | SSH | passed | passed |
| T1 | 16 tests, 10 times each | 10 of 10 each | 10 of 10 each |
| T2 | 5 tests, 10 times each | 10 of 10 each | 10 of 10 each |

- **T1** checks on every CPU that code runs in the code only and that a write to code or to
  a constant faults. All CPUs did so in 10 complete rounds per board.
- **`poke`** at the console of N1 and N10 refused all 10 addresses in code and constants,
  and `peek` read the old value afterwards.
- **W** is everything the plan found that writes at run time: two telnet sessions, file
  store, Lua, scheduling and eviction policies, user programs, error paths, an ONNX model,
  language models loaded twice, and on the Jetson clocks, fan and camera. No permission
  fault. It can't show a write on a path that none of these steps takes.
- **GPU hang**, jetson-nano-1, N10 and O2: 4 injected hangs, 4 recoveries, the prompts
  finished on the CPU with the CPU's text.

## Figures

Fastest or median as `SERIES-PART2.md` defines it; O1 is `main`, N1 the head.

| Decode | O1 | N1 | Limit |
|---|---|---|---|
| pi-5-1, SmolLM2-135M, 3 threads: 256 tokens | 2875 ms | 2872 ms | 2889.4 ms |
| the same: first token | 700 ms | 699 ms | 707.0 ms |
| jetson-nano-1 GPU, Qwen2.5-1.5B, long prompt: first token, tok/s | 974 ms, 59.105 | 974 ms, 59.121 | 984 ms, 58.81 |
| jetson-nano-1 GPU, Llama-3.2-1B, long prompt | 721 ms, 76.497 | 721 ms, 76.518 | 729 ms, 76.11 |
| jetson-nano-1 CPU, Llama-3.2-1B, 6 threads | 3693 ms, 17.713 | 3683 ms, 17.755 | 3730 ms, 17.624 |

All texts equal the stored ones. The other lengths and thread counts are in the `*-eval.txt` files.

| Bench, ns, mean of 10 runs | O1 | O2 | N1 | N10 | Difference of the means |
|---|---|---|---|---|---|
| jetson-nano-1 `bench context` | 161.7 | 161.8 | 161.9 | 161.2 | -0.2 (-0.1 %) |
| `ipc same` | 697.0 | 697.4 | 693.9 | 693.1 | -3.7 (-0.5 %) |
| `ipc cross` | 2090.4 | 2123.0 | 2058.7 | 2069.9 | -42.4 (-2.0 %) |
| pi-5-1 `bench context` | 233.7 | 233.5 | 236.1 | 234.9 | **+1.9 (+0.8 %)** |
| `ipc same` | 932.2 | 935.4 | 936.1 | 933.0 | +0.8 (+0.1 %) |
| `ipc cross` | 2934.6 | 2936.2 | 2931.7 | 2935.9 | -1.6 (-0.1 %) |

O2's bench on pi-5-1 ran before W, so before the timeout.

## `bench context` on pi-5-1, and the relink test

The +0.8 % is within the plan's 1 % limit, but the boots do not overlap, which the plan calls
a finding. `relink/` tests whether the addresses of code and data cause it. The finished
objects of both images were linked again, without compiling, at the other image's addresses.
12 cold boots outside the series, three per image:

| Image | `bench context`, ns | Mean |
|---|---|---|
| O, `main` | 233.8, 234.0, 233.6 | 233.8 |
| N, the head | 235.7, 235.1, 235.1 | 235.3 |
| M1, `main`'s objects at N's addresses | 233.9, 235.5, 233.5 | 234.3 |
| P1, N's production objects at `main`'s addresses | 233.5, 233.3, 235.0 | 233.9 |

- The difference is there again: +1.5 ns, every N boot above every O boot.
- **The test did not decide.** By the rule written before the first boot, an image with
  boots on both sides of the midpoint (234.55 ns) means that the spread is too large, and M1
  and P1 both have them.
- Neither the code nor the addresses alone gives a fixed level, and something also differs
  from boot to boot. **The cause is not shown.**
- P1 is not an exact swap: see "What is not swapped" in `SERIES-PART2.md`.
- The console beside the bench of relink boot 1 was not captured; its boot console was. No
  `[ERROR]` line in any other capture.

## Not covered

- **No user program was switched by the tick while a multi-threaded prompt ran** (the open
  point of #1812). It still holds: T2 runs those tests without a prompt, and in W the
  programs and prompts run one after the other.
- **No `usb0` on jetson-nano-1:** no USB network adapter is connected, so its network part
  ran over the RJ45 only.
- **No login by key:** the image accepts passwords only (`docs/ssh.md`). Checked instead: a
  client with nothing but a key is refused, and one that prefers a key gets in by password.
- No test of a dropped SSH connection (#1695), of a kexec from Linux, or on a real x86-64 CPU.
- `test_cpu_that_is_off_gets_no_tasks` was left out: it fails on `main` on pi-5-1 too (#1832).
- pi-5-1 loads its model by upload, not from a file: the 32 MB store can't hold it.

## Mistakes of the scripts and the operator

No limit was changed. These check patterns were corrected during the series:

| Script | What was wrong |
|---|---|
| `jcpu_eval.py`, `tjudge.py`, `wcon.py`, `rlc.sh` | matched the capture tool's own first line, which quotes the stop pattern (`PANIC`, `FAULT`); that line is skipped now |
| `care.py` | its fault pattern matched `DEFAULT` in `ifconfig`; whole words now |
| `wcon.py` | matched the tag `[GA10B-INST-FAULT]` of the GPU's state dump, which every injected hang prints; the tag is left out |
| the check after the GPU hangs | said ok for a capture in which nothing had run; it asks for every result now. The empty files are kept as `*-not-run*` |
| `w.py` | looked in telnet for camera output that goes to the console only, and took the built-in `mnist` for the uploaded one. Found in a rehearsal on N9 (`rehearsal-N9/`), which does not count as W |

Also:
- jetson-nano-1 O1: a time limit of the host script cut off Qwen's `opcheck`; repeated in full.
- jetson-nano-1 S: the first SSH run failed in six lines because of the script (`S-ssh-first-try*`); repeated in the same boot.
- jetson-nano-1 T1: the capture stopped in round 1, so the two `[EXEC]` tests ran 10 more rounds in the same boot (`T1-ktest.txt`).
- pi-5-1 N10: the console check was first given the wrong number of user programs; run again on the same capture.
- pi-5-1 T1: two captures ran at once. The short one holds the whole boot and run (`T1-boot.txt`); the long one is empty (`T1-tail.txt`).

## Files

| Path | What |
|---|---|
| `jetson-nano-1/`, `pi-5-1/` | per boot: console (`-boot`), bench and decode (`-run`, `-bench`, `-cpu`), W (`-w`), SSH (`S-ssh`), limits and evaluations. `check-*` and `deploy-*`: boot files of the Jetson before each boot |
| `relink/` | the scripts and linker scripts of the relink test; `runs/table.txt` has one line per boot |
| `tools/` | the scripts that ran and judged the boots |

`last_eval.py` and `pi_last_eval.py` are in `../../series-1693-1812/last/tools/`. LAN addresses
are replaced by `<board>`, `<gateway>` and `<host>`, MAC addresses by `<mac>`, paths by `<tree>`
and `<scratch>`, so most scripts need their paths set before they run again. Left out: the SSH
client's debug logs and `known_hosts`, and the binary files read back in W.
