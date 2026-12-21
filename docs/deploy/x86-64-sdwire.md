# Deploying SLM-OS to x86-64: UEFI Disk Image on an SDWire SD Card

This guide covers deploying SLM-OS to the lab's x86-64 target (`test-pc`): a Gigabyte H610M with i3-12100F, 16 GB DDR4, and an RTX 3050. The deploy medium is an SD card behind an SDWire. The SDWire connects the card either to the lab host, for flashing, or to `test-pc`'s card reader, for booting, so a new image can be flashed and booted without moving anything by hand.

The boot chain is: **UEFI firmware → GRUB (embedded in the disk image) → multiboot2 → SLM-OS**.

This file was `x86-64-ssd.md` until 8 December 2026 (an earlier setup used an external SATA SSD as the deploy medium); a stub remains at the old path.

Everything here goes through the labctl **MCP** tools; the labctl CLI is not used (CLAUDE.md, "labctl Is the Only Hardware Interface").

---

## When to use this guide

| Scenario | Guide |
|---|---|
| Lab `test-pc`, iterative SLM-OS deploy | This guide |
| Fresh x86-64 system, installing SLM-OS for the first time | This guide, plus an SDWire and the firmware settings below |
| x86-64 kexec from a running Linux | A lab-only GPU research harness (`make kexec-deploy PLATFORM=X86_64`, ADR 0018), not a deploy path; see `docs/x86-64-gpu-inference-status.md` §4.2.k |
| x86-64 QEMU | `make run PLATFORM=X86_64`; no deploy step, out of scope here |

---

## Prerequisites

| Item | Source / Version |
|---|---|
| `test-pc` with an SDWire feeding its SD card reader | An SDWire assigned to `test-pc` in labctl (labctl is the source of truth for which device) |
| Ubuntu on the external SSD (optional but useful) | The fallback boot when no bootable SD card is present (see Recover to Ubuntu). It has passwordless root key auth; `<TEST_PC_IP>` below is the address labctl reports for `test-pc`. |
| SLM-OS source checkout | `make kernel PLATFORM=X86_64` and `make x86-disk PLATFORM=X86_64` both succeed |
| x86-64 toolchain | `x86_64-linux-gnu-gcc` |
| `grub-mkimage`, `mtools` (`mformat`, `mcopy`, `mmd`), `sgdisk` | For building the UEFI disk image. No `sudo` / `losetup` required: `mtools` writes the FAT32 filesystem directly at the partition offset inside the GPT disk. `sgdisk` lives in `/usr/sbin`; if that is not on `PATH`, CMake silently disables the disk-image target (`x86 disk: disabled` in the configure output) |
| labctl MCP access | With the SDWire, serial console and power plug configured for `test-pc` |

### Firmware (BIOS) settings

The flow below relies on these UEFI setup options on `test-pc`. A
hardware change (adding or moving a drive or card reader) can reset the
boot order or drop the machine into setup on the next power-on, so
recheck them after any physical change:

| Setting | Required value | Why |
|---|---|---|
| Boot priority | SD card reader first, external Ubuntu SSD second; the internal disk (old, dormant SLM-OS install) deselected | A power cycle boots SLM-OS when a bootable card is present; Ubuntu boots when it is not |
| CSM / legacy boot | Disabled (UEFI only) | `slmos-x86.img` is GPT with an EFI System Partition |
| Secure Boot | Disabled | The GRUB in the image is unsigned |
| Restore on AC power loss | Power On | A labctl plug power cycle must boot the machine without a power-button press |
| Onboard serial (COM) port | Enabled | SLM-OS and the labctl console use it |

UEFI offers a removable disk as a boot option only if it has
`\EFI\BOOT\BOOTX64.EFI` on a FAT partition. A card without that file
(for example a Raspberry Pi card) does not appear in the boot menu.

---

## Build the UEFI disk image

```bash
make x86-disk PLATFORM=X86_64
```

Outputs `build/kernel/slmos-x86.img`, a 128 MB GPT disk image with an EFI System Partition containing GRUB (multiboot2-capable) and the SLM-OS kernel. `make x86-disk-verify` runs a 9-check structural validator against the image; run it before deploying if the build system has been touched recently:

```bash
make x86-disk-verify PLATFORM=X86_64
```

---

## Flash and boot

### Step 1: Flash the image to the SD card

Claim the board (`claim_sbc`), then call `flash_image` for `test-pc` with `slmos-x86.img` (destructive: the first call returns a `confirm_token` to repeat it with). It
powers `test-pc` off, switches the card to the host, writes the image,
and switches the card back. The image must be readable by labctl: an
uploaded image, or a path inside its allowed read paths (`list_images`
lists the options): the main checkout's `build/kernel` qualifies, a git worktree's build does not and must be copied there under a unique name first.

### Step 2: Boot SLM-OS

Power `test-pc` on (`power_on`) or power-cycle it (`power_cycle`). With the
card first in the boot order, UEFI hands off to GRUB on the card, GRUB
loads SLM-OS via multiboot2, and the `slmos>` prompt appears on serial:

```
serial_capture(port_name="test-pc", timeout=90, until_pattern="slmos>|PANIC|panic", tail=40)
```

For a reliability run, call
`boot_test(sbc_name="test-pc", expect_pattern="slmos>", runs=<at most 3>, timeout=90, output_dir="/var/lib/labctl/output/<task>-test-pc-call<k>")`
repeatedly, without `image` (the card already holds the build), with a
new `output_dir` for each call. Keep each call to 3 runs or fewer,
because one labctl MCP server runs one call at a time across all boards
([`../lab-operations.md`](../lab-operations.md)). The gate is the one in
the root `CLAUDE.md` "Reliability Testing": at least 10 cold boots,
every one reaching `slmos>` and printing no `[ERROR]` line other than
the deploy skill's known ones. `boot_test` matches only its pattern, so
scan each `run_<nn>.txt` in the call's `output_dir` before starting the
next call. Until labctl's fixes for Embedded-Lab-Control#137 land,
`boot_test` writes a file only for a run that printed something: a run
with no file printed nothing on the console, and the run count comes
from the tool's result, not from the files. The series stops at the first failed boot (start no further
call, and don't count the runs after it in the same call), and a series
with a failure has failed.

### Step 3: Interact via serial

SLM-OS on `test-pc` has no working network interface. Its x86 network
drivers are virtio-net (QEMU only) and USB CDC-ECM; `test-pc`'s onboard
Ethernet has no driver, and no CDC-ECM device is attached. SSH is
therefore unavailable. All interaction goes through labctl's serial tools:
`serial_send(port_name="test-pc", data="<cmd>", capture_until="slmos>", capture_timeout=<s>)`
and `serial_capture`.

### Step 4: Recover to Ubuntu

Ubuntu boots whenever there is no bootable card in the reader. To get
back to Ubuntu without touching the card:

1. Power `test-pc` off (`power_off`).
2. Switch the SDWire to the host (`sdwire_to_host`). `test-pc`'s reader
   now sees no card.
3. Power `test-pc` on (`power_on`). UEFI falls through to the external Ubuntu SSD; SSH
   (`ssh root@<TEST_PC_IP>`, with the lab host's SSH key) answers once Ubuntu is up.

Switch the card back to `test-pc` (`sdwire_to_dut`, machine off)
before the next SLM-OS boot. A one-off Ubuntu boot is also available from
the firmware boot menu (F12) with the card left in place.

---

## Iterative development loop

1. `make kernel PLATFORM=X86_64 && make x86-disk PLATFORM=X86_64`
2. `flash_image` for `test-pc` with the new image
3. `power_on` or `power_cycle` for `test-pc`
4. `serial_capture` until `slmos>`
5. At the end, return `test-pc` to the power state it was in when claimed and `release_sbc`

### `make x86-hw-validate`

`make x86-hw-validate PLATFORM=X86_64 SLMOS_LABCTL=1` runs
`x86-disk-verify`, then `scripts/tests/x86-multitask-boot-test.sh`: it
flashes the image, runs a 10-boot `boot_test`, five `sleep 2000`
timings (gate: 2000-2200 ms) and `bench smp` (every secondary CPU gets
work). The script's own boot acceptance is at least 9 of the 10 boots,
which is weaker than the "Reliability Testing" gate above (no failed
boot; the series stops at the first failure): a script pass with one
failed boot is not a hardware pass, and a 10-of-10 pass counts only
when every boot's output is also free of new `[ERROR]` lines. The
script drives the labctl **CLI** (`labctl sdwire flash`,
`labctl boot-test`, `labctl serial capture`) and opens the ser2net TCP
port itself, which the MCP-only rule rules out for agents; #1405 tracks
the conflict, and notes that the script's boot acceptance should become
stop-at-first-failure when it moves to the MCP tools. Until then,
agents run the same steps through the MCP tools as above, and the make
target is for the owner.

---

## Troubleshooting

### The firmware boot menu does not list the SD card

- Check that the card holds the SLM-OS image: labctl `sdwire_info` should
  show a GPT disk with one FAT32 partition labelled `EFI` (flags
  `boot, esp`), and `sdwire_ls` should list `/EFI/BOOT/BOOTX64.EFI` and
  `/slmos/kernel.elf`.
- Check that the card is switched to `test-pc` (DUT), not the host.
- Check the firmware's card-reader setup, then the boot priority above.

### The host does not see a newly inserted card

The SDWire's host-side reader does not poll for media changes, so after a
card swap the kernel keeps reporting the previous card (or none). Switch
the SDWire to the DUT and back to the host through labctl; the
re-enumeration picks up the new card.

### `flash_image` hangs, or the kernel log shows write faults

`Sense Key: Medium Error`, `Peripheral device write fault` in `dmesg` for
the SDWire's block device means the card is rejecting writes; replace the
card. If a known-good card fails the same way, suspect the SDWire. At the
time of writing, `flash_image` has no write timeout, so a failing card
can hang the call until the client gives up.

### UEFI boots the card but GRUB → SLM-OS hand-off fails

Run the image validator first:

```bash
make x86-disk-verify PLATFORM=X86_64
```

All 9 checks should pass. If any fail, the disk image is malformed. If they pass and SLM-OS still does not boot, suspect a GRUB → multiboot2 regression: check recent changes under `kernel/arch/x86_64/` and the `slmos-x86-disk` target in `CMakeLists.txt` (about line 2870-2945).

### GPU is bound to `vfio-pci` and SLM-OS cannot touch it

Under Ubuntu, `test-pc` binds the RTX 3050 to `vfio-pci` by default for VFIO passthrough experiments (see `docs/testing/test-pc-linux-vfio-setup.md`). SLM-OS runs bare-metal, so VFIO only matters while Ubuntu is booted. To test `nouveau` for the SEC2-unlock path (see `docs/nvidia-gsp.md`):

```bash
ssh root@<TEST_PC_IP> 'rmmod vfio_pci; modprobe nouveau modeset=1'
```

`modeset=1` is required because `nouveau` is blacklisted in `/etc/modprobe.d/`; plain `modprobe nouveau` fails with *"Exec format error"*.

---

## Related documents

- `docs/archive/snapshots/x86-64-capstone-gaps.md`: x86-64 capability snapshot from the capstone (historical)
- `docs/x86-64-gpu-inference-status.md`: GPU / GSP / SEC2 bring-up on `test-pc`; §4.2.k covers the WIP kexec path as an alternate deploy route
- `docs/testing/test-pc-linux-vfio-setup.md`: Ubuntu / VFIO configuration on `test-pc`
- `docs/fact-sheets/boot.md`: x86-64 boot chain reference (multiboot2 + GRUB)
- `docs/lab-operations.md`: labctl setup

---

*Last updated: 17 December 2026 (boot gate aligned with CLAUDE.md "Reliability Testing"; `x86-hw-validate`'s 9/10 acceptance does not meet it)*
