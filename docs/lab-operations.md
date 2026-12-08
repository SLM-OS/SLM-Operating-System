# Lab Operations Guide

This document describes how to interact with the embedded development lab hardware. All lab operations use **labctl** (Embedded Lab Control).

**labctl documentation:** [github.com/johnjezl/Embedded-Lab-Control](https://github.com/johnjezl/Embedded-Lab-Control)

---

## Quick Reference

| Operation | Command |
|-----------|---------|
| Power on | `labctl power on <sbc>` |
| Power off | `labctl power off <sbc>` |
| Power cycle | `labctl power cycle <sbc>` (waits the board's stored minimum cycle delay) |
| Serial console | `labctl connect <sbc>` (the SBC name resolves to its console port) |
| Lab status | `labctl status` |
| Health check | `labctl health-check` |

---

## labctl Is the Source of Truth for Lab Configuration

This document does **not** record lab wiring or configuration. For
each SBC, labctl owns:

- network addresses
- serial ports, aliases and ser2net TCP ports
- power plugs and outlets
- SDWire devices and which board each one is assigned to
- relay actuators and bindings

Read them live (MCP: the `lab://sbcs` resource, `bindings_list`,
`sdwire_discover`; CLI: `labctl status`). Placeholders such as
`<JETSON_IP>`, `<PI_IP>` and `<TEST_PC_IP>` below stand for the address
labctl reports for that board. If a document disagrees with labctl,
labctl is right and the document should be fixed.

What follows is per-board information that labctl does not hold:
hardware, firmware, installed software and deploy model.

---

## Lab Hardware

The current SBC list is labctl's (`lab://sbcs`, `labctl status`).

### Raspberry Pi 5 boards

| Component | Details |
|-----------|---------|
| Board | Raspberry Pi 5 (BCM2712), 4GB RAM |
| EEPROM | Sep 2024 firmware (do NOT update — see `docs/pi5-baremetal-status.md`) |
| Deploy model | SDWire-first on a board with an SDWire assigned in labctl ([`docs/deploy/pi5-sdwire.md`](deploy/pi5-sdwire.md)); maintenance-OS dual boot otherwise ([`docs/deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md), [`docs/pi5-dual-boot-setup.md`](pi5-dual-boot-setup.md)) |
| SD card | Dual-boot SLM-OS + Pi OS Lite cards are supported on both models — see `docs/pi5-dual-boot-setup.md` |
| `pi-5-2` card (2026-12-07) | MBR: `p1` `SLMOS` FAT (SLM-OS, `kernel=kernel_2712.img`), `p2` `PIOS_BOOT`, `p3` `PIOS_ROOT` (Pi OS Debian 13 Lite, kernel 6.12.75). `autoboot.txt` is renamed `autoboot.txt.disabled`, so power-on boots SLM-OS; Pi OS boots when it is renamed back to `autoboot.txt` (`sdwire_update` rename on partition 1). Pi OS's `cmdline.txt` had `root=PARTUUID=a9071b1f-02`, the image's own partition, which is not on this card: the kernel never found its root, which was the "no network in Pi OS" seen on 2026-11-30. It now reads `root=PARTUUID=1d0c498d-03` (the original kept as `cmdline.txt.d1orig` on `p2`); Pi OS boots, leases its address on `eth0` and has internet. llama.cpp v1.1.1 (commit `1579b025`) is built CPU-only (GCC 14.2, Release) in `/home/pi/d1/llama.cpp`, with the pinned Qwen GGUF beside it |

### x86-64 PC (`test-pc`)

| Component | Details |
|-----------|---------|
| Board | Gigabyte H610M S2H V2, i7-6700, 16 GB DDR4, NVIDIA RTX 3050 (GA107) |
| Linux | Ubuntu on an external SSD (SSH as root, key auth); boots when no bootable SD card is switched to `test-pc` |
| SLM-OS | UEFI disk image on the SDWire-switched SD card, first in the boot order |
| Deploy guide | [`docs/deploy/x86-64-ssd.md`](deploy/x86-64-ssd.md) |

### Jetson Orin Nano boards

Both boards use the same layout (`jetson-nano-1` was reprovisioned to
match `jetson-nano-2` on 2026-11-03, #1043): JetPack on the microSD
card is the default cold boot and the deploy host, the NVMe holds a
copy of that rootfs plus a small `SLMOS-ESP` partition for the
UEFI-direct image. SLM-OS boots UEFI-direct only
([`docs/deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md),
ADR 0018): a Jetson boot that does not come through the EFI stub prints
`unsupported entry: Jetson boots UEFI-direct only (...); halting` and
halts. How `jetson-nano-1` was provisioned from scratch is recorded in
[`docs/deploy/jetson-uefi-direct.md` §Provisioning a board from scratch](deploy/jetson-uefi-direct.md#provisioning-a-board-from-scratch).

**Board-side kexec leftovers.** The kexec path was removed from the tree
in ADR 0018 (#1252). *Removed from SD Linux on 2026-12-04/05 (note added
2026-12-05):* `/usr/local/bin/slmos-kexec*`, the `slmos-autokexec`
systemd units and environment files, and the extlinux entry
"Linux -> auto-kexec SLM-OS" on both Jetsons; on `jetson-nano-2` also
the `slmos-kexec` sudoers rule, the extlinux "SLM-OS" entry
(`/boot/slmos.bin`), `extlinux.conf.bak-slmos-autokexec` and the kexec
logs. The L4TLauncher menu now offers only "primary" on both boards.
Path, mode, sha256 and a copy of every removed file:
`~/slmos-ref/derivatives/kexec-sunset-cleanup/<board>/MANIFEST.txt`.
Still on the boards, unused by the deploy flow: `/root/slmos.elf` (a
pre-ADR 0018 build), `/root/gpu-mnist` (the Linux GPU helpers),
`arm_smmu_noshutdown.ko`, a patched `nvgpu.ko` (stock kept as
`nvgpu.ko.stock`), and on `jetson-nano-2` `/boot/slmos.bin` (no menu
entry loads it) and `/root/jetson-kexec-slmos.sh`. Removing those is
the board owner's call.

#### `jetson-nano-1`

| Component | Details |
|-----------|---------|
| Board | Jetson Orin Nano Super Developer Kit (flashed with `jetson-orin-nano-devkit-super`; DT `p3768-0000+p3767-0005-super`) |
| Status | 🟢 Working lab install (hostname `slmos-1`), reprovisioned 2026-11-03 (#1043). UEFI-direct 10/10 to `slmos>`; cold GPU bring-up and `nvgpu cold check` pass |
| QSPI firmware | UEFI 36.4.7 on both bootloader slots; patched BL31 (`tools/tfa-patches/0004-*`) in `A_secure-os` and `B_secure-os` |
| Linux | JetPack R36.4.7 (R36.4.4 flash + apt OTA), kernel 5.15.148-tegra, 25 W power mode. D1 baselines (2026-12-07): CUDA toolkit 12.6 (`cuda-toolkit-12-6` 12.6.11-1, nvcc 12.6.68, apt); llama.cpp v1.1.1 (commit `1579b025`) built with CUDA for sm_87 in `/root/d1/llama.cpp`; Ollama 0.40.21 (official `install.sh`, `ollama.service` enabled at boot) with model `qwen2.5-1.5b-d1` imported from `/root/d1/qwen2.5-1.5b-instruct-q4_k_m.gguf` (the same pinned GGUF) |
| microSD | 64 GB, 15-partition JetPack layout, `root=/dev/mmcblk0p1`. extlinux default: `primary kernel` (other entries: kexec leftovers, above) |
| NVMe | 512 GB Samsung MZVL4512HBLU, GPT, since 2026-12-07 (D1 prep): `p1` ext4 `APP` (sectors 2048-991825919, 472.9 GiB, copy of the microSD rootfs with `root=/dev/nvme0n1p1`, PARTUUID `d5df4e5a-...`) and `p2` FAT32 `SLMOS-ESP` (sectors 991825920-1000215182, 4.0 GiB, volume ID `8E60-624E`, PARTUUID `e1d2332e-...`) holding `\EFI\SLMOS\SLMOS.efi`, an L4TLauncher copy at `\EFI\L4T\l4t.efi` (UEFI Shell recovery) and `\slmos\models\qwen2.5-1.5b-instruct-q4_k_m.gguf` (sha256 `6a1a2eb6...e9407e`, the `scripts/fetch-slm.sh` pin), which SLM-OS lists under `/boot/models`. Until 2026-12-06 `p1` ran to sector 999168000 and the ESP was 512 MiB; the ESP was grown by shrinking `p1` (ext4 shrunk first, both PARTUUIDs, names and the FAT volume ID kept; backups in `~/slmos-ref/derivatives/nano1-esp/`). UEFI entry `SLM-OS NVMe` (Boot000D, recreated for the new partition start) points at the SLM-OS image, outside BootOrder. No `BOOTAA64.efi` there, so cold boots fall through to the microSD |
| Deploy host | SD Linux: root SSH, `efibootmgr`, `fsck.vfat`, `nvme` — what `scripts/jetson-uefi-deploy.sh` runs over SSH. Nothing SLM-OS-specific is installed on Linux (the D1 baseline software above is for comparison runs) |
| Recovery strap | labctl `recovery_mode` latch binding wired to J14 pins 9-10. Must read `released` for a normal boot. Power-cycle delay is 15 s (stored in labctl, `labctl edit --cycle-delay`): after a Linux shutdown the board stayed off for every off time up to 13 s and first came back at 14 s (measured 2026-11-03, 1 s steps; disconnecting the USB-C cable made no difference) |
| Network | USB RTL8153 dongle for Linux and SLM-OS; the DHCP reservation is the address labctl lists |
| SSH | `ssh root@<JETSON_IP>`. Agents log in with SSH keys from the lab host; passwords are held by the owner and aren't stored in the repo. A non-root sudo account also exists |
| Camera | The IMX219 `JetsonIO` overlay used by the camera work was not reapplied after the reflash; see `docs/jetson-camera-imx219-plan.md` |
| Deploy | UEFI-direct, the only Jetson boot path: `scripts/jetson-uefi-deploy.sh` from SD Linux, as the `/deploy-and-test` skill runs it (previous image kept as `SLMOS.efi.prev`, `--restore` puts it back) |

#### `jetson-nano-2`

| Component | Details |
|-----------|---------|
| Board | Jetson Orin Nano Super Developer Kit |
| Status | 🟢 Working lab install. Since 2026-11-30 (#25) a cold boot or plain power cycle boots UEFI-direct SLM-OS from the NVMe ESP (`slmos>` with eth0 and usb0 leased in about 47 s). SD Linux (hostname `gradient-desktop`; about 65 s from power-on to login when it was the default boot, plus the F11 prompt and menu now) is reached only through F11 → "UEFI SD Device" |
| QSPI firmware | UEFI 36.4.7; patched BL31 (`tools/tfa-patches/0004-*`, built 2026-05-09) |
| Linux | JetPack R36.4.7, kernel 5.15.148-tegra, 25 W power mode |
| microSD | 238 GB, 15-partition JetPack layout, `root=/dev/mmcblk0p1`. extlinux default: `primary kernel` (other entries: kexec leftovers, above) |
| NVMe | 119 GB SPCC: `p1` ext4 `APP` (118.7 GiB, spare L4T rootfs) and `p2` FAT32 `SLMOS-ESP` (512 MiB) holding the UEFI-direct image `\EFI\SLMOS\SLMOS.efi`. Since 2026-11-30 (#25) BootOrder starts with `0009` "SLM-OS Direct" (`0009,0001,0008,0007,000D,...`), so a cold boot or plain power cycle boots UEFI-direct SLM-OS, not the microSD. SD Linux: F11 at the firmware prompt, then "UEFI SD Device" (`docs/deploy/jetson-uefi-direct.md`). Deploy with `BOOT=none scripts/jetson-uefi-deploy.sh <board-ip>` from SD Linux, then power-cycle. No `BOOTAA64.efi` on the ESP |
| Deploy host | SD Linux, as on `jetson-nano-1` |
| Recovery strap | labctl `recovery_mode` latch binding (applied before power-on). Must read `released` for a normal boot. Power-cycle delay 15 s in labctl, the same as `jetson-nano-1` (its threshold has not been measured separately) |
| Network | UEFI-direct SLM-OS (the default boot) leases `eth0` on the on-board RJ45 (RTL8168, #25), the default route, and `usb0` on the USB RTL8153 dongle. SD Linux brings up both the RJ45 and the dongle (WiFi down). Each interface has its own DHCP reservation; use the addresses labctl lists |
| SSH | `ssh root@<JETSON_IP>`. Agents log in with SSH keys from the lab host; passwords are held by the owner and aren't stored in the repo. |
| Deploy | UEFI-direct, the only Jetson boot path: `scripts/jetson-uefi-deploy.sh` from SD Linux, as the `/deploy-and-test` skill runs it (previous image kept as `SLMOS.efi.prev`, `--restore` puts it back) |

---

## Power Control

Power is switched through the smart-plug outlet labctl has assigned to
each board:

```bash
labctl power on <sbc>       # Turn on
labctl power off <sbc>      # Turn off
labctl power cycle <sbc>    # Off, wait the board's minimum delay, on
labctl power cycle <sbc> --delay 5  # Longer delay (smaller values are raised to the board's minimum)
```

**Important:** Boards must be configured to power on when AC power is
applied (on `test-pc` this is a BIOS setting). Otherwise a plug cycle
leaves them off.

---

## Serial Console

### Via labctl (recommended)

```bash
labctl connect <sbc>
```

This connects to the ser2net TCP port using `nc`. Press `Ctrl+]` then `q` to disconnect.

### Direct access (emergency only — labctl must be stopped)

labctl is the only supported hardware interface: never run `picocom`
or `nc` against the serial ports directly while ser2net is up (see
CLAUDE.md §"labctl Is the Only Hardware Interface" — bypassing it
causes device conflicts with other projects sharing the lab). Direct
access is a last resort for when labctl/ser2net is itself broken:

```bash
sudo systemctl stop ser2net             # release the port first
sudo picocom -b 115200 /dev/lab/<port>  # device path from labctl
# when done:
sudo systemctl start ser2net            # restore labctl access
```

Restart ser2net immediately afterward, and report the missing labctl
capability rather than adopting direct access as a workflow.

---

## Deploying to Raspberry Pi 5

Pi 5 boards in the lab intentionally use **two** deploy models:

- SDWire-first deploy, on a board with an SDWire assigned in labctl
- maintenance-OS dual boot, on a board without one

Which board uses which model follows the labctl SDWire assignments,
which change as devices move between boards. Preserve both models. Do
not assume every Pi 5 workflow should be rewritten to match the other.

### SDWire-first deploy

The SD card is connected through an SDWire which switches it between
the host machine (for flashing) and the Pi 5 (for booting) without
physical intervention.

### SDWire Commands (emergency only — labctl must be stopped)

Normal operation goes through labctl (`sdwire_to_host`,
`sdwire_to_dut`, `sdwire_update` — MCP tools or CLI equivalents).
Never drive the raw `sdwire` tool or `/dev/sd*` devices while labctl
is managing the lab: several SDWire devices exist and manual access
risks switching or writing the wrong card (see CLAUDE.md §"labctl Is
the Only Hardware Interface"). For recovery when labctl itself is
down, the raw `sdwire` tool takes the device serial number recorded in
labctl (`sdwire list` shows the serials of the attached devices). It is
installed in labctl's virtualenv, not on `PATH`; `head -1 "$(command -v
labctl)"` shows that venv's Python, and `sdwire` sits beside it.

```bash
sudo <labctl venv>/bin/sdwire switch -s "<serial>" host  # SD to host (flashing)
sudo <labctl venv>/bin/sdwire switch -s "<serial>" dut   # SD to the board (booting)
sudo <labctl venv>/bin/sdwire state -s "<serial>"        # current state
sudo <labctl venv>/bin/sdwire list                       # all SDWire devices
```

**Note:** The SDWire block device can change (e.g., `/dev/sdc` → `/dev/sdd`) when USB devices are plugged/unplugged. Always check labctl `sdwire_discover` (or `sdwire list`) for the current device.

### Full Deploy Workflow

All steps route through labctl — `sdwire_update` handles the SDWire
switch to host, the mount, the kernel copy, the unmount, and the
switch back to the Pi. Prefer the `/deploy-and-test` skill, which
orchestrates this whole cycle.

```bash
# 1. Build for Pi 5
make kernel-clean && make kernel PLATFORM=RASPI5

# 2. Flash SD card: labctl's sdwire_update tool (MCP) powers the board
#    off, switches the card to the host, copies build/kernel/slmos.bin
#    to kernel_2712.img (keep a .prev backup), and switches it back.

# 3. Boot and monitor
labctl power cycle <sbc>
sleep 15
labctl connect <sbc>
```

Do NOT manually mount `/dev/sd*` or `cp` onto the card. If
`sdwire_update` lacks a needed capability, request the labctl feature
instead of working around it (CLAUDE.md §"labctl Is the Only
Hardware Interface"). Manual recovery with labctl stopped is covered
under "SDWireC Commands" above.

### SD Card Contents

The boot partition (FAT32, labeled SLMOS) contains:
- `kernel_2712.img` — SLM-OS binary (`build/kernel/slmos.bin`)
- `armstub8-2712.bin` — EL3 stub for GIC group configuration
- `config.txt` — bare-metal boot config
- Standard Pi firmware: `bootcode.bin`, `start*.elf`, `fixup*.dat`, DTBs, `overlays/`

### Maintenance-OS dual boot (no SDWire)

A Pi 5 without an SDWire uses the maintenance-OS dual-boot model. That
means:

- Linux maintenance access is a supported part of the workflow
- dual-boot card layout is not an accident; it is a first-class deploy path
- native ingress work should not erase the usefulness of this model

Use these guides instead of trying to force an SDWire workflow onto it:

- [`docs/deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md)
- [`docs/pi5-dual-boot-setup.md`](pi5-dual-boot-setup.md)

---

## Deploying to Jetson (UEFI-direct)

Jetson boots UEFI-direct only (ADR 0018, #1252). The deploy is
`scripts/jetson-uefi-deploy.sh` run from the lab host against the board's
SD Linux, driven by the `/deploy-and-test` skill
(`.claude/skills/deploy-and-test/SKILL.md`) and documented in
[`docs/deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md#build-deploy-test).

🟢 **Working** — boots to shell at EL2 via UARTC on both jetson-nano-1 and jetson-nano-2.

Jetson deploys do not use an SDWire. The image goes over SSH to SD Linux,
which writes it to the NVMe `SLMOS-ESP` (`\EFI\SLMOS\SLMOS.efi`, or
`SESSION.efi` for a one-boot session image) with fsck and sha256 checks
from a fresh mount, then sets BootNext and reboots; serial console and
power control go through labctl. No physical handling is required after
initial setup. Provisioning (ESP, boot entries, QSPI caveats) is covered
in
[`docs/deploy/jetson-uefi-direct.md` §One-time board setup](deploy/jetson-uefi-direct.md#one-time-board-setup).

### Board State

| Board | Current state (2026-11-30) | Layout |
|-------|----------------------------|--------|
| jetson-nano-1 | 🟢 Working — reprovisioned 2026-11-03 (#1043) | microSD JetPack deploy host (default boot) + NVMe rootfs copy + NVMe `SLMOS-ESP` (UEFI-direct SLM-OS through BootNext) |
| jetson-nano-2 | 🟢 Working — UEFI-direct SLM-OS is the default boot since 2026-11-30 (#25) | NVMe `SLMOS-ESP` UEFI-direct SLM-OS (default boot, BootOrder `0009,0001,...`) + microSD JetPack deploy host (F11 → "UEFI SD Device") + NVMe spare rootfs |

Serial ports, IP addresses and power: use what labctl reports.

**Serial adapter requirement:** Must be CP2102 (Silicon Labs) for bidirectional
serial. CH340 adapters only work in one direction (TX from board) on the debug
header — input characters don't reach the SPE firmware. CH340s are fine on Pi 5.

### Deploy Workflow

Use the `/deploy-and-test` skill; by hand, with SD Linux running on the
board:

```bash
# 1. Build for Jetson
make kernel-clean && make kernel PLATFORM=JETSON_ORIN_NANO

# 2. Stage build/kernel/slmos.bin on the NVMe ESP and boot it once.
#    --session leaves the board's default SLMOS.efi untouched; without it
#    the image replaces SLMOS.efi and the old one is kept as SLMOS.efi.prev
#    (--restore puts it back). Every write is fsck-checked and verified from
#    a fresh mount before the reboot (#1187).
scripts/jetson-uefi-deploy.sh --session <JETSON_IP> build/kernel/slmos.bin

# 3. Observe the console with labctl serial_capture until "slmos>";
#    "kernel status" names the running build's sha.

# 4. Back to SD Linux. jetson-nano-1: power cycle. jetson-nano-2: a power
#    cycle boots UEFI-direct SLM-OS (its default since 2026-11-30); reach
#    SD Linux with F11 -> "UEFI SD Device" instead
#    (docs/deploy/jetson-uefi-direct.md, "Ways back to SD Linux").
```

`scripts/jetson-uefi-deploy.sh --check <JETSON_IP> [sha256]` is the
read-only state record: ESP fsck, the `\EFI\SLMOS` listing with sha256s,
and BootCurrent/BootNext/BootOrder.

### End-to-End Smoke Validation

The networking smoke test for a UEFI-direct boot (#1312) is the
`/deploy-and-test` skill's "Networking smoke mode" (`--net-smoke`,
`.claude/skills/deploy-and-test/SKILL.md`) on jetson-nano-2:

- build with `NET_SSHD=ON` (the default build has no sshd or `adduser`),
  boot it UEFI-direct (a session image keeps the board's default) and capture
  to `slmos>` through labctl;
- over labctl `serial_send`: `ifconfig` until `eth0` and `usb0` both show
  `DHCP(bound)` (the reply is saved to a file), `adduser root <run password>`,
  `iperf3d start`;
- on the host, `scripts/tests/jetson-uefi-net-smoke.sh --ifconfig <file>
  --password <pw>` checks each interface: DHCP bound, ping, the host's ARP
  entry is that interface's MAC, the TCP shell (2323) answers `net status`,
  SSH (2222) logs in with the password and answers `net status` sent on
  stdin (the sshd starts its shell even for an exec request, #1319), and a 5 s iperf3 TCP run gives a non-zero rate;
  it ends with `net-smoke: PASS` or `net-smoke: FAIL (<n> checks failed)`;
- `iperf3d stop` over serial, then the skill's restore (the user is in
  RAM-backed `/mnt/files`, and `deluser` refuses the last user, so the
  restore's power cycle clears it).

Measured on jetson-nano-2, 2026-12-02: 3 boots, 12/12 checks each. iperf3
from a Wi-Fi host: eth0 185-251 Mbit/s, usb0 15-18 Mbit/s (the gap is on
the board side, #1318).

Nothing in it opens the console port itself: the board side goes through
labctl, as CLAUDE.md requires. The host needs `iperf3`. `make test` runs
`scripts/tests/test-jetson-uefi-net-smoke.sh` (the host script against a
captured `ifconfig`, stubbed network tools and a fake TCP shell). The ssh
check waits `SSH_CMD_WAIT` (3 s) after sending `net status` and
`SSH_EXIT_WAIT` (1 s) after `exit`, so the board answers before the session
closes; the host test sets both to 0.

### Recovery

While SLM-OS runs, SD Linux cannot be reached via SSH (SLM-OS's own
telnet and, with `NET_SSHD=ON`, SSH answer on the SLM-OS addresses). To
get back to SD Linux:

1. Power cycle the board. On jetson-nano-1 that boots back to Linux.
   On jetson-nano-2 a plain power cycle boots UEFI-direct SLM-OS (the
   default since 2026-11-30); reach SD Linux with F11 → "UEFI SD Device"
   (`docs/deploy/jetson-uefi-direct.md`, "Ways back to SD Linux")
2. Wait for Linux to boot — about 65 s from power-on to the login
   prompt (measured on `jetson-nano-2` when SD Linux was its default
   boot). A board still silent well past that is
   most likely held in USB Force Recovery; see
   [Troubleshooting](#jetson-silent-console-and-no-network-after-power-on)
3. SSH is available again

**Note:** Serial input (RX) works via TCU HSP mailbox on the USB-C debug port.
Serial output uses UARTC at 0x0C280000 with DSB-guarded LSR reads.

---

## Troubleshooting

### Verify live board state first

Board state drifts away from what this document records: reinstalls,
actuator settings, address changes and other users' sessions all
change it without touching the repo. Before debugging any "board does
not respond" symptom, and before any hardware verification run, check
the live state through labctl rather than trusting the tables above:

1. **Power, ping, serial:** `labctl status` / `labctl health-check` (MCP:
   `run_health_check`).
2. **Actuator bindings:** list them for the board (MCP:
   `bindings_list`) and read each one's `actuation_status`. A latched
   `recovery_mode` binding with `desired_state: asserted` holds a Jetson
   in USB Force Recovery on every power-up — see the next entry.
3. **Serial port ownership:** a capture that returns `Port already in
   use` immediately means another console session (for example a
   forgotten `labctl console`) holds the port.
4. **The install itself,** once SSH works: `hostname`,
   `/etc/nv_tegra_release`, `lsblk`, and
   `scripts/jetson-uefi-deploy.sh --check <JETSON_IP>` (ESP fsck, the
   `\EFI\SLMOS` listing, the boot variables).

Record any difference found in this document (addresses go in labctl
only).

### Jetson: silent console and no network after power-on

Symptom: labctl reports power on and the serial port opens, but a
capture after the power cycle shows no boot output at all (at most a
stray character), and the board never answers ping or SSH. A healthy
board prints MB1/MB2/UEFI output from the first second. It then reaches
the Linux login prompt about 65 s after power-on on a board whose default
boot is SD Linux (`jetson-nano-2` measured 2026-10-29, when SD Linux was
its default), or `slmos>` with eth0 leased about 47 s after power-on on
`jetson-nano-2` since 2026-11-30, when UEFI-direct SLM-OS became its
default boot.

1. **Recovery strap asserted.** Check `actuation_status <sbc>
   recovery_mode`. `desired_state: asserted` (relay channel `closed`)
   means the boot ROM enters USB Force Recovery and waits for a flash
   host; UEFI and Linux never run, so nothing appears on the console.
   Release the binding (MCP: `exit_recovery` / `release`) and power-cycle.
2. **Confirm from the lab host:** `lsusb | grep 0955`. A board in Force
   Recovery enumerates on its USB-C port as `0955:7523 NVIDIA Corp. APX`
   (Orin Nano 8 GB) about 3 s after power-on and disappears at power-off.
   A normally booting board shows no APX device.
3. **Actuator access:** if `actuator_probe` reports `Permission denied`
   on `/dev/lab/relay-*`, the labctl process lacks the `dialout` group
   (group changes need a fresh login, and a long-running `labctl mcp`
   keeps the groups it started with). Binding state can still be read,
   but the relay cannot be changed from that process.
4. Otherwise continue with the serial checks below.

### No serial output

1. Check power: `labctl power cycle <sbc>`
2. Check serial connection: `labctl connect <sbc>`
3. On an SDWire board, check that the card is switched to the DUT (labctl `sdwire_to_dut`)
4. Check USB: `lsusb | grep -i "CH340\|cp210"` for serial adapters

### Smart plug authentication error

A smart plug occasionally rejects labctl's authentication (seen with Kasa plugs when the cloud token expires). Retry the command; it usually succeeds on the second attempt. If it keeps failing, the plug's credentials in labctl need attention.

### SDWire not detected

1. Check USB: labctl `sdwire_discover` lists every attached SDWire with its serial number
2. Check cable connections
3. The SDWireC uses `0bda:0316` (Realtek); the original SDWire is an FTDI device

### Build fails for wrong platform

The CMake cache remembers the last platform. Always clean first:
```bash
make kernel-clean && make kernel PLATFORM=RASPI5
```

---

## Hardware Reference

### Pi 5 40-Pin Header Serial

| Pin | Function | Connect to USB-Serial |
|-----|----------|----------------------|
| 6 | GND | GND |
| 8 | GPIO14 (TX) | RX |
| 10 | GPIO15 (RX) | TX |

**Important:** Use 3.3V USB-serial adapter. 5V may damage the Pi.

### Jetson 40-Pin Header Serial

| Pin | Function | Connect to USB-Serial |
|-----|----------|----------------------|
| 6 | GND | GND |
| 8 | UART1_TX | RX |
| 10 | UART1_RX | TX |

**Important:** Use 3.3V USB-serial adapter. 5V will damage the Jetson.

---

*Created: 25 December 2025*
*Updated: 31 March 2026 — Replaced lab-tools with labctl, added SDWireC/Pi 5 workflow*
*Updated: 29 October 2026 — Jetson board state refreshed, dual-media provisioning cross-reference, `sync` step in the deploy workflow; nano-2 corrected to working, live-state and recovery-strap troubleshooting added*
*Updated: 2 November 2026 — Removed lab configuration owned by labctl (serial ports, ser2net ports, SDWire serials and assignments, relay channels, addresses); added `test-pc`*
