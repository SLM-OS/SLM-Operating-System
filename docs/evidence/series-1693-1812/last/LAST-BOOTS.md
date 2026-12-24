# Last boots before #1828 and #1812 merge

Owner's decision of 2026-12-23. Nothing here has been run. Only on team-lead's go per board.

**Start conditions, all of them:** the decode drift is explained by a test; #1823 and #1824 are in `main`;
#1828 has that `main` merged in and is pushed; no other merge is planned until these two are in.

## Tree and images (team-lead's answers of 2026-12-23 worked in)

1. #1828: final `main` merged in, gates, push, CI. The ADR 0019 session then merges that head and the same `main` into
   #1812's branch and pushes. **That head is the combination: CI runs on #1812's PR, and the boots use exactly it.**
2. `last-tree.sh tree <origin/main> <#1828 head> <#1812 head before step 1>` makes an own trial merge. It stops on any
   conflict except the ledger table, where both rows are kept, and if code of #1695 is in the tree.
3. `last-tree.sh take <#1812 head>`: stops if the pushed head differs from the trial merge anywhere but in the ledger
   table, or lacks `main` or #1828's head. A difference in the table is printed and read.
4. Any line `DIFFERS from series3-o` in step 2: the GPU kernel sources moved; rebuild the `.sass` files first.
5. `last-tree.sh images`: per board plain main, production and test image, one after the other. Stops if main has moved,
   if the operator library is not 529,920 bytes, or if #1812's hook check fails. Hashes: `last/IMAGES.txt`.
6. `make test` (ARM64, TEST_TIMEOUT=600) on this tree.
7. After the boots: #1828 merges on its own CI, #1812 takes `main` in, `git diff <tested head> <new head>` must be
   empty, CI once more, merge.

If main moves before step 7 through anything but #1828, start again at step 1.

## Boots: three per board, same session, same supply

Plain main first (reference), then the production image, then the test image (a test kernel is another image, so
#1812's EL0 tests need a boot of their own). **The limits are computed from the main boot and written here before the
next boot.** The stored texts of #1811 stay the reference for the Jetson texts.

### jetson-nano-1 (`--session --no-reboot`, cold, at least 45 s off, `hold="session"`)

| Boot | Steps | Pass |
|---|---|---|
| J0, plain main | the same `boot.sh` run; then `last_eval.py limits <J0 dir>` | reaches the prompt, no new `[ERROR]`; the limits are written below |
| J1, production | prompt, `kernel status` | 6 of 6 CPUs, right sha, no `[ERROR]` line off the skill's list |
| | `docs/evidence/ttft-1744/program/tools/boot.sh <ip> <sha9> <out>` (in main with #1823): Qwen and Llama on the GPU, clocks fixed, 64/66, 512 and 2048 tokens in, 256 out, three times each, and the sweep | `last_eval.py check <J0 dir> <J1 dir> docs/evidence/ttft-1744/kernels` prints `FAILED: 0` |
| | Llama loaded: `slm outcheck 0`, `slm gpu opcheck 0`; the same with Qwen | `PASS (identical)`; `0 failed`, both models |
| | `ev/1695/jb.py`: `bench context`, `bench ipc`, in J0 too | recorded; `ipc same` was 692 against 696 ns in the series, one boot per side |
| | `run hello`; then `shutdown` | exit code 0 |
| J2, test kernel | the four EL0 tests, ten runs each, `timeout=600` | `runs=10 passed=10 failed=0 ignored=0` four times |

Limits: first token at most J0's median + 1 % (at least + 1 ms), decode at least J0's median - 0.5 %.
Written here before J1: ___

- Texts: byte for byte the stored ones of #1811, in J0 and J1. If J0 already differs, main has changed them: stop, report.
- A miss is reported as a miss, not measured again until it fits.

### pi-5-1, or the Pi 5 on which the drift was explained (rules of DRIFT.md: custody, the owner's files, 60 s off, 2 threads)

| Boot | Steps | Pass |
|---|---|---|
| P0, plain main | prompt, `thermal` 0x0; `board4.py upload`, `board4.py measure`; `thermal` 0x0 | no new `[ERROR]`; the figures are written below |
| P1, production | prompt, `kernel status` | 4 of 4 CPUs, no `[ERROR]` line off the skill's list |
| | `board4.py upload`, `board4.py measure`: seven requests, SmolLM2-135M, 256 tokens out | text equal to the 91 replies of the series |
| | | fastest decode at most plain main + 0.5 %, fastest first token at most plain main + 1 %. Main's figures (P0): ___ and ___ ms, written here before P1 |
| | | no more delays than `slow reply` lines |
| | | the 7th request as the explanation of the drift predicts; the figure is written here before the boot: ___ |
| | `run hello`; then `shutdown` | exit code 0 |
| P2, test kernel | the four EL0 tests, ten runs each | as J2 |

Nothing measured before the supply swap (2026-12-24, about 04:40 UTC) is used as a limit. The throttle word must be 0x0
at the start and the end of each boot.

## Afterwards

- **Any failure, wrong text, new `[ERROR]` line or delay without an explanation:** no merge, report, and the full
  series again. No boot is repeated to get a better result. An upload that breaks off may be repeated once.
- **All passed:** captures into `docs/evidence/series-1693-1812/last/`, the PR text's `@@EXTRA@@` filled in. That commit
  changes only files under `docs/`, so the images stay valid.
- Boards back as found, `record_change` for each change, release with statement and fingerprint.

## Added 2026-12-24 after the drift run: heat on the Pi 5

The decode is 1.0 % slower once the chip has reached 46 to 48 C under load, on every image, until it has cooled to about
40 C (DRIFT.md, H1 and H3). The limit here is 0.5 %. So on a Pi 5: write the temperature before each request, compare
only requests before the step with requests before it (requests 1 to 4 after a boot from 60 s off, or after an idle that
brings the chip below 39 C), and give the requests after the step apart.

## Final version for main 429a2dac3 (2026-12-24, before any boot). Replaces what differs above

- **Commits:** main 429a2dac3; #1828 e01754bb2 (that main merged in); #1812 before it took them a01e2e45d. The boots use
  the pushed head of #1812 that `last-tree.sh take` accepts: ___
- **#1823 and #1824 change the first token and the prompt path.** Every limit comes from the plain-main boot of the same day
  on the same board, J0 or P0. No figure of the series is a limit.
- **Owner's conditions, on both boards:** production image of exactly that head; texts equal the reference; decode within
  the limits; no new `[ERROR]` line; the four EL0 preemption tests. Jetson also `slm outcheck` and `slm gpu opcheck` on Qwen and Llama.
- **pi-5-1:** `pi_last.py` and `pi_last_eval.py` replace `board4.py measure`. Temperature before every request; limits
  compare requests 1 to 4 only, each boot from at least 60 s at 0 W. Slow-reply lines (#1732) are taken off request by request.
  - Requests 1 to 4 lie within 10 ms of each other; decode at most P0 + 0.5 %, first token at most P0 + 1 %.
  - Requests 5 to 7 may show the warm step of #1837, which began at request 5 to 9 and was 28 to 40 ms: up to 45 ms is that
    step, more is an unexplained delay.
  - Prelude (30 benches), prompt and pauses are the same in P0 and P1.
- **`ipc same` on the Jetson:** expected 4 to 5 ns above main (addresses, `ipc-layout/`). More than 1 % above J0 is reported.
- **Order:** jetson-nano-1 J0, J1, J2; pi-5-1 P0, P1, P2. Claims are read again before each claim.
- **Results go into the PR texts only.** No commit after the boots: the tested tree is the merged tree. This replaces the
  "Afterwards" item about a captures commit.
- **If main moves** by anything but #1828 before #1812 merges: report, nothing more is booted.

### Jetson limits, from J0 (main 429a2dac3, 2026-12-24 10:47 UTC), written before J1

qwen p1: main 36 ms, 62.794 tok/s -> at most 37 ms, at least 62.48 tok/s
qwen L512: main 231 ms, 62.03 tok/s -> at most 234 ms, at least 61.72 tok/s
qwen L2048: main 975 ms, 59.121 tok/s -> at most 985 ms, at least 58.83 tok/s
llama p1: main 44 ms, 80.358 tok/s -> at most 45 ms, at least 79.96 tok/s
llama L512: main 171 ms, 79.51 tok/s -> at most 173 ms, at least 79.11 tok/s
llama L2048: main 721 ms, 76.508 tok/s -> at most 729 ms, at least 76.13 tok/s
ipc same: 693.0 ns; more than 699.9 is reported

## Jetson result (2026-12-24 10:47-11:17 UTC): J0, J1, J2 pass. Pi 5 not booted
main moved to a299f0c23 (#1839: Pi 5 default 2 -> 3 decode threads) before P0. Jetson production and test images of
7cc29c6e5 and of 7cc29c6e5 + a299f0c23: .text, .text.user, .data identical; .rodata same size, 246 and 258 bytes differ (cmp/).

The test images are built with WEIGHT_PAGER=ON, the default of test kernels since #1825.

## Final version for main a299f0c23 (2026-12-24, before any boot on it). Replaces what differs above

- **Commits:** main a299f0c23 (#1839 on top of 429a2dac3); #1828 with it merged in; #1812 before it took them 7cc29c6e5.
  The boots use the pushed head of #1812 that `last-tree.sh take` accepts: ___
- **pi-5-1 runs at 3 threads, the default that ships.** `pi_last.py` gives no `--threads`. P0, P1 and P2 are new images.
  **Figures at 2 threads are not compared with these**, neither those of the series nor those of the drift run. All limits
  come from P0 of the same day, same board, same supply.
- **Same thermal state (#1837), figures for 3 threads.** #1839's run on this board (`cpu-par-1170/pi-5-1-27w`,
  `tables-by-state.txt`): 2951.4 ms before the warm step, 2985.8 ms after it (+34.5 ms). Single requests before the step lay up to
  12 ms above the usual figure, after the step up to 11 ms above theirs. So, delays with a slow-reply line taken off:
  - the step is where every later request is more than 17 ms (half the step) above the boot's fastest;
  - at least 2 requests must come before it, all within 17 ms of the fastest;
  - requests after it are at most 52 ms above the fastest (34.5 plus scatter; the largest in that run was 49). More is an unexplained delay;
  - P1 is compared with P0 on the requests before the step only: fastest decode at most P0 + 0.5 %, fastest first token at most P0 + 1 %.
  This replaces "requests 1 to 4 within 10 ms" and "up to 45 ms", which were set at 2 threads.
- Temperature and throttle word before every request and at the end; the word must be 0x0 every time.
- `run hello` is new with #1828: P0 answers that it does not know the program. P1 must give exit code 0.
- **Jetson:** the owner decides whether J0-J2 of 2026-12-24 count. Until then plan J0, J1, J2 again after the Pi 5, on images
  of the new head. Code and data of the new images are compared with the booted ones first (`last/cmp/`).
- **Order:** pi-5-1 P0, P1, P2, then jetson-nano-1 J0, J1, J2 if asked for.

### pi-5-1: the step may come within the first requests (2026-12-24, before any boot)

The #1170 session's heat run (#1837: one boot, 604 s at 4 threads) had one step of +1.4 % at 31 s, between 48.2 and 49.3 C, then a level
decode up to 68.0 C, throttle word 0x0. There is no second step, so a boot has two states, and either can be compared. This replaces
"P1 is compared with P0 on the requests before the step only" and "at least 2 requests must come before it":

- 16 requests per boot instead of 7, back to back, in P0 and P1 alike.
- **Before the step:** compared if both boots have at least 2 such requests.
- **Well after it:** from the third request after the step on; compared if both boots have at least 4 such requests.
- Every state that both boots have is compared, and each must keep the limits (decode + 0.5 %, first token + 1 %, fastest of the
  state). If they have none in common, the run decides nothing and is reported so. A request before the step is never compared with one after it.

**The card's files to go back to:** the #1170 session's originals: kernel_2712.img 69e8db94, slmstore/files.lfs 15527759,
config.txt 97646aac (its message). Every file is hashed before the first change; that list, in full length, is the one to restore to.

**Fewer than two requests before the step (settled 2026-12-24, before any boot):**

- **Start condition, same for P0 and P1:** at least 60 s at 0 W, the same light bench prelude, then the first request only once `thermal`
  reads below 42 C. If it doesn't, the board idles, read every 10 s, for at most 5 minutes; the time waited is recorded. Still not
  below 42 C: the requests run all the same and the report says so.
- **If a boot still has fewer than two requests before the step,** in P0 or in P1, "before" is not compared for either image. The
  comparison is then the requests well after the step (third after it onwards, at least 4) in both images, same limits.
- **If one boot has no step in 16 requests and the other fewer than two before it,** they have no state in common: undecided, reported to
  team-lead, no pass.
- **No boot is dropped, repeated or left out of the report because of its figures.** A boot is void only for a reason fixed beforehand:
  off time not shown to be 0 W for 60 s, or an upload or console capture that broke off.

### pi-5-1, run log
- 11:55 UTC P0, first try: **void.** The console capture ran before the requests instead of beside them (570 s, 0 lines), so nothing of the
  console was recorded during the run. The rule above ("a console capture that broke off") applies. Its figures are kept and
  reported (`last/run/P/void-P0/`): requests 1-8 2874-2876 ms, then the step, 10-16 2911 ms; no limit is taken from them. P0 is run again.
- 12:10-12:22 UTC **P0** (plain main a299f0c23, image d35fbb5b): passes; 16 texts equal the stored one, throttle word 0x0 throughout.
  **Limits, written before P1** (slow-reply lines taken off):
  - before the step (8 requests, 37.2 to 46.6 C): decode 2874 ms -> at most 2888.4; first token 703 ms -> at most 710.0
  - well after it (6 requests, 48.8 to 51.5 C): decode 2910 ms -> at most 2924.5; first token 712 ms -> at most 719.1
  - bench context 1 1000 mean 234.2;bench ipc same 1000 mean 939.5;bench ipc cross 1000 mean 2936.0; recorded, no limit
- 12:25-12:29 UTC **P1** (production f26311a6e, image 4937e9b3): passes. Before the step decode 2876 ms, first token 700 ms (7 requests);
  after it 2911 and 709 ms (7 requests). 16 texts equal, throttle word 0x0 throughout, `run hello` exit code 0, no [ERROR] line.
- 12:31 UTC **P2** (test kernel f26311a6e, image 0d25f7fa, WEIGHT_PAGER=ON): the four EL0 tests 10 of 10 each, none ignored, no [ERROR] line,
  witness checks 0 violations. Its throttle word was not read in full (the console capture stopped after "0").
- Card restored (412 entries as before, hashes equal), board off and released 12:33 UTC.
- Jetson images of f26311a6e against the booted ones of 7cc29c6e5: .text.user and .data identical; .text differs in 4 bytes of one
  address pair in a self-check that loads the string "e", which the linker placed elsewhere in .rodata; .rodata same size, 92 and 96 bytes differ.

## jetson-nano-1 again, on f26311a6e (owner's decision of 2026-12-24; written before J0)

The three boots of 10:47-11:17 UTC do not count for this version. J0 = plain main a299f0c23 (0e79333b), J1 = production f26311a6e
(d7f78dca), J2 = test kernel f26311a6e (7c4de2da). All checks as before, all limits new from this J0. None of the earlier figures is a limit.

**Added in J0 and J1: Llama-3.2-1B on the CPU path at 1, 2, 4 and 6 threads** (`jcpu.py`), because the threaded forward pass
runs on the scheduler that #1812 changes and the Jetson default is one thread.

- `slm launch 0 --gpu cpu --threads K`; the banner must say `backend=CPU(--gpu cpu) threads=K`.
- Why these counts: a step can use all 6 CPUs (the caller and one pinned worker on each secondary CPU). 1 is the reference, 2 and 4 leave
  CPUs free, and at 6 every CPU has a lane and shares it with the shell, the network and the ticks, so scheduling matters most there.
- Per count one request that is not timed, then three (p1, 66 tokens in, 64 out), clocks fixed, temperature before each.
- **Proof that the workers ran:** `slm threads` after the three requests, counters reset before them. At K > 1: threaded steps > 0 and
  chunks > 0 on at least K-1 CPUs besides the caller; nothing redone, no failed worker, no lost CPU, pool never found taken. At 1: none.
- **Text:** every reply at every count equals the first timed reply at 1 thread in J0.
- **Limits, per count, from J0:** first token at most median + the largest of 1 ms, 1 % and J0's own spread (max - min); decode at least
  median - the larger of 0.5 % and J0's own spread. Medians of three are compared.
- **All 6 CPUs alive** before and after: `cpu` shows 6 online and ticks that go on for each in 2 s; `bench smp` completes on 5 of 5 secondaries.
- Console recorded during the whole part; no [ERROR] line off the list.

**Extra observation, J1 only:** one more prompt at 4 and one at 6 threads while a second telnet session issues `run hello` again and again.
Text equal, every program exits with code 0. The speed is written down, without a limit.
What it can show: user tasks are created, run and end on CPUs that the workers use. What it can't: `hello` prints one line and exits, so a tick
hits it in user mode hardly ever, and #1812's hook acts only then. No program in the production image loops in user mode; the hook under load is J2's part.

### Limits for J1 from J0 (main a299f0c23, 2026-12-24 12:36-12:45 UTC), written before J1

qwen p1: main 36 ms, 62.791 tok/s -> at most 37 ms, at least 62.48 tok/s
qwen L512: main 231 ms, 62.027 tok/s -> at most 234 ms, at least 61.72 tok/s
qwen L2048: main 974 ms, 59.124 tok/s -> at most 984 ms, at least 58.83 tok/s
llama p1: main 44 ms, 80.346 tok/s -> at most 45 ms, at least 79.94 tok/s
llama L512: main 171 ms, 79.502 tok/s -> at most 173 ms, at least 79.10 tok/s
llama L2048: main 721 ms, 76.516 tok/s -> at most 729 ms, at least 76.13 tok/s
ipc same: 694.5 ns; more than 1 % above (701.4) is reported

CPU path, Llama:
main, 1 threads: first token 16984 ms, decode 3.856 tok/s -> at most 17154 ms, at least 3.837 tok/s
main, 2 threads: first token 9499 ms, decode 6.899 tok/s -> at most 9594 ms, at least 6.865 tok/s
main, 4 threads: first token 5461 ms, decode 12.013 tok/s -> at most 5516 ms, at least 11.953 tok/s
main, 6 threads: first token 3697 ms, decode 17.693 tok/s -> at most 3734 ms, at least 17.605 tok/s
All J0 checks of the CPU part pass (run/J0-cpu-limits.txt).

### Result (jetson-nano-1, 12:35-13:16 UTC): J0, J1, J2 pass
- J1 GPU part: all within the limits, `FAILED: 0` (run/J1-eval.txt); outcheck identical and opcheck 0 failed on both models in J0 and J1.
- J1 CPU part: `FAILED: 0` (run/J1-cpu-eval.txt), at 1, 2, 4, 6 threads 16983/9497/5455/3693 ms and 3.857/6.900/12.025/17.710 tok/s.
- Beside `run hello`: 41 programs at 4 threads, 25 at 6, all exit code 0, texts equal; 5533 ms, 11.753 tok/s and 3739 ms, 17.345 tok/s.
- J2: the four EL0 tests 10 of 10 each, witness checks 0 violations.
- ipc same 694.5 -> 697.9 ns, ipc cross 2095.3 -> 2078.7, context 162.0 -> 161.2. Board restored and released.
