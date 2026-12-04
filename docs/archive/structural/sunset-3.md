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
| P1 ADR | built (`38c69a9d`, ADR 0010 links repointed); re-check against P2's final head, then critic | 0 | - | - |
| P2 kernel + runtime | building (early push `24a87a5a`) | 0 | - | - |
| P3 tests | built (`e826416c`); critic waits for P2's final head | 0 | - | - |
| P4 scripts, tooling, CI | round 1 FAIL (P4.3); fixing round 2 | 1 | 5 / 1 | F3 comment, F4 kexec wording; P4.3 hits reassigned, re-check on integration |
| P5 docs | built (`fa53c82e`); critic waits for P2's final head | 0 | - | P6 (g) cells pending |
| Integration | not started | - | - | - |
| P6 hardware | not started | - | - | - |
| Integration critic | not started | - | - | - |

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

## Dissent

(Every point where a critic and a builder, or the integration critic and
the orchestrator, disagreed, with both positions.)
