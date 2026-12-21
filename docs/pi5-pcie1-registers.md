# Pi 5 external PCIe (`pcie1`) and its MSI controller (MIP1)

How SLM-OS brings up the external PCIe port of the Raspberry Pi 5 and which
registers it uses. The code is `kernel/drivers/pcie/pcie_bcm2712.c`; it follows
the `brcm,bcm2712-pcie` parts of Linux's `pcie-brcmstb.c`.

**The Pi 5 firmware does not train this port, so SLM-OS resets it, programs it
and trains the link itself.** An earlier version of this page said the opposite;
it is [archived](archive/investigations/pi5-pcie1-registers-2026-04.md). The
comment at the top of the driver still says it too, and is out of date.

The driver serves any single card on the connector. Only the AI HAT+ (Hailo-8L)
on pi-5-1 has been used with it, and that work is shelved ([`hailo.md`](hailo.md)).

Line numbers in the source column are those of the cached Linux `rpi-6.6.y` file
`~/slmos-ref/rpi/rpi-linux-pcie-brcmstb.c`.

## 1. The three root complexes

| Node | Base | Used for | MSI controller |
|---|---|---|---|
| `pcie0` | `0x10_00100000` | not used by SLM-OS | — |
| **`pcie1`** | `0x10_00110000` | the external connector, 1 lane | MIP1, `0x10_00131000` |
| `pcie2` | `0x10_00120000` | the RP1 chip (UART, Ethernet, USB, GPIO), 4 lanes | MIP0, `0x10_00130000` |

The firmware trains `pcie2`, and SLM-OS uses that link as it finds it. Never
reset or retrain `pcie2`: the serial console is behind it.

## 2. `pcie1` registers

Offsets are from `0x10_00110000`. The block is `0x9310` bytes long.

### 2.1. Registers the driver writes

| Offset | Linux name | Use in SLM-OS | Source |
|---:|---|---|---|
| `0x0188` | `VENDOR_SPECIFIC_REG1` | little-endian for the inbound window | 42 |
| `0x043C` | `PRIV1_ID_VAL3` | class code, set to PCI bridge (`0x060400`) | 46 |
| `0x1100`-`0x1108` | `MDIO_ADDR`, `WR_DATA`, `RD_DATA` | PLL settings for the 54 MHz clock | 61-63 |
| `0x184C` | `PHY_CTL_15` | power-management clock period, `0x12` | |
| `0x4008` | `MISC_CTRL` | access enable, read errors as `0xFFFFFFFF`, 128-byte bursts, inbound size | 69 |
| `0x400C`+ | `CPU_2_PCIE_MEM_WIN*` | outbound windows (§2.4) | 81-138 |
| `0x402C`, `0x403C` | `RC_BAR1`, `RC_BAR3` | switched off (size field cleared) | 89 |
| `0x4034`, `0x4038` | `RC_BAR2` | inbound window (§2.5) | |
| `0x405C`, `0x40A8` | retry and bus timeouts | about 240 ms and 250 ms, as in Linux (the driver's comment says 57 ms for the second) | |
| `0x4064` | `PCIE_CTRL` | bit 2 releases PERST# (reset to the card) | 110 |
| `0x40A0`, `0x4164`, `0x4168`, `0x416C` | QoS and AXI settings | as Linux sets them for the Pi 5 | |
| `0x40A4`, `0x4170` | `UBUS_CTRL`, read-error value | no bus error when a device does not answer | |
| `0x40B4` | `UBUS_BAR2_CONFIG_REMAP` | bit 0 switches the inbound window on | |
| `0x4304` | `HARD_DEBUG` | PHY power, CLKREQ# off, second PERST# control | |

`0x4304` is specific to the BCM2712; most other Broadcom parts have it at
`0x4204`.

### 2.2. Link status

`0x4068` (`PCIE_STATUS`) is read-only:

| Bit | Meaning |
|---:|---|
| 4 | PHY link up |
| 5 | data link layer active |
| 6 | port state (`PORT_MASK_2712`); shares its bit with "link in L2/L3" |

The link is up only when bits 4 and 5 are both set. With nothing connected the
register reads `0x1e08f` before and after training (pi-5-2).

### 2.3. Configuration space

| Offset | Use |
|---:|---|
| `0x0000`+ | the root port's own configuration space, read and written directly |
| `0x9000` | index: `bus << 20` \| `device << 15` \| `function << 12` |
| `0x8000`-`0x8FFF` | data window for the selected function |

- **The data window is at `0x8000`, not `0x9004`.** Linux's BCM2712 table lists
  `0x9004`, but the function that uses it reads `0x8000`. At `0x9004` only the
  first two words come back right.
- The index and the data access belong together, so the driver holds `cfg_lock`
  around both and reads the index back before the data access.
- Linux warns that an access without a link aborts the CPU. The PCIe core
  therefore asks `link_up()` before it scans the bus.
- 8-bit and 16-bit accesses are made from 32-bit ones.

### 2.4. Outbound windows (CPU to card)

The driver programs both; the addresses are those of Linux's device tree.

| Window | PCIe address | CPU address | Size |
|---|---|---|---:|
| 0, not prefetchable | `0x00_80000000` | `0x1b_80000000` | 2 GB |
| 1, 64-bit prefetchable | `0x04_00000000` | `0x18_00000000` | 14 GB |

The PCIe core gives a card's BARs addresses in window 0. `map_bar` maps them as
device memory, 2 MB at a time, when a driver asks for them. The page table for
window 0 covers its first gigabyte.

The memory base and limit fields of the root port (configuration offset `0x20`)
do not follow the PCI standard on this chip: they hold bits 39:24 of the **CPU**
address, here `0x1b80` and `0x1bff`.

### 2.5. Inbound window (card to RAM)

One 64 GB window: PCIe address `0x10_00000000` is physical address 0. A card
reaches a buffer at physical address `P` at `P + 0x10_00000000`
(`PCIE1_DMA_OFFSET` in `kernel/ai_accel/hailo/hailo_pi5.c`). The size code `0x15`
goes into both `RC_BAR2` and the top bits of `MISC_CTRL`; the two must match.

DMA here does not go through the CPU caches, so a driver must clean and
invalidate its buffers (`kernel/include/cache.h`).

## 3. Interrupt lines of the port itself

The device tree gives `pcie1` the GIC lines (SPIs) 219 to 224:
the four legacy interrupts (219-222), the port's own (223) and an internal MSI
controller (224). It lists 218 (error reporting), 225 (NMI) and 226 (power
management) as unused. SLM-OS uses none of them. Interrupts from a card are meant
to come as MSI through MIP1.

## 4. MIP1, the MSI controller

### 4.1. Registers

Base `0x10_00131000`, `0xC0` bytes. Source:
`~/slmos-ref/rpi/rpi-linux-irq-bcm2712-mip.c`.

| Offset | Name | Use in SLM-OS |
|---:|---|---|
| `0x10` | `INT_CLEARED` | write a bit to acknowledge that vector |
| `0x20` | `INT_CFGL_HOST` | all ones: edge-triggered |
| `0x40` | `INT_MASKL_HOST` | 0: every vector reaches the CPU |
| `0x60` | `INT_MASKL_VPU` | all ones: none reaches the VideoCore |

The registers for vectors 32 to 63 are not touched: MIP1 has 8 vectors.

### 4.2. Vectors and GIC lines

| | Value |
|---|---|
| Vectors | 8, for all functions of the card together |
| GIC line (SPI) of vector N | `247 + 8 + N`: 255 to 262 |
| Interrupt number in SLM-OS | SPI + 32: 287 to 294 |

247 is the device tree's `msi-base-spi` and 8 its `msi-offset`. The comment at the
top of the driver says 247 to 254 and leaves out the offset; the code adds it. The
Hailo driver logged `MSI vector 287 bound` on pi-5-1 for vector 0.

### 4.3. What the card is given

`alloc_msi` writes the card's MSI capability: address `0xFF_FFFFE000`, data = the
vector number. A request takes 1, 2, 4 or 8 vectors, and no more than the card
supports. MSI-X is not implemented (`PCIE_ERR_UNSUPPORTED`).

### 4.4. Delivery has not been shown

**No capture shows an MSI from a card on `pcie1` reaching its handler.** The
records show the vector being bound and the card's MSI capability enabled. The
Hailo driver also polls, so it works without interrupts, and a note in the
archived plan that "MSI fires" was inferred from a wait that ended early.

Two things differ from Linux, and both should be checked first when a card needs
interrupts:

- **Route.** Linux points `RC_BAR1` at MIP1. SLM-OS switches `RC_BAR1` off and
  never writes its remap registers (`0x40AC`, `0x40B0`).
- **Data value.** Linux writes `8 + N` as the MSI data for the line 255 + N.
  SLM-OS writes `N` and listens on the same line.

### 4.5. Initialisation

At the end of `bcm2712_init()`, whether or not the link came up: host mask 0, VPU
mask all ones, edge-triggered, pending bits cleared. A driver then calls
`alloc_msi` and `bind_irq_handler`; a vector can be bound only once. The handler
acknowledges the vector in MIP1 before it calls the driver.

## 5. Reset and link training

`bcm2712_train_link()` runs at every boot, before the bus scan. If the link is
already up it changes nothing.

1. Run the calibration block that all PCIe ports and SATA share (`0x10_00119500`).
2. Reset the bridge: line 43 of the reset controller at `0x10_01504318`. Line 7,
   the reset of the whole block, is left alone.
3. Switch the PHY on and write the PLL values.
4. Set bursts, QoS, inbound and outbound windows, timeouts and class code (§2).
5. Release PERST# in two steps, 100 ms apart, then wait 100 ms more.
6. Wait up to 100 ms for the link.
7. Set the bus numbers, enable the root port, and switch off the power-saving
   state L0s.

The link runs at the speed the two sides agree on: Gen2 x1 with the AI HAT+, the
same as under Linux.

**With nothing connected**, step 6 times out after about 0.3 s in all, and the
boot goes on. It prints one `[ERROR]` line, `pcie1: link training timeout`, which
is a known issue ([#1622](https://github.com/SLM-OS/SLM-Operating-System/issues/1622)):

```
[INFO] pcie1: training link (status=0x1e08f before reset)
[ERROR] ... pcie1: link training timeout after 100 ms (status=0x1e08f)
[INFO] pcie1: link training failed (-3) — pcie1 will stay down
```

## 6. `config.txt`

`pcie1` needs no setting. `dtparam=pciex1` is a parameter for Linux's device
tree; on the September 2024 EEPROM it had no effect on the port, and
`vcgencmd get_config pciex1` called it unknown (pi-5-1, 2026-04-17). A card of
pi-5-2 has the line, `deploy/pi5/config.txt` does not. The driver's hint "check
`dtparam=pciex1` in config.txt", printed when the link is down, is therefore of no
help: check that the HAT and its cable are seated.

`pciex4_reset=0` is about `pcie2` and is required
([Configuration](pi5-baremetal-status.md#configuration)).

## 7. Writing a driver for a card on `pcie1`

1. `pcie_find_device(vendor, device)`; no result means no link or another card.
2. `pcie_enable_bus_master()`, then map the BARs.
3. Give the card bus addresses with the offset of §2.5, and maintain the caches.
4. Poll, or allocate and bind an MSI vector after settling §4.4.

`kernel/ai_accel/hailo/hailo_pi5.c` is the one existing example. The interface is
`kernel/include/pcie.h`.

*Last updated: 21 December 2026*
