# P5 builder brief: docs (kexec sunset Phase 3, #1252)

Read `../common-rules.md` and `../step0-decisions.md` (D1-D7) first.
Both are under
`/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Phase-3/docs/archive/structural/sunset-3/`.

- **Branch:** `kexec-sunset/p5-docs`, off the benchmark sha.
- **The world the docs describe after this phase:** Jetson boots
  UEFI-direct only. A Jetson boot that does not come through the EFI stub
  prints `unsupported entry: Jetson boots UEFI-direct only (boot source:
  ...); halting` and halts (ADR 0018, written by P1 in parallel; D5 has
  the exact rule). Every cold bring-up (USB/XUSB, RJ45 on PCIe C8, GPU,
  camera I2C, EMC floor) runs on every Jetson boot. The deploy path is
  `scripts/jetson-uefi-deploy.sh` and the `/deploy-and-test` skill from SD
  Linux. x86-64: GRUB Multiboot2 is supported, and the x86 kexec /
  bzImage variants stay as a lab-only GPU research harness until #185: x86
  docs keep their kexec content.
- **Kept on Jetson** (describe as current, without kexec framing):
  `tegra_cpufreq` NDIV sync, camrtc RCE power-up, BPMP IVC, `uart_tegra`
  raw mode, the watchdog disable, CLREX, the DAIF mask, the SPAN/PAN
  invariant (D3), the first-install double dispatch (D1), and
  `ForwardPath::PerOp` (D7).

## Files

1. **Archive** (`git mv` into `docs/archive/`, the layout the archive
   already uses, with a one-line "Archived 2026-12-04: Jetson kexec boot
   removed (ADR 0018, #1252)" note at the top):
   `docs/deploy/jetson-kexec.md` and `docs/deploy/jetson-helper-setup.md`.
   Fix every link to them.
2. **Rewrite the Jetson sections** of: root `CLAUDE.md` (the "Jetson
   Hardware" section, the build commands' Jetson comments, the Known
   Issues: keep each solved kexec issue as one line of history, or move it
   under a "History (kexec, removed in ADR 0018)" heading, not as current
   guidance), `kernel/CLAUDE.md` and `runtime/CLAUDE.md` (kexec-era Jetson
   statements, for example the context-switch ledger's "Jetson kexec", and
   the `slmos-kexec` reproducer notes), `docs/architecture.md`,
   `docs/jetson-boot.md`, `docs/lab-operations.md`, `docs/setup.md`,
   `docs/testing.md` (except its known-failures text, which is P3's, D6.1),
   the fact sheets (`docs/fact-sheets/*.md`), `docs/getting-started.md`,
   `docs/gpu.md`, `docs/gpu-compute.md`, `docs/demo.md`,
   `docs/building.md`, `docs/deploy/README.md` and
   `docs/deploy/jetson-uefi-direct.md`, plus the remaining kexec wording in
   `kernel/src/help.c` (D6.1: `:738-740, 1121, 1180-1188, 1231, 1247-1249,
   1330-1331, 1349-1351, 1776` at the benchmark, and user-facing strings in
   `shell_sys.c:5230, 5250`, but not the help entries of verbs P2 deletes:
   `nvgpu inherit`, `channel`, `instdump`, `rebuild-gmmu`, `runlist-dump`,
   `fecs-stop-restart`, `fecs-newctx`, `fecs-forcectx`, `gmmu *`,
   `ce smoke`, `weights-pool smoke`, the non-cold `oplib stage`).
3. **Every parity-0 §3.3 row** (`docs/archive/structural/parity-0.md`
   §3.3) except the two code-comment rows (`CMakeLists.txt:494`,
   `spinlock.h`), which P2 owns. And every §6.2 doc row: `lab-operations.md`,
   `jetson-boot.md`, `architecture.md`, `setup.md`, `testing.md`, the root
   `CLAUDE.md`. Also `jetson-uefi-direct.md`'s setup step that checks a
   kexec boot (around `:8-10, 44, 98, 235-237` at an older sha): replace
   it with a provisioning check that needs no kexec (for example `--check`
   output plus a `kernel status` on the first UEFI boot; use what
   `scripts/jetson-uefi-deploy.sh` and the deploy skill offer).
4. **References to scripts P4 deletes:** remove or rewrite every mention
   outside `docs/archive/` of `jetson-kexec-slmos.sh` / `slmos-kexec`,
   `slmos-autokexec`, `jetson-deploy-retry.sh`, `test-jetson-kexec.sh`,
   `test-jetson-kexec-networking-smoke*.sh`, `jetson-gpu-lockdown-probe.sh`,
   `gpu-channel-helper`, `gpu-kernel-*`, `gpu-launch-common`,
   `jetson-channel-helper-rollback.md`, `arm-smmu-noshutdown`,
   `tegra-xusb-noshutdown`, `slmos-pcie-keepalive` and `nvgpu-patches`.
   The board-side copies stay on the lab boards (D6.3); a doc may say so,
   once, in `lab-operations.md`.
5. **Benchmark figures:** the Jetson rows of `docs/benchmarks.md`
   (parity-0 cites `:839-856`) and `docs/cross-platform-inference-bench.md`
   (`:126-131`) were measured on the kexec path at 1344 MHz CPU / 25 W.
   They are replaced with P6 (g)'s measurements on the integrated
   production image at the UEFI default clocks, which come later. Now:
   mark each such row or block with `<!-- P6(g) pending -->`, keep the old
   figures in place, and add nothing new. In your final message, list the
   exact rows and what each measures (command, model, metric, clock), so
   P6 measures the same thing. A later P5 round fills them in.
6. Also check: `docs/adr/` is P1's (don't edit). `docs/archive/` stays as
   history (don't edit, except the moved files' note). x86 docs
   (`docs/x86-64-gpu-inference-status.md`, `docs/deploy/x86-64-ssd.md`)
   keep their kexec content.

## Bar (a blind critic grades it)

The critic reads every doc you touch against the merged code (P2's branch)
and ADR 0018 (P1's branch), and finds no claim that kexec is available,
primary or needed on Jetson, and no stale figure (the P6 (g) cells are
graded in the later round). Also deliver
`docs/archive/structural/sunset-3/P5/touched.md` on your branch: one row
per §3.3 / §6.2 row and per file you touched, with what changed, and
the output of
`grep -rniE 'kexec|slmos-kexec|helper channel|inherit' docs CLAUDE.md kernel/CLAUDE.md runtime/CLAUDE.md kernel/src/help.c --exclude-dir=archive`
at your head, each remaining hit with a one-line justification (x86
harness, history, generic use).
