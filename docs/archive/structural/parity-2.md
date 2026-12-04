# Kexec sunset, Phase 2: Jetson UEFI-direct parity gauntlet (#1252, gate c)

Run log, started 2026-12-02 22:45 PST. A measurement run, not a build: no
code changes, no fixes; every defect is filed, not fixed. Verdict goes on
#1252: "parity holds" or a named list of blockers. Phase 3 (removing kexec)
starts only on "parity holds".

Background: `docs/archive/structural/parity-0.md` (matrix, bar, exemptions
E1-E7, user decisions on #1252, 2026-12-02).

> **Bar (parity-0 §1).** Parity holds when every capability that works under
> kexec works under UEFI-direct, and the UEFI known-failures list contains no
> entry that the kexec list doesn't.

Roles: orchestrator (Opus) schedules the lab and holds the claims; one
builder (Opus) per component runs the measurements; one blind critic (Fable)
per component grades them from the raw captures only, at most 3 rounds.
Integration critic (Fable, blind) judges the whole package at the end.

## Verdict

> Superseded by Phase 2b (below, "Phase 2b verdict"): **parity holds**
> (2026-12-04).

**Parity does not hold** (2026-12-03). Blockers under the run's bars:
**#1338** (C1 (a), golden SLM tests on UEFI), **#1145** (C3 S23, G6
operator-library smoke), **#1341** (C4 step 3, csidiag frame_id). Owner-ruled
open items: S27 / G5 eviction Q-net on the GPU (image without
`EVICTION_MODELS=ON`), N2 RJ45 failing 3/3 on nano-1 (#1340). Full text,
findings, not-verified list and figures: `parity-2/verdict.md`. Phase 3
does not start.

## Progress

| Component | State | Critic round | Cells passed / failed | Open fixes | Issues filed |
|---|---|---|---|---|---|
| C1 suite UEFI vs kexec | **FAILED** (cell a, data): blocker #1338 | 1 | b, c, d (flag), restore, method pass; **a fail**; e report-only (text fixes noted) | none (stopped on a data failure) | #1338 (blocker); #1292, #1329, #1204 commented |
| C2 boot reliability | **PASSED** | 1 | reach 20/20 pass; #1329 record pass | none | #1160 commented (echo garble) |
| C3 capability re-check | **FAILED** (S23 / G6 oplib smoke 0, data): blocker #1145 | 1 | all boot lines, S2-S22, S25, S26, S29-S32, smoke 3/3, iperf3 (usb0 above the bar), Qwen 53.6-53.8, restore pass; **S23 fail (data)**; S27, MNIST command, xload, bulk usb0-from-board, cold-boot layout fail (method), unresolved | none (stopped on a data failure) | #1339; #1145 raised P1 (blocker) |
| C4 camera (nano-1) | **FAILED** (step 3 second `csidiag` frame_id, data): #1341 | 1 | steps 1, 2, 4, 5 on 3/3 boots, restore pass; **step 3 fail (data)** 3/3; shell-output provenance accepted with caveat | none (stopped on a data failure) | #1340 (nano-1 RJ45 MSI rc=-35); #1341 (frame_id) |
| C5 deploy hygiene | **PASSED**: #1187 commented and closed | 2 | FAT errors 0 (26 fsck), exit 5 0, completeness x2, #1329 table pass; r1 wording fails fixed in r2 | none | #1187 closed |
| Integration | **done**: verdict "parity does not hold" supported; corrections applied | 2 | r1: 1a-1d, 1f, 2a-2e, 3a, 3b, 3d, 5, 6 pass; 1e (S27 unnamed), 3c (N2 nano-1) fail on the draft; r2: corrections in, one figure fixed | none | - |

## Hour 0

| Check | Result |
|---|---|
| Scheduled check-in (CronCreate one-shot, set 22:45 for 22:50) | arrived 23:02:21 PST: fires only when the session is idle (was busy 22:45-23:02) |
| Trigger delete (CronDelete) | a 23:07 test trigger cancelled, did not fire |
| Critic model | Fable starts (`claude-fable-5-2`), test agent 22:47 |
| labctl, gh, ssh (test-pc), Agent | first use OK; destructive labctl and Jetson ssh/scp first used by the C1 builder |

## Step 0

| Item | Result |
|---|---|
| #1333 (#1318 usb0 fix) | `make test` (QEMU ARM64) PASS on head a4bc454e; squash-merged as **23786ed9** (2026-12-02 22:55 PST) |
| #1318 | closed by #1333 ("Fixes"); verification comment added |
| #1252 task list | #1315 (E7) and #1316 (E6) were already removed by the 2026-12-02 decision edit; no change needed |
| Issue: launch-test fixture, non-zero weights + reference check | **#1336** (P2) |
| Issue: xHCI interrupt-driven completions | **#1337** (P2); linked from #1334 |
| Images | built once from main 23786ed9, table below |

### Images

All from main **23786ed9**, built one after another in one worktree, copied
to `~/slmos-ref/derivatives/parity-2/images/` (build logs there too).

| Name | Build | File | sha256 (16) | Used by |
|---|---|---|---|---|
| production | `make kernel PLATFORM=JETSON_ORIN_NANO` | `production.bin` (PE) | `d4f4b91589f93531` | C2, C3 boots 1-2, C4 |
| production ELF | same build | `production.elf` | `afec3f34b185e6bb` | recorded only (no component kexecs the production image) |
| production NET_SSHD | `make kernel PLATFORM=JETSON_ORIN_NANO NET_SSHD=ON` | `sshd.bin` | `3d2c48c8f939d1b4` | C3 boots 3-5 (smoke, iperf3, RNG and `/boot/models` re-check) |
| SASS test kernel | `make oplib-shaders`, then `make kernel-test PLATFORM=JETSON_ORIN_NANO` | `test.bin` (PE) | `4581a0ec85cfa507` | C1 UEFI arm |
| SASS test kernel, kexec ELF | same build | `test.elf` | `11f2189fb8c39883` | C1 kexec arm |

Every PE image embeds the same operator library (308,520 B payload,
307,456 B SASS, per the build logs). `sshd.elf` is `436b0caded78f3c2`. Full
hashes: `images/build-summary.txt`.

The brief's "kexec ELF of the same commit" is the test kernel's ELF: C1's
kexec arm boots the suite, so it must be the same build as the UEFI arm's
`test.bin`. The production ELF is recorded for completeness.

## Settled before fan-out

Decided by the user in Hour 0 (2026-12-02):

1. **C1 bar replaced** (below): the named intermittents are #1262, #1284,
   #1292; a boot whose only unlisted failures are named intermittents passes
   (a) and is recorded as "pass (a), intermittent: <test>/<issue>".
2. **#1204** is not a parity cell: new report-only cell C1(e), the litmus
   ms-per-row table, commented on #1204.
3. **A fourth image**, production + `NET_SSHD=ON`, for C3's networking smoke
   (all 12 checks) and iperf3 rows only.
4. **C3 layout**: 5 cold boots, boots 1-2 production (every row but smoke and
   iperf3; Qwen tok/s from these), boots 3-5 NET_SSHD (smoke + iperf3 once per
   boot; RNG line and `/boot/models` also on boot 3).

Settled by the orchestrator (no user decision needed):

5. "Every listed intermittent" (C1 d) = the entries the lists mark as
   intermittent: `test_slm_uptime_us` (#1124), plus the three named ones.
6. C1's UEFI arm boots `test.bin` installed as `SLMOS.efi` (replacing deploy
   with backup, `BOOT=none`), so each UEFI suite boot is a plain cold
   `power_cycle`; the kexec arm reaches SD Linux by F11 and runs
   `slmos-kexec /root/slmos-parity2-test.elf` (leaves `/root/slmos.elf`
   alone). Restored at the end of C1.
7. C2 and C3 boots 1-2 use `production.bin` installed as `SLMOS.efi` (one
   replacing deploy); C3 boots 3-5 boot `sshd.bin` as a session image
   (`--session`, one deploy per boot); final restore after C3.
8. Qwen baseline: the latest documented UEFI figure, **53.0 tok/s** decode
   (p1-p3, greedy, 256 tokens, `docs/design/slm-gpu-program.md:73-75`, after
   #1178). Flag below **47.7 tok/s** (a >10 % drop).
9. usb0 baseline: #1333's after-table, UEFI-direct f75c6cc6, rx **306.2**,
   tx **326.8** Mbit/s (medians of 3 x 10 s, test-pc wired). Bar: rx >= 275.6,
   tx >= 294.1.
10. Evidence: summaries and classify output in
    `docs/archive/structural/parity-2/<component>/`; full serial captures from
    power-on in `~/slmos-ref/derivatives/parity-2/<component>/`, cited by path.
12. C4 "a capture" and "csidiag": the shell's only capture command is
    `csidiag` (it calls `camera_open("imx219-0")`; `kernel/src/shell.c` has
    `imx219`, `nvcsi`, `rcediag`, `csidiag`, `camstate` for the camera), so
    step 2 is the first `csidiag` after `imx219` (the order that failed with
    status=14 before #1235) and step 3 a second, back-to-back `csidiag`. The
    Lua steps use scripts embedded in the image (`kernel/src/demo_scripts.S`).
11. #1329 and C5 tallies are kept across every component by each builder
    (`power-ups.tsv`, `esp-transactions.tsv` in its summary dir) and
    aggregated by C5.

## Component bars

### C1. Jetson test suite, UEFI vs kexec (jetson-nano-2)

10 UEFI-direct and 10 kexec suite boots of the Step 0 test kernel,
interleaved (UEFI, kexec, UEFI, ...); `classify.sh` on each against the
matching list (`known-failures-jetson-uefi-1109-1231.txt`,
`known-failures-jetson-1109.txt`). "Named intermittents": #1262, #1284, #1292
(their tests are on neither list).

- (a) 10/10 UEFI boots reach Test Suite Summary with no halt, and every
  failure is on the UEFI list or a named intermittent. classify exits 1 on a
  named intermittent: read its output and record "pass (a), intermittent:
  <test>/<issue>". Any other unlisted failure fails (a).
- (b) The same rule for the kexec boots against the kexec list. Reference
  only: reported, does not fail parity.
- (c) `[slm-launch-path]` shows `path=program` on all 10 UEFI boots.
- (d) For each named intermittent and every intermittent on the lists: UEFI
  failures <= kexec failures + 2, in 10 boots each; both columns in one
  table. A test with UEFI >= 2 and kexec 0 passes (d) but is flagged for a
  follow-up measurement.
- (e) #1204, report only: every `coherency litmus scale N: R rows in X ms`
  line on both arms; per scale, median / min / max of X/R per path and the
  UEFI/kexec ratio of medians; note if R differs; note that totals mix
  same- and cross-cluster rows, so the ratio understates #1204's gap.
  Commented on #1204.

Neither list is edited during the run. A failure of (a), (c) or (d) is a
parity blocker: filed with the captures, not fixed.

### C2. Boot reliability (jetson-nano-2)

`boot_test`, cold power-on, `production.bin` as `SLMOS.efi` (UEFI-direct,
the board's default entry), N = 20, at most 3 runs per call (run 1 by hand
with the `kernel status` sha check).
- Bar: 20/20 reach `slmos>`.
- Every power-up that follows an OS poweroff is recorded with its off time
  (#1329 evidence).

### C3. Capability re-check (jetson-nano-2, UEFI-direct)

Every parity-0 matrix row with U = ✅, on 5 cold boots as settled above
(each row on at least 2 boots). Each row's check (command and expected line
or number) is written and committed **before** the run. Rows at least: 6 CPUs
online; HW preemption; EMC floor; fan; BPMP; RNG (`efi_rng=32B`, no WARN);
`usertest`, `mmaptest`, `userelf`; `/boot/models` listing; `slm launch` of
the real Qwen model on the GPU program (tok/s against 53.0, flag < 47.7);
MNIST GPU pipeline; `gpu use sched on`; eviction Q-net on the GPU;
`nvgpu oplib` smoke; `nvgpu cold recover`; networking smoke (#1312) 3 times
with usb0 and eth0 iperf3 from test-pc, usb0 >= 90 % of #1333's after-table
both directions.
- Bar: every row passes on every boot it runs on. A failing row is a parity
  blocker unless parity-0 §4 exempts it.

### C4. Camera (jetson-nano-1)

UEFI-direct through the #1311 loop (session image, counted BootNext hook);
no BootOrder change. 3 boots, each: IMX219 CHIP_ID, a capture, `csidiag`,
the Lua capture, the MNIST camera demo.
- Bar: 3/3 boots, every step passes.
- nano-1 restored exactly: `--check` before and after, hook disarmed.

### C5. Deploy hygiene (whole run)

Every ESP transaction counted: fsck before and after, every exit 5
(`ESP_NOT_PRESENT`, #1328) and whether its retry passed.
- Bar: 0 FAT errors. Met: totals commented on #1187 and #1187 closed. Not
  met: evidence attached, #1187 stays open.

## Rounds

_(one entry per builder and critic round, newest last)_

**C1 builder r1** (23:07-01:29). 20 suite captures (UEFI 1r-10, kexec
1-10) + one silent power-up (`uefi-01.txt`, #1329). Builder's counts: UEFI
10/10 to summary, 0 halts; 7 boots only listed failures, 3 boots one extra
golden failure each (uefi-02 `test_golden_first_step_logits` #1292,
uefi-07 `test_golden_ffi_first_token`, uefi-09 `test_golden_greedy_logits`);
kexec 10/10, 0 halts, the 10 listed failures each, classify exit 0;
path=program 20/20 lines; litmus scale 10, 187 rows both paths, ms/row
median UEFI 18.110 vs kexec 20.187 (ratio 0.897). The two non-named golden
failures were commented on #1292 instead of filed (builder's deviation 3).
Banner `23786ed9-dirty` explained in `images/PROVENANCE.md` (untracked
run-log Markdown at build time; 11309805 adds only those two files).

**C1 critic r1** (Fable, `C1/critic-r1.md`). Recounted every cell from the
raw captures (re-ran classify; cross-checked per-suite tallies against the
summary totals, so no failure hid in interleaved lines). (a) **FAIL, data**:
uefi-07 `test_golden_ffi_first_token` (`uefi-07.txt:10457-10460`) and
uefi-09 `test_golden_greedy_logits` (`uefi-09.txt:10460-10463`) are neither
listed nor named; 7 clean, 1 "pass (a), intermittent:
test_golden_first_step_logits/#1292", 2 fail. (b) PASS (10/10, all listed,
exit 0). (c) PASS (20/20 `path=program`). (d) PASS with follow-up flag
(#1124 0/0, #1262 0/0, #1284 0/0, #1292 1/0; golden suite as a whole 3/10
UEFI vs 0/10 kexec; the arms run different forward paths there: UEFI prints
"GPU program is built at `slm launch`", kexec "forward path stays on CPU").
(e) numbers reproduce; text fixes: clocks differ (UEFI 1728 MHz NDIV 135,
kexec 1344 MHz NDIV 105), so the ratio is not at equal clock, and the
"understates" sentence is unsupported. Same build and method PASS (banner
stamp 20261203070353 unique to test.bin/test.elf); fix asked: save the
board-side `sha256sum` and `slmos-kexec` transcript (not saved). Restore PASS.

**C1 verdict: failed on cell (a), data** (rule: a bar cell failing on real
data ends the component; no round 2). Blocker filed: **#1338** (golden SLM
tests 3/10 UEFI vs 0/10 kexec). #1292 cross-linked; the (e) table, with the
critic's clock caveat, commented on #1204.

**C2 builder r1** (01:31-01:58). `production.bin` deployed as `SLMOS.efi`
(`esp: ... sha256=d4f4b91589f93531`, backup `e639471193f089e7`, fsck clean
both sides). Run 1 by hand after an SD Linux `systemctl poweroff` (ping
stopped 09:30:52Z, cut ~7 s later, 15 s off): booted, `slmos>` 43.9 s. Runs
2-20: seven `boot_test` calls (3,3,3,3,3,3,1), all PASS, 41.9-44.1 s.
labctl refused `output_dir` under `~/slmos-ref` (allowed:
`/var/lib/labctl/output`); files copied to `C2/bt-call1..7/`. `kernel
status` echoed as `kusoel status` (commented on #1160).

**C2 critic r1** (Fable, `C2/critic-r1.md`): both cells **PASS**. Recount
from raw: 20 captures, all cold (`Boot-mode : Coldboot`, `rst_source: 0x0`),
production banner/stamp 20/20, `Boot source: UEFI-direct` 20/20, `slmos>`
20/20, 0 `[ERROR]/[FAIL]/[WARN]/panic`; the 19 copies are byte-identical to
labctl's output dirs, which hold exactly 19 files (no hidden re-run). Gap
noted, not blocking: run 1's poweroff/ping/cut times exist only in the
builder's record.

**C2 verdict: passed** (round 1).

**C3 builder r1** (02:00-03:12). 5 boots (1-2 production via
`boot_test(runs=1)`, 3-5 sshd session images), restore, board off. Builder's
numbers: Qwen decode boot 1 53.750/53.752/53.747, boot 2 53.665/53.648/53.647
tok/s (TTFT 70-71 ms, EMC 3199 / GPC 1020, 0 drops); usb0 medians rx
316.8/307.1/309.8, tx 326.9/326.6/326.5; eth0 941.3 / 940.4; smoke 12/12 PASS
on boots 3-5; bulk 1 GiB usb0 to-board 27.4 s (313 Mbit/s), eth0 9.14 s.
Deviations the builder reported: MNIST rows run with `lua-admin -e`
(`slm.gpu_run_mnist` is admin-only; `lua -e` gives a nil call); boots 1-2
powered by `boot_test(runs=1)`; one command per send; S26 bench prints no
winner line (sched stats ok 1934 / 245); **S27 `eviction stats` shows
`Models: stubs`, GPU dispatch attempts 0 on both boots**; S23 boot 1 first
`nvgpu oplib smoke 0` FAIL (out[0]=0xfe), resend PASS (commented on
#1145); smoke boot 3 first run failed its iperf3 checks (wrapper not
executable), rerun kept beside it; xload boot 4 script hang after a
successful load (filed #1339); bulk from-board can't pick usb0 (eth0 is the
default route), so usb0 from-board bulk was not measured. 6 ESP
transactions, all clean; after-check identical to C1's before-check.

**C3 critic r1** (Fable, `C3/critic-r1.md`). Recomputed Qwen (53.750 /
53.752 / 53.747; 53.665 / 53.648 / 53.647, none flagged), usb0 medians rx
316.75 / 307.13 / 309.78, tx 326.91 / 326.62 / 326.49 (above 275.6 / 294.1),
eth0 941.3 / 940.4: all match. Checklist commit 07:22Z precedes the first
capture 10:00Z; original rows unchanged. PASS: boot lines on 5 boots
(incl. `efi_rng=32B`, no RNG WARN), S2-S22, S25, S26 (sched ok 1934 / 245),
S29-S32, `nvgpu cold recover`, N1, N2, smoke 3/3 with 12/12, iperf3,
restore. FAIL:
- S23 `nvgpu oplib smoke` (G6): **data** on boot 1 (`boot-01.txt:2156`
  op_kind=0 FAIL, output all 0xcafe; PASS only on resend `:2211`); boot 2
  lines truncated (evidence). #1145, not in E1-E7.
- S27 eviction Q-net on the GPU (G5): `Models: stubs`, GPU dispatch attempts
  0 on both boots (`boot-01.txt:2401,2410`, `boot-02.txt:2299,2308`); the
  production image lacks `EVICTION_MODELS=ON`, which policy dispatch needs.
- S24/S28/S31 MNIST: checklist's `lua -e` errors (admin-only function);
  `lua-admin -e` gave `3 40` six times (method).
- N3b xload (B13): one clean boot of two (method).
- N4b bulk usb0 from board: not measured (left on eth0) (method).
- Layout: boots 3-5 were warm reboots from SD Linux (`rst_source: 0xb`), not
  cold power-ons (method).
- Omitted without a valid reason: N3 telemetryd / telnet client / telnetd
  control; B13 `model load`. G13 golden unverified (not in the image).

**Orchestrator on S27:** classed as method, not data. Policy-driven eviction
GPU dispatch needs `EVICTION_MODELS=ON` on both boot paths
(`kernel/src/help.c:1183-1185`), and the production build has it off on
both, so the checklist expected an output this image cannot produce; the
eviction pipeline itself ran on the GPU (`nvgpu cold check` eviction PASS,
4 times). Not filed.

**C3 verdict: failed on S23 (G6), data.** Blocker: **#1145** (raised P3 →
P1, commented). The method items above are left unresolved (the rule stops
the component at a data failure); they are listed for the integration
critic. jetson-nano-2 claim released 03:26 (board restored and off).

**C4 builder r1** (03:17-03:42, jetson-nano-1). 3 session-image boots
(warm resets from SD Linux: deploy script for boot 1, #1311 hook armed for
2 for boots 2-3), `kernel status` build 20261203065925 sha 23786ed9 on
each. Builder's observations: `imx219` CHIP_ID 0x0219 3/3; first `csidiag`
`CAPTURE SUCCESS — 1640x1232 T_R16` 3/3; second `csidiag` restream SUCCESS
3/3 but `frame_id=2` both times (checklist expected a different frame_id;
the stream restarts at frame 2); `camera_metrics.lua` 20/20 success, frame
ids monotonic, 3/3; MNIST demo `Predicted digit: 6` + `Demo Complete` 3/3
(dark scene). Deviations: boot 2 powered by `systemctl poweroff` + 45 s
off instead of `power_cycle` (#1329 precaution); boot 3's first
`serial_capture` errored, the retry missed only the first MB1/MB2 pass;
shell replies were saved from the builder's own transcript by a script
after a Bash append was blocked. Filed #1340: on nano-1 the PCIe C8 cold
bring-up stops at MSI (`rc=-35`) on every boot and the RJ45 is not
registered (nano-2 never shows it). Not filed: a garbled
`WARNING: core/hsp/...` firmware line on every first `csidiag`. Restore:
`--check` and loop `status` identical before and after; 4 ESP transactions
clean; 5 power-ups, none silent.

**C4 critic r1** (Fable, `C4/critic-r1.md`). Recomputed equal to the
builder's tables, line numbers included. Checklist committed 07:12:45Z,
unchanged, first capture 11:20Z. PASS: banner / `kernel status` 23786ed9 and
deploy `sha256=d4f4b91589f93531` on 3/3; step 1 CHIP_ID, step 2 csidiag,
step 4 Lua capture (20/20 b2b, `metrics end ok=yes captures=51 success=51`),
step 5 MNIST demo, 3/3 each; restore. **FAIL (data): step 3**, the
pre-run expectation "frame_id differs from step 2's" is not met on 3/3
(`frame_id=2` both runs; the second run restreams, `plan=2`, with a
different `sof_ts`). No re-capture would change it. Provenance caveat (no
cell failed on it): `boot-0N-shell.txt` were extracted from the builder's
transcript, not saved by labctl; the critic accepted them on internal
consistency (line counts, RCE timestamps within 0.3 s of the headers,
`tx=0x1`/`model_id=1` per boot) but cannot prove no send is missing.

**Orchestrator on step 3:** the checklist's expectation came from the
comment in `cmd_csidiag` (`kernel/src/shell_sys.c`, "frame_id increments on
back-to-back csidiag runs"), which predates the #1235 session restream.
Filed as #1341 (P3, comment-or-counter, which is intended not established).

**C4 verdict: failed on step 3, data.** Blocker as recorded: **#1341**.
jetson-nano-1 claim released 03:47 (board off, relay open).

**C5 builder r1** (03:45-03:47, no lab). 16 deploy-script invocations
recounted from raw (nano-2 12, nano-1 4): 10 writes, 6 `--check`, 26
`fsck.vfat -n` runs, 0 FAT errors, 0 non-zero exits, 0 exit 5, 0 retries,
0 checksum mismatches. #1311 loop touches EFI variables and rootfs only.
#1329: 3 power-ups after an SD Linux poweroff: C1 nano-2 15 s silent
(recovered by power_off + 45 s + power_on), C2 nano-2 15 s booted, C4
nano-1 52 s booted. Evidence gaps: 9 of 16 outputs headerless (no command,
time or exit on record); script discards passing fsck text.

**C5 critic r1** (`C5/critic-r1.md`): FAT errors, exit 5, both completeness
cells and the #1329 table PASS (a failed fsck exits 1 before the pass line
prints, so the pass line proves exit status 0 even without stderr). FAIL
(method, wording): "present at first look" (`udevadm settle` path prints
nothing), exit-0 basis for C4's two `--check` outputs, and the #1187 draft
(those two plus "images from main 23786ed9" without the `-dirty` note).

**C5 builder r2**: the three statements reworded as the critic specified;
scope note on "0 FAT errors" (26 exit statuses, no fsck text or dosfstools
version on record). **C5 critic r2** (`C5/critic-r2.md`): every cell PASS.
Optional nit left as is: missing-evidence item 1 could say "(writes)".

**C5 verdict: passed** (round 2). Totals posted on #1187 and the issue
closed (the run's closing rule: 0 FAT errors).

**Integration critic r1** (Fable, `integration-critic.md`). Verdict and
blockers supported; every component critic's key cell re-verified from raw;
image shas and board restores consistent. Draft FAILs: S27 / G5 unnamed
(K = 🟡, not covered by the "doesn't work under kexec" argument); RJ45 N2
failed 3/3 on nano-1 (#1340) yet passed on nano-2, listed only as an issue.
Question 2 corrected from source: the golden tests run `forward_one` with
`ForwardPath::PerOp` on both arms (per-op operator-library GPU dispatch on
UEFI, all CPU on kexec), never the GPU program, so #1338 / #1292 / #1145 may
be one defect. Ten corrections asked; applied in `verdict.md`.

**Integration critic r2** (`integration-critic-r2.md`): all corrections in;
one figure wrong (its own r1 error: csidiag reads frame_id=2 6/6; the Lua
run's first capture after its restart reads 4) and the finding-3 heading
prejudged #1341; both fixed. Verdict unchanged.

## Board states

| Board | Before | After |
|---|---|---|
| jetson-nano-2 | off; recovery_mode released (relay open); `--check`: `SLMOS.efi` 9193472 B `e639471193f089e7`, BootOrder `0009,0001,0008,...`, Boot0009 SLM-OS Direct, Boot000E SLM-OS NVMe (`C1/before-check.txt`) | off (health 03:47: power off, no ping); recovery_mode released (relay open); `--check` identical to before (`C3/after-check.txt`); claim released 03:26 |
| jetson-nano-1 | off; recovery_mode released (relay open); `--check` and loop `status` in `C4/before-check.txt`, `C4/before-loop-status.txt` (hook not armed) | off (health 03:47: power off, no ping); recovery_mode released (relay open); `--check` and loop status identical to before (`C4/after-*.txt`), session entry removed; claim released 03:47 |

## Dissent

_(every point where a critic and a builder, or the integration critic and
the orchestrator, disagreed, with both positions)_

**C1-D1. The two non-named golden failures.**
- *Builder:* recorded them on #1292 rather than filing, because #1292's
  thread already holds a sibling golden failure (`test_golden_ffi_greedy`,
  same `Actual 242`); "the orchestrator may prefer separate issues".
- *Critic:* (a) FAIL, data: neither test is listed or named; widening the
  named set is a bar decision, not a recount.
- *Orchestrator:* followed the bar as written: C1 failed, blocker #1338 filed
  for all three. Open question for the integration critic and the user: the
  golden tests appear to run on the GPU program on UEFI and on the CPU on
  kexec (critic's reading of the banner lines, not checked), so this may be
  a defect in a UEFI-only capability (G8) rather than something that works
  under kexec and not under UEFI.
- *Integration critic (corrects the orchestrator):* wrong in detail.
  Verified in source (`golden.rs:518-540`, `session.rs:281`): the golden
  tests run `forward_one` with `ForwardPath::PerOp` on both arms, never the
  GPU program; on UEFI the per-op ops dispatch through the staged operator
  library on the GPU (row G6's path, #1145), on kexec all on the CPU. So
  #1338, #1292 and #1145 may be one defect (hypothesis). The orchestrator
  checked the source and accepts this.

**C1-D2. (e) wording.** Builder: "the ratio understates the cross-cluster
gap #1204 describes" (as the brief asked). Critic: unsupported, and the
clocks differ (1728 vs 1344 MHz). The user's cell (e) text asked for the
"understates" sentence; the orchestrator's #1204 comment kept the mixing
caveat but said the totals cannot show whether the gap is present, and
added the clock caveat (deviation from the cell's wording, made on the
critic's evidence).

**C3-D1. G6 operator library as a parity blocker.**
- *Critic:* S23 FAIL (data); #1145 is not exempt under E1-E7; "needs your
  ruling".
- *Orchestrator:* counted as a blocker, because C3's bar says any failing
  U=✅ row is one unless §4 exempts it. But G6 is ❌ under kexec (#1189), so
  under parity-0's own bar ("every capability that works under kexec works
  under UEFI-direct") it would not be a parity gap. For the user to rule.

**C3-D2. S27 eviction Q-net on the GPU.**
- *Critic:* FAIL, "data for production.bin; method for G5"; fix: 2 boots of
  an `EVICTION_MODELS=ON` image.
- *Orchestrator:* method only (see the C3 entry in Rounds); no new image
  was built, because the brief fixes the run's images at Step 0.
- *Integration critic:* it cannot stay folded into "method items": G5 is
  🟡 under kexec, so the "doesn't work under kexec" argument does not cover
  it. Named in the verdict as owner-ruled item 4.

**C3-D3. MNIST command.** Builder ran `lua-admin -e` where the pre-run
checklist said `lua -e` (the function is admin-only). Critic: FAIL
(method), wants a ruling. Orchestrator: the result (`3 40`, six times) is
the expected one and the change is only the shell prefix, but by the rule
it stays a method failure on the record.

**C3-D4. Cold-boot layout.** The user's C3 layout said "5 cold boots".
Boots 3-5 were session images booted by the deploy script's
`systemctl reboot` (warm), as the C3 brief (written by the orchestrator)
prescribed. Critic: FAIL (method). Orchestrator: the brief's error, not the
builder's.

**C4-D1. Step 3 frame_id as a parity blocker.**
- *Critic:* FAIL (data); needs a ruling: the expectation was wrong, or the
  counter restart is a defect.
- *Orchestrator:* recorded as failed because the pre-run expectation is not
  met, and filed (#1341). But every capture succeeded, and the expectation
  rests on a source comment that predates the restream. Camera capture does
  not work under kexec at all (#1296, RCE `CH_SETUP` status=130), so under
  parity-0's bar this is not a parity gap either. For the user to rule
  whether #1341 blocks Phase 3.

---

# Phase 2b: close the Phase 2 gaps, re-issue the verdict (2026-12-03/04)

Run log, session F, started 2026-12-03 15:30 PST. Inputs: Phase 2 above
(PR #1342), its verdict comment on #1252, and session E's result (PR #1345,
merged as 94f8d160; #1338, #1145 and #1292 closed). Same roles: orchestrator
(Opus), builders (Opus; the orchestrator built R1-R3 itself, a subagent
built R4), one blind Fable critic per component (at most 3 rounds), one
blind Fable integration critic.

## Phase 2b verdict

**Parity holds** (2026-12-04), under the parity-0 §1 bar as amended by
the owner's rulings, on the evidence of Phase 2's passing results and Phase
2b's R1-R4 (all pass). The blind integration critic reached the same line in
round 1 (`2b/integration-critic.md`), overturned no component result, and
named no blocker. Phase 2's blockers resolved: #1338 by session E (PR #1345,
94f8d160) and R4 (golden tests 80 of 80 PASS on UEFI); #1145, #1341 and
#1340 by ruling (not parity items; #1145 closed by E). The two known-failures
lists are identical, and in R4 the UEFI failing set is a strict subset of
the kexec set.

Two scope limits go with the line (integration critic D1, D2; see Dissent):
everything except the camera was measured on jetson-nano-2 only, and the
production GPU rows (MNIST, sched on the GPU, oplib smoke, Qwen decode) were
last measured at 23786ed9, before #1345 changed the end of every v7
dispatch. Both are Phase 3 entry items, P1 and P2 below.

## Rulings (user, recorded on #1252, issuecomment-7396093453)

- #1338 is a blocker; session E covers it.
- #1145, #1341 and #1340 are not parity blockers (UEFI-only; kexec fails
  them: #1189, #1296, the -21 refusal). They stay open as bugs; #1145 is
  closed if E fixed it (E did).
- Re-verify: eviction on the GPU (G5), #1339, the usb0 transfer from the
  board, cold-boot networking, telemetryd, telnet.
- The MNIST rows under `lua-admin` are accepted.
- `slm gpu golden` is UEFI-only, not a parity item.
- The C1-D2 clock caveat is accepted.
- Hour 0 decisions: wait for E and build every image from post-E main; if E
  had ended without closing #1338, R1-R3 would still run, R4 would be
  skipped and the verdict would read "parity blocked on #1338". E closed it,
  so R4 ran.

## Hour 0

| Check | Result |
|---|---|
| send_later (CronCreate one-shot, set 15:39 PST for 15:44) | arrived 16:48:22 PST (64 min late): it fires only when the session is idle, and the session was busy 15:44-16:48 (as in Phase 2) |
| Trigger delete (CronDelete) | a 15:52 test trigger cancelled, did not fire |
| Critic model | Fable starts: test agent replied `claude-fable-5-2 READY` (15:40) |
| gh, labctl (health, claims), ssh test-pc (192.168.4.136; the `test-pc` name does not resolve on the dev host), Agent | first use OK |
| Board | jetson-nano-2 held by session E; ruling: wait for E. E released it at 03:39Z; claimed by session F 03:41:30Z (session hold) |

## Step 0

| Item | Result |
|---|---|
| Rulings recorded on #1252 | issuecomment-7396093453 |
| #1329 skill change (Jetson: after any OS-initiated poweroff, `power_off`, >= 45 s, `power_on`; never `power_cycle`) | PR #1343, `make test` PASS, CI 122/122, squash-merged **e45eb2bf**; #1329 commented (issuecomment-7397167093), left open (cause unknown) |
| R1-R3 checklists | `2b/checklists.md`, committed be0d04d1 at 2026-12-04T00:05:21Z, before any capture; Amendment 1 (image shas, R2 on R3's boots, R4 intermittents) committed 14553c2c at 03:49:50Z, before any capture |
| Images | main **94f8d160** (post-E), clean tree, all with operator-library SASS, built 03:42-03:49Z (`2b/images/build-summary.txt`) |

| Image | `.bin` sha256 (16) | `.elf` sha256 (16) | Build |
|---|---|---|---|
| production | 53223cb47f592266 | 45b0f9203531c7f7 | `make kernel PLATFORM=JETSON_ORIN_NANO` |
| sshd | b7841fae71d39ec5 | 1a08c14efb0a8547 | + `NET_SSHD=ON` |
| eviction | e382363d4b4a1976 | 47f726350e429208 | + `EVICTION_MODELS=ON` |
| test | e311b3b3df3ecb7d | f94716a34d6f5994 | `make kernel-test PLATFORM=JETSON_ORIN_NANO` |

## Components

| Component | Result | Critic rounds | Evidence |
|---|---|---|---|
| R1 eviction on the GPU (G5) | **PASS** | 1 | `2b/R1/` |
| R2 #1339 `slm xload` (B13) | **PASS**; hang boot-agnostic (client-side), not a parity item | 1 | `2b/R2/` |
| R3 networking, 2 cold boots | **PASS** | 2 (r1: R3.11 evidence) | `2b/R3/` |
| R4 suite re-run, 10 + 10 | **PASS** | 2 (r1: tally) | `2b/R4/` |

### R1. Eviction on the GPU (G5)

`eviction.bin` (EVICTION_MODELS=ON) as `SLMOS.efi`, 2 cold boots (boot 1
`power_off`/~70 s/`power_on` after an SD Linux poweroff, boot 2
`power_cycle` from SLM-OS); both `Boot-mode : Coldboot`, banner build
20261204034619 (94f8d160).

| Cell | Boot 1 | Boot 2 | Critic r1 |
|---|---|---|---|
| Pipeline built | yes | yes | PASS |
| `Models:` | `trained (xgb + mlp)` | same | PASS |
| Fastpath line (`eviction GPU fastpath dispatching (kind=EVICTION_QNET, 8 rows, first dispatch ... us incl. bring-up ...)`) | 620 us | 627 us | PASS |
| `GPU dispatch:` attempts / ok / fallback | 311 / 1 / 310 (rate-limited 310) | 311 / 1 / 310 | PASS (bar: dispatches on the GPU, ok >= 1) |

Critic findings, not changing a cell: the checklist's fastpath literal was
the short form in `docs/eviction.md` (the build prints the long form);
attempts 311 against the kexec-era reference 156 (= 2 x 156 - 1) are
unexplained; transcript time labels are off by about a minute; `ok 1` meets
the bar at its minimum (the rest are rate-limited to the CPU by design).

### R2. #1339 `slm xload`

5 attempts per boot (`timeout 120 slm-xload.py`, tiny_qwen2.gguf
773,280 B) on R3's two cold UEFI boots and on 1 kexec boot of `sshd.elf`
(same build).

| Boot | Hangs (exit 124) | Model listed after every hang | Attempt 5 generation | Critic r1 |
|---|---|---|---|---|
| UEFI 1 | 2 of 5 (k=2, 3) | yes | `backend=GPU program`, 8 tokens, 3441.6 tok/s | PASS |
| UEFI 2 | 1 of 5 (k=4) | yes | `backend=GPU program`, 8 tokens, 3321.5 tok/s | PASS |
| kexec 1 | 1 of 5 (k=4) | yes | `backend=CPU(no GPU ops available)`, 8 tokens, 316.1 tok/s | (reference) |

Bar (on both UEFI boots an xload completes, the model loads, a generation
runs): PASS. Classification: the hang occurs on both paths, so it is
boot-agnostic and not a parity item. Cause (critic-checked against
`scripts/tools/slm-xload.py:76-77, 234-242`): the kernel's done line, load
banner and prompt arrive in one read; `recv_until` drops the bytes after the
match and the client waits for a prompt it already consumed. The board
completed all 15 uploads. Commented on #1339 (issuecomment-7401440959), left
open. Table corrections from the critic were applied (path line, ELF staging
record, TCP-shell deviation, R3.12 ordering).

### R3. Networking, `sshd.bin`, 2 cold boots

| Cell (bar) | Boot 1 | Boot 2 | Critic |
|---|---|---|---|
| Smoke 12/12 + `net-smoke: PASS` | 12/12 | 12/12 | r1 PASS |
| eth0 median rx / tx (>= 900) | 941.3 / 940.4 | 941.3 / 940.4 | r1 PASS |
| usb0 median rx / tx, eth0 admin-down (>= 275.6 / 294.1) | 310.7 / 326.6 | 310.9 / 326.9 | r1 PASS |
| telemetryd (banner + `tel.` lines on the host, `delivered=` > 0) | 24 lines, delivered=24 | 24 lines, delivered=24 | r1 PASS |
| telnet to usb0:2323, `kernel status` sha 94f8d160 | yes, accepted 2->3 | yes, accepted 2->4 | r1 PASS |
| raw TCP shell to eth0:2323 | yes | yes | r1 FAIL (evidence: no destination/time recorded); r2 PASS (invocation records extracted verbatim from the session log; nothing re-run) |

Route and MAC with eth0 down: test-pc reaches 192.168.4.5 directly on
`enp3s0`, neighbour a0:ce:c8:0e:9a:21 (usb0) before and after; .93 no longer
answers. Not in the bar, the ruling's "usb0 transfer from the board", 1 GiB
over usb0 with eth0 down, sha256 checked on test-pc: boot 1 to/from board
306.3 / 327.8 Mbit/s; boot 2 308.2 / 327.8 Mbit/s (the from-board leg on its
third try: try 1 an operator race, the host listener not yet bound; try 2
sent 0 bytes, `bulk_send_start` zeroes a send after a failed send, filed
#1346).

### R4. Suite re-run

`test.bin` / `test.elf` (main 94f8d160, `make kernel-test`), 10 UEFI-direct
and 10 kexec suite boots, interleaved (UEFI 1, kexec 1, UEFI 2, ...;
04:43-06:45Z), built by a subagent from a blind brief (`2b/R4/brief.md`).
Every capture's banner reads `build 20261204034745 (94f8d160)`, with no
`-dirty`; UEFI boots are `UEFI-direct (EFI stub)` with `Boot-mode : Coldboot`,
kexec boots are `direct load`. Named intermittents: #1262, #1284 (#1292 was
closed by E, so its test counted as unlisted).

| Cell | UEFI (10) | kexec (10) | Critic r1 |
|---|---|---|---|
| (a) summary reached, no halt, failures on the UEFI list or named | 10/10 summary, 0 halts, `[FAIL] 9 total failure(s)` each: #1267, #1268, #1269, #1270 x3, #1271 x3; unlisted none; classify exit 0 | - | PASS (r2 carried) |
| (b) same rule, kexec list (reference) | - | 10/10 summary, 0 halts, `[FAIL] 10` each: the UEFI 9 + #1273 `test_net_driver_registered`; unlisted none; classify exit 0 | PASS (reference) |
| (c) `path=program` on every UEFI boot | 20/20 lines (`test_slm_launch_defaults_to_gpu_auto`, `..._gpu_on_requires_a_program`, rc=0, `backend=GPU program(launches=18 ...)`) | (reference: `per-op` / `none`, both tests pass) | PASS |
| (d) UEFI <= kexec + 2 per intermittent; flag 2+ vs 0 | see intermittent table | | PASS; nothing flagged |
| (e) #1204 litmus timing | report only | | numbers reproduce (report only) |

Intermittents and path-dependent tests (failures of 10):

| Test | Issue | UEFI | kexec |
|---|---|---|---|
| `test_wake_during_switch_out` | #1262 | 0 | 0 |
| `test_preempt_flag_follows_migrated_task` | #1284 | 0 | 0 |
| `test_slm_uptime_us` | #1124 (both lists) | 0 | 0 |
| `test_golden_first_step_logits` | ex-#1292 (closed) | 0 | 0 |
| `test_net_driver_registered` | #1273 (kexec list) | 0 | 10 |

No test failed on UEFI and not on kexec; every other failure was 10/10 on
both paths.

#1204 litmus (`coherency litmus scale 10: 187 rows in X ms`, R = 187 in all
20; report only):

| Path | X per boot (ms) | ms/row median | min | max |
|---|---|---|---|---|
| UEFI | 3389 3363 3378 3417 3412 3270 3256 3452 3297 3301 | 18.024 | 17.412 | 18.460 |
| kexec | 3820 3696 3817 3772 3768 3914 3749 3738 3788 3810 | 20.214 | 19.765 | 20.930 |

UEFI/kexec ratio of medians 0.892. The clock caveat (C1-D2, accepted)
applies: the kexec boots print cpufreq targets NDIV 105 (1344 MHz), the UEFI
boots NDIV 135 (1728 MHz), so the paths ran at different CPU clocks. The
totals also mix same- and cross-cluster rows and no per-row diagnostic
exists, so this is not #1204's cross-cluster comparison. Every spec run
printed `coherency: PASS` (MP and P4 weak rows 0).

Operations: 25 power-ups (1 `power_off`/~56 s/`power_on` after an SD Linux
poweroff, 24 `power_cycle` from a running SLM-OS), firmware output in 25 of
25, no silent boot. F11 opened the menu 13/13; twice (before kexec boots 4
and 7) `Down,Enter` booted SLM-OS Direct, which was not a suite boot. Each
was recorded and retried. ESP: 5 transactions, all exit 0, fsck clean.
Nothing was filed.

Critic: r1 passed (a)-(d), identity, interleaving, pre-registration and the
ESP state, and failed one side check (method/evidence): the builder's tally
in `tables.md` (25 power-ups, 24 `power_cycle`, F11 13 of 13, L4TLauncher 11
of 13) disagreed with `power-ups.tsv` (24 rows). The tsv was right:
`R4/power-calls-log.txt`, extracted verbatim from the builder's
machine-written log by `scripts/extract-power-calls.py`, lists 23
`power_cycle`, 1 `power_off`, 1 `power_on` and 14 F11 entries. The tally was
corrected with a note; r2 passed every row. Nothing was re-run. #1204
commented (issuecomment-7404106613).

## Integration

One blind Fable critic, round 1, given `2b/integration-bars.md` (bar,
rulings, Phase 2 passed results, component bars and tables). Verdict line:
**parity holds**. Checks (all PASS): bar coverage row by row over parity-0
§3 (every K = ✅/🟡 row has UEFI evidence, a ruling or an exemption); the
list clause (non-comment lines identical); #1338 via E + R4; ruling 2
items; G5 via R1; B13 via R2; the not-verified items via R3 and rulings 4,
5; identity of all eight images and their stamps; R4 arms on one build; bars
committed before the captures. Its own recomputation: classify re-run on the
10 UEFI captures, golden tests, R1's bar lines, R3's eight iperf3 medians.

Phase 3 entry items (integration critic, plus the known #1204 item):

| # | Item | Tracking |
|---|---|---|
| E0 | #1204 kexec reference data: a per-row litmus timing diagnostic, and kexec reference captures on the same build (ideally at matched clocks) | #1204 |
| P1 | One post-fix boot of the 94f8d160 `production.bin` with the GPU rows: MNIST `3 40`, `nvgpu cold check`, sched on the GPU, Qwen decode against 53.0 tok/s, `slm outcheck`. That image was built and never booted in 2b; post-fix numbers exist only in PR #1345's body | - |
| P2 | jetson-nano-1 on UEFI-direct: no suite, `boot_test` or networking numbers in Phase 2 or 2b, and the RJ45 failed 3 of 3 (warm) boots | #1340 |
| P3 | The hardware suite runs none of its 25 live network tests on either path: on UEFI, rtl8168 `init()` fails in `net_init` (10 of 10); on kexec, #1273. #1273's entry never fails on UEFI, so the merged list needs it re-scoped | #1347 (filed), #1273 |
| P4 | `bulk send` after a failed send transmits 0 bytes | #1346 |
| P5 | `slm-xload.py` hang (client side) | #1339 |
| P6 | Lab path to SD Linux: F11 misfired 2 of 14 in R4; #1329 open. Every UEFI deploy still goes through SD Linux | #1329 |
| P7 | Kexec reference captures wanted before removal (#1204, usb0 retransmits, eviction attempts 311 vs 156) must be taken before kexec goes | - |
| P8 | csidiag `frame_id`: comment or behaviour | #1341 |

## Issues

| Issue | Action |
|---|---|
| #1252 | rulings (issuecomment-7396093453); verdict comment posted after this section was committed (linked from the PR) |
| #1329 | commented (skill change, evidence); left open |
| #1339 | commented: boot-agnostic, cause; left open |
| #1346 | filed: bulk send after a failed send transmits 0 bytes (P3) |
| #1204 | commented: R4 litmus data, clock caveat (issuecomment-7404106613) |
| #1347 | filed: test kernel, UEFI-direct: rtl8168 init fails in `net_init`, 25 live network tests ignored (P3) |
| #1338, #1145, #1292 | closed by session E (PR #1345), not by this session; R4 confirms #1338's and #1292's tests pass 10 of 10 |

## Board state

| | Before (session start) | After |
|---|---|---|
| jetson-nano-2 power | off | off (SD Linux `systemctl poweroff` 06:51:55Z, ping stopped 06:52:03Z, `power_off`) |
| `recovery_mode` binding | released (relay open) | released (relay open) |
| `SLMOS.efi` | 9193472 B, e639471193f089e7 | same, no `.prev`, no session files |
| BootOrder | 0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006 | same |
| SLM-OS entries | Boot0009 SLM-OS Direct, Boot000E SLM-OS NVMe | same |
| SD Linux `/root/slmos-parity2b-*` | none | none (removed; `R4/final-state-record.txt`) |
| test-pc | - | `/tmp/parity2b-*` removed |
| Claim | held by session E, then claimed 03:41:30Z | released |

`before/before-check.txt` and `R4/after-check.txt` are identical apart from
timestamps.

## Evidence index

Repository (`docs/archive/structural/parity-2/2b/`): `checklists.md`,
`critic-brief.md`, `integration-bars.md`, `integration-critic.md`, `images/build-summary.txt`, `R1/` (tables, power-ups,
esp-deploy, critic-r1), `R2/` (tables, critic-r1), `R3/` (tables, critic-r1,
critic-r2), `R4/` (brief, tables, classify outputs, TSVs, esp outputs,
before/after checks, `power-calls-log.txt`, `final-state-record.txt`,
critic rounds), `scripts/` (r2-xload.sh, rawtcp.py, telnet-cmd.sh,
iperf3-wrap.sh, extract-rawtcp.py, extract-elfstage.py,
extract-power-calls.py, final-off.sh).
Raw captures (local, `~/slmos-ref/derivatives/parity-2b/`): `before/`,
`images/`, `R1/` (boot captures, command transcripts), `R2/` (per-attempt
client output, shell replies, kexec boot capture, ELF staging record),
`R3/` (boot captures, transcripts, smoke, iperf3 JSON, route/ARP, telemetry,
telnet, raw TCP, invocation records, bulk), `R4/` (20 suite captures).

## Phase 2b dissent

- **The production GPU program was not run on the post-fix build.** #1345
  changed the trailing entry of every v7 dispatch. In 2b the GPU evidence on
  94f8d160 is R1 (one GPU-served eviction decision per boot, the bar's
  minimum), R4's suite (golden tests on the per-op path, `path=program`
  selection) and R2's 8-token tiny-model generation. MNIST, sched on the
  GPU, the oplib smokes and Qwen decode rest on 23786ed9. A stricter
  reading holds the verdict until P1, which is one boot. The orchestrator
  did not run it because the owner's component list did not include it;
  that is a scope choice this log cannot settle.
- **One board.** Gate (c)'s "both boards" is met only for the camera.
  nano-1's UEFI evidence is three warm camera boots with a failing RJ45.
  Removing kexec leaves nano-1 without a fallback (P2).
- **Rulings carry part of the bar.** #1145, #1341 and #1340 pass by ruling,
  on parity-0's kexec ❌ for G6, C2/C4 and N2. The kexec ❌ for G6 and C2/C4
  was not re-measured in either phase.
- **Thin cells.** R1 meets its bar at its minimum (`ok 1` of 311, 310
  rate-limited by design), and 311 attempts against the kexec-era 156 is
  unexplained. R1's three cells, R3's `delivered=`/`accepted=` and R4's
  on-board `test.elf` hashes rest on hand-copied transcripts or assertions.
  R3.11 and R2's ELF staging rest on extracts from the session log. Each
  critic accepted them on consistency checks; none can be checked
  independently.
- **Bookkeeping errors were caught only by the critics.** R3's boot-1
  transcript had impossible times, and R4's tally was off by one. Both were
  corrected from machine-written records without a re-run, but the
  builders' own tables were wrong until a critic read them.
- **R2's arms differ in interface.** The UEFI attempts used eth0 and the
  kexec attempt usb0 (the RJ45 is refused after kexec). For a client-side
  hang this does not matter, but the arms are not identical.
- **The suite says nothing about networking** on either path (#1347,
  #1273). R3 is the only networking evidence, on 2 cold boots of one board.
- **The litmus ratio is not a coherency comparison.** The paths ran at 1728
  vs 1344 MHz, with no per-row data. Per cycle the UEFI arm is about 15 %
  slower, which is unexplained and stays with #1204.
