# P2 builder brief: Jetson kernel and runtime deletions (kexec sunset Phase 3, #1252)

Read `../common-rules.md` and `../step0-decisions.md` (D1-D7) first.
Both are under
`/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Phase-3/docs/archive/structural/sunset-3/`.

- **Branch:** `kexec-sunset/p2-kernel`, off the benchmark sha.
- **First commit:** `git cherry-pick 953f738b31bdfb275408911a826d31618b4f312c`
  (the shared base commit, `boot_entry_supported_on/_supported` in
  `kernel/include/boot_source.h`).

## Scope: parity-0 §6.1, every row

`docs/archive/structural/parity-0.md` §6.1 (line numbers there are older;
find items by name):

**Delete (Dead):**
- `kernel/gpu/nvidia/ga10b_handoff_reserve.c` and `.h`, and their calls
  in `kernel_main` (`ga10b_kexec_l2_flush_early`,
  `ga10b_kexec_handoff_register_reserves`). This also removes the ~50 ms
  DRAM handoff scan from every boot.
- `ga10b_gmmu_enum.c`.
- `ga10b_ce.c` and `.h`, and their callers (`oplib_weights_pool.c`, and
  the `shell_sys.c` call sites).
- `ga10b_gmmu.c`, **after** moving `ga10b_phys_in_dram` (used by
  `ga10b_bringup.c`) to a file that stays (for example `ga10b_bringup.c`
  itself, or a small header). Keep its behaviour byte-identical.
- In `ga10b_bringup.c`: `ga10b_bringup_inherit`,
  `ga10b_find_handoff_in_range`, `ga10b_find_handoff_of_kind_in_range`,
  `ga10b_resolve_handoff_of_kind`, `find_handoff_scan_kind`,
  `ga10b_bringup_channel`, `ga10b_bringup_channel_kind`, the `!local`
  ctxsw kick, and the FECS probe helpers. Also the **#1344 pre-v7 path**
  in `ga10b_bringup_launch_kernel` (runs only with a v5/v6 handoff a Linux
  launcher wrote; #1344 lists the call sites).
- `slm_ffi.c`: the inherit arm of `ensure_bringup` (the final `else`), the
  weak `slm_gpu_get_handoff_phys`, and `slm_gpu_handoff_v1_t` in
  `gpu_handoff.h` (keep the `SLM_GPU_OP_*` / tier / dtype enums).
- The kexec branches in `oplib_pool.c` (`kexec_as_*`,
  `stage_into_helper_region`), `oplib_weights_pool.c` (the kexec weights
  pool) and `oplib_dispatch.c`.
- `runtime/src/inference/gpu_slm.rs`: `Handoff`, `HandoffHeader`,
  `try_from_kernel`.
- **E1 per D7:** the kexec per-op weights pool, its per-op staging and the
  staging messages (`runtime/src/slm/registry.rs` around
  `gpu_load_message`; the pool arms go, and the program message and the
  "no GPU" message stay as the code needs). **`ForwardPath::PerOp`
  stays**: reword its doc comment (`session.rs`) to describe the
  cold-channel operator-library path, without "(kexec boots)".
- `xhci.c`: `xhci_log_inherited_dcbaa`, the slot-1/slot-3 handoff loaders,
  `xhci_scrub_inherited_slots`, `xhci_log_inherited_slot_ep0`, their
  globals, and `xhci_slot3_handoff.h`. `xhci_device.c`: `xhci_stale_*`,
  `xhci_inherited_slot1_matches_active_port`,
  `xhci_patch_inherited_address`, `xhci_prepare_slot3_fixed_mirror`,
  `xhci_try_adopt_inherited_slot{,1}`, `xhci_debug_reprime_adopted_ep0`,
  the `xhci_probe_*` one-shots, and the BSR=1 path (`cold_address` becomes
  unconditionally true). `xhci_xfer.c`: the `adopted_inherited` branches.
  `xhci_attach.h`: the STALE state.
- `ncmem.h` / `ncmem.c`: shrink the slot-3 NC prefix from `0x5000` to
  `0x1000` and update `test_vmm.c`'s pin to match (that test change is
  yours).
- `usb_core.c` per **D2**: keep and relabel the address-reuse branch,
  delete the Jetson child `ADDRESS_DEVICE(BSR=0)` sync and
  `xhci_sync_child_address_bsr0`, and reword the retry comment.
- `slm_ffi.c` per **D1**: keep the warmup and the throwaway on the cold
  path, renamed "first-install", with comments rewritten.
- `CMakeLists.txt` `JETSON_XHCI_REBOOT_ON_NOOP` (the option, the
  definition) and its `xhci.c` arm. (The `scripts/ci/build_matrix.py`
  cell is P4's.)
- **E3 shell verbs and their help entries:** `nvgpu inherit`, `channel`,
  `instdump`, `rebuild-gmmu`, `runlist-dump`, `fecs-stop-restart`,
  `fecs-newctx`, `fecs-forcectx`, `gmmu *`, `ce smoke`,
  `weights-pool smoke`, and the non-cold `oplib stage`. Keep
  `nvgpu cold [step|recover|race|check]`, `nvgpu oplib cold`,
  `nvgpu oplib smoke` and every other verb. Delete only the help-text
  entries of deleted verbs (P5 rewrites the remaining kexec wording in
  `help.c`; see D6.1).

**Become unconditional on Jetson:** the EMC floor gate (`main.c` around
`:758`), the GA10B cold gate (`main.c` around `:813`) and the XUSB cold
gate (`xhci.c` around `:2018`). On Jetson the `boot_source_is_uefi()`
condition goes, because the refusal guarantees it. Keep each in its
current place in the boot order.

**QEMU DIRECT arms stay, relabelled:** `i2c_tegra_cold.c` (`!uefi_boot`
arms), `imx219.c`, `pcie_c8_guard.c` (the -21 arm) and `slm_prog.c`
(`SLM_PROG_WHY_KEXEC`) keep their DIRECT behaviour for the QEMU tests
(`test_c8_guard.c`, `test_camera.c`, `test_slm_prog.c`). Relabel names,
comments and strings to "not a UEFI boot (QEMU DIRECT)", not kexec. Keep
numeric return codes and public names that tests or the shell use;
where a name contains `KEXEC`, add the new name and keep the old one only
if a test still needs it (say which).

**Keep:** everything §6.1 marks Keep: `struct ga10b_channel_handoff`,
`ga10b_validate_handoff`, `ga10b_v7_validate_handoff`,
`ga10b_bringup_install_handoff`, `ga10b_bringup_handoff`,
`ga10b_bringup_handoff_is_local` (the cold path builds local handoffs);
the SPAN/PAN fix-up (**D3**, rewrite the comment); the MPIDR skip (**D4**,
rewrite the comment); `tegra_cpufreq` NDIV sync, `camrtc_init`, BPMP IVC
resync, `uart_tegra.c` raw mode, the watchdog disable, CLREX and the DAIF
mask (reword comments that say kexec, keep the code); and
`PMM_MAX_USER_RESERVES` (the API and its value stay unchanged: no
unmeasured change).

**Add the refusal** exactly as D5 says: in `kernel_main`, on Jetson,
after `uart_init()` and the banner, before `dtb_parse`:
`if (!boot_entry_supported(slmos_boot_source))`, print the one line, mask
DAIF and loop on `wfe`. Add the `make check-jetson-entry-order` host check
(script and self-test, on the pattern of `check-cam-i2c-cold-order`), and
add it to the `test:` prerequisites. Rewrite the `boot_source.h` header
comment for the one-supported-entry world (drop "kexec from Linux" as a
Jetson mode, except as history).

Code comments that §3.3 lists in code files are yours too:
`CMakeLists.txt` "canonical kexec workflow" (the telnetd default needs a
reason that is true now, or keep the default and state the real reason)
and `kernel/include/spinlock.h` (the "exclusive monitor broken after
kexec, skip locking" text; SKIP_LOCKING itself was removed in #166).

## Tests

P3 owns the parity-0 §6.1 test list. Your build breaks where a test
references code you delete. In that case delete exactly the §6.1-listed
tests (`test_ga10b_bringup.c` `test_inherit_*`, `test_scanner_*`,
`test_reserve_*`, `test_resolve_handoff_prefers_boot_record`,
`test_l2_flush_early_*`; all of `test_ga10b_ce.c` and `ce_stubs.c`;
`test_gpu.c`'s `test_l2_flush_early_ran_before_pmm_init`;
`test_xhci_device.c`'s STALE timeline; runtime `kexec_reports_per_op_staging`
and the `gpu_slm.rs` Handoff tests), in **one separate commit** titled
`tests: remove dead kexec tests (parity-0 §6.1 list)`. Edit only what the
build needs beyond that. Don't add new tests for the refusal decision
logic (P3 does), but the `check-jetson-entry-order` self-test is yours.

## Interfaces to keep

Every shell verb not listed in E3; every FFI symbol the Rust runtime or
Lua still calls (run `make runtime-test` and the QEMU suite to prove it);
the C8 guard return codes -20..-24; `TEGRA_I2C_ERR_NOT_POWERED` (-6),
`IMX219_ERR_BUS_WEDGED` (-7) and `slm.camera.ERR_NOT_POWERED` (-4);
`SLM_PATH_*`; Pi 5, QEMU and x86-64 behaviour (unchanged: x86 kexec is out
of scope, and every x86 target still builds).

If any change touches `kernel/sched/`, the context switch or the task
lifecycle, say so in your final message. The orchestrator then adds a
context-switch ledger row measured on hardware. Avoid such changes.

## Bar (a blind critic grades it)

1. Every §6.1 Dead item is gone, and every Keep item is kept (D1-D4 and D7
   applied).
2. These pass on your branch head, each run by you: `make test` (QEMU
   ARM64), `make test PLATFORM=X86_64`, `make runtime-test`,
   `make test-ga10b-bringup`, `make check-braces`. These build:
   `make kernel PLATFORM=JETSON_ORIN_NANO`,
   `make kernel PLATFORM=RASPI5`, `make kernel-kexec PLATFORM=X86_64`,
   `make kernel-bzimage PLATFORM=X86_64`. Report each result line.
3. **Residue file** `docs/archive/structural/sunset-3/P2/residue.md` on
   your branch: the full output of
   `grep -rniE 'kexec|inherit|handoff_v1|helper channel|slmos-kexec' kernel/ runtime/ host-tools/`
   at your head, one row per hit (file:line | text | class | one-line
   justification). Class is one of: x86 harness, local handoff, QEMU
   DIRECT, comment history, other (explain). Generic uses of "inherit"
   (for example "inherits the parent's priority") count as "other: not
   boot-related". Every hit is listed: no globs, no "and similar".
