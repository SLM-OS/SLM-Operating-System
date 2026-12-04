# P1 builder brief: ADR 0018 (kexec sunset Phase 3, #1252)

Read `../common-rules.md` and `../step0-decisions.md` first (absolute
paths under
`/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Phase-3/docs/archive/structural/sunset-3/`).

- **Branch:** `kexec-sunset/p1-adr`, off the benchmark sha.
- **Files you own:** `docs/adr/0018-jetson-uefi-direct-only.md` (new),
  `docs/adr/0010-kexec-vs-uefi-direct.md` (status line and a pointer
  only), `docs/adr/README.md` (index row). Nothing else.

## What the ADR records

Use the format of the existing ADRs: Status, Context, Decision,
Alternatives considered, Consequences, Evidence. Look at
`docs/adr/0010-kexec-vs-uefi-direct.md` and two or three others. Every
claim needs a source: a file:symbol, an issue or PR number, a commit, or a
dated user decision.

1. **Jetson boots UEFI-direct only.** The kexec path (the `slmos-kexec`
   helper, the Linux GPU helpers, inherited XUSB/PCIe/GPU/camera state,
   and the `!boot_source_is_uefi()` arms in Jetson drivers) is removed.
   Every cold gate that was conditional on `boot_source_is_uefi()` on
   Jetson (EMC floor, GA10B cold run, XUSB cold bring-up, and the camera
   I2C / C8 / NIC refusals) is unconditional on Jetson.
2. **The refusal** exactly as `step0-decisions.md` D5 states it: the
   function names (`boot_entry_supported_on` / `boot_entry_supported` in
   `kernel/include/boot_source.h`), where it runs (in `kernel_main` after
   `uart_init()` and the banner, before `dtb_parse`), what ran before it
   on a Jetson boot, the exact message, the halt (DAIF masked, `wfe`
   loop, no PSCI, no reset), the `make check-jetson-entry-order` host
   check, and the QEMU test.
3. **`slmos_boot_source`:** `BOOT_SOURCE_DIRECT` still means QEMU
   `-kernel`, the Pi 5 firmware and x86-64 Multiboot2 (and the x86 kexec
   lab harness). `BOOT_SOURCE_UEFI` means the EFI stub ran (Jetson,
   QEMU UEFI). On Jetson, DIRECT is refused.
4. **x86-64:** GRUB Multiboot2 is the supported path. `make kernel-kexec`,
   `make kernel-bzimage`, `kexec-verify`, `kexec-deploy`, their linker
   scripts, scripts and CI cells stay as a lab-only GPU research harness
   until #185 is answered (SEC2 unlock; see ADR 0010 and
   `docs/x86-64-gpu-inference-status.md`). Nothing x86 changes in this
   phase.
5. **Exemptions E1-E7** (`docs/archive/structural/parity-0.md` §4) and the
   user's decisions on them (2026-12-02, recorded on #1252): E1-E5
   accepted as exemptions; E6 (power mode, #1316) and E7 (MNIST HMMA,
   #1315) accepted as exemptions from the parity bar, and their issues stay
   open as feature items; #1253 does not block the sunset. #1314 (E1) was
   closed as not planned. **E1 as applied (D7, user 2026-12-04):** E1 is
   the kexec per-op weights pool and its staging; `ForwardPath::PerOp`
   (the per-op operator-library path on the cold channel, which
   `Session::open` starts on and the golden tests use) is kept. State
   that correction to parity-0 §6.1.
6. **Phase 2 rulings** (user, 2026-12-03, recorded on #1252):
   - #1338 was a parity blocker (closed by #1345).
   - #1145, #1341 and #1340 are not parity blockers: they are UEFI-only
     capabilities that kexec fails.
   - The MNIST rows run under `lua-admin` are accepted.
   - `slm gpu golden` is UEFI-only, not a parity item.
   - The C1 (e) clock caveat is accepted.
   - Phase 2b's verdict was "parity holds" (#1348).
   - The entry run's verdict was "ready for Phase 3" (#1352).
   - #1204 was closed in Phase 3 Step 0 as not reproducing: at matched
     clocks, kexec is the slower path (K1: cross-cluster ratio
     UEFI/kexec 0.763 at 1344 MHz).
7. **The Step 0 "Re-evaluate" decisions** D1-D4 from `step0-decisions.md`,
   each with its decision, code path and reason. State them as the code
   will be after removal: for example, "the first-install double dispatch
   is kept on the cold path" and "the MPIDR check stays skipped on Jetson
   because ...".
8. **Kept items** that both paths used and that stay, each with a one-line
   reason (parity-0 §6.1 "Keep" rows): the local-handoff structs and
   validators (`struct ga10b_channel_handoff`, `ga10b_validate_handoff`,
   `ga10b_v7_validate_handoff`, `ga10b_bringup_install_handoff`,
   `ga10b_bringup_handoff`, `ga10b_bringup_handoff_is_local`; the cold
   path builds local handoffs), `tegra_cpufreq` NDIV sync, `camrtc_init`,
   BPMP IVC resync, `uart_tegra.c` raw mode, the watchdog disable, CLREX,
   the DAIF mask at `primary_cpu`, and the `PMM_MAX_USER_RESERVES` API.
9. **Consequences:** among them, the ~50 ms DRAM handoff scan
   (`ga10b_handoff_reserve.c`) is gone from every boot. Board-side kexec
   leftovers (`/usr/local/bin/slmos-kexec*`, the `slmos-autokexec` units,
   the extlinux entries) remain on the lab boards until the owner removes
   them. And the QEMU DIRECT arms in `i2c_tegra_cold`, `imx219`,
   `pcie_c8_guard` and `slm_prog` stay, relabelled as QEMU.

ADR 0010: change its status to `Superseded by ADR 0018
(0018-jetson-uefi-direct-only.md), 2026-12-04` and leave the body as the
historical record. Add the README index row for 0018 and mark 0010
superseded there, in whatever form the README uses.

## Bar (a blind critic grades it)

The critic reads the ADR against the code on the P2 branch
(`kexec-sunset/p2-kernel`, which removes the kexec code) and finds every
decision that code makes stated in the ADR, and nothing the ADR states
missing from the code. Write the ADR so each decision names the symbol or
file that carries it, so the critic can check it. Where P2's code is not
ready when you write, follow `step0-decisions.md`: P2 implements that
document.

Deliverable: the three files on your branch, pushed. Final message as in
`common-rules.md`.
