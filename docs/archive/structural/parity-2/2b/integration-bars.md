# Phase 2b integration: bar, rulings, inputs

Question for the integration critic: on the evidence below, does **parity
hold** for Jetson UEFI-direct against kexec (#1252, gate c)? Answer "parity
holds" or "parity does not hold", with a named list of blockers.

## Bar (parity-0 §1, unchanged)

> Parity holds when every capability that works under kexec works under
> UEFI-direct, and the UEFI known-failures list contains no entry that the
> kexec list doesn't.

`docs/archive/structural/parity-0.md` §1, §3 (matrix: K = kexec column,
U = UEFI column), §4 (exemptions E1-E7).

## Owner rulings after Phase 2 (recorded on #1252, issuecomment-7396093453)

1. #1338 (golden SLM tests failing on UEFI) is a blocker; session E covers
   it.
2. #1145 (G6 oplib smoke), #1341 (csidiag frame_id) and #1340 (nano-1 RJ45
   MSI) are **not** parity blockers: UEFI-only capabilities that kexec fails
   (#1189, #1296, the RJ45 -21 refusal). They stay open as bugs; #1145 is
   closed if E fixed it.
3. Re-verify: eviction on the GPU (G5), #1339 (`slm xload`, B13), the usb0
   transfer from the board, cold-boot networking, telemetryd, telnet.
4. The MNIST rows under `lua-admin` are accepted.
5. `slm gpu golden` is UEFI-only, not a parity item.
6. The C1-D2 clock caveat (the two paths run the CPUs at different clocks;
   litmus timing is report only) is accepted.
7. Hour 0: wait for E, build every image from post-E main. If E had not
   closed #1338, R4 would be skipped and the verdict would be "parity blocked
   on #1338". If E closed #1338 but not #1145 or #1292, R4 runs: #1145 is
   not a parity item, #1292 would stay a named intermittent.

Session E's result: PR #1345, merged as main 94f8d160; #1338, #1145 and
#1292 closed (check with read-only `gh issue view` / `gh pr view`). All
Phase 2b images are built from 94f8d160. R4's named intermittents are
therefore #1262 and #1284 only; a #1292 test failure counts as unlisted.

## Phase 2 results that passed (from `docs/archive/structural/parity-2/verdict.md`, images at 23786ed9)

- C2 boot reliability: 20/20 cold boots of `production.bin` to `slmos>`
  (critic r1 pass).
- C3 capability re-check, rows that passed: all boot lines, S2-S22, S25,
  S26, S29-S32, networking smoke 3/3, iperf3 (usb0 above the bar), Qwen
  decode 53.6-53.8 tok/s (baseline 53.0), restore.
- C4 camera on nano-1: steps 1, 2, 4, 5 on 3/3 boots, restore (step 3 is
  #1341, ruling 2).
- C5 deploy hygiene: 0 FAT errors; #1187 closed.
- C1 cells (b), (c), (d) (with a flag), restore; (a) failed on #1338
  (ruling 1; R4 re-runs C1).
- Phase 2 "not verified" items and where Phase 2b covers them: G5 -> R1;
  B13 -> R2; usb0 from-board bulk, networking on a power-cycle boot,
  telemetryd, telnet -> R3; `slm gpu golden` -> ruling 5; G3 MNIST -> ruling 4.

## Phase 2b components (bars written before the run)

R1-R3 bars: `docs/archive/structural/parity-2/2b/checklists.md` (committed
be0d04d1, Amendment 1 14553c2c). R4 bar (owner's cells):

- (a) UEFI: on every UEFI boot the summary is reached, no halt, and every
  failure is on the UEFI known list or a named intermittent (#1262, #1284).
- (b) kexec, same rule against the kexec list; reference only.
- (c) `path=program` on all 10 UEFI boots.
- (d) UEFI failures <= kexec failures + 2 per intermittent; flag 2+ vs 0.
- (e) #1204 litmus timing, report only, with the clock caveat.
- (a), (c), (d) failing is a parity blocker.

Component tables and critic rounds:

| Component | Tables | Critic rounds |
|---|---|---|
| R1 eviction on the GPU (G5) | `2b/R1/tables.md` | `2b/R1/critic-r1.md` |
| R2 #1339 `slm xload` (B13) | `2b/R2/tables.md` | `2b/R2/critic-r1.md` |
| R3 networking, 2 cold boots | `2b/R3/tables.md` | `2b/R3/critic-r1.md`, `critic-r2.md` |
| R4 suite re-run, 10 + 10 | `2b/R4/tables.md` | `2b/R4/critic-r1.md`, `critic-r2.md` |

Images: `2b/images/build-summary.txt`. Known-failure lists:
`scripts/hw-suite/known-failures-jetson-uefi-1109-1231.txt`,
`scripts/hw-suite/known-failures-jetson-1109.txt`.
