# Platform Abstraction and Platform Matrix

SLM-OS builds one kernel image per platform from a single source tree. The platform is
chosen at compile time; a device tree, where the firmware supplies one, adds a few values
at run time. This document holds the platform matrix, explains both mechanisms, and lists
what a new platform needs.

---

## Platform Matrix

`make kernel PLATFORM=<name>` selects the column. Addresses and constants are from
`kernel/include/platform.h` unless a row says otherwise.

### Machine and boot

| | `QEMU_VIRT` (default) | `RASPI5` | `JETSON_ORIN_NANO` | `X86_64` |
|---|---|---|---|---|
| Machine | QEMU `virt` | Raspberry Pi 5, BCM2712 | Jetson Orin Nano, Tegra234 | QEMU `q35`; a PC |
| CPU | Cortex-A76, emulated | 4x Cortex-A76 | 6x Cortex-A78AE | x86-64 |
| `CPU_MAX` | 4 | 4 | 6 | 8 |
| CPU numbering | MPIDR Aff0 | MPIDR Aff1 | `0x000`, `0x100`, `0x200`, `0x300`, `0x10200`, `0x10300` | APIC IDs from the ACPI MADT |
| Entry | QEMU `-kernel` | Pi firmware | UEFI only ([ADR 0018](adr/0018-jetson-uefi-direct-only.md)) | GRUB, multiboot2 |
| Runs at | EL1 | EL2 with VHE | EL2 with VHE | Ring 0 |
| EL3 firmware | None | Patched TF-A BL31, installed as the armstub | NVIDIA BL31, patched for the hardware tick | None |
| Linker script | `kernel.ld` | `kernel-raspi5.ld` | `kernel-jetson.ld` | `kernel-x86_64.ld` |
| Device tree | None with an ELF load | From the firmware | From UEFI, through the EFI stub | None |

[boot-sequence.md](boot-sequence.md) follows each entry path to the shell.

### Memory

| | `QEMU_VIRT` | `RASPI5` | `JETSON_ORIN_NANO` | `X86_64` |
|---|---|---|---|---|
| `RAM_BASE` | `0x40000000` | `0` | `0x80000000` | `0x00200000` |
| `RAM_SIZE` | 1 GB | 4 GB | 8 GB | 20 GB upper bound; the real end comes from the multiboot2 map |
| Link address | `0x40000000` | `0x80000` | `0x80000000` | `0x100000` |
| Page allocator regions | Kernel end to end of RAM | Kernel end to `0xFFE00000` | Four; see below | Kernel end to detected end of RAM |
| Non-cacheable DMA block (`kernel/include/ncmem.h`) | None | 2 MB at `0xFFE00000` | 2 MB at `0xBDE00000` | None |

The four Jetson regions (`pmm_init()` in `kernel/mm/pmm.c`) are the kernel end to
`0xA1000000` and `0xA1400000`-`0xBDE00000`, on either side of the camera frame buffer;
`0xC2000000`-`0xFFFE0000`; and `0x100000000`-`0x240000000`. They avoid the OP-TEE carveout
at `0xBE000000`-`0xC2000000`. Full address maps: [memory-map.md](memory-map.md).

### Console, interrupts, timer

| | `QEMU_VIRT` | `RASPI5` | `JETSON_ORIN_NANO` | `X86_64` |
|---|---|---|---|---|
| Console | PL011, `0x09000000` | RP1 PL011, `0x1F00030000` | UARTC, `0x0C280000`; input from the TCU mailbox, `0x03C10000` | COM1, I/O port `0x3F8` |
| Driver in `kernel/drivers/` | `uart_pl011.c` | `uart_rp1.c` | `uart_tegra.c` | `uart_x86.c` |
| Interrupt controller | GICv2 | GIC-400 (GICv2) | GICv3 | Local APIC and I/O APIC |
| Controller addresses | GICD `0x08000000`, GICC `0x08010000` | GICD `0x107FFF9000`, GICC `0x107FFFA000` | GICD `0x0F400000`, GICR `0x0F440000` | From ACPI |
| Tick source | EL1 physical timer, IRQ 30 | EL2 physical timer, IRQ 26 | EL2 physical timer, IRQ 26 | Local APIC timer, vector 48 |

`TIMER_HZ` is 100 on every platform. A Jetson build with `JETSON_HW_TICK=OFF`, for a board
with NVIDIA's unpatched BL31, sets `TIMER_IRQ` to 30, which does not fire there, and
preempts cooperatively. Preemption modes:
[fact-sheets/preemption.md](fact-sheets/preemption.md). Console hardware:
[uart-hardware.md](uart-hardware.md).

### Devices

| | `QEMU_VIRT` | `RASPI5` | `JETSON_ORIN_NANO` | `X86_64` |
|---|---|---|---|---|
| Network | virtio-net | Cadence GEM (`macb.c`) | RTL8168 as `eth0`, USB Ethernet as `usb0` | virtio-net over PCI |
| PCIe | Generic ECAM host | BCM2712 host | Tegra C8, for the onboard Ethernet | PCI enumeration |
| Accelerator | None | None in use; Hailo-8L [shelved](hailo.md) | GA10B GPU | NVIDIA GPU, research only |

Networking: [networking.md](networking.md). GPU: [gpu.md](gpu.md). x86-64 GPU work:
[x86-64-gpu-inference-status.md](x86-64-gpu-inference-status.md).

### Build defaults that differ

| Make variable | `QEMU_VIRT` | `RASPI5` | `JETSON_ORIN_NANO` | `X86_64` |
|---|---|---|---|---|
| `AI_SCHED` | OFF | ON | ON | OFF |
| `WORK_STEALING` | OFF | ON | ON | ON |
| `JETSON_HW_TICK` | n/a | n/a | ON | n/a |
| `SETWAY_INVAL` | n/a | ON | ON | n/a |

The defaults are set in `Makefile` and `CMakeLists.txt`. All build options:
[building.md](building.md#build-options).

---

## How Selection Works

1. `make` passes `PLATFORM` to CMake, which defines `PLATFORM_<name>=1` for every C and
   assembly file.
2. `kernel/include/platform.h` has one block per platform with its addresses, interrupt
   numbers and limits. Without a platform macro it falls back to `PLATFORM_QEMU_VIRT`.
3. `CMakeLists.txt` picks the CPU flags, the linker script and the platform-specific
   source files, such as the UART driver.
4. Where code differs only slightly, shared files use `#if defined(PLATFORM_...)`.

There is no runtime platform descriptor, and an image runs only on the platform it was
built for. Drivers with the same role share an interface header, for example
`kernel/include/uart.h` and `kernel/include/gic.h`, and the linker resolves the calls
directly. Subsystems whose backend varies at run time use a table of function pointers
instead: GPU drivers (`gpu_register_driver()` in `kernel/gpu/gpu.c`), network drivers and
inference devices.

### Where platform code lives

```
kernel/
├── include/platform.h      per-platform constants
├── kernel*.ld              linker scripts
├── arch/arm64/             boot.S, smp_boot.S, EFI stub, exceptions
├── arch/x86_64/            boot, ACPI, APIC, timer, PCI
├── src/dtb.c               device tree parser (dtb_x86_stub.c on x86-64)
├── drivers/
│   ├── uart_*.c            one console driver per platform
│   ├── gic.c, timer.c      ARM64 interrupt controller and timer
│   ├── bpmp/, i2c/, usb/   mostly Jetson board support
│   └── pcie/               PCIe host controllers
└── gpu/nvidia/             GA10B driver (Jetson) and x86-64 GPU research
```

---

## Device Tree Support

`dtb_parse()` (`kernel/src/dtb.c`) reads the flattened device tree that the firmware
passes to the kernel.

### What the kernel takes from it

| Data | Source in the tree | Used by |
|------|--------------------|---------|
| Memory reservations | FDT reserve map and root `memreserve` property | `pmm_collect_reserves()` |
| Random seeds | `/chosen/rng-seed`, `/chosen/kaslr-seed` | `rng_init()`, `lwip_rand_seed()` |
| Boot arguments | `/chosen/bootargs` | Hailo trace options |
| MAC address | The Ethernet node, from the raw blob | `kernel/drivers/macb.c` |
| PCIe C8 settings | The controller node, from the raw blob | `kernel/drivers/pcie/pcie_tegra194.c` |

Bootloader version details from `/chosen/bootloader` are only printed.

If parsing fails (NULL pointer, bad magic, unsupported version), the boot continues without
reservations, seeds or boot arguments from the tree. A QEMU ELF load enters with `x0` = 0;
the kernel then finds QEMU's blob itself (`dtb_qemu_find_boot_blob()`, #1788).

### What it does not take from it

These are constants in `kernel/include/platform.h`, chosen when the kernel is built. The
kernel does not look for them in the device tree (#1867):

| Constant | QEMU virt | Pi 5 | Jetson |
|----------|-----------|------|--------|
| `RAM_BASE`, `RAM_SIZE` | `0x40000000`, 1 GB | `0x0`, 4 GB | `0x80000000`, 8 GB |
| `UART_BASE`, `UART_IRQ` | `0x09000000`, 33 | `0x1F00030000`, 185 | `0x0C280000`, 146 |
| `GIC_DIST_BASE` | `0x08000000` | `0x107FFF9000` | `0x0F400000` |
| `GIC_CPU_BASE` (GICv3: `GIC_REDIST_BASE`) | `0x08010000` | `0x107FFFA000` | `0x0F440000` |
| `TIMER_IRQ` | 30 | 26 | 26 (30 with `JETSON_HW_TICK=OFF`) |
| `CPU_MAX` | 4 | 4 | 6 |

A QEMU started by hand with another `-smp` or `-m` therefore still gets 4 configured CPUs
and a 1 GB RAM window. An earlier parser was meant to read these values from the tree, but
it never matched a node, so every boot used the constants; it was removed.

x86-64 has no device tree: its RAM end comes from the boot loader's memory map and its CPU
count from the ACPI MADT. Without a usable memory map it assumes 1 GB, and without a usable MADT one
CPU; `dtb` then says that the value is assumed. The timer is the LAPIC timer, on
`LAPIC_TIMER_VECTOR` (48, `x86_lapic_consts.h`).

### Memory reservations

Firmware uses two encodings, and the parser reads both:

1. *FDT header reserve map* — the standard `/memreserve/ <addr> <size>;`
   directive in DTS source compiles to entries at `off_mem_rsvmap` in
   the FDT header. Each entry is two big-endian `uint64_t` (addr,
   size); the list ends with a `(0, 0)` terminator.

2. *Root-node `memreserve` property* — Pi 5 firmware (EEPROM
   `pieeprom-2024-09-23.bin` and similar) encodes its VPU shared-memory
   carveout this way instead. Property data is a sequence of
   (`uint32_t` addr, `uint32_t` size) cells — half the width of the
   reserve-map encoding. On pi-5-1 the runtime DTB carries
   `/ { memreserve = <0x3fc00000 0x400000>; }` (4 MB at 0x3fc00000).

`dtb_parse` reads both and concatenates them into a single list
exposed via `dtb_get_memreserves()`. PMM honors the list in
`pmm_add_region_split` (`kernel/mm/pmm.c`), feeding each carved
subrange to the buddy allocator via the pure helper
`pmm_carve_reserves` (declared in `kernel/include/pmm_internal.h`,
unit-tested in `kernel/tests/test_pmm.c`). Without this carve, the
buddy could hand out reserved pages and a concurrent
VPU/firmwarekms write would silently corrupt them.

**The blob itself (#1244).** Neither encoding covers the blob that
carries it, and the loader decides where the blob sits: Pi 5 firmware
puts it in low RAM, inside the heap, and Jetson UEFI leaves it above the
managed RAM. The PMM appends the blob's
own page-aligned range, taken from its address and the header's
`totalsize` (`dtb_get_blob_range()`), to the carve list
(`pmm_collect_reserves`) on every boot path that hands the blob to
`dtb_parse`. The one that does not is Pi 5's fallback scan for a blob
when `x0` is NULL: the blob it finds is never parsed (#1277). After the
regions are added, `pmm_init` walks the free lists and prints one line:
`PMM: DTB at ... is clear of every free block`, or a `[WARN]` naming the
first overlapping block. A `totalsize` above `DTB_MAX_BLOB_SIZE` (2 MB,
the most `vmm_map_firmware_dtb` maps) is treated as a corrupt header:
`dtb_get_blob_range()` rejects it, nothing is reserved, and `pmm_init`
warns `PMM: DTB at ... has no usable totalsize`. The arm64 image
header's `image_size` covers the image through `__kernel_end` (`.bss`
and the boot stack included), as the boot protocol asks, so a loader
does not place anything inside the kernel's own footprint; it cannot
keep the blob out of the heap, which starts at `__kernel_end`, so the
reservation is the fix. The reservation would hide a wrong `image_size`
from the boot-time check, so `make test` guards the field directly
(`test_image_header_size_covers_kernel_end`, QEMU and Jetson).

### Random seeds

`dtb_parse()` copies the `/chosen` seeds into a static `dtb_chosen_t`. `rng_init()`
(`kernel/src/rng.c`) mixes them into the kernel's random pool, and `kernel_main()` passes
them to `lwip_rand_seed()` (`kernel/net/sys_arch.c`), which feeds TCP sequence numbers and
ephemeral ports. The lwIP generator is not cryptographic; the seeds only make its values
differ between boots. Jetson's UEFI device tree has neither seed, so the EFI stub supplies
one from the firmware's random number protocol instead (#1308).

### API

Declared in `kernel/include/dtb.h`:

| Function | Purpose |
|----------|---------|
| `dtb_parse()` | Check a blob's header and read its reservations and `/chosen` |
| `dtb_validate()` | Check the header only |
| `dtb_get_memreserves()` | The reservation list |
| `dtb_get_chosen()` | Seeds, boot arguments, bootloader details |
| `dtb_get_blob()` | The raw blob, for a driver's own lookups |
| `dtb_get_blob_range()` | Address and size of the blob |
| `dtb_print_info()` | Print the `platform.h` constants and the tree's data to the console, as at boot |

### Shell commands

`dtb` prints two groups: what was read from the device tree (the blob's address and size,
reservations, boot arguments, seed lengths, bootloader version) and the `platform.h`
constants. The boot log prints the same two groups, without the boot arguments. On x86-64
the first group is the RAM end and the CPU count, with their sources.

`dtb-dump` prints the blob as hex between `DTB-START` and `DTB-END` markers. It shows the
tree after the firmware's own changes. To decode a captured serial log on the host:

```bash
awk '/^DTB-START/{f=1;next} /^DTB-END/{f=0} f' capture.txt \
    | tr -d ' \r\n' | xxd -r -p > runtime.dtb
dtc -I dtb -O dts runtime.dtb
```

---

## Adding a Platform

1. **`kernel/include/platform.h`**: add a `PLATFORM_<NAME>` block and extend the default
   guard at the top. The checks at the end of the file require `PLATFORM_NAME`,
   `RAM_BASE`, `UART_BASE` and `GIC_DIST_BASE`; the kernel also needs `RAM_SIZE`,
   `TIMER_IRQ`, `CPU_MAX` and a `UART_TYPE_*`.
2. **Build system**: add the platform to the `PLATFORM` handling in `Makefile`, and to the
   CPU flags, linker script and source selection in `CMakeLists.txt`.
3. **Linker script**: add `kernel/kernel-<name>.ld` with the load address.
4. **Boot code**: add the platform's exception level and interrupt setup to
   `kernel/arch/arm64/boot.S` and `smp_boot.S`.
5. **Console**: reuse a driver or add `kernel/drivers/uart_<name>.c`. A working console is
   the first milestone, because every later step reports through it.
6. **Memory**: map the device ranges in `vmm_setup_platform()` (`kernel/mm/vmm.c`) and the
   usable RAM in `pmm_init()` (`kernel/mm/pmm.c`).
7. **CPUs**: give `init_cpu_map()` (`kernel/sched/smp.c`) the board's MPIDR values.
8. **Devices**: register the network driver, and any others, in `kernel/src/main.c`.
9. **Documentation**: add a column to the matrix above.

A second Tegra234 board is a smaller job:
[jetson-bringup.md](jetson-bringup.md#porting-to-another-tegra234-board).

---

*Last updated: 15 December 2026*
