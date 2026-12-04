# P4 builder brief: scripts, tooling and CI (kexec sunset Phase 3, #1252)

Read `../common-rules.md` and `../step0-decisions.md` (D1-D7) first.
Both are under
`/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Phase-3/docs/archive/structural/sunset-3/`.

- **Branch:** `kexec-sunset/p4-tooling`, off the benchmark sha.
- **Inventory:** parity-0 §6.2. Its "Replace first" rows were replaced in
  Phase 1 (#1309 deploy skill, #1310 ESP images and rollback, #1311
  nano-1 loop, #1312 networking smoke: PRs #1321-#1323), so every Jetson
  row below is now Dead.

## Delete

- `scripts/jetson-kexec-slmos.sh` (`slmos-kexec`).
- `scripts/systemd/jetson/slmos-autokexec.{service,target,env}` and the
  directory, if it is left empty.
- `scripts/jetson-deploy-retry.sh` and
  `scripts/tests/test-jetson-deploy-retry-matcher.sh`.
- `scripts/tests/test-jetson-kexec.sh`.
- `scripts/tests/test-jetson-kexec-networking-smoke.sh` and its
  `-local.sh`.
- `scripts/tests/jetson-gpu-lockdown-probe.sh`.
- The Linux GPU helpers: `scripts/gpu-channel-helper.c`,
  `scripts/gpu-kernel-*.c`, `scripts/gpu-launch-common.{c,h}` and
  `scripts/jetson-channel-helper-rollback.md`.
- `scripts/arm-smmu-noshutdown/`, `scripts/tegra-xusb-noshutdown/`,
  `scripts/slmos-pcie-keepalive/` and `tools/nvgpu-patches/`.
- The Makefile's `mnist-shaders` helper copy (the part that copies or
  builds for the Linux helpers; parity-0 says `Makefile:1129-1145` at an
  older sha). Keep whatever the kernel build itself needs (the
  in-kernel shaders, `test-ensure-oplib-shaders`). Show in your final
  message that the Jetson build and `make test` still pass.
- Any Makefile target, `make test` prerequisite, or CI step that only
  ran one of the deleted scripts.

## Edit

- `.claude/skills/deploy-and-test/SKILL.md`: remove the deprecated
  `--kexec` option, the "Jetson (deprecated): Linux, then kexec" steps,
  and every kexec branch in Steps 2, 4 and 5, the `--runs` loop and the
  restore/keep notes. Keep the UEFI-direct flow word for word except
  where a sentence contrasts it with kexec. Keep Pi 5 unchanged.
- `.claude/skills/slmos-review/SKILL.md`: fix the boot-path rule (around
  `:77`) for a Jetson that boots UEFI-direct only, and that refuses any
  other entry (ADR 0018). x86-64 keeps GRUB Multiboot2 as supported, with
  its kexec variants as a lab harness.
- `scripts/ci/build_matrix.py`: drop the `JETSON_XHCI_REBOOT_ON_NOOP` cell
  (the only Jetson kexec-specific switch; P2 removes the CMake option).
  Every other cell stays, including the x86 `kexec` and `bzimage` cells.
  If the module has a self-test or a `markdown` inventory, keep it
  consistent.

## Do not touch (x86-64, out of scope)

`scripts/x86-kexec-slmos.sh`, `scripts/x86-kexec-deploy.sh`,
`scripts/make-bzimage.py`, `scripts/tests/verify-kexec-build.sh`, the
Makefile's `kernel-kexec` / `kernel-bzimage` / `kexec-verify` /
`kexec-deploy` targets and variables, `scripts/check-build-signatures.sh`
and `scripts/tests/test-build-order.sh` x86 variants, and the CI
`kexec` / `bzimage` cells.

## Docs are not yours

P5 owns `docs/` (including `docs/deploy/jetson-kexec.md` and
`docs/deploy/jetson-helper-setup.md`), the root, `kernel/` and `runtime/`
`CLAUDE.md`, and the remaining wording in `help.c`. Don't edit them. List
in your final message every file under `docs/`, the `CLAUDE.md` files or
`kernel/src/help.c` that references a script you deleted, so P5 can remove
the reference.

## Bar (a blind critic grades it)

1. Nothing left in the tree references a deleted script or directory,
   by grep, except `docs/` (P5), the three `CLAUDE.md` files (P5),
   `docs/archive/` (history, kept) and this run's files under
   `docs/archive/structural/sunset-3/`. Deliverable:
   `docs/archive/structural/sunset-3/P4/refs.md` on your branch, with the
   grep commands you ran (one per deleted path's basename) and their
   output at your head, including the excluded hits listed separately.
2. `make test` (QEMU ARM64) and `make test PLATFORM=X86_64` pass, and
   `make kernel PLATFORM=JETSON_ORIN_NANO`,
   `make kernel-kexec PLATFORM=X86_64` and
   `make kernel-bzimage PLATFORM=X86_64` build. Report the result lines.
3. `python3 scripts/ci/build_matrix.py markdown` (or the module's own
   check) shows the Jetson switch gone and the x86 `kexec` and `bzimage`
   cells present. Push the branch. The orchestrator runs the CI matrix
   (report-only) on it.
4. Every §6.2 Dead item in your list is gone, and every x86 item is
   untouched (the critic diffs it).
