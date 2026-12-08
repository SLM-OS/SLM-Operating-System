# x86-64 GPU Inference: Status and Reference

**Current state (2026-12-08).** GPU compute on the x86-64 test PC (RTX 3050,
GA107, discrete Ampere) is **blocked at Booter Load by the SEC2 priv-lock
(#185, open)**. FWSEC-FRTS succeeds; Booter Load cannot start SEC2 because
UEFI POST's DEVINIT raises SEC2's PLM before SLM-OS runs, with or without
VFIO (§2). The only route that has reached an unlocked SEC2 is the
Linux→SLM-OS kexec harness (§4.2.k), kept lab-only until #185 is resolved
([ADR 0018](adr/0018-jetson-uefi-direct-only.md)); Booter Load with Stage A
(PR #296) has not been run on hardware since. No work on this path has been
recorded since April 2026.

The Jetson's integrated GA10B does **not** go through this path: it has no
GSP-RM and is brought up from cold by `kernel/gpu/nvidia/ga10b_cold.c`
(#1088; [`gpu.md`](gpu.md#cold-bring-up)).

This page keeps the x86-64 reference: what works on test-pc (§1), the
blocker (§2), the paths forward (§4), the downstream work (§5) and how to
reproduce (§6). The April 2026 handoff it replaced, with its session diary,
is archived as [`docs/archive/investigations/x86-64-gpu-inference-2026-04.md`](archive/investigations/x86-64-gpu-inference-2026-04.md).

**Companion docs:**
- [`nvidia-gsp.md`](nvidia-gsp.md): GSP-RM boot sequence and the `gsp_platform_ops` shim.
- [`gpu.md`](gpu.md): the GPU subsystem on every platform, including the Jetson's cold bring-up.
- [`deploy/x86-64-sdwire.md`](deploy/x86-64-sdwire.md): deploying SLM-OS to test-pc.
- [`fact-sheets/gpu-inference.md`](fact-sheets/gpu-inference.md): the per-platform summary.
- `docs/archive/snapshots/x86-64-capstone-gaps.md`, `docs/archive/plans/x86-64-capstone-gap-closure-plan.md`, `docs/archive/handoff/x86-64-fwsec-frts-handoff.md`: the April 2026 plan and diary (archived).

---

## 1. What works today on test-pc (x86-64)

### 1.1 Hardware baseline

| Component | State |
|---|---|
| Host | Gigabyte H610M S2H V2, i3-12100F, 16 GB DDR4 |
| GPU | NVIDIA RTX 3050 6 GB — chip GA107, device id `0x2584` |
| OS | Ubuntu 24.04 on external SSD, `vfio-pci` bound to the dGPU at boot |
| Remote | `root@<TEST_PC_IP>` (address from labctl), passwordless SSH from dev box |
| IOMMU group | 10 |
| Display | Monitor HDMI on dGPU output (so UEFI POST runs VBIOS DEVINIT on the dGPU) |

### 1.2 End-to-end state

```
$ ssh root@<TEST_PC_IP> './gsp-harness --fwsec-frts'
[GSP-HARNESS] BAR0 mapped at 0x... size 16777216
[GSP-HARNESS] BAR1 mapped at 0x... size 268435456
[GSP-HARNESS] VFIO session open — DMA enabled
[GSP-HARNESS] BSI DEVINIT recovered in 300 ms
[VBIOS] parsed 1048576 bytes via BAR0+0x300000 PROM, 19 BIT entries
[GSP-HARNESS] FWSEC ucode: imem=58112 bytes dmem=2432 bytes
                engine_id=0x400 ucode_id=9 pkc_data_off=0x724
                imem_virt_base=0x0 interface_off=0x1c
[GSP-HARNESS] init_cmd: 0x15 (FWSEC-FRTS)
[GSP-HARNESS] WPR2 target: addr=0x17fe00000 size=0x100000
[GSP-HARNESS] sig selection: fuse_reg[0x8241e0]=0x3 sig_count=4
                sig_versions=0xf → sig_index=2
[GSP-HARNESS] FWSEC-FRTS ok — Falcon halted cleanly
                WPR2_LO   = 0x1ffffe00
                WPR2_HI   = 0x00000000
                ERR_REG   = 0x00000000  (code=0)
                MAILBOX0  = 0x00000000  OS = 0x00000000  DEBUGINFO = 0xda550000
```

### 1.3 What's code-shipped in-tree

Line counts at `22ac4784` (2026-12-08).

| File | Lines | What it does |
|---|---|---|
| `kernel/gpu/nvidia/bringup.{h,c}` | 1426 | State-machine orchestration for FWSEC-FRTS, Booter Load, RISC-V startup; DMEMMAPPER patcher; sig-index algorithm |
| `kernel/gpu/nvidia/falcon.{h,c}` | 829 | Falcon v4 register protocol — probe, reset, DMA, PIO, HS-boot, priv-lock detection |
| `kernel/gpu/nvidia/nvfw.{h,c}` | 302 | NVIDIA HS-firmware container parser |
| `kernel/gpu/nvidia/nvidia_vbios.{h,c}` | 939 | VBIOS BIT-table parser, FWSEC discovery, PCIR walker |
| `kernel/gpu/nvidia/rpc.{h,c}` | 484 | GSP-RM RPC ring skeleton (ring math, pointer publishing) |
| `kernel/gpu/nvidia/gsp.{h,c}` | 285 | Error-code constants, platform-ops vtable |
| `kernel/arch/x86_64/nvidia_gsp_platform.c` | 504 | x86-64 platform shim — all vtable ops wired (BAR0/BAR1 via nvidia_gpu.c, DMA via PMM identity-mapped) |
| `kernel/arch/arm64/nvidia_gsp_platform.c` | | The Jetson GA10B implementation of the same vtable (not used for GSP-RM; GA10B is brought up by `ga10b_cold.c`, see the current state above). `nvidia_gsp_platform_stub.c` beside it is no longer built |
| `host-tools/gsp-harness/` | 9277 (1844 in the harness proper: `main.c`, `linux_platform.c`, `vfio.*`; the rest are host tests and a shared header) | Linux userspace VFIO harness — the primary test driver |

### 1.4 Host-side test coverage

All tests run on the dev machine, not on hardware, and all five suites run
in every `make test` through `make host-unit-tests` (`docs/testing.md`).
Test-function counts at `22ac4784` (2026-12-08; the April 2026 text gave 125
and 123):

| Suite | Tests | Notable coverage |
|---|---|---|
| `make test-vbios` | 31 | BIT parser, PCIR walker, FWSEC discovery |
| `make test-falcon` | 43 | Probe/reset/halt-poll/DMA/PIO/HS-boot protocol, `falcon_hs_kick`, `falcon_is_priv_locked`, `falcon_wait_halted` early bail on `0xbadfXXXX`, `falcon_probe` rejecting poisoned HWCFG/HWCFG2, per-page IMEMT tags |
| `make test-nvfw` | 14 | `nvfw_bin_hdr` / `hs_header_v2` / `hs_load_header_v2` framing |
| `make test-bringup` | 41 | Sig-index algorithm, DMEMMAPPER patcher, `gsp_bringup_free` null-safety, state-machine guards, `gsp_bringup_set_booter_layout` BOOTVEC pinning, Stage A WprMeta + radix3 chain helpers |
| `make test-rpc` | 22 | Ring math, init/dtor, null/oversize/not-alive rejection |
| **Total** | **151** | |

### 1.5 In-kernel test coverage (x86-64 platform shim)

QEMU-runnable Unity tests in `kernel/tests/test_x86_boot.c`. Exercise
the platform shim ops vtable through `x86_gsp_get_ops_for_testing()`
which returns the same `&x86_gsp_ops` registered with the shared GSP
core; reads/writes are safe in QEMU because nvidia_gpu.bar0/bar1
remain NULL when no NVIDIA GPU is discovered.

| Test | What it pins down |
|---|---|
| `test_nvidia_gpu_bar_mmio_accessors_safe` | BAR0/BAR1 pointer + size accessors return NULL/0 when no GPU |
| `test_gsp_platform_bar0_null_without_gpu` | BAR0 pointer is NULL precondition for sentinel behavior |
| `test_gsp_dma_alloc_via_pmm` | PMM allocation returns page-aligned address inside the 4 GB identity-map window |
| `test_x86_gsp_ops_complete` | All 11 vtable slots are non-NULL (catches accidental stub) |
| `test_x86_gsp_read32_null_bar0_returns_sentinel` | read32 returns 0xBADF5040 for any offset when BAR0 NULL |
| `test_x86_gsp_write32_null_bar0_no_crash` | write32 is silent no-op when BAR0 NULL |
| `test_x86_gsp_bar1_null_safe` | bar1_read leaves dst untouched + bar1_write silent when BAR1 NULL |
| `test_x86_gsp_dma_alloc_zero_size` | dma_alloc(0, ...) returns NULL and zeros out_dma |
| `test_x86_gsp_dma_alloc_oversized_align` | align > PAGE_SIZE rejected with NULL |
| `test_x86_gsp_dma_alloc_happy_path` | Aligned VA, VA == PA (identity), buffer zeroed, dma_free returns memory |
| `test_x86_gsp_dma_free_null_safe` | dma_free(NULL, ...) is no-op |
| `test_x86_gsp_cache_ops_no_crash` | cache_clean / cache_invalidate / mb don't crash, NULL-safe |
| `test_x86_gsp_firmware_get_manifest` | All four blobs present + plausible size when ENABLE_GSP_FIRMWARE; NULL/0 otherwise |
| `test_x86_gsp_firmware_get_invalid_kind` | Out-of-range kind returns {NULL, 0, NULL} |
| `test_x86_gsp_vbios_get_fwsec_no_gpu` | Returns -1 with NULL out_data when no GPU |
| `test_gpu_shell_subcommands_safe_without_gpu` | `gpu init` / `gpu sec2` / `gpu vram` / `gpu regs` don't crash without GPU |
| `test_gsp_firmware_manifest` | Pre-existing — embedded blob sizes, structural |
| `test_gsp_init_graceful_without_gpu` | Pre-existing — Phase 0 fails cleanly when no platform installed |

Post-kexec LAPIC / CPUID calibration regression tests — verify the
`lapic_force_xapic_mode` + CPUID-first timer calibration fixes
don't break the fresh-QEMU happy path:

| Test | What it pins down |
|---|---|
| `test_lapic_id_not_stuck_all_ones` | `lapic_get_id()` returns a real APIC ID, not `0xFF` (= "MMIO returns 0xFFFFFFFF" = stuck-in-x2APIC symptom) |
| `test_lapic_version_not_stuck_all_ones` | `LAPIC_VERSION` is in the Intel-documented 0x10..0x1F range, not `0xFF` |
| `test_lapic_svr_enabled_bit` | Spurious Vector Register bit 8 (APIC software enable) is set |
| `test_lapic_lvt_timer_has_vector` | LVT Timer register has vector 48 and is unmasked (timer init completed) |
| `test_cpuid_leaf_15_accessible` | CPUID leaf 0x15 doesn't fault under QEMU-max; values are acceptable (zero or non-zero) since lapic_timer_freq_cpuid handles both |
| `test_cpuid_leaf_16_base_mhz` | CPUID leaf 0x16 base frequency, if reported, is in a plausible 100 MHz–10 GHz range |
| `test_timer_frequency_plausible` | `timer_get_frequency()` returns a non-zero Hz value after init — either `TIMER_HZ` (PIT fallback) or a TSC frequency (100 MHz–100 GHz). Mere execution of this test also proves timer_init completed without the unbounded PIT hang |
| `test_lapic_force_xapic_mode_idempotent` | First asserts `IA32_APIC_BASE` is in xAPIC (EN=1, EXTD=0) post-`lapic_init` (the boot invariant); then calls `lapic_force_xapic_mode()` and asserts APIC_BASE is byte-for-byte unchanged plus MMIO is still live. Catches both an init regression and a regression that strips the load-bearing early-return (which would brick the LAPIC on QEMU TCG via an unwanted EN=0→EN=1 toggle) |
| `test_lapic_force_xapic_mode_x2apic_recovery` | When CPUID advertises x2APIC: drives the helper through a synthetic x2APIC enter, confirms MMIO at 0xFEE00000 goes dead, calls the helper, and verifies the LAPIC is back in xAPIC with live MMIO afterwards. Restores SVR + LVT timer state so subsequent tests still have a working APIC. Skipped (passes trivially) on hosts without x2APIC |

### 1.6 Build-infrastructure test coverage (kexec scaffolding)

Not in-kernel — runs on the dev host, in under a second, no hardware
required. Invoked via `make kexec-verify PLATFORM=X86_64`.
Backing script: `scripts/tests/verify-kexec-build.sh`.

Validates all three x86-64 build variants (bare-metal, kexec,
bzImage) are structurally correct. 29 assertions grouped as:

| Group | Coverage |
|---|---|
| `bare-metal` (6 checks) | ELF entry `0x101000`, LOAD paddr `0x100000`, MB1 + MB2 magic in first 8 KiB, MB2 `ENTRY_ADDRESS` tag matches `_start`, UART diag "KEX\\r\\n" present at entry via `mov imm8+OUT` pattern |
| `kexec` (6 checks) | Same 6 checks but for the 0x20000000 link address |
| `bzImage ELF` (5 checks) | Entry `0x20000200`, LOAD paddr `0x20000000`, MB1 + MB2 magic, UART diag "BZ\\r\\n" present at entry |
| `bzImage wrapper file` (8 checks) | Setup header fields kexec-tools' bzImage64 loader validates: `setup_sects` at 0x1F1, `boot_flag` 0xAA55, `HdrS` magic at 0x202, protocol ≥ 0x020C, `loadflags` LOADED_HIGH, `xloadflags` KERNEL_64+CAN_BE_LOADED_ABOVE_4G, `pref_address` 0x20000000, payload[0x200] == 0xfa (stub `cli`) |
| Helper scripts (4 checks) | `bash -n` parse + `shellcheck -S warning` clean for `scripts/x86-kexec-slmos.sh` and `x86-kexec-deploy.sh` |

---


## 2. The blocker (#185) — details

### 2.1 What's locked

`--falcons` (which does vfio open → BSI wait → probe) reports:

```
[GSP-HARNESS] SEC2 Falcon @0x00840000  IMEM=64 KB  DMEM=64 KB  RISC-V=no
              idle=no  priv-locked=yes
                CPUCTL=0xbadf5620  HWCFG2=0x000067f7
```

`0xbadf5620` is NVIDIA's PRI-arbiter poison pattern: the access
arbiter denies the read because its Priv-Level-Mask (PLM) requires
a higher priv level than our bus-master context provides. HWCFG /
HWCFG2 are at a lower PLM tier and still readable.

`--sec2-plm-scan` walked every 4-byte offset in SEC2 `base+0x000 ..
+0xFFF`. Result: **865 of 1024 offsets** priv-locked, including
every common Falcon-v4 PLM candidate offset (+0x2A0, +0x4A8, +0x4B8,
+0x4C8). We can't even read the PLMs, let alone write them.

### 2.2 Why the blocker is platform-intrinsic, not a code bug

The sequence that raises SEC2's PLM is:

1. Userspace opens `/dev/vfio/GROUP`. vfio-pci's open handler calls
   `pci_try_reset_function(pdev)`, which performs a PCI FLR (Function
   Level Reset).
2. FLR clears the GPU's post-UEFI DEVINIT state.
3. GA107's on-chip BSI (Bootstrap Sequencer Instruction) observes the
   FLR event and automatically re-runs the VBIOS DEVINIT script from
   on-chip storage. Takes ~500 ms.
4. The DEVINIT script, as part of platform hardening, writes PLM bits
   that raise SEC2 CPUCTL / DMACTL / DMATRFCMD / etc. above PL0.

Nouveau and NVIDIA's open-gpu-kernel-modules never hit this chain
because they're kernel-mode drivers that bind *without* triggering
FLR. Once DEVINIT has been applied once (by UEFI at POST), their
SEC2 access stays at whatever priv level UEFI left it (accessible
from kernel-mode).

### 2.3 Why "run from kernel mode" doesn't solve it

The obvious hypothesis — "userspace is the problem, run from kernel
mode" — turns out to be wrong. The PRI arbiter judges access based
on the TLP fields of the request arriving over PCIe, not whether
the CPU was in ring 0 or ring 3 when the MMIO instruction executed.
A custom kernel driver would face the same 0xbadfXXXX reads as long
as it still triggers the FLR-and-BSI chain at bind time.

The actual difference is "runs FLR vs doesn't". nouveau doesn't.
vfio-pci does, unconditionally, on every open. And the FLR is what
triggers BSI, which is what raises the PLM.

### 2.4 What we tried to work around it

| Attempt | Result |
|---|---|
| Read PLM registers from userspace to relax them | Priv-locked too (they're under their own PLM) |
| Empty `reset_method` in sysfs to disable FLR | vfio open still triggers a reset via a different path; subsequent bringup hung |
| Find the CPUCTL PLM offset in NVIDIA's public headers | Not published (`dev_falcon_v4.h`, `dev_sec_pri.h`, `dev_falcon_v4_addendum.h` on main all checked) |
| Look for a nouveau/openrm unlock sequence | None exists — those drivers never see the locked state |
| **Run from bare-metal SLM-OS (no VFIO, no FLR)** | **Also locked. See §2.5 below.** |

### 2.5 Bare-metal bypass attempt — blocked by UEFI POST DEVINIT (2026-04-15)

The hypothesis in §2.2 was that UEFI leaves SEC2 "accessible from
kernel-mode" after POST. Hardware testing on bare-metal SLM-OS
(test-pc, no VFIO in the picture at all) invalidates this:

```
slmos> gpu sec2
SEC2 Falcon state (PSEC2_BASE=0x840000):
  CPUCTL        = 0xbadf5620  (priv-lock=yes)
  HWCFG2        = 0x000067f7  (priv-lock=no)
  IRQSTAT       = 0xbadf5620
  MAILBOX0      = 0x00000000  MAILBOX1 = 0x00000000
  OS            = 0x00000000  DEBUGINFO= 0x00000000
  ENGCTL        = 0xbadf5620
  BROM MOD_SEL  = 0xbadf5620
  BROM PARAADDR = 0xbadf5620
GSP Falcon state (PGSP_BASE=0x110000):
  CPUCTL        = 0x00000010  (priv-lock=no)
  HWCFG2        = 0x000047f7  (priv-lock=no)
```

Right after UEFI POST and before SLM-OS touches any Falcon register:
- **SEC2 CPUCTL / BROM / ENGCTL / IRQSTAT** are all priv-locked
  (0xbadf5620 poison). MAILBOX0/1 and OS/DEBUGINFO reads return 0,
  i.e. accessible but empty.
- **GSP Falcon is fully accessible** (CPUCTL=0x10 = HALTED bit,
  HWCFG2 readable). This is why FWSEC-FRTS runs fine on bare-metal
  (it targets GSP Falcon).

This means UEFI POST's DEVINIT script raises SEC2's PLM exactly the
same way VFIO's post-FLR BSI re-run does. There is no FLR on the
bare-metal path — UEFI itself did the lock. Bare-metal reaches
FWSEC-FRTS (primary E3.4 blocker on VFIO was already past that on
VFIO too — milestone for retail GA107), but Booter Load hangs at
phase 106 (STARTCPU + halt poll) because writing SEC2 CPUCTL.STARTCPU
has no effect through a priv-locked register.

```
slmos> gpu init
[GPU] Starting GSP-RM bringup on GA107...
[GSP] firmware loaded (version 535.113.01)
[GPU] Phase 1: FWSEC-FRTS — preparing bringup...
[VBIOS] read 1048576 bytes via BAR0 PROM window
[VBIOS] parsed 1048576 bytes, 19 BIT entries
[GPU] FWSEC: imem=58112 dmem=2432 engine=0x400 ucode=9
[GPU] WPR2 target: addr=0x17fe00000 size=0x100000
[GPU] sig: fuse[0x8241e0]=0x3 count=4 ver=0xf idx=2
[GPU] FWSEC-FRTS SUCCESS — WPR2: lo=0x1ffffe00 hi=0x00000000
[GPU] Phase 2: Booter Load on SEC2...
[GPU] Booter Load FAILED at phase 106
[GPU]   SEC2 CPUCTL=0xbadf5620 (halted=0)
[GPU]   SEC2 MBOX0=0x02d1d000 (persisted — write path reaches the register)
```

MAILBOX0 persists the WprMeta IOVA we wrote, confirming the SEC2
MAILBOX register tier is accessible. Only CPUCTL / BROM / IRQSTAT
(the tier needed to START the Falcon) is locked. This is the same
symptom VFIO showed — same root cause.

Conclusion: Option B (bare-metal) in §4.2 does not bypass #185 on
this particular board (H610M S2H V2 UEFI + GA107). The BSI/DEVINIT
hardening is baked into the VBIOS script, not the VFIO FLR path.
Any x86-64 host will hit the same lock after POST, regardless of
whether VFIO is in the picture.

**What still works on bare-metal that VFIO couldn't do:**
- End-to-end driver infrastructure validation (platform shim, BAR
  access, DMA via PMM, VBIOS parse, FWSEC-FRTS)
- Reproducible FWSEC-FRTS success on retail Ampere
- `gpu sec2` diagnostic for any future unlock attempt to measure
  against without the VFIO scaffolding

**What this pushed back to Jetson (April 2026, superseded):** the
reasoning was that Jetson has no DEVINIT and a different lock model, so
it was the pragmatic path to Booter Load and GSP-RM. GA10B turned out
to need neither: it runs no GSP-RM and was brought up without Booter
Load (§4.1).

---


## 3. What the April 2026 sessions delivered

FWSEC-FRTS success on retail Ampere, a latent DMEM-size mask fix, the
priv-lock detection API (`falcon_is_priv_locked`), the harness's diagnostic
actions, the Booter Load BOOTVEC fix (PR #292) and Stage A of the WPR
metadata (PR #296). The session-by-session account is §3 of the
[archived copy](archive/investigations/x86-64-gpu-inference-2026-04.md#3-what-this-session-delivered).

---

## 4. Paths forward

### 4.1 Jetson Orin Nano: done by another path

The April 2026 recommendation here was to port the GSP-RM sequence to the
Jetson's GA10B. That was not needed: GA10B has no GSP-RM, and SLM-OS now
brings it up from cold in the nvgpu style on every UEFI-direct boot
(`kernel/gpu/nvidia/ga10b_cold.c`, #1088, #1092; [`gpu.md`](gpu.md#cold-bring-up)).
What the Jetson reused from this work is the platform shim
(`kernel/arch/arm64/nvidia_gsp_platform.c`) and the falcon helpers. The
original option text is §4.1 of the [archived copy](archive/investigations/x86-64-gpu-inference-2026-04.md).

### 4.2 Option B — **Bare-metal SLM-OS on x86-64**

**What's in the tree already:**

- `kernel/arch/x86_64/nvidia_gsp_platform.c` — 504 lines; every vtable op wired.
- `kernel/arch/x86_64/nvidia_gpu.c` — 678 lines; probe + identification
  (BOOT_42 read), BAR1 R/W verification.
- `kernel/arch/x86_64/pci.c` — 498 lines; ECAM + BAR mapping works.
- `kernel/arch/x86_64/nvidia_gsp_firmware.S` — firmware bundling via
  `.incbin`.

**What's wired (as of 2026-04-15):**

- `x86_gsp_bar0_read32` / `write32` — volatile access via BAR0 pointer from nvidia_gpu.c, bounds-checked
- `x86_gsp_bar1_read` / `bar1_write` — byte-level volatile copy from BAR1 VRAM aperture
- `x86_gsp_dma_alloc` / `dma_free` — PMM buddy allocator, identity-mapped VA == PA, zeroed
- `x86_gsp_cache_clean` / `invalidate` — no-ops (x86 is cache-coherent over PCIe)
- `gpu init` shell command — calls `gsp_init()` → `gsp_bringup_prepare()` → FWSEC-FRTS → Booter Load → RISC-V start

**Advantages (as argued in April 2026, against the Jetson option):**

- Same physical hardware (RTX 3050) as existing validation target.
- Keeps the x86-64 / Ampere / GA107 story first-class.

**Previously assumed advantage, now FALSIFIED (2026-04-15):**
- ~~The #185 blocker goes away — no FLR, no BSI re-run, DEVINIT from
  UEFI POST persists.~~ → UEFI POST DEVINIT raises the SEC2 PLM
  itself. See §2.5. Bare-metal reaches FWSEC-FRTS but still can't
  start SEC2. Option B is no longer a path around #185.

**Risks / costs:**

- Writing a working bare-metal GPU driver against Ampere is
  substantial — DMA, interrupts, power management, a basic
  IOMMU, firmware management.
- SLM-OS's userspace / shell doesn't have the toolchain to drive
  end-to-end inference today without substantial additions.
- UEFI DEVINIT only runs on the primary display; if the monitor is
  ever plugged into the iGPU, DEVINIT doesn't run on the dGPU and
  we'd need our own DEVINIT interpreter. Currently avoided by having
  the HDMI on the dGPU but brittle.
- **#185 applies to bare-metal x86-64 just as it does to VFIO x86-64.**
  Unless a SEC2 PLM unlock sequence can be found, bare-metal stops
  at the same phase 106 (SEC2 STARTCPU) as VFIO.

**What bare-metal did deliver (validation, not unblock):**
- Reproducible FWSEC-FRTS success on retail Ampere without VFIO.
- Confirmed the 1 MB BAR0 PROM window is the right VBIOS source
  (bare-metal Expansion ROM BAR is unassigned on H610M UEFI).
- `gpu init` / `gpu sec2` shell commands for future PLM research
  without the VFIO layer.

**Estimated effort:** weeks-to-months. Significantly larger than
the April 2026 Jetson estimate.


### 4.2.k Option B-kexec: Linux→SLM-OS kexec handoff (lab-only research harness)

Status (2026-12-08): kept as a lab-only GPU research harness until #185 is
resolved ([ADR 0018](adr/0018-jetson-uefi-direct-only.md)); not a deploy
path ([`deploy/x86-64-sdwire.md`](deploy/x86-64-sdwire.md)). No hardware run
has been recorded since April 2026. The full investigation, with the
experiments that failed, is §4.2.k-§4.2.m of the
[archived copy](archive/investigations/x86-64-gpu-inference-2026-04.md#42k-option-b-kexec--linuxslm-os-kexec-handoff-new-2026-04-17).

**Idea.** Boot Ubuntu on test-pc, let nouveau probe the GPU (SEC2's
priv-lock clears about 3 s after `modprobe nouveau modeset=1`, done by
on-GPU firmware, not by CPU writes, #185), then kexec into SLM-OS without
power-gating the GPU, so SLM-OS starts with SEC2 unlocked (`CPUCTL=0x20`,
halted and unlocked, instead of `0xbadf5620`).

**What is in the tree.**

- Three x86-64 builds: bare-metal multiboot2 at `0x100000` (the normal
  build), `make kernel-kexec PLATFORM=X86_64` (multiboot2 linked at
  `0x20000000`) and `make kernel-bzimage PLATFORM=X86_64` (a Linux bzImage
  wrapper). `make kexec-verify PLATFORM=X86_64` checks all three
  structurally (29 checks, §1.6).
- `scripts/x86-kexec-slmos.sh` (runs on test-pc): preflights kexec-tools,
  nouveau, GPU runtime PM (`power/control = on`) and SEC2 `CPUCTL` through
  `/dev/mem`, then loads and executes the image.
- `scripts/x86-kexec-deploy.sh` and `make kexec-deploy PLATFORM=X86_64`
  (dev host): copy and fire (`KEXEC_NO_EXEC=1` stages only,
  `KEXEC_HOST=user@ip` overrides the target).

**What the investigation found (April 2026).**

1. kexec-tools' default `kexec_file_load` refused the image ("Invalid memory
   segment"); the older `kexec_load` syscall (`kexec -c`) accepts it.
2. The handoff was silent until `--console-serial --serial=0x3f8
   --serial-baud=115200` was added: without it purgatory leaves COM1 unusable.
   The helper passes it by default (`-c` for multiboot2, not for bzImage).
3. Linux leaves the LAPIC in x2APIC mode (`IA32_APIC_BASE.EXTD=1`), so MMIO
   at `0xFEE00000` reads all ones: fixed by `lapic_force_xapic_mode()`
   (kernel/CLAUDE.md, "x86-64 LAPIC post-kexec gotcha").
4. The PCH leaves PIT channel 2 disabled after kexec: timer calibration now
   uses CPUID leaf 0x15/0x16 first and a bounded PIT fallback.
5. With those fixes the multiboot2 path reached `slmos>` and `peek 0x53840100`
   read `0x00000020` (SEC2 unlocked). `gpu init` then ran FWSEC-FRTS
   (WPR2 populated) and Booter Load: Booter first STOPPED at the non-secure
   preamble (BOOTVEC must be `apps[0].offset`, PR #292), then hung on the
   all-zero `GspFwWprMeta`; Stage A (PR #296) fills the minimum fields so
   Booter should report a MAILBOX0 status instead. Reading that status on
   hardware is the next step and has not been done.
6. The bzImage variant reached its entry stub; boot to the shell was not
   retested after the LAPIC and timer fixes.

### 4.3 Option C — **Kernel-shim / patched vfio-pci**

**Approach:** modify Linux to skip FLR on vfio-pci open for this
specific device, or provide a no-FLR VFIO-like interface via an
out-of-tree module.

**Why it might not help:** the priv-lock trigger is BSI+DEVINIT. If
we skip FLR but something else in the bind path still triggers BSI
(e.g., D-state transition, link-training event), we'd still face the
lock. Empirical test required to know.

**Costs:** Linux kernel engineering, out-of-tree maintenance, PR
upstream if we want long-term support.

**Estimated effort:** unknown. Not recommended as near-term work.

### 4.4 Options descoped

- **Write an Ampere SASS assembler.** The NVIDIA-supplied `ptxas` is
  closed-source; Ampere SASS community tools are incomplete. If we
  ever reach E5 (compute kernels), we'd revisit whether hand-SASS or
  a pre-compiled cubin is the path. For now, the bottleneck is E3.4.d,
  not E5.
- **VirtIO-GPU under QEMU.** Would demo inference on a virtual GPU
  but nothing transfers to real hardware.

---

## 5. What we know about the downstream work (E4 / E5 / E6)

What remains after Booter Load on discrete Ampere, as estimated in April
2026. The Jetson did not need any of it (its GPU path builds its own
channels, pushbuffers and GMMU tables without GSP-RM, [`gpu.md`](gpu.md)),
so these items now matter only for x86-64 once #185 is past:

- **E4 (RPC ring) completion.** Our skeleton does ring-pointer publish
  and cache-clean. Missing: the actual GSP-RM message envelope
  format (function code, argument TLVs, seq numbers), individual
  message types (`NV01_ALLOC_MEMORY`, `NV2080_CTRL_CMD_*`,
  `NV_VGPU_MSG_EVENT_GSP_INIT_DONE`), response parsing, connection
  state machine. All testable against a fake ring. **~5-10 days.**
- **E5 (compute submission).** Pushbuffer encoder (METHOD+DATA
  stream), GPFIFO ring math, channel allocation, basic GMMU page
  tables, VRAM allocator, synchronization semaphores. All testable
  against byte-precise fixtures. **~10-15 days.**
- **E5/E6 runtime side.** FFI boundary (`gpu_matmul_submit`,
  `gpu_sync`), `select_backend` extension for Conv2D/MaxPool/Relu,
  tensor residency bookkeeping, eviction policy. All pure Rust;
  no hardware needed. **~5-10 days.**

Real risk of doing it dry: NVIDIA's RPC formats and pushbuffer
encodings are byte-precise. Hardware contact always reveals small
errors in struct layouts and field widths. But the code skeleton
was judged worth building ahead of hardware validation in April 2026. The
E4 ring skeleton exists (`kernel/gpu/nvidia/rpc.{h,c}`) and the runtime has
`select_backend` (`runtime/src/inference/gpu.rs`); the GSP-RM message layer
and the x86 E5 submission path have not been started.

---


## 6. Reproduction recipe

### 6.1 Build

```bash
make gsp-harness
make test-vbios test-falcon test-nvfw test-bringup test-rpc  # 151 host tests (also in make host-unit-tests)
make test                                                     # ARM64 QEMU
```

### 6.2 Deploy to test-pc

```bash
scp build/host-tools/gsp-harness root@<TEST_PC_IP>:/root/gsp-harness
ssh root@<TEST_PC_IP> 'pkill -9 -f gsp-harness 2>/dev/null; sleep 1'
```

### 6.3 Run

```bash
# Preflight: DEVINIT done?
ssh root@<TEST_PC_IP> 'timeout 10 /root/gsp-harness --check-devinit'
# Falcon probe + SEC2 priv-lock detection
ssh root@<TEST_PC_IP> 'timeout 10 /root/gsp-harness --falcons'
# Main event: FWSEC-FRTS (should succeed, <1s post BSI)
ssh root@<TEST_PC_IP> 'timeout 15 /root/gsp-harness --fwsec-frts'
# Blocker surface: Booter Load (fails cleanly with GSP_ERR_TIMEOUT)
ssh root@<TEST_PC_IP> 'timeout 15 /root/gsp-harness --booter-load'
# Evidence for #185: PLM scan
ssh root@<TEST_PC_IP> 'timeout 15 /root/gsp-harness --sec2-plm-scan | head -40'
```

### 6.4 Gotchas

- **VFIO container leak.** If a harness run is interrupted mid-flight,
  the VFIO container fd leaks and the next run gets `Device or
  resource busy` on `/dev/vfio/10`. `pkill -9 -f gsp-harness` before
  each run.
- **HDMI location matters.** UEFI only runs VBIOS DEVINIT on the
  primary display. Keep the monitor HDMI plugged into the dGPU
  (not the motherboard / iGPU) or `--check-devinit` will show
  DEVINIT NOT done even after BSI recovery (because BSI only re-runs
  what UEFI originally did).

---

*Created: April 2026 as the live x86-64 GPU handoff (last April update
2026-04-18). Rewritten: 8 December 2026, docs refresh D2 batch 8: current
state, the Jetson option closed, test counts, session diary archived.*
