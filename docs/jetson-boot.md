# Jetson Orin Nano Boot Process

Boot documentation for SLM-OS on NVIDIA Jetson Orin Nano.

**Status:** Working — SLM-OS boots UEFI-direct (the board's UEFI firmware
launches `slmos.bin` as an EFI application) and runs at EL2 with VHE.
UEFI-direct is the only supported Jetson entry (ADR 0018,
`docs/adr/0018-jetson-uefi-direct-only.md`, #1252). Every peripheral
SLM-OS uses (USB and RJ45 networking, GPU compute, camera, EMC floor) is
brought up from cold by SLM-OS itself. Deploying to a board:
[`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md); the EFI
hand-off and the per-block bring-ups: [`jetson-bringup.md`](jetson-bringup.md).

---

## Boot Architecture Overview

The Jetson Orin Nano uses a multi-stage boot process. Unlike older Jetson models that used U-Boot, the Orin series uses **UEFI** as the CPU bootloader.

```
┌─────────────────────────────────────────────────────────────────────┐
│                     Jetson Orin Nano Boot Flow                      │
├─────────────────────────────────────────────────────────────────────┤
│                                                                     │
│   ┌─────────┐    ┌─────────┐    ┌─────────┐    ┌─────────┐          │
│   │ BootROM │───►│   MB1   │───►│   MB2   │───►│  UEFI   │          │
│   │  (BR)   │    │ (BPMP)  │    │(CCPLEX) │    │         │          │
│   └─────────┘    └─────────┘    └─────────┘    └────┬────┘          │
│        │              │              │              │               │
│        │              │              │              ▼               │
│   QSPI Flash     Init SDRAM      Flash ops    ┌───────────┐         │
│   (on module)    Init clocks     Cold boot    │  SLM-OS   │         │
│                  Security        RCE, XUSB fw │ EFI stub  │         │
│                                               └───────────┘         │
│                                                                     │
└─────────────────────────────────────────────────────────────────────┘
```

### Boot Stages

| Stage | Processor | Storage | Function |
|-------|-----------|---------|----------|
| **BootROM** | BPMP | Hard-wired | Load MB1 from QSPI, hardware init |
| **MB1** | BPMP | QSPI | SDRAM init, security config, load MB2 |
| **MB2** | CCPLEX (CPU) | QSPI | Flashing support, cold-boot setup, RCE and XUSB firmware |
| **UEFI** | CCPLEX | QSPI | Runs the boot entry: SLM-OS from the NVMe ESP, or L4TLauncher for SD Linux |
| **SLM-OS EFI stub** | CCPLEX | NVMe ESP | `efi_stub_entry`: DTB and RNG seed, model files, ExitBootServices, relocation to the link address |

**Important:** The bootloader stages (BootROM → MB1 → MB2 → UEFI) are stored in **QSPI flash** on the Jetson module itself. The SLM-OS image is a file on the NVMe ESP; Linux on the microSD card is the deploy host and the recovery path, not part of the SLM-OS boot chain.

---

## UEFI Boot Configuration

SLM-OS is started by a UEFI boot entry, not by extlinux.conf (which only
L4TLauncher reads, to boot SD Linux).

| Item | Value |
|------|-------|
| Image | `\EFI\SLMOS\SLMOS.efi` on NVMe partition 2 (`SLMOS-ESP`, FAT32, 4 GiB on both lab boards; it also holds the models under `\slmos\models`) |
| Deploy entry | "SLM-OS NVMe", outside BootOrder; `scripts/jetson-uefi-deploy.sh` boots it once with BootNext |
| Menu entry | "SLM-OS Direct" (Boot0009 on jetson-nano-2), same file; first in BootOrder on jetson-nano-2 since 2026-11-30 (#25). jetson-nano-1 has no such entry |
| Session image | `\EFI\SLMOS\SESSION.efi` and entry "SLM-OS Session" (`--session`, #1310): boots a test image once without replacing `SLMOS.efi` |
| Fall-through | "UEFI SD Device" (SD Linux) after the SLM-OS entry, so a missing or unloadable image falls through to Linux |

The firmware passes its own DTB through the EFI configuration table; the
stub finds it there (UEFI leaves it above the RAM identity map, and
`vmm_map_firmware_dtb()` maps it read-only). One-time setup of the ESP and
entries: [`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md), "Provisioning a board from scratch".

---

## Kernel Image Format

`make kernel PLATFORM=JETSON_ORIN_NANO` produces `build/kernel/slmos.bin`,
a PE32+ EFI application whose ImageBase is the link address
(`0x80000000`). Jetson UEFI loads it elsewhere (near `0x25C870000`); the
EFI stub checks the UEFI memory map and copies the image to its link
address after ExitBootServices, or returns `EFI_LOAD_ERROR` to the
firmware when the destination is unsafe (#26, #25). `slmos.elf` is the
same build for debugging and symbol lookup; loading it any other way ends
at the refusal below.

### Unsupported entry

`slmos_boot_source` (`kernel/include/boot_source.h`) is `BOOT_SOURCE_UEFI`
only when the EFI stub ran. On Jetson, `kernel_main` calls
`jetson_refuse_unsupported_entry()` right after `uart_init()`, before
`dtb_parse` and every other init stage; it checks
`boot_entry_supported(slmos_boot_source)`. Any other value, for example a
kexec from Linux, prints the boot banner (so the build sha is on the
console) and then

```
unsupported entry: Jetson boots UEFI-direct only (boot source: direct load); halting
```

(`unknown N` with the raw value instead of `direct load` for a value that
is neither DIRECT nor UEFI), masks DAIF and loops on `wfe`, with no PSCI
call and no reset. Before it only `boot.S` (EL2/VHE setup, SPAN/PAN, BSS
clear, stack), CLREX/SEVL/WFE, the Tegra watchdog disable and
`uart_init()` have run; the watchdog disable keeps a refused boot halted
instead of reset 120 s later. `make check-jetson-entry-order` (part of
`make test`) fails if the check moves out of that window.

---

## Serial Console

### Hardware Connection

SLM-OS writes its console output to **UARTC** (`0x0C280000`) and reads input
from the TCU HSP mailbox (`0x03C10000`), which the SPE firmware fills; the SPE
keeps running after UEFI hands over. The 40-pin header UART (UARTA,
`0x03100000`) is **blocked by the CBB firewall** even at EL2 and is not used.

In the lab, each Jetson's console is a **CP2102 USB-to-UART adapter**
(Silicon Labs) on the lab host, which labctl registers as that board's console
port (read from labctl on 2026-12-08: `jetson-nano-1` on `port-2-3`,
`jetson-nano-2` on `port-2-1`, both CP2102 bridges, 115200 baud). The console
is not a USB cable to the board's USB-C port: that port is a device-mode port,
used for USB Force Recovery (it enumerates as
`0955:7523 NVIDIA Corp. APX` in recovery); only `jetson-nano-1`'s is cabled to
the lab host (owner, 2026-12-25). labctl records the adapter, not the
board-side pins it is wired to; the carrier board specification (linked under
References) has the debug UART pinout. Capture the console only through labctl
(`serial_capture`, `serial_send`). An earlier lab note found that CH340
adapters passed board output but not input on this console, and CP2102s both
ways; both lab Jetsons use CP2102s.

### Serial Settings

- Baud rate: 115200, as the firmware leaves it
- Data bits: 8
- Parity: None
- Stop bits: 1
- Flow control: None

### Console Device Names

| Device | Address | Description |
|--------|---------|-------------|
| `ttyTCU0` | Via HSP | Tegra Combined UART, Linux's name for this console. SLM-OS uses the same physical console but not Linux's TCU path: TX is a direct UARTC write, RX the TCU mailbox (below) |
| `ttyTHS0` | 0x03100000 | UARTA on GPIO header (Pin 8/10) — blocked by CBB at EL2 |

**SLM-OS serial path:**
- **TX:** direct write to the UARTC THR at `0x0C280000`, with a `dsb sy` before each LSR read (`uart_tegra.c`)
- **RX:** the SPE writes console input to the TCU HSP mailbox at `0x03C10000`; SLM-OS polls the mailbox

`uart_init()` does not reprogram UARTC (no divisor or line-control writes): it uses the UART as the firmware left it. RX is polled; no console interrupt is used.

This section is the current description of the console. The original TCU
research log (December 2025 to April 2026) is archived as
[`archive/investigations/jetson-tcu-2025-12.md`](archive/investigations/jetson-tcu-2025-12.md);
`docs/archive/investigations/jetson-el2-bringup.md` has the original
implementation.

### HSP and the TCU mailbox

HSP (Hardware Synchronization Primitives) blocks carry the shared mailboxes,
semaphores and doorbells that SLM-OS uses for two things: console input
(the TCU mailbox below) and the BPMP doorbells
([`jetson-bringup.md`](jetson-bringup.md#bpmp)). The camera RTCPU has its own
HSP ([`jetson-camera.md`](jetson-camera.md)).

| Instance | Base | Used by SLM-OS for |
|---|---|---|
| TOP0_HSP | `0x03C00000` (`HSP_TOP_BASE`, `platform.h`) | shared mailbox 0: console RX; doorbells: BPMP IPC |
| AON_HSP | `0x0C150000` | nothing (Linux's TCU driver sends console output through its shared mailbox 1; SLM-OS writes UARTC directly) |

**Layout of an HSP instance.** A 64 KB common region (the DIMENSIONING
register at `+0x380` gives the number of shared mailboxes in bits 3:0,
shared semaphores in 7:4 and arbitrated semaphores in 11:8), then the
shared mailboxes at 32 KB each, the shared semaphores at 64 KB each, the
arbitrated semaphores at 64 KB each, and then the doorbells, `0x100`
apart. `hsp_init` computes the doorbell base from DIMENSIONING rather than
hard-coding it (`kernel/drivers/bpmp/hsp.c`), and fails with -2 if the read
returns all ones. Shared mailbox n is at `base + 0x10000 + n * 0x8000`.

**Shared mailbox register.** One 32-bit register: bit 31 is the TAG (1 =
full), bits 30:0 the payload. The receiver clears it by writing 0.

**TCU console input.** The SPE firmware, which keeps running after UEFI
hands over, writes console input into TOP0_HSP shared mailbox 0
(`TCU_RX_MBOX`, `0x03C10000`). Each message carries 1-3 characters:

| Bits | Content |
|---|---|
| 31 | TAG (full) |
| 25:24 | byte count, 1-3 |
| 23:16 | third character (count 3) |
| 15:8 | second character (count 2 or 3) |
| 7:0 | first character |

`uart_getc()` (`kernel/drivers/uart_tegra.c`) polls the TAG bit, writes 0
to free the mailbox, then returns the characters one at a time from a 3-byte
buffer (a count of 0 is treated as 1). Between polls it yields for the first
20 ms of each wait and then sleeps just under a tick at a time (#1543,
[`scheduler.md`](scheduler.md#waiting-for-shell-input)), so CPU 0 idles at a
quiet prompt. The first message after a quiet spell can therefore sit in the
mailbox for about a tick (18 ms at worst), during which up to about 200 more
characters can arrive at 115200 baud. The SPE firmware has to hold them; how
many it can hold is not documented. The
same mailbox feeds the non-blocking `uart_try_getc()`. The `uart_getc` comment's
"USB-C physical UART" predates the CP2102 correction above.

**Doorbells.** Doorbell indices in the TRM's table (Orin TRM 8.6, Table
8.61): 0 CCPMU, 1 CCPLEX non-secure, 2 CCPLEX secure, 3 BPMP, 4 AON (SPE),
5 SCE, 6 APE, 7 RCE, 8 DCE, 9 PSC. SLM-OS uses only 1 (CCPLEX, where BPMP
rings SLM-OS) and 3 (BPMP, where SLM-OS rings BPMP); `hsp.h` names a few
other indices differently and none of them is used.

**Device tree.** L4T's device tree describes the TCU as RX on TOP0_HSP
shared mailbox 0 (consumer) and TX on AON_HSP shared mailbox 1 (producer).
SLM-OS reads neither from the DT; the RX address is compiled in.

---

## Memory Map

### Tegra234 Physical Memory Layout

| Region | Start | End | Size | Description |
|--------|-------|-----|------|-------------|
| SYSRAM | 0x40000000 | | | Shared system RAM; the BPMP IVC channels are at `0x40070000` / `0x40071000` (`SYSRAM_BASE`, `platform.h`) |
| Peripherals | 0x02000000 | 0x0FFFFFFF | ~224 MB | MMIO devices |
| DRAM | 0x80000000 | 0x27FFFFFFF | 8 GB | Main memory (8 GB Orin Nano); SLM-OS uses three ranges below `0x240000000` ([porting notes](jetson-bringup.md#porting-to-another-tegra234-board)) |

### Key Peripheral Addresses (verified on hardware at EL2)

| Peripheral | Base Address | EL2 Access | Notes |
|------------|--------------|------------|-------|
| UARTC (TX) | 0x0C280000 | ✅ Works | Serial console output |
| TCU RX Mailbox | 0x03C10000 | ✅ Works | HSP SM0, serial console input |
| UARTA | 0x03100000 | ❌ Blocked | 40-pin header UART, CBB denies |
| GICv3 Distributor | 0x0F400000 | ✅ Works | 992 interrupt lines |
| GICv3 Redistributor | 0x0F440000+ | ✅ Works | 6 CPUs, dual-cluster (gap at 0x0F500000) |
| GPU (PMC) | 0x17000000 | ✅ Works | GA10B identified; powered by `ga10b_cold_run()` |
| Watchdog | 0x02190000 | ✅ Works | Disabled early in boot |
| ARM Timer | System register | ✅ Works | Generic Timer (CNTPCT_EL0), 100 Hz |

The full reachable/blocked map is in [`jetson-cbb-report.md`](jetson-cbb-report.md). Blocks that ExitBootServices leaves unpowered (XUSB, PCIe C8, cam_i2c, the GPU apart from the PMC identification registers `gpu_init()` reads, the fan PWM) raise "Unhandled Exception in EL3" on any MMIO access until their cold bring-up has powered them; each block's guard, refusal codes and ordering check are in [`jetson-bringup.md`](jetson-bringup.md#cold-bring-up-at-a-glance).

---

## GIC Configuration

Jetson Orin Nano uses ARM GICv3 (verified working at EL2):

- **Distributor (GICD):** 0x0F400000 — 992 interrupt lines
- **Redistributor (GICR):** 0x0F440000+ — 6 CPUs, dual-cluster with gap (0xF440000-0xF4A0000, 0xF500000-0xF520000)

QEMU uses GICv2 at 0x08000000/0x08010000. The platform.h `#ifdef` handles the difference.

---

## Differences from QEMU virt

| Feature | QEMU virt | Jetson Orin Nano |
|---------|-----------|------------------|
| UART | PL011 @ 0x09000000 | NS16550 UARTC @ 0x0C280000 for TX; RX through the TCU mailbox |
| UART RX | PL011 RBR | TCU HSP mailbox @ 0x03C10000 |
| GIC | GICv2 @ 0x08000000 | GICv3 @ 0x0F400000 |
| RAM Base | 0x40000000 | 0x80000000 |
| RAM Size | 1 GB (`QEMU_MEMORY` in the Makefile) | 8 GB module; about 6.9 GiB in the three PMM ranges above the kernel image (heap start `0x83260000`); a booted kernel reported 6,125,504 KB free after boot-time allocations (`docs/evidence/nic-25/final/slmos/final_image_45909305/raw/boot_console_slmos.txt`) |
| CPU Count | 4 (configurable) | 6 (Cortex-A78AE), all online through PSCI `CPU_ON` |
| Exception Level | EL1 (drops from EL3) | EL2 with VHE (stays at EL2) |
| Bootloader | Direct load (`-kernel`); `make test-qemu-uefi` also runs the EFI stub | UEFI-direct only (EFI stub); any other entry is refused |
| Timer | Virtual | Physical (system register) |

---

## Boot Checklist

### Prerequisites

- ✅ Jetson provisioned per [`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md) ("The boards as set up", "Provisioning a board from scratch"): JetPack R36.4.7 Linux on the microSD card as the deploy host, NVMe `SLMOS-ESP` and the "SLM-OS NVMe" boot entry
- ✅ Console through labctl (a CP2102 adapter on the lab host; see Serial Console)
- ✅ Root SSH with the lab host's key to SD Linux (address: `primary_ip` in labctl `lab://sbcs`; see [lab-operations.md](lab-operations.md#labctl-holds-the-lab-configuration))
- ✅ labctl for power, serial capture and the `recovery_mode` binding

### Deploy and Boot

The `/deploy-and-test` skill runs the whole cycle; the step-by-step procedure,
the deploy script's options and exit codes, and the way back to SD Linux on
each board are in [`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md)
("A test run, step by step"). In short: build with
`make kernel PLATFORM=JETSON_ORIN_NANO`, run
`scripts/jetson-uefi-deploy.sh --session <ip> build/kernel/slmos.bin` against
the board's SD Linux, and capture to `slmos>` with labctl. On jetson-nano-2 the
banner came about 40 s after the script's reboot and `slmos>` a few seconds
later, and a plain `power_cycle` reached `slmos>` in about 35-40 s (2026-12-02,
the deploy skill's figures). The D1 campaign measured 39.1 s from power-on to
`slmos>` (n=7, with the Qwen GGUF read at boot;
[`results.md`](results.md#boot-time)). Check the image with `kernel status`.

After any OS-initiated poweroff (SD Linux `systemctl poweroff`, or SLM-OS
powering off), never `power_cycle`: `power_off`, wait at least 45 s, then
`power_on` (#1329).

---

## Troubleshooting

### `unsupported entry` Line After the Banner

The image was not started through the EFI stub (for example a kexec from
Linux, or `slmos.elf` loaded by another loader). Deploy `slmos.bin` with
`scripts/jetson-uefi-deploy.sh` and boot it through a UEFI entry. The
board stays halted until power-cycled.

### No Serial Output After a Deploy

1. Check labctl: `run_health_check` (serial must be true) and the `recovery_mode` binding's `actuation_status` (must be `released`; asserted holds the board in USB Force Recovery with a silent console)
2. Capture with labctl `serial_capture`; the firmware's own lines (`F11 to enter Boot Manager Menu.`) show the console path works
3. `scripts/jetson-uefi-deploy.sh --check <JETSON_IP>` from SD Linux: the ESP listing, `SLMOS.efi`'s sha256 and BootNext/BootOrder
4. If the board is stuck after PSCI SYSTEM_OFF or an OS poweroff: labctl `power_off`, wait at least 45 s, then `power_on` (#1329)

### UEFI Boots Linux Instead of SLM-OS

- BootNext was not set (the deploy script failed), or the image on the ESP is not a PE file
- `reloc: ABORT ...` on the console: the stub's relocation check refused the move and returned to the firmware
- Network boot timeouts add ~5 minutes — wait or press Enter

### CBB Firewall Errors (RAS)

- Accessing a blocked peripheral from EL2
- Check [`jetson-cbb-report.md`](jetson-cbb-report.md) for the reachable/blocked map; the RAS `ADDR` line names the address (PA bit 31 shows as bit 63)
- UARTA (0x03100000) is always blocked; use UARTC (0x0C280000)
- An unpowered block (see Memory Map) stops the board with "Unhandled Exception in EL3"

### Memory Access Faults

- RAM base address wrong (0x80000000, not 0x40000000)
- Peripheral address wrong
- MMU page table issue

More symptoms and causes: [`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md#troubleshooting)
(deploy and boot path) and [`jetson-bringup.md`](jetson-bringup.md#troubleshooting)
(bring-up messages).

---

## References

### Project Documentation

- `docs/deploy/jetson-uefi-direct.md` — operator guide: board layout, deploy script, test runs, ways back to SD Linux
- `docs/jetson-bringup.md` — EFI hand-off, what works, per-block cold bring-ups (guards, codes, checks), the two lab boards, findings
- `docs/jetson-cbb-report.md` — what is reachable from NS EL2, what the CBB blocks, and the unpowered-block rule
- `docs/jetson-camera.md` — the IMX219 camera path (jetson-nano-1)
- `docs/jetson-pcie-investigation.md` — PCIe C8 and the onboard RJ45's cold bring-up
- `docs/adr/0018-jetson-uefi-direct-only.md` — why Jetson boots UEFI-direct only
- `docs/platform-abstraction.md` — the platform matrix, how a platform is selected, and the device tree parser
- `docs/boot-sequence.md` — how SLM-OS boots on each platform
- [HSP and the TCU mailbox](#hsp-and-the-tcu-mailbox) (above); the original TCU research log is `docs/archive/investigations/jetson-tcu-2025-12.md`
- `docs/archive/setup/jetson-kexec.md` — the kexec-from-Linux path used until ADR 0018 (history)

### External Resources

- [Jetson Orin Series Boot Flow](https://docs.nvidia.com/jetson/archives/r35.4.1/DeveloperGuide/text/AR/BootArchitecture/JetsonOrinSeriesBootFlow.html)
- [UEFI Adaptation Guide](https://docs.nvidia.com/jetson/archives/r36.2/DeveloperGuide/SD/Bootloader/UEFI.html)
- [Tegra234 Device Tree (Linux kernel)](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/nvidia/tegra234.dtsi)
- [edk2-nvidia Wiki](https://github.com/NVIDIA/edk2-nvidia/wiki)
- [Carrier Board Specification (PDF)](https://developer.nvidia.com/downloads/assets/embedded/secure/jetson/orin_nano/docs/jetson_orin_nano_devkit_carrier_board_specification_sp.pdf) — header pinouts, including the debug UART

---

*Created: December 2025*
*Last updated: 25 December 2026 (which board's USB-C port is cabled); 8 December 2026 — console wiring read from labctl (CP2102 adapters, not the USB-C port), 4 GiB ESP, boot times from the deploy skill, 45 s rule, deploy recipe moved to the deploy guide (docs refresh D2 batch 5)*
