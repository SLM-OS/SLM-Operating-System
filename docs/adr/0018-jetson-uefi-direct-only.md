# ADR 0018: Jetson boots UEFI-direct only; any other entry is refused

Status: accepted (2026-12-04, kexec sunset Phase 3, #1252). Supersedes
[ADR 0010](0010-kexec-vs-uefi-direct.md).

## Context

ADR 0010 kept two Jetson Orin Nano boot paths in one build, kexec from L4T
Linux and UEFI-direct, selected at run time by `slmos_boot_source`
(`kernel/include/boot_source.h`). Its alternatives section already recorded
the intent to retire kexec (user, 2026-11-14); the epic is #1252.

The sunset was gated on a parity bar (`docs/archive/structural/parity-0.md`
§1, 2026-12-02): every capability that works under kexec works under
UEFI-direct, and the UEFI known-failures list has no entry the kexec list
lacks. The phases that measured it:

- **Phase 0** (`parity-0.md`, #1317): 12 gap rows, five list entries,
  proposed exemptions E1-E7 (§4) and the removal inventory (§6).
- **Decisions on §4** (user, 2026-12-02, [#1252 comment
  7340426776](https://github.com/SLM-OS/SLM-Operating-System/issues/1252#issuecomment-7340426776)):
  - E1-E5 accepted as exemptions: the per-op hybrid GPU tier, the
    channel-preserving inherit and the Linux GPU helpers, the `nvgpu`
    inherit diagnostics, xHCI adoption, and the kexec mitigations.
  - E6 (power mode, #1316) and E7 (MNIST HMMA, #1315) accepted as
    exemptions from the parity bar; both issues stay open as
    feature/performance items.
  - #1253 does not block the sunset. #1314 (E1) closed as not planned.
  - A Jetson boot that does not come through UEFI refuses to continue with
    an "unsupported entry" message.
  - x86-64: GRUB Multiboot2 becomes the supported path; x86 kexec stays as
    a lab-only GPU research harness until #185 is answered.
- **Phase 1** (UEFI lab tooling): #1309, #1310, #1311, #1312, #1187;
  merges #1320-#1325.
- **Phase 2 rulings** (user, 2026-12-03, [#1252 comment
  7396093453](https://github.com/SLM-OS/SLM-Operating-System/issues/1252#issuecomment-7396093453)):
  - #1338 was a parity blocker; it was closed by #1345.
  - #1145, #1341 and #1340 are not parity blockers: they are UEFI-only
    capabilities that kexec fails.
  - The MNIST rows run under `lua-admin` are accepted.
  - `slm gpu golden` is UEFI-only, not a parity item.
  - The C1 (e) clock caveat is accepted (UEFI 1728 MHz vs kexec 1344 MHz).
- **Phase 2b verdict: parity holds** (#1348, `docs/archive/structural/parity-2.md`).
- **Phase 3 entry verdict: ready for Phase 3** (#1352,
  `docs/archive/structural/sunset-entry.md`, merged as `84aeed15`).
- **#1204** was closed as not planned in Phase 3 Step 0: the reported UEFI
  slowdown does not reproduce. At matched clocks kexec is the slower path
  (K1: cross-cluster ratio UEFI/kexec 0.763 at 1344 MHz; 0.679 with UEFI at
  1728 MHz).

The Step 0 decisions for the removal (D1-D7) are in
`docs/archive/structural/sunset-3/step0-decisions.md` (orchestrator,
2026-12-04); this ADR records them as the code carries them.

## Decision

### 1. Jetson boots UEFI-direct only

The Jetson kexec path is removed: the `slmos-kexec` helper
(`scripts/jetson-kexec-slmos.sh`), the Linux GPU helpers
(`scripts/gpu-channel-helper.c`, `scripts/gpu-kernel-*.c`), every
mechanism for adopting Linux-left XUSB, PCIe, GPU or camera state, and the
`!boot_source_is_uefi()` arms in Jetson drivers that served a kexec boot.
The removal follows `parity-0.md` §6.1-§6.2; the kernel deletions include
`kernel/gpu/nvidia/ga10b_handoff_reserve.c`/`.h`, `ga10b_gmmu_enum.c`,
`ga10b_ce.c`/`.h`, `ga10b_gmmu.c` (its one live helper,
`ga10b_phys_in_dram`, moves unchanged into `ga10b_bringup.c`), the
`ga10b_bringup_inherit` / handoff-scan / `ga10b_bringup_channel*` family,
the inherit arm of `ensure_bringup` and the weak
`slm_gpu_get_handoff_phys` in `kernel/src/slm_ffi.c`,
`slm_gpu_handoff_v1_t` (`kernel/include/gpu_handoff.h` stays for the
`SLM_GPU_OP_*`, tier and dtype enums), the runtime handoff parser
(`Handoff`, `HandoffHeader`, `try_from_kernel` and the
`slm_gpu_get_handoff_phys` FFI shim in `runtime/src/inference/gpu_slm.rs`),
the xHCI slot-1/slot-3 adoption and STALE state
(`xhci.c`, `xhci_device.c`, `xhci_xfer.c`, `xhci_attach.h`,
`xhci_slot3_handoff.h`), and the `JETSON_XHCI_REBOOT_ON_NOOP` CMake option.
Also deleted from `ga10b_bringup.c`: the `!local` ctxsw kick in
`ga10b_bringup_launch_kernel` (`ga10b_fecs_set_current_ctx_invalid` plus
`ga10b_gmmu_force_ctx_reload`, the `[fecs-reload]` forced context reload
of the #844 recovery, which ran only on an inherited channel), the CHRAM
dump call, the FECS probe helpers, the weights-pool accessors, the
#1344 pre-v7 (v5/v6) launch path and the v3/v4 single-shot path, with
their builders `ga10b_pick_launch_payload`,
`ga10b_build_launch_kernel_with_sema_pushbuffer` and
`GA10B_LAUNCH_KERNEL_SEMA_PB_DWORDS`. `ga10b_bringup_launch_kernel` now
launches only a v7 pipeline handoff (every in-tree installer writes v7:
`ga10b_mnist_pipeline.c`, `ga10b_cold_pipelines.c`); any other handoff
fails at phase 8 ("`[GA10B-P8] handoff vN has no v7 pipeline to
launch`"). With `ga10b_bringup_channel` gone, the phased bring-up
`ga10b_bringup_run` could only stop at phase 6, so it is deleted with its
shell verb `nvgpu run` (section 5, E3): GPU channels come only from the
cold bring-up (`ga10b_cold.c`, `nvgpu cold`).
`oplib_pool_stage_to_gpu` takes no argument (the inherited channel's
instance-block address it took is gone) and stages into the cold
channel's VM only.

Every cold gate that was conditional on `boot_source_is_uefi()` on Jetson
is unconditional on Jetson, in its existing place in the boot order: the
EMC floor (`emc_hold_boot_begin()` after `bpmp_init` in `kernel_main`,
#1161), the GA10B cold run (`ga10b_cold_run()` loop in `kernel_main`,
#1088), the XUSB cold bring-up (`xusb_t234_cold_bringup()` in `xhci_init`,
#1084), the cold USB2 port pick in `xhci_hcd_port_status`
(`kernel/drivers/usb/xhci/xhci_device.c`, which loses its
`&& boot_source_is_uefi()`), and the cold-pipeline arm of `ensure_bringup`
(`ensure_bringup_cold`, #1092; `ensure_bringup` is Jetson-only code, and
with the inherit arm gone its cold arm is a plain `else`). The refusal
(section 2) is what makes this safe: no Jetson boot gets past
`kernel_main`'s first lines with any other boot source. For the same
reason the remaining Jetson-only `boot_source_is_uefi()` checks, which no
supported boot can fail, are deleted: in `slm_gpu_channel_recover`
(`kernel/src/slm_ffi.c`), in `nvgpu cold` and in the `c8` status label
(`kernel/src/shell_sys.c`).

The camera I2C, C8/NIC and SLM GPU program checks keep their DIRECT arms
(and `tegra_i2c_cam_boot_hook` and `tegra_pcie_c8_boot_hook` keep their
boot-source input),
because on QEMU they are what `test_camera.c`, `test_c8_guard.c` and
`test_slm_prog.c` exercise. On Jetson those arms are unreachable after the
refusal. They are relabelled from "kexec" to "not a UEFI boot (QEMU
DIRECT)", with the numeric codes unchanged: the C8 guard's -21 is
`PCIE_C8_REFUSED_NOT_UEFI` (`kernel/drivers/pcie/pcie_c8_guard.c`), the
SLM program reason is `SLM_PROG_WHY_NOT_UEFI` (`kernel/gpu/slm_prog.c`,
`slm_prog_reason_for`), and the `!uefi_boot` arms of
`kernel/drivers/i2c/i2c_tegra_cold.c` and the comments in
`kernel/drivers/camera/imx219.c` describe QEMU. The old names
`PCIE_C8_REFUSED_KEXEC` and `SLM_PROG_WHY_KEXEC` are deleted; the tests
use the NOT_UEFI names. `TEGRA_I2C_ERR_NOT_POWERED` (-6), `IMX219_ERR_BUS_WEDGED` (-7),
`slm.camera.ERR_NOT_POWERED` (-4) and the C8 codes -20..-24 are unchanged.

### 2. The "unsupported entry" refusal

- **Decision function:** `boot_entry_supported_on(bool jetson, uint32_t
  boot_source)` and the wrapper `boot_entry_supported(uint32_t
  boot_source)` in `kernel/include/boot_source.h` (shared base commit
  `953f738b`, cherry-picked onto the component branches, `cffba18e` on
  `kexec-sunset/p2-kernel`).
  With `jetson` true it returns `boot_source == BOOT_SOURCE_UEFI`;
  otherwise it returns true. The wrapper passes `jetson =
  defined(PLATFORM_JETSON_ORIN_NANO)`. Any value other than
  `BOOT_SOURCE_UEFI` is refused on Jetson, including `BOOT_SOURCE_DIRECT`
  and values that are neither.
- **Where it runs:** `jetson_refuse_unsupported_entry()`, called from
  `kernel_main` (`kernel/src/main.c`) in a
  `#if defined(PLATFORM_JETSON_ORIN_NANO)` block immediately after
  `uart_init()` and before `dtb_parse`. It therefore runs before
  `vmm_init`, `pmm_init`, `gic_init`, `bpmp_init` and every other driver.
  The refusal arm first prints the boot banner (`print_boot_banner()`, so
  the build stamp and sha are on the console), then the refusal line. A
  supported boot prints the banner where it always has, after
  `dtb_parse`, so console output on Pi 5, QEMU and x86-64 is unchanged.
- **What has run before it on a Jetson boot:** `boot.S` (EL2/VHE setup,
  the generic-timer disable, the SPAN/PAN fix-up of section 6, the DAIF
  mask at `primary_cpu`, BSS clear, stack); in `kernel_main`, the
  boot-time counter stamp (`slmos_ts_kernel_entry = slmos_read_counter()`),
  CLREX/SEVL/WFE (CPU-local) and the Tegra watchdog disable (two MMIO
  writes to `WDT_BASE`); and `uart_init()` on UARTC. Nothing else. (The
  kexec-era `JETSON_REBOOT_CHECKPOINT` build option, a PSCI SYSTEM_RESET
  at the top of `kernel_main`, is deleted from `main.c` and from the
  Makefile's tidy flag lists, so no build issues a PSCI call before the
  refusal.) The watchdog disable stays before
  the refusal so that a refused boot stays halted instead of being reset
  120 s later by a watchdog Linux armed.
- **On refusal:** the banner, then exactly one refusal line,
  `unsupported entry: Jetson boots UEFI-direct only (boot source: <direct load|unknown N>); halting`,
  where `N` is the raw `slmos_boot_source` value, then DAIF is masked and
  the CPU loops on `wfe` forever. No PSCI call, no reset, no other MMIO.
- **Source-order check:** `make check-jetson-entry-order`
  (`scripts/check-jetson-entry-order.py`, self-test
  `scripts/tests/test-check-jetson-entry-order.sh`), on the pattern of
  `make check-cam-i2c-cold-order`, fails unless the refusal in
  `kernel_main` comes after `uart_init()` and before `dtb_parse` (and
  before `vmm_init`, `pmm_init`, `gic_init`, `bpmp_init`, `smp_init` and
  `timer_init`), unless every statement a Jetson build runs before it is
  on an allowlist (the counter stamp, inline asm of only
  `clrex`/`sevl`/`wfe`/`dsb sy`, the two watchdog writes, `uart_init()`),
  unless the refusal function's first statement is the
  `boot_entry_supported(slmos_boot_source)` test (so a `return;` ahead of
  it is rejected) and its last are `msr daifset, #0xf` and an endless
  `wfe` loop, unless its only `return` is the decision's (no second
  return, no `goto`, no `#define` of `boot_entry_supported` in `main.c`),
  and unless the refusal function calls nothing but
  `boot_entry_supported`, `print_boot_banner`, `uart_puts` and
  `uart_printf`. It is a prerequisite of `make test`.
- **QEMU test:** `kernel/tests/test_boot_entry.c` (`test_suite_boot_entry`)
  tests `boot_entry_supported_on` over
  {`BOOT_SOURCE_DIRECT`, `BOOT_SOURCE_UEFI`, 0, 3, `0xFFFFFFFF`} for both
  values of `jetson`, plus an assertion that
  `boot_entry_supported(slmos_boot_source)` holds on the running boot (QEMU
  ARM64, QEMU UEFI and x86-64 each accept their own entry).

### 3. What `slmos_boot_source` means now

`BOOT_SOURCE_DIRECT` (the default in `.data`, `kernel/src/main.c`) means
the image was loaded at its link address: QEMU `-kernel`, the Pi 5
firmware, x86-64 Multiboot2, and the x86-64 kexec lab harness.
`BOOT_SOURCE_UEFI` means `efi_stub_entry` ran: Jetson, and QEMU UEFI
(`make test-qemu-uefi`). On Jetson, DIRECT is refused (section 2).
`boot_source_is_uefi()` stays for the QEMU DIRECT arms of section 1 and for
the boot-source log line; the Jetson-only checks are deleted (section 1).

### 4. x86-64 is unchanged

GRUB Multiboot2 (`kernel/kernel-x86_64.ld`, `0x100000`) is the supported
x86-64 path. `make kernel-kexec`, `make kernel-bzimage`, `make
kexec-verify`, `make kexec-deploy`, their linker scripts
(`kernel/kernel-x86_64-kexec.ld`, `kernel/kernel-x86_64-bzimage.ld`),
`kernel/arch/x86_64/bzimage_entry.S`, the scripts
(`scripts/x86-kexec-slmos.sh`, `scripts/x86-kexec-deploy.sh`,
`scripts/make-bzimage.py`, `scripts/tests/verify-kexec-build.sh`) and the
CI cells `kexec` and `bzimage` stay as a lab-only GPU research harness
until #185 (SEC2 unlock) is answered (ADR 0010;
`docs/x86-64-gpu-inference-status.md`). Nothing x86 changes in this phase.

### 5. Exemptions E1-E7 as applied

| ID | Exempt | As applied |
|---|---|---|
| E1 | The kexec per-op weights pool and its staging | Deleted: the helper-published (v8 handoff) weights pool and its Copy Engine bounce staging in `oplib_weights_pool.c` (the file keeps only the cold-channel pool, `oplib_cold_wpool()`, staged by CPU memcpy and clean), the `kexec_as_*` / `stage_into_helper_region` branches of `oplib_pool.c`, the kexec branches of `oplib_dispatch.c`, and the per-op staging messages and pool arms of `gpu_load_message` (`runtime/src/slm/registry.rs`). With the pool arms gone, `gpu_load_message` prints nothing for staged tensors without a GPU program (test `staged_without_program_says_nothing`); that case is not reachable on a UEFI boot where the program backend is available (P2 critic round 1, `docs/archive/structural/sunset-3/critic/P2-r1.md`, "Behaviour changes" item 8). `ForwardPath::PerOp` is **kept** (user, 2026-12-04, D7): `Session::open` starts every session on it (`runtime/src/slm/session.rs`) and only `slm launch` (`choose_path`) moves a session to Program or Cpu; on UEFI its RMSNorm and GQA go to the GPU through the cold-channel operator library (the Phase 2b R4 golden path, 80/80). Its doc comment describes that path. |
| E2 | Channel-preserving inherit and the Linux GPU helpers | Deleted (section 1). |
| E3 | `nvgpu inherit`, `channel`, `instdump`, `rebuild-gmmu`, `runlist-dump`, `fecs-stop-restart`, `fecs-newctx`, `fecs-forcectx`, `gmmu *`, `ce smoke`, `weights-pool smoke`, non-cold `oplib stage` | Deleted with their usage strings in `kernel/src/shell_sys.c`; `help.c` had no entries for them. `nvgpu oplib stage` loses only its non-cold arm (and its `<inst_hex>` argument; the usage is `stage`) and stays for the cold channel. Also deleted: `nvgpu oplib prep-rmsnorm`, which refused on a local handoff and so could only run on a kexec channel (`docs/archive/structural/sunset-3/P2/residue.md`; `dispatch-rmsnorm` is the cold-channel verb), and `nvgpu run`, which could only stop at phase 6 with -1 (section 1). Every other `nvgpu` verb stays; examples of the cold-channel diagnostic surface are `nvgpu cold [step\|recover\|race\|check]`, `nvgpu oplib cold`, `nvgpu oplib smoke`, `nvgpu oplib stage` and `nvgpu weights-pool status`. |
| E4 | xHCI slot-1/slot-3 adoption, DCBAA inherit, STALE state (#309) | Deleted, with the BSR=1 path of `device_open`: `ADDRESS_DEVICE` always uses BSR=0 (`xhci_device.c`; the `cold_address` variable is gone) and the initial attach state is `XHCI_ATTACH_WAIT_RECONNECT`. `NC_MEM_RESERVED_BYTES` shrinks from `0x5000` to `0x1000` on Jetson, the same one page as Pi 5 (`ncmem.h`/`ncmem.c`, pinned by `test_vmm.c`). Three of these deletions change UEFI-direct behaviour, because the code also ran there: `xhci_scrub_inherited_slots` (called unconditionally from `xhci_init`, it sent DISABLE_SLOT for slots a cold controller never enabled) is gone; the once-flag adoption of a full-speed root device on port 7 (`xhci_try_adopt_inherited_slot`, which used the slot-3 mirror pages in the NC prefix) is gone, so that device gets its contexts from `ncmem_alloc` like any other; and a device found only by the fallback port scan in `xhci_hcd_port_status` is enumerated on that call instead of waiting for a replug (#309's STALE state is gone). |
| E5 | Kexec mitigations | The L2 early flush (`ga10b_kexec_l2_flush_early`) and the GPU handoff reserves (`ga10b_kexec_handoff_register_reserves`) are deleted with `ga10b_handoff_reserve.c`. The SPAN/PAN fix-up is kept as a boot invariant (section 6, D3). The watchdog disable, the generic-timer disable, the UARTC LSR `dsb sy` and the early-UART skip are kept (section 7). |
| E6 | Selecting a capped power mode | Exempt from the parity bar; #1316 stays open as a feature item. |
| E7 | HMMA for the MNIST FC layer | Exempt from the parity bar; #1315 stays open as a performance item. |

Correction to `parity-0.md` §6.1, row "`registry.rs:1136-1160` per-op
staging messages; `ForwardPath::PerOp`": `ForwardPath::PerOp` is not dead;
only the kexec staging is.

### 6. Step 0 re-evaluations (D1-D4)

**D1. The first-install double dispatch is kept on the cold path.**
`kernel/src/slm_ffi.c`: on a kind's first install `ensure_bringup` (local
handoff arm, or `ensure_bringup_cold`, limited to the first install by
`g_cold_warmed`) runs the warmup `ga10b_bringup_launch_kernel(b)` and arms
`g_first_install_double_dispatch_pending[kind]`, which
`consume_first_install_double_dispatch` spends on the next user call
(`slm_gpu_run`, `slm_gpu_run_with_input`) as one throwaway dispatch. Only
the inherit arm is deleted, and the names lose "post-inherit". Reason: Bug
A (#596, the first compute dispatch returning all zeros) was never shown to
be specific to an inherited channel, and the cold channel has never run
without this safety net, so removing it would change the UEFI path's
first-call behaviour without a measurement. Cost: two extra dispatches
once per kind per boot. (Since #1870 both extra dispatches run inside the
first user dispatch, `launch_warmed_locked`, and the first one that fails
ends it.) The Linux-L2 rationale in the comments (#644's
inherit evict) goes with the inherit arm.

**D2. The address-reuse branch in `usb_enumerate_one` is kept and
relabelled; the Jetson child `ADDRESS_DEVICE(BSR=0)` sync is deleted.**
`kernel/usb/core/usb_core.c`: on Jetson, `device_open`
(`kernel/drivers/usb/xhci/xhci_device.c`) always issues `ADDRESS_DEVICE`
with BSR=0, reads the controller-assigned address from slot context DW3 and
returns the device in `USB_STATE_ADDRESS` with a non-zero address, so the
branch `state == USB_STATE_ADDRESS && address != 0` is taken for every
device. It is the BSR=0 contract: usb_core must not send its own
SET_ADDRESS, which an xHC must never see. Its log text no longer says
"inherited". The `else` branch's Jetson block (the
`usb_child_address_sync_bsr0` flag and `xhci_sync_child_address_bsr0`,
prototype and body) ran only after a BSR=1 `device_open`, which no longer
exists, and is deleted. The generic SET_ADDRESS fallback stays for other
HCDs and for `test_usb_core.c`. The initial-descriptor retry loop stays;
its comment no longer cites kexec.

**D3. The `boot.S` SPAN/PAN fix-up is kept as a boot invariant.**
`kernel/arch/arm64/boot.S`, Jetson block before `primary_cpu`: set
SCTLR.SPAN (bit 23) and clear PSTATE.PAN. UEFI-direct already enters with
SPAN=1 and PAN=0, so on the supported path it changes nothing. It is kept
because SLM-OS reads user pointers directly from kernel code (no
copy_from_user, #29), so the PAN state must be SLM-OS's own decision, not
whatever the firmware that ran before left: a firmware that entered with
SPAN=0 would bring #1079 back, and every syscall would fault on CPU 0.
Cost: five instructions on one CPU (`mrs`, `orr`, `msr sctlr_el1`,
`msr pan`, `isb`; `step0-decisions.md` D3 counted four). The comment states the invariant and
cites #1079 as history.

*Note, 2026-12-26 (#1673, ADR 0019 stage 1 part (a)):* the values are now the
opposite ones. Handlers no longer read user pointers directly, so the same
block clears SCTLR.SPAN and sets PSTATE.PAN, and every CPU does so again in
`cpu_security_init_this_cpu()`. The decision of D3 stands: the PAN state is
SLM-OS's own, not the previous firmware's.

**D4. The MPIDR boot-CPU check stays skipped on Jetson.**
`kernel/arch/arm64/boot.S`: Pi 5 and QEMU send a non-zero MPIDR to
`secondary_spin`; Jetson continues on whichever CPU entered. Reason: the
refusal of section 2 must be printed by whichever CPU a non-UEFI loader
enters on. With the check restored, a kexec issued from Linux on a CPU
other than MPIDR 0 would send the entering CPU to `secondary_spin` and
hang silently, with no refusal line. On the supported path SMP bring-up
resolves every CPU through `cpu_logical_map[]`, built from the CPU that
entered, so nothing needs the entering CPU to be MPIDR 0. That UEFI enters
on MPIDR 0 is assumed, not measured; nothing depends on it.

### 7. Kept items

Both paths used these, and they stay (`parity-0.md` §6.1 "Keep" rows);
comments that cited kexec are reworded, code is unchanged:

- `struct ga10b_channel_handoff` and `ga10b_v7_validate_handoff` (a static
  inline) in `kernel/gpu/nvidia/ga10b_channel_handoff.h`;
  `ga10b_validate_handoff`, `ga10b_bringup_install_handoff`,
  `ga10b_bringup_handoff` and `ga10b_bringup_handoff_is_local` in
  `kernel/gpu/nvidia/ga10b_bringup.c`: the cold path builds local
  handoffs and installs them through these. `ga10b_validate_handoff`
  still accepts versions 2 to 9 although the in-tree writers produce
  only v2 and v7 and only v7 has a pipeline to launch: its version
  checks are part of the validator `parity-0.md` §6.1 keeps unchanged,
  and narrowing them is a code change this ADR does not make.
- `tegra234_cpufreq_sync_to_boot_cpu()` (`kernel/drivers/tegra_cpufreq.c`,
  called from `smp_init`): after UEFI-direct boot it moves PSCI-booted
  cores down from NDIV 157 to CPU 0's NDIV (#1053, #26).
- `camrtc_init` (`kernel/drivers/camrtc/camrtc.c`): its RCE power-up
  (RCE clocks on through BPMP, reset deasserted) is what the UEFI-direct
  camera path runs (#1235).
- BPMP IVC resync (`ivc_handshake`, `kernel/drivers/bpmp/ivc.c`, called
  unconditionally from `kernel/drivers/bpmp/mrq.c`): the
  Sync/Ack/Established handshake opens the BPMP channel on every boot.
- `uart_tegra.c` raw mode (`UART_INIT_MODE 3`): the UEFI-direct console
  runs on it; UARTC is configured before SLM-OS starts.
- The Tegra watchdog disable in `kernel_main`: harmless when no watchdog
  runs, and it keeps a refused boot halted (section 2).
- The generic-timer disable in `boot.S` (`cntp_ctl_el0`, `cntv_ctl_el0`,
  `cnthp_ctl_el2` cleared): no compare value left by the firmware that ran
  before can fire before SLM-OS installs its vectors.
- The `dsb sy` before each UARTC LSR read (`kernel/drivers/uart_tegra.c`):
  without it a speculative MMIO read can return a stale LSR, and the
  barrier costs nothing on a correct read.
- The early-UART debug skip on Jetson in `boot.S` (`real_start`): the C
  `uart_init()` is the first UART access on Jetson, and nothing needs an
  earlier one.
- CLREX/SEVL/WFE in `kernel_main`: a CPU-local reset of the exclusive
  monitor and event register, independent of what ran before.
- The DAIF mask at `primary_cpu` (`msr daifset, #0xF`): exceptions stay
  masked until VBAR and the GIC are set up, whatever the loader left.
- `PMM_MAX_USER_RESERVES` (`kernel/include/pmm_internal.h`, 2048) and its
  API: `boot_models.c` uses the API; the cap was sized for the kexec
  weights extents, but shrinking it is a change nobody has measured, so
  value and API stay.

Kept although no supported boot reaches them (left in place, not
reached; removing them was not part of the parity-0 §6.1 list):

- `BackendError::NoHandoff` (`runtime/src/inference/gpu_slm.rs`): no code
  constructs it; its doc now reads "no GPU channel", and the name is from
  the removed handoff page.

Kept because the cold channel uses it: the QMD-pool placeholder in
`kernel/gpu/oplib_dispatch.c` (the single-op v7 array sets `qmd_gpu_va`
and `output_phys` to the handoff's `qmd_pool_gpu_va` so
`ga10b_pipeline_op_is_valid` passes; the cold channel's v7 handoff
carries a QMD pool).

Deleted after this ADR was first drafted (P2 round 3): the per-op
pipeline timing (`g_last_pipeline_op_ticks`,
`ga10b_bringup_last_pipeline_op_ns`, `print_last_pipeline_ops`, and the
`Last ops:` / `Last pipeline ops:` lines of `sched stats` and
`eviction stats`). Only the deleted v5/v6 path wrote it, so on every
supported boot it printed zeros.

Deleted with the rest because no supported boot reached them: the three
always-false xHCI flags (`xhci_skip_next_port_reset`,
`xhci_force_connected_disabled_reset`, `xhci_force_enabled_port_reset`)
and `xhci_try_power_cycle_port` in `xhci_device.c`; the v3/v4 path and
`ga10b_bringup_run` (section 1); the `*_KEXEC` aliases (section 1).

## Alternatives considered

- **Keep both paths (ADR 0010).** Rejected: every Jetson driver touching
  Linux-initialised hardware needed a boot-source branch, two inherited
  residues (#1079, #1207) needed mitigations, the paths diverged in
  features (ADR 0010 Consequences), and parity was shown in Phase 2b
  (#1348) and confirmed at entry (#1352).
- **On a non-UEFI Jetson entry, continue with every Linux-dependent driver
  disabled.** Rejected (user, 2026-12-02, #1252 comment 7340426776: a
  Jetson boot that does not come through UEFI refuses to continue). The
  refusal stops before any driver.
- **Refuse with a PSCI SYSTEM_OFF or reset.** Not chosen (D5): the
  refusal touches no hardware beyond UARTC and leaves the board halted
  with the line on the console (the Phase 3 check, D6.4: the line is
  present, no later init line follows within 120 s, and the board answers
  neither ping nor serial input).
- **Restore the MPIDR check on Jetson.** Rejected (D4): the refusal would
  then depend on which CPU Linux ran on.
- **Drop the SPAN/PAN fix-up as dead.** Rejected (D3): it is a cheap
  invariant against firmware state SLM-OS does not control.
- **Remove the first-install double dispatch.** Rejected (D1) without a
  cold-channel measurement of Bug A.
- **Remove x86-64 kexec too.** Rejected (user, 2026-12-02): it is the only
  route to an unlocked SEC2 until #185 is answered (`parity-0.md` §6.3,
  §7).
- **Port the per-op weights pool to the cold channel instead of exempting
  E1.** Rejected: ADR 0003 replaced the per-op hybrid tier with the
  whole-forward GPU program; #1314 closed as not planned.

## Consequences

- One Jetson boot path. Drivers no longer branch on the boot source on
  Jetson; the remaining `boot_source_is_uefi()` arms serve QEMU DIRECT.
- The ~50 ms DRAM handoff scan in `ga10b_handoff_reserve.c` (one walk of
  the 4 GB IOVMM range, run on every boot including UEFI-direct,
  `parity-0.md` B5) is gone from every boot.
- Console lines that a Jetson UEFI-direct boot printed and no longer
  prints, because their file `ga10b_handoff_reserve.c` is deleted: the
  `[ga10b-l2-early] UEFI-direct boot: no inherited GPU L2, ...` skip line
  and the `[ga10b-reserve]` lines.
- Off Jetson, the boot banner and its place are unchanged on Pi 5, QEMU
  and x86-64 (section 2). The only console text changes off Jetson are
  the relabelled non-UEFI C8 guard strings of section 1 ("refused: not a
  UEFI boot ..." and "rj45: not a UEFI boot: ..." in place of "kexec
  boot", `kernel/drivers/pcie/pcie_c8_guard.c`, printed on QEMU DIRECT)
  and the reworded `pmm.c` panic text.
- The two free-list panic strings in platform-generic `kernel/mm/pmm.c`
  no longer blame "stale cache from kexec": they read "free-list pointers
  overwritten after pmm_init wrote them (stale cache lines or DMA);
  vmm_init must run before pmm_init".
- A Jetson loaded any other way (kexec from SD Linux, for example) prints
  the refusal line and halts; the SD Linux on the boards remains reachable
  through the firmware (F11, `docs/deploy/jetson-uefi-direct.md`).
- Board-side kexec leftovers are outside the tree. *Removed on
  2026-12-04/05 (note added 2026-12-05):* `/usr/local/bin/slmos-kexec*`,
  the `slmos-autokexec` units and environment files, and the extlinux
  entry "Linux -> auto-kexec SLM-OS" on jetson-nano-1 and jetson-nano-2
  (#1252 Part B), then on jetson-nano-2 the `slmos-kexec` sudoers rule,
  the extlinux "SLM-OS" entry that loaded `/boot/slmos.bin`, the
  `extlinux.conf.bak-slmos-autokexec` backup and the kexec logs. DEFAULT
  and the "primary" entry are unchanged on both boards. Each removed
  file's path, mode and sha256, and a copy of it, are in the cleanup
  MANIFEST: `~/slmos-ref/derivatives/kexec-sunset-cleanup/<board>/MANIFEST.txt`
  (local reference library, outside the repo).
- The QEMU DIRECT arms in `i2c_tegra_cold.c`, `imx219.c`,
  `pcie_c8_guard.c` and `slm_prog.c` stay, relabelled as QEMU; their
  tests keep their DIRECT rows.
- Comments that record a measurement or root cause found on the kexec
  path stay as history, and provenance citations into the deleted Linux
  helpers (`scripts/gpu-kernel-*.c`, `scripts/gpu-launch-common.c`) stay
  marked as references at `2d6d4d01`. Every remaining kexec mention in
  `kernel/`, `runtime/src`, `host-tools/`, `CMakeLists.txt` and
  `Makefile` of the integrated tree is classified in
  `docs/archive/structural/sunset-3/residue-integrated.md`
  (`P2/residue.md` is the earlier record at the P2 head).
- Kexec can no longer be measured. K1-K3 of #1352 were the last kexec
  reference captures.
- Kexec-only issues labelled `kexec-sunset` (#564, #583, #657, #819,
  #1031, #1090, #1094, #1189, #1291, #1294, #1296, #1344) describe code
  that no longer exists.
- ADR 0010 is superseded; its body stays as the record of the two-path
  design.

## Evidence

- Parity inventory: `docs/archive/structural/parity-0.md` (#1317,
  `21f7381a`).
- Decisions on the exemptions: #1252 comment 7340426776 (user,
  2026-12-02). Phase 2 rulings: #1252 comment 7396093453 (user,
  2026-12-03). E1 as applied: user, 2026-12-04 (Phase 3 Hour 0, D7).
- Phase 2b verdict "parity holds": #1348, `docs/archive/structural/parity-2.md`
  section "Phase 2b"; R4 suite 10 UEFI + 10 kexec boots, golden tests 80
  of 80 on UEFI.
- Phase 3 entry verdict "ready for Phase 3": #1352, `84aeed15`; K1 table
  on #1204 (closed not planned 2026-12-04); K4 production rows (Qwen
  53.685-53.802 tok/s, `nvgpu cold check` PASS); K5 jetson-nano-1 10 of
  10 boot_test.
- Step 0 decisions D1-D7: `docs/archive/structural/sunset-3/step0-decisions.md`.
- Removal: branch `kexec-sunset/p2-kernel` (kernel and runtime), base
  commit `953f738b` (`boot_entry_supported_on` / `boot_entry_supported`).
