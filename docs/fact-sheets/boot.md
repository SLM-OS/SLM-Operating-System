# Boot / Platform Bring-Up — Fact Sheet

How SLM-OS enters execution on each platform and reaches a running shell.

## Matrix

| Sub-capability | QEMU (ARM64) | Pi 5 | Jetson | x86-64 |
|---|---|---|---|---|
| Boot chain | QEMU `-kernel` direct load | Raspberry Pi firmware → patched TF-A BL31, loaded as the armstub (`armstub8-2712.bin`) → `kernel_2712.img` | UEFI-direct only (ADR 0018): UEFI → EFI stub (relocates to the link address); any other entry halts at the `unsupported entry` line | GRUB multiboot2 (ISO or UEFI disk image) |
| Custom firmware (built in-tree) | — | `make tfa-pi5` builds patched `bl31.bin` (clears `SCR_EL3.IRQ/FIQ`, writes `GICD_IGROUPR[0]=0xFFFFFFFF`), installed on the card as `armstub8-2712.bin`; the target does not build as checked in (#1508) | A narrower patch of NVIDIA's tegra234 BL31 (`tools/tfa-patches/0004-*`, `make tfa-jetson`): clears `SCR_EL3.IRQ` only, and puts the PPIs in Group 1 per CPU (`GICR_IGROUPR0 \|= 0xFFFF0000`); in the board's flash on both lab boards. Flashing it is owner work (#976) | — |
| Entry exception level | EL1 | **NS EL2 + VHE** (`HCR_EL2.{E2H,TGE}=1`) | NS EL2 + VHE (UEFI hands over at EL2 with E2H=0; `boot.S` enables VHE) | CPL=0 long mode |
| Entry address | `0x40000000` | `0x80000` | UEFI loads the PE image anywhere; the stub copies it to the link address `0x80000000` | multiboot2 header |
| Kernel format | ELF | raw binary (`slmos.bin`) | PE32+ EFI application (`slmos.bin`) | multiboot2 ELF (ISO) + UEFI disk image |
| Bootloader → kernel hand-off | `-kernel` arg | config.txt `kernel=kernel_2712.img` | UEFI boot entry for `\EFI\SLMOS\SLMOS.efi` on the NVMe ESP, staged by `scripts/jetson-uefi-deploy.sh` (BootNext) | GRUB `grub.cfg` entry with `multiboot2` |
| Platform descriptor source (reservations, seeds, boot arguments; on ARM64 the RAM, UART, GIC, timer and CPU-count values are `platform.h` constants) | QEMU's DTB, found at address 0 (`x0` is NULL for an ELF load, #1788) | DTB from Pi firmware | DTB from UEFI's configuration table (mapped read-only by `vmm_map_firmware_dtb()`) | ACPI RSDP + MADT |
| DTB / ACPI parser | `kernel/src/dtb.c` | same | same | `kernel/arch/x86_64/acpi.c` |
| First-stage UART | PL011 @ `0x09000000` | RP1 UART0 (a PL011) @ `0x1F00030000`, `uart_rp1.c` | UARTC @ `0x0C280000` for output; input through the TCU mailbox | 16550 @ `0x3F8` COM1 |
| Exception vectors | `VBAR_EL1` | `VBAR_EL2` (under VHE, `_EL1` accesses redirect to `_EL2`) | `VBAR_EL2` (aliased to EL1 under VHE) | IDT |
| MMU / paging enable site | `vmm_init` | `vmm_init` | `vmm_init` | 32-bit trampoline turns paging on for long mode; `vmm_init` then extends those page tables |
| PMM init | `pmm_init`: one region, from the end of the kernel to the RAM size in `platform.h` | Same, less the last 2 MB (non-cacheable DMA block) and the ranges the DTB reserves | `pmm_init`: fixed regions around the camera frame buffer, the 2 MB DMA block and the OP-TEE carveout | `pmm_init` from the loader's memory map (#1553) |
| GIC / IRQ controller init | GICv2 | GICv2 | GICv3 (per-CPU redistributor) | 8259 PIC mask + LAPIC + IOAPIC |
| Power-on to console prompt ([results](../results.md#boot-time), D1, 2026-12-06/07) | not measured | 13.65 s (SD card, firmware included) | 39.1 s (UEFI firmware included; NVMe ESP, with the 1 GB Qwen GGUF read at boot by the EFI stub, ADR 0002; a boot without models on the ESP was not measured) | not measured |
| Firmware model delivery | — | — | the EFI stub reads `\slmos\models\*.gguf` from the ESP before ExitBootServices; `slm load /boot/models/<name>.gguf` borrows those pages (ADR 0002, `kernel/arch/arm64/efi_model.c`, `kernel/src/boot_models.c`) | — |
| Cold bring-ups on every boot | — | — | EMC floor through BPMP's bandwidth manager, GA10B GPU (`ga10b_cold_run`), XUSB, PCIe C8 and the RJ45, camera I2C: ExitBootServices leaves these blocks unpowered (`docs/deploy/jetson-uefi-direct.md`) | — |
| `reboot` (syncs `/mnt/files` first, #1561) | PSCI `SYSTEM_RESET` | PSCI `SYSTEM_RESET` | PSCI `SYSTEM_RESET` | Keyboard-controller reset, then a triple fault |
| `shutdown` (syncs and unmounts first, #1561) | PSCI `SYSTEM_OFF`: QEMU exits | PSCI `SYSTEM_OFF`: BL31 resets the SoC into the Pi firmware with the halt mark set. pi-5-2 stayed halted at about 1.2 W wall power (2026-12-16) | PSCI `SYSTEM_OFF`: BL31 asks the MCE to power the system down. jetson-nano-2 went from 12.31 W to 0.0 W wall power (2026-12-16, one run). Then cut the power, wait at least 45 s, power on (#1329) | Halts; no ACPI power-off |

## Runtime kernel replacement (Pi 5 only)

A second boot path lives entirely inside SLM-OS: **stage a new
kernel image into `0:/tryboot.img` on the FAT boot
partition, arm one-shot tryboot, and reboot.** The Pi firmware
loads `tryboot.txt` instead of `config.txt` once, the bootloader
flag self-clears, and `kernel promote` (or `kernel rollback`)
makes the swap permanent or undoes it.

| Surface | Where | What it does |
|---|---|---|
| `kernel status` | `kernel/src/kernel_cmd.c` | Reports the running kernel (version, build, sha), whether the boot volume is available, the staged image, the active kernel, and a warning if a promote was cut short |
| `kernel stage <vfs-path>` | same | Copies a built image from VFS into `0:/tryboot.img`, with its SHA-256 in `0:/tryboot.sha`; drives BCM2712 EMMC2 via `boot_media_acquire/release` keep-alive ref |
| `kernel activate [force]` | same | Checks the boot FAT: a `tryboot.txt` that selects `tryboot.img`, the armstub it names, no `autoboot.txt`, and a `tryboot.img` that matches `tryboot.sha`; otherwise it refuses with nothing armed (#1572). Then saves `/mnt/files` (refuses if that fails, unless `force`), arms tryboot via BCM mailbox `RPI_FIRMWARE_SET_REBOOT_FLAGS=1` + `RPI_FIRMWARE_NOTIFY_REBOOT` and resets. Kernels built before that fix do not check for `tryboot.txt` ([`shell.md`](../shell.md#what-kernel-activate-checks)) |
| `kernel promote` | same | After a successful tryboot: checks `tryboot.img` against `tryboot.sha`, then switches `kernel_2712.img` to it with one block write (safe against a power cut, #1552), removes the staged names and frees the old kernel |
| `kernel rollback` | same | Finishes a promote that a power cut interrupted, clears the tryboot flag (`SET_REBOOT_FLAGS=0`) and removes `0:/tryboot.img` + `tryboot.sha`. Used to abort an arming before reboot, or to clean up after a failed tryboot session. |
| Boot-media gate | `kernel/src/boot_media.c` | Refcounted SDHCI bring-up; gate opens after `scheduler_init` (`boot_media_allow_creates()`); the device is kept for the kernel's lifetime |
| Tryboot config | `deploy/pi5/tryboot.txt` | Separate file (NOT a `[tryboot]` filter section); `kernel=tryboot.img` |

Cross-platform note: the `kernel` command is registered everywhere. On
Jetson and x86-64 there is no boot-media backend: `kernel status` prints
the running kernel and `boot volume: unavailable`, and the other
sub-commands fail. QEMU ARM64 has a backend when it is given an
`sdhci-pci` card, but no tryboot mailbox, so `activate` cannot arm a boot
there.

## Skipped / Blocked

- **Jetson kexec boot** — removed (ADR 0018, #1252). Jetson boots UEFI-direct only, and USB and RJ45 networking, GPU compute and the camera are brought up from cold on that path (#1084, #25, #1088, #1092, #1235); see `docs/deploy/jetson-uefi-direct.md`. A non-UEFI Jetson entry prints `unsupported entry: Jetson boots UEFI-direct only (...); halting` and halts.
- **Pi 5 firmware's built-in BL31** — replaced by the patched TF-A BL31, loaded as the armstub `armstub8-2712.bin`, in `deploy/pi5/config.txt` and on pi-5-2 since 2026-12-08. It was made when no timer interrupt reached the kernel at NS-EL1 (#99). With the kernel at EL2 the built-in BL31 also delivers them: pi-5-2 ran the default build on it until 2026-12-08, and `bench irq` took 200 ticks on 2026-12-07 (`docs/evidence/bench-1394/pi5-2-final-72581507.txt`).
- **Jetson OP-TEE carveout (0xBE000000–0xC2000000)** — cannot touch. The PMM's regions leave it out.

## See also

- `docs/boot-sequence.md` (narrative)
- `docs/archive/plans/dynamic-kernel-replace-plan.md` — runtime kernel-replace design, sub-task status
- `docs/archive/test-runs/pi5-tryboot-verification.md` — Pi 5 tryboot one-shot mechanism verification
- `docs/archive/test-runs/pi5-stage-promote-rollback-verification.md` — full round-trip hardware test log
- `docs/archive/test-runs/pi5-sdhci-real-card-verification.md` — BCM2712 EMMC2 SDHCI on real cards
- `docs/archive/investigations/jetson-pcie-regression-check.md` — verifies pcie_core changes are inert on Jetson
- `docs/jetson-cbb-report.md` — CBB permissions by entry path

*Last updated: 17 December 2026 (D2 batch 11c: checked against the code: firmware, hand-off, UART, PMM and `kernel` command rows)*
