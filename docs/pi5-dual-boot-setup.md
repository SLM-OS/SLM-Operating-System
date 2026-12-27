# Pi 5 dual boot: SLM-OS and Raspberry Pi OS on one SD card

This guide describes the dual-boot card for Pi 5: one SD card that boots
either SLM-OS (bare metal) or Raspberry Pi OS Lite (Linux), chosen by the
firmware's `autoboot.txt` and its one-shot `tryboot`, without rewriting
the card each time. Pi OS on the same hardware is the Linux baseline for
comparisons with SLM-OS (benchmarks, networking, llama.cpp on the CPU),
and a local Linux for recovery and inspecting firmware state.

The card works with or without an SDWire. With one, labctl writes
partition 1 as for any SLM-OS card ([`deploy/pi5-sdwire.md`](deploy/pi5-sdwire.md));
without one, the kernel is updated from Pi OS or from a host card reader
([`deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md)).

Which board carries a dual-boot card, which OS it boots by default, and
what is installed on its Pi OS are board state: see labctl
(`sdwire_info`, `sdwire_ls`) and [`lab-operations.md`](lab-operations.md).

---

## Summary

- SSH to Pi OS, once it is running: `ssh pi@<PI_IP>`, where `<PI_IP>` is
  the address labctl lists for the board. Agents log in with SSH keys
  from the lab host; passwords are held by the owner and are not stored
  in the repo. Pi OS's host key differs from SLM-OS's, so keep a separate
  `known_hosts` entry for it.
- One boot of the other OS from Pi OS: `sudo reboot '0 tryboot'`.
- Which OS a plain power-on boots: the `[all]` section of `autoboot.txt`
  on partition 1. With no `autoboot.txt` (for example renamed
  `autoboot.txt.disabled`), the firmware boots partition 1, SLM-OS.

---

## Partition layout

The lab's dual-boot card (pi-5-2, read through labctl `sdwire_info` on
2026-12-08) is a 31.3 GB card with three MBR primary partitions:

| # | Label | Filesystem | Size | Contents |
|---|-------|------------|------|----------|
| 1 | `SLMOS`     | FAT32 | 7629 MiB  | Pi 5 firmware, SLM-OS's `config.txt` and `kernel_2712.img`, files SLM-OS loads at run time, and `autoboot.txt` (or `autoboot.txt.disabled`) |
| 2 | `PIOS_BOOT` | FAT32 | 7622 MiB  | Pi OS's `/boot/firmware/`: its own kernel, initramfs, overlays, `cmdline.txt`, `config.txt` |
| 3 | `PIOS_ROOT` | ext4  | 14566 MiB | Pi OS Lite rootfs |

Partition 1 is far larger than SLM-OS needs because it began as the whole
of an SLM-OS-only card; the procedure below makes it 512 MB.

---

## How `autoboot.txt` and `tryboot` select the OS

The Pi 5 bootloader reads `autoboot.txt` from the first FAT partition
before it picks which partition's `config.txt` and kernel to load. The
file on the lab card:

```ini
[all]
tryboot_a_b=1
boot_partition=2

[tryboot]
boot_partition=1
```

- **Normal power-on:** the `[all]` section applies, `boot_partition=2`,
  and Pi OS boots from partition 2.
- **Tryboot boot:** the `[tryboot]` section applies, `boot_partition=1`,
  and SLM-OS boots from partition 1.

The tryboot flag is set by a reboot request with the argument `tryboot`;
from the Pi OS shell:

```bash
sudo reboot '0 tryboot'
```

The flag is one-shot: the boot after the tryboot boot follows `[all]`
again, so when Pi OS is the default a plain power cycle is the way back
from SLM-OS. SLM-OS's own `kernel activate` also arms the tryboot flag,
but for its in-place kernel update ([`deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md));
it refuses a card with an active `autoboot.txt`, where that is not tested, and
a card without `tryboot.txt` ([`shell.md`](shell.md#what-kernel-activate-checks)).

**SLM-OS as the default.** On the lab card, `autoboot.txt` is renamed
`autoboot.txt.disabled`. With no `autoboot.txt` the firmware boots
partition 1, so a plain power-on boots SLM-OS and the deploy skill's
power cycles land in SLM-OS. Renaming it back makes Pi OS the default,
with SLM-OS on tryboot. With an SDWire, the rename is one labctl call
(power the board off first; `sdwire_update` does it if not):

```
sdwire_update(sbc_name="<sbc>", partition=1,
              renames=["autoboot.txt.disabled:autoboot.txt"], reboot=false)
```

and the reverse rename restores the SLM-OS default. Without an SDWire,
edit or rename the file from Pi OS (partition 1 is `/dev/mmcblk0p1`).
Swapping the `boot_partition` numbers inside the file is the other way to
change the default.

**Deploying to partition 1 does not change what boots.** A new SLM-OS
kernel on a card whose `autoboot.txt` is active is booted only by a
tryboot; a plain power cycle still boots Pi OS. Check partition 1 for
`autoboot.txt` before a deploy (the `/deploy-and-test` skill's card
check, [`deploy/pi5-sdwire.md`](deploy/pi5-sdwire.md) Step 2).

---

## Using Pi OS on the board

A Linux on the same hardware serves for:

- the Linux side of SLM-OS comparisons (benchmarks, network throughput,
  llama.cpp on the CPU against SLM-OS's CPU inference);
- `vcgencmd` and `rpi-eeprom-config` to inspect firmware state (never
  `rpi-eeprom-update`: see Gotcha 5);
- recovery: mounting partition 1 to fix SLM-OS's `config.txt` or kernel.

What is installed on the lab card's Pi OS is recorded in
[`lab-operations.md`](lab-operations.md). The Hailo AI HAT+ work that
first motivated this card is shelved ([`hailo.md`](hailo.md)).

---

## Creating a dual-boot card from scratch

These steps turn an SLM-OS-only card into a dual-boot card.
Repartitioning needs raw block-device access, so the card goes in the
host's own SD-card reader (the one exception to labctl-only card access,
[`deploy/README.md`](deploy/README.md)), not through an SDWire: labctl
owns the SDWire block devices, and their `/dev/sdX` names move between
cards. The steps cannot run from a Pi OS on the same card, which would be
running from the card being repartitioned.

`DEV` below is the card's block device; `${DEV}1` to `${DEV}3` are its
partitions.

### 0. Get the card onto the host

1. Power the board off with labctl (`power_off(sbc_name)`).
2. Remove the card from the board, or from its SDWire, and insert it in
   the host's own reader.
3. Identify it and set `DEV`:

```bash
lsblk -o NAME,SIZE,FSTYPE,LABEL,PARTUUID
# Find the SLMOS card: a FAT32 partition labelled SLMOS, on the host's
# own reader (not an SDWire). Then:
DEV=/dev/sdX    # check it twice before step 1
```

### 1. Shrink the SLMOS partition and create two new ones

This assumes a single SLMOS partition filling most of the card. If it
already leaves free space at the end, skip the shrink.

```bash
# Shrink partition 1 to ~512 MB
sudo umount ${DEV}1 2>/dev/null || true
sudo fsck.vfat -f ${DEV}1          # clean filesystem before resize
sudo fatresize -s 512M ${DEV}1     # or reformat after a backup
sudo parted ${DEV} resizepart 1 513MiB

# Create PIOS_BOOT (FAT32) and PIOS_ROOT (ext4) in the freed space
sudo parted -a optimal ${DEV} mkpart primary fat32 513MiB  1025MiB
sudo parted -a optimal ${DEV} mkpart primary ext4  1025MiB 100%
sudo mkfs.vfat -F 32 -n PIOS_BOOT ${DEV}2
sudo mkfs.ext4 -L PIOS_ROOT ${DEV}3
```

### 2. Populate the Pi OS partitions from the official image

```bash
# Download and decompress
wget https://downloads.raspberrypi.com/raspios_lite_arm64_latest
xz -dc raspios_lite_arm64_latest > raspios-lite.img

# Loop-mount the image's two partitions
LOOPDEV=$(sudo losetup -fP --show raspios-lite.img)
sudo mkdir -p /mnt/piosimg_boot /mnt/piosimg_root
sudo mount ${LOOPDEV}p1 /mnt/piosimg_boot
sudo mount ${LOOPDEV}p2 /mnt/piosimg_root

# Mount the card's new partitions
sudo mkdir -p /mnt/card2 /mnt/card3
sudo mount ${DEV}2 /mnt/card2
sudo mount ${DEV}3 /mnt/card3

# Boot partition: plain cp is fine (FAT32, no special bits)
sudo cp -av /mnt/piosimg_boot/. /mnt/card2/

# Rootfs: rsync -aHAX --numeric-ids, NOT plain cp: without these flags
# the setuid bits on sudo/passwd/su are lost.
sudo rsync -aHAX --numeric-ids /mnt/piosimg_root/ /mnt/card3/
sync
```

Check the setuid bits:

```bash
sudo find /mnt/card3 -perm -4000 -type f | wc -l   # about 16 on a fresh Pi OS Lite
sudo ls -la /mnt/card3/usr/bin/sudo                # -rwsr-xr-x
```

A count of 0, or `sudo` without the `s` bit, means the rootfs is broken:
run the rsync again with the flags above.

### 3. Point the Pi OS configs at the card's PARTUUIDs

The image's `cmdline.txt` and `/etc/fstab` name the image's own
PARTUUIDs, which are not on this card. Read the card's and patch both
files:

```bash
sudo blkid ${DEV}2 ${DEV}3          # PARTUUID="<card>-02", PARTUUID="<card>-03"
grep -o 'root=PARTUUID=[^ ]*' /mnt/card2/cmdline.txt   # the image's root PARTUUID

# root= in cmdline.txt must name partition 3
sudo sed -i 's/root=PARTUUID=[^ ]*/root=PARTUUID=<card>-03/' /mnt/card2/cmdline.txt

# /etc/fstab: boot is partition 2, root is partition 3
sudoedit /mnt/card3/etc/fstab
```

This step was missed on the lab card once: its `cmdline.txt` kept the
image's `root=PARTUUID=a9071b1f-02`, so Pi OS never mounted its root and
printed nothing from its kernel on the labctl console (the Pi OS kernel
puts no output on that UART before its root mounts), which looked like a
dead board. It now reads
`root=PARTUUID=1d0c498d-03` (read through labctl on 2026-12-08). A silent
console on a Pi OS boot is not proof that it failed: ping the board.

### 4. Pi OS `config.txt` additions for the lab

The image's `config.txt` leaves the GPIO 14/15 UART, which the lab's
console adapter reads, disabled. Append to `[all]`:

```bash
sudo tee -a /mnt/card2/config.txt > /dev/null <<'EOF'

# --- SLM-OS lab additions ---
enable_uart=1       # console on GPIO14/15 (the labctl serial adapter)
uart_2ndstage=1     # bootloader prints to the UART too
EOF
```

Without `enable_uart=1` Pi OS boots silently as far as labctl can see.
The lab card's Pi OS `config.txt` has these two lines (read 2026-12-08).
Add `dtparam=pciex1` as well only if a PCIe HAT on the external
connector is needed under Linux.

### 5. Enable SSH and create the `pi` user for the first boot

```bash
# Empty marker: Pi OS's first-boot script enables sshd when it sees it,
# then deletes it.
sudo touch /mnt/card2/ssh

# userconf.txt creates the `pi` user on the first boot. Format:
# pi:<crypt(3) SHA-512 hash>
HASHED=$(openssl passwd -6)        # prompts; nothing lands in shell history
echo "pi:${HASHED}" | sudo tee /mnt/card2/userconf.txt > /dev/null
```

The password is the owner's; it is not stored in the repo. For key login
(how agents connect), put an `authorized_keys` file in
`/mnt/card3/home/pi/.ssh/`, mode `0600`, owned by uid 1000.

Both the `ssh` marker and `userconf.txt` are consumed on the first boot.
A rootfs repopulated from the image later needs them again.

### 6. Write `autoboot.txt` to partition 1

```bash
sudo mkdir -p /mnt/card1
sudo mount ${DEV}1 /mnt/card1
sudo tee /mnt/card1/autoboot.txt > /dev/null <<'EOF'
[all]
tryboot_a_b=1
boot_partition=2

[tryboot]
boot_partition=1
EOF
```

This makes Pi OS the default. For SLM-OS as the default, name the file
`autoboot.txt.disabled` instead (or swap the partition numbers).

### 7. Clean up and return the card

```bash
sync
sudo umount /mnt/card1 /mnt/card2 /mnt/card3 \
           /mnt/piosimg_boot /mnt/piosimg_root
sudo losetup -d "$LOOPDEV"
```

Put the card back in the board, or in its SDWire and switch it to the
board (`sdwire_to_dut(sbc_name)`). Then with labctl:

```
power_on(sbc_name="<sbc>")
serial_capture(port_name="<sbc>", timeout=90, until_pattern="login:", tail=40)
```

On the first boot Pi OS enables sshd, creates the `pi` user, and leases
an address by DHCP, which should match the one labctl lists for the
board. If the capture stays silent, ping the board before concluding the
boot failed (step 3).

---

## Gotchas

1. **rsync without the setuid-preserving flags.** `cp -a` or `rsync -a`
   alone can drop the setuid bits. Symptom: `sudo: /usr/bin/sudo must be
   owned by uid 0 and have the setuid bit set`. Fix:
   `rsync -aHAX --numeric-ids`; audit with `find ... -perm -4000`.
2. **The image's PARTUUIDs.** `cmdline.txt` and `/etc/fstab` name the
   image's partitions (step 3). Symptom: no root, often with nothing on
   the console.
3. **`enable_uart=1` missing from Pi OS's `config.txt`.** No serial
   output through labctl although the board is running.
4. **One-shot marker files.** `ssh` and `userconf.txt` disappear after
   the first successful boot; that is expected.
5. **EEPROM auto-updates.** Pi OS's `rpi-eeprom` packages can install a
   newer bootloader, and any EEPROM after January 2025 breaks SLM-OS's
   RP1 UART (the kernel runs with no console output;
   [`pi5-baremetal-status.md`](pi5-baremetal-status.md) §"EEPROM
   Firmware Investigation"). Hailo's `hailo-all` package did this once.
   Recovery, from Pi OS:
   ```bash
   wget -O /tmp/pieeprom.bin \
     https://raw.githubusercontent.com/raspberrypi/rpi-eeprom/master/firmware-2712/old/default/pieeprom-2024-09-23.bin
   sudo rpi-eeprom-update -d -f /tmp/pieeprom.bin
   sudo reboot
   ```
   `vcgencmd bootloader_version` must then show `2024/09/23 14:02:56`.
   To stop a re-upgrade on the next boot:
   ```bash
   sudo systemctl mask rpi-eeprom-update.service
   sudo apt-mark hold rpi-eeprom rpi-eeprom-images
   sudo mv /usr/lib/firmware/raspberrypi/bootloader-2712/default \
          /root/eeprom-backup-default
   sudo mkdir /usr/lib/firmware/raspberrypi/bootloader-2712/default
   ```
   A newly built card needs these steps before its first `apt upgrade`.
   Whether a given lab card's Pi OS has them is not recorded here;
   check before upgrading packages on it.
6. **A leftover SLM-OS backup on partition 1.** The lab card holds a
   `kernel_2712.img.prev` from April 2026 and a
   `kernel_2712.img.pre-stab` from November 2026 (read 2026-12-27). The
   owner accepted both as the card's state on 2026-12-27: the deploy
   skill leaves them as found and backs the current kernel up under
   another name ([`lab-operations.md`](lab-operations.md), "Raspberry
   Pi 5 boards").

---

## Related documents

- [`deploy/pi5-sdwire.md`](deploy/pi5-sdwire.md): SDWire deploys to partition 1
- [`deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md): provisioning, host-side and in-place updates
- [`pi5-baremetal-status.md`](pi5-baremetal-status.md): EEPROM compatibility, SLM-OS `config.txt` keys
- [`lab-operations.md`](lab-operations.md): labctl use and per-board state

---

*Last updated: 8 December 2026 (D2 batch 5: SLM-OS default on the lab card, labctl MCP steps, PARTUUID pitfall, Linux-baseline purpose)*
