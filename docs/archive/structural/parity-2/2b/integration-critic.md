# Phase 2b integration critic, round 1 (blind)

parity holds

Scope of that line: the parity-0 §1 bar as amended by the owner's rulings
(#1252 issuecomment-7340426776 and -7396093453), on jetson-nano-2 for
everything but the camera. It is not a statement that gate (c)'s "measured
on both boards" wording is met (caveat D1), and it leans on four results
measured before session E's fix that were not repeated after it (caveat D2).

Inputs read: `2b/integration-bars.md`, `parity-0.md`, `parity-2/verdict.md`,
`parity-2/integration-bars.md` (the C1-C5 bars), `parity-2/C3/tables.md`,
`2b/checklists.md`, `2b/images/build-summary.txt`, every `tables.md` and
`critic-r*.md` under `2b/R1`-`R4`, `R4/classify-*.txt`, both known-failures
lists, the raw captures under `~/slmos-ref/derivatives/parity-2b/`, source at
94f8d160 (`git show`), and read-only `gh` output for #1252, PR #1345 and the
issues named below. Not read: `2b/R4/brief.md`, `2b/critic-brief.md`,
`parity-2.md`, the Phase 2 integration critics, any transcript or log.

Checked from the raw files, not taken from the component critics:
`classify.sh` re-run on the 10 UEFI suite captures (exit 0, none unlisted,
halts 0); golden tests 8 `[PASS]` / 0 `[FAIL]` and 2 `path=program` lines in
each of the 10; the `[IGNORE]` sets of `uefi-01` and `kexec-01` diffed; the
eight image hashes and the build stamp inside each image; R1's three bar
lines; R3's smoke counts, telemetry counts and all eight iperf3 medians; R2's
done lines (7 of 10 UEFI attempts) and backend lines; issue and PR states.

## Verdict table

| Check | Verdict | Evidence | Fix |
|---|---|---|---|
| 1. Bar coverage: every K = ✅ row of parity-0 §3 has UEFI evidence, a ruling or an exemption | PASS | Row by row in "Coverage" below. No K = ✅ row is left without one of the three. Two sub-items have no direct capture (`model load`, a board-side `rcediag`); both are covered indirectly or are path-agnostic (caveat D3) | none for the verdict; D3 |
| 2. The UEFI known-failures list has no entry the kexec list lacks | PASS | Non-comment lines of the two lists are identical (`diff`, 11 entries + 1 check line). Lists last changed by 0490be8f (#1325), unchanged in the run. R4: 0 unlisted failures in 10 of 10 UEFI boots, and the UEFI failing set (9 tests) is a strict subset of the kexec set (10 tests) in every boot | none |
| 3a. #1338 resolved (ruling 1; E and R4) | PASS | PR #1345 MERGED 2026-12-04T03:38:05Z as 94f8d160; #1338, #1145, #1292 CLOSED 03:38Z. R4 (a): 10 of 10 UEFI boots reach the summary, `[FAIL] 9 total failure(s)`, all listed; `test_golden_*` 8 PASS, 0 FAIL per boot (80 of 80). Phase 2 had golden failures in 3 of 10 boots at 23786ed9 | none |
| 3b. #1145, #1341, #1340 (ruling 2) | PASS (by ruling) | parity-0 §3: G6 K ❌ (#1189), C2/C4 K ❌ (#1296), N2 K ❌ (-21). The -21 refusal is in this run's kexec capture (`R2/kexec-01.txt:233`). #1145 CLOSED by #1345; #1341 and #1340 OPEN. The kexec ❌ for G6 and C2/C4 was not re-measured in Phase 2 or 2b (it rests on parity-0 and the open issues) | none; P2 for #1340 |
| 3c. G5 via R1 | PASS | Raw: `Models: trained (xgb + mlp)`, the fastpath line (kind=EVICTION_QNET, 8 rows), `GPU dispatch: attempts 311, ok 1 (scores rejected 0)` on both boots; both `Coldboot`, banner `20261204034619 (94f8d160)`. R1 critic's result stands. Weak points: the bar is met at its minimum (1 GPU-served decision per boot, 310 rate-limited), the shell replies are hand transcripts, and 311 attempts against the reference's 156 is unexplained | none for the verdict |
| 3d. B13 via R2 | PASS | 3 of 5 and 4 of 5 xloads complete on the two UEFI boots; model listed after all 10; generation on `backend=GPU program`. Hang 3 of 10 UEFI, 1 of 5 kexec, same signature; the cause is in the host client (`slm-xload.py:234-242`, the prompt consumed by the first `recv_until`), so "boot-agnostic" is supported. #1339 OPEN, commented. The arms used different interfaces (UEFI eth0, kexec usb0); for a client-side defect this does not matter | none; P5 |
| 3e. Not-verified items via R3 | PASS | Both boots cold (`Coldboot` x2 each), sshd image b7841fae. Smoke 12 PASS + `net-smoke: PASS` x2; eth0 941.3 / 940.4; usb0 rx 310.7 / 310.9 (bar 275.6), tx 326.6 / 326.9 (bar 294.1); telemetryd 24 `tel.` lines and `delivered=24` x2; telnet over usb0 and raw TCP over eth0 return the image's sha x2; 1 GiB from the board over usb0 with eth0 down, sha256 equal, on both boots. R3.11's destination rests on an extract of a log (critic r2's stated limit); accepted | none; P4 for #1346 |
| 3f. `slm gpu golden`, G3 MNIST (rulings 5, 4) | PASS (by ruling) | G13 is K ❌ in parity-0. G3: `3 40` on 6 of 6 calls in Phase 2 C3 (S24, S28, S31), at 23786ed9 | D2 |
| 3g. Would any component result be overturned? | No | R1, R2, R3 r2 and R4 r2 each recompute from raw files and the numbers checked here agree. R4 r1's one FAIL (tally of 25 vs 24 power-ups) was a bookkeeping error, closed by a machine-written call log; timing leaves no room for a dropped suite boot | none |
| 4a. Identity: Phase 2b images from post-E main 94f8d160 | PASS | `build-summary.txt`: main 94f8d160, 0 status lines before and after. sha256 of the eight files in `images/` recomputed: equal to the summary and to Amendment 1. Each image holds its own stamp (production 034309, sshd 034434, eviction 034619, test 034745); every boot banner shows the matching stamp and `(94f8d160)` with no `-dirty`. ESP deploy records show e382363d (R1), b7841fae (R3), e311b3b3 (R4) | none |
| 4b. R4 arms on the same build | PASS | `test.bin` and `test.elf` both hold stamp 20261204034745, which no other image holds; all 20 captures print it. Arms interleaved U1, K1, ... K10. The on-board sha256 of `test.elf` before each kexec is asserted, not captured (R4 critic's remark stands) | none |
| 4c. Bars written before the run | PASS | be0d04d1 2026-12-04T00:05:21Z (R1-R3), 14553c2c 03:49:50Z (Amendment 1); first capture 03:54Z. R4's cells are the C1 cells of `parity-2/integration-bars.md` (committed 298a4d7e in Phase 2) with Amendment 1's intermittent list. `2b/integration-bars.md` itself is untracked, and the commit that carries the R4 brief (2527cc9e, 04:46:44Z) is 7 min after R4's first power-up; neither changes a cell | commit `integration-bars.md` |
| 4d. Phase 2 results carried forward are comparable with post-E main | PASS, with caveat D2 | C2 (20/20), C3 and C4 ran at 23786ed9. #1345 changed the trailing entry of every v7 dispatch (MNIST, sched, eviction, operator library). After the fix, the package holds: 14 cold UEFI boots to prompt or summary, the eviction dispatch (R1), 10 suite boots, a tiny-model GPU-program generation (R2). It does not hold a post-fix MNIST result, sched-on-GPU run, `nvgpu cold check`, or Qwen decode on `production.bin`; the 94f8d160 `production.bin` was built and never booted | P1 |
| 5a. R4 (a), (c), (d) | PASS | (a) above. (c) `path=program` 20 of 20 UEFI lines. (d) #1262 and #1284: 0 failures in 10 + 10; no test fails on UEFI only | none |
| 5b. Anything in the package that should block parity | None found | Searched the UEFI captures for halt and exception words (0), `[ERROR]` lines (5 per suite boot on both arms; 4 are tests' own negative cases, the fifth is P3) and unlisted failures (0). R1 and R3 boot captures hold no SLM-OS `[WARN]` or `[ERROR]` line | none |

## Coverage (check 1)

K = ✅ or 🟡 rows of parity-0 §3 and where the UEFI evidence is. "P2" =
Phase 2 at 23786ed9 (`verdict.md`, `C3/tables.md`); "2b" = this phase at
94f8d160.

| Row | UEFI evidence |
|---|---|
| B1 boot to shell | P2 C2 20/20 cold; 2b: 4 cold boots to `slmos>` (R1, R3), 10 to the suite summary (R4) |
| B2, B3, B5, B6, B8 | P2 C3 S1-S9; 2b boot lines (same lines in R1/R3/R4 captures; cpufreq lines 50 of 50 in R4) |
| B4 preemption | P2 C3 S3/S4; R4 suite |
| B9 EL0 tasks | P2 C3 S10-S12 `usertest: ok`, `mmaptest: ok`, `userelf: ok` on 2 boots |
| B10 (K 🟡) | P2 C3 S5 |
| B11, B5 reserves, G12 | exemption E5 (accepted) |
| B13 `slm xload` | 2b R2. `model load` (the older `model` command family in the same row): no capture, D3 |
| B14 entropy seed | P2 C3 S1 and 2b R3: `efi_rng=32B` |
| B15 power mode | exemption E6 (accepted) |
| B17 SMMU bypass | in effect: XUSB, NIC, GPU DMA all exercised (R1, R3) |
| N1 usb0 | 2b R3 (cold, both boots) |
| N3 DHCP, ping, TCP shell, telnet, telnetd, SSH, telemetryd | 2b R3.3 (dhcp, ping, arp, tsh, ssh per interface), R3.9, R3.10, R3.11 |
| N4 iperf3, bulk | 2b R3.4, R3.7, bulk both directions over usb0 |
| N5 scripted smoke | `jetson-uefi-net-smoke.sh` used in P2 and 2b; #1312 CLOSED |
| G1, G2 | P2 C3 S1; 2b boot lines (`GA10B cold bring-up complete`, pipelines built) |
| G3 MNIST | P2 C3 S24/S28/S31, ruling 4 (D2) |
| G4 sched on GPU (K 🟡) | P2 C3 S26 (D2) |
| G5 eviction on GPU (K 🟡) | 2b R1 |
| G7 | exemption E1; #1314 closed not planned |
| G10, G19 | exemption E2 |
| G11 | exemption E3 |
| G16 | exemption E7 (accepted); #1315 open |
| G17 weights from files | owner decision: #1253 does not block the sunset |
| G18 (K 🟡, not used by `slmos-kexec`) | no gap in parity-0 |
| G20 | embedded on both |
| C1 RCE HELLO/PING | P2 C4: captures succeed on nano-1 3/3, which needs HELLO; no `rcediag` line (D3) |
| C3 CHIP_ID | P2 C4 step 1, 3/3 |
| T2, T3, T4, T5 | #1309, #1310, #1311, #1187 CLOSED; P2 C5 0 FAT errors; 2b: the R1 and R3 deploys and R4's 5 transactions all report a clean fsck |
| T7 suite to the summary | 2b R4 10 of 10 |

K = ❌ or — rows (B7, B12, N2, G6, G8, G9, G13, C2, C4) are outside the first
clause; failures on them were ruled non-blocking (ruling 2, ruling 5).

## Phase 3 entry items

Already known: #1204 needs a per-row litmus timing diagnostic and kexec
reference captures on the same build (R4 (e) reports totals only: ms/row
18.024 UEFI vs 20.214 kexec at 1728 vs 1344 MHz, so per clock cycle the UEFI
arm is about 15 % slower, and no per-row data exists).

Found in this package:

- **P1. One post-fix boot of `production.bin` (53223cb4) with the GPU rows.**
  MNIST (`3 40`), `nvgpu cold check`, sched on the GPU, Qwen decode against
  53.0 tok/s, and `slm outcheck` (added by #1345). The only such numbers
  after the fix are in PR #1345's body, on its pre-merge head 4db9c811
  (decode 53.65-53.78 tok/s, outcheck 3/3), outside this package. No output
  check of the production GPU program has run inside Phase 2 or 2b; kexec
  removal makes that program the only SLM path on a default launch.
- **P2. jetson-nano-1.** No suite run, no `boot_test` count and no
  networking run on UEFI-direct in Phase 2 or 2b; its only UEFI evidence is
  3 camera boots, all warm resets from SD Linux, and on all 3 the RJ45
  failed (#1340, open). After removal nano-1 has no kexec fallback, so it
  needs a cold UEFI boot count, a usb0 check, and #1340 fixed or accepted.
- **P3. Live network tests never run in the hardware suite on either
  path.** On UEFI, `test_net_driver_registered` passes and the next line is
  `[ERROR] lwip_slm.c:1310: Failed to initialize network driver: rtl8168`
  (10 of 10 boots), after which 25 tests are `[IGNORE]`d ("network not
  initialized"). On kexec the same 25 are ignored behind #1273. The suite's
  green result therefore says nothing about networking; R3 is the only
  evidence. File the UEFI init failure in the test kernel, and note that
  #1273's entry never fails on UEFI (10 of 10 "listed, not failing"), so the
  merged list needs it removed or re-scoped when the kexec list is deleted.
- **P4. #1346** (`bulk send` after a failed send transmits 0 bytes and
  reports "sent"): open, found in R3 boot 2; boot-agnostic by the source
  (`bulk_xfer.c:789-792`), not measured on kexec.
- **P5. #1339** (`slm-xload.py` hang, 4 of 15): open; a host client fix.
- **P6. Lab path to SD Linux.** F11 + Down + Enter booted SLM-OS instead of
  SD Linux 2 of 14 times in R4, and #1329 (15 s off after an SD Linux
  poweroff) is open. Every UEFI deploy still goes through SD Linux, so this
  path is the lab's single point of failure once `slmos-kexec` is gone.
- **P7. Reference captures that die with kexec.** If any kexec baseline is
  still wanted (the #1204 captures, usb0 throughput and retransmit counts:
  usb0 rx shows 5433-6242 sender retransmits per 10 s on UEFI with no kexec
  number beside it, eviction's 311 vs 156 attempts), it has to be taken
  before removal.
- **P8. #1341** (csidiag `frame_id`): open; decide comment or behaviour.

## Caveats worth a dissent

- **D1. Gate (c) says "measured on both boards".** The suite, `boot_test`
  and networking were measured on jetson-nano-2 only; the owner's component
  bars set it up that way. The verdict line answers the parity-0 §1 bar on
  that design. Whether gate (c) may be ticked without nano-1 numbers is the
  owner's call (P2).
- **D2. Carried-forward GPU results predate the fix.** G3, G4, the operator
  library smokes and the Qwen decode figure were measured at 23786ed9; the
  fix rewrote the end of every v7 dispatch they use. The post-fix evidence in
  the package (R1's single GPU-served decision per boot, the suite, a
  tiny-model generation) makes a regression unlikely but does not measure
  those rows. A stricter reading would hold the verdict until P1 is run; it
  is one boot.
- **D3. Two sub-items have no direct capture:** `model load` (B13's second
  half; a path-agnostic shell command over the VFS, listed "not checked" in
  the Phase 2 verdict and not picked up by ruling 3) and `rcediag` (C1;
  implied by the successful captures).
- **D4. Several bar cells rest on hand-copied transcripts or log extracts**
  (R1's three cells, R3's `delivered=` / `accepted=`, R3.11's destination,
  R4's on-board hashes). Each was accepted by its critic on consistency
  checks, and none conflicts with a machine-written file; none can be
  confirmed independently.
- **D5. The kexec ❌ behind ruling 2 was not re-measured** for G6 (#1189)
  and C2/C4 (#1296) in either phase; only the RJ45 refusal was seen in this
  run.
- **D6. R2's generated text differs between arms** (UEFI GPU program 12
  bytes, kexec CPU 14 bytes). The session line shows `sampler=topkp` on a
  random-weight fixture, so a float difference can change the draw; it is
  not an output check and was not graded. P1's `slm outcheck` is the check.
