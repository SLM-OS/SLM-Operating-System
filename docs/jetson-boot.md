# Jetson Orin Nano Boot Process

Boot documentation for SLM-OS on NVIDIA Jetson Orin Nano.

**Status:** Working — SLM-OS boots UEFI-direct (the board's UEFI firmware
launches `slmos.bin` as an EFI application) and runs at EL2 with VHE.
UEFI-direct is the only supported Jetson entry (ADR 0018,
`docs/adr/0018-jetson-uefi-direct-only.md`, #1252). Every peripheral
SLM-OS uses (USB and RJ45 networking, GPU compute, camera, EMC floor) is
brought up from cold by SLM-OS itself. Full guide:
`docs/deploy/jetson-uefi-direct.md`.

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
| Image | `\EFI\SLMOS\SLMOS.efi` on NVMe partition 2 (`SLMOS-ESP`, FAT32, 512 MiB) |
| Deploy entry | "SLM-OS NVMe", outside BootOrder; `scripts/jetson-uefi-deploy.sh` boots it once with BootNext |
| Menu entry | "SLM-OS Direct" (Boot0009 on jetson-nano-2), same file; first in BootOrder on jetson-nano-2 since 2026-11-30 (#25) |
| Session image | `\EFI\SLMOS\SESSION.efi` and entry "SLM-OS Session" (`--session`, #1310): boots a test image once without replacing `SLMOS.efi` |
| Fall-through | "UEFI SD Device" (SD Linux) after the SLM-OS entry, so a missing or unloadable image falls through to Linux |

The firmware passes its own DTB through the EFI configuration table; the
stub finds it there (UEFI leaves it above the RAM identity map, and
`vmm_map_firmware_dtb()` maps it read-only). One-time setup of the ESP and
entries: `docs/deploy/jetson-uefi-direct.md`, "One-time board setup".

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

SLM-OS uses **UARTC** (0x0C280000) for serial output, routed through the TCU to the **USB-C debug port**. No external adapter needed — connect a USB-C cable to the Jetson's debug port and capture it with the labctl `serial_capture` tool.

The 40-pin GPIO header UART (UARTA at 0x03100000) is **blocked by the CBB firewall** even at EL2.

### Serial Settings

- Baud rate: 115200 (firmware-configured, preserved by raw mode)
- Data bits: 8
- Parity: None
- Stop bits: 1
- Flow control: None

### Console Device Names

| Device | Address | Description |
|--------|---------|-------------|
| `ttyTCU0` | Via HSP | Tegra Combined UART (USB-C debug) — **used by SLM-OS** |
| `ttyTHS0` | 0x03100000 | UARTA on GPIO header (Pin 8/10) — blocked by CBB at EL2 |

**SLM-OS serial path:**
- **TX:** Direct write to UARTC THR at 0x0C280000 → SPE routes through TCU → USB-C debug port
- **RX:** SPE reads USB-C input → writes to TCU HSP mailbox at 0x03C10000 → SLM-OS polls mailbox

The SPE firmware keeps running after UEFI hands over and handles the TCU multiplexing. See `docs/jetson-tcu.md` for TCU architecture details and `docs/archive/investigations/jetson-el2-bringup.md` for the original implementation.

---

## Memory Map

### Tegra234 Physical Memory Layout

| Region | Start | End | Size | Description |
|--------|-------|-----|------|-------------|
| SYSRAM | 0x00000000 | 0x0003FFFF | 256 KB | System RAM (bootloader use) |
| Peripherals | 0x02000000 | 0x0FFFFFFF | ~224 MB | MMIO devices |
| DRAM | 0x80000000 | varies | 4-8 GB | Main memory |

### Key Peripheral Addresses (verified on hardware at EL2)

| Peripheral | Base Address | EL2 Access | Notes |
|------------|--------------|------------|-------|
| UARTC (TX) | 0x0C280000 | ✅ Works | Serial output via TCU to USB-C |
| TCU RX Mailbox | 0x03C10000 | ✅ Works | HSP SM0, serial input from USB-C |
| UARTA | 0x03100000 | ❌ Blocked | 40-pin header UART, CBB denies |
| GICv3 Distributor | 0x0F400000 | ✅ Works | 992 interrupt lines |
| GICv3 Redistributor | 0x0F440000+ | ✅ Works | 6 CPUs, dual-cluster (gap at 0x0F500000) |
| GPU (PMC) | 0x17000000 | ✅ Works | GA10B identified; powered by `ga10b_cold_run()` |
| Watchdog | 0x02190000 | ✅ Works | Disabled early in boot |
| ARM Timer | System register | ✅ Works | Generic Timer (CNTPCT_EL0), 100 Hz |

See `docs/archive/investigations/jetson-el2-bringup.md` for the full CBB firewall peripheral map. Blocks that ExitBootServices leaves unpowered (XUSB, PCIe C8, cam_i2c, GPU) raise "Unhandled Exception in EL3" on any MMIO access until their cold bring-up has powered them.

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
| UART | PL011 @ 0x09000000 | NS16550 UARTC @ 0x0C280000 (via TCU) |
| UART RX | PL011 RBR | TCU HSP mailbox @ 0x03C10000 |
| GIC | GICv2 @ 0x08000000 | GICv3 @ 0x0F400000 |
| RAM Base | 0x40000000 | 0x80000000 |
| RAM Size | 128 MB (configurable) | ~6.7 GB (8 GB minus OP-TEE carveout) |
| CPU Count | 4 (configurable) | 6 (Cortex-A78AE), all online through PSCI `CPU_ON` |
| Exception Level | EL1 (drops from EL3) | EL2 with VHE (stays at EL2) |
| Bootloader | Direct load (`-kernel`); `make test-qemu-uefi` also runs the EFI stub | UEFI-direct only (EFI stub); any other entry is refused |
| Timer | Virtual | Physical (system register) |

---

## Boot Checklist

### Prerequisites

- ✅ Jetson provisioned per `docs/deploy/jetson-uefi-direct.md` ("One-time board setup", "Provisioning a board from scratch"): JetPack R36.4.x Linux on the microSD card as the deploy host, NVMe `SLMOS-ESP` and the "SLM-OS NVMe" boot entry
- ✅ USB-C cable for serial console (via TCU debug port)
- ✅ Network access for SSH to SD Linux (address from labctl)
- ✅ labctl configured for power control and serial capture

### Deploy and Boot

The `/deploy-and-test` skill runs the whole cycle through labctl. By hand,
with SD Linux running on the board:

```bash
# 1. Build for Jetson
make kernel-clean && make kernel PLATFORM=JETSON_ORIN_NANO

# 2. Stage the PE image on the NVMe ESP and boot it once (BootNext).
#    Every ESP write is fsck-checked and verified from a fresh mount (#1187).
scripts/jetson-uefi-deploy.sh --session <JETSON_IP> build/kernel/slmos.bin
#    (or without --session to replace SLMOS.efi, keeping SLMOS.efi.prev)

# 3. Observe the console with the labctl serial_capture tool until
#    "slmos>" (about 56 s from power-on); "kernel status" names the build.

# 4. Back to SD Linux: a power cycle on jetson-nano-1; on jetson-nano-2
#    (SLM-OS first in BootOrder) path A of "Ways back to SD Linux" in
#    docs/deploy/jetson-uefi-direct.md.
```

---

## Troubleshooting

### `unsupported entry` Line After the Banner

The image was not started through the EFI stub (for example a kexec from
Linux, or `slmos.elf` loaded by another loader). Deploy `slmos.bin` with
`scripts/jetson-uefi-deploy.sh` and boot it through a UEFI entry. The
board stays halted until power-cycled.

### No Serial Output After a Deploy

1. Verify USB-C cable is connected to debug port (not power port)
2. Capture with labctl `serial_capture`; the firmware's own lines (`F11 to enter Boot Manager Menu.`) show the console path works
3. `scripts/jetson-uefi-deploy.sh --check <JETSON_IP>` from SD Linux: the ESP listing, `SLMOS.efi`'s sha256 and BootNext/BootOrder
4. If the board is stuck after PSCI SYSTEM_OFF or an OS poweroff: labctl `power_off`, wait at least 45 s, then `power_on` (#1329)

### UEFI Boots Linux Instead of SLM-OS

- BootNext was not set (the deploy script failed), or the image on the ESP is not a PE file
- `reloc: ABORT ...` on the console: the stub's relocation check refused the move and returned to the firmware
- Network boot timeouts add ~5 minutes — wait or press Enter

### CBB Firewall Errors (RAS)

- Accessing a blocked peripheral from EL2
- Check `docs/archive/investigations/jetson-el2-bringup.md` for the peripheral access map
- UARTA (0x03100000) is always blocked; use UARTC (0x0C280000)
- An unpowered block (see Memory Map) stops the board with "Unhandled Exception in EL3"

### Memory Access Faults

- RAM base address wrong (0x80000000, not 0x40000000)
- Peripheral address wrong
- MMU page table issue

More symptoms and causes: `docs/deploy/jetson-uefi-direct.md`, "Troubleshooting".

---

## References

### Project Documentation

- `docs/deploy/jetson-uefi-direct.md` — UEFI-direct hand-off, board setup, deploy loop, what works
- `docs/adr/0018-jetson-uefi-direct-only.md` — why Jetson boots UEFI-direct only
- `docs/platform-abstraction.md` — Comprehensive QEMU vs Jetson comparison, abstraction strategy
- `docs/boot-sequence.md` — Boot sequence research, PE/COFF header encoding
- `docs/jetson-tcu.md` — TCU research and the mailbox RX path
- `docs/archive/setup/jetson-kexec.md` — the kexec-from-Linux path used until ADR 0018 (history)

### External Resources

- [Jetson Orin Series Boot Flow](https://docs.nvidia.com/jetson/archives/r35.4.1/DeveloperGuide/text/AR/BootArchitecture/JetsonOrinSeriesBootFlow.html)
- [UEFI Adaptation Guide](https://docs.nvidia.com/jetson/archives/r36.2/DeveloperGuide/SD/Bootloader/UEFI.html)
- [Tegra234 Device Tree (Linux kernel)](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/nvidia/tegra234.dtsi)
- [edk2-nvidia Wiki](https://github.com/NVIDIA/edk2-nvidia/wiki)

---

*Created: December 2025*
*Last updated: December 2026 (UEFI-direct only, ADR 0018)*
