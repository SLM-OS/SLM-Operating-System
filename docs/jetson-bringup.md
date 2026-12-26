# Jetson UEFI-direct bring-up reference

How SLM-OS takes over a Jetson Orin Nano from UEFI and brings each block up
from cold: the EFI hand-off, what works after a UEFI-direct boot, the per-block
cold bring-ups (RJ45 on PCIe C8, XUSB, the IMX219 camera, GA10B and the GPU
consumers on its channel), the findings that shaped them, and the bring-up
failure messages. Audience: developers changing the boot path or a driver, or
porting SLM-OS to another Tegra234 (Orin) board ([porting notes](#porting-to-another-tegra234-board)).

Operators deploying to a board want
[`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md) instead (board
layout, the deploy script, ways back to SD Linux, lab rules). The boot chain
and memory map are in [`jetson-boot.md`](jetson-boot.md); the GPU program's
hardware checks (`slm gpu ...`, `slm golden`, `slm outcheck`, the suite's
fixture check) are in
[`design/slm-gpu-program.md`](design/slm-gpu-program.md#running-the-checks-on-a-board).
Why UEFI-direct is the only Jetson entry:
[ADR 0018](adr/0018-jetson-uefi-direct-only.md).

This material was split out of `docs/deploy/jetson-uefi-direct.md` on
2026-12-08 (docs refresh D2 batch 5). Code comments that cite that file for
"Findings", "Memory clock", "GA10B cold bring-up", "IMX219 camera" or
"Operator library on the cold channel" now mean the sections below.

### Terms

| Term | Meaning |
|---|---|
| BPMP, MRQ | Boot and Power Management Processor, the coprocessor that owns clocks, resets and power domains; an MRQ is one request to it |
| HSP, IVC | Hardware Synchronization Primitives (doorbells, shared mailboxes, semaphores); Inter-VM Communication, the shared-memory ring protocol used over them |
| EMC | External Memory Controller (the DRAM clock) |
| SPE, TCU, RCE | Sensor Processing Engine; Tegra Combined UART, the SPE firmware's console service (console input reaches SLM-OS through it); the camera real-time CPU (RTCPU) |
| CBB | Control Backbone, the on-chip interconnect and its firewall ([`jetson-cbb-report.md`](jetson-cbb-report.md)) |
| NDIV | CPU PLL multiplier; a core's frequency request |
| PoC | Point of Coherency (cache maintenance target) |
| C8, APPL, DBI, P2U, UPHY, LTSSM, PERST# | The PCIe root complex used for the RJ45; its application-layer and DesignWare register windows; its PHY bricks and their BPMP-owned lane assignment; the link training state machine; the endpoint reset line ([`jetson-pcie-investigation.md`](jetson-pcie-investigation.md)) |
| FPCI, CNR, IFR | XUSB's internal PCI configuration window; xHCI's Controller Not Ready bit; the XUSB falcon's boot firmware in the IFR (no firmware load needed) |
| PRI, ACR, WPR, LS PMU, FECS, GPCCS | GA10B's register ring; the Access Control Region loader that verifies low-secure firmware into the Write-Protected Region; the GPU's PMU running the low-secure RTOS; the GR engine's context-switch falcons ([`gpu.md`](gpu.md#terms-used-on-this-page)) |
| TSG, RAMFC, USERD, PBDMA | GPU channel structures: the time-slice group, the channel's saved state, its user-visible put/get page, the pushbuffer DMA engine |
| Session image | A one-shot `SESSION.efi` booted once through BootNext ([`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md)) |

---

## How the hand-off works

```
UEFI (EL2, E2H=0, MMU on)
  │  loads slmos.bin (PE32+) at an address of its choosing
  ▼
boot.S real_start ── x1 = EFI system table? ──no──► direct-load path
  │ yes                                             (QEMU -kernel; on Jetson
  │                                                  kernel_main refuses it)
  ▼
efi_stub_entry()                                  (MMU on, ConOut alive)
  1. find the DTB in the EFI configuration table;
     ask EFI_RNG_PROTOCOL for a 32-byte boot seed
     into slmos_boot_entropy (.data, #1308)
  2. GetMemoryMap; check the link-address range   ── unsafe ──► return
     with efi_check_relocation()                     EFI_LOAD_ERROR to
     read \slmos\models\*.gguf (non-fatal), re-check  UEFI (next boot
  3. ExitBootServices                                 option runs)
  4. install the early VBAR_EL2 fault handler
  5. record slmos_boot_source = UEFI (.data)
  5a. primary path: copy code + .data (+ .got) to the
     link address and zero the BSS, caches on, and set
     slmos_efi_prerelocated = 2 (decided before step 3)
  6. DC CIVAC the loaded image, the destination
     and the DTB to the PoC
  ▼
boot.S .Lefi_continue                              (no stack use)
  7. mask IRQ/FIQ/SError
  8. MMU + caches off in the regime UEFI left active
     (E2H=0 → SCTLR_EL2 / TLBI ALLE2)
  9. fallback only (flag 1): copy code + .data (+ .got)
     to the link address; IC IALLU either way
 10. br into the copy ──► normal Jetson EL2 setup (VHE on),
                          primary_cpu (BSS clear on the
                          fallback only), kernel_main
```

Step 5a is the primary relocation path (#25). The stub decides before
ExitBootServices, and prints the decision through ConOut, whether the copy
may run with UEFI's MMU, translation tables and stack still live:
`efi_prereloc_allowed()` requires every memory-map descriptor overlapping
`[link_base, link_base + image_size)` to be `EfiConventionalMemory`, and the
current SP ± 64 KB to lie outside that range. The rule is checked again,
without boot services, on the map ExitBootServices accepted (the stub's
last prints can change the map); if it fails there the stub falls back
and kernel_main prints `prerelocated: downgraded after EBS`. On the fast
path the console shows `reloc: stub copy, caches on` and kernel_main
prints `prerelocated flag: 2`. Otherwise it shows `reloc: boot.S copy, caches off`,
the flag stays 1, and boot.S does the copy (step 9) and primary_cpu the BSS
clear with the caches off, which took about 21 s on jetson-nano-2 (the
fast path takes 16 ms; all 20 boots of the #25 C4 run took it,
`docs/evidence/nic-25/slmos/c4/boot_checks.txt`). The
`mm` lines printed before ExitBootServices list the descriptors under the
link range (`link`); on jetson-nano-2 one type 07 (ConventionalMemory)
descriptor of 0x3E000 pages starts at 0x80000000, so the primary path
applies.

Design decisions:

- **Relocate to the link address instead of adding a `.reloc` section.**
  The kernel is linked to run with PA == link address (`0x80000000` on
  Jetson); linker symbols, function-pointer tables, `smp_boot.S`
  literals and the identity-mapped page tables all assume it (a direct
  ELF load provides exactly that). Applying PE base relocations would
  still leave the kernel at a different physical address than every one
  of those assumptions. Copying the image restores the invariant for the
  whole kernel at once. Jetson UEFI never grants `0x80000000` to the PE
  loader (the image lands near `0x25C870000`), but the range is
  ConventionalMemory in the UEFI map and therefore the OS's after
  `ExitBootServices`.
- **Check before committing.** `efi_check_relocation()`
  (`kernel/arch/arm64/efi_stub.c`) refuses the copy when the destination
  holds anything that must survive `ExitBootServices` (runtime services,
  ACPI, MMIO, reserved), is not fully described by the map, overlaps the
  loaded image, or contains the DTB. It runs before `ExitBootServices`,
  so a refusal returns `EFI_LOAD_ERROR` to the firmware, which moves on to
  the next boot option instead of hanging the board.
- **ImageBase is the link address** (`.quad _start` in the PE header), so
  firmware that can honour it (QEMU's) loads the image in place and no
  copy is needed.
- **Cache maintenance by VA.** Everything used after the MMU goes off is
  cleaned with `DC CIVAC` while UEFI's identity map is still live, and
  the MMU is switched off in assembly that touches no stack. See
  [Findings](#findings) for why the previous set/way approach failed.
- **Boot source.** `slmos_boot_source` (`kernel/include/boot_source.h`)
  records whether the EFI stub ran (`BOOT_SOURCE_UEFI`) or the image was
  loaded directly (`BOOT_SOURCE_DIRECT`: QEMU `-kernel`, the Pi 5
  firmware, x86-64 Multiboot2). On Jetson, `kernel_main` refuses
  anything but `BOOT_SOURCE_UEFI` (`jetson_refuse_unsupported_entry()`,
  which checks `boot_entry_supported()`) right after `uart_init()`, before
  `dtb_parse`; on refusal it prints the banner and then the `unsupported
  entry` line (ADR 0018; `make check-jetson-entry-order` keeps the
  call between `uart_init()` and `dtb_parse`). It lives in `.data` so
  the value written by the stub survives the copy and the BSS clear.
- **Boot entropy (#1308).** The firmware DTB has no `/chosen/rng-seed` or
  `kaslr-seed`, so the stub asks the firmware's EFI_RNG_PROTOCOL for 32 bytes
  before ExitBootServices and leaves them in `slmos_boot_entropy`
  (`kernel/include/boot_entropy.h`); `rng_init` absorbs and wipes them.
  A `.data` record, not a DTB property: the stub only reads the
  firmware's DTB, and adding a property would mean reallocating it. The
  console says `[slmos] rng: EFI_RNG_PROTOCOL seed, 32 bytes` or `rng: no
  EFI_RNG_PROTOCOL, jitter-only entropy`; the kernel's `[RNG] init:` line
  ends in `efi_rng=32B` or `efi_rng=absent`. Without the protocol the
  boot keeps the jitter-only entropy it had before, unless the CPU's RNDR
  passed its probe; a jitter-only boot prints the `boot entropy is
  jitter-only` WARN and refuses sshd and host-key generation (#1648,
  `docs/security.md` "Jitter-only boots").

### What the stub prints

The pre-`ExitBootServices` stub prints its decisions on the console. This
transcript predates the caches-on stub copy (#25, 90bb8063): after the
`reloc: copy to link address after EBS` line a current boot also prints
`reloc: stub copy, caches on (...)` or, on the fallback, `reloc: boot.S copy,
caches off (...)`.

```
[slmos] A efi_entry
[slmos] CurrentEL=0x0000000000000008
[slmos] HCR_EL2  =0x0000000088000000
[slmos] load     =0x000000025C870000
[slmos] link     =0x0000000080000000
[slmos] size     =0x0000000001950000
[slmos] fdt      =0x00000002679DF000
[slmos] fdt_size =0x00000000000F39DC
[slmos]  mm 07 0x0000000080000000 +0x0003E000 link
[slmos]  mm 01 0x000000025C863000 +0x00001960 load
[slmos]  mm 04 0x0000000266CAC000 +0x00003CA4 fdt
[slmos] reloc: copy to link address after EBS
[slmos] C calling ExitBootServices
EL2
...
[INFO] Boot source: UEFI-direct (EFI stub)
```

`mm` lines are UEFI memory descriptors (type, start, pages) for the
link range, the loaded image and the DTB. A `reloc: ABORT ...` line
names the reason the relocation was refused; the board then continues
to the next boot option.

---

## Cold bring-up at a glance

After ExitBootServices almost every block SLM-OS uses is unpowered or
unclocked, and an MMIO access to such a block stops the board ("Unhandled
Exception in EL3";
[`jetson-cbb-report.md`](jetson-cbb-report.md#the-power-rule-unpowered-blocks-stop-the-board-too)).
So each driver powers its block through BPMP (the Boot and Power Management
Processor, which owns every Tegra234 clock, reset and power domain) itself,
records success in a software flag, and checks that flag before its first
register access; BPMP state queries are never the check (finding 4). Every row
after BPMP is skipped or refused when `bpmp_init` fails; the boot goes on
without that hardware.

The full order in `kernel_main` (`kernel/src/main.c`) on a Jetson boot:
watchdog disable, `uart_init()`, the entry check, `dtb_parse`, `vmm_init`,
`pmm_init`, `gic_init`, `timer_init`, `rng_init` (row 0's seed),
`smp_init` (secondaries up, cluster NDIV sync), then rows 2-9 below in table
order, then `scheduler_init`. Rows 3 and 4 run only if BPMP answers
`MRQ_PING`. Between rows 7 and 8 come `pcie_init` (no Jetson backend),
`hailo_platform_install` and `cdc_ecm_probe_and_register`, none of which
touches a Tegra block.

| # | Block | Brought up by | Guard before the first MMIO | Refusal and failure codes | Ordering enforced by |
|---|---|---|---|---|---|
| 0 | Boot entropy (#1308, PR #1324) | `efi_stub_entry`, before ExitBootServices: 32 bytes from EFI_RNG_PROTOCOL into `slmos_boot_entropy`; `rng_init` absorbs and wipes them | none needed (a firmware call) | no protocol: jitter-only entropy, `efi_rng=absent`; GetRNG error: `efi_rng=failed`. The Jetson firmware (UEFI 36.4.7) offers the protocol: `efi_rng=32B` on jetson-nano-2, 10/10 boots, 2026-12-02 (#1308) | `kernel/tests/test_boot_entropy.c`, `make test-qemu-uefi` |
| 1 | Entry check (ADR 0018) | `jetson_refuse_unsupported_entry()` right after `uart_init()` | `boot_entry_supported(slmos_boot_source)` | anything but `BOOT_SOURCE_UEFI` halts with `unsupported entry` | `make check-jetson-entry-order` |
| 2 | BPMP | `bpmp_init()`: HSP doorbell discovery and IVC handshake ([below](#bpmp)) | `bpmp_is_available()` (initialised and `MRQ_PING` answered) for every later caller | `BPMP init: rc=<n>`: `hsp_init` -1 (no HSP base) or -2 (DIMENSIONING read all ones); `mrq_init` -1 (no SYSRAM address) or the IVC handshake's -1 (bad arguments) or -2 (BPMP did not acknowledge within 500 ms); per call, `mrq_send` -1..-5 | `kernel/tests/test_bpmp.c` |
| 3 | EMC floor (#1161) | `emc_hold_boot_begin()`, only if BPMP answers the ping: `MRQ_BWMGR_INT` `CALC_AND_SET` for 3199 MHz | BPMP only, no MMIO | rate checked after every later boot step and every 2 s; `EMC: 3199 MHz at the end of boot (N checks, M drops)`; `clocks` shows the counters. After boot the [clock governor](#clock-governor-39) sets the floor | `make check-emc-rate-path` (no `MRQ_CLK` `set_rate` on EMC, one owner of the floor); `test_emc_hold.c` |
| 4 | Fan (#1105) | `tegra_fan_init()`: BPMP clocks PWM3 (`0x032A0000`) and the tachometer (`0x039C0000`), deasserts their resets, sets a level; the control task starts later | `g_fan.ready` (set only after the clocks are on) | -1 without BPMP; `fan: PWM3 setup failed (step N)` | `test_tegra_fan.c` (no `make check-*`) |
| 5 | cam_i2c, I2C3 (#1235) | `tegra_i2c_cam_boot_hook(bpmp_rc)`: parent, rate, clock, reset, then `tegra_i2c_init` | `tegra_i2c_bus_is_powered`, inside `i2c_bus_acquire()` | -6 `TEGRA_I2C_ERR_NOT_POWERED`, -7 `IMX219_ERR_BUS_WEDGED`, -4 `slm.camera.ERR_NOT_POWERED` | `make check-cam-i2c-cold-order`, `make check-imx219-session` |
| 6 | PCIe C8 (#25) | `tegra_pcie_c8_boot_hook(bpmp_rc)`: power domain, `vpcie3v3` (PAA.05), clocks and resets, PERST#, link, bus 1 (Type 0), BARs, MSI-X self-test | `pcie_c8_mmio_check()` / `_guard()`; `tegra_pcie_c8_access_begin()`/`_end()` around NIC access; `tegra_pcie_c8_powered_begin()`/`_end()` for root-port-only reads | the cold run returns `TEGRA_PCIE_ERR_*` -20 and -30..-39 (refusals and failures, [`jetson-pcie-investigation.md`](jetson-pcie-investigation.md#error-codes)), printed as `pcie-c8: cold bring-up stopped at <step>: <reason> (rc=<n>, ...)`; C8 stays powered after a late failure such as -35 | `make check-pcie-c8-cold-order` (supply before PERST#, Type 0 config for bus 1), `make check-c8-guard` (no C8 or NIC MMIO outside the guard) |
| 7 | GA10B GPU (#1088, #1092) | `ga10b_cold_run()` one step at a time (13 numbered steps, [`gpu.md`](gpu.md#cold-bring-up); step 1 is the BPMP power-on) | inside the run, each step touches only blocks its predecessors powered and a done step never reruns; afterwards, GPU users check `ga10b_cold_progress()` (for example `>= GA10B_COLD_CHANNEL` before the GPU program attaches) or find no pipeline installed and stay on the CPU. One exception: before the run, `main.c` reads NV_PMC_BOOT_0 and `gpu_init()` reads NV_PMC_BOOT_42 and NV_PMC_ENABLE, and on UEFI-direct boots they answer `0xb7b000a1`, `0x17ba1000`, `0x40000000` (`docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt`) | minus the failed step's number (1-13; the step prints its reason), or -100 `GA10B_COLD_ERR_BUSY`; consumers stay on the CPU | nothing enforces the 13-step order: the steps are an enum run in sequence by `main.c`, and `kernel/tests/test_ga10b_cold*.c` (QEMU test kernel) cover helpers and step names only. Details: [`gpu.md`](gpu.md#cold-bring-up) |
| 8 | RTL8168 NIC (#25) | `pcie_c8_nic_boot_hook()`, then `rtl8169_register()` | the C8 guard (`PCIE_C8_*`, `pcie_c8_guard.h`) | refusals -20 not powered, -21 not UEFI (QEMU DIRECT only), -22 no BPMP, one `rj45:` line each; if C8 is powered but the cold run did not finish, the endpoint-ready flag stays clear, `tegra_pcie_c8_access_begin()` refuses, and the driver prints `rtl8168: C8 link is not up; RJ45 driver not registered` (as after -35, #1340, even though the link itself is at L0). -23/-24 (`PCIE_C8_FAILED_*`) are returned only by the `pcietrain` shell command | `make check-c8-guard` |
| 9 | XUSB / xHCI (#1084) | `xhci_init()` → `xusb_t234_cold_bringup()`, 5 steps ([below](#xusb-cold-bring-up)) | no separate flag: `xhci_init` touches the apertures only after the bring-up returns 0, then checks CAPLENGTH is not all ones, and every later access goes through the controller `xhci_init` set up; a failed bring-up leaves no USB host | -1 for every failure, with the step named on the console (`xusb-cold: BPMP unavailable`, `xusb-cold: step N failed` plus the failing BPMP rc or `controller not ready, USBSTS=...`) | `kernel/tests/test_xhci_tegra.c` (no `make check-*`) |
| - | Camera RCE, extperiph1 | on first camera use, not at boot: `camrtc_init` enables the three RCE clocks and deasserts RESET_RCE_ALL through BPMP, waits 10 ms, and only then reads the RCE HSP | that first HSP read must not return 0 or all ones (a check after powering, not a power test) | [`jetson-camera.md`](jetson-camera.md#what-uefi-leaves-and-what-slm-os-powers) | nothing (`camrtc_init`'s order is in one function; `make check-imx219-session` covers the capture session, not this order) |

Two more boot-time Tegra steps touch no unpowered block: the watchdog disable
at `0x02190000` (before the entry check, so a refused boot stays halted) and
the CPU cluster frequency sync in `smp_init`
(`tegra234_cpufreq_sync_to_boot_cpu()`, `kernel/drivers/tegra_cpufreq.c`,
finding 5). A cluster runs at its fastest core's request, and each core's
request is an NDIV value (the CPU PLL multiplier, 12.8 MHz per step) in a
32-bit word at `0x0E002000 + 8 * (cluster * 4 + MPIDR.Aff1)`; the sync copies
CPU 0's NDIV to every core. Only those words may be touched: the `+4` words
between them are unbacked, and reading one stops the board with an SError
into EL3.

### BPMP

`bpmp_init()` (`kernel/drivers/bpmp/`) runs once, from `main.c`, after
`smp_init`:

1. `hsp_init(0x03C00000)` (TOP0 HSP): reads the HSP DIMENSIONING register
   to find the doorbell blocks (their offset depends on the shared-mailbox,
   semaphore and arbitrated-semaphore counts, so it is computed, not fixed),
   then caches the CCPLEX and BPMP doorbell addresses. An all-ones read
   returns -2.
2. `mrq_init(0x40070000, 0x40071000)`: the CPU→BPMP and BPMP→CPU IVC
   channels, 4 KB each in SYSRAM, mapped Normal Non-Cacheable by `vmm_init`.
   Runs the IVC handshake with the BPMP firmware (500 ms timeout).
3. `bpmp_is_available()` then sends `MRQ_PING` (challenge `0xDEADBEEF`,
   expected reply the challenge shifted left by one) and prints
   `BPMP: MRQ_PING OK`.

Every request after that is one `mrq_send()`: write the IVC frame, ring the
BPMP doorbell, poll for the reply for up to 100 ms, under one spinlock with
IRQs masked (never called from an ISR). A reply that comes after its request
timed out is dropped, never given to the next request (#1691): nothing is sent
while a reply is owed. The first caller after a timeout waits up to 100 ms for
it before its own request, so that call can keep IRQs masked for up to 200 ms;
later callers fail at once until the reply comes. Codes: -1 not initialised,
-2 TX channel busy, -3 TX commit rejected or doorbell ring failed, -4 timeout,
or an earlier request's reply is still owed and this one was not sent, -5 RX
consume failed; the
BPMP's own error comes back separately. MRQs used: `MRQ_PING`, `MRQ_CLK`
(enable, disable, rates, parents), `MRQ_RESET`, `MRQ_PG` (power domains),
`MRQ_UPHY` (PCIe lanes), `MRQ_THERMAL`, `MRQ_BWMGR_INT` (the EMC floor). The
HSP and SYSRAM addresses are compiled in (`kernel/include/platform.h`);
L4T Linux takes the same channel locations from the device tree's `bpmp`
node, so compare them there on another board.

The numeric clock, reset and power-domain ids SLM-OS passes are the
Tegra234 ABI values from L4T's `tegra234-clock.h`, `tegra234-reset.h` and
`tegra234-powergate.h`, copied as `TEGRA234_CLK_*`, `TEGRA234_RESET_*` and
`TEGRA234_POWER_DOMAIN_*` into `kernel/include/platform.h` (GPU clocks and
reset, PCIe C8, EMC, fan, UARTA) and `kernel/include/tegra234_clocks.h` (the
GPU power domain, XUSB, camera, RCE, I2C). They are SoC-wide, not board-specific.

### The two lab boards

| | jetson-nano-1 | jetson-nano-2 |
|---|---|---|
| ESP | 4 GiB `SLMOS-ESP` on NVMe | 4 GiB `SLMOS-ESP` on NVMe |
| Power-on default | SD Linux (UEFI-direct runs need BootNext) | UEFI-direct SLM-OS (BootOrder `0009` first) |
| Camera | IMX219 on connector A; the only lab board with one | none |
| Onboard RJ45 | the board's network port. With a cable, 3 of 3 cold power-on boots passed on 2026-12-18 (link, DHCP and ping), 7 of 9 cold boots in all by then. No later capture in `docs/evidence/` shows the failure below, and a warm reset on 2026-12-23 passed too (`docs/evidence/gpu-speed-1488/warm-reset/nano-1/`). Until 2026-12-08: every jetson-nano-1 UEFI-direct boot after a warm reset from SD Linux stopped at the MSI self-test with rc=-35 and left the RJ45 unregistered (3 of 3 in #1340 and one more on 2026-12-08; on 2026-12-08 498 of the 500 self-test interrupts arrived). Cold power-on boots (2026-12-17/18, #1539, `docs/evidence/1539-no-reboot/`): 4 of 6 passed the self-test (500/500) with the RTL8168 registered, the first passing nano-1 boots on record; the other 2 stopped at the same self-test with no interrupt delivered. #1340 is open, cause not established | works (#25: 10/10 cold and 10/10 warm boots) |

Deploy details per board: [`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md).

### Porting to another Tegra234 board

What is SoC-wide, what is specific to the Orin Nano module or the dev-kit
carrier, and where each value comes from. "Compiled in" means a constant in
the source, not read from the device tree (DT) or the UEFI memory map.

| Item | Value on the dev kit | Source | Scope |
|---|---|---|---|
| Console | TX to UARTC `0x0C280000`, RX from TOP0 HSP shared mailbox 0 `0x03C10000` (filled by the SPE firmware); `uart_init()` does not reprogram the UART (baud and clock as the firmware left them, 115200 8N1 in the lab); RX is polled | compiled in (`platform.h`, `uart_tegra.c`) | SoC addresses; which UART the carrier's debug port carries, and how it reaches the lab host, is board wiring ([`jetson-boot.md`](jetson-boot.md#serial-console)) |
| BPMP transport | HSP `0x03C00000`, IVC `0x40070000`/`0x40071000` | compiled in | SoC and BPMP firmware layout (see [BPMP](#bpmp)) |
| Clock, reset, power-domain ids | `TEGRA234_*` | compiled in, from L4T's ABI headers | SoC-wide |
| EMC floor | 3199 MHz (`TEGRA234_EMC_MAX_HZ`, the top rate of this module's EMC table under JetPack) | compiled in | module: another module's table may top out elsewhere |
| DRAM | three ranges in `pmm_init` (four `pmm_add_region_split` calls, because the first is split around the 4 MB camera frame carveout at `0xA1000000`): `0x80000000`-`0xBDE00000`, `0xC2000000`-`0xFFFE0000`, `0x100000000`-`0x240000000`, about 6.9 GiB above the kernel image; OP-TEE at `0xBE000000`-`0xC2000000` skipped; NC DMA pool `0xBDE00000` (2 MB) | compiled in from the dev kit's `/proc/iomem`; at run time only the DT's reserve map, the DTB itself and the model pages the EFI stub delivered (`boot_models_reserve()`) are carved out | module (8 GB Orin Nano): a different DRAM size or carveout layout needs new ranges |
| CPUs | 6 cores, MPIDRs `0x000`, `0x100`, `0x200`, `0x300`, `0x10200`, `0x10300` | count from the DT (capped at `MAX_CPUS` = 8, `config.h`); MPIDRs compiled in (`kernel/sched/smp.c`) | module: an 8- or 12-core Orin needs the table and `MAX_CPUS` changed |
| GIC | distributor `0x0F400000`, redistributors `0x0F440000`+ (64 KB-aligned frames, CPU 0-3 at `0x0F440000`-`0x0F4A0000`, then a gap, CPU 4-5 at `0x0F500000` and `0x0F520000`) | compiled in | SoC |
| Hardware timer ticks | need the patched tegra234 BL31 (`tools/tfa-patches/0004-*`); `make kernel PLATFORM=JETSON_ORIN_NANO JETSON_HW_TICK=OFF` builds the cooperative fallback for a stock BL31 | build flag | firmware |
| SMMU | not programmed: SLM-OS has no SMMU driver, and every DMA master it uses (GPU, RCE, xHCI, the NIC) is given physical addresses with the SMMU in the bypass state UEFI leaves | n/a | firmware: a UEFI that leaves the SMMU translating would break all four |
| PCIe C8 | apertures, P2U lanes, SPIs 356/357, power domain 13 compiled in; lanes, link speed and the `vpcie3v3` supply GPIO read from the DT node `pcie@140a0000` | mixed | carrier: which controller carries the NIC, and its supply GPIO |
| Ethernet | RTL8168 on C8 | compiled in | carrier (other carriers use the SoC's EQOS/MGBE) |
| Camera | I2C3, mux and reset GPIOs, connector A, NVCSI port B / stream 1 | compiled in | carrier ([`jetson-camera.md`](jetson-camera.md)) |
| Fan | PWM3 `0x032A0000`, tachometer `0x039C0000`, nvfancontrol's quiet curve | compiled in | carrier |
| GPU | 1 GPC / 4 TPCs checked in step 9; constant GR table generated from a jetson-nano-2 nvgpu trace; firmware from L4T 36.4.7's `ga10b` set | compiled in | module: another floorsweep fails step 9 by design |
| XUSB | port roles (usb2-0 device-mode USB-C, usb2-1 hub, usb2-2 M.2); pad calibration from the fuses at `0x03810000` | roles compiled in, calibration read per boot | roles are carrier wiring |
| UEFI teardown | everything above was measured after UEFI 36.4.7's ExitBootServices | n/a | firmware: recheck which blocks are left on after a different L4T release |
| GPU PMC reads before power-up | `main.c` (NV_PMC_BOOT_0) and `gpu_init()` (NV_PMC_BOOT_42, NV_PMC_ENABLE) read GPU BAR0 at `0x17000000` before `ga10b_cold_run()` step 1, unguarded; they answer after UEFI 36.4.7 (why they are reachable before SLM-OS powers the GPU is not established) | compiled in | firmware: recheck first on another board or UEFI release, since an abort there would stop the boot |


---

## What works after a UEFI-direct boot

| Area | State |
|---|---|
| Console | UARTC output; input through the TCU HSP mailbox |
| CPUs | 6 online at EL2h through PSCI `CPU_ON`, NDIVs equalised to CPU 0's (1728 MHz) |
| Preemption | Hardware timer ticks on every CPU (patched BL31) |
| Memory | The PMM regions skip the OP-TEE carveout (about 6.9 GiB in the three PMM ranges above the kernel image (heap start `0x83260000`); a booted kernel reported 6,125,504 KB free after boot-time allocations (`docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt`)); UEFI's only firmware-owned RAM below `0x240000000` is 128 KB of RuntimeServicesData at `0xFFFE0000`, which the PMM range already stops at |
| BPMP | IVC handshake and MRQ calls work; every cold bring-up depends on it (see the table above) |
| USB / network | Works (#1084). `xhci_init` brings XUSB up from cold (see [XUSB cold bring-up](#xusb-cold-bring-up)); the hub on usb2-1 and the RTL8153 behind it enumerate, CDC-ECM binds; DHCP, ping and the telnet shell work. USB2 only: the SuperSpeed lanes are not used. The lab boards' RTL8153 adapters were removed in December 2026, so they have no `usb0`; their network is the RJ45 |
| Camera RCE | Works: `rcediag` completes HELLO, PING and `CH_SETUP`. MB2 loads the RCE firmware before UEFI, and `camrtc_init` powers RCE through BPMP |
| Camera I2C / IMX219 | Works on jetson-nano-1, the board with the camera (#1235; see [IMX219 camera](#imx219-camera-1235) and [`jetson-camera.md`](jetson-camera.md)): `imx219` reads CHIP_ID 0x0219, `csidiag` captures (status=1), and Lua capture, `camera_sweep.lua`, `camera_flatfield.lua` and `demo_imx219_mnist.lua` run (CHIP_ID, `csidiag`, Lua capture, the demo and `camera_metrics.lua` rechecked 2026-12-08) |
| GPU | Works (#1088). Brought up from cold during boot (see [GA10B cold bring-up](#ga10b-cold-bring-up)); the MNIST GPU pipeline (`slm.gpu_run_mnist`, `slm.model_infer_file` with `gpu use inference on`) runs on an SLM-OS-created channel. The sched and eviction GPU consumers and the operator library run on the same channel (#1092, PR #1095; see [Scheduler and eviction GPU consumers](#scheduler-and-eviction-gpu-consumers-1092)) |
| PCIe | The generic PCIe layer has no Jetson backend (`pcie: no backend available`). PCIe C8, the only root complex SLM-OS uses on Jetson, is brought up by its own cold run (#25) |
| Onboard RJ45 | The network port of both lab boards. Works on jetson-nano-2; on jetson-nano-1 the bring-up failed on 2 of the first 9 cold power-on boots and on the first 4 warm resets, all by 2026-12-18; no later capture in `docs/evidence/` shows the failure, but its cause is not known (#1340, open) (#25; see [Onboard RJ45](#onboard-rj45-rtl8168-on-pcie-c8-25)): C8 cold bring-up, RTL8168 as `eth0`, DHCP, telnet, iperf3 TCP/UDP at or above stock Linux, 1 GiB to-DUT about 0.2 % behind its best case |
| Models from disk | Works ([ADR 0002](adr/0002-uefi-model-delivery.md), [Models on the ESP](deploy/jetson-uefi-direct.md#models-on-the-esp)): a 1.04 GiB GGUF reads in 780 ms from NVMe, 68 s from SD; 20/20 cold boots verified it and `slm load` took 346 ms (c69438a2, 2026-11-07; that run's 55.6 s from power-on to `slmos>` predates the caches-on stub copy of 2026-12-01, 90bb8063, which removed about 21 s) |
| Memory clock | UEFI leaves EMC at 204 MHz. Right after `bpmp_init`, `main.c` asks BPMP's bandwidth manager for a 3199 MHz floor (finding 18); the rate is checked after every boot step and every 2 s after boot. After boot it is 204 MHz again until something runs ([clock governor](#clock-governor-39)). `clocks` shows the rates and the check counters, `clocks emc <MHz>` requests another floor |

CPU inference on Qwen2.5-1.5B Q4_K_M from `/boot/models` (c69438a2, 2026-11-07;
current figures for every path are in [`results.md`](results.md)), measured after a cold boot with EMC at 3199 MHz: the 64-token prompt
`bench/475/prompts/p1.txt`, greedy, `--gpu cpu`, 256 tokens gives TTFT 155.8 s
and 0.400 tok/s, on one CPU (`--threads` had no effect before #1170). EMC at 204 MHz gives 165.6 s and 0.384 tok/s, so memory clock is
not what limits the CPU path. `slm load` does feel it: 590 ms at 204 MHz.

### Clock governor (#39)

Boot runs with the CPUs at 1728 MHz, the GPU at 1020 MHz and the memory (EMC) at
3199 MHz. Once the shell is up, the governor (`kernel/sched/cpu_boost.c`, the
one that raises the CPU clock on the Pi 5) lowers them when nothing needs them:

| Clock | Idle | During inference | CPU busy with something else | How it is set |
|---|---|---|---|---|
| CPU, all six cores | 730 MHz (NDIV 57) | 1728 MHz (NDIV 135) | 1728 MHz | a register per core |
| GPU (`gpusysclk`, `gpc0clk`) | 306 MHz | 1020 MHz | 306 MHz | `MRQ_CLK` |
| Memory (EMC) | 204 MHz | 3199 MHz | 3199 MHz | bandwidth-manager floor (finding 18) |

They are raised in the order of the table and lowered in the reverse order.

- **Inference raises all three:** a language model prompt on any path, an ONNX
  inference, and the `slm` GPU check commands. Each registers as a holder and
  does not wait for the clocks. They are lowered 1 s after the last holder ends.
- **Loading and launching a model raises CPU and EMC** for as long as the call
  runs: `slm load`, `slm launch`, and loading or swapping an ONNX model. Neither
  computes on the GPU, so its clock stays low. Loading a `.hef` file and reading
  a model file from a file system before the load are not covered.
- **A busy CPU raises CPU and EMC.** Every 500 ms the governor takes the load of
  each CPU, the share of the time since its last look that the CPU did not wait
  in its idle loop. A load of 90 % raises the two clocks. While they are up for
  that reason, a CPU counts as busy at 20 %, and the clocks go down after a hold
  that begins at the last look that found one. The hold is 1 s, and up to 30 s if
  the clocks cycle (below).
- **Why two limits.** The same work is a smaller load at the high clocks. With
  one limit the clocks would go down, the CPU would fill up, and they would go up
  again, for ever. A load that raised them is at least 90 % at the low clocks,
  so it is at least 22 % at the high ones if they do the work up to four times
  as fast. The CPU clock alone is 2.4 times as fast. Receiving from the network
  also waits for the memory: at the low clocks it stops at 403 Mbit/s, and 420
  Mbit/s are a load of 34 % at the high ones (table below), about three times
  less. That was the smallest load that raised the clocks in the network runs, so
  a lower limit of 35 % would have been too high.
- **The hold grows if the clocks cycle.** The memory clock alone differs 15.7
  times, so some work can still be over 90 % at the low clocks and under 20 % at
  the high ones. If a CPU is busy again within 10 s of a lowering by this rule,
  the next hold doubles: 1, 2, 4 s and so on up to 30 s. In a simulated 5 minutes
  of such work the clocks changed 27 times instead of 400. After a pause of more
  than 10 s the hold is 1 s again. Bursts of work that come closer together than
  that keep the clocks up in between: on the board the hold went from 1 to 2, 4
  and 8 s. The hold after an inference or a model load does not grow, and a
  lowering at its end does not make the next one grow.
- **The delay.** A CPU that becomes busy runs at 730 MHz for 0.5 to 1 s until the
  governor has seen it. Work shorter than that stays slow, and so does work that
  loads the CPU less than 90 % at 730 MHz. Inference and model loads do not wait
  for a look. After the load ends, the clocks stay up for 1 to 1.5 s, or longer
  with a grown hold.
- **Network traffic** raises the clocks when it fills CPU 0, a large transfer for
  example, so its first 0.5 to 1 s run at the low clocks. `net_pump` on a quiet
  network, open telnet sessions, the fan task and the governor itself sleep
  between their passes and don't raise them.
- **Components that poll** with `yield()` load their CPU to 100 % although they
  only wait, so CPU and EMC go up 0.5 to 1 s after they start and down 1 s after
  they end, or later with a grown hold. `echo` ends 60 s after its start, whether
  messages come or not. `listener` and `sensor_monitor` end 30 s after their last
  message, so messages that keep coming keep the clocks up. `digit_classifier`
  sleeps between its looks and does not raise them
  (`kernel/src/component_runtime.c`).
- **No false "busy".** A CPU without timer ticks is never busy, for example one
  that is offline or halted. In a `JETSON_HW_TICK=OFF` build the ticks are made in
  `schedule()`: a CPU waiting in its idle loop takes none, a task that polls with
  `yield()` is seen, and one that computes without yielding is missed, so the
  clocks stay low for it. CPU 0 is not watched in that build, because it never
  waits there. The other CPUs have no tick there that ends a wait, and a wait
  counts when it ends: one that works for 20 ms and then waits past the end of the
  window can read busy once, and CPU and EMC then go up for one hold.
- **What does not raise the GPU:** the scheduling and eviction policies on it,
  and everything that is not inference. Measure those with `clocks fixed`.
- **Cost.** The idle loop reads the timer before and after each wait and adds the
  difference to the CPU's `sched_diag` line; `schedule()` and the context switch
  are unchanged. The governor reads two values per CPU at each look, in the wakeup
  it had already (2 per second). It reads them without a lock and sends no
  interrupt; the decision is made under its own `boost_lock`, which it took at
  each look before, too. BPMP is called only to change a clock.
- **A clock that does not rise** is tried again while it is still wanted, after
  0.5 s and then after twice as long each time, up to 30 s, as a lowering is. A
  prompt that starts during such a wait has it tried at once.
  Both are counted (`clocks`). If BPMP stops answering, the CPU clock still
  follows the rule, because it does not go through BPMP. One request waits 100 ms
  with interrupts masked, the next waits up to 100 ms for the late reply, and
  after that each fails at once until the reply has come.
- **What the CPU registers say** is what each core asks for, and a cluster runs
  at its highest core's request. The governor writes and reads back all cores.
  `clocks` and `cpu` also measure the speed of each core, over 2 ms, by its cycle
  counter.
- **Time does not follow the CPU clock.** Ticks, sleeps, timeouts and
  `timer_busy_wait_us()` use the 31.25 MHz system counter. The loops in the GPU
  and Falcon code that count iterations take up to 2.4 times longer at 730 MHz;
  they are minimum delays or limits on polling, so a longer one is safe.
  Benchmarks report real time: run them after `clocks fixed`.
- **One owner.** One task, `cpu_boost`, makes every clock change after boot, the
  ones the [`clocks` command](shell.md#clocks) asks for included. It reads
  every lowering back and tries again if it did not take effect.
- **The EMC's 204 MHz are a floor, not a rate.** BPMP keeps the EMC higher for
  some seconds after memory traffic and lowers it by itself: 2133 MHz 1.3 s after
  a GPU prompt, 665 MHz at 2.2 s, 204 MHz by 3.8 s. So a lowering has worked when
  BPMP accepted the floor and the EMC reads at or above it. Raising it, and
  `clocks fixed`, need 3199 MHz read back. BPMP also raises the EMC by itself
  under load.
- **The EMC check** that runs every 2 s from the fan task follows the governor's
  last request, so a lowering is not counted as a drop. `make
  check-emc-rate-path` rejects any other caller that sets the floor.
- **Where it runs:** on the last CPU, with the fan task. An EMC change is one
  BPMP call of 7 to 11 ms with interrupts masked on the calling CPU, which would
  hold up the network on CPU 0.
- **If it is killed,** the fan task starts it again within 2 s and it continues
  from the stored state. If it cannot start, or BPMP does not answer, the clocks
  stay as boot left them. If the GPU was not powered up at boot, only the CPU and
  the EMC are governed.
- **Limit: only the fan task replaces it.** If the fan driver or its task did
  not start (a `[WARN] fan:` line at boot), a killed governor stays dead, the
  clocks stay as they were and `clocks fixed`, `auto` and `emc` fail until a
  reboot. A fault that halts the last CPU stops both tasks with the same
  result, and `clocks` cannot tell: it still shows the governor as running.

First readings with the CPU clock governed, jetson-nano-1 at 0db2e349, one cold
boot, 2026-12-22. That build called a CPU busy when it had not idled for 500 ms,
and did not raise the clocks for a model load:

| What | Reading |
|---|---|
| Wall power, idle at the prompt, sessions closed, 62 s | 6.68 W mean (6.62-6.73) |
| Measured CPU speed | 729 MHz idle; 1725-1728 MHz during a prompt and in fixed mode; 1343-1344 MHz at `cpu ndiv 105` |
| Lua loop on CPU 0 | CPU and EMC at their high clocks at the first look after 0.7 s, GPU at 306 MHz; low again after the loop ended and after it was killed |
| Two idle telnet sessions | nothing raised |
| GPU prompt | 53.51-53.52 tok/s, first token 79 ms, then 74 ms |
| `slm load` | 711 ms |
| `bench context 1 1000` | 161-162 ns in fixed mode, 365-367 ns in auto |

`bench context` is too short for the busy rule, so in auto mode it runs at
729 MHz: latency figures need `clocks fixed`. The clocks came back to 729, 306
and 204 MHz after `slm stop`, a killed prompt, a killed loop, a loop together
with a prompt, and a killed governor with the connection dropped; no raise and no
lowering failed, and `slm outcheck` passed.

At 2d6c0cba, with the load rule and the model loads (jetson-nano-1, one cold boot,
2026-12-22), `slm load` took 349 ms (359 ms on main), decode ran at 53.52-53.54
tok/s with a first token after 79 ms and then 74-75 ms, and a Lua loop had not
raised the clocks after 0.7 s and had after 1.4 s. No raise and no lowering
failed. At ccd36ae2 (one cold boot, same day) `slm load` took 347 ms and decode
ran at 53.68-53.70 tok/s with a first token after 79 and then 73 ms. When a prompt
ended during a loop, only the GPU came down.

Network throughput, iperf3 over the RJ45 of jetson-nano-1 from and to
jetson-nano-2, 2026-12-22, 3 runs of 10 s each, at ccd36ae2 one of 10 s and one of
20 s. The first two rows are clocks set or left low, without the busy rule:

| Clocks | Build | To jetson-nano-1 | From jetson-nano-1 |
|---|---|---|---|
| CPU 729 MHz, EMC 204 MHz, set by hand | 0db2e349 | 403 Mbit/s | 709-716 Mbit/s |
| CPU 1728 MHz, EMC 204 MHz | 4c8620d2 | 440-442 Mbit/s | 829-835 Mbit/s |
| auto, from idle clocks | 2d6c0cba | 894-913 Mbit/s | 900-915 Mbit/s |
| auto, from idle clocks | ccd36ae2 | 897 and 927 Mbit/s | 930 and 933 Mbit/s |
| `clocks fixed` | 4c8620d2 | 941 Mbit/s | 936-939 Mbit/s |

At ccd36ae2 the first second ran at 522 and 675 Mbit/s to the board and at 829 and
798 from it, and every later one at 933-944 and 940-941. A steady 420 Mbit/s of
TCP to the board and 700 Mbit/s of UDP from it held every second for 20 s, with no
datagram lost. The clocks rose once and fell once per run, and the hold stayed at
1 s. A TCP send at a limited rate could not be tested: `iperf3d` ignores `-b`
there (#1717). At 2d6c0cba, sending dipped to 843 Mbit/s in some seconds.
`clocks`, which measures each core for 2 ms, was run every second then; the dips
did not come back with it run every 4 s or not at all, so it is the likely cause,
but that is not proven.

The load of CPU 0 at the high clocks, from the `cpu load` line of `clocks` at
ccd36ae2:

| Transfer | Load of CPU 0 |
|---|---|
| Receiving at line rate | 77 % |
| Sending at line rate | 78-82 % |
| Receiving 420 Mbit/s | 34 % |
| Sending 700 Mbit/s, UDP | 38-39 % |

The CPU use in iperf3's own report is another measure: `iperf3d` counts the ticks
that find a task running, on all CPUs together. At 2d6c0cba it said 71-73 %
receiving, 29 % at 420 Mbit/s and 92-94 % sending. The 30.8 % for sending in the
[#25 table](networking.md#onboard-rj45-jetson-rtl8168-on-pcie-c8-25) is that figure
from an earlier build; why it differs is not known.

The figures below are from the governor's first version, which left the CPUs at
1728 MHz and had no rule for busy CPUs.

Measured on jetson-nano-1 at 7956785f, one cold boot, 2026-12-22:

| What | From idle clocks (auto) | Fixed mode |
|---|---|---|
| GPU prompt, decode | 53.70-53.80 tok/s | 53.85-53.86 tok/s |
| GPU prompt, first token | 77-80 ms | 76-77 ms |
| Scheduler policy on the GPU, average per dispatch | 682-683 µs | 148 µs |
| ONNX (`bench infer-stress 2 20`), average | 2.94-3.01 ms | the same range |
| 2 MB RAM copy, median | 1233 µs | 1217 µs |

Against main, jetson-nano-1, one cold boot per image, 2026-12-22:

| What | main c62cbab3 | Governor 767f8984 |
|---|---|---|
| Model load, as `slm load` prints it | 359 ms | 608 ms (EMC at 204 MHz) |
| `slm launch` | 0.12 s | 0.13 s |
| First token, first prompt | 74 ms | 78 ms |
| First token, later prompts | 73 ms | 73 ms (2.2 s apart, so the GPU was low again) |
| Decode | 53.50-53.51 tok/s | 53.47-53.72 tok/s |
| `bench context 1 1000`, mean of 5 runs right after boot | 161.8 ns (160-163) | fixed 163.2 ns (161-165), auto 162.8 ns (161-165) |

`bench context` was also compared within that boot, in 6 rounds of 3 runs with
the modes alternating, the first run right after `bench eviction-decide`: auto
164.2, 161.7 and 162.0 ns, fixed 161.3, 161.0 and 161.0 ns. In auto mode single
switches took up to 2.8 µs; p95 stayed at 192 ns. Two earlier single runs in auto
mode, after other GPU benches, read means of 190 and 268 ns with a p99 of 1376
and 1696 ns. These rounds did not reproduce that, and its cause is not known.

Nine GPU prompts at 767f8984 gave no failed raise and no failed lowering; the
EMC read 204 MHz by 4.3 s after a prompt. The clocks came back to 306 and
204 MHz after a normal end, `slm stop`, a `kill` of the prompt's task, a killed
governor (replaced within 2.6 s at 7956785f) and a killed governor with the
connection dropped during the same prompt.

### Onboard RJ45 (RTL8168 on PCIe C8, #25)

Works after a UEFI-direct boot on both lab boards; on jetson-nano-1 the bring-up
failed on some boots until 2026-12-18 (#1340, below). The Super Developer Kit's RJ45 is a
Realtek RTL8168H (`10EC:8168`, rev `0x15`) behind Tegra234 PCIe root
complex C8 (`pcie@140a0000`), Gen1 x1, not the Tegra EQOS MAC. UEFI
drives the NIC itself (the PXE and HTTP boot entries on jetson-nano-2
use it), and edk2's `OnExitBootServices` handler then tears C8 down:
link to L2, REFCLK cut through `APPL_PINMUX` (CLK_OUTPUT_IN_OVERRIDE_EN
set), core and APB resets asserted, core clock gated, controller
disabled through BPMP, power domain off. SLM-OS brings C8 up from cold
during boot (`tegra_pcie_c8_boot_hook()`, right after `bpmp_init`,
UEFI-direct only), as it does for XUSB and GA10B; the RTL8168 driver
then registers as `eth0`. Order
constraints, checked on the source by `make check-pcie-c8-cold-order`:

1. Power the block through BPMP before any C8 register access (an
   access to the unpowered block raises "Unhandled Exception in EL3").
2. Enable `vpcie3v3` (`VDD_3V3_PCIE`, a fixed regulator switched by AON
   GPIO PAA.05, active high) before PERST# is released. With the supply
   off the link stops at LTSSM 0x03, the stall of the April 2026
   attempts (then made after a kexec from Linux).
3. Clear CLK_OUTPUT_IN_OVERRIDE_EN (REFCLK on) before PERST# is
   released.
4. Enumerate bus 1 with Type 0 configuration requests.

Boot log lines to look for: `pcie-c8: link up: LTSSM 0x11 Gen1 x1, ...`
after the bring-up, then `rj45: PCIe C8 powered; RTL8168 driver may
register`, the RTL8168 open, and `net: default route via eth0` once eth0
holds a lease. A refusal prints one `rj45:` line with the code instead
(see [Troubleshooting](#troubleshooting)).

Measured on jetson-nano-2 (evidence `docs/evidence/nic-25/`): L0 and a
working link on 10/10 cold and 10/10 warm boots; power-on to the first
ping on the RJ45 47.25 s median (stock Linux 61.05 s); iperf3 TCP
941.5 / 940.6 Mbit/s DUT-RX / DUT-TX, UDP 950 / 950 Mbit/s with 0 %
loss (TCP and UDP at or above the Linux reference), and 1 GiB to /
from the DUT in 9.140-9.147 s / 9.142-9.143 s with matching sha256
(`final/slmos/bulk_fix/`). The to-DUT time is about 0.2 % behind the
Linux best case; Linux measured 9.127-9.320 s depending on the boot.
The full comparison is in
[`networking.md`](networking.md) ("Onboard RJ45"); the bring-up, its
error codes and the root cause of the old stall in
[`jetson-pcie-investigation.md`](jetson-pcie-investigation.md). On
jetson-nano-1 the bring-up stopped at the MSI self-test after the first 4 recorded
warm resets (until 2026-12-08) and on 2 of the first 9 cold power-on boots. The last 3
of those 9, on 2026-12-18 with a cable in the port, had link at 1000 Mb/s, DHCP and ping.
No later capture in `docs/evidence/` shows the failure, and a warm reset on 2026-12-23
passed (`docs/evidence/gpu-speed-1488/warm-reset/nano-1/`). The cause is not known
(#1340, open).
Commands: `c8`, `rtl`, `net linklog`, `net dhcpbench`, `iperf3`,
`bulk` (see `help <cmd>`).

Two follow-ups listed when #25 closed have no record of being done and no open
issue: the operator cable-pull re-test on the final image (the TX stall after a
link loss is fixed and measured with `rtl linkflap`: first TX 2-10 ms after
the carrier opens, 2-61 ms after the PHY link) and an integrated Linux and
SLM-OS bench run.

### XUSB cold bring-up

`kernel/drivers/usb/xhci/xusb_t234_cold.c` repeats what NVIDIA's own
UEFI drivers do when they start the controller
(`XhciControllerDxe`, `UsbPadCtlTegra234.c` in edk2-nvidia; cached at
`~/slmos-ref/tegra-l4t/edk2-nvidia-usb/`). UEFI's ExitBootServices
handler halts the controller, powers the pads down and power-gates
XUSBA/XUSBC, so all of it has to be redone:

1. BPMP: deassert `XUSB_PADCTL` reset; enable the fuse, `pll_e`,
   `utmip_pll`, `usb2_trk` and XUSB core/falcon/fs/ss clocks.
2. BPMP: power XUSBA (SuperSpeed partition) and XUSBC (host).
3. Pads: read `FUSE_USB_CALIB_0` / `_EXT_0`, power the bias pad and run
   tracking, program the USB2 pads of the host ports (usb2-1 hub,
   usb2-2 M.2), override VBUS/ID to host. The USB-C port (usb2-0) is a
   device-mode port and is left alone.
4. FPCI: BAR0/BAR2 decode, `AXI_CFG = 5`, memory space + bus master.
5. Wait for `USBSTS.CNR` to clear.

No falcon firmware is loaded: Tegra234 boots the falcon from IFR
firmware (MB2 logs `xusb: Authentication Finalize Done` / `Binary xusb
loaded`), which is why Linux's `tegra234_soc` has no `.firmware`. The
pad values the helpers produce match the registers Linux programs on
jetson-nano-2 (pinned in `kernel/tests/test_xhci_tegra.c`).

The driver then treats the bus as freshly reset: the first connected
USB2 root port is enumerated without waiting for a re-plug, and devices
are addressed with `ADDRESS_DEVICE` (BSR=0) so the controller assigns
the USB address; `usb_core` then reuses that address and sends no
`SET_ADDRESS` of its own.

### IMX219 camera (#1235)

UEFI leaves the camera I2C controller (`cam_i2c`, `0x03180000`)
unclocked. That controller is I2C3 (tegra234.dtsi gives it
`TEGRA234_CLK_I2C3`, parent `PLLP_OUT0`, and `TEGRA234_RESET_I2C3`).
SLM-OS used I2C2's ids until #1235 (the kexec boot used until ADR 0018
hid the error, because Linux had left I2C3 running). BPMP reports the
other camera blocks (extperiph1, VI, NVCSI, NVCSILP, the VI and ISPA
power domains) off, even under idle Linux. SLM-OS turns extperiph1 on
itself; VI and NVCSI are powered by RCE and still read off in BPMP after
captures, with the session open. The three RCE clocks already read on before
`camrtc_init` runs (2026-12-08); `camrtc_init` enables them anyway. The
whole camera path (RCE transport, VI wire format, GPIO, session) is in
[`jetson-camera.md`](jetson-camera.md); this section keeps the boot-time
part.

Right after `bpmp_init`, `main.c` calls
`tegra_i2c_cam_boot_hook(bpmp_rc)` (`kernel/drivers/i2c/i2c_tegra_cold.c`).
Without BPMP it does nothing. Otherwise it runs `tegra_i2c_cold_run()`
(through `tegra_i2c_cam_boot_hook_ops`):

1. Clock parent `PLLP_OUT0` (checked against what BPMP reports).
2. Div-clk rate 136 MHz; a rate more than 1% off is refused, because
   the 100 kHz bus timing depends on it.
3. Clock enable, checked with `CMD_CLK_IS_ENABLED`.
4. Reset pulse (a plain deassert if BPMP refuses the pulse).
5. `tegra_i2c_init`, the first controller register access.

Every step before 5 is a BPMP call, so a refusal leaves the controller
untouched. The boot log reports the result:

```
cam_i2c cold: I2C3 parent=102 rate=136000000 Hz, clock on, reset pulsed, controller programmed
```

A bus counts as powered only once `tegra_i2c_init` has succeeded on it
(`tegra_i2c_bus_is_powered`). The transfer entry points
(`tegra_i2c_write_reg16`, `tegra_i2c_write_reg16_val16`,
`tegra_i2c_read_reg16`, `tegra_i2c_dump_status`) refuse an unpowered
bus with -6 (`TEGRA_I2C_ERR_NOT_POWERED`) before any MMIO, and
`camera_open` turns that into -4 (`slm.camera.ERR_NOT_POWERED`). An init
that reached the controller but timed out is -7
(`IMX219_ERR_BUS_WEDGED`). That state is sticky until
`slm.camera.imx219_session_reset()`, which also marks the bus unpowered
so the next use reprograms the controller (the recovery for one that
faults mid-session). If the boot-time run failed before reaching the
controller (a refused BPMP step), the `imx219` command and the first
capture retry the cold sequence; if its `tegra_i2c_init` timed out, the
bus is wedged from boot and they return -7 without retrying.
`tegra_i2c_init` itself is not guarded: it writes the controller
registers, so after a UEFI-direct boot it must only be reached through
the cold run, which calls it last.

The capture session now tracks the RCE channel and the sensor state
separately. Before this change, a capture after `csidiag` or `imx219`
failed with status=14 (FALCON_ERROR, FRAME_START_TIMEOUT), because
those commands leave the sensor in standby
([`jetson-camera.md`](jetson-camera.md#capture-session)). The hardware evidence below covers both cases: the first Lua
capture after `csidiag`, and the first after `imx219`, each ran plan=2
(a restream on the open channel). The QEMU session runner tests cover
them too.

`camstate` prints the camera clocks and power domains from BPMP queries
only (no camera MMIO), so it is safe before the camera blocks are powered.

Measured on jetson-nano-1 at `31c64b4d`, on two UEFI-direct boots with
the commands in different orders, the camera facing an evenly lit
light-grey card:

| Check | Result |
|---|---|
| `boot_test --count 10` | 10/10 (56.6 s each to `slmos>`, before the caches-on stub copy of 2026-12-01, 90bb8063) |
| `imx219` | `chip_id=0x0219`, `cam_i2c_powered=1`, pads already in I2C3 function |
| `csidiag` | status=1, 1640x1232 T_R16, before the Lua runs below and again after all of them |
| `lua-admin /mnt/files/camera_metrics.lua 20 imx219-0 reopen zeros` | 57/57 captures on each boot; 20/20 back-to-back, 5/5 after a close and re-open; SOF to EOF 23.279 ms, std 18-45 ns |
| Gain/exposure (same script) | Green mean 366 / 658 / 914 at A=192 with D 0x100 / 0x200 / 0x400; 460 / 790 / 940 at A=232 D=0x200 with E 400 / 800 / 1600. The first frame after a setter still has the previous setting |
| `demo_imx219_mnist.lua` | open 327 ms cold (first camera use after boot), 47 ms warm; capture 65 ms; preprocess 47 ms; inference 2 ms |
| `camera_sweep.lua` | 6/6 trials; gain restored to A=232 D=0x200 |
| `camera_flatfield.lua` | The default gain clips this scene (vignette 5.1%, clipped); a reference taken at A=192 D=0x100 gives 44.0% / 44.4%; `sweep 4` runs all four modes |

Samples in the odd (Gb/B) rows of a right-edge band, columns 1616-1639,
read zero in every frame, dark or lit; the cause is not established
(#1298).

### GA10B cold bring-up

After a UEFI-direct boot nothing has touched the GPU: no PRI ring, no
ACR, no ctxsw firmware, no channels. `main.c` therefore runs
`ga10b_cold_run()` (`kernel/gpu/nvidia/ga10b_cold.c`) on every boot. The
steps follow nvgpu's `nvgpu_finalize_poweron` (L4T R36.4.x)
and were checked against an MMIO trace of nvgpu's own first power-on on
jetson-nano-2 (instrumented `nvgpu_writel/readl`; trace and patch in
`~/slmos-ref/derivatives/nvgpu-traces/`). `nvgpu cold [step]` runs or
resumes them from the shell.

| Step | What it does |
|---|---|
| power | BPMP: GPU partition on, gpusysclk, gpcclk of each non-floorswept GPC (GPC1 is swept on Orin Nano) |
| pri | PRI ring enumerate/start, PBUS error enables |
| engines | FIFO/runlist/PBDMA setup, GR reset cycle (`reset_gpcs`), PERFMON reset |
| fb | NISO sysmem flush page, MMU debug pages |
| gr_hw | Netlist (NETC) non-context register loads |
| acr | ctxsw ucode surface + non-WPR LS blob (PMU, GPCCS, FECS) + `flcn2_acr_desc`; ACR-GSP on the GSP RISC-V copies them into the WPR carveout (MB2 programs it on every boot path) |
| pmu | LS PMU RTOS in its own VM: boot args via MAILBOX0/1, RISC-V start, INIT message (FBQ queues in the super surface) |
| falcons | PMU RPCs ACR `INIT_WPR_REGION` + `BOOTSTRAP_GR_FALCONS`, SM ids, FECS/GPCCS start, context image size |
| gr_init | Atomics, GPC MMU copies, constant GR programming (table generated from the trace by `scripts/tools/gen-ga10b-reg-table.py`), copy-engine enables |
| golden | Global context buffers, golden context image (FECS `GOLDEN_IMAGE_SAVE`) |
| channel | VM, TSG, subcontext, instance block/RAMFC, USERD, GPFIFO, runlist, CHRAM; installed as the active handoff |
| mnist | MNIST v7 pipeline: shaders from the embedded operator library, weights from the embedded `mnist.onnx`, cbufs, outputs, QMD pool |
| policies | Scheduler MLP (kind 1) and eviction Q-net (kind 2) v7 pipelines built and stored next to MNIST's; operator library attached to the channel's VM (#1092) |

After the last step the kernel turns the GPU's clock gating on
([`gpu.md`](gpu.md#clock-gating), #1543).

The firmware is the L4T set embedded at build time
(`GA10B_FIRMWARE_DIR`, auto-detected at `~/jetson-ga10b-firmware`); the
MNIST shaders are the `scripts/cuda/operator_library/*_shader.sass`
build artifacts. Without them the bring-up stops at the step that needs
them and MNIST stays on the CPU. Smoke checks after boot:
`nvgpu submit` (host semaphore through PBDMA) and `nvgpu submit-compute`
(AMPERE_COMPUTE_B semaphore through GR).

### Scheduler and eviction GPU consumers (#1092)

`ga10b_cold_pipelines.c` builds the scheduler MLP and eviction Q-net
pipelines on the cold channel (before ADR 0018 the kexec path built them
with Linux helpers):
- the same shaders (GEMM, add-bias-ReLU, sigmoid from the operator
  library) and the same op shapes;
- eviction batch 64; add-bias-ReLU with 32-thread CTAs (#1036/#1040);
- the scheduler's own `ai_mlp_*` weights, transposed at build time; the
  scheduler pipeline needs AI_SCHED=ON, the Jetson default (the
  Makefile sets it for `PLATFORM=JETSON_ORIN_NANO`; an `AI_SCHED=OFF`
  build skips the sched pipeline and `nvgpu cold check` reports it);
- the eviction weights from `runtime/src/mm/eviction/generated/mlp_policy_f32.rs`,
  extracted by `cmake/gen_eviction_mlp_weights.cmake`.

Each kind gets a v7 handoff (fresh QMD per launch, own QMD pool), and
`step_policies` stores them per kind next to MNIST's. The first dispatch
of a kind, from `ensure_bringup` in `slm_ffi.c`, installs that kind's
handoff and carries the channel's live GPFIFO cursor over
(`ga10b_cp_switch_handoff`). So MNIST, `gpu use sched` and
`gpu use eviction` share the one channel and switch freely; each switch
costs one warmup dispatch. A kind whose shaders or weights are missing
from the build is skipped with a warning and stays on the CPU.

`nvgpu cold check` runs both pipelines on fixed synthetic inputs (the
ones the former Linux helpers used) and compares them with a CPU
reference: argmax 8 and every
logit within 1e-3 for the scheduler, row-0 score 0.673633 within 1e-4
for eviction. The scheduler reference assumes the default
`AI_WEIGHTS=synthetic`.

These dispatches do not raise the clocks ([clock governor](#clock-governor-39)),
so scheduler and eviction GPU latencies are measured after `clocks fixed`.

| Command | Expected |
|---|---|
| `nvgpu cold` | `cold: rc=0 done=policies` |
| `nvgpu cold cg` | `clock gating: on, read-back ...`; the registers that differ, if any, are listed |
| `nvgpu cold check` | `check sched: PASS - argmax 8 ...`, `check eviction: PASS - row 0 score bits 0x3f2c733x ...` |
| `gpu use inference on`, `gpu use sched on`, `sched policy ai_mlp`, `bench sched-policy`, `sched stats` | `ok` > 0 under `GPU dispatch (ai_mlp)` |
| `gpu use eviction on`, `eviction policy mlp`, `eviction stats` after eviction traffic | `ok` > 0, `scores rejected 0` |

### Operator library on the cold channel (#1092)

The operator library (SLM per-op kernels: `slm_runtime_dispatch_*_simt`,
`slm_runtime_stage_weight`, the `nvgpu oplib ...` verbs) runs on the cold
channel. Before ADR 0018 it ran on a Linux helper's channel after kexec,
through a page-table writer for that inherited channel; both are gone.

`oplib_cold_attach()` (`kernel/gpu/oplib_cold.c`) attaches the operator
library to the cold channel. It is called by the cold bring-up once
the channel's handoff is installed, and it:

1. selects the channel's `ga10b_vm` as the operator library's address
   space (`struct oplib_gpu_as`, `kernel/include/oplib_gpu_as.h`);
2. adds a QMD pool (1024 x 256 B) to the active handoff if it has none
   (channel-only handoff, MNIST step failed) and re-installs it;
3. stages the SASS/scratch pool and the cbuf page into the VM. SASS
   fills as many 64 KB slots as it needs from offset 0, and the three
   scratch slots follow it (`oplib_pool_self_bytes`). With every SLM op
   packed the SASS is ~88 KB, so the pool is 320 KB;
4. can add a weights pool from SLM-OS memory, in 64 MB physically
   contiguous chunks behind one GPU VA range. The boot passes no size;
   run `nvgpu oplib wpool <MB>` (1536 for Qwen2.5-1.5B Q4_K_M) before
   `slm load`. Every chunk is CPU-reachable, so
   `slm_runtime_stage_weight` copies with memcpy + cache clean, then evicts the GPU L2: no
   bounce slot, no copy engine;
5. invalidates the VM's TLB once, then runs `oplib_probe_run()` (the
   tier flip).

While the attached channel's handoff is the active one
(`oplib_cold_active()`), `oplib_pool_stage_to_gpu`,
`oplib_weights_pool_*` and `slm_oplib_prepare_dispatch` use the cold
address space. Checks after boot:

| Command | Expected |
|---|---|
| `nvgpu oplib cold` | `attached: channel 1 ... active=yes`, pool and cbuf GPU VAs whose `GPU walk ->` equals their phys, QMD pool, `weights pool: none` until `nvgpu oplib wpool` |
| `nvgpu oplib status` | `GPU staging: pool gpu_va=0x...` |
| `nvgpu oplib probe 0 2 2` | RMSNORM SIMT FP16 kernel VA (needs `rmsnorm_f16_shader.sass` in the build) |
| `nvgpu oplib smoke 0` (also 2, 3, 5, 6, 12) | `PASS (N output bytes verified zero)` |
| `nvgpu oplib dispatch-rmsnorm 4 16` | output matches the CPU reference |

Without the SLM-op SASS (`rmsnorm_f16_shader.sass` etc., extracted on a
Jetson, gitignored) the library only holds the MNIST kernels: lookups
for the SLM ops miss and every op stays on the CPU.

---

## Host-side checks

| Check | What it covers |
|---|---|
| `make test` | `kernel/tests/test_boot_entropy.c` (#1308): `efi_rng_fetch()` against a fake firmware (EFI_RNG_PROTOCOL present, absent, NULL interface, GetRNG error, GetRNG overrunning its buffer) and the record hand-off; also built natively by `make test-boot-entropy-host`. `kernel/tests/test_efi_reloc.c`: relocation decisions on synthetic memory maps, boot-source default. `kernel/tests/test_boot_models.c`: the model loader against a fake firmware (every failure path), range picking, kernel checks, reservation, `/boot/models`, zero-copy load |
| `make test-qemu-uefi` | Boots the QEMU_VIRT `slmos.bin` under QEMU's AArch64 UEFI (AAVMF) three times and asserts each boot's lines: in place (`prerelocated flag: 1`, not applicable); with ImageBase forced to a non-RAM address so the stub must relocate (`prerelocated flag: 2`, stub copy with caches on); and the same with the test-only veto (`PRERELOC_VETO=1`), so boot.S takes the caches-off fallback (`prerelocated flag: 1`, `boot.S fallback (test veto)`). The in-place boot has no RNG device, so the firmware has no EFI_RNG_PROTOCOL (`efi_rng=absent`); both relocated boots add virtio-rng-pci (`QEMU_RNG=on`), so the stub's seed must reach `rng_init` through both copy paths (`efi_rng=32B`, #1308). Then `scripts/test-qemu-uefi-models.sh` boots with a small GGUF on the virtual disk and with no file, a read error (QEMU blkdebug), a file too big and no memory. Needs `qemu-efi-aarch64` and `mtools` |
| `make test-jetson-uefi-layout` | Structural checks on the Jetson ELF: early VBAR table, MMU-off arms, VA cleaning (no set/way), ImageBase == link address, HCR_EL2 read-modify-write, inherited PAN cleared after the E2H flip (#1079), nothing with file contents past `__data_end` (#1224) |
| `make check-cam-i2c-cold-order` | The cam_i2c cold sequence reaches BPMP and the controller only through its ops table, and `main.c` / `imx219.c` call the right entry points (#1235) |
| `make check-pcie-c8-cold-order` | The PCIe C8 cold bring-up order (#25): `vpcie3v3` (PAA.05) enabled and REFCLK un-overridden before PERST# release, the block powered before the first C8 MMIO access and the power predicate tested first, and the boot hook called once after `bpmp_init`, deciding UEFI-direct only; the self-test (`scripts/tests/test-check-pcie-c8-cold-order.sh`) shows each rule failing when its order is reversed |
| `make check-c8-guard` | C8 MMIO is reached only through the C8 power guard (`pcie_c8_guard.h`), whose refusals return distinct codes (#25) |
| `make check-nic25-wiring` | Two #25 call sites no QEMU test reaches: `efi_stub_entry` re-checks the caches-on prerelocation with `efi_prereloc_final()` after ExitBootServices, before the decision is published and the copy runs; lwIP's `tcp_in.c` drops a PAWS-failing segment with an ACK (`tcp_paws_drop`) |
| `make check-imx219-session` | Every IMX219 register write goes through `imx219_session_write_table`, and every public `imx219_*` function is a thin locking wrapper except the three bus-level ones (`imx219_cam_bus_rc_from_init`, `_is_wedged`, `_note_boot_bring_up`); within `imx219.c`, the cam_i2c bring-up is reached only from `imx219_cam_bus_check` and `imx219_power_on_hw` (#1235) |

`scripts/qemu-uefi-boot.sh` is the script behind `test-qemu-uefi`; it
accepts `FORCE_IMAGE_BASE=`, `QEMU_ACPI=` and `QEMU_RNG=on` for manual runs, and the
variables its header lists for models and shell input.

---

## Findings

These are the causes found while making the UEFI-direct path work, recorded so the
next change to it does not rediscover them. They supersede the
conclusions of `docs/archive/investigations/jetson-uefi-direct-result.md`
where the two disagree.

1. **The RAS "ADDR" field moves PA bit 31 to bit 63.** TF-A's
   `RAS Uncorrectable Error in IOB ... ADDR = 0x8000000000157000` was a
   reference to PA `0x80157000`, and `0x8000000000000080` to PA
   `0x80000080`. The archived write-up read the first as a non-DRAM
   address.
2. **The archived "Device-nGnRnE writes to DRAM are rejected" blocker was
   not the cause.** The kernel writes DRAM with the MMU off on both the
   kexec and the UEFI path. The failure came from
   `efi_disable_mmu()`: it cleaned the caches **by set/way**, turned the
   MMU off, and then kept running C code that loaded its saved frame
   from the stack. Set/way maintenance only operates on the executing
   PE's caches and is not a way to reach the Point of Coherency (Arm ARM
   D7.5.9), so the frame read back from DRAM with the caches off can be
   stale. Bisecting with spin loops placed the fault in exactly that
   window: after the MMU-off, before the next UART write in `boot.S`.
   Cleaning by VA and moving the MMU-off into stack-free assembly removed
   the fault (10/10 boots); the stale-frame mechanism is the explanation
   consistent with that, not separately confirmed.
3. **Unpowered peripherals stop the board instead of reading
   `0xFFFFFFFF`.** The first XUSB aperture read after a UEFI-direct boot
   produced an SError that BL31 escalated to "Unhandled Exception in
   EL3". `xhci_init` now powers XUSB up (#1084) before the first
   aperture access. Unbacked registers inside a powered block do the
   same: `peek 0x03520000 256` stopped the board at padctl offset
   `0x38`, so read padctl one known register at a time.
4. **BPMP state queries do not show what Linux left on.** `MRQ_PG`
   `GET_STATE` for XUSBC and `MRQ_CLK` `IS_ENABLED` for `xusb_core_host`
   both read "off" from SLM-OS after kexec (the boot path used until
   ADR 0018), while the controller was running and enumerating the USB
   network adapter. They report this requester's own requests, so they
   cannot replace a driver's own power-state check.
5. **PSCI-booted cores request an out-of-table frequency.** UEFI leaves
   CPU 0 at NDIV 135 (1728 MHz) while cores started with `CPU_ON`
   request NDIV 157 (2009 MHz). The cpufreq sync now moves every core
   to CPU 0's NDIV in either direction.
6. **UEFI 36.4.7 runs at EL2 with `HCR_EL2 = 0x88000000`** (TGE and RW,
   E2H clear), confirming the archived §5b correction.
7. **UEFI leaves the DTB above the RAM identity map.** The blob sits in
   BootServicesData at `0x2679DF000`, above the `0x240000000` limit of
   the kernel's RAM mapping. `dtb_parse` runs before the MMU is on and
   reads it fine; the first FDT walk afterwards (the xHCI handoff
   loaders searching for `/slmos-handoff`) ended in a RAS
   "Address Range Error" (`ADDR = 0x80000000401ffd40`) and a powered-off
   core. `vmm_map_firmware_dtb()` now maps the blob read-only at 4 KB
   granularity when no RAM mapping covers it (#1084).
8. **The PORTSC reset ack disabled the port.** After `PRC`, the ack was
   built as `(portsc & ~RW1CS) | PRC`, which still carries `PED`. PED is
   write-1-to-disable, so the write disabled the port the reset had just
   enabled: the hub went from `0x00200e03` (enabled, high speed) to
   `0x000006e1` (PED=0, Polling) on every attempt. All PORTSC
   read-modify-writes now start from a Linux-style neutral value
   (`xhci_portsc_neutral`). The kexec path ran the same code, which is
   the likely source of its "PED=0 / PLS=7 after reset" retries.
9. **A cold port has no speed until it is reset.** A connected USB2
   port reports CCS=1, PED=0, speed 0 and PLS=Polling, so the kexec
   port scan, which keys on a decoded speed, found no device.

10. **FECS/GPCCS need the LS PMU.** Bootstrapped by ACR alone (nvgpu's
    `support_ls_pmu = false` mode) the L4T ctxsw ucode runs and then
    halts with ctxsw mailbox 6 = `0x98`. Linux nvgpu with
    `support_ls_pmu` forced off fails the same way ("falcon ucode init
    timeout"), so this is the firmware's requirement, not a porting
    error: the LS PMU RTOS must load them.
11. **The PMU reports its sw-managed DMEM area at offset 0.** nvgpu's
    bitmap allocator moves a zero base up one block; without that the
    first command buffer lands at offset 0, which the allocator reports
    as failure, and every PMU command fails.
12. **The GSP-RM path was wrong for GA10B** (#579). `gsp_init()` drives
    the discrete-Ampere GSP-RM stack and only printed "firmware missing"
    on Jetson; it is no longer called there.
13. **Every v7 dispatch spent ~146 ms writing to the UART** (#1092). The
    #844 FECS recovery and an op-by-op dump printed about 1.6 KB per
    dispatch, at 115200 baud, with IRQs masked under the dispatch lock.
    Timed with the CPU counter, MNIST spent 146 ms before the doorbell
    and 0.36 ms waiting for the GPU. The lines now print only under
    `gpu debug on`. MNIST went from 146 ms to 0.41 ms per run; on the
    kexec path (removed in ADR 0018) the same change took it from 154 ms
    to 0.30 ms. The kexec sched and eviction helpers published v6
    handoffs, which took another path, so their 0.23–0.25 ms numbers never
    included this cost.
14. **oplib dispatches read their own sentinel.** `slm_oplib_dispatch`
    waited for the trailing semaphore and then read the output from
    the scratch slots, without the post-launch L2 evict that
    `ga10b_bringup_read_pipeline_output` does for the pipelines (#715).
    On the cold channel, every `nvgpu oplib smoke` read back its 0xCAFE
    sentinel. It passed on kexec only because those slots sat in the
    helper's own buffer. The evict now runs after every oplib dispatch.
15. **The full operator library does not fit one 64 KB slot.** The
    pool layout put SASS in slot 0 and scratch in slots 1-3. With all 14
    kernels packed (88 KB), staging failed, and every SLM op silently
    stayed on the CPU. Self-allocated pools now size the SASS area to
    the library and move the scratch slots behind it. (The helper-staged
    kexec pool, removed in ADR 0018, was used only when the SASS fit
    slot 0.)
16. **"The board goes silent under load" was a CPU 0 deadlock, not
    heat** (#1093). During `bench eviction-e2e`, ping, telnet and the
    serial shell all stopped together. `thermal log` (BPMP
    temperatures plus per-CPU tick counters) showed temperatures under
    72 °C and CPUs 1-5 still running. CPU 0's tick count was frozen
    with `net_pump` current, i.e. it was spinning with IRQs masked.
    Breadcrumbs placed it in the 1 Hz telemetry publish, which reads
    model-memory and eviction-policy stats inside the lwIP core lock.
    The telnet shell running the bench (pinned to CPU 0 like
    `net_pump`) had been preempted holding those Rust spinlocks, so
    neither could ever run again. The model-memory lock now masks IRQs
    while held, and the stats read try-locks the eviction registry
    (see runtime/CLAUDE.md §"Locks reached from IRQs-off context").
    The same code ran after kexec; nothing about it was UEFI-specific.
    At the time SLM-OS did not drive the fan on either boot path (fixed
    by #1105, item 17). Load testing still stayed far from any trip
    point (70 °C hot-surface, 99 °C slowdown).
17. **SLM-OS drives the fan itself** (#1105). After a UEFI-direct boot
    the fan PWM (PWM3, `0x032a0000`) has no clock (and after the kexec
    boots used until ADR 0018, Linux had disabled it, CSR 0, on its way
    out). Nothing cooled the board. `tegra_fan_init()` (`kernel/drivers/tegra_fan.c`, right
    after BPMP comes up) clocks PWM3 and the tachometer (`0x039c0000`)
    through BPMP, deasserts their resets and sets a level. A task pinned
    to the last CPU then follows nvfancontrol's default "quiet" curve
    every 2 s on the hottest of cpu/gpu/soc0-2. The curve is off at or
    below 35 °C, linear up to 187 at 74 °C, and 255 from 95 °C. The
    level moves 10 per step and is kicked to 64 from a stop. Two failed
    temperature reads in a row (or none at boot) drive the fan at 255,
    with BPMP then retried every 16 s. 95 °C or a lost temperature
    also overrides a manual level, which stays at 255 until `auto` (or
    a new level once the temperature is back). BPMP gives PWM3 9.6 MHz
    after UEFI (Linux's 11.03 MHz was seen after kexec); both need PFM 0.
    `thermal fan` shows the mode, level, rpm and CSR. `thermal fan <n>`
    holds a level and `thermal fan auto` returns to the curve. On
    nano-2, level 70 gives about 1400 rpm and 255 gives 5500 rpm. With
    the fan held off, an idle board rose from 53.4 to 56.3 °C in
    2.5 min; on auto it fell to 48.3 °C. A stopped fan sends no tach
    pulses, and the tachometer keeps its last period without setting
    its overflow bit, so the shell labels the reading at level 0 as
    stale.
18. **EMC has to be asked for as a bandwidth-manager floor, not set with
    MRQ_CLK** (#1161). BPMP's bandwidth manager owns the memory clock. A
    rate set with MRQ_CLK `CMD_CLK_SET_RATE` takes effect, but the next
    recompute puts it back to what the clients' floors and bandwidths
    call for, 204 MHz when none has asked. On jetson-nano-2 after a
    UEFI-direct boot, the first MRQ_CLK request (right after `bpmp_init`)
    read 3199 MHz and then 204 MHz 250 ms later, with no other request
    from SLM-OS in between. Any `MRQ_BWMGR_INT` request triggers the same
    recompute, even a zero floor from another client. The old workaround
    (an MRQ_CLK request after `xhci_init`) only worked because nothing
    recomputed afterwards on most boots; the baseline run on main saw
    204 MHz again when the GPU program opened. A floor
    (`CMD_BWMGR_INT_CALC_AND_SET`, client CPU cluster 0, in kHz) is part
    of the computation: it read 3199 MHz through the whole boot (63
    checks, no drop) and through another client's recompute. An MRQ_CLK
    request can still pull the rate below a floor until the next
    recompute, so `make check-emc-rate-path` (part of `make test`) rejects
    any `bpmp_clk_set_rate` on the EMC clock, and any request for a floor
    outside `emc_hold.c` and the [clock governor](#clock-governor-39). A
    floor is a minimum: lowering it does not lower the EMC at once, because
    BPMP keeps it higher for some seconds after memory traffic (#39). The
    bisection used a post-request hook in `bpmp.c` that reads EMC back after every BPMP
    request at boot (`kernel/drivers/emc_hold.c`; build with
    `EMC_HOLD_BISECT` set to 1 in that file to log every request).
19. **Only what ends by `__data_end` survives the hand-off** (#1224).
    Step 9 copies `_kernel_file_size` (`__data_end - _start`) bytes, the
    PE `.data` raw data ends at the same place, and `primary_cpu` clears
    only `.bss`. The linker scripts had no rule for `.got`, so `ld` placed
    it as an orphan right after `__data_end`. The kexec path loaded it
    (it is in the ELF's RW segment), but after a UEFI-direct boot it held
    whatever was in RAM there. GCC reaches weak symbols through the GOT,
    so `camera_open("mock")` computed the frame size from two garbage
    pointers and the test kernel faulted in `camera_preprocess_mnist`;
    `cmd_reboot`'s weak `hailo_control_signal_driver_shutdown` and
    `cmd_hailo`'s `hailo_fw_*` read the same table. `.got`/`.got.plt` now
    sit inside `.data` in `kernel-jetson.ld` and `kernel.ld`, and
    `make test-jetson-uefi-layout` fails if any section with file
    contents lies past `__data_end` (`LAYOUT_ELF=<elf>` runs the checks
    on an existing image).

---

## Troubleshooting

Bring-up failures after a successful UEFI-direct entry. Deploy and boot-path
problems (wrong image booted, `reloc: ABORT`, `unsupported entry`, a board
stuck in SLM-OS, SD Linux not coming up) are in
[`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md#troubleshooting).

| Symptom | Likely cause |
|---|---|
| Console stops after `C calling ExitBootServices` | Post-EBS fault before `primary_cpu`; the early VBAR_EL2 handler prints `!FAULT` with ESR/ELR/FAR over UARTC if it is a synchronous exception |
| `Unhandled Exception in EL3` later in boot | A driver touched an unpowered block (or an unbacked register); power it through its cold bring-up first |
| `xusb-cold: step N/5` is the last console line | The step stopped the board: 1-2 are BPMP calls, 3 pads/fuse MMIO, 4 FPCI, 5 the CNR wait |
| `xusb-cold: controller not ready, USBSTS=...` | CNR never cleared: the falcon did not start from IFR firmware |
| `cam_i2c cold: ... controller left unpowered` at boot, or `imx219: cam_i2c not powered` | BPMP refused a step of the cam_i2c cold run (the line names it); `camstate` shows the I2C3 clock as BPMP sees it. No controller register was touched |
| `imx219: cam_i2c controller wedged after init` | `tegra_i2c_init` timed out on a clocked controller (-7). Sticky until `slm.camera.imx219_session_reset()` from `lua-admin` |
| `imx219: cam_i2c controller wedged at boot` | The boot-time cold run reached the controller but `tegra_i2c_init` timed out. `imx219` and captures return -7 at once, without retrying, until `slm.camera.imx219_session_reset()` from `lua-admin`, which reruns the cold sequence on next use |
| `rj45: ... not started; no C8 access made (rc=-2N)` at boot | The RJ45 (RTL8168 on PCIe C8) boot step refused: -22 BPMP unavailable, -20 C8 not powered (its bring-up did not complete). `rtldiag` and `pcietrain` refuse the same way and return the code; no C8 register was touched (`kernel/drivers/pcie/pcie_c8_guard.h`, #25). -21 (not a UEFI boot) is reachable only on QEMU DIRECT: a non-UEFI Jetson boot halts at the refusal first |
| `cdc_ecm: no USB device` after a UEFI boot | No connected USB2 root port at enumeration; check the `xhci: cold boot — device on USB2 PORTSC[...]` line |
| `rtl` prints a refusal with -39 | The C8 endpoint is not usable: link down, or not enumerated since the last power-up or retrain (`c8 status` shows which). No register was read |
| `GA10B cold bring-up stopped at step N` at boot | The log names the step; `nvgpu cold` resumes from it. `acr`/`pmu`/`falcons` failures print the falcon mailboxes and the PMU's RISC-V debug-buffer lines (`pmu-fw:`) |
| `nvgpu cold check` FAIL, or `sched stats` / `eviction stats` show only fallbacks | `nvgpu cold` must reach `done=policies`; the boot log names a skipped kind (`sched-mlp-gpu:` / `eviction-qnet-gpu:` warnings: shader missing from the operator library, or AI_SCHED=OFF). `gpu debug on` traces each dispatch (slow: it prints under the dispatch lock) |
| Network, telnet and the serial shell all stop, but the board is powered | CPU 0 is wedged with IRQs masked. `thermal log 2000` (start it first) keeps printing from another CPU: a frozen CPU 0 tick count names the stuck task. Look for a lock taken from an IRQs-off path while a preemptible task holds it (#1093) |

---

*Created: 8 December 2026 (split from `docs/deploy/jetson-uefi-direct.md`, docs refresh D2 batch 5)*
*Last updated: 25 December 2026: RJ45 on jetson-nano-1, no USB network adapters; 8 December 2026: terms, the cold bring-up table and boot order, BPMP, the two boards, porting notes, RCE clock state from a live check, camera links moved to `jetson-camera.md` (docs refresh D2 batch 8)*
