# jetson-nano-2 boot configuration (#25, C4 session 2026-11-30)

## As found

- BootOrder `0008,0001,0007,0009,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006`
  (BootCurrent 0001, UEFI SD Device). Firmware 36.4.7, Timeout 5 s.
- Boot0009 "SLM-OS Direct" and Boot000E "SLM-OS NVMe": both
  `HD(2,GPT,e0da98ce-ca90-42ed-9863-4d4262b4a3d3,0xed7c000,0x10028f)/File(\EFI\SLMOS\SLMOS.efi)`.
- NVMe ESP (`/dev/disk/by-partlabel/SLMOS-ESP`): `fsck.vfat -n` clean
  (6 files, 2260/130892 clusters); `\EFI\SLMOS\SLMOS.efi` 9127424 B sha256
  `56ee087dd17215f7a69fdf6af4fa717fe00d9396b1756aa822d51e933228786b`
  (a later builder deploy than the hash in PROGRESS.md);
  `\EFI\L4T\l4t.efi` sha256 `91db497c...696dcc` (unchanged); no `\EFI\BOOT`.
- `/usr/local/bin/slmos-kexec` sha256 `3d5e1901...a245b` (unchanged).

## Ways back to SD Linux (both verified before the BootOrder change)

A. Boot manager over serial. Power cycle; the firmware prints
   `F11   to enter Boot Manager Menu.` about 22 s after labctl `power_cycle`
   returns and waits 5 s. Capture until that line, then
   `serial_send keys=["F11"x5]` (the confirmation round trip is too slow
   for the 5 s window: get the serial_send token before the power cycle).
   In the menu pick "UEFI SD Device": `keys=["Down","Enter"]` (it is the
   second entry with both the as-found and the final BootOrder).
   - Verified with the as-found order: BootCurrent 0001, `/` on `/dev/mmcblk0p1`.
   - Re-verified after the change (three more times during the session):
     BootCurrent 0001, `/` on `/dev/mmcblk0p1`.
B. UEFI Shell. Same menu, "UEFI Shell" (third entry with the as-found
   order, fourth with the final order); the mapping table shows FS3 =
   NVMe partition 2 (`HD(2,GPT,E0DA98CE-...)`, the SLMOS-ESP). Type
   `FS3:` then `\EFI\L4T\l4t.efi` (one short command per line).
   - Verified with the as-found order: L4TLauncher boots the NVMe rootfs
     (BootCurrent 0007, `/` on `/dev/nvme0n1p1`); `/dev/mmcblk0p1` mounts
     from there, so the SD install and BootOrder can be repaired.

## Changes made (C4)

1. ESP: `\EFI\SLMOS\SLMOS.efi` replaced twice through
   `BOOT=none scripts/jetson-uefi-deploy.sh` (fsck clean before and after,
   fresh-mount sha256 checked). Final image: branch commit 171449ea,
   `slmos.bin` sha256
   `44f5accb2331495d7924edb369196cd9ea10589fd7f7ce715eab18b74a0865fc`.
2. BootOrder (from SD Linux, `efibootmgr -o`):
   `0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006`
   ("SLM-OS Direct" first; 0001 SD second, so a missing or unloadable
   `SLMOS.efi` falls through to SD Linux). No `\EFI\BOOT\BOOTAA64.efi`
   written.
3. `/root/slmos-25c4.elf` added on the SD rootfs (sha256
   `781b9b539c1cc2b250738d94a69c3173143c4b88a84c46ae438d6372cf03d723`,
   synced) for the kexec regression; `/root/kexec-25c4*.log` are its logs.

## Booting on demand (state left for the flap session)

- SLM-OS (UEFI-direct): labctl `power_cycle`. Prompt and DHCP on eth0
  (192.168.4.93) within about 47 s of power-on; usb0 gets 192.168.4.5.
  TCP shell on port 2323 on both addresses. The board was left running
  this, eth0 up.
- SD Linux: path A above (F11, Down, Enter). Linux answers on
  192.168.4.5 (USB adapter) and 192.168.4.93 (RJ45).
- kexec SLM-OS from SD Linux: `slmos-kexec /root/slmos-25c4.elf`
  (the RJ45 refuses there by design, rc=-21; USB networking works).

## Restoring the as-found default

From SD Linux (reached with path A):

```
efibootmgr -o 0008,0001,0007,0009,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006
```
