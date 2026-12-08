# Jetson UEFI-direct bring-up reference

How SLM-OS takes over a Jetson Orin Nano from UEFI and brings each block up
from cold: the EFI hand-off, what works after a UEFI-direct boot, the per-block
cold bring-ups (RJ45 on PCIe C8, XUSB, the IMX219 camera, GA10B and the GPU
consumers on its channel), the findings that shaped them, and the bring-up
failure messages. Audience: developers changing the boot path or a driver.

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
  boot keeps the jitter-only entropy (and the `RNG firmware seed absent`
  WARN) it had before.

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

## What works after a UEFI-direct boot

| Area | State |
|---|---|
| Console | UARTC output; input through the TCU HSP mailbox |
| CPUs | 6 online at EL2h through PSCI `CPU_ON`, NDIVs equalised to CPU 0's (1728 MHz) |
| Preemption | Hardware timer ticks on every CPU (patched BL31) |
| Memory | The PMM regions skip the OP-TEE carveout (~6.7 GB usable); UEFI's only firmware-owned RAM below `0x240000000` is 128 KB of RuntimeServicesData at `0xFFFE0000`, which the PMM range already stops at |
| BPMP | IVC handshake and MRQ calls work |
| USB / network | Works (#1084). `xhci_init` brings XUSB up from cold (see [XUSB cold bring-up](#xusb-cold-bring-up)); the hub on usb2-1 and the RTL8153 behind it enumerate, CDC-ECM binds; DHCP, ping and the telnet shell work. USB2 only: the SuperSpeed lanes are not used |
| Camera RCE | Works: `rcediag` completes HELLO, PING and `CH_SETUP`. MB2 loads the RCE firmware before UEFI, and `camrtc_init` powers RCE through BPMP |
| Camera I2C / IMX219 | Works (#1235; see [IMX219 camera](#imx219-camera-1235)): `imx219` reads CHIP_ID 0x0219, `csidiag` captures (status=1), and Lua capture, `camera_sweep.lua`, `camera_flatfield.lua` and `demo_imx219_mnist.lua` run |
| GPU | Works (#1088). Brought up from cold during boot (see [GA10B cold bring-up](#ga10b-cold-bring-up)); the MNIST GPU pipeline (`slm.gpu_run_mnist`, `slm.model_infer_file` with `gpu use inference on`) runs on an SLM-OS-created channel. The sched and eviction GPU consumers and the operator library run on the same channel (#1092, PR #1095; see [Scheduler and eviction GPU consumers](#scheduler-and-eviction-gpu-consumers-1092)) |
| PCIe | The generic PCIe layer has no Jetson backend (`pcie: no backend available`). PCIe C8, the only root complex SLM-OS uses on Jetson, is brought up by its own cold run (#25) |
| Onboard RJ45 | Works (#25; see [Onboard RJ45](#onboard-rj45-rtl8168-on-pcie-c8-25)): C8 cold bring-up, RTL8168 as `eth0` beside `usb0`, DHCP, telnet, iperf3 TCP/UDP at or above stock Linux, 1 GiB to-DUT about 0.2 % behind its best case |
| Models from disk | Works ([ADR 0002](adr/0002-uefi-model-delivery.md), [Models on the ESP](deploy/jetson-uefi-direct.md#models-on-the-esp)): a 1.04 GiB GGUF reads in 780 ms from NVMe, 68 s from SD; 20/20 cold boots verified it and `slm load` took 346 ms (c69438a2, 2026-11-07; that run's 55.6 s from power-on to `slmos>` predates the caches-on stub copy of 2026-12-01, 90bb8063, which removed about 21 s) |
| Memory clock | UEFI leaves EMC at 204 MHz. Right after `bpmp_init`, `main.c` asks BPMP's bandwidth manager for a 3199 MHz floor (finding 18); the rate is checked after every boot step and every 2 s after boot. `clocks` shows the rates and the check counters, `clocks emc <MHz>` requests another floor |

CPU inference on Qwen2.5-1.5B Q4_K_M from `/boot/models` (c69438a2, 2026-11-07;
current figures for every path are in [`results.md`](results.md)), measured after a cold boot with EMC at 3199 MHz: the 64-token prompt
`bench/475/prompts/p1.txt`, greedy, `--gpu cpu`, 256 tokens gives TTFT 155.8 s
and 0.400 tok/s. The forward path is single-threaded, so `--threads 4` has no
effect yet. EMC at 204 MHz gives 165.6 s and 0.384 tok/s, so memory clock is
not what limits the CPU path. `slm load` does feel it: 590 ms at 204 MHz.

### Onboard RJ45 (RTL8168 on PCIe C8, #25)

Works after a UEFI-direct boot. The Super Developer Kit's RJ45 is a
Realtek RTL8168H (`10EC:8168`, rev `0x15`) behind Tegra234 PCIe root
complex C8 (`pcie@140a0000`), Gen1 x1, not the Tegra EQOS MAC. UEFI
drives the NIC itself (the PXE and HTTP boot entries on jetson-nano-2
use it), and edk2's `OnExitBootServices` handler then tears C8 down:
link to L2, REFCLK cut through `APPL_PINMUX` (CLK_OUTPUT_IN_OVERRIDE_EN
set), core and APB resets asserted, core clock gated, controller
disabled through BPMP, power domain off. SLM-OS brings C8 up from cold
during boot (`tegra_pcie_c8_boot_hook()`, right after `bpmp_init`,
UEFI-direct only), as it does for XUSB and GA10B; the RTL8168 driver
then registers as `eth0`, beside the USB CDC-ECM `usb0`. Order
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
[`networking.md`](networking.md) ("Onboard RJ45"); the bring-up and
the root cause of the old stall in
[`jetson-pcie-investigation.md`](jetson-pcie-investigation.md).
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
power domains) off, even under idle Linux, and SLM-OS powers them
itself. The RCE clocks read on after a UEFI-direct boot
because `camrtc_init` turns them on.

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
(`docs/jetson-camera-imx219-driver-notes.md`, "Session state and
locking"). The hardware evidence below covers both cases: the first Lua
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

| Command | Expected |
|---|---|
| `nvgpu cold` | `cold: rc=0 done=policies` |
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
   `slm_runtime_stage_weight` copies with memcpy + cache clean: no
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
    any `bpmp_clk_set_rate` on the EMC clock. The bisection used a
    post-request hook in `bpmp.c` that reads EMC back after every BPMP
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
