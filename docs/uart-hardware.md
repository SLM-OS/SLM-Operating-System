# UART Hardware and Console Drivers

This document describes the console UART on each SLM-OS platform: which hardware it is,
what the driver does with it, and the registers involved.

| Platform | UART | Address | Input path | Driver in `kernel/drivers/` |
|----------|------|---------|------------|--------|
| QEMU virt | PL011 | `0x09000000` | Polled | `uart_pl011.c` |
| Raspberry Pi 5 | PL011 in the RP1 chip | `0x1F00030000` | Polled; interrupt handler installed | `uart_rp1.c` |
| Jetson Orin Nano | UARTC, 16550-compatible | `0x0C280000` | TCU mailbox at `0x03C10000` | `uart_tegra.c` |
| x86-64 | COM1, 16550 | I/O port `0x3F8` | Polled | `uart_x86.c` |

All four consoles run at 115200 baud, 8N1. Connecting to a lab board's console:
[lab-operations.md](lab-operations.md#serial-console).

---

## Common Interface

Every driver implements the same low-level functions, declared in `kernel/include/uart.h`.
CMake compiles one driver per platform, so there is no dispatch at run time.

| Function | Purpose |
|----------|---------|
| `uart_init()` | Set the UART up. First call in `kernel_main()` that produces output |
| `uart_putc()` | Write one character, waiting for space |
| `uart_getc()` | Read one character, yielding or sleeping while it waits (`docs/scheduler.md`, "Waiting for Shell Input") |
| `uart_try_getc()` | Read one character, or return -1 at once |
| `uart_irq_init()`, `uart_irq_handler()` | Receive interrupt; Pi 5 only |

Formatted output (`uart_puts()`, `uart_printf()` and their `_unlocked` variants) and the
console lock are shared code in `kernel/src/kprintf.c`.

---

## QEMU virt: PL011

`uart_init()` sets the divisors for a 24 MHz clock (IBRD 13, FBRD 1), selects 8N1 with
FIFOs on and masks all UART interrupts. Transmit waits on `FR.TXFF`; receive polls
`FR.RXFE`.

### PL011 registers

The Pi 5's RP1 UART has the same register layout.

| Register | Offset | Access | Description |
|----------|--------|--------|-------------|
| DR | 0x000 | RW | Data |
| RSR/ECR | 0x004 | RW | Receive status / error clear |
| FR | 0x018 | RO | Flags |
| ILPR | 0x020 | RW | IrDA low-power counter |
| IBRD | 0x024 | RW | Integer baud rate divisor |
| FBRD | 0x028 | RW | Fractional baud rate divisor |
| LCR_H | 0x02C | RW | Line control |
| CR | 0x030 | RW | Control |
| IFLS | 0x034 | RW | Interrupt FIFO level select |
| IMSC | 0x038 | RW | Interrupt mask set/clear |
| RIS | 0x03C | RO | Raw interrupt status |
| MIS | 0x040 | RO | Masked interrupt status |
| ICR | 0x044 | WO | Interrupt clear |
| DMACR | 0x048 | RW | DMA control |

**DR (0x000)**

| Bits | Field | Description |
|------|-------|-------------|
| 7:0 | DATA | Transmit/receive data |
| 8 | FE | Framing error (read) |
| 9 | PE | Parity error (read) |
| 10 | BE | Break error (read) |
| 11 | OE | Overrun error (read) |

**FR (0x018)**

| Bits | Field | Description |
|------|-------|-------------|
| 0 | CTS | Clear to send |
| 3 | BUSY | Transmitting |
| 4 | RXFE | Receive FIFO empty |
| 5 | TXFF | Transmit FIFO full |
| 6 | RXFF | Receive FIFO full |
| 7 | TXFE | Transmit FIFO empty |

**LCR_H (0x02C)**

| Bits | Field | Description |
|------|-------|-------------|
| 0 | BRK | Send break |
| 1 | PEN | Parity enable |
| 2 | EPS | Even parity select |
| 3 | STP2 | Two stop bits |
| 4 | FEN | FIFO enable |
| 6:5 | WLEN | Word length: 00=5, 01=6, 10=7, 11=8 bits |
| 7 | SPS | Stick parity select |

**CR (0x030)**

| Bits | Field | Description |
|------|-------|-------------|
| 0 | UARTEN | UART enable |
| 7 | LBE | Loopback enable |
| 8 | TXE | Transmit enable |
| 9 | RXE | Receive enable |
| 11 | RTS | Request to send |
| 14 | RTSEn | RTS hardware flow control |
| 15 | CTSEn | CTS hardware flow control |

Reference: [ARM PL011 Technical Reference Manual](https://developer.arm.com/documentation/ddi0183/latest/).

---

## Raspberry Pi 5: RP1 UART0

The Pi 5's GPIO pins and UARTs are in the RP1 chip, which the BCM2712 reaches over PCIe.
The processor sees RP1 peripherals at `0x1F00000000` plus their offset; RP1's own
documentation uses `0x40000000` plus the same offset.

| Block | Processor address | RP1 address |
|-------|-------------------|-------------|
| UART0 | `0x1F00030000` | `0x40030000` |
| GPIO control (IO_BANK0) | `0x1F000D0000` | `0x400D0000` |
| GPIO direct access (RIO) | `0x1F000E0000` | `0x400E0000` |
| GPIO pads | `0x1F000F0000` | `0x400F0000` |

The firmware must leave the PCIe link up, which needs `pciex4_reset=0` and
`uart_2ndstage=1` in `config.txt`. Without them the UART is unreachable.

### Pins

| Header pin | Signal |
|------------|--------|
| 6 | GND |
| 8 | GPIO14, TXD from the board |
| 10 | GPIO15, RXD to the board |

The signals are 3.3 V.

### Pin configuration

| Register | Address | Value written | Meaning |
|----------|---------|---------------|---------|
| GPIO14 pad | `0x1F000F003C` | `0x56` | Output enabled, input buffer on |
| GPIO14 CTRL | `0x1F000D0074` | function 4 | UART TXD |
| GPIO15 pad | `0x1F000F0040` | `0xDA` | Input buffer on, output disabled, pull-up, Schmitt trigger |
| GPIO15 CTRL | `0x1F000D007C` | function 5, then 4 | SYS_RIO, then UART RXD |

The two-step write for GPIO15 matters. Selecting the UART function directly does not
reliably enable the receive path. The driver selects SYS_RIO (function 5), spins for 1000
loop iterations, then selects UART (function 4). The count was found by experiment, and no
RP1 document describes the behaviour. A timed delay is not available because
`uart_init()` runs before `timer_init()`.

### Driver

`uart_init()` waits for the transmitter to go idle, disables the UART, clears its
interrupts, configures the pins, sets the divisors for a 50 MHz clock (IBRD 27, FBRD 8)
and enables the UART with 8N1 and FIFOs on.

- **Transmit** waits while `FR.TXFF` is set, with a bounded number of polls, so a dead
  link cannot hang the kernel.
- **Receive** takes characters from a 256-byte ring buffer if the interrupt handler put
  any there, and otherwise polls `FR.RXFE`. Polling is the path that works in practice:
  the RP1 interrupt block does not raise an interrupt for new characters, as the comment
  in `uart_getc()` records. `uart_irq_init()` still programs the route
  (RP1 MSI-X vector 25, GIC interrupt 185).

---

## Jetson Orin Nano: UARTC and the TCU

Output and input take different paths.

- **Output** goes to UARTC, a 16550-compatible UART with registers 4 bytes apart.
  `uart_putc()` polls `LSR.THRE` and writes `THR`.
- **Input** arrives through the Tegra Combined UART (TCU). Firmware on the SPE, a small
  always-on processor, owns the receive side and passes typed bytes to the CPU in a
  mailbox register at `0x03C10000`. Bit 31 marks a full mailbox, bits 25:24 give the byte
  count (1 to 3), and the low 24 bits hold the bytes.

`uart_init()` writes no UART registers (`UART_INIT_MODE` 3). UEFI leaves UARTC clocked and
set to 115200 baud, and the driver keeps that configuration.

The UART on the 40-pin header, UARTA at `0x03100000`, cannot be used: the SoC's bus
firewall blocks it, also at EL2. The wiring of the working console and more on the mailbox
are in [jetson-boot.md](jetson-boot.md#serial-console).

### Barrier before LSR reads

The driver issues `dsb sy` before every `LSR` read. Without it a read could return stale
status, which overran the transmit FIFO and garbled the console. New code that polls `LSR`
needs the same barrier.

### 16550 registers

On Jetson the offsets are as shown. On x86-64 the same registers are one I/O port apart,
so divide the offset by 4.

| Register | Offset | Access | Description |
|----------|--------|--------|-------------|
| THR | 0x000 | WO | Transmit holding |
| RBR | 0x000 | RO | Receive buffer |
| DLL | 0x000 | RW | Divisor latch low (DLAB=1) |
| IER | 0x004 | RW | Interrupt enable |
| DLH | 0x004 | RW | Divisor latch high (DLAB=1) |
| IIR | 0x008 | RO | Interrupt identification |
| FCR | 0x008 | WO | FIFO control |
| LCR | 0x00C | RW | Line control |
| MCR | 0x010 | RW | Modem control |
| LSR | 0x014 | RO | Line status |
| MSR | 0x018 | RO | Modem status |
| SPR | 0x01C | RW | Scratch |

**LSR (0x014)**

| Bits | Field | Description |
|------|-------|-------------|
| 0 | DR | Data ready |
| 1 | OE | Overrun error |
| 2 | PE | Parity error |
| 3 | FE | Framing error |
| 4 | BI | Break interrupt |
| 5 | THRE | Transmit holding register empty |
| 6 | TEMT | Transmitter empty |
| 7 | FIFOE | FIFO error |

**LCR (0x00C)**

| Bits | Field | Description |
|------|-------|-------------|
| 1:0 | WLS | Word length: 00=5, 01=6, 10=7, 11=8 bits |
| 2 | STB | Stop bits: 0=1, 1=1.5 or 2 |
| 3 | PEN | Parity enable |
| 4 | EPS | Even parity select |
| 5 | SP | Stick parity |
| 6 | SB | Set break |
| 7 | DLAB | Divisor latch access |

**FCR (0x008)**

| Bits | Field | Description |
|------|-------|-------------|
| 0 | FIFOE | FIFO enable |
| 1 | RFIFOR | Receive FIFO reset |
| 2 | XFIFOR | Transmit FIFO reset |
| 3 | DMAM | DMA mode select |
| 5:4 | TET | Transmit trigger level |
| 7:6 | RT | Receive trigger level |

Reference: [TL16C550C datasheet](https://www.ti.com/lit/ds/symlink/tl16c550c.pdf).

---

## x86-64: COM1

`uart_x86.c` drives COM1 with port I/O. `uart_init()` sets divisor 1 (115200 baud), 8N1
(LCR `0x03`), and FIFOs on and cleared (FCR `0xC7`). Both directions are polled through
`LSR`. The 32-bit boot trampoline programs the same port earlier, so boot errors before
`uart_init()` are visible too.

---

*Last updated: 15 December 2026*
