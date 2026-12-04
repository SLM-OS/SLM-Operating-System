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
| P1 ADR | building | 0 | - | - |
| P2 kernel + runtime | building | 0 | - | - |
| P3 tests | building | 0 | - | - |
| P4 scripts, tooling, CI | building | 0 | - | - |
| P5 docs | building | 0 | - | - |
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

## Board states (Step 1b)

| Board | Before | After |
|---|---|---|
| jetson-nano-2 | off. `--check`: fsck clean; `SLMOS.efi 9193472 e639471193f089e7`; BootCurrent 0001; BootOrder `0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006`; Boot0009 "SLM-OS Direct", Boot000E "SLM-OS NVMe"; no BootNext, `.prev` or session leftovers. SD Linux still has `/usr/local/bin/slmos-kexec{,.prev,.pre-1029,.pre-1057}` and extlinux entries "1: SLM-OS", "2: Linux -> auto-kexec SLM-OS" (D6.3). | - |
| jetson-nano-1 | (recorded at P6 (d)) | - |
| pi-5-1 | (recorded at P6 (e)) | - |

## Component rounds

(Filled after every round.)

## Dissent

(Every point where a critic and a builder, or the integration critic and
the orchestrator, disagreed, with both positions.)
