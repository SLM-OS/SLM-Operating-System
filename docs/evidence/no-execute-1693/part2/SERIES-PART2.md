# Board series of #1843 (#1693 part 2)

Written 2026-12-24, before any image or boot. Only on team-lead's go per board. `LAST-BOOTS.md` = the plan of the last
boots; its rules hold where this file names them.

## Start conditions

- GO of 2026-12-24 for C, and the series follows without another go if C passes. c1693b: PASS on e94d6d884.
- Settled by team-lead: `main` a595a9832 (#1841) is the base; #1842 merges after the series. Head 483afc296, pushed, CI 138 of 138.
- The gates have passed again on that head: `make test` ARM64 and x86-64, `check-braces`, CI. The review by c1693b has passed.
- team-lead freezes kernel merges once #1841 and #1842 are in; #1818 comes after #1843. `main` stays as it is until #1843 merges. If it moves: report, team-lead or the owner decides what is repeated.
- `list_claims` read again before each claim. Claim `claude-code-review2`, `custody_id="review-2-fixes"`.

## Images: per board four, hashes in SERIES-PART2-IMAGES.txt

| | Image | Used in |
|---|---|---|
| O | production, plain `main` (the one merged into the head) | O1, O2 |
| N | production, head of #1843 | N1 to N10 |
| T1 | test kernel of the head, `TEST_REPEAT=10`, 16 names (the most a filter takes) | T1 |
| T2 | test kernel of the head, `TEST_REPEAT=10`, 5 names | T2 |

- All with the 529,920-byte operator library and `check-el0-preempt-hook.py --require` on N, T1, T2, as for the last boots.
  The library's sources must equal those the `.sass` files were built from, else they are rebuilt first.
- Section addresses and sizes of O and N are written down (`readelf -S`), for a possible question about code layout.
- **T1:** `test_code_and_constants_are_mapped_read_only`, `test_code_and_constants_range_check`,
  `test_memory_permissions_on_every_cpu`, `test_shell_cmd_poke_refuses_code_and_constants`,
  `test_shell_cmd_poke_writes_data_in_every_view`, `test_image_edge_pages_translate`, `test_l1_block_mapping_detection`,
  `test_kernel_pte_global`, `test_user_pages_not_executable_by_kernel`, `test_el0_fault_ends_only_the_program`,
  `test_remap_requires_invalidation`, `test_remap_with_full_flush`, `test_remap_with_range_invalidation`,
  `test_sequential_remaps`, `test_rapid_remap_stress`, `test_public_remap_invalidates_tlb`
- **T2:** `test_shell_run_starts_program_in_user_mode` and #1812's four: `test_el0_loop_shares_its_cpu`,
  `test_el0_loop_can_be_killed`, `test_el0_loop_killed_while_queued`, `test_el0_registers_kept_when_preempted`.
  Part 2 changes `exceptions.c` next to #1812's hook, so they run again.
- **Left out:** `test_cpu_that_is_off_gets_no_tasks`. It fails on plain `main` on pi-5-1 too (#1832), and a CPU it turns off
  does not come back, which would take that CPU away from `test_memory_permissions_on_every_cpu`.

## First: one careful boot on jetson-nano-1 (C), before any other boot

No image of part 2 has run on a Jetson. C is image N, booted once, cold, by `--session --no-reboot`. It is **not one of the ten**
and gives no figure for a comparison.

1. Before: `--check` recorded, `BootOrder` and `SLMOS.efi` as found. The image is a session image with a one-shot BootNext, so
   the next power-on reaches SD Linux whatever C does.
2. The console is captured from the firmware to the prompt, 180 s at most. Pass as for every boot below.
3. Then one step at a time, the console read after each: `kernel status`, `cpu` (6 online), `bench smp` (5 of 5), `canary`,
   `usertest`, `userelf`, `run hello`, `nvgpu cold check`, one short prompt of Llama on the GPU and one on the CPU path,
   `poke` as below, `cpu` again, 2 minutes idle, `cpu` again, `shutdown`.
4. **Any fault, silence, lost CPU or new `[ERROR]` line:** nothing more is typed, no power action; console and outlet are read, the capture is saved,
   team-lead gets the report. The board stays as it is until team-lead answers; then back to SD Linux. C is not repeated without a go. A permission fault
   names the address that was written (FAR) and the instruction (ELR): both are looked up in the image's symbols first.
5. After: `--check`. The result goes to team-lead **before O1**; the series starts on its go.

## Then the series: jetson-nano-1 first, pi-5-1 after it. Same order on both: O1, N1 to N10, O2, S, T1, T2 (15 cold boots)

O1 comes first because the limits come from it. O2 after N10 shows whether the board drifted over the session.

| Boot | Steps |
|---|---|
| O1 | prompt; bench; decode part; user programs |
| N1 | prompt; bench; decode part; user programs; `poke` at the console |
| N2 to N9 | prompt, `kernel status` |
| N10 | prompt; bench; user programs; everything that writes at run time (W); `poke` at the console |
| O2 | prompt; bench; W, as the reference |
| S | image S (head, `NET_SSHD=ON`): prompt; the SSH part |
| T1, T2 | the filtered tests |

**Every boot passes** with `slmos>`, the right sha, all CPUs (4 or 6), and no `[ERROR]` line off the skill's list. The Jetson
must also say `Coldboot` and `Boot source: UEFI`. **The first failed boot or fault, in any part, ends the series**: nothing more is typed, no power action, the console is kept
and saved, report to team-lead, no further boot.
After a fix the whole series runs again. No boot is repeated or left out because of its figures. Void is only: off time not
shown to be 0 W for 60 s (Pi 5) or 45 s off (Jetson), or an upload or console capture that broke off; reported all the same.

### Bench (O1, N1, N10, O2), for the ledger row

- `bench context 1 1000`, `bench ipc same 1000`, `bench ipc cross 1000`, 10 runs each, before any prompt.
- Jetson with `clocks fixed` and 0 clock changes; Pi 5 with the temperature noted, idle state equal in all four boots.
- Two boots per side. Reported: mean of each boot, the range of its runs, the delta of the side means.
- `bench context`: expected delta 0. A side mean of N more than 1 % above that of O, or without overlap with it: reported
  as a finding, not as noise.
- `ipc same`: N more than 1 % above O is reported and needs a test that shows the cause before the merge (owner's decision).
  First candidate: addresses, since `.rodata` now starts on its own page; test by relinking the finished objects (`ipc-layout/`).

### Decode part

**pi-5-1** (O1, N1): `pi_last.py` and `pi_last_eval.py` unchanged: SmolLM2-135M, default 3 threads, 16 requests of 256 tokens,
start below 42 C, throttle word 0x0 at every reading, 16 texts equal the stored one. Limits from O1 per thermal state: decode
at most + 0.5 %, first token at most + 1 %; step rule 17 ms and 52 ms, as in `LAST-BOOTS.md`.

**jetson-nano-1** (O1, N1): as J0 and J1.
- GPU: `boot.sh` with Qwen2.5-1.5B and Llama-3.2-1B, three prompt lengths, three times each, and the sweep; texts equal the
  stored ones; `slm outcheck` identical and `slm gpu opcheck` 0 failed on both models. First token at most + 1 % (at least
  1 ms), decode at least - 0.5 %.
- CPU path (owner's request; team-lead asked for 4 and 6 again): `jcpu.py`, Llama at 1, 2, 4 and 6 threads, one main boot and one
  production boot; texts, workers and limits as there. No `beside` part: it belonged to
  #1812.

**Formulas, fixed now. m = median of O1's three requests, s = their spread (max - min), f = O1's fastest in the same thermal state:**

| | First token at most | Decode |
|---|---|---|
| Jetson GPU, per model and prompt length | m + max(1 ms, 1 % of m rounded up) | median at least 0.995 m |
| Jetson CPU path, per thread count | m + max(1 ms, 1 % of m rounded up, s) | median at least m - max(0.5 % of m, s) |
| Pi 5, per thermal state, slow replies taken off | fastest at most 1.01 f | fastest at most 1.005 f (ms) |

These are the formulas in `last_eval.py`, `jcpu_eval.py` and `pi_last_eval.py`; the scripts are not changed between O1 and N1.

**Their values from O1, written here before N1 boots:** jetson-nano-1: below, "Run log"; pi-5-1 ___

### User programs (O1, N1, N10)

`usertest`, `userelf`, `run hello` (exit code 0), `run test`; then `cpu`, `bench smp` (every secondary CPU), `canary`.

### W: everything that writes at run time (N10, then O2 as the reference)

A write to a constant that the search of the code missed shows here as a permission fault. The console is captured throughout.

| Step | Both boards |
|---|---|
| Telnet | two sessions at once, both with commands; one closed cleanly; the other cut off while idle, as the last step of W: until #1827 is in, the task of a lost session can stay (#1695), which O2 shows too |
| File store | upload with `xput` (`scripts/tools/slm-put.py`), hash compared; `write`, `append`, `cp`, `mv`, `mkdir`, `rm`, `sync` |
| Lua | a script uploaded before: strings, tables, a string-library and a file call, an error it catches, a garbage collection; then one that fails |
| Models | load, launch, a short prompt, `slm reset`, close, unload, load again, the same prompt: equal text; an ONNX `model load`, `list`, `unload` |
| Policies | `sched policy` and `eviction policy`: switch to another one and back |
| Programs | `run hello`, `userelf`, `usertest`, `mmaptest` |
| Error paths | an unknown command, a file and a model that do not exist: each says so and the shell goes on |
| Afterwards | `cpu` (all CPUs), `canary`, `mem`, `ipc`, 2 minutes idle, `cpu` again |

- **pi-5-1 only:** the uploaded file is there with the same hash in O2, after `shutdown` and a power-off. The store is the series' own
  `files.lfs`; it goes when the board's own one is put back.
- **jetson-nano-1 only:** both models from the ESP; `clocks fixed` and `auto`; `thermal fan 120`, then `auto`; the network over `usb0` and,
  if its cable is in, the RJ45; the camera, which is fitted to this board, so no hardware change: `imx219`, `csidiag`, the Lua capture
  (`camera_metrics.lua 20 imx219-0`), `camstate`. If the camera does not answer, that part is reported as not run.
- **Pass:** no fault, no new `[ERROR]` line apart from those the error paths are meant to print (compared with O2), equal texts and hashes.
- **What it can't show:** a write on a path that none of these steps takes. The list of steps is therefore given in the PR.

### GPU hang, jetson-nano-1 only (N10 and O2, after W's other steps, before the cut-off session)

`docs/evidence/ttft-1744/cpu/tools/fallback.sh` and `check_fallback.py`, unchanged, with the console captured. The injection is a shell verb of
the production image (`slm gpu inject hang`): the program waits on a semaphore that nobody releases. Armed twice, so the program that
the recovery builds hangs too and the session goes on on the CPU. Qwen and Llama.

- **Pass:** `check_fallback.py` ok for both models (text after the GPU's first token equals the CPU's own); the console names the
  recovery; no permission fault; `[ERROR]` lines only those that O2 prints as well.
- **The GPU answers again afterwards:** `slm outcheck` identical, `slm gpu opcheck` 0 failed, `nvgpu cold check`, both models.

### SSH (S, both boards): wolfCrypt with read-only constants

Login by password and by key, some commands, a paste of several KB with its text compared, a key renewal in a running session, logout, a second
login. A user and a key made for this run only. No dropped connection (#1695 is open). **Pass:** all of it works, no fault, no `[ERROR]` line.

### `poke` at the console (N1, N10; production image)

The addresses come from the symbols of exactly this image: `_start`, `__rodata_start`, `__data_start`, `__text_user_start`.
For the first word of the code, the last and first word around `__rodata_start`, the word before `__data_start`, and the
first word of the built-in user-mode code, each in both views of the memory:

1. `peek`, 2. `poke` with another value, 3. `peek`.

**Pass:** `poke` answers `is kernel code or a constant, which is read-only; nothing written`, both `peek` values are equal, and
the shell goes on. `poke` runs last in the boot, after all measurements, followed by `cpu` with all CPUs.
Not done: a `poke` that is allowed. T1 covers that on a variable of its own, and a write into live data of a production image
proves nothing more. Never on O: there the write would go through and change the kernel's code.

### T1, T2

**Pass:** `runs=10 passed=10 failed=0 ignored=0` for each name, both boards. T1 also, in every round: the `[EXEC]` summary with
`0 executable outside it` and `0 writable with code or constants`, and for each CPU `ran code in: code; wrote to: data`.
A test that a board ignores is reported with the reason it prints, not counted as passed.

## Board rules

- **pi-5-1:** at least 60 s at 0 W before every boot, the outlet read before and after each power command, `shutdown` before a
  power-off. `files.lfs` is set aside by renaming before O1 and never read through labctl. At the end `kernel_2712.img` 69e8db94, `files.lfs` 15527759 and
  `config.txt` 97646aac again, by `sdwire_hash`; board off. Those three are checked before the first change: another value stops the run.
- **jetson-nano-1:** `--session --no-reboot`, power mode checked in each boot, `BootOrder` as found, no BootNext left; at the end `--session-clear`,
  `--check` as before, on at SD Linux.
- One labctl call at a time, one console command at a time, `record_change` per change, release with statement and fingerprint.
- No other build or QEMU of this session during a measurement.

## Time

From today's captures (three boots with all measurements: Pi 5 about 40 min, Jetson about 40 min; void boot not counted), roughly
1 h 30 min for pi-5-1 and 1 h 45 min for jetson-nano-1, plus about 15 min for C and an estimated 15 to 20 min per W (two per board). The short boots are an estimate of 3 to 5 min each.

## Afterwards

- All passed: captures to `docs/evidence/no-execute-1693/part2/`, scrubbed; the ledger row (for the owner to accept); PR text. That
  commit touches `docs/` only, so the images stay those of the merged code.
- Any miss is reported as a miss. No merge until it is explained by a test.

## Run log

### jetson-nano-1
- C (483afc296, 60ec1f0d), 15:29 to 15:33 UTC: passed. Prompt after 34 s, 6 CPUs before and after 2 minutes idle, user programs, GPU check, a Llama prompt on
  the GPU and one on the CPU at 4 threads, `poke` refused 10 of 10. No figure of it is used.
- O1 (main a595a9832, 43148c06), 15:35 to 15:57 UTC: passed. outcheck identical, opcheck 0 failed, both models; CPU part 0 failed.
  **Host error:** the script's own time limit cut off the telnet session during Qwen's opcheck; the board finished it, the check was repeated in full
  (`qwen-check-cut-off.txt` is the first try). The measurements were over by then.
  bench: context 161.7, ipc same 697.0, ipc cross 2090.4 ns.
- `run test` names no program ("Unknown program: test"); it is an error case, not a program.

**Limits for N1, written 15:57 UTC, before it boots:**

```
qwen p1: main 36 ms, 62.782 tok/s -> at most 37 ms, at least 62.47 tok/s
qwen L512: main 231 ms, 62.019 tok/s -> at most 234 ms, at least 61.71 tok/s
qwen L2048: main 974 ms, 59.105 tok/s -> at most 984 ms, at least 58.81 tok/s
llama p1: main 44 ms, 80.332 tok/s -> at most 45 ms, at least 79.93 tok/s
llama L512: main 171 ms, 79.495 tok/s -> at most 173 ms, at least 79.10 tok/s
llama L2048: main 721 ms, 76.497 tok/s -> at most 729 ms, at least 76.11 tok/s
main, 1 threads: first token 16984 ms, decode 3.856 tok/s -> at most 17154 ms, at least 3.837 tok/s
main, 2 threads: first token 9498 ms, decode 6.899 tok/s -> at most 9593 ms, at least 6.865 tok/s
main, 4 threads: first token 5454 ms, decode 12.027 tok/s -> at most 5509 ms, at least 11.967 tok/s
main, 6 threads: first token 3693 ms, decode 17.713 tok/s -> at most 3730 ms, at least 17.624 tok/s
```
- N1 (483afc296, 60ec1f0d), 15:59 to 16:18 UTC: passed. bench: context 161.9, ipc same 693.9, ipc cross 2058.7 ns. GPU part 0 failed, outcheck identical and
  opcheck 0 failed for both models, CPU part 0 failed, user programs, poke 10 of 10 refused.
  **Evaluator corrected, no limit changed:** "no error line on the console" first failed because the capture tool's own header line quotes the stop pattern
  ("PANIC|FAULT|Unhandled"). `p2/jcpu_eval.py` skips that one line; it still fails on an added `[ERROR]` line. The series has no user programs beside inference, so
  that part of the check is skipped when it was not run.
- N2 to N9 (483afc296, 60ec1f0d), 16:18 to 16:42 UTC: 8 of 8 passed, prompt, `kernel status`, 6 CPUs, canaries. On N9, before it was switched off, the script for W
  (`p2/w.py`) was rehearsed; not counted as W. It showed two errors of the script (console-only output of `imx219` and `csidiag` looked for in telnet; the
  built-in `mnist` taken for the uploaded model), corrected before N10. `care.py`'s fault pattern matched "DEFAULT" in `ifconfig`; now whole words.
- N10 (483afc296, 60ec1f0d), 16:46 to 17:20 UTC: passed. bench: context 161.2, ipc same 693.1, ipc cross 2069.9 ns. W all ok, no `[ERROR]` line; GPU hang: 4 hangs, 4 channel
  recoveries, both sessions ended on the CPU with the CPU's text; afterwards outcheck identical and opcheck 0 failed on both models, `nvgpu cold check` PASS.
  **Host errors:** the first try of the checks after the hangs sent no command (a missing directory), 16 minutes of idle board; the files are kept as `*-not-run*`.
  The console check then said ok on a capture in which nothing had run: `chkv.sh` now asks for every result. The console check matched the GPU dump's tag
  `[GA10B-INST-FAULT]`; that tag is left out.
- usb0: no USB network adapter on this board, so W's network part ran over the RJ45 only.
- **O2** (main): boot PASS; bench context 161.8, ipc same 697.4, cross 2123.0 ns; W 0 failed, output as on N10; 4 GPU hangs, 4 recoveries (107 ms each, as on N10), 2 fallbacks, both texts ok; outcheck identical and opcheck 0 failed for both models, `nvgpu cold check` ok; cut-off session ok; 6 CPUs, canaries intact.
- **S** (`NET_SSHD=ON`): boot PASS; SSH part 0 failed. The image has password login only (`docs/ssh.md`), so "login by key" became: a client with a key only is refused, and a client that prefers a key gets in by password. First try: 6 lines failed because of the script (`write` takes 4,095 bytes, `cat` shows 1 KB unless given a length, wrong expectation about the key); kept as `S-ssh-first-try*`; repeated in the same boot with the script corrected.
- **T1**: boot PASS; 16 names 10/10. The first capture stopped at the shell's prompt in round 1 (three CPU lines of that round fell between two captures), so the two `[EXEC]` tests ran ten more rounds with `ktest` in the same boot: 10 complete rounds, 6 CPUs each.
- **T2**: boot PASS; 5 names 10/10.
- jetson-nano-1 restored (17:50 UTC): session image, entry and BootNext removed, `--check` as before the series, released on at SD Linux.
- **pi-5-1** claimed 17:50 UTC, off since 14:27. `kernel_2712.img` 69e8db94, `files.lfs` 15527759, `config.txt` 97646aac as expected; the first two set aside as `.review2`, image O written.
- **O1** (main): boot PASS; bench context 233.7, ipc same 932.2, cross 2934.6 ns; 16 requests, throttle word 0x0, no warm step; user programs ok. **Limits, written before N1:**
  - main, before the step (16 requests): decode 2875 ms, first token 700 ms -> at most 2889.4 and 707.0 ms
- **N1**: boot PASS; bench context 236.1 (+1.0 %, side means decide), ipc same 936.1, cross 2931.7 ns; 16 requests, all limits met (decode 2872 ms, first token 699 ms; warm step after request 9), texts equal; user programs ok; `poke` 10/10 refused. Upload 151 s (O1 104 s; 90 to 234 s in earlier boots).
- **N2 to N9**: 8/8 PASS (prompt, sha, 4 CPUs, no `[ERROR]`, canaries, throttle word 0x0, `shutdown`), each after more than 60 s at 0 W.
- **N10: PASS.** Bench 234.9 / 933.0 / 2935.9 ns; user programs ok; W: every step ok (4 user programs exit 0; the model step is a second upload, since the 32 MB store cannot hold the 105 MB file), console without fault or `[ERROR]`; one `shell-tcp ... still on lwIP heap` warning after an upload, to compare with O2; `mailbox: slow reply` on main too. Poke 10/10 refused. `w1693.bin` 499c1a94ae1c1904, saved by `shutdown`.
- **O2 (main, a595a9832): FAILED by the rule (a new `[ERROR]` line, now #1846); the series stopped at boot 12 of 15.** Whether it counts and whether S, T1, T2 may follow is the owner's decision, open. Prompt, bench 233.5 / 935.4 / 2936.2 ns, user programs ok, `w1693.bin` still 499c1a94ae1c1904 after the power-off, W the same lines as N10. But the console has one `[ERROR]` line off the known list: `macb.c:1206: TX timed out after 100 ms (slot 12, TSR=0x00000021)`, during W between the two-session telnet step and the end of the first upload/download (18:28:39 to 18:28:42 UTC). No earlier capture and no issue has it. Main's image; `macb.c` is identical in N. The batch had already sent `shutdown` (18:33:03) when the line was read; no power action after it.
- **Finding, `bench context`:** N 236.1 and 234.9 (mean 235.5), O 233.7 and 233.5 (mean 233.6): + 0.8 %, under 1 % but without overlap of the boot means, so a finding by the plan's rule. `ipc same` 934.6 against 933.8 (+ 0.1 %), `ipc cross` 2933.8 against 2935.4 (- 0.1 %).
- Not run: S, T1, T2 on pi-5-1. Card: `kernel_2712.img` = O, originals still set aside as `*.review2`.

## Relink test for `bench context` on pi-5-1 (outside the series; its boots never count towards the 15)

Written before its first boot. Question: is the + 0.8 % of the PR image caused by where code and data lie, or by what the PR changes?

**Images.** No recompilation: the build's own link line and finished objects of images O and N, with a generated linker script that puts
every input section at a chosen address (`relink/gen.py`, `mk.py`, `link.sh`). Control: the same step with the build's own linker script
gives both original images byte for byte.

| Image | Objects | Layout | sha256 |
|---|---|---|---|
| O | main a595a9832 | main | 4f0ffa78ee95403f |
| N | PR 483afc296 | PR | 9c10eff2a8ee42d2 |
| M1 | main | PR: all symbols outside the four objects that grew are at N's addresses | 64b38606c18df6b0 |
| P1 | PR (production code); `test_shell.o`, `test_vmm.o` from main, since the PR's do not fit; not run in a production image | main: `.text`, `.data`, `.bss` at O's addresses | bda1b2f220434bdf |

What is not swapped: the inside of `vmm.o` and `shell_sys.o` (up to 0x50 bytes; `vmm_user_addrspace_switch` keeps its own image's
address). In P1 also: `.rodata` must start on its own page (0x33f000), so ten constant sections (2,976 bytes) lie behind `.data`, the
Rust constants 0xa0 higher; the text of `ncmem.o`, `shell_session.o` and the `.bss` of `ncmem.o` moved into gaps.

**Boots:** 12 cold boots, 3 per image, more than 60 s at 0 W before each, in the order O N M1 P1 / P1 M1 N O / N O P1 M1.
Each: prompt, console scan, `pi_bench.py` (10 runs each of `bench context 1 1000`, `ipc same`, `ipc cross`), `shutdown`. No upload, no W.
In the series the model had been uploaded before the bench; here it is not, so O and N are measured again in this state.

**Decision, on the boot means of `bench context`; o and n are the means of the O and N boots, m their midpoint:**
- Valid only if the difference is there: every N boot above every O boot and n - o at least 1.0 ns. Otherwise: not decided.
- **Layout confirmed:** all M1 boots above m and all P1 boots below m.
- **Layout refuted:** all M1 boots below m and all P1 boots above m (the slowdown follows the PR's code or its mapping).
- All M1 and all P1 above m: layout alone is enough to cause it, but P1 has a cost of its own (what was not swapped, or the PR's code).
- All M1 and all P1 below m: only code and layout together, or what was not swapped.
- Any image with boots on both sides of m: the spread does not let this test decide.
No boot is repeated or left out because of its figures. An `[ERROR]` line is noted and reported; a fault, silent console or lost CPU ends it.

**Known errors, note for the evidence:** the transmit timeout of O2 is #1846.
- Relink boot 1 (O): the console during the bench was not captured (boot console clean); from boot 2 on it is.

**Result (2026-12-24, 12 of 12 boots, last bench 18:59 UTC; mean of 10 runs per boot, ns):**

| Image | `bench context` | mean | `ipc same` | `ipc cross` |
|---|---|---|---|---|
| O | 233.8, 234.0, 233.6 | 233.8 | 932.4, 934.9, 931.5 | 2934.3, 2934.8, 2935.8 |
| N | 235.7, 235.1, 235.1 | 235.3 | 934.0, 933.8, 933.5 | 2934.8, 2935.1, 2934.8 |
| M1 | 233.9, 235.5, 233.5 | 234.3 | 931.4, 932.5, 932.7 | 2932.6, 2935.8, 2933.5 |
| P1 | 233.5, 233.3, 235.0 | 233.9 | 935.4, 932.8, 934.6 | 2931.8, 2932.8, 2934.6 |

- Valid: every N boot above every O boot, n - o = 1.5 ns (0.6 %). Midpoint m = 234.55 ns.
- **Not decided, by the rule:** M1 and P1 each have boots on both sides of m (one of three above it).
- Seen all the same: main's objects reached N's level once at the PR's addresses, and the PR's production objects stayed at O's level in
  two of three boots at main's addresses. Neither the code nor the addresses alone gives a fixed level; something also differs from boot to boot.
  The cause is not shown.
- No `[ERROR]` line, fault or lost CPU in the captured consoles (boot 1's bench console was not captured); throttle word 0x0, 4 CPUs in all.

**Restore:** own `kernel_2712.img` 69e8db94, `slmstore/files.lfs` 15527759, `config.txt` 97646aac checked; one boot to `slmos>` (402bbab2,
no `[ERROR]`), `shutdown`, off; the kernel and `files.lfs` hashed again after that boot, unchanged. Released 19:02 UTC, functional yes.
S, T1, T2 not run: the owner's decision is open.

### pi-5-1, continued: S, T1, T2
- The owner's decision (passed on by the lead, 2026-12-24): the 11 passed boots count; S, T1, T2 may run. O2 stays a failed boot (#1846).
  The transmit timeout on S, T1 or T2 fails the series, as does any other new `[ERROR]` line, fault, silent console, lost CPU or missed limit.
  Each boot's whole console is read before `shutdown` or any power action. Claimed again 19:02 UTC, no activity since the release.
- **S** (`NET_SSHD=ON`), 19:04 UTC: boot PASS; SSH part 0 failed (23 checks), 4 CPUs, canaries, throttle word 0x0, no `[ERROR]` line.
- **T1**, 19:07 UTC: 16 names 10/10, 10 complete rounds with all 4 CPUs in one capture. **Host error:** two captures ran at once; the 20 s one
  holds the whole boot and run, the 300 s one stayed empty. The board then answered on the console: 4 CPUs, throttle word 0x0.
- **T2**, 19:14 UTC: 5 names 10/10; 4 CPUs, throttle word 0x0.
- **pi-5-1: 14 of 15 boots passed, O2 failed (#1846).** Restored: 69e8db94, 15527759, 97646aac; one boot to `slmos>` (the last 60 lines of that
  console captured), `shutdown`, off, the kernel and `files.lfs` hashed again, unchanged; released 19:17 UTC.
