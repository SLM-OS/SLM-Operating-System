# Deploying SLM-OS to Raspberry Pi 5 without an SDWire

This guide covers the Pi 5 deploy paths that need no SDWire: writing the
SD card from a development host, updating from a Raspberry Pi OS
maintenance install on the same card, and replacing the kernel from a
running SLM-OS with the firmware's one-shot tryboot. It is also the
first-time provisioning guide for every Pi 5 card, including cards that
then go behind an SDWire ([`pi5-sdwire.md`](pi5-sdwire.md)).

Which lab boards have an SDWire, and what is on each card, is labctl
state (`lab://sbcs`, `sdwire_info`) and
[`../lab-operations.md`](../lab-operations.md), not this guide. The
host-side steps below (`mount`, `cp`, `/dev/sdX`) are for a card in the
developer's own reader. A card in a lab SDWire is never mounted by hand:
it goes through labctl (`sdwire_update`), as CLAUDE.md requires.

---

## When to use this guide

| Scenario | Guide |
|---|---|
| New Pi 5 board, fresh SD card | This guide |
| Pi 5 with an SDWire, iterative kernel updates | [`pi5-sdwire.md`](pi5-sdwire.md) |
| Pi 5 without an SDWire, Pi OS maintenance install reachable | This guide, [Local maintenance update](#local-maintenance-update) |
| SLM-OS and Pi OS on one card with explicit boot selection | [`../pi5-dual-boot-setup.md`](../pi5-dual-boot-setup.md) |
| Moving an existing SLM-OS card between boards | This guide, [Kernel update](#kernel-update) |
| SLM-OS already running with networking | This guide, [In-place update](#in-place-update-from-a-running-slm-os) |

---

## Prerequisites

| Item | Source / Version |
|---|---|
| Development host with an SD card reader | The card shows up as `/dev/mmcblk*` or `/dev/sd*` |
| microSD card | The lab cards are 32 GB; a stock Pi OS Lite image needs a few GB |
| SLM-OS source checkout | `make kernel PLATFORM=RASPI5` succeeds |
| ARM GNU Toolchain | `aarch64-none-elf-gcc` (see [`../setup.md`](../setup.md)) |
| Pi 5 board on the September 2024 EEPROM | The September 2024 build is the only EEPROM firmware known to keep the bare-metal console working; updating to any version after January 2025 breaks RP1 UART access from SLM-OS (v2025.05.08, v2025.07.17 and v2025.11.05 tested). **Do not update the EEPROM.** See [`../pi5-baremetal-status.md`](../pi5-baremetal-status.md) §"EEPROM Firmware Investigation". |
| `armstub8-2712.bin` | The patched TF-A BL31 that `deploy/pi5/config.txt` loads as the EL3 armstub (`armstub=armstub8-2712.bin`). Built by `make tfa-pi5` into `build/armstub/armstub8-2712.bin`; it needs the TF-A git clone that `make tfa-pi5` sets up at `~/slmos-ref/tf-a` (Makefile `tfa-prepare`; patches and background in `tools/tfa-patches/README.md`). **`make armstub-pi5` writes a different file to the same path**: a ~256-byte EL3 stub that replaces TF-A and stops PSCI working (Makefile, "Pi 5 EL3 armstub"). Run `make tfa-pi5` last, or check that the file is about 32 KB, before copying it. |
| USB-to-serial adapter (3.3 V) | Required: bare-metal SLM-OS has no video output. CH340 and CP2102 adapters both work on Pi 5. Lab boards already have one, reached through labctl. |

---

## First-time provisioning

The simplest provisioning reuses the Raspberry Pi OS boot partition. A
standard **Raspberry Pi OS Lite** image supplies every firmware file
SLM-OS needs (`bootcode.bin`, `start*.elf`, `fixup*.dat`, DTBs,
`overlays/`); SLM-OS replaces the kernel and `config.txt` and adds
`tryboot.txt` and the armstub.

### Step 1: Flash Raspberry Pi OS Lite with the Imager

Write **Raspberry Pi OS Lite (64-bit)** to the card with the official
Raspberry Pi Imager. SLM-OS kernel updates never touch the rootfs
(ext4), which stays for a revert.

### Step 2: Identify the SD card

After the Imager finishes and unmounts the card, re-insert it and find
the device:

```bash
lsblk -o NAME,SIZE,TYPE,LABEL,MODEL,TRAN
```

The card has two partitions: `bootfs` (FAT32, about 512 MB) and `rootfs`
(ext4, the rest). Substitute the actual device (for example `/dev/sdX`)
in the steps below. **Check the device twice**: writing to the wrong
`/dev/sd*` destroys unrelated data.

### Step 3: Build the SLM-OS kernel and the armstub

```bash
make kernel PLATFORM=RASPI5
make tfa-pi5
```

Outputs: `build/kernel/slmos.bin` (a raw AArch64 binary; its size
depends on the build options) and `build/armstub/armstub8-2712.bin`.

### Step 4: Write SLM-OS to the boot partition

The script backs up the Pi OS kernel and config, installs SLM-OS, and is
safe to re-run.

```bash
DEV=/dev/sdX1   # bootfs partition — VERIFY this is correct
MNT=$(mktemp -d)
sudo mount "$DEV" "$MNT"

# Sanity-check that this is actually a Pi boot partition
if [ ! -f "$MNT/bootcode.bin" ] || [ ! -f "$MNT/kernel_2712.img" ]; then
    echo "ABORT: $DEV does not look like a Pi boot partition"
    sudo umount "$MNT"; rmdir "$MNT"
    exit 1
fi

# Preserve original Pi OS files (idempotent)
[ -f "$MNT/config.txt.pios-bak" ] || sudo cp -a "$MNT/config.txt" "$MNT/config.txt.pios-bak"
[ -f "$MNT/cmdline.txt.pios-bak" ] || sudo cp -a "$MNT/cmdline.txt" "$MNT/cmdline.txt.pios-bak"
[ -f "$MNT/kernel_2712.img.pios-bak" ] || sudo cp -a "$MNT/kernel_2712.img" "$MNT/kernel_2712.img.pios-bak"

# Install bare-metal config + tryboot config
# Source of truth: deploy/pi5/{config.txt,tryboot.txt}
# Authoritative spec for individual keys: docs/pi5-baremetal-status.md §Configuration
sudo cp -v deploy/pi5/config.txt   "$MNT/config.txt"
sudo cp -v deploy/pi5/tryboot.txt  "$MNT/tryboot.txt"

# Install the EL3 armstub both configs name (armstub=armstub8-2712.bin):
# the patched TF-A BL31 from `make tfa-pi5`
sudo cp -v build/armstub/armstub8-2712.bin "$MNT/armstub8-2712.bin"

# Install the SLM-OS kernel
sudo cp -v build/kernel/slmos.bin "$MNT/kernel_2712.img"

# Verify byte-for-byte match
cmp build/kernel/slmos.bin "$MNT/kernel_2712.img" \
    && echo "kernel_2712.img matches build/kernel/slmos.bin"

sync
sudo umount "$MNT"
rmdir "$MNT"
```

The boot partition then holds:

| File | Purpose |
|---|---|
| `kernel_2712.img` | SLM-OS (the Pi 5 firmware loads this name, as `kernel=` in `config.txt` says) |
| `config.txt` | Bare-metal boot configuration, from `deploy/pi5/config.txt` |
| `tryboot.txt` | Loaded instead of `config.txt` for one boot when the firmware's tryboot flag is armed; it names `kernel=tryboot.img`. From `deploy/pi5/tryboot.txt`; see `deploy/pi5/README.md` |
| `armstub8-2712.bin` | EL3 armstub named by both configs: the patched TF-A BL31 from `make tfa-pi5` (`tools/tfa-patches/README.md`) |
| `config.txt.pios-bak` | Original Raspberry Pi OS `config.txt` |
| `cmdline.txt.pios-bak` | Original kernel command line (unused by bare-metal SLM-OS) |
| `kernel_2712.img.pios-bak` | Original Linux kernel |
| `bootcode.bin`, `start*.elf`, `fixup*.dat`, DTBs, `overlays/` | Pi firmware, untouched |

The resulting layout:

| Partition | Typical size | Purpose |
|---|---|---|
| `bootfs` (`/dev/sdX1`) | 512 MB FAT32 | Pi firmware files, `config.txt`, `kernel_2712.img` |
| `rootfs` (`/dev/sdX2`) | the rest, ext4 | Raspberry Pi OS, kept for a revert |

For explicit Linux/SLM-OS boot selection, rather than a Linux rootfs
that merely sits on the same card, use the dual-boot setup in
[`../pi5-dual-boot-setup.md`](../pi5-dual-boot-setup.md).

**Lab cards differ from this reference.** pi-5-2's card had no `armstub=`
line until 2026-12-08, when the patched TF-A from `make tfa-pi5` and the
`armstub=armstub8-2712.bin` line were added (its other `config.txt` lines
differ from the reference: [`../lab-operations.md`](../lab-operations.md),
"Raspberry Pi 5 boards"). A card's own `config.txt` is the record of what it
boots.

**`make tfa-pi5` needs a pinned TF-A base (2026-12-08).** The target clones
upstream TF-A into `~/slmos-ref/tf-a` when that directory has no `.git`, and
applies the patches on top of the clone's `master`. Two things break that
today: the lab's `~/slmos-ref/tf-a` is a plain tree (no `.git`, and patch
0003 is not applied in it), so the clone step fails; and patch 0002 no longer
applies to current upstream `master` (`context_mgmt.c`). The patches apply to
upstream `ae943f169e74905471e3f7d323ccaf1da733b1a4` (master on 2026-05-06,
the patches' date; every pre-image blob matches). The armstub on pi-5-2 was
built by running `make tfa-pi5 TFA_DIR=<scratch clone>` with that clone's
`master` reset to `ae943f16`.

### Step 5: Wire up the serial console

SLM-OS has no video output. The shell is reachable over the UART (and,
once networking is up, telnet on port 2323).

| Pi 5 pin | Function | USB-serial wire |
|---|---|---|
| 6 | GND | GND |
| 8 | GPIO14 (TX) | RX |
| 10 | GPIO15 (RX) | TX |

Use a **3.3 V** USB-serial adapter; 5 V damages the Pi. Terminal
settings: 115200 baud, 8N1, no flow control.

### Step 6: Boot and verify

1. Eject the card from the host and insert it in the Pi 5.
2. Open a terminal on the adapter at 115200 8N1 (for example
   `picocom -b 115200 /dev/ttyUSB0` on a personal bench; on a lab board
   use labctl's `serial_capture` and `serial_send`, never `picocom` or
   `nc`).
3. Power on the Pi 5.

The firmware banner comes first (from `uart_2ndstage=1`), then SLM-OS's
boot messages, then the shell prompt:

```
slmos>
```

`slmos>` means the boot completed and the shell accepts input; `help`
lists the commands.

---

## Kernel update

After provisioning, an update only replaces the file `kernel=` names in
`config.txt` (`kernel_2712.img`). On a personal bench, power the Pi off
(from a running SLM-OS, `shutdown` first: it saves `/mnt/files`, #1561)
and put the card in the host's reader; a lab card behind an SDWire uses
[`pi5-sdwire.md`](pi5-sdwire.md) instead.

```bash
make kernel PLATFORM=RASPI5

DEV=/dev/sdX1    # verify the device
MNT=$(mktemp -d)
sudo mount "$DEV" "$MNT"

# Keep the current kernel, then write the new one
sudo cp -a "$MNT/kernel_2712.img" "$MNT/kernel_2712.img.prev"
sudo cp -v build/kernel/slmos.bin "$MNT/kernel_2712.img"
cmp build/kernel/slmos.bin "$MNT/kernel_2712.img"
sync
sudo umount "$MNT"
rmdir "$MNT"
```

Re-insert the card and power on.

## Local maintenance update

A card that keeps a bootable Raspberry Pi OS install (a dual-boot card,
[`../pi5-dual-boot-setup.md`](../pi5-dual-boot-setup.md)) can update
SLM-OS from that OS without removing the card. It needs SSH or a serial
login on Pi OS; a board that only answers `ping` cannot be updated this
way. From Pi OS, with the new image copied onto the Pi:

```bash
# p1 is the SLMOS FAT partition on a dual-boot card
sudo mount /dev/mmcblk0p1 /mnt
sudo cp -a /mnt/kernel_2712.img /mnt/kernel_2712.img.prev
sudo cp -v slmos.bin /mnt/kernel_2712.img
cmp slmos.bin /mnt/kernel_2712.img
sync
sudo umount /mnt
```

Then boot SLM-OS: with Pi OS as the card's default that is
`sudo reboot '0 tryboot'` from Pi OS; with SLM-OS as the default, a
plain reboot ([`../pi5-dual-boot-setup.md`](../pi5-dual-boot-setup.md)).
If Pi OS cannot be reached, use the host-side
[Kernel update](#kernel-update) or, on a lab board, the SDWire.

## In-place update from a running SLM-OS

If SLM-OS is already running and reachable over the multi-session shell
(telnet on port 2323), the kernel can be replaced without the host's
card reader or the maintenance OS. The flow uses the `kernel` shell
command and the Pi 5 firmware's one-shot tryboot
(`kernel/include/kernel_cmd.h`):

```bash
# From the host: upload the new image to /mnt/files
python3 scripts/tools/slm-put.py <PI_IP> build/kernel/slmos.bin /mnt/files/slmos.bin
```

```
slmos> kernel stage /mnt/files/slmos.bin   # writes tryboot.img + tryboot.sha (SHA-256) to FAT partition 1
slmos> kernel activate                     # checks tryboot.txt and the staged image, arms the tryboot flag, resets
# The firmware loads tryboot.txt (kernel=tryboot.img) instead of config.txt for this one boot.
slmos> kernel status                       # running build, and whether a candidate is staged
slmos> kernel promote                      # checks tryboot.img against tryboot.sha, makes it kernel_2712.img
# or, if anything looked wrong:
slmos> kernel rollback                     # deletes tryboot.img and tryboot.sha, clears the flag
```

Kernels built before the #1572 fix have no such check: their `kernel activate`
arms tryboot on any card with a `tryboot.img`. `kernel status` shows the sha of
the running kernel. If it may be an older one, look for `tryboot.txt` on the card
by hand, or deploy a current kernel first.

A power cut during `kernel promote` leaves the old or the new kernel
whole; see [`../shell.md`](../shell.md#kernel-replacement-pi-5) for what
to do before editing the card from another system afterwards.

The tryboot flag is one-shot, so a candidate that fails to boot is not
retried: the next power-on loads `kernel_2712.img` again. `<PI_IP>` is
the address labctl lists for the board. The procedure needs
`tryboot.txt` on partition 1 (Step 4 installs it); `kernel activate` refuses
without it ([`../shell.md`](../shell.md#what-kernel-activate-checks)). Design:
`docs/archive/plans/dynamic-kernel-replace-plan.md`; a hardware
round-trip log: `docs/archive/test-runs/pi5-stage-promote-rollback-verification.md`.

---

## Reverting to Raspberry Pi OS

A card provisioned as above still holds the backups. Restore them:

```bash
DEV=/dev/sdX1
MNT=$(mktemp -d)
sudo mount "$DEV" "$MNT"
sudo cp -a "$MNT/config.txt.pios-bak"       "$MNT/config.txt"
sudo cp -a "$MNT/cmdline.txt.pios-bak"      "$MNT/cmdline.txt"
sudo cp -a "$MNT/kernel_2712.img.pios-bak"  "$MNT/kernel_2712.img"
sync
sudo umount "$MNT"
rmdir "$MNT"
```

The rootfs (`/dev/sdX2`) was never modified, so the card boots Pi OS
Lite again.

---

## Troubleshooting

### Silence on serial, no output

1. Check that the adapter is 3.3 V and wired TX to RX, RX to TX.
2. Check that `pciex4_reset=0`, `uart_2ndstage=1` and `os_check=0` are in
   `config.txt`. Together they keep the firmware from tearing down
   PCIe/RP1 or refusing to load the kernel; missing any one gives total
   UART silence, with no firmware banner. See
   [`../pi5-baremetal-status.md`](../pi5-baremetal-status.md)
   §Configuration.
3. Check that the card is seated: there is no "no card" message on the
   UART.
4. Open the console before powering the Pi (labctl `serial_capture` on a
   lab board, a terminal on a personal bench). The firmware's own
   preamble comes before SLM-OS's output, so its absence points at the
   wiring, the card or `config.txt`, not at SLM-OS.

### Pi boots Raspberry Pi OS instead of SLM-OS

On a dual-boot card, check partition 1 for `autoboot.txt` first: with it
present a normal power-on boots Pi OS
([`../pi5-dual-boot-setup.md`](../pi5-dual-boot-setup.md)). Otherwise the
most likely cause is that `kernel_2712.img` was not overwritten (wrong
mount path, or a read-only card). Re-check:

```bash
cmp build/kernel/slmos.bin /mnt/kernel_2712.img
```

`EOF on ...slmos.bin` after N bytes means a partial write: retry, with
`sync` before the unmount.

### Boot hangs after the firmware banner

If the firmware banner appears but SLM-OS never prints:

1. **The EEPROM is not the September 2024 build.** Any version after
   January 2025 breaks RP1 UART access from SLM-OS: the kernel runs but
   prints nothing. See [`../pi5-baremetal-status.md`](../pi5-baremetal-status.md)
   §"EEPROM Firmware Investigation".
2. **A stale initramfs was loaded.** Without `auto_initramfs=0` in
   `config.txt` the firmware loads `initramfs_2712` over the kernel's
   load address.
3. **`armstub=` names a missing or wrong file.** Check that
   `armstub8-2712.bin` on partition 1 is the TF-A build (about 32 KB),
   not the 256-byte stub from `make armstub-pi5`.

### "Permission denied" mounting the card

The card was not ejected cleanly. `sudo umount /dev/sdX*`, re-insert,
retry.

---

## Related documents

- [`../pi5-baremetal-status.md`](../pi5-baremetal-status.md): EEPROM compatibility, `config.txt` keys, RP1 UART status
- [`../uart-hardware.md`](../uart-hardware.md): Pi 5 RP1 UART pinout and registers
- [`pi5-sdwire.md`](pi5-sdwire.md): the lab's SDWire deploy path
- [`../pi5-dual-boot-setup.md`](../pi5-dual-boot-setup.md): SLM-OS + Pi OS on one card
- [`../lab-operations.md`](../lab-operations.md): power, serial and labctl
- [`../../deploy/pi5/README.md`](../../deploy/pi5/README.md): the reference `config.txt` / `tryboot.txt` and the tryboot mechanics

---

*Last updated: 17 December 2026 (D2 batch 11c: `shutdown` before a power-off; 8 December, batch 5: tryboot file names, `slmos>` prompt, lab-card note, labctl scope for lab boards)*
