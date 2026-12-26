# Raspberry Pi 5 status

What works on the Raspberry Pi 5, how a card is configured, and what is still
broken. Checked against the code on 2026-12-21.

SLM-OS boots to its shell and network on all 4 Cortex-A76 cores, and it runs a
small language model on the CPU. The GPU work is on the Jetson, and the Hailo
NPU work is shelved ([`hailo.md`](hailo.md)). The record of the bring-up, with
the test and benchmark results of April 2026, is
[archived](archive/investigations/pi5-bringup-2026-04.md).

| Measured on pi-5-2 | Value | Source |
|---|---|---|
| SmolLM2-135M decode, three CPU threads (the default) | 85.38 ± 2.28 tok/s, llama.cpp on Pi OS 86.04 ± 0.18: 0.8 to 1.4 % slower, no difference shown; four and five cold boots, active cooler with the fan at full speed, 27 W supply, 2026-12-25 | [`results.md`](results.md#smollm2-135m-on-the-pi-5-against-llamacpp) |
| The same, first token of a 64-token prompt | 785 ± 7 ms, llama.cpp 300.4 ± 0.3 ms ([#1849](https://github.com/SLM-OS/SLM-Operating-System/issues/1849)) | the same |
| SmolLM2-135M decode, one CPU thread | 45.08 ± 0.16 tok/s, llama.cpp 46.26 ± 0.26, under the cooler (2.6 to 2.9 % slower, no difference shown); 44.87 ± 0.44 against 46.45 ± 0.10 on the bare chip (2026-12-24) | the same |
| Power-on to a network login | 16.4 s | [`results.md`](results.md) |
| Context switch | 233.6 ns (2026-12-20) | [ledger](perf/context-switch.md) |

## Hardware setup

- **Board:** Raspberry Pi 5 (BCM2712). SLM-OS uses 4 GB of RAM, also on the
  8 GB board.
- **Serial:** a 3.3 V USB-serial adapter at 115200 8N1 on GPIO14 (pin 8, TX),
  GPIO15 (pin 10, RX) and GND (pin 6).
- **Power:** a 27 W USB-C supply. On a 15 W (5 V / 3 A) charger pi-5-1 reported
  under-voltage and throttling with three threads, the default for language
  models; with such a charger, use `--threads 2`
  ([threads and power supply](#threads-and-power-supply)).
- **Cooling:** SLM-OS has no fan control on the Pi 5
  ([#1859](https://github.com/SLM-OS/SLM-Operating-System/issues/1859)), so an active
  cooler's fan runs at full speed all the time.
- **Lab boards:** pi-5-1 and pi-5-2, both on official 27 W supplies; pi-5-2 has an
  active cooler, pi-5-1 has none. Described in
  [`lab-operations.md`](lab-operations.md#raspberry-pi-5-boards).

## What works

| Feature | State | Notes |
|---|---|---|
| Boot | ✅ | the kernel stays at EL2 with VHE ([ADR 0009](adr/0009-el2-vhe.md)) |
| 4 cores | ✅ | started through PSCI |
| Preemption | ✅ | 100 Hz hardware timer (CNTHP, PPI 26) on every core; the default since #777 ([fact sheet](fact-sheets/preemption.md)) |
| Memory between cores | ✅ | caches are coherent in hardware ([ADR 0007](adr/0007-cross-cpu-coherency.md)); 2 MB at `0xFFE00000` is uncached, for device DMA only |
| Serial console | ✅ | polled in both directions |
| SD card | ✅ | `/mnt/files` keeps its content over a reboot ([evidence](evidence/pi5-files-persistence-1551/README.md)) |
| Ethernet | ⚠️ | DHCP, telnet and small transfers work; bulk traffic collapses (#1425) |
| Language models on the CPU | ✅ | NEON kernels, and 2.4 GHz while a prompt runs ([CPU clock](#cpu-clock)); three threads by default (#1170), with a 27 W supply ([threads and power supply](#threads-and-power-supply)); Qwen2.5-1.5B does not load |
| Kernel update from the shell | ✅ | `kernel stage`, `activate`, `promote` ([`shell.md`](shell.md#kernel-replacement-pi-5)) |
| External PCIe (`pcie1`) | ✅ | SLM-OS trains the link ([registers](pi5-pcie1-registers.md)); only the AI HAT+ was used with it |
| Serial input by interrupt | ⏸️🎫 | parked, #247 ([below](#serial-input-by-interrupt)) |
| Hailo-8L NPU | ⏸️ | shelved, inference never completed ([`hailo.md`](hailo.md)) |

The timer interrupts need no patched firmware since the kernel stays at EL2:
pi-5-2 ran the default build on the firmware's built-in BL31 until 2026-12-08
([capture](evidence/bench-1394/pi5-2-final-72581507.txt)). Its card now loads the
patched TF-A BL31 (`tools/tfa-patches/`) as the armstub.

## Configuration

The `config.txt` and `tryboot.txt` in `deploy/pi5/` are the reference;
[`deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md) copies them to the card. Compare a
card with `deploy/pi5/config.txt` to check it.

### config.txt: required keys

```
arm_64bit=1
kernel_address=0x80000
kernel=kernel_2712.img

pciex4_reset=0
uart_2ndstage=1
os_check=0
```

`pciex4_reset=0` and `uart_2ndstage=1` make the firmware leave the RP1 chip and
its PCIe link (`pcie2`) running. The serial console, Ethernet and USB are behind
that link, and SLM-OS has no code to start it.

### config.txt: recommended keys

The board boots without these. They are in `deploy/pi5/config.txt`:

| Key | Effect | Why |
|---|---|---|
| `armstub=armstub8-2712.bin` | loads that file from partition 1 as the EL3 firmware | It is the patched TF-A BL31. With the line present the file must be there. `make tfa-pi5` builds it, but not as checked in (#1508); `make armstub-pi5` writes a different file to the same path |
| `auto_initramfs=0` | no initramfs | The firmware could otherwise load `initramfs_2712` over the kernel |
| `arm_boost=1` | meant to allow the full CPU clock | **Not needed for it.** pi-5-2's card does not have the line; SLM-OS starts there at 1500 MHz and raises the clock to 2400 MHz itself ([CPU clock](#cpu-clock)). A card with the line has not been read |
| `disable_overscan=1` | no display overscan | cosmetic |

### tryboot.txt: required for `kernel activate`

`tryboot.txt` has the same keys as `config.txt` except `kernel=tryboot.img`. The
firmware loads it instead of `config.txt` for one boot after `kernel activate`
(see `deploy/pi5/README.md`). `kernel activate` refuses a card without a usable
`tryboot.txt` (#1572; [`shell.md`](shell.md#what-kernel-activate-checks)).

**A kernel built before the #1572 fix does not check for the file.** Its
`kernel activate` must not be run on a card without `tryboot.txt`: the firmware
then finds no config to boot from, and the board can stay silent even after cold
power cycles.

Do not add a `[tryboot]` section to `config.txt`. It is not a filter section on
the Pi 5, and with `pieeprom-2024-09-23.bin` it broke the boot.

## CPU clock

The firmware hands over with the ARM clock at 1500 MHz (read on pi-5-2), and
the board's maximum is 2400 MHz. `kernel/sched/cpu_boost.c` asks the firmware
for 2400 MHz, or its reported maximum if that is lower, while an SLM prompt
runs on the CPU, and puts the previous rate back when the last one ends
([#1544](https://github.com/SLM-OS/SLM-Operating-System/issues/1544)). It never
overclocks.

**How it works.** A prompt only registers itself in a small table and wakes the
`cpu_boost` task; that task makes every firmware call. It reads the rate before
raising it and restores that value, not a constant. A prompt that returns
removes its entry. One whose task was killed can't, so the `cpu_boost` task
checks every 500 ms that each registered task still exists (same slot
generation, not terminated), and drops the entry if not. The clock therefore returns at once after a normal end,
an error, `slm stop`, Ctrl-C or a closed connection, and after the shell's
`kill` or Lua's `slm.task_kill`, which stop the prompt before they end its task
(#1636). After a raw `task_kill()` from kernel code it takes about half a
second. A prompt that faults on a secondary CPU takes that CPU down, and the
clock comes back once the CPU supervisor has found the CPU off and ended the
task, within about two seconds of the end of the fault dump.

`reboot`, `shutdown` and `kernel activate` in mid-prompt neither wait for the
prompt nor make a clock call: the reset itself puts the clock back.

- `reboot`: measured on pi-5-2 (2026-12-19, build `d28e7cd0`). `reboot force` was
  given during a prompt with the clock at 2400 MHz. The next boot read 1500 MHz, set and
  measured, and the set rates of all 16 firmware clocks were those of a cold
  boot.
- `shutdown` and `kernel activate`: not measured. By the TF-A source both end in
  the same full chip reset as `reboot` (`rpi3_watchdog_reset` in
  `plat/rpi/common/rpi3_pm.c`), after which the firmware sets the clocks up
  again. That holds for a card with the TF-A armstub, as on pi-5-2; what the
  firmware's built-in BL31 does was not checked.

**Measured on pi-5-2** (2026-12-20,
[evidence](evidence/cpu-clock-1544/README.md)): SmolLM2-135M decodes at
33.70 tok/s instead of 21.34. Ten minutes of decoding on one thread did not
throttle: the clock measured 2400 MHz throughout, and the chip peaked at 71.9 °C,
still rising by 0.2 to 0.4 °C per minute. Idle power afterwards settles where it
does after a decode at 1.5 GHz.

**The clock reading does not show throttling.** On pi-5-1 (2026-12-22,
[preliminary run](evidence/cpu-par-1170/preliminary-pi5/README.md)) `thermal`
read 2400 MHz measured in the same output as `Throttling: 0x50005`
(under-voltage and throttled, now), while each chunk of work with 4 threads took
as long as at 1500 MHz. Only the throttle word tells: a speed figure needs it
read during the run, beside the clock.

The `cpu_boost` task is pinned to CPU 0, which is never powered off, so no
fault on a secondary stops it. If it is killed, the CPU supervisor starts it
again and it continues from the stored state. The supervisor checks once a
second, but runs at low priority on CPU 0: while a normal-priority task keeps
that CPU busy, the check waits, and the clock with it.

**When the firmware refuses.** The prompt runs at the clock the CPU has. A
restore counts only when the clock reads back as the saved rate, and `thermal`
shows `restoring` until then. It is tried again after 500 ms, and the wait
doubles with each failure up to 30 s; a new prompt starts it over. While the
mailbox does not answer at all, each call polls for a second and keeps other
tasks off CPU 0 for that time, up to three seconds in a row.

**What is printed.**

- One `[WARN] cpu_boost:` line when raises start to fail, one when restores
  start to fail, and one when the firmware's maximum is below 2400 MHz. The
  next such line comes only after a success in between.
- One `[WARN] cpu_boost:` line per raise when the firmware holds the CPU back
  (low voltage, capped frequency, heat), with the throttle word and the
  temperature. It is checked every 500 ms while the clock is raised and once
  more before the restore. The requested rate stays as it is.
- The mailbox driver's own `[ERROR] mailbox:` line for every call that gets no
  answer. These are not limited to one: a raise can print two, every try of the
  restore two, and the throttling check one per raise. A buffer whose answer
  never comes stays in use; after eight of them calls fail at once, still with
  a line each. A `cpu_boost` task killed in the middle of a call also costs its
  buffer.

**What it does not cover.**

- Model loading, ONNX inference and prompts on a GPU program run at the normal
  clock.
- A kernel panic or a fault on CPU 0 during a prompt can leave the clock raised
  until the board is reset. A mailbox call is unsafe there: the code that failed
  may hold the mailbox lock, and the call would hang before the fault dump is
  out.
- The rate put back is the one read before the raise. If the firmware was
  throttling at that moment and reported a lowered rate, that rate comes back.
  This has not been seen on a board.
- Firmware throttling still applies, and SLM-OS does not work around it.
  `thermal` shows it: throttling now, and since boot.

**Other clocks rise with it.** The request leaves the firmware's turbo setting
on (`skip_setting_turbo` 0, as Linux does). On pi-5-2 (2026-12-19) the measured
rates of firmware clocks 4, 5, 6, 7, 11 and 12 went from 500 MHz to 910-960 MHz
during a prompt. `mboxclk` shows this only in the measured rate, not in the
configured one. After the restore all clocks were back. The clocks of the SD
card (1) and the UART (2) did not move.

Timing does not depend on the CPU clock: delays, timeouts and the tick use the
54 MHz system counter. The cycle counter does, so `pmu` and the AI scheduler's
cache-miss input (misses per cycle) shift while a prompt runs.

## Threads and power supply

A prompt on the CPU uses three threads by default; `slm launch --threads K`
changes it ([#1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170)).

**Use a 27 W supply, or `--threads 2`, and a cooler for sustained prompts.** All
figures here are with SmolLM2-135M.

- **With an active cooler** (pi-5-2, fan at full speed, 27 W supply, 2026-12-25,
  [evidence](evidence/pi5-cpu-cooler/README.md)) SLM-OS stayed at or below 59.8 °C with
  up to four threads in windows of 70 s, and at or below 62.0 °C in ten minutes with four;
  no throttling was reported. SLM-OS doesn't drive the fan: its control pin (GPIO45) is
  never set up, so the fan runs at full speed and takes about 1 W.
- **Without a cooler** (pi-5-2, bare chip, 27 W supply, 2026-12-24,
  [evidence](evidence/pi5-cpu-final/README.md)) SLM-OS on one thread stayed at
  or below 65.3 °C in 136 s of back-to-back prompts. llama.cpp under
  Raspberry Pi OS slowed down at about 80 °C with two threads and reached the
  firmware's temperature limit (81.8 °C) with four in about a minute. SLM-OS with
  several threads was not run on the bare chip with this supply.
- **On a 15 W (5 V / 3 A) charger** (one boot of a trial image, 2026-12-22,
  [preliminary run](evidence/cpu-par-1170/preliminary-pi5/README.md)) 3 and 4
  threads at 2.4 GHz set under-voltage and throttling (`0x50005`). Three threads
  were still the fastest setting (87.38 tok/s, against 69.79 with two); four were
  slowed to about 67. The kernel with the new default has not been run on such a
  charger.
- **On a 27 W supply** neither was reported with up to 4 threads, also in ten
  minutes of prompts. `thermal` was read between the requests, so this rests on
  its "since boot" bits.

**How to tell:** when the firmware holds the CPU back during a prompt, the
kernel prints one line per clock raise on the console, for example

```
[WARN] cpu_boost: the firmware holds the CPU back during an SLM prompt: under-voltage,throttled (throttle word 0x50005), SoC temperature ...
```

The `Throttling:` line of `thermal` shows the same, now and since boot.

SmolLM2-135M on pi-5-1 with the 27 W supply (2026-12-24, 2.4 GHz,
[evidence](evidence/cpu-par-1170/pi-5-1-27w/README.md)):

| Threads | Decode tok/s as measured, five boots | J per token at the wall, one boot |
|---:|---:|---:|
| 1 | 43.70 ± 0.53 | 0.2513 (one window) |
| 2 | 67.96 ± 0.96 | 0.1941 (one window) |
| 3 | 85.98 ± 0.40 | 0.1778 ± 0.0018 (five windows) |
| 4 | 86.04 ± 1.10 | 0.1876 ± 0.0018 (five windows) |

Three is the default because there the fourth thread gained 0.5 % (with the board
in the same state and without the firmware mailbox delays; as measured there is
no difference), cost about 5 % more energy per token and leaves no CPU free.

## Known problems

| Problem | Issue |
|---|---|
| Bulk Ethernet traffic collapses. Uploads work when paced to 1.5 MB/s with a small send buffer (`SO_SNDBUF` 6144) | #1425 |
| pi-5-1 had no Ethernet link, probably because its cable had been borrowed. The cable is back, and a boot on 2026-12-21 had a link and a DHCP lease; the issue is still open | #1393 |
| pi-5-1 can boot silent after an SDWire switch | #1195 |
| Every boot without a card on `pcie1` prints one `[ERROR]` line; harmless | #1622 |
| `bench smp` does not always place its tasks on every core | #1200 |
| If the firmware passes no device tree pointer, the kernel looks for one in memory but does not use what it finds | #1277 |
| `make tfa-pi5` does not build as checked in | #1508 |

Fast SD cards (SDR104) can fail behind an SDWireC; a slower 29 GB card works. The
older SDWire with a micro-USB plug does not work with the Pi 5.

## Serial port (RP1 UART0)

| UART | Address | Connector | State |
|---|---|---|---|
| RP1 UART0 | `0x1F00030000` | GPIO header, pins 8 and 10 | used |
| BCM2712 UART | `0x107D001000` | 3-pin JST | not used |

The driver, `kernel/drivers/uart_rp1.c`, polls the PL011 flag register. The UART
clock is 50 MHz, so 115200 baud is IBRD 27, FBRD 8.

Receiving needs two settings on GPIO15 that a usual PL011 driver does not make:

- **Pad register `0xDA`, with output disable (OD) set.** With OD clear, the
  output driver disturbs the incoming signal although the status register shows
  it off.
- **Function select 5 first, then 4.** Going from the reset value 31 straight to
  4 (UART) does not reliably connect the receiver.

New tasks start with interrupts masked (`DAIF` = `0x080`), and
`task_entry_trampoline` unmasks them before the task's own code runs. An
interrupt during the first switch into a task once corrupted its registers, which
looked like a broken receiver. The
[archived page](archive/investigations/pi5-bringup-2026-04.md) has that
investigation.

### Serial input by interrupt

Parked (#247). The path is PL011, RP1's MSI-X engine, MIP0, then the GIC. RP1
raised one interrupt after setup and none for later characters. Polling is used
instead. Details:
[`pi5-uart-irq-investigation.md`](archive/investigations/pi5-uart-irq-investigation.md).

## Memory mappings

RAM starts at address 0 and the devices are above 4 GB, unlike on QEMU and the
Jetson. Each L1 entry covers 1 GB:

```
L1[0]    RAM, 2 MB blocks; only the kernel's code is executable
L1[1-2]  RAM, 1 GB blocks (0x40000000-0xBFFFFFFF)
L1[3]    RAM, 2 MB blocks; the last one (0xFFE00000) uncached for device DMA
L1[64]   PCIe controllers and MIP0/MIP1 (0x1000100000), SD (0x1000FFF000), reset controller
L1[65]   GIC (0x107FFF9000), GPIO2 (0x107D517C04), mailbox (0x107C013880)
L1[110]  external PCIe window (0x1B80000000), filled when a card is used
L1[124]  RP1: UART, GPIO, interrupt registers (0x1F00000000)
```

## Build and deploy

```bash
make kernel PLATFORM=RASPI5     # build/kernel/slmos.bin, loaded at 0x80000
```

The image goes onto partition 1 of the card as `kernel_2712.img`.

| Card | Guide |
|---|---|
| Lab board with an SDWire (through labctl only) | [`deploy/pi5-sdwire.md`](deploy/pi5-sdwire.md) |
| New card, or a board without an SDWire | [`deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md) |
| SLM-OS and Raspberry Pi OS on one card | [`pi5-dual-boot-setup.md`](pi5-dual-boot-setup.md) |

### Recovery

If a Pi 5 does not boot, put a kernel that is known to work back on its card:

- **Lab board with an SDWire:** `sdwire_update` through labctl, with the board
  off. The previous kernel is `<kernel>.prev` if the last deploy kept one. A lab
  card is never mounted by hand.
- **Personal bench:** the host-side
  [kernel update](deploy/pi5-sdcard.md#kernel-update), or the
  [revert to Raspberry Pi OS](deploy/pi5-sdcard.md#reverting-to-raspberry-pi-os).

The ACT LED can show life without a serial console: GPIO2 bit 9, data register
`0x107D517C04`, direction register `0x107D517C08` (0 = output).

### EEPROM Firmware Investigation

**Keep the September 2024 EEPROM.** In March 2026 the versions v2025.05.08,
v2025.07.17 and v2025.11.05 were tried. With each, the bootloader printed on the
serial port and SLM-OS then printed nothing, although the LED showed that it ran:
writes to the UART at `0x1F00030000` had no effect. `enable_rp1_uart=1` and
`enable_uart=1` did not help the kernel. The cause is unknown.

## Key files

| File | Purpose |
|---|---|
| `kernel/arch/arm64/boot.S` | entry at EL2, VHE setup |
| `kernel/include/platform.h` | Pi 5 addresses and constants |
| `kernel/drivers/uart_rp1.c` | serial port |
| `kernel/drivers/bcm_mailbox.c` | firmware mailbox: clocks, temperature, throttling |
| `kernel/sched/cpu_boost.c` | CPU clock during prompts |
| `kernel/drivers/pcie/pcie_bcm2712.c` | external PCIe port |
| `deploy/pi5/` | reference `config.txt` and `tryboot.txt` |
| `tools/tfa-patches/` | patches for the TF-A BL31 behind the armstub |

External: [Circle](https://github.com/rsta2/circle), a bare-metal framework used
as a reference, and the
[config.txt documentation](https://www.raspberrypi.com/documentation/computers/config_txt.html).

*Last updated: 25 December 2026*
