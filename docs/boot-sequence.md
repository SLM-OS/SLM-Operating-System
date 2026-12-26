# How SLM-OS Boots

This document follows SLM-OS from the firmware hand-off to the shell prompt on each
platform: QEMU virt, Raspberry Pi 5, Jetson Orin Nano and x86-64. The first part covers
what differs (firmware, entry point, exception level), the second part the shared path
through `kernel_main()`.

Related documents:

- [platform-abstraction.md](platform-abstraction.md): the platform matrix (addresses,
  interrupt controllers, build defaults) and the device tree parser.
- [jetson-boot.md](jetson-boot.md), [jetson-bringup.md](jetson-bringup.md) and
  [deploy/jetson-uefi-direct.md](deploy/jetson-uefi-direct.md): the Jetson firmware chain,
  the UEFI hand-off in detail, and deployment.
- [smp.md](smp.md): secondary CPUs after they are online.
- [results.md](results.md#boot-time): measured boot times.

---

## At a Glance

| | QEMU virt | Raspberry Pi 5 | Jetson Orin Nano | x86-64 |
|---|---|---|---|---|
| Loader | QEMU `-kernel` | Pi firmware, TF-A BL31 as armstub | UEFI | GRUB, multiboot2 |
| Image | `slmos.elf` | `slmos.bin`, installed as `kernel_2712.img` | `slmos.bin`, a PE/COFF EFI application | ELF in an ISO or a UEFI disk image |
| First SLM-OS code | `real_start` | `_start` | `efi_stub_entry()`, called from `real_start` | `_start` in `trampoline32.S` |
| Link address | `0x40000000` | `0x80000` | `0x80000000` | `0x100000` |
| Kernel runs at | EL1 | EL2 with VHE | EL2 with VHE | Long mode, ring 0 |
| Device tree | QEMU's, found at address 0 (`x0` is NULL) | From the firmware, in `x0` | From the UEFI configuration table | None; multiboot2 memory map and ACPI |
| Secondary CPUs | PSCI by `HVC` | PSCI by `SMC` (TF-A) | PSCI by `SMC` (TF-A) | INIT-SIPI-SIPI |

The choice of EL2 with VHE on the two boards is recorded in
[ADR 0009](adr/0009-el2-vhe.md).

---

## Firmware to Kernel

### QEMU virt

`make run` and `make test` pass `slmos.elf` to QEMU's `-kernel` option. QEMU loads the
segments at `0x40000000` and jumps to the ELF entry point, `real_start`
(`kernel/kernel.ld`). `x0` is NULL for an ELF load, so `kernel_main()` looks for
QEMU's device tree at address 0 and parses a copy of it (`dtb_qemu_find_boot_blob()`, #1788).

`make test-qemu-uefi` covers the other entry: it boots the PE image through AArch64 UEFI
firmware, so the EFI stub that Jetson depends on is also tested in QEMU.

### Raspberry Pi 5

1. The Pi firmware reads `config.txt` from the boot partition. The checked-in copy is
   `deploy/pi5/config.txt`.
2. It loads `armstub8-2712.bin` to run at EL3. SLM-OS installs a patched TF-A BL31
   here, which provides PSCI and routes the timer interrupt to the Non-secure world.
   The patch is not needed for the tick: with the kernel at EL2 it also arrives on the
   firmware's built-in BL31 (`docs/smp.md` "Secondary-CPU Preemption"). The source tree's TF-A
   build (`make tfa-pi5`) does not currently work: #1508. The minimal stub from
   `make armstub-pi5` has no PSCI, so secondary CPUs do not start with it.
3. It loads `kernel_2712.img` at `0x80000` (`kernel_address`) and enters it with the
   device tree address in `x0`.

Three `config.txt` settings matter to the kernel. `pciex4_reset=0` and `uart_2ndstage=1`
leave the PCIe link to the RP1 chip up, so the UART is reachable. `os_check=0` lets the
firmware start a kernel that is not Linux.

Card preparation: [deploy/pi5-sdcard.md](deploy/pi5-sdcard.md) and
[deploy/pi5-sdwire.md](deploy/pi5-sdwire.md). Trying a new kernel for one boot (tryboot):
[fact-sheets/boot.md](fact-sheets/boot.md).

### Jetson Orin Nano

UEFI starts `slmos.bin` from the NVMe EFI system partition. This is the only supported
Jetson entry ([ADR 0018](adr/0018-jetson-uefi-direct-only.md)). `real_start` recognises a
UEFI entry by the EFI system table signature behind `x1` and calls `efi_stub_entry()`
(`kernel/arch/arm64/efi_stub.c`), which:

1. finds the device tree in the UEFI configuration table and fetches a random seed;
2. checks that the link address range is usable in the UEFI memory map;
3. loads GGUF model files into reserved pages ([ADR 0002](adr/0002-uefi-model-delivery.md));
4. calls ExitBootServices and records `BOOT_SOURCE_UEFI`;
5. copies the image to `0x80000000` and zeroes BSS while the caches are still on, when
   `efi_prereloc_allowed()` permits it; otherwise `boot.S` does both later, caches off;
6. cleans the affected ranges to memory by address, so `boot.S` can turn the MMU off.

If the memory check fails, the stub returns `EFI_LOAD_ERROR` to the firmware.

A Jetson image entered any other way prints `unsupported entry: Jetson boots UEFI-direct
only (...); halting` and stops, in `jetson_refuse_unsupported_entry()`
(`kernel/src/main.c`). `make check-jetson-entry-order` keeps that check between
`uart_init()` and `dtb_parse()`.

The stub's messages and the rules for code that runs around ExitBootServices are in
[jetson-bringup.md](jetson-bringup.md#how-the-hand-off-works).

### x86-64

1. GRUB loads the multiboot2 ELF at `0x100000` and enters `_start`
   (`kernel/arch/x86_64/trampoline32.S`) in 32-bit protected mode.
2. The trampoline sets up COM1, checks for long mode, identity-maps the first 4 GB with
   2 MB pages and switches to long mode.
3. `entry64` (`kernel/arch/x86_64/entry64.S`) loads the segments and the stack and
   clears BSS.
4. `kernel_main_x86()` (`kernel/arch/x86_64/platform_x86.c`) copies the multiboot2
   information into kernel memory, then calls `kernel_main(NULL)`.

`make test PLATFORM=X86_64` and `make run PLATFORM=X86_64` build a GRUB ISO for QEMU.
Booting a PC from an SD card: [deploy/x86-64-sdwire.md](deploy/x86-64-sdwire.md). The
kexec and bzImage variants are a lab-only GPU research harness (ADR 0018, #185).

---

## ARM64 Image Header

The QEMU and Jetson images begin with a header that is at once an arm64 Linux `Image`
header, a PE/COFF header and executable code. The Pi 5 image has no header: the firmware
loads a raw binary and jumps to its first instruction.

| Offset | Content |
|--------|---------|
| `0x00` | `ccmp x18, #0, #0xd, pl`, which encodes as `4D 5A 40 FA`. The first two bytes are the PE "MZ" magic, and the instruction is harmless when executed. |
| `0x04` | Branch to `real_start` |
| `0x10` | `image_size`, covering everything through `__kernel_end`, BSS and the boot stack included (#1244) |
| `0x38` | `ARM\x64`, the arm64 `Image` magic |
| `0x3C` | Offset of the PE header |

The PE image base is the link address. Firmware that loads the image elsewhere, as Jetson
UEFI does, relies on the copy described above.

---

## Early Assembly (`boot.S`)

`kernel/arch/arm64/boot.S` gets every ARM64 platform to the same state before C code runs:

1. **Detect the loader** (QEMU, Jetson). On a UEFI entry, run the EFI stub. Otherwise
   `x0` holds the device tree address or NULL.
2. **Normalise.** Mask interrupts, turn the MMU and caches off, invalidate the TLB, and
   copy the image to its link address unless the stub already did.
3. **Set up the exception level.**
   - QEMU enters and stays at EL1.
   - Pi 5 configures the timer controls, the GIC-400 and the RP1 interrupt routing, then
     sets `HCR_EL2` to E2H, TGE and RW. If it was entered at EL1, it stays there.
   - Jetson sets the same three `HCR_EL2` bits on top of the firmware's value, stops the
     timers, and sets SCTLR.SPAN and clears PSTATE.PAN.
4. **Pick the boot CPU.** On QEMU and Pi 5 any CPU with a non-zero MPIDR affinity parks in
   `secondary_spin`. Jetson skips the check: whichever CPU the loader entered on becomes
   logical CPU 0.
5. **`primary_cpu`.** Mask all exceptions, set the stack, enable FP/SIMD, clear BSS unless
   the stub already did, install the vector table and call `kernel_main()` with the
   device tree address.

With E2H set, the kernel's `*_EL1` system register accesses reach the EL2 registers, so
most kernel code is the same at EL1 and EL2.

If `kernel_main()` returns, the CPU halts in a loop.

---

## `kernel_main()`

All platforms share `kernel_main()` in `kernel/src/main.c`. The order below is the order
in the code. Steps without a platform note run everywhere.

### Console, device tree, memory

| Step | Notes |
|------|-------|
| Jetson watchdog off; Pi 5 ACT LED blinks three times | Signs of life before the console works |
| `uart_init()` | Uses `platform.h` addresses, so it does not need the device tree |
| `jetson_refuse_unsupported_entry()` | Jetson only |
| `dtb_parse()` | Reads memory reservations and `/chosen` (seeds, boot arguments). RAM, UART, GIC, timer and CPU count are `platform.h` constants on every boot ([list](platform-abstraction.md#what-it-does-not-take-from-it)). On failure the kernel continues without the tree's data. If `x0` is NULL on Pi 5, a scan looks for a device tree, but a blob it finds is not parsed (#1277) |
| `print_boot_banner()` | Followed by the boot source and exception level |
| `vmm_init()` | Page tables, MMU and caches on. Runs before `pmm_init()`, so the free lists are written through the coherent caches and not behind stale lines in Jetson's L4 cache (#608) |
| Unmask debug and SError exceptions | ARM64, so a fault during bring-up is reported at once (#1198) |
| `boot_models_reserve()` | ARM64. Keeps the pages of models the EFI stub loaded |
| `pmm_init()` | Free page lists, minus the firmware's reserved ranges |
| `ncmem_init()`, `oplib_pool_init()` | The non-cacheable DMA block and the GPU operator library's pool |

### Interrupts, time, CPUs

| Step | Notes |
|------|-------|
| `gic_init()` | GIC on ARM64; local APIC and I/O APIC on x86-64 |
| `timer_init()` | The periodic tick starts later, in `scheduler_start()` |
| Unmask IRQ and FIQ | ARM64 |
| `pmu_enable_self()` | ARM64; see [pmu-bringup.md](pmu-bringup.md) |
| `rng_init()`, `lockdep_init()` | |
| `smp_init()` | Starts the other CPUs; see [below](#secondary-cpus) |
| `uart_irq_init()` | Pi 5 only |

### Storage, runtime, devices

| Step | Notes |
|------|-------|
| `vfs_init()`, `boot_models_mount()`, `blkdev_init()`, `littlefs_init()` | `/mnt/files` is mounted later, by `files_init()`, once `scheduler_init()` is done and the SD card may be opened ([filesystem.md](filesystem.md#boot-order)) |
| Rust heap, `rust_init()` | Then the component system, message router, model memory pools and model loader |
| Jetson board bring-up | `bpmp_init()`, the memory-clock floor, fan, camera I2C, PCIe C8. UEFI leaves these blocks unpowered, so this runs on every Jetson boot ([details](jetson-bringup.md#cold-bring-up-at-a-glance)) |
| `gpu_init()` | Jetson then runs `ga10b_cold_run()`; QEMU and Pi 5 use a stub |
| `pcie_init()`, `hailo_platform_install()` | ARM64. x86-64 enumerates PCI earlier, with `pci_init()` |
| Network driver registration | virtio-net, macb, or RTL8168 and USB Ethernet, by platform |
| `xhci_init()` | Jetson |

### Scheduler and shell

| Step | Notes |
|------|-------|
| `scheduler_init()` | Secondary CPUs wait for this before they enter the scheduler |
| `boot_media_allow_creates()` | From here the Pi 5 SD controller may be started on demand (#414) |
| `sched_ai_init()` | With `AI_SCHED=ON` |
| `ipc_init()`, the `main` task | |
| `cpu_supervisor_start()`, `cpu_boost_start()`, `net_pump` task | Not in test kernels. `cpu_boost_start()` on the Pi 5 ([CPU clock](pi5-baremetal-status.md#cpu-clock)) and, after the fan task, on the Jetson ([clock governor](jetson-bringup.md#clock-governor-39)) |
| `shell_start()` | Creates the shell task, which prints `slmos>` |
| `scheduler_start(0)` | Starts the tick, unmasks interrupts and switches to the first task. Does not return |

A test kernel (`make test`) follows the same path and runs the test suite from a task.

---

## Secondary CPUs

### ARM64

`smp_init()` (`kernel/sched/smp.c`) starts the CPUs one at a time:

```
 Boot CPU                                Secondary CPU
 ────────                                ─────────────
 init_cpu_map()                          (off)
 clean the page-table registers'
   saved values to memory
 psci_cpu_on(mpidr, secondary_entry) ──► secondary_entry  (smp_boot.S)
 poll cpu_boot_flag[cpu]                   mask exceptions, enable VHE if at EL2
        │                                  MMU on, using the boot CPU's tables
        │                                  stack, FP/SIMD, vector table
        │                                secondary_init()
        │                                  GIC, reschedule SGI, timer, PMU
        ◄───────────────────────────────   set the online and boot flags
 next CPU, then kernel_main() goes on      wait for scheduler_init()
                                           scheduler_init_secondary()
                                           scheduler_start(cpu)
```

- The number of CPUs is `CPU_MAX` in `platform.h`: 4 on QEMU and the Pi 5, 6 on the
  Jetson. The MPIDR of each logical CPU is in `cpu_logical_map[]`; the values per platform are in the
  [platform matrix](platform-abstraction.md#platform-matrix).
- A secondary reads the saved page-table registers with its caches off, which is why the
  boot CPU cleans them to memory first. After the MMU is on, shared data is cacheable and
  coherent ([ADR 0007](adr/0007-cross-cpu-coherency.md)).
- On Jetson `smp_init()` ends with `tegra234_cpufreq_sync_to_boot_cpu()`, which gives all
  CPUs the boot CPU's clock.

### x86-64

`smp_init()` (`kernel/arch/x86_64/platform_x86.c`) reads the CPU list from the ACPI MADT,
copies a real-mode trampoline to a page below 1 MB and starts each application processor
with INIT-SIPI-SIPI. The trampoline (`ap_trampoline.S`) reaches long mode and calls
`ap_entry_64()`, which sets up the CPU's TSS, local APIC and timer, waits for the
scheduler, creates the CPU's idle task and calls `scheduler_start()` with its own CPU id.
How the CPU leaves its boot stack is in
[smp.md](smp.md#bringing-up-the-secondary-cpus-on-x86-64).

Boot stacks, CPU identity, idling and wake interrupts are covered in [smp.md](smp.md), run
queues and policies in [scheduler.md](scheduler.md).

---

## Checking a Boot

- `kernel status` prints the running image's git sha.
- `cpu` lists the CPUs that came online, with the exception level of each.
- `dtb` shows whether a device tree was read, what came from it, and the `platform.h`
  constants.

Symptoms by platform: [troubleshooting.md](troubleshooting.md), the
[Pi 5 guide](deploy/pi5-sdcard.md#troubleshooting) and the
[Jetson guide](deploy/jetson-uefi-direct.md#troubleshooting).

---

## References

- [Booting AArch64 Linux](https://www.kernel.org/doc/html/v6.4/arm64/booting.html): the
  `Image` header and entry conventions
- [AArch64 Exception Model](https://developer.arm.com/documentation/102412/latest/)
- [Jetson Orin Series Boot Flow](https://docs.nvidia.com/jetson/archives/r35.4.1/DeveloperGuide/text/AR/BootArchitecture/JetsonOrinSeriesBootFlow.html)

---

*Last updated: 25 December 2026*
