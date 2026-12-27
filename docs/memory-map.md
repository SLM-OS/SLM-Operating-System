# Memory Map

Physical memory layout on each supported platform, and the physical memory
manager (PMM) that allocates from it. Virtual addresses, page tables and
attributes are in [`mmu.md`](mmu.md).

The layout is fixed at compile time: `kernel/include/platform.h` holds the
addresses, and `pmm_init()` in `kernel/mm/pmm.c` holds the RAM regions. The
device tree does not describe RAM to SLM-OS; it supplies only firmware
reservations (see [What the PMM never hands out](#what-the-pmm-never-hands-out)).
On x86-64 the end of RAM comes from the Multiboot2 memory map.

---

## Summary

| | QEMU virt | Jetson Orin Nano | Raspberry Pi 5 | x86-64 |
|---|---|---|---|---|
| `RAM_BASE` | `0x40000000` | `0x80000000` | `0x0` | `0x00200000` |
| `RAM_SIZE` | 1 GB | 8 GB (address range, with holes) | 4 GB | 20 GB (upper limit) |
| Kernel link address | `0x40000000` | `0x80000000` | `0x80000` | `0x100000` |
| RAM regions given to the PMM | 1 | 4 | 1 | one per usable range in the memory map |
| Non-cacheable DMA block | none | `0xBDE00000`, 2 MB | `0xFFE00000`, 2 MB | none |
| Console | PL011 `0x09000000` | UARTC `0x0C280000` | RP1 UART0 `0x1F00030000` | COM1, port `0x3F8` |
| Interrupt controller | GICv2 `0x08000000` | GICv3 `0x0F400000` | GIC-400 `0x107FFF9000` | LAPIC `0xFEE00000` + IOAPIC |

The x86-64 link address is for the GRUB image. The lab-only kexec builds
link elsewhere (`kernel/kernel-x86_64-kexec.ld`,
`kernel/kernel-x86_64-bzimage.ld`).

### Kernel image and heap start

On every platform the PMM's range starts at `__kernel_end`, rounded up to a
page. On ARM64 the linker script (`kernel/kernel.ld`,
`kernel/kernel-jetson.ld`, `kernel/kernel-raspi5.ld`) places, in order: the
64 KB header area with the PE/COFF and arm64 `Image` headers, `.text`,
`.rodata`, the page-aligned `.text.user` section (the built-in EL0 code),
`.data`, `.bss` and the 16 KB boot stack. `__kernel_end` is aligned to 64 KB.

---

## QEMU virt

```
0x00000000 ┌─────────────────────────────────────┐
           │  Flash (not used)                   │
0x08000000 ├─────────────────────────────────────┤
           │  GICv2 distributor                  │
0x08010000 ├─────────────────────────────────────┤
           │  GICv2 CPU interface                │
0x09000000 ├─────────────────────────────────────┤
           │  PL011 UART                         │
0x0A000000 ├─────────────────────────────────────┤
           │  virtio MMIO devices                │
0x10000000 ├─────────────────────────────────────┤
           │  PCIe low MMIO (endpoint BARs)      │
0x3F000000 ├─────────────────────────────────────┤
           │  not mapped                         │
0x40000000 ├─────────────────────────────────────┤
           │  RAM, 1 GB: kernel image, then heap │
0x80000000 └─────────────────────────────────────┘

0x4010000000  PCIe ECAM, 256 MB (physical; the kernel maps it at
              0x3FD0000000, QEMU_ECAM_KVA, below the user window: #1673)
```

`make run` and `make test` start QEMU with `QEMU_MEMORY` (1 GB) of RAM,
which matches `RAM_SIZE`. Nothing reads the real size, so a QEMU started by
hand must have at least that much.

---

## Jetson Orin Nano

The board has 8 GB of DRAM from `0x80000000`. SLM-OS uses the parts below
`0x240000000` that firmware leaves alone.

```
0x080000000 ┌────────────────────────────────────┐
            │  Kernel image                      │
__kernel_end├────────────────────────────────────┤
            │  PMM region 1                      │
0x0A1000000 ├────────────────────────────────────┤
            │  Camera frame buffer, 4 MB         │
0x0A1400000 ├────────────────────────────────────┤
            │  PMM region 2                      │
0x0BDE00000 ├────────────────────────────────────┤
            │  Non-cacheable DMA block, 2 MB     │
0x0BE000000 ├────────────────────────────────────┤
            │  OP-TEE carveout, 64 MB, unmapped  │
0x0C2000000 ├────────────────────────────────────┤
            │  PMM region 3                      │
0x0FFFE0000 ├────────────────────────────────────┤
            │  Mapped, not given to the PMM      │
0x100000000 ├────────────────────────────────────┤
            │  PMM region 4, 5 GB                │
0x240000000 ├────────────────────────────────────┤
            │  Not used (firmware reservations,  │
            │  the UEFI device tree blob)        │
0x280000000 └────────────────────────────────────┘
```

- **OP-TEE carveout** (`0xBE000000`-`0xC1FFFFFF`): secure-world memory. It is
  not in the page tables and not in the PMM.
- **Camera frame buffer**: fixed by `kernel/include/camrtc_layout.h`, because
  the camera coprocessor (RCE) can reach only `0xA0000000`-`0xBFFFFFFF`.
- **Upper limit `0x240000000`**: firmware keeps reserved ranges above it, so
  `pmm_init()` stops there.
- **Device tree blob**: UEFI leaves it above `0x240000000`
  (`0x2679DF000` was seen on jetson-nano-2). `vmm_map_firmware_dtb()` in
  `kernel/mm/vmm.c` maps it read-only.
- **GPU memory**: there is no GPU carveout. The GA10B driver
  (`kernel/gpu/nvidia/`) uses ordinary DRAM pages from the PMM.

### Peripherals

| Block | Address | Notes |
|---|---|---|
| Watchdog | `0x02190000` | disabled early in boot |
| GPIO main / AON | `0x02210000` / `0x0C2F1000` | |
| UARTA | `0x03100000` | 40-pin header; blocked by the CBB firewall |
| Camera I2C (I2C3) | `0x03180000` | powered by its cold bring-up |
| Fan PWM / tachometer | `0x032A0000` / `0x039C0000` | |
| XUSB pad control, XHCI | `0x03520000`, `0x03600000` | powered by the XUSB cold bring-up |
| Fuses | `0x03810000` | |
| TCU mailbox | `0x03C10000` | console input |
| UARTC | `0x0C280000` | console output |
| CCPLEX control | `0x0E000000` | per-core CPU frequency requests |
| GICD / GICR | `0x0F400000` / `0x0F440000` | GICv3 |
| RCE mailbox (HSP) | `0x0B950000` | camera coprocessor |
| PCIe C8 APPL / CFG | `0x140A0000` / `0x2A000000` | onboard Ethernet root port |
| NVCSI | `0x15A00000` | RCE only |
| GPU BAR0 | `0x17000000` | GA10B, 16 MB |
| BPMP IVC channels | `0x40070000`, `0x40071000` | in SYSRAM |
| RTL8168 BAR window | `0x3528000000` | onboard Ethernet |

Some of these blocks have no power after ExitBootServices, and touching one
then stops the board. Each driver powers its block first; see
[`jetson-bringup.md`](jetson-bringup.md#cold-bring-up-at-a-glance).

---

## Raspberry Pi 5

```
0x00000000 ┌─────────────────────────────────────┐
           │  Firmware area, below the kernel    │
0x00080000 ├─────────────────────────────────────┤
           │  Kernel image                       │
           ├─────────────────────────────────────┤
           │  PMM region (firmware reservations  │
           │  and the device tree carved out)    │
0xFFE00000 ├─────────────────────────────────────┤
           │  Non-cacheable DMA block, 2 MB      │
0x100000000└─────────────────────────────────────┘
```

`RAM_SIZE` is 4 GB, so an 8 GB board runs with 4 GB. Because RAM starts at
physical address 0, the PMM marks failure internally with `PMM_ALLOC_FAIL`
(-1), not 0.

### Peripherals

| Block | Address | Notes |
|---|---|---|
| PCIe root complex (RP1) | `0x1000120000` | |
| MSI controller (MIP0) | `0x1000130000` | |
| EMMC2 (SD card) | `0x1000FFF000` | |
| VideoCore mailbox | `0x107C013880` | |
| AON GPIO | `0x107D517C00` | SD card power and voltage |
| GIC-400 distributor / CPU interface | `0x107FFF9000` / `0x107FFFA000` | |
| PCIe x1 window (AI HAT+) | `0x1B80000000` | mapped when an endpoint BAR is mapped |
| RP1 UART0 | `0x1F00030000` | console |
| RP1 Ethernet (MACB) | `0x1F00100000` | |
| RP1 interrupt controller | `0x1F00108000` | |
| RP1 MSI-X table | `0x1F00410000` | |

---

## x86-64

```
0x00000000 ┌─────────────────────────────────────┐
           │  Low memory (AP trampoline, BIOS)   │
0x00100000 ├─────────────────────────────────────┤
           │  Kernel image                       │
           ├─────────────────────────────────────┤
           │  PMM regions (usable ranges only)   │
RAM end    └─────────────────────────────────────┘
```

`vmm_init()` in `kernel/arch/x86_64/platform_x86.c` sets
`x86_detected_ram_end` to the end of the highest usable region in the
Multiboot2 memory map, capped at 20 GB. `pmm_init()` then adds each usable
(type 1) range between `__kernel_end` and that address as its own region
(`kernel/arch/x86_64/x86_memmap.c`, #1553). Reserved entries and gaps, such
as ACPI tables and the device window below 4 GB, are never added, and the
page totals leave them out. At most 128 regions are used; past that the
smallest are dropped with a warning. A boot without a memory map (the bzImage
entry) assumes about 1 GB of RAM. `make test-x86-memmap PLATFORM=X86_64`
checks guests with RAM above 4 GB. Firmware then puts 64-bit PCI BARs above the
identity map, where `pci_map_bar()` maps them
([`mmu.md`](mmu.md#x86-64-paging), #1564).

---

## What the PMM never hands out

`pmm_init()` adds each region through `pmm_add_region_split()`, which first
removes the ranges that `pmm_collect_reserves()` returns:

| Reservation | Source | Platforms |
|---|---|---|
| Firmware memory reservations | the device tree's reserve map and the root node's `memreserve` property (`dtb_get_memreserves()`) | any boot with a device tree; on Pi 5 it holds the VideoCore's shared memory |
| The device tree blob | `dtb_get_blob_range()` (#1244) | any boot that parsed a blob |
| Model files loaded by the EFI stub | `boot_models_reserve()` in `kernel/src/boot_models.c`, through `pmm_user_reserve_add()` ([ADR 0002](adr/0002-uefi-model-delivery.md)) | UEFI boots |

On a Pi 5 boot where firmware passes no device tree pointer, the blob found
by the memory scan is not parsed, so it is not reserved (#1277).

### Non-cacheable DMA block

Pi 5 and Jetson keep one 2 MB block mapped Normal Non-Cacheable for devices
that do not snoop the CPU caches. `kernel/include/ncmem.h` gives its address,
and `ncmem_alloc()` hands out pieces that are never freed. Users are the xHCI
rings, the Ethernet drivers, the USB bounce buffers, the camera channel and
the Pi 5 interrupt diagnostics. State shared between CPUs does not belong
there ([ADR 0007](adr/0007-cross-cpu-coherency.md)).

---

## Physical memory manager

`kernel/mm/pmm.c` is a buddy allocator with 4 KB pages.

- **Orders 0 to 19** (`PMM_MAX_ORDER`): blocks from 4 KB to 2 GB.
- **Allocation:** `pmm_alloc_pages(n)` rounds `n` up to a power of two, takes
  the first non-empty list of that order or above, and splits the block down.
- **Free:** `pmm_free_pages(addr, n)` merges the block with its buddy for as
  long as the buddy is one free block of the same order.
- **Buddy address:** `block_addr ^ (PAGE_SIZE << order)`.
- **Alignment:** a block of order *k* is aligned to its own size, so there is
  no separate aligned-allocation call.
- **Locking:** one IRQ-saving spinlock, `pmm_lock`. It becomes a real
  cross-CPU lock when `vmm_init()` sets `spinlock_hw_enabled`; before that
  only the boot CPU runs.

`pmm_init()` runs after `vmm_init()` on every platform. The free-list links
are stored in the free blocks: on ARM64 they must be written through the
caches, and on x86-64 the RAM above 4 GB must be mapped first.

Boot then takes its large blocks from the PMM: the Rust heap (`RUST_HEAP_MB`)
and the model weight and workspace pools (`MODEL_MEM_WEIGHT_MB`,
`MODEL_MEM_WORKSPACE_MB`). Sizes per platform are in `kernel/include/config.h`
and [`fact-sheets/memory.md`](fact-sheets/memory.md); the pools themselves are
described in [`model-memory.md`](model-memory.md).

### Free-list consistency rules (#1207)

`block_state[]` holds one byte per page. Every page of a free block is "not
allocated", and the first page of a block on a free list carries
`BLOCK_FREE_HEAD | order`, written only by `free_list_add` and cleared by
`free_list_remove` / `free_list_pop`.

- **A merge needs one buddy block of exactly that order.** `is_buddy_free`
  compares the buddy's first page with `BLOCK_FREE_HEAD | order`. It used
  to test that every page of the buddy range was free, which is also true
  of two smaller free blocks lying side by side; merging with such a range
  unlinked a block from a list it was not on, counted that list down (an
  underflow at zero) and left the rest of the range listed inside the
  merged block. A later allocation then found a non-zero count over an
  empty list, split from the failure sentinel and wrote `block_state[]`
  far outside the array.
- **A free must cover allocated pages only.** `pmm_free_pages` rejects a
  range whose first page is free (double free, WARN) and a range that
  holds a free page further in (ERROR): an over-sized count, or a free
  after part of the block was already freed. Freeing part of an allocated
  block is allowed; the rest stays allocated.
- **A page the allocator was never given can't be freed.** Holes between RAM
  regions, firmware and user reserves and the DTB blob keep the state
  `BLOCK_RESERVED` that `pmm_init` gives every page before it adds the
  regions, and a free that touches one is rejected (ERROR). Before #1574 they
  looked allocated, so a wild free put a hole on a free list.
- **Regions are added in whole pages.** `pmm_add_region` rounds the start
  up and the end down, so a page shared with a reservation is never
  listed.
- **A count without a list stops the kernel by name.** `buddy_alloc`
  panics with `PMM: order N free list is empty but its count is M` instead
  of splitting from the sentinel, `free_list_remove` panics on a zero
  count, and `free_list_pop` panics, after printing the block, when the
  head's next link is NULL with blocks still counted or is not a listed
  block of this order.

`pmm_verify_free_lists()` walks the lists in any build and prints a
`[pmm-verify] FINDING` block with the damaged block's contents
(`docs/testing.md`, "PMM Free-List Verification"); test kernels call it at
every suite boundary and once a second. The `PMM_CHECK=ON` build option
adds per-operation assertions (`docs/testing.md`, "PMM_CHECK").

History: the former Jetson kexec boot also showed listed blocks whose links
read zero, attributed (by inference) to GPU cache lines that Linux left
behind; ADR 0018 removed that path. The rule that stays is that any cleanup
of device state left by an earlier boot stage happens before `pmm_init()`.

### Interface

Declared in `kernel/include/pmm.h`; each call is described in
[`api/kernel.md`](api/kernel.md#physical-memory-manager-pmmh).

```c
void   pmm_init(void);
void  *pmm_alloc_page(void);
void  *pmm_alloc_pages(size_t count);
void  *pmm_alloc_pages_low(size_t count);
void   pmm_free_page(void *page);
void   pmm_free_pages(void *page, size_t count);
size_t pmm_get_free_pages(void);
size_t pmm_get_total_pages(void);
void   pmm_get_stats(struct pmm_stats *stats);
void   pmm_get_buddy_stats(struct pmm_buddy_stats *stats);
int    pmm_user_reserve_add(uint64_t phys, uint64_t size);
```

The shell's `mem` command prints the statistics. Tests are in
`kernel/tests/test_pmm.c`.

---

## References

- [`mmu.md`](mmu.md): page tables and memory attributes
- [`platform-abstraction.md`](platform-abstraction.md): how `platform.h` selects a platform
- [`jetson-boot.md`](jetson-boot.md#memory-map): Jetson address ranges and access at EL2
- [QEMU virt machine source](https://github.com/qemu/qemu/blob/master/hw/arm/virt.c)

---

*Last updated: 15 December 2026*
