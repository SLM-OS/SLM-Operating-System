# Parity-2: proposed verdict (for the integration critic)

Run: kexec-sunset Phase 2, Jetson UEFI-direct parity, #1252 gate (c),
2026-12-02/03, images from main 23786ed9 (`images/PROVENANCE.md`). Bars:
`integration-bars.md` (the run's component bars, as set by the user in Hour
0) and `docs/archive/structural/parity-0.md` §1 (overall bar), §3 (matrix),
§4 (exemptions E1-E7).

## Proposed verdict

**Parity does not hold** under the run's bars. Named blockers:

| # | Component / cell | Evidence | Issue |
|---|---|---|---|
| 1 | C1 (a): 2 of 10 UEFI suite boots have a failure neither on the UEFI list nor a named intermittent (`test_golden_ffi_first_token` uefi-07, `test_golden_greedy_logits` uefi-09); a third golden failure on uefi-02 is the named #1292 | `C1/critic-r1.md`, `C1/tables.md` | #1338 |
| 2 | C3 S23 (matrix row G6): first `nvgpu oplib smoke 0` of boot 1 FAIL (output all 0xcafe), PASS on resend | `C3/critic-r1.md` | #1145 |
| 3 | C4 step 3: second `csidiag` reads `frame_id=2` like the first on 3/3 boots (pre-run expectation: a new frame_id); capture itself succeeds | `C4/critic-r1.md` | #1341 |

Each component stopped at its first data failure (no further rounds), as the
run's rules require.

## Component results

| Component | Verdict | Critic rounds | Files |
|---|---|---|---|
| C1 suite, 10 UEFI + 10 kexec on nano-2 | failed, cell (a) data | 1 | `C1/` |
| C2 boot_test N=20 production | passed | 1 | `C2/` |
| C3 capability re-check, 5 boots | failed, S23 data; 5 method items unresolved | 1 | `C3/` |
| C4 camera, 3 boots on nano-1 | failed, step 3 data | 1 | `C4/` |
| C5 ESP/FAT hygiene | passed (0 FAT errors in 26 fsck; #1187 closed) | 2 | `C5/` |

## Questions the orchestrator puts to the user (not decided in the run)

1. Blockers 2 and 3 are capabilities that do **not** work under kexec
   (G6 ❌ under kexec per parity-0 §3 / #1189; camera capture fails under
   kexec, #1296). Under parity-0 §1's bar ("every capability that works
   under kexec works under UEFI-direct") neither would be a parity gap; they
   are blockers only because the run's C3/C4 bars count every U=✅ row /
   every pre-run expectation.
2. Blocker 1: the critic read the banner lines as showing the golden tests
   run the GPU program under UEFI and the CPU forward path under kexec, so
   the arms are not exercising the same code there. Not verified.
3. Blocker 3's expectation came from a source comment
   (`kernel/src/shell_sys.c`, `cmd_csidiag`) that predates the #1235
   restream; whether the counter or the comment is wrong is open (#1341).

## Report-only items

- Qwen decode (C3, production, GPU program, greedy 256 tokens): 53.750 /
  53.752 / 53.747 (boot 1), 53.665 / 53.648 / 53.647 (boot 2) tok/s;
  baseline 53.0, flag < 47.7: none flagged.
- usb0 iperf3 medians (C3, sshd image, boots 3/4/5): rx 316.75 / 307.13 /
  309.78, tx 326.91 / 326.62 / 326.49 Mbit/s (bar rx >= 275.6, tx >= 294.1);
  eth0 941.3 rx / 940.4 tx all boots.
- C1 (d) intermittent table and the (e) #1204 litmus table: `C1/tables.md`,
  `C1/critic-r1.md`.
- #1329: 3 power-ups after an SD Linux poweroff (C5 table): 15 s off silent
  once and booted once (nano-2); 52 s off booted (nano-1).
- #1187: 16 invocations, 10 writes, 26 fsck, 0 FAT errors, 0 exit 5.

## Issues filed in the run

#1338 (golden SLM tests, blocker), #1339 (slm-xload.py hang), #1340
(nano-1 C8 MSI rc=-35, RJ45 not registered), #1341 (csidiag frame_id).
#1145 raised P3 -> P1. Comments: #1292, #1329, #1204, #1160, #1145, #1187
(closed).
