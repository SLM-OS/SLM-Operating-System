# Parity-2: verdict (final, after integration critic round 2)

Run: kexec-sunset Phase 2, Jetson UEFI-direct parity, #1252 gate (c),
2026-12-02/03. Images built at main 23786ed9; `production.bin` reads
`23786ed9`, `sshd.bin` and `test.bin` report `23786ed9-dirty` (untracked
run-log Markdown at build time, `images/PROVENANCE.md`). `test.elf`'s
board-side sha256 and the `slmos-kexec` command line were not saved; the
kexec arm's identity is the banner stamp `20261203070353`. Bars:
`integration-bars.md` (component bars set by the owner in Hour 0) and
`docs/archive/structural/parity-0.md` §1, §3, §4.

## Verdict

**Parity does not hold** under the run's bars. Named blockers:

| # | Component / cell | Evidence | Issue |
|---|---|---|---|
| 1 | C1 (a): 2 of 10 UEFI suite boots have a failure neither listed nor a named intermittent (`test_golden_ffi_first_token` uefi-07, `test_golden_greedy_logits` uefi-09); uefi-02's `test_golden_first_step_logits` is the named #1292 | `C1/critic-r1.md`, `C1/tables.md` | #1338 |
| 2 | C3 S23 (matrix G6): boot 1's first `nvgpu oplib smoke 0` FAIL (output all 0xcafe), PASS on resend | `C3/critic-r1.md` | #1145 |
| 3 | C4 step 3: second `csidiag` reads `frame_id=2` like the first on 3/3 boots (pre-run expectation: a new frame_id); every capture succeeds | `C4/critic-r1.md` | #1341 |

Open items the owner rules on (failed in the run, not counted above):

| # | Item | Evidence | Kexec column (parity-0 §3) |
|---|---|---|---|
| 4 | C3 S27 (matrix G5), eviction Q-net on the GPU: `Models: stubs`, `GPU dispatch: attempts 0, ok 0` on 2/2 boots. The C3 critic graded it FAIL, data for `production.bin` and method for G5: the image is built without `EVICTION_MODELS=ON`, which policy-driven eviction dispatch needs (`kernel/src/help.c:1183-1185`). The orchestrator classed it method and built no new image (images are fixed at Step 0). The eviction pipeline itself passed `nvgpu cold check` 4 times. Needs 2 boots of a 23786ed9 + `EVICTION_MODELS=ON` image | `C3/critic-r1.md` | 🟡 (#1094) |
| 5 | RJ45 (matrix N2): registered at 941 Mbit/s on nano-2 (C3 boots 3-5), but on nano-1 `pcie-c8: cold bring-up stopped at msi ... rc=-35` on 3/3 C4 boots, both on warm resets from SD Linux. Outside C4's bar | `C4/boot-0N.txt`, integration critic 3c | ❌ (refused -21) |

Each component stopped at its first data failure, as the run's rules
require.

## Component results

| Component | Verdict | Critic rounds |
|---|---|---|
| C1 suite, 10 UEFI + 10 kexec on nano-2 | failed, cell (a) data; (b), (c), (d) with a flag, restore pass | 1 |
| C2 boot_test N=20, production | passed (20/20 cold boots to `slmos>`) | 1 |
| C3 capability re-check, 5 boots | failed, S23 data; S27 open (item 4); method items unresolved | 1 |
| C4 camera, 3 boots on nano-1 | failed, step 3 data; steps 1, 2, 4, 5 and restore pass | 1 |
| C5 ESP/FAT hygiene | passed; #1187 closed | 2 |

C1 note: 11 UEFI power-ups gave 10 suite boots; the first (`uefi-01.txt`)
was silent after a 15 s power cycle following an SD Linux poweroff (#1329)
and was recovered with 45 s off. C1 (d): by test, no golden test exceeds
kexec + 2 (#1292 1/0); by suite, golden failures are 3 of 10 UEFI against
0 of 10 kexec (flagged for a follow-up measurement).

## Findings on the owner's questions

1. **Blockers 2 and 3 are capabilities that do not work under kexec**
   (parity-0 §3: G6 ❌ #1189; C2/C4 ❌ #1296). Under parity-0 §1 ("every
   capability that works under kexec works under UEFI-direct") neither would
   be a parity gap. Neither was re-measured under kexec in this run. Item 5
   (N2) is in the same class. Item 4 (G5, 🟡) and B13 are not.
   parity-0 §1's list half holds: both known-failures lists hold the same 12
   entries.
2. **Blocker 1 runs the same mechanism as blocker 2.** Verified in source:
   the golden tests open `Session::open` (`ForwardPath::PerOp`,
   `runtime/src/slm/session.rs:281`) and call `forward_one`
   (`runtime/src/slm/golden.rs:518-540`). None calls `choose_path`, so
   **neither arm runs the GPU program**. On UEFI the operator library is
   staged on the cold channel, so per-op ops (RMSNorm, GQA) dispatch on the
   GPU through the operator library; on kexec it is unstaged and every op
   falls back to the CPU. The golden failures are therefore on matrix row
   G6's path, the one #1145 is about, and #1338, #1292 and #1145 may be one
   defect (hypothesis: consistent with the captures, not shown by them).
   `slm launch` on UEFI picks Program or Cpu, never PerOp
   (`session.rs:362-376`), so C3's production Qwen runs did not use this
   path. (The run log's earlier reading, that the golden tests run the GPU
   program on UEFI, was wrong: the banner it rested on is the model-load
   message.)
3. **Blocker 3's expectation rests on a comment older than the restream
   code.** The `cmd_csidiag` comment ("frame_id increments on back-to-back
   csidiag runs") dates from 2026-05-14; the session restream (a capture
   after an earlier capture restarts the stream) came with #1299
   (2026-11-30). Every `csidiag` capture reads `frame_id=2` (6 of 6: three
   after a full bring-up, three after a logged restart); the Lua run's first
   capture after its restart reads 4 on 3 of 3 boots, and the counter then
   advances (4, 6, ..., 42). The counter restarts with the stream. Comment
   or behaviour: #1341.

## Not verified in this run

U = ✅ rows with no PASS here: G5 (item 4); B13 (`slm xload` clean on 1 of
2 boots, `model load` not checked); usb0 from-board bulk (the leg left on
eth0); networking on a power-cycle boot (smoke and iperf3 ran on warm
session-image reboots, so C3's "5 cold boots" were 2 cold + 3 warm, the
orchestrator's brief's error); `telemetryd` and the telnet client/`telnetd`
control; `slm gpu golden` (not built into the images). G3 MNIST met its
expected literal 6/6 under `lua-admin` (the checklist's `lua -e` cannot
call the admin-only function): owner ruling. C4's shell outputs are
transcript extracts, accepted by its critic on consistency checks.

## Report figures

- Qwen decode (C3, production, GPU program, greedy, 256 tokens): 53.750 /
  53.752 / 53.747 (boot 1), 53.665 / 53.648 / 53.647 (boot 2) tok/s;
  baseline 53.0, flag < 47.7: none flagged. Speed only: no output check of
  the production GPU program ran.
- iperf3 medians from test-pc (C3, `sshd.bin`, boots 3/4/5, warm reboots):
  usb0 rx 316.75 / 307.13 / 309.78, tx 326.91 / 326.62 / 326.49 Mbit/s (bar
  275.6 / 294.1, 0.9 x the #1333 cold-boot baseline); eth0 rx 941.3, tx
  940.4 on all three.
- C1 (e) #1204 litmus: scale 10, 187 rows both paths, ms/row median UEFI
  18.110 vs kexec 20.187 (ratio 0.897), at unequal CPU clocks (UEFI 1728
  MHz, kexec 1344 MHz); report only, commented on #1204.
- #1329: 3 power-ups after an SD Linux poweroff: 15 s off silent once and
  booted once (nano-2); 52 s off booted (nano-1).
- #1187: 16 invocations, 10 writes, 26 `fsck.vfat -n` runs, 0 FAT errors
  (26 exit statuses; no fsck text on record), 0 exit 5. Closed.

## Issues filed in the run

#1338 (golden SLM tests, blocker), #1339 (slm-xload.py hang), #1340
(nano-1 C8 MSI rc=-35), #1341 (csidiag frame_id). #1145 raised P3 -> P1.
Comments: #1292, #1329, #1204, #1160, #1145, #1187 (closed).
