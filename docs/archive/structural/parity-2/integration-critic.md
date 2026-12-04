# Parity-2 integration critic (blind) (#1252)

Judges the whole package against `verdict-draft.md`. Inputs read:
`verdict-draft.md`, `integration-bars.md`, `parity-0.md` §1-§4,
`common-rules.md`, `critic-brief.md`, every `C1..C5` file except `brief.md`,
the raw captures under `~/slmos-ref/derivatives/parity-2/C1..C4/`,
`images/` (PROVENANCE, build logs, the three `.bin` files), and repository
source at HEAD (`git diff --stat 23786ed9 HEAD -- kernel runtime scripts` is
empty, so the source read is the source the images were built from). Issue
states were read with `gh issue view` (no writes). Not read: `parity-2.md`,
any `brief.md`, any transcript.

`uNN:L` / `kNN:L` = line L of `C1/uefi-NN.txt` / `C1/kexec-NN.txt`;
`c3bN:L` = `C3/boot-0N.txt`; `c4bN:L` = `C4/boot-0N.txt`.

## Overall judgment

**"Parity does not hold" under the run's bars is supported**, and the three
named blockers are each backed by raw captures. The draft is **not complete
or exact as written**: one failed C3 row (S27, matrix row G5) is folded into
"5 method items" without being named, although it is the only failed row
whose kexec column is not ❌; Question 2 misstates which path the golden
tests take; and several U = ✅ rows have no PASS in this run and must not be
reported as verified.

## Table

| Item | Verdict | Kind | Evidence | Fix |
|---|---|---|---|---|
| 1a. "Parity does not hold" follows from the component verdicts and the run's bars | PASS | | C1 (a), C3 "every row", C4 "every step" each have a data FAIL confirmed below; `integration-bars.md` makes a failure of C1 (a) and any non-exempt C3 row a blocker; none of #1338 / #1145 / #1341 is covered by parity-0 §4 E1-E7 | none |
| 1b. Blocker 1 (C1 (a), #1338) supported | PASS | | recount: `u07:10460` `[FAIL] test_golden_ffi_first_token`, `u09:10463` `[FAIL] test_golden_greedy_logits`, `u02:10463` `[FAIL] test_golden_first_step_logits` (#1292); no golden failure in any kexec capture; neither test is on either list (both lists hold the same 12 entries) | none |
| 1c. Blocker 2 (C3 S23, #1145) supported | PASS | | `c3b1:2156-2158` FAIL, `out[0..15]` all `0xcafe`, `Command returned error: -1`; `c3b1:2211` PASS on the second send | none |
| 1d. Blocker 3 (C4 step 3, #1341) supported | PASS | | `frame_id=2` at `c4b1:1487` and `:1501`, `c4b2:3022` and `:3036`, `c4b3:2188` and `:2202`; pre-run checklist (79dac905) requires them to differ | none |
| 1e. No data FAIL missing from the blocker list | **FAIL** | method/evidence (of the draft) | C3 critic's final table lists **S27 eviction Q-net on the GPU (G5)** as `FAIL, data (production.bin); method (G5)`. Recount: `Models: stubs` `c3b1:2401`, `c3b2:2299`; `GPU dispatch: attempts 0, ok 0` `c3b2:2308`; `scaffold only` `c3b1:2362`, `c3b2:2263`. `images/build-production.log:55` has no `EVICTION_MODELS`. The draft counts it among "5 method items unresolved" and never names it | Name S27/G5 in the verdict: either as a fourth open item ("G5 not demonstrated: image built without `EVICTION_MODELS=ON`; 0 GPU attempts on 2 of 2 boots; needs 2 boots of a 23786ed9 + `EVICTION_MODELS=ON` image") or as a blocker, by the owner's ruling. It cannot stay unnamed: G5 is K = 🟡, so Question 1's argument does not cover it |
| 1f. No blocker listed without support | PASS | | 1b-1d | none |
| 2a. C1 critic sound; (a) counts | PASS | | 10 UEFI captures with one summary each, 0 halts, banner `build 20261203070353 (23786ed9-dirty)` in all 20 suite captures, `Boot source: UEFI-direct (EFI stub)` x10 / `direct load` x10; steady failing set 9 (UEFI) and 10 (kexec, + `test_net_driver_registered`); 3 UEFI boots with one extra golden failure; `uefi-01.txt` 0 lines in 540 s. All equal to the C1 critic's recount | none |
| 2b. C2 critic sound; 20/20 | PASS | | 20 distinct capture files (20 md5), each: a `slmos>` line, banner `build 20261203065925 (23786ed9)`, `rst_source: 0x0, rst_level: 0x0` once, `Boot source: UEFI-direct` once | none |
| 2c. C3 critic sound; S23 | PASS | | 1c; boot 2 lines truncated (`c3b2:2098-2123`, kind 12 cut at `PA`) as the critic says | none |
| 2d. C4 critic sound; step 3 | PASS | | 1d; `sensor streaming restarted on the open channel (plan=2)` before each second `csidiag` (`c4b1:1499`, `c4b2:3034`, `c4b3:2200`); `sof_ts` differs between the two captures on every boot | none |
| 2e. C5 critic sound; FAT count | PASS | | 10 files with `fsck clean before and after`, 6 with `fsck clean; fresh mount`; TSV rows 4 + 2 + 6 + 4 = 16; 10 x 2 + 6 = 26; no `ESP_NOT_PRESENT`, `reports errors` or `MISMATCH` in any saved output | none |
| 3a. Same images and shas in every component | PASS | | `sha256sum` of `production.bin`, `sshd.bin`, `test.bin` equal `common-rules.md`; C1 `4581a0ec85cfa507` (deploy line) + stamp 070353; C2 `d4f4b91589f93531` + stamp 065925; C3 boots 1-2 stamp 065925, boots 3-5 `3d2c48c8f939d1b4` + stamp 070115; C4 `d4f4b91589f93531` (SESSION.efi) + stamp 065925 | The draft's "images from main 23786ed9" should read "built at 23786ed9 (`sshd.bin` and `test.bin` report `23786ed9-dirty`, PROVENANCE.md)" |
| 3b. Boards as stated and restored | PASS | | nano-2: `C3/after-check.txt` equals `C1/before-check.txt` (SLMOS.efi `e639471193f089e7`, BootOrder `0009,0001,...`); nano-1: `C4/before-check.txt` equals `after-check.txt` (BootOrder `0002,...`, `2344cca7bd49a259`) | none |
| 3c. Measurements in one component contradicting another | **FAIL** | data (not in a bar cell) | **RJ45 (matrix row N2, U = ✅)**: registered and 941 Mbit/s on nano-2 in C3 boots 3-5, but on nano-1 `[WARN] pcie-c8: cold bring-up stopped at msi: no interrupt delivered (rc=-35, bpmp=0)` on 3 of 3 C4 boots (`c4b1:1250`, `c4b2:2785`, `c4b3:1951`), #1340. All three C4 boots and C3 boots 3-5 were warm resets out of SD Linux, so the reset type is the same on both boards. The draft lists #1340 only under "Issues filed" | State in the report that N2 passed on nano-2 only and failed 3/3 on nano-1 (#1340, K = ❌, outside C4's bar); owner rules whether it is a blocker |
| 3d. Other cross-component figures | PASS | | boot to `slmos>` 41.9-44.1 s (C2) vs 42.9 / 43.0 s (C3 boots 1-2); C1's silent power-up and C2's 20/20 do not conflict (the silent one followed an SD Linux poweroff, #1329; C2's 19 `boot_test` cycles followed running SLM-OS) | none |
| 4. Three questions | see findings | | below | Question 2 must be rewritten |
| 5a. C3 method items vs a PASS the verdict relies on | PASS, with required wording | method/evidence | The draft claims no C3 PASS beyond the report numbers. The report numbers survive: Qwen is on power-cycle boots 1-2; iperf3 is on session-image warm reboots (boots 3-5), while the #1333 baseline was a cold boot of an installed image | The final report must list as **not verified in this run**: G5 (S27), B13 (one clean `slm xload` boot of two; `model load` not checked), usb0 from-board bulk (leg left on eth0), networking on a power-cycle boot, `telemetryd` / telnet client, `slm gpu golden`. G3 MNIST met its expected literal 6 of 6 with `lua-admin` (the checklist command was wrong): owner ruling, no board time |
| 5b. C4 provenance caveat | PASS, caveat stands | method/evidence | `boot-0N-shell.txt` is a transcript extract, not a capture file. The three extracts are distinct (3 md5) with per-boot values differing (cookie, timestamps, `power_on_us`) and the same 303 lines. Blocker 3 and the four passing steps both rest on it | Owner re-extracts by tool-use id, as the C4 critic asked; no verdict changes if it matches |
| 6a. Qwen tok/s | PASS | | `c3b1:1906, 1950, 1994` 53.750 / 53.752 / 53.747; `c3b2:1855, 1899, 1942` 53.665 / 53.648 / 53.647; all `tokens=256 stop=max` | Say that this is speed only: no golden output check ran on the production GPU program (`SLM_GPU_GOLDEN` not built) |
| 6b. usb0 / eth0 iperf3 | PASS | | recomputed from the 36 JSON `end.sum_received.bits_per_second`: usb0 rx 316.75 / 307.13 / 309.78, tx 326.91 / 326.62 / 326.49; eth0 rx 941.34 / 941.34 / 941.33, tx 940.36 / 940.36 / 940.37. Bar values 275.6 / 294.1 = 0.9 x 306.2 / 326.8 (`docs/evidence/usb0-1318/README.md:76`) | none |
| 6c. #1329 | PASS | | 3 power-ups after an SD Linux `systemctl poweroff`: `C1/power-ups.tsv` (15 s, silent), `C2/power-ups.tsv` (15 s, booted), `C4/power-ups.tsv` (52 s, booted) | none |
| 6d. #1187 | PASS | | 16 / 10 / 26 / 0 / 0 as in 2e; issue is CLOSED | The 0 is 26 exit statuses of `fsck.vfat -n` (C5 critic's scope note) |

## Findings on the three questions

### Question 1 (blockers 2 and 3 are capabilities that do not work under kexec)

- parity-0 §3 as written: G6 K = ❌ (#1189), C2 and C4 K = ❌ (#1296); the
  root `CLAUDE.md` Jetson section says the same for camera capture
  (status=130 after kexec).
- Neither was re-measured under kexec in this run: no camera step and no
  `nvgpu oplib` step ran on a kexec boot. The kexec column rests on parity-0
  and on #1189 / #1296 being open.
- parity-0 §1's second half (list parity) holds at 23786ed9: both
  known-failures lists hold the same 12 entries (0 UEFI-only, 0 kexec-only).
- The same reasoning does **not** reach the unnamed S27/G5 item (K = 🟡), nor
  B13 (K = ✅), which has one clean boot of two.
- Blocker 1 belongs partly in this class too: see Question 2.

### Question 2 (which forward path the golden tests take)

Verified in source; the draft's statement is wrong in one respect.

- **Neither arm runs the GPU program in the golden tests.** The two logits
  tests call `check_steps`, which opens `Session::open(...)` and calls
  `forward_one` directly (`runtime/src/slm/golden.rs:518-540`). The two FFI
  tests open with `rust_slm_golden_open_greedy` -> `rust_slm_session_open`
  -> `Session::open` and then `rust_slm_prompt_ex`
  (`kernel/tests/test_slm_golden.c:98-128`, `golden.rs:1155`). None calls
  `choose_path`, the only place a GPU program is built
  (`session.rs:323-380`). `Session::open` sets `path: ForwardPath::PerOp`
  (`session.rs:281`).
- The banner the C1 critic read (`[slm] GPU: the GPU program is built at
  slm launch ...`) is the model-load message (`registry.rs:1141-1153`). It
  says what the boot offers, not what the test runs.
- With `PerOp`, `forward_one` sets `gpu = true` (`forward.rs:566`) and each
  hybrid op tries the operator library first, CPU on any error
  (`rmsnorm_hybrid`, `forward.rs:94-117`; `gqa_decode_hybrid`, `:233-`).
  The tier table is Simt for RMSNORM, ROPE, EMBEDDING, Q4K_DOT, GQA_ATTN and
  SWIGLU on both arms (`[oplib-probe]` line, `u07` and `k01`).
- **UEFI:** the operator library is staged on the live cold channel
  (`u07:1299-1301`, `6 ops at Simt`; the "unstaged" tests are `[IGNORE] ...
  already staged by the cold bring-up`, `u07:1643-1646`), so
  `oplib_pool_scratch_base` succeeds (`kernel/gpu/oplib_pool.c:394-399`) and
  `slm_runtime_dispatch_rmsnorm_simt` dispatches on the GPU
  (`kernel/src/slm_ffi.c:2108-`). Ops that need staged weights have none
  (`weights pool 0 MB`) and stay on the CPU.
- **kexec:** the library is unstaged in the suite boots (the same tests
  `[PASS] ..._unstaged_...`, `k01:577-580`; `test_suite_restored_boot_staging`
  puts the boot state back after the staging tests), so the scratch base
  lookup fails and every op falls back to the CPU; the load message says
  `forward path stays on CPU`.
- So the arms do differ, as the critic said, but the UEFI arm exercises
  **per-op operator-library dispatch on the cold channel**: matrix row G6's
  mechanism, the one #1145 is about, and a path parity-0 row G7 calls
  "❌ by design" on UEFI. The kexec arm's 0 of 10 is an all-CPU result.
- Not verified: that a wrong per-op dispatch result is the cause of the
  golden failures. It is consistent with the captures (`u09:10460` logits
  step 1 `got -3.2189503 want -9.362417`; S23's output buffer still holding
  its sentinel after a dispatch that reported done), not shown by them. No
  per-op attempt/ok counter is printed around the golden tests.
- Consequence for the report: blockers 1 and 2 may be one defect, and
  #1292's failure on `u02` is on the same path. `slm launch` on a UEFI boot
  chooses Program or Cpu, never PerOp (`session.rs:362-376`), so the
  production Qwen runs in C3 (`gpu_tokens=957 cpu_tokens=0`) did not use the
  failing path. `slm_runner.c:275` also calls `rust_slm_session_open`; its
  path choice was not traced.

### Question 3 (csidiag frame_id expectation)

- The comment the checklist cited (`kernel/src/shell_sys.c:13196-13199`,
  "frame_id increments on back-to-back csidiag runs") dates from 2026-05-14
  (8d4e18c1); only its last line was touched by #1299 (8af9255f,
  2026-11-30), which added the session code that prints `sensor streaming
  restarted on the open channel` (`kernel/drivers/camera/imx219.c:1196-1205`).
  That code's own comment says `csidiag` leaves the sensor in standby and
  the next capture restarts it.
- Captures: every second `csidiag` restarts the stream and reads
  `frame_id=2` with a later `sof_ts`. Inside one streaming session the
  counter does advance: the Lua back-to-back run reads `frame_id` 4, 6, ...,
  42 over 20 captures on all three boots (`c4b1:1517-1574`), with
  `frame_id_monotonic=yes`.
- So the counter counts frames since stream start and the first frame
  captured after a start is 2 on all 9 observed starts. Whether a restart
  per `csidiag` is intended, and which of comment and behaviour to change,
  is the owner's ruling (#1341, filed P3).

## What the final report must correct

1. Name S27 / G5 (eviction Q-net on the GPU: 0 attempts, image without
   `EVICTION_MODELS=ON`) next to the three blockers, with its status ruled
   by the owner. "5 method items" hides the one failed row with K ≠ ❌.
2. Rewrite Question 2: the golden tests run `forward_one` on both arms, with
   per-op operator-library GPU dispatch on UEFI and all-CPU on kexec; not
   the GPU program. State the likely link between #1338, #1292 and #1145 as
   a hypothesis.
3. Report #1340: RJ45 (N2) failed 3 of 3 on nano-1 and passed on nano-2.
4. List the U = ✅ rows with no PASS in this run (item 5a) as not verified.
5. Qwen tok/s is a speed figure; no output-correctness check of the
   production GPU program ran in this run.
6. iperf3 and the networking smoke ran on warm session-image reboots, not
   on power-cycle boots; "5 cold boots" in the C3 bar was 2 + 3.
7. "10/10 UEFI boots reach the summary" excludes one silent power-up
   (`uefi-01.txt`, #1329 rule in `common-rules.md`); 11 UEFI power-ups, 10
   suite boots.
8. Image wording: built at 23786ed9; `sshd.bin` and `test.bin` report
   `23786ed9-dirty`. `test.elf`'s board-side sha256 and the `slmos-kexec`
   command line were not saved; the kexec arm's identity is the banner
   stamp.
9. C1 (d): by test, no golden test exceeds kexec + 2; by suite, golden
   failures are 3 of 10 UEFI against 0 of 10 kexec. Give both counts.
10. C1 (e): the 0.897 ratio is at unequal CPU clocks (UEFI 1728 MHz, kexec
    1344 MHz), as the C1 critic noted.
