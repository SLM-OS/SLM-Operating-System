# Platform Abstraction Strategy

This document defines how SLM-OS handles platform-specific differences to support multiple hardware targets from a single codebase.

---

## Table of Contents

1. [Supported Platforms](#supported-platforms)
2. [Platform-Specific Components](#platform-specific-components)
3. [Abstraction Strategies](#abstraction-strategies)
4. [Device Tree Support](#device-tree-support)
5. [Implementation Approach](#implementation-approach)
6. [Directory Structure](#directory-structure)
7. [Adding a New Platform](#adding-a-new-platform)

---

## Supported Platforms

| Platform | Status | SoC | CPU | RAM | GPU |
|----------|--------|-----|-----|-----|-----|
| QEMU virt | Primary dev | Virtual | Cortex-A76 (emulated) | Configurable | None |
| Jetson Orin Nano | Target | Tegra234 | Cortex-A78AE | 4-8 GB | Ampere |
| Raspberry Pi 5 | Working | BCM2712 | Cortex-A76 | 4-8 GB | VideoCore VII |

---

## Platform-Specific Components

### Component Classification

| Component | Variation Level | Abstraction Strategy |
|-----------|-----------------|----------------------|
| Memory map | High | platform.h defines + DTB memreserves |
| UART | Medium | Compile-time driver selection |
| Interrupt controller | Low | Compile-time (GIC variants similar) |
| Timer | Low | Compile-time (ARM generic timer) |
| Boot sequence | Medium | Platform-specific boot code |
| GPU | Very High | Runtime HAL (future) |

### Detailed Differences

#### Memory Map

| Aspect | QEMU virt | Jetson Orin Nano | Raspberry Pi 5 |
|--------|-----------|------------------|----------------|
| DRAM base | 0x40000000 | 0x80000000 | 0x00000000 |
| DRAM size | Configurable | 4-8 GB | 4-8 GB |
| Peripheral base | 0x08000000 | 0x02000000 | 0x107C000000 |
| GPU carveout | None | 1-2 GB | Shared |
| Reserved regions | Minimal | Many (firmware, TZ) | Some |

#### UART

| Aspect | QEMU virt | Jetson Orin Nano | Raspberry Pi 5 |
|--------|-----------|------------------|----------------|
| Type | PL011 | Tegra186 (NS16550) | RP1 PL011 |
| Base address | 0x09000000 | 0x03100000 | 0x1F00030000 (via RP1) |
| Register layout | ARM standard | 8250-compatible | ARM standard (no flag reads) |
| Driver | uart_pl011.c | uart_tegra.c | uart_rp1.c |
| Notes | - | BPMP clock enable | Requires firmware PCIe init |

#### Interrupt Controller

| Aspect | QEMU virt | Jetson Orin Nano | Raspberry Pi 5 |
|--------|-----------|------------------|----------------|
| Type | GICv2 | GICv3 | GIC-400 (v2) |
| Distributor | 0x08000000 | 0x0F400000 (GICD) | 0x107FFF9000 |
| CPU interface | 0x08010000 | 0x0F440000 (GICR) | 0x107FFFA000 |

---

## Abstraction Strategies

### Strategy 1: Compile-Time Selection

Best for: Components with few variants, hot code paths

```c
// platform.h
#if defined(PLATFORM_QEMU_VIRT) || defined(PLATFORM_RPI5)
    #define UART_TYPE_PL011
#elif defined(PLATFORM_JETSON)
    #define UART_TYPE_NS16550
#endif

// CMakeLists.txt selects appropriate source file
```

**Pros:**
- Zero runtime overhead
- Compiler can optimize fully
- Simple implementation

**Cons:**
- Separate binary per platform
- Can't switch at runtime

**Use for:** UART, timer, interrupt controller, boot code

### Strategy 2: Platform Descriptor (future work — not implemented)

Best for: Configuration data, memory maps

**Status:** There is no `struct platform_info` in tree today. What
the kernel actually does is Strategy 1: memory map and peripheral
addresses are compile-time `#define`s in `kernel/include/platform.h`
(one `#if defined(PLATFORM_*)` block per platform). The DTB parser
fills an `fdt_info_t` (`kernel/include/dtb.h`) at boot, but its
hardware-address fields are parsed and displayed (shell `dtb`
command) rather than consumed by drivers. What the DTB does supply:
the CPU count, memory reservations, `/chosen` entropy and bootargs,
and a few per-device properties drivers read from the raw blob (the
Pi 5 MAC address, xHCI). See [Device Tree Support](#device-tree-support). A dedicated descriptor
struct remains a candidate future shape:

```c
/* Future work — sketch only, not in tree */
struct platform_info {
    const char *name;

    /* Memory layout */
    uintptr_t dram_base;
    size_t    dram_size;
    uintptr_t kernel_base;

    /* Peripherals */
    uintptr_t uart_base;
    uintptr_t gic_dist_base;
    uintptr_t gic_cpu_base;

    /* Reserved regions */
    struct mem_region reserved[16];
    int num_reserved;
};

extern const struct platform_info *platform;
```

**Pros:**
- Clean separation of data
- Easy to populate from device tree later
- Single binary can support multiple platforms (with DTB)

**Cons:**
- Slight runtime overhead for lookups
- Must be initialized early in boot

**Would be used for:** Memory map, peripheral addresses, platform identification

### Strategy 3: Hardware Abstraction Layer (HAL)

Best for: Complex subsystems with vastly different implementations

```c
struct gpu_ops {
    int  (*init)(void);
    void (*shutdown)(void);
    int  (*alloc_memory)(size_t size, void **ptr);
    int  (*submit_inference)(struct model *m, struct tensor *in, struct tensor *out);
};

extern const struct gpu_ops *gpu;
```

**Pros:**
- Maximum flexibility
- Can swap implementations at runtime
- Clean API boundaries

**Cons:**
- Function pointer overhead
- More complex to implement
- Harder to inline/optimize

**Use for:** GPU interface (future), possibly storage drivers

---

## Device Tree Support

SLM-OS includes a minimal Device Tree Blob (DTB) parser that enables runtime hardware discovery. This bridges the gap between compile-time platform selection and fully dynamic configuration.

### Overview

The DTB parser (`kernel/src/dtb.c`) extracts hardware configuration from a Flattened Device Tree passed by the bootloader:

| Property | Source Node | Usage |
|----------|-------------|-------|
| RAM base/size | `/memory@*` | PMM initialization |
| UART base | `/pl011@*`, `/uart@*`, `/serial@*` | Console output |
| UART IRQ | `interrupts` property | Interrupt routing |
| GIC distributor | `/intc@*`, `/gic@*` | Interrupt controller |
| GIC CPU interface | `reg` property (second entry) | Per-CPU interrupt handling |
| CPU count | `/cpus/cpu@*` node count | SMP initialization |
| Timer IRQ | `/timer` `interrupts` property | Scheduler tick |
| Memory reservations | FDT header reserve map + root-node `memreserve` property | PMM excludes reserved ranges from buddy allocator |
| RNG entropy | `/chosen/rng-seed`, `/chosen/kaslr-seed` | Mixed into lwIP RNG state at boot |
| Bootloader version | `/chosen/bootloader/{version, capabilities, build-timestamp, update-timestamp}` | Diagnostic display in `dtb` shell output |

**Memory reservations:** Two encodings are supported because firmware
in the wild uses both:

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

**The DTB blob itself (#1244).** Neither encoding covers the blob that
carries it, and the loader decides where the blob sits: Pi 5 firmware
puts it in low RAM (inside the heap), and UEFI leaves it above the
managed RAM (kexec-tools, on the Jetson kexec path removed in ADR 0018,
put it in the first free pages after the kernel image). QEMU's `-kernel` ELF load hands SLM-OS
no DTB, so there is nothing to reserve there. The PMM appends the blob's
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

**RNG entropy:** Pi firmware supplies up to ~80 bytes per boot via
`/chosen/{rng-seed, kaslr-seed}`. `dtb_parse` copies them into a
static `dtb_chosen_t`; `kernel_main` calls `lwip_rand_seed()`
(`kernel/net/sys_arch.c`) to fold them into the LCG state used for
TCP ISN and ephemeral-port choices. The underlying RNG is still
non-cryptographic; this just removes the constant-seed leak so values
vary across reboots.

### Boot Flow

```
┌─────────────────────────────────────────────────────────────────────┐
│  Bootloader/QEMU                                                    │
│  └── Passes DTB address in x0 register                              │
├─────────────────────────────────────────────────────────────────────┤
│  boot.S                                                             │
│  └── Preserves x0 → x19, passes to kernel_main(dtb)                 │
├─────────────────────────────────────────────────────────────────────┤
│  kernel_main()                                                      │
│  └── Calls dtb_parse(dtb, &fdt_info)                                │
│      ├── Success: Uses parsed values                                │
│      └── Failure: Falls back to platform.h defaults                 │
└─────────────────────────────────────────────────────────────────────┘
```

### API

```c
/* Parse DTB and extract platform info */
int dtb_parse(const void *dtb, fdt_info_t *info);

/* Get globally parsed info (after boot) */
const fdt_info_t *dtb_get_info(void);

/* Validate DTB header only */
int dtb_validate(const void *dtb);

/* Print parsed info (debug) */
void dtb_print_info(const fdt_info_t *info);

/* Get firmware-supplied /memreserve/ entries (header + root property) */
int dtb_get_memreserves(dtb_memreserve_t *out, int max);

/* Get /chosen entropy + bootloader metadata */
const dtb_chosen_t *dtb_get_chosen(void);

/* Raw blob pointer for ad-hoc fdt_init lookups by drivers */
const void *dtb_get_blob(void);
```

### Fallback Behavior

If DTB parsing fails (NULL pointer, invalid magic, unsupported version), the system falls back to compile-time defaults from `platform.h`. This ensures the kernel boots reliably even without a valid DTB.

Current status:
- **QEMU ELF boot**: DTB pointer is NULL (QEMU behavior with `-kernel` and ELF files)
- **Real hardware**: Bootloaders (U-Boot, UEFI) pass valid DTB pointer
- **Fallback**: `platform.h` values used when parsing fails

### Shell Commands

`dtb` displays the parsed platform configuration including the
firmware-supplied side-band info (memreserve list, bootloader version,
entropy lengths) when present:

```
slmos> dtb
Device Tree Info:
  Valid:     yes
  RAM:       0x0 - 0x100000000 (4096 MB)
  ...
  /memreserve/:
    [0] 0x3fc00000 + 0x400000
  Bootloader:
    version:      2682625908f5585e5f4832bb82e74e7d757ec48f
    capabilities: 0x7f
    build-ts:     0x66f16700
  Firmware entropy: rng-seed=64 B, kaslr-seed=8 B
```

`dtb-dump` prints the runtime (post-firmware-fixup) DTB as a hex
stream between `DTB-START` and `DTB-END` markers. Useful for triaging
DTB-related behavior — capture serial output, then on the host:

```bash
awk '/^DTB-START/{f=1;next} /^DTB-END/{f=0} f' capture.txt \
    | tr -d ' \r\n' | xxd -r -p > runtime.dtb
dtc -I dtb -O dts runtime.dtb
```

### Future Work

Once hardware testing confirms DTB parsing works on real hardware:
1. Remove hardcoded values from `platform.h`
2. Make `fdt_info_t` the single source of truth for platform configuration
3. Add more property extraction (I2C, SPI, GPIO for Jetson peripherals)

---

## Implementation Approach

### Current: Compile-Time Selection (+ DTB for CPU count, memreserves, /chosen)

```
kernel/
├── include/
│   └── platform.h          # Platform detection + per-platform #define blocks
├── drivers/                # UART/GIC/timer flat files — build selects per platform
│   ├── uart_pl011.c        # PL011 (QEMU virt)
│   ├── uart_rp1.c          # RP1 PL011 (Pi 5)
│   ├── uart_tegra.c        # Tegra NS16550 (Jetson)
│   └── uart_x86.c          # 16550 I/O-port (x86-64)
└── src/
    └── dtb.c               # DTB parser → fdt_info_t, memreserves, /chosen
```

Build system selects platform (values match the `#ifdef` names):
```bash
make PLATFORM=QEMU_VIRT         # Default
make PLATFORM=JETSON_ORIN_NANO  # Jetson build
make PLATFORM=RASPI5            # Raspberry Pi 5 build
make PLATFORM=X86_64            # x86-64 build
```

### Future: Hybrid Approach

1. **Platform descriptor** for memory map and addresses (not implemented — see Strategy 2)
2. **Compile-time selection** for core drivers (UART, GIC, timer)
3. **HAL with function pointers** for GPU subsystem

---

## Directory Structure

The platform-relevant parts of the tree as they exist today (there
is no `kernel/platform/` directory; UART/GIC/timer drivers are flat
files in `kernel/drivers/`, while subsystem drivers like `bpmp/`,
`i2c/`, `camera/`, `usb/` have their own subdirs there):

```
kernel/
├── include/
│   ├── platform.h          # Platform selection + per-platform hardware defines
│   ├── dtb.h               # fdt_info_t + DTB parser API
│   ├── uart.h              # UART interface
│   └── gic.h               # GIC interface
│
├── src/
│   └── dtb.c               # DTB parser (fills fdt_info_t at boot)
│
├── drivers/                # UART/GIC/timer flat files — build selects per platform
│   ├── uart_pl011.c        # PL011 (QEMU virt)
│   ├── uart_rp1.c          # RP1 PL011 (Pi 5)
│   ├── uart_tegra.c        # Tegra NS16550 (Jetson)
│   ├── uart_x86.c          # 16550 I/O-port (x86-64)
│   ├── gic.c               # GIC driver (GICv2 + GICv3, ARM64 only)
│   └── timer.c             # ARM generic timer (ARM64 only)
│
└── gpu/                    # GPU HAL
    ├── gpu.c               # Driver registration, dispatch
    ├── cache.c             # ARM64 cache maintenance
    ├── gpu_nvidia.c        # Jetson GPU driver
    └── gpu_stub.c          # No-op for QEMU
```

---

## Adding a New Platform

### Step 1: Add a Platform Block to platform.h

Add a new `#if defined(PLATFORM_NEW)` block to
`kernel/include/platform.h` defining at minimum the values the
sanity checks at the bottom of that file require:

```c
#if defined(PLATFORM_NEW)
#define PLATFORM_NAME       "New Platform"
#define RAM_BASE            0x80000000UL
#define RAM_SIZE            0x100000000UL   /* 4 GB */
#define UART_TYPE_xxx
#define UART_BASE           0x12340000UL
#define GIC_DIST_BASE       /* ... */
#define TIMER_IRQ           30
#define CPU_MAX             4
#endif
```

Also extend the platform-selection default guard at the top of
platform.h with the new `PLATFORM_NEW` macro.

### Step 2: Add Driver (if needed)

If the platform uses a new UART type, implement it flat in the
drivers directory:
- `kernel/drivers/uart_new.c`

### Step 3: Update Build System

Add the platform to the Makefile `PLATFORM` handling and to the
generator expressions in `CMakeLists.txt` that pick per-platform
sources:

```cmake
# CMakeLists.txt — UART driver selection
$<$<STREQUAL:${PLATFORM},NEW>:kernel/drivers/uart_new.c>
```

### Step 4: Update Documentation

- Add to `docs/platform-abstraction.md` (this file)
- Create `docs/platforms/new_platform.md` with specifics

---

## Performance Considerations

### Hot Path Components

These are called frequently and should use compile-time selection:
- UART putc/getc (printf output)
- Interrupt handling
- Timer tick
- Memory allocation (page allocator internals)

### Cold Path Components

These are called rarely and can use indirection:
- Platform initialization
- GPU setup
- Memory map discovery
- Device enumeration

### Guidelines

1. **Default to compile-time selection** unless runtime flexibility is required
2. **Use platform descriptor** for configuration data that doesn't affect hot paths
3. **Reserve HAL/function pointers** for subsystems with fundamentally different implementations (GPU)
4. **Profile before optimizing** — function pointer overhead is often negligible

---

## Decision Record

| Decision | Choice | Rationale |
|----------|--------|-----------|
| Primary abstraction | Compile-time | Zero overhead, platforms are fixed at flash time |
| Memory map storage | platform.h defines + DTB memreserves | Descriptor struct deferred (see Strategy 2) |
| UART abstraction | Compile-time driver selection | Only 2-3 variants, hot path |
| GPU abstraction | HAL with function pointers | Vastly different APIs, complex subsystem |
| Build selection | CMake + Make variable | Standard tooling, easy CI integration |

---

## QEMU vs Jetson: Practical Differences

This section documents runtime differences discovered during development. These affect how the kernel boots and operates on each platform.

### Boot Process

| Aspect | QEMU | Jetson Orin Nano |
|--------|------|------------------|
| Boot method | Direct `-kernel` load | UEFI-direct only (EFI stub, ADR 0018) |
| Kernel format | ELF (`.elf`) or Image (`.bin`) | PE32+ EFI application (`slmos.bin`) |
| DTB source | QEMU-generated | UEFI configuration table |
| DTB in x0 | Only with `.bin` format | No: the EFI stub finds it in the configuration table and hands it to `boot.S` |
| Load address | ELF: fixed at 0x40000000<br>BIN: 2MB-aligned (e.g., 0x40200000) | Runtime-determined by bootloader |

**Key finding:** QEMU's ELF loader (`-kernel foo.elf`) does *not* pass DTB address in x0. Use binary format for DTB testing, or accept platform.h defaults for ELF testing.

### Boot Header

The kernel binary includes a PE/COFF header for UEFI compatibility:

```
Offset 0x00: "MZ" - PE/COFF magic (encoded as ARM64 ccmp instruction)
Offset 0x04: Branch to real_start
Offset 0x38: "ARM\x64" - ARM64 Image magic
Offset 0x3C: PE header offset
```

The `ccmp x18, #0, #0xd, pl` instruction encodes to bytes `4D 5A 40 FA`, providing both:
- Valid ARM64 instruction (harmless conditional compare)
- "MZ" signature at offset 0 for PE/COFF recognition

The PE ImageBase is the link address of `_start`. Firmware that cannot
load the image there (Jetson UEFI never can) loads it elsewhere; the EFI
stub then copies it to the link address after ExitBootServices
(`docs/deploy/jetson-uefi-direct.md`).

### Serial Console

| Aspect | QEMU | Jetson Orin Nano |
|--------|------|------------------|
| Primary UART | PL011 at 0x09000000 | UARTA (NS16550) at 0x03100000 |
| Debug port | `-serial stdio` | UARTC debug UART (CP2102 USB-serial adapter in the lab); RX through the TCU mailbox |
| Clock init | Not needed | BPMP clock enable required |
| IRQ | 33 (SPI 1) | Configured via BPMP |

**Jetson-specific:** UARTA requires BPMP IPC to enable clock before use (and stays blocked by the CBB firewall at EL2). SLM-OS writes UARTC and reads input from the TCU (Tegra Combined UART) HSP mailbox, which the SPE firmware fills. In the lab the console is a CP2102 USB-serial adapter on the lab host, reached through labctl, not the board's USB-C port (`docs/lab-operations.md`, "Serial console"). See `docs/jetson-boot.md` ("Serial Console", "HSP and the TCU mailbox").

### Memory Map

| Region | QEMU virt | Jetson Orin Nano |
|--------|-----------|------------------|
| RAM base | 0x40000000 | 0x80000000 |
| RAM size | Configurable (1GB default) | 4-8 GB (minus carveouts) |
| GIC distributor | 0x08000000 | 0x0F400000 (GICD) |
| GIC redistributor | 0x08010000 | 0x0F440000 (GICR) |
| UART | 0x09000000 (PL011) | 0x03100000 (UARTA) |

### Interrupt Controller

| Aspect | QEMU | Jetson |
|--------|------|--------|
| GIC version | GICv2 | GICv3 |
| Timer IRQ | 30 (virtual timer PPI) | 30 |
| UART IRQ | 33 (SPI 1) | Platform-specific |

QEMU uses GICv2 while Jetson uses GICv3. The GIC driver handles both versions via platform-specific initialization.

### Clock and Power Management

| Aspect | QEMU | Jetson |
|--------|------|--------|
| Clocks | Always on | BPMP-managed |
| Power domains | Not modeled | Must enable via BPMP |
| BPMP IPC | Not needed | Required for UART, GPIO |

Jetson peripherals are clock-gated by default. The BPMP (Boot and Power Management Processor) controls clocks via IPC messages. See `kernel/drivers/bpmp.c`.

### Development Implications

1. **Primary development:** Use QEMU with ELF format for fast iteration
2. **DTB testing:** Use binary format (`slmos.bin`) to get DTB from QEMU
3. **Hardware testing:** Always use binary format (Pi 5 firmware; the Jetson UEFI firmware needs the PE image)
4. **Platform defaults:** `platform.h` values match QEMU virt machine
5. **Jetson bring-up:** Requires serial console via 40-pin header UART

### Makefile Targets

```bash
make run          # Run ELF in QEMU (fast, no DTB)
make test         # Test ELF in QEMU (uses platform defaults)
make PLATFORM=JETSON_ORIN_NANO kernel  # Build for Jetson
```

---

## Raspberry Pi 5: Platform Notes

This section documents Pi 5-specific requirements discovered during bring-up.

### Boot Configuration

Pi 5 requires specific `config.txt` settings for bare-metal UART to work:

```
arm_64bit=1
kernel_address=0x80000
kernel=kernel_2712.img

# Critical: Firmware pre-initializes PCIe/RP1 for bare-metal
pciex4_reset=0
uart_2ndstage=1
os_check=0
```

Without `pciex4_reset=0` and `uart_2ndstage=1`, the firmware resets PCIe after loading the kernel, making RP1 peripherals inaccessible.

### RP1 Southbridge

The Pi 5's GPIO and UART are on the RP1 chip, connected via PCIe:

| Address Range | Contents |
|---------------|----------|
| 0x1F00000000+ | RP1 peripherals (maps to RP1's internal 0x40000000) |
| 0x1F000D0000 | GPIO IO (pin control) |
| 0x1F000E0000 | GPIO RIO (direct GPIO) |
| 0x1F000F0000 | GPIO PADS |
| 0x1F00030000 | UART0 (PL011) |

### Known Limitations

1. **UART flag register:** Reading UART_FR causes data abort. The driver uses blind writes with delay.

2. **Spinlocks before MMU enable:** ARM exclusive monitor operations (LDAXR/STXR) require cacheable memory, which is not available before MMU enable. A runtime flag `spinlock_hw_enabled` (declared in `spinlock.h`, set by `vmm_init()` after MMU enable) gates real atomic locking. Pre-MMU, spinlocks are barrier-only; post-MMU, they use full ldaxr/stxr sequences. SMP is live.

### Serial Console

- **Pins:** GPIO14 (TXD, pin 8), GPIO15 (RXD, pin 10), GND (pin 6)
- **Baud:** 115200, 8N1
- **GPIO FUNCSEL:** 4 (UART function)

### Driver

The driver `uart_rp1.c` uses hardware PL011:
- TX: PL011 flag register polling (TXFF bit)
- RX: PL011 flag register polling (RXFE bit) with GPIO pad config (OD=1, FUNCSEL 5→4)

See `docs/pi5-baremetal-status.md` for full details.

---

*Last updated: 8 December 2026 (Jetson console wiring)*
