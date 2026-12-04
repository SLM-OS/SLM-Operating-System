# Critic assignment: P4, scripts, tooling and CI

- **Branch:** `origin/kexec-sunset/p4-tooling`. Diff:
  `git diff 2d6d4d01..origin/kexec-sunset/p4-tooling`.
- **Inventory:** `docs/archive/structural/parity-0.md` §6.2, the script,
  tooling, skill and CI rows, and §6.3 (the x86-64 items, which must be
  **untouched**). The §6.2 "Replace first" rows were replaced in Phase 1
  (#1309-#1312, PRs #1321-#1323), so they count as Dead here. The doc
  rows of §6.2 (`docs/...`, the root `CLAUDE.md`, ADR 0010) and
  `known-failures-jetson-1109.txt` belong to other components.
- **Item list for this component:**
  - `scripts/jetson-kexec-slmos.sh`
  - `scripts/systemd/jetson/slmos-autokexec.{service,target,env}`
  - `scripts/jetson-deploy-retry.sh`
  - `scripts/tests/test-jetson-deploy-retry-matcher.sh`
  - `scripts/tests/test-jetson-kexec.sh`
  - `scripts/tests/test-jetson-kexec-networking-smoke.sh` (+ `-local.sh`)
  - `scripts/tests/jetson-gpu-lockdown-probe.sh`
  - `scripts/gpu-channel-helper.c`, `scripts/gpu-kernel-*.c`,
    `scripts/gpu-launch-common.{c,h}`,
    `scripts/jetson-channel-helper-rollback.md`
  - `scripts/arm-smmu-noshutdown/`, `scripts/tegra-xusb-noshutdown/`,
    `scripts/slmos-pcie-keepalive/`, `tools/nvgpu-patches/`
  - the Makefile `mnist-shaders` helper copy
  - the deprecated `--kexec` steps in
    `.claude/skills/deploy-and-test/SKILL.md`
  - the boot-path rule in `.claude/skills/slmos-review/SKILL.md`
  - the `JETSON_XHCI_REBOOT_ON_NOOP` cell in
    `scripts/ci/build_matrix.py` (the only Jetson kexec-specific
    switch; every x86 cell stays)

## Bar cells

| Cell | Requirement |
|---|---|
| P4.1 | Every item in the list is gone or edited as stated. |
| P4.2 | Every x86-64 item (§6.3) is untouched: show `git diff --stat` limited to those paths (empty), and check the x86 `kexec` / `bzimage` CI cells are still in `scripts/ci/build_matrix.py`. |
| P4.3 | Nothing left in the tree references a deleted script or directory, by grep, except `docs/` (another component), the three `CLAUDE.md` files (another component), `docs/archive/` and `docs/archive/structural/sunset-3/`. Run one grep per deleted basename yourself, and compare with `docs/archive/structural/sunset-3/P4/refs.md` on the branch. Also check `kernel/src/help.c` hits are listed for the other component, not silently left. |
| P4.4 | The deploy skill has no kexec branch left; the UEFI-direct and Pi 5 flows are unchanged except for sentences that contrasted them with kexec (diff them). The slmos-review rule matches "Jetson boots UEFI-direct only and refuses any other entry; x86 GRUB Multiboot2 supported, x86 kexec variants a lab harness". |
| P4.5 | **Run yourself** in a scratch worktree of the branch head, under `nice -n 10`, one at a time, with PATH including `/opt/arm-gnu-toolchain/bin` and `~/.cargo/bin`: `make test`, `make test PLATFORM=X86_64`, and the builds `make kernel PLATFORM=JETSON_ORIN_NANO`, `make kernel-kexec PLATFORM=X86_64` and `make kernel-bzimage PLATFORM=X86_64`. Also `python3 scripts/ci/build_matrix.py markdown`. |
| P4.6 | The CI matrix run on the branch (report-only) is green. The orchestrator gives the run URL in your prompt; read it with `gh run view <id>` (read-only). Every job must have succeeded. |

## Benchmark results

`/tmp/claude-1000/s/616464702231/scratchpad/benchres/` (`make-test-arm64.log`,
`make-test-x86.log`).

## Output

`/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Phase-3/docs/archive/structural/sunset-3/critic/P4-r<N>.md`
