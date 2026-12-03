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
