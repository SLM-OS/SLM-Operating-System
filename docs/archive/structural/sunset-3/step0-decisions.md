# Kexec sunset Phase 3: Step 0 decisions (orchestrator, 2026-12-04)

Benchmark sha: **`2d6d4d0193b18db9e38deb6b1190cb0f30959ee2`** (main HEAD
at Step 0, before #1352 was merged; #1352 adds one docs file only and was
merged as `84aeed15`). Every component branch and the integration branch
start from it. Line numbers below are at the benchmark sha.

The new ADR is **ADR 0018** (`docs/adr/0018-jetson-uefi-direct-only.md`);
it supersedes ADR 0010.

## D1. "Re-evaluate" item: post-inherit double dispatch (`slm_ffi.c:793-810, 1177-1213`)

**Decision: keep the warmup and the throwaway dispatch on the cold path;
delete only the inherit arm. Rename them from "post-inherit" to
"first-install".**

Code path: on a UEFI-direct boot `ensure_bringup` (`slm_ffi.c:1107`) takes
the local-handoff arm (`:1130`) or `ensure_bringup_cold` (`:1142`, which
returns 0 on a kind's first install). Both arms fall through to the warmup
`ga10b_bringup_launch_kernel(b)` (`:1166`) and then arm
`g_post_inherit_double_dispatch_pending[kind]` (`:1182`), which
`consume_post_inherit_double_dispatch` (`:1195`, called from `:1413` and
`:1491`) spends on the next user call. `ensure_bringup_cold` already limits
both to a kind's first install (`g_cold_warmed`, `:1103`). So today, on
every UEFI-direct boot, the first user dispatch of each kind is preceded by
two throwaway dispatches.

Reason to keep: Bug A (#596, the first compute dispatch returning all
zeros) was never shown to be specific to an inherited channel. The cold
channel has never run without the safety net, so no evidence says its first
dispatch is clean. Removing the net would change the UEFI path's first-call
behaviour, which the run's parity bar forbids without its own measurement.
The cost is two extra dispatches once per kind per boot. No hardware check
is needed, because the cold-path behaviour does not change.

What changes: the comments at `:787-810`, `:1092-1097` and `:1176-1183`
lose the Linux-L2 rationale (#644's inherit evict goes with the inherit
arm). The flag and function are renamed `g_first_install_double_dispatch_pending` /
`consume_first_install_double_dispatch`, and the log text loses
"post-inherit".

## D2. "Re-evaluate" item: inherited-address reuse (`usb_core.c:896-901, 990-1010`)

**Decision: keep the address-reuse branch (`:991-993`), which is live on
every UEFI-direct boot, and relabel it. Delete the Jetson child
`ADDRESS_DEVICE(BSR=0)` sync (`:994-1010` with its `else`, the
`usb_child_address_sync_bsr0` flag at `:48`, the `xhci_sync_child_address_bsr0`
prototype at `:26`, and its body at `xhci_device.c:1957`), which no
UEFI-direct boot reaches. Reword the retry-loop comment at `:896-901`
(the retry stays).**

Code path: the xHCI driver is Jetson-only (`xhci.c:39` / `:2352`;
`xhci_device.c:42` / `:2652`; other platforms link stubs). Its
`device_open` issues `ADDRESS_DEVICE` with `BSR = !cold_address`, where
`cold_address = boot_source_is_uefi()` (`xhci_device.c:2247`). On UEFI it
uses BSR=0, reads the controller-assigned address from slot context DW3, and
sets `dev->state = USB_STATE_ADDRESS` with a non-zero `dev->address`
(`:2256-2263`). In `usb_enumerate_one`, the branch at `usb_core.c:991`
(`state == ADDRESS && address != 0`) is therefore taken for every device on
a UEFI-direct boot. It is the BSR=0 contract: usb_core must not send its
own SET_ADDRESS, which an xHC must never see. Its log text ("reusing
inherited device address") is wrong for that path. The `else` branch's
Jetson block runs only when `device_open` used BSR=1, which after removal
never happens on Jetson. Non-Jetson HCDs never enter it (it is inside
`#if defined(PLATFORM_JETSON_ORIN_NANO)`). The generic `SET_ADDRESS`
fallback after it stays for other HCDs and for `test_usb_core.c`.

With kexec gone, `cold_address` becomes unconditionally true on Jetson, and
the BSR=1 path, its retained-address probes and `xhci_patch_inherited_address`
go with E4.

## D3. "Re-evaluate" item: `boot.S` SPAN/PAN fix-up (`boot.S:879-897`)

**Decision: keep the four instructions as a boot invariant; rewrite the
comment.**

UEFI-direct already enters with SCTLR.SPAN=1 and PSTATE.PAN=0, so on the
supported path the fix-up changes nothing. Kept because SLM-OS reads user
pointers directly from kernel code (no copy_from_user, #29). The PAN state
must therefore be SLM-OS's own decision, not whatever the firmware that ran
before left. A firmware update that entered with SPAN=0 would bring #1079
back, and every syscall would fault on CPU 0. The cost is four instructions
on one CPU. The new comment states the invariant and cites #1079 as
history.

## D4. "Re-evaluate" item: MPIDR boot-CPU check skipped on Jetson (`boot.S:907-926`)

**Decision: keep the check skipped on Jetson, and replace the kexec
comment with the reason it stays skipped.**

Reason: the "unsupported entry" refusal (D5) must be printed by whichever
CPU a non-UEFI loader enters on. With the check restored, a kexec issued
from Linux on a CPU other than MPIDR 0 would send the entering CPU to
`secondary_spin` and hang silently, with no refusal line: the refusal would
then depend on which CPU Linux happened to be running on. On the supported
path, SMP bring-up resolves every CPU through `cpu_logical_map[]`, built
from the CPU that entered, so nothing needs the entering CPU to be
MPIDR 0. That UEFI enters on MPIDR 0 is assumed, not measured; nothing
depends on it.

## D5. The "unsupported entry" refusal (the ADR names this exactly)

- **Decision function:** `boot_entry_supported_on(bool jetson, uint32_t boot_source)`
  and the wrapper `boot_entry_supported(uint32_t boot_source)` in
  `kernel/include/boot_source.h`, added by the shared **base commit**
  (see below). With `jetson` true it returns `boot_source == BOOT_SOURCE_UEFI`;
  otherwise `true`. The wrapper passes `jetson = defined(PLATFORM_JETSON_ORIN_NANO)`.
  DIRECT still means QEMU `-kernel`, Pi 5 firmware and x86 Multiboot2 (and
  the x86 kexec lab harness), and UEFI is also accepted where the stub
  exists (QEMU UEFI). Any value other than DIRECT and UEFI is refused on
  Jetson.
- **Base commit:** P2 and P3 both cherry-pick it as their first commit
  (its sha is in their briefs). It is part of P2's diff and P2's critic
  reviews it.
- **Where it runs:** `kernel_main` (`kernel/src/main.c`), on Jetson,
  immediately after `uart_init()` and the four banner lines (so the build
  sha is on the console). It runs before `dtb_parse`, `vmm_init`,
  `pmm_init`, `gic_init`, the BPMP and every other driver.
- **What has run before it on a Jetson boot:** `boot.S` (EL2/VHE setup,
  SPAN/PAN, BSS clear, stack), CLREX/SEVL/WFE (CPU-local), the Tegra
  watchdog disable (two MMIO writes, kept so that a refused boot stays
  halted instead of being reset 120 s later by a watchdog Linux armed),
  and `uart_init()` on UARTC. Nothing else.
- **On refusal:** print exactly one line,
  `unsupported entry: Jetson boots UEFI-direct only (boot source: <direct load|unknown N>); halting`,
  where `N` is the raw `slmos_boot_source` value, then mask DAIF and loop on
  `wfe` forever. No PSCI call, no reset, and no other MMIO.
- **Test (P3):** a QEMU-suite test of `boot_entry_supported_on` over
  {DIRECT, UEFI, 0, 3, 0xFFFFFFFF} for both `jetson` values, plus an
  assertion that `boot_entry_supported(slmos_boot_source)` holds on the
  running boot (QEMU ARM64, QEMU UEFI and x86-64 all accept their entry).
- **Source-order check (P2, with the refusal):** a `make
  check-jetson-entry-order` host check, on the pattern of `make
  check-cam-i2c-cold-order`, that fails unless the refusal in
  `kernel_main` comes after `uart_init()` and before `dtb_parse`, and that
  is wired into `make test` the way the existing `check-*-order` targets
  are.

## D6. Other points of the brief settled before the fan-out

1. **File ownership where two components touch one file:**
   - `kernel/src/help.c`: P2 deletes the help entries of the verbs it
     deletes (E3) and any help line naming `JETSON_XHCI_REBOOT_ON_NOOP`.
     P5 rewrites every remaining kexec wording (`:738-740, 1121,
     1180-1188, 1231, 1247-1249, 1330-1331, 1349-1351, 1776`), but not
     the lines of verbs P2 deletes. The same split applies to
     `shell_sys.c:5230, 5250`: P2 owns code, P5 owns user-facing strings
     that stay.
   - `docs/testing.md`: P3 owns the known-failures text (`:211` area and
     every mention of `known-failures-jetson-1109.txt` / the UEFI list);
     P5 owns the rest (`:288-295`, etc.).
   - `JETSON_XHCI_REBOOT_ON_NOOP`: P2 removes the CMake option and the
     `xhci.c` arm; P4 removes the `scripts/ci/build_matrix.py:139` cell.
   - Root `CLAUDE.md`, `kernel/CLAUDE.md` and `runtime/CLAUDE.md`: P5
     only.
   - `docs/adr/`: P1 only (P5 does not edit ADRs).
2. **P5's figure cells depend on P6 (g).** P5 is graded on every other
   cell first. The figure cells in `docs/benchmarks.md` and
   `docs/cross-platform-inference-bench.md` are marked "pending P6 (g)" and
   are filled and graded in a P5 round after P6. Integration may start with
   them pending; the integration critic sees them filled.
3. **Board-side kexec state** (each Jetson's `/usr/local/bin/slmos-kexec*`,
   the `slmos-autokexec` units, the extlinux entries "SLM-OS" and "Linux ->
   auto-kexec SLM-OS"; seen on jetson-nano-2 at Step 1b) is outside the
   tree. Lab rule: boards go back to their recorded state, so the run does
   not remove it. It is reported in the final message for the owner to
   clean up. P6 (f) uses the board's installed `slmos-kexec`, because a bare
   `kexec -e` without its GPU runtime-PM suspend can end in the #9 RAS
   power-off before SLM-OS prints anything.
4. **P6 (f) "halt" is checked as:** the refusal line is present, no line
   that a later init stage prints follows it (no `PMM:`, `GIC`, `smp`,
   `bpmp`, `slmos>`) within a 120 s capture, and the board then answers
   neither ping nor serial input.
5. **CI cell for the Jetson kexec switch:** the only Jetson kexec-specific
   switch is `JETSON_XHCI_REBOOT_ON_NOOP` (parity-0 §6.2). No other Jetson
   cell changes, and every x86 cell stays (`kexec`, `bzimage` included).
6. **`known-failures` merge (P3):** "the UEFI list becomes the Jetson
   list": `git mv scripts/hw-suite/known-failures-jetson-uefi-1109-1231.txt
   scripts/hw-suite/known-failures-jetson.txt` (content carried over, with
   #1273 re-scoped), `git rm scripts/hw-suite/known-failures-jetson-1109.txt`,
   and every caller and doc points at `known-failures-jetson.txt`.
   P6 (a) classifies against that merged list.
7. **Builds run under `nice -n 10`.** Components build in separate
   worktrees, so `runtime/target` is not shared between them.

## D7. `ForwardPath::PerOp` stays (user amendment, 2026-12-04, Hour 0)

The brief listed `ForwardPath::PerOp` for removal under E1. It is live on
UEFI-direct: `Session::open` starts every session on it
(`runtime/src/slm/session.rs:281`), and only `slm launch` (`choose_path`)
moves a session to Program or Cpu. The golden tests and any session opened
without `choose_path` run on it, and on UEFI `forward_one` sends RMSNorm
and GQA to the GPU through the cold-channel operator library (the Phase 2b
R4 golden 80/80 path).

**User decision:** `ForwardPath::PerOp` stays. E1 covers only the kexec
per-op **weights pool**. Delete the kexec weights pool, its per-op staging,
the staging messages (`runtime/src/slm/registry.rs:1136-1160`,
`gpu_load_message`'s pool arms) and the `kexec_reports_per_op_staging` test.
Reword the enum's doc comment (`session.rs:72-74`) to describe the
cold-channel operator-library path, and drop "(kexec boots)". The ADR
records: E1 = the kexec weights pool; the per-op operator-library path is
kept. Correction to `parity-0.md` §6.1 (row "`registry.rs:1136-1160` per-op
staging messages; `ForwardPath::PerOp`"): `ForwardPath::PerOp` is not dead;
only the staging is.
