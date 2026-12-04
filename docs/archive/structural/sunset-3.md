# Kexec sunset, Phase 3: remove kexec boot on Jetson (#1252)

Gauntlet Loop run log. Orchestrator: Opus 5.5. Builders: Opus, one per
component, each on its own branch off the benchmark. Critics: Fable 5.2,
blind, one per component, at most 4 rounds each.

- **Benchmark sha:** `2d6d4d0193b18db9e38deb6b1190cb0f30959ee2` (main HEAD
  at Step 0, before #1352 was merged).
- **Integration branch:** `kexec-sunset/phase-3`.
- **ADR:** 0018 (`docs/adr/0018-jetson-uefi-direct-only.md`), superseding
  ADR 0010.
- Decisions taken before the fan-out: `sunset-3/step0-decisions.md` (D1-D7).
  Builder rules: `sunset-3/common-rules.md`. Briefs:
  `sunset-3/P<n>/brief.md`.

## Progress

| Component | State | Critic round | Cells passed / failed | Open fixes |
|---|---|---|---|---|
| P1 ADR | **PASS** round 3 (`df3efc42`); re-check at integration against P2's final head | 3 | 4 / 0 | - |
| P2 kernel + runtime | **blocked at the round limit** (round 4 FAIL by rule; critic: no blocking failure); six comment passages fixed at integration | 4 | 6 / 2 | 6 comments (integration) |
| P3 tests | **PASS** round 3 (`kexec-sunset/p3-tests-r2` `5e97e512`) | 3 | 6 / 0 | - |
| P4 scripts, tooling, CI | **PASS** round 2 (`1844aea4`); 3 checks deferred to integration | 2 | 6 / 0 | - |
| P5 docs | **blocked at the round limit** (round 4 FAIL by rule on P5.6; critic: no blocking failure); N1-N4 fixed at integration | 4 | 5 / 1 | N1-N4 (integration) |
| Integration | merged; bar and CI green at `51b5d899` (CI 47433760015, 121/121) | - | - | - |
| P6 hardware | **done** (`a26cb4e2`); (a)-(f) pass, (g) recorded | - | 6 / 0 + (g) | g13-g15, g22 → #1358 |
| Integration critic | **PASS** round 3 (`110fc447`); r1 FAIL (I2), r2 FAIL (I6) | 3 | 8 / 0 | - |

## Hour 0 (2026-12-04, user present)

| Check | Result |
|---|---|
| send_later / delete_trigger | Not present in this session under those names. Substituted with CronCreate (one-shot) / CronDelete: trigger `02b6ca86` scheduled for 02:07 PST; trigger `a1d77361` created and deleted with CronDelete ("Cancelled job a1d77361"). Firing confirmed below. |
| labctl | `list_claims` (none), `run_health_check` (all SLM-OS boards off), `bindings_list` + `actuation_status` (both Jetson `recovery_mode` relays `released`, last_state `open`), `claim_sbc` / `power_on` / `serial_capture` / `serial_send` (F11 menu) / `power_off` / `release_sbc` on jetson-nano-2 |
| ssh / scp | ssh to jetson-nano-2 SD Linux (`/dev/mmcblk0p1`, 5.15.148-tegra); scp of `/boot/extlinux/extlinux.conf` to the host; `scripts/jetson-uefi-deploy.sh --check` |
| gh | `gh pr view 1352`, `gh pr merge 1352`, `gh issue close 1204` |
| Agent | Fable smoke test: the agent reported "Fable 5.2 (model ID: claude-fable-5-2)". Critics run with `model: fable`. |

## Step 0

| Item | Result |
|---|---|
| Benchmark sha | `2d6d4d01` (above) |
| #1352 | squash-merged as `84aeed15` (2026-12-04 ~10:15Z). The local branch deletion was skipped because another session's worktree (`pre-Phase-3`) has it checked out; the remote branch was deleted. |
| #1204 | closed as not planned, with the K1 table (cross-cluster UEFI/kexec 0.763 at 1344 MHz) |
| Re-evaluate items | D1 double dispatch: keep (first-install). D2 USB address reuse: keep the branch (live on UEFI), delete the Jetson BSR0 child sync. D3 SPAN/PAN: keep as an invariant. D4 MPIDR check: stays skipped on Jetson. Details: `step0-decisions.md`. |
| Vague points | D5 refusal (exact check and place), D6 file ownership / P5 figures after P6 / board-side kexec state / P6 (f) halt criterion / CI cell / known-failures name, and D7 (user): `ForwardPath::PerOp` stays; E1 is the kexec weights pool only. Correction to parity-0 §6.1. |
| Base commit | `953f738b` `boot_entry_supported_on` / `boot_entry_supported` in `boot_source.h`, cherry-picked by P2 and P3 |

## Benchmark test results (the benchmark sha, this run)

Worktree `/tmp/claude-1000/s/616464702231/scratchpad/bench` at `2d6d4d01`,
logs in `.../scratchpad/benchres/`:

| Target | Result |
|---|---|
| `make test` (QEMU ARM64), default 120 s cap | timed out twice (run 1, run 2), both in `batch: stress workload (4x8)`, right after `[PASS] batch: admin FFI set/get round-trip`; host load average 1.8-2.3 |
| `make test TEST_TIMEOUT=400` (QEMU ARM64) | PASSED, exit 0; the whole make took 204 s |
| `make test PLATFORM=X86_64` | PASSED, exit 0 |
| `make runtime-test` | 334 passed, 0 failed, 10 ignored |
| `make test-ga10b-bringup` | `[test_ga10b_bringup] all OK` |

Reading: on this host the benchmark's ARM64 suite sometimes runs past the
default 120 s QEMU cap; it is a margin in the benchmark, not a hang. A
component's `make test` that times out at the same place is checked with
`TEST_TIMEOUT=400` before it counts as a failure. Filed as outside scope
(see Issues).

## Board states (Step 1b)

| Board | Before | After |
|---|---|---|
| jetson-nano-2 | off. `--check`: fsck clean; `SLMOS.efi 9193472 e639471193f089e7`; BootCurrent 0001; BootOrder `0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006`; Boot0009 "SLM-OS Direct", Boot000E "SLM-OS NVMe"; no BootNext, `.prev` or session leftovers. SD Linux still has `/usr/local/bin/slmos-kexec{,.prev,.pre-1029,.pre-1057}` and extlinux entries "1: SLM-OS", "2: Linux -> auto-kexec SLM-OS" (D6.3). | - |
| jetson-nano-1 | off. `--check`: fsck clean; `SLMOS.efi 8930304 2344cca7bd49a259`; BootCurrent 0001; BootOrder `0002,0001,0008,0007,0006,0005,0004,0003,000A,0009,0000,000B,000C`; Boot000D "SLM-OS NVMe"; no BootNext. `jetson-uefi-loop.sh status`: `loop: not armed`. SD Linux has `/usr/local/bin/slmos-kexec` and extlinux `LABEL slmos-autokexec` (D6.3). Power-on default: SD Linux. | - |
| pi-5-1 | off. Card: one FAT32 partition `SLMOS` (29818 MiB). `config.txt` `kernel=kernel_2712.img`; `kernel_2712.img` and `kernel8.img` both 6935256 B, mtime 2026-10-29T04:54:04Z; no `.prev`. `slmstore/`: `files.lfs` 8388608 (2026-04-25), `files.lfs.delta` 6209568, `files.lfs.tmp` 0, `files.lfs.delta.tmp` 0, `blob_autoload.conf` 382, `autoload/` three blobs (90, 17700, 48 B). No labctl bindings. | - |

## Component rounds

(Filled after every round.)

### P4 round 1 (`217217b8`, critic `critic/P4-r1.md`)

Passed: P4.1, P4.2, P4.4, P4.5, P4.6 (CI run 47318665137, 121/121 jobs
success). Failed: P4.3, with 102 references to deleted scripts left in
`kernel/`, `runtime/` and `host-tools/`. Orchestrator ruling: those files are
not P4's. The comments and strings go to P2 (kernel and runtime), P3 (tests
and host-tools) and P5 (help.c `:1191, :1253, :1354`, D6.1 widened), and
P4.3 is re-checked on the integration tree. Findings:
- F1 (Makefile REBOOT_ON_NOOP lines): P2 removes them.
- F2 (deletions beyond the list): accepted under E2. The leftover Linux-era
  tools (`cma-probe.c`, `nvgpu_ioctl_trace.c`, the extract-weights scripts,
  launcher-only `.cu`) are filed as a follow-up, not deleted.
- F3 and F4: P4 fixes them in round 2.
- F5: added to the P6 brief (record SASS hashes).
- F6: for the integration critic.
- F7: superseded.
- F8: pre-existing, not acted on.

### P1 round 1 (`70767175`, critic `critic/P1-r1.md`)

Passed: P1.1, P1.4. Failed: P1.2 (code decisions the ADR doesn't state:
three Jetson-only `boot_source_is_uefi()` checks, kept kexec mitigations,
the xHCI port-pick gate, runtime parser deletions, `gpu_handoff.h`, the
remaining `nvgpu` verbs, `JETSON_REBOOT_CHECKPOINT`) and P1.3 (five statements
the code contradicts). Orchestrator rulings: P2 deletes the three Jetson-only
checks, `JETSON_REBOOT_CHECKPOINT` and the `nvgpu run` verb (so the ADR's
"nothing before the refusal / no PSCI" holds). P1 states the rest, adds
dated notes to ADRs 0002, 0003, 0006 and 0011, and records the console
lines that no longer print. ADR 0018 is reserved on #1252 (comment
7410950465).

### P5 round 1 (`ab44def7`, critic `critic/P5-r1.md`)

Passed: P5.1. P5.6 pending (after P6). Failed: P5.2 (live claims that missed
the grep), P5.3 (refusal placement, `nvgpu run`, a renamed heading; not
checked against P2), P5.4 (49 deleted-script references in banner docs),
P5.5 (unmarked kexec figures). Orchestrator ruling on banners: a history
banner is not enough for a doc that is current or cited as current. Pure
records move to `docs/archive/`; live docs are edited. Every kexec-measured
Jetson figure is either marked `P6(g) pending` or labelled dated history
that nothing compares against, and the context-switch baseline is
re-measured by P6.

### P4 round 2 (`1844aea4`, critic `critic/P4-r2.md`): PASS

All cells pass (CI run 47327397727, 121/121). Deferred to integration:
P4.3 over the whole tree, the Makefile REBOOT_ON_NOOP lines, Makefile:1181
inside the deleted `test-ga10b-ce` block, and the slmos-review rule's
forward references.

### P2 round 1 (`daa54b58`, critic `critic/P2-r1.md`)

No functional defect; every build and suite passes. Failed: P2.1 (the
`oplib_dispatch.c` QMD-pool block left with no reason), P2.4 (a false comment
and an orphaned semaphore builder from the #1344 removal), P2.7 (about 40
residue rows called history that are present-tense kexec claims, and two
panic strings). Orchestrator rulings for round 2: also delete the
kexec-only v3/v4 single-shot path, the three always-false xHCI flags, the
three Jetson-only non-UEFI arms, `JETSON_REBOOT_CHECKPOINT`, the `nvgpu run`
verb and the `*_KEXEC` aliases, and make `check-jetson-entry-order` reject
any statement before the refusal outside an allowlist.

### P3 round 1 (`e826416c`, critic `critic/P3-r1.md`)

Failed: P3.2, because a deleted runtime test's last assertion covered an arm
that is still live (no-pool, no-program). Ruling: P3 restacks its work on
P2's round-2 head as a new branch `kexec-sunset/p3-tests-r2` (no
force-push), and resolves the shared test files in P2's favour. The D5
running-boot evidence on UEFI comes from P6 (a)'s `boot-entry: boot source
2` line, not a QEMU UEFI suite.

### P5 round 2 (`e7afb8b6`, critic `critic/P5-r2.md`)

Passed: P5.1, P5.4. Failed: P5.2, P5.3, P5.5 on 7 residual lines (R1-R7):
present-tense kexec text in four live docs, "four instructions", and a
1344 MHz clock stated for figures taken before the #1053 pin.

### P1 round 2 (`19ab5e05`, critic `critic/P1-r2.md`)

Every round-1 item fixed and matched against P2 `eecec332`. Failed on two
text items: the E1 row doesn't state the no-message case of
`gpu_load_message`, and a new Consequences sentence ("console output off
Jetson unchanged") is contradicted by the relabelled C8 strings and the
reworded `pmm.c` panic text.

### P5 round 3 (`b5b123bb`, critic `critic/P5-r3.md`)

R1-R7 fixed. Failed on one line (R8): a doc still says the
`PCIE_C8_REFUSED_KEXEC` alias exists, but P2 round 2 deleted it. With P5.6
still needing a round after P6 and a limit of 4 rounds, R8 is fixed now
and graded in round 4 together with P5.6.

### P1 round 3 (`df3efc42`, critic `critic/P1-r3.md`): PASS

All four cells pass against P2 `eecec332`. The integration critic re-checks
the ADR against P2's final head, and the paths that exist only after the
merge.

### P2 round 2 (`eecec332`, critic `critic/P2-r2.md`)

Every ruled code deletion done; builds and suites pass;
`check-jetson-entry-order` rejected all 17 of the critic's mutations that
add code before the refusal. Failed: P2.4 (comments describing the deleted
launch paths; a per-op timing accessor nothing writes any more) and P2.7
(about 70 present-tense kexec comments that round 1's list missed). Ruling
for round 3: delete the per-op timing and its print paths; keep
`BackendError::NoHandoff` (orchestrator ruling, recorded); leave
`ga10b_validate_handoff`'s accepted versions (§6.1 keeps the validator) with
a residue note; P2 sweeps the whole history class itself.

### P3 round 2 (`72f069b4` on P2 `eecec332`, critic `critic/P3-r2.md`)

Round-1 items fixed; restack clean; all suites pass (ARM64 needed
`TEST_TIMEOUT=400` once, at the known batch spot). Failed: P3.2 on evidence,
because the test map misses the eight host tests P2 deleted with the
semaphore builder and `ga10b_pick_launch_payload` (P2 `716f35a6`). The
`br_retcode.result=2 (FAIL)` line is a negative test's expected output (also
in the benchmark log).

### P3 round 3 (`5e97e512`, critic `critic/P3-r3.md`): PASS

All six cells pass. The kernel suites, runtime tests and UEFI test are to
be re-run on the merged tree.

### P2 round 3 (`ae667e94`, critic `critic/P2-r3.md`)

The per-op timing is deleted and every round-2 line is fixed; builds and
suites pass. Failed on eight comment passages present since round 1 that
the residue grep can't find (they describe the deleted helper cbuf arm, a
nonexistent `shader_size` guard, and v5/v6 fall-through as present).
Round 4 is P2's last. The builder is asked to sweep with the critic's
wider word list.

### Trial merge (orchestrator, before the final heads)

P1, P2 `ae667e94`, P3-r2 `5e97e512`'s parent, P4, P5 merged in a scratch
branch, then discarded. Four conflicts, all small:
- the `boot_source.h` comment (take P2);
- the Makefile, where both sides deleted adjacent targets (drop both);
- `docs/testing.md:251` (take P3);
- two `shell_sys.c` comments (take P5).

### P2 round 4 (`1ed399b7`, critic `critic/P2-r4.md`): FAIL by rule, blocked

All eight round-3 passages fixed; builds and suites pass with counts
identical to rounds 2-3. P2.1 and P2.4 still fail on six comment passages
(error causes naming the deleted GMMU walker, the helper's extent list,
"a v3 handoff" in a usage comment). The critic lists **no failure it would
block on** and asks that the integration step fix them with a note. By the
4-round rule P2 is marked blocked. The orchestrator fixes the six passages
and the four optional nits in a separate commit on the integration
branch, and the integration critic checks them (see Dissent).

### Integration (orchestrator)

Merged into `kexec-sunset/phase-3` in order, one merge commit each:
- P1 `df3efc42` → `73939038`;
- P2 `1ed399b7` → `dece724e` (conflict: the `boot_source.h` comment, taken from P2);
- P3 `5e97e512` → `be7ade19` (clean);
- P4 `1844aea4` → `bb7fd1b4` (Makefile: both sides deleted adjacent targets, so both are dropped);
- P5 `c7dc7382` → `996e1922` (conflicts: `docs/testing.md:251` taken from P3; the two `shell_sys.c` comment hunks taken from P5).

`a8ebc124` is the orchestrator's fix commit:
- P2 round 4's six passages and four nits (comments only);
- ADR 0018 §7, which now says the per-op timing is deleted, not kept.

Deferred checks at `a8ebc124`:
- No Makefile `REBOOT_ON_NOOP`.
- `help.c` doesn't list `nvgpu run`. Its `run` entry is the program runner.
- No live doc names the deleted sema builder; only the ADR cites it as deleted.
- `networking.md` has no STALE test rows. The one remaining STALE mention describes the live state machine.
- Root `CLAUDE.md` has the "UART LSR Barrier" label, which `camrtc.c` and `uart_tegra.c` cite.
- `testing.md` describes kexec only as removed.
- P4.3 over the whole tree: 0 hits in code for every deleted script name except the GPU helper names. Those remain only as dated provenance notes ("removed with Jetson kexec boot (#1252); line references are to them at 2d6d4d01") and as the version field notes in `ga10b_channel_handoff.h`, both accepted by the P2 critic.

Bar at `a8ebc124`, run sequentially under `nice -n 10`. All commands exit 0.

| Command | Result |
|---|---|
| `make test` (QEMU ARM64, default 120 s cap, first run) | PASSED |
| `make test PLATFORM=X86_64` | PASSED |
| `make runtime-test` | 313 / 0 / 10 and 333 / 0 / 10 (passed / failed / ignored) |
| `make test-ga10b-bringup` | all OK |
| `make test-qemu-uefi` | PASS: in-place, relocated, fallback, RNG, model delivery. The first try exited 2 because the bar had cleaned the QEMU_VIRT kernel (a script ordering issue); after `make kernel` it passed. |
| `make test-jetson-uefi-layout` | All checks passed |
| `make check-braces BRACES_BASE=2d6d4d01` | 0 violations, 0 unparsed |
| `make check-jetson-entry-order` | 0 |
| `make kernel` JETSON_ORIN_NANO / RASPI5 | 0 / 0 |
| `make kernel-kexec` / `kernel-bzimage` X86_64 | 0 / 0 |
| `make kexec-verify PLATFORM=X86_64` | ALL 23 checks passed (script unchanged from the benchmark; root CLAUDE.md's "29-check" is stale and outside this run's scope) |
| CI build-matrix run 47360584405 (`workflow_dispatch` on the branch) | success, 121 of 121 jobs |

### P6 (`a26cb4e2`, tables `sunset-3/P6/tables.md`)

| Cell | Board | Result |
|---|---|---|
| (a) suite, UEFI-direct | jetson-nano-2 | pass: I 10/10, B 3/3 classify exit 0, same 9 listed failures, 0 halts, entry line on every I boot |
| (b) boot time | jetson-nano-2 | pass: median I 38.4 s (20/20), B 38.6 s (12/12) |
| (c) production + networking | jetson-nano-2 | pass: decode I 53.726 / B 53.687 tok/s; outcheck identical; eth0 iperf3 941.3/940.5 vs 941.3/940.4 |
| (d) nano-1 via #1311 loop | jetson-nano-1 | pass: suite 3/3, camera 3/3 with all five steps |
| (e) Pi 5 | pi-5-1 | pass: suite I 5/5, B 2/2 same 3 failures; boot_test 10/10 |
| (f) kexec refusal | jetson-nano-2 | pass: banner, exact refusal line, nothing after |
| (g) re-baseline | jetson-nano-2 | recorded; g13, g14, g15, g22 not measured |

Orchestrator rulings on P6:
- **e5 (no network on the I-pi5-prod boot, no B boot to compare).** Recorded, not a gate. On RASPI5 the xHCI body is `#if`'d to Jetson only (a stub), and `kernel/drivers/macb.c` differs from the benchmark only in two comments. So the Pi 5 network path is unchanged code, and this run can't have caused the missing network. The `PHY auto-negotiate timed out — no link` line points at the link itself.
- **g13, g14, g15, g22.** Not re-measured. P5 labels those figures "measured on the former Jetson kexec boot, not re-measured on UEFI-direct". g15's per-op split is deleted.
- **Out-of-scope findings filed:**
  - #1354: `bench conv` unit label.
  - #1355: sshd replies that go only to the UART.
  - #1356: the Makefile WORK_STEALING comment and the stale kexec-verify count.
  - Comments added to #1200 (`bench smp` placement, now also on Jetson) and #1160 (nano-2 serial burst garbling).
  - #1351 (TCP shell stall) reproduced on both arms.
- **Board states:** all three boards were restored to the required end states (`P6/board-states.md`).

### #1139 / #1228 counts, every UEFI suite boot

Rules (P6): #1139 = a `task never ran` line, or a `[FAIL]` of `test_task_entry_unmasks_irq`, `test_kernel_pan_not_armed` or `test_multicore_basic`. #1228 = a `PAGE FAULT` with ELR in `pmm_alloc_pages`. Counted by the orchestrator over the raw captures with `grep -a`:

| Run | Captures | UEFI suite boots | #1139 | #1228 | Any `PAGE FAULT` |
|---|---|---|---|---|---|
| Phase 2 (#1342) | `parity-2/C1/uefi-01r, 02-10` (uefi-01 captured 0 lines) | 10 | 0 | 0 | 0 |
| Phase 2b (#1348) | `parity-2b/R4/uefi-01..10` | 10 | 0 | 0 | 0 |
| Entry (#1352) | `sunset-entry/K5/uefi-01..05` | 5 | 0 | 0 | 0 |
| This run | `sunset-3/P6/a/{integ-01..10,bench-01..03}`, `P6/d/suite-01..03` | 16 | 0 | 0 | 0 |
| **Total** | | **41** | **0** | **0** | **0** |

Both issues qualify for closing after the integration critic passes.

### P5 round 4 (`2c4b53b1`, merged `a553448f`, critic `critic/P5-r4.md`): FAIL by rule

Every P6(g) marker is resolved, and every figure the critic checked matches
`tables.md` and the raw capture. P5.6 fails by the letter on three wrong
statements around correctly copied figures:
- N1, the batch count;
- N2, "not recorded" for columns that are in the raw captures;
- N3, an 893 KB "kexec build" that was really an early-2026 build.

The critic lists no blocking failure. Those three and the doubled-date nit
(N4) are fixed in orchestrator commit `sunset-3 integration: P5 round-4
items N1-N4`. Per the rule, P5 is reported as blocked (see Dissent).

The Jetson MNIST figure (2.058 ms against the pre-#56 kexec 0.746 ms) is
not a #1252 regression. The suite's MNIST throughput reads 487 (B) and
490 (I) infer/s in this run, and Phase 2's UEFI boots of the benchmark
read 476. Filed as #1357.

### Integration critic round 1 (`0b8915ca`, `critic/integration-r1.md`): FAIL on I2

Functional inventory, builds, hardware parity, merges and issues pass. I2
failed because `P2/residue.md` described the P2 head, not the integrated
tree, and about 15 live lines still described kexec in the present tense.

Fixes:
- merged origin/main (`6fdb16aa`, S1);
- integ-fix-p2 `e0f1c2dd`: `residue-integrated.md` at the integrated tree,
  499 lines, 0 unjustified; the I2 lines; S2, S3, S5, S12; new
  entry-checker rules for S4;
- integ-fix-p4 `d37d2a5c`: the `scripts/` lines;
- integ-fix-p5 `506c131f`: S9, S13, S15 and a docs sweep.

Filed:
- #1358 (S11, re-measure g13/g14/g15/g22);
- #1359 (`test-oplib-shaders` fails on nvcc hosts, the same on main
  `2d6d4d01`; found by P4).

Bar at `51b5d899`: all rc=0, ARM64 `make test` at the default cap.

### Integration critic round 2 (`51b5d899`, `critic/integration-r2.md`): FAIL on I6

I2 passes. One line was missed in round 1: `README.md:18` "Boots via
kexec". Fixed in `0289208f`, together with:
- R2: the checker rejects a second return, a goto, or a
  `#define boot_entry_supported`, with three self-tests;
- R1: the residue record's scope note.

`110fc447` updates the ADR's description of the checker.

### Integration critic round 3 (`110fc447`, `critic/integration-r3.md`): PASS

All eight cells pass, with no failure to block on. T1 lists three mutations
the checker still accepts: a `#define` of `slmos_boot_source`, a `#define`
of the refusal's name, and an inline `ret` in the refusal body. Each needs a
deliberate edit to `main.c`. They are left as noted limits of the checker,
not changed after the pass. T2: a CI matrix run at the final head is
started.

### Closing (after the integration critic passed)

- PR #1360 is open and not merged.
- Closed as not planned ("kexec sunset, ADR 0018, PR #1360"): #564, #583,
  #657, #819, #1031, #1090, #1094, #1189, #1291, #1294, #1296, #1344.
- #1139 and #1228 are closed with the 41-boot count. The wording follows
  the integration critic's S16: the trigger path is removed and the issue
  was not reproduced; no cause is claimed.
- Not closed:
  - #1252, with a comment listing the remaining gates;
  - #1128, which also covers Pi 5;
  - #1191, whose ramdisk bullet is not about kexec;
  - #1353 and #1358, the follow-ups.

### Scheduler self-test

The scheduler self-test fired at 2026-12-04T22:58:22Z, after PR #1360 was
opened. No action was taken.

## Dissent

(Every point where a critic and a builder, or the integration critic and
the orchestrator, disagreed, with both positions.)

- **P2 past the round limit.** The brief: at most 4 critic rounds per
  component, then mark it blocked and report. P2's round 4 failed on six
  comment passages; its critic said none would block and recommended fixing
  them at integration. Orchestrator: P2 is reported as blocked by the rule,
  but integration and P6 go ahead, because the failing items are comments
  with no effect on any build, test or boot. The fixes are a separate
  orchestrator commit that the integration critic grades. The user may
  prefer to treat P2 as unfinished; the PR keeps the commit separate so it
  can be judged alone.
- **P5 past the round limit.** Same as P2: round 4 failed P5.6 by the
  letter on three statements; its critic would not block. They are fixed in
  a separate orchestrator commit for the integration critic to grade.
