# Booting SLM-OS on Jetson Orin Nano directly from UEFI

SLM-OS can be launched by the Jetson's UEFI firmware as an EFI
application, with no Linux in the boot chain (#26). This guide covers
how the hand-off works, the one-time board setup, the build-deploy-test
loop, and what does and does not work after a UEFI-direct boot.

UEFI-direct is the only way SLM-OS boots on Jetson (ADR 0018,
[`0018-jetson-uefi-direct-only.md`](../adr/0018-jetson-uefi-direct-only.md),
#1252). A Jetson boot that does not come through the EFI stub, for example
a kexec from Linux, prints `unsupported entry: Jetson boots UEFI-direct
only (boot source: direct load); halting` right after the banner and
halts. The kexec path that preceded it is recorded in
[`docs/archive/setup/jetson-kexec.md`](../archive/setup/jetson-kexec.md).

**Status (2026-11-03):** boots to the `slmos>` shell 10/10 on
jetson-nano-2 (UEFI 36.4.7), and 10/10 on jetson-nano-1 with the
pre-#1088 build. On jetson-nano-1 the cold GPU bring-up and
`nvgpu cold check` also pass (scheduler and eviction, single boot, AI_SCHED=ON
build). Both boards: EL2 with VHE, 6 CPUs via PSCI, hardware
timer preemption on every CPU, serial console input and output, and
USB networking (#1084): SLM-OS powers XUSB up itself, enumerates the
onboard hub and the RTL8153 behind it, and gets a DHCP lease; 10/10
boots answered ping and the telnet shell. GPU compute works too
(#1088): SLM-OS brings GA10B up from cold during boot and runs the MNIST
pipeline on a channel it creates itself (see
[GA10B cold bring-up](#ga10b-cold-bring-up)); 10/10 consecutive
UEFI-direct boots completed the bring-up and returned the expected
MNIST result on the GPU, and `slm.model_infer_file` classifies the ten
MNIST test digits correctly on the GPU. The scheduler MLP, the eviction
Q-net and the operator library (SLM per-op kernels) run on the same
channel (#1092).

**Status (2026-11-30):** the onboard RJ45 works after a UEFI-direct boot
(#25): SLM-OS brings PCIe C8 up from cold and drives the RTL8168 as
`eth0` (see [Onboard RJ45](#onboard-rj45-rtl8168-on-pcie-c8-25)), and
jetson-nano-2 now boots UEFI-direct SLM-OS by default
([boot order](#jetson-nano-2-boot-order-uefi-direct-slm-os-is-the-default)).

---

## How the hand-off works

```
UEFI (EL2, E2H=0, MMU on)
  │  loads slmos.bin (PE32+) at an address of its choosing
  ▼
boot.S real_start ── x1 = EFI system table? ──no──► direct-load path
  │ yes                                             (QEMU -kernel; on Jetson
  │                                                  kernel_main refuses it)
  ▼
efi_stub_entry()                                  (MMU on, ConOut alive)
  1. find the DTB in the EFI configuration table;
     ask EFI_RNG_PROTOCOL for a 32-byte boot seed
     into slmos_boot_entropy (.data, #1308)
  2. GetMemoryMap; check the link-address range   ── unsafe ──► return
     with efi_check_relocation()                     EFI_LOAD_ERROR to
     read \slmos\models\*.gguf (non-fatal), re-check  UEFI (next boot
  3. ExitBootServices                                 option runs)
  4. install the early VBAR_EL2 fault handler
  5. record slmos_boot_source = UEFI (.data)
  5a. primary path: copy code + .data (+ .got) to the
     link address and zero the BSS, caches on, and set
     slmos_efi_prerelocated = 2 (decided before step 3)
  6. DC CIVAC the loaded image, the destination
     and the DTB to the PoC
  ▼
boot.S .Lefi_continue                              (no stack use)
  7. mask IRQ/FIQ/SError
  8. MMU + caches off in the regime UEFI left active
     (E2H=0 → SCTLR_EL2 / TLBI ALLE2)
  9. fallback only (flag 1): copy code + .data (+ .got)
     to the link address; IC IALLU either way
 10. br into the copy ──► normal Jetson EL2 setup (VHE on),
                          primary_cpu (BSS clear on the
                          fallback only), kernel_main
```

Step 5a is the primary relocation path (#25). The stub decides before
ExitBootServices, and prints the decision through ConOut, whether the copy
may run with UEFI's MMU, translation tables and stack still live:
`efi_prereloc_allowed()` requires every memory-map descriptor overlapping
`[link_base, link_base + image_size)` to be `EfiConventionalMemory`, and the
current SP ± 64 KB to lie outside that range. The rule is checked again,
without boot services, on the map ExitBootServices accepted (the stub's
last prints can change the map); if it fails there the stub falls back
and kernel_main prints `prerelocated: downgraded after EBS`. On the fast
path the console shows `reloc: stub copy, caches on` and kernel_main
prints `prerelocated flag: 2`. Otherwise it shows `reloc: boot.S copy, caches off`,
the flag stays 1, and boot.S does the copy (step 9) and primary_cpu the BSS
clear with the caches off, which took about 21 s on jetson-nano-2 (the
fast path takes 16 ms; all 20 boots of the #25 C4 run took it,
`docs/evidence/nic-25/slmos/c4/boot_checks.txt`). The
`mm` lines printed before ExitBootServices list the descriptors under the
link range (`link`); on jetson-nano-2 one type 07 (ConventionalMemory)
descriptor of 0x3E000 pages starts at 0x80000000, so the primary path
applies.

Design decisions:

- **Relocate to the link address instead of adding a `.reloc` section.**
  The kernel is linked to run with PA == link address (`0x80000000` on
  Jetson); linker symbols, function-pointer tables, `smp_boot.S`
  literals and the identity-mapped page tables all assume it (a direct
  ELF load provides exactly that). Applying PE base relocations would
  still leave the kernel at a different physical address than every one
  of those assumptions. Copying the image restores the invariant for the
  whole kernel at once. Jetson UEFI never grants `0x80000000` to the PE
  loader (the image lands near `0x25C870000`), but the range is
  ConventionalMemory in the UEFI map and therefore the OS's after
  `ExitBootServices`.
- **Check before committing.** `efi_check_relocation()`
  (`kernel/arch/arm64/efi_stub.c`) refuses the copy when the destination
  holds anything that must survive `ExitBootServices` (runtime services,
  ACPI, MMIO, reserved), is not fully described by the map, overlaps the
  loaded image, or contains the DTB. It runs before `ExitBootServices`,
  so a refusal returns `EFI_LOAD_ERROR` to the firmware, which moves on to
  the next boot option instead of hanging the board.
- **ImageBase is the link address** (`.quad _start` in the PE header), so
  firmware that can honour it (QEMU's) loads the image in place and no
  copy is needed.
- **Cache maintenance by VA.** Everything used after the MMU goes off is
  cleaned with `DC CIVAC` while UEFI's identity map is still live, and
  the MMU is switched off in assembly that touches no stack. See
  [Findings](#findings) for why the previous set/way approach failed.
- **Boot source.** `slmos_boot_source` (`kernel/include/boot_source.h`)
  records whether the EFI stub ran (`BOOT_SOURCE_UEFI`) or the image was
  loaded directly (`BOOT_SOURCE_DIRECT`: QEMU `-kernel`, the Pi 5
  firmware, x86-64 Multiboot2). On Jetson, `kernel_main` refuses
  anything but `BOOT_SOURCE_UEFI` (`jetson_refuse_unsupported_entry()`,
  which checks `boot_entry_supported()`) right after `uart_init()`, before
  `dtb_parse`; on refusal it prints the banner and then the `unsupported
  entry` line (ADR 0018; `make check-jetson-entry-order` keeps the
  call between `uart_init()` and `dtb_parse`). It lives in `.data` so
  the value written by the stub survives the copy and the BSS clear.
- **Boot entropy (#1308).** The firmware DTB has no `/chosen/rng-seed` or
  `kaslr-seed`, so the stub asks the firmware's EFI_RNG_PROTOCOL for 32 bytes
  before ExitBootServices and leaves them in `slmos_boot_entropy`
  (`kernel/include/boot_entropy.h`); `rng_init` absorbs and wipes them.
  A `.data` record, not a DTB property: the stub only reads the
  firmware's DTB, and adding a property would mean reallocating it. The
  console says `[slmos] rng: EFI_RNG_PROTOCOL seed, 32 bytes` or `rng: no
  EFI_RNG_PROTOCOL, jitter-only entropy`; the kernel's `[RNG] init:` line
  ends in `efi_rng=32B` or `efi_rng=absent`. Without the protocol the
  boot keeps the jitter-only entropy (and the `RNG firmware seed absent`
  WARN) it had before.

---

## One-time board setup

The layout below is what jetson-nano-2 runs (set up 2026-11-02). As set
up, it keeps SD-card Linux as the default boot and the recovery path, so
every UEFI-direct attempt is one-shot and a power cycle returns the
board to Linux. Since 2026-11-30 jetson-nano-2's BootOrder starts
"SLM-OS Direct" instead, with SD Linux second as the fall-through and
the recovery path (see
[jetson-nano-2 boot order](#jetson-nano-2-boot-order-uefi-direct-slm-os-is-the-default)).

| Medium | Partition | Role |
|---|---|---|
| microSD | `mmcblk0p1` APP (ext4) | JetPack R36.4.7 — deploy host and recovery (the default cold boot except on jetson-nano-2 since 2026-11-30) |
| microSD | `mmcblk0p10` esp | L4TLauncher (stock) |
| NVMe | `nvme0n1p1` APP (ext4, 118.7 GiB) | spare L4T rootfs (bootable through entry `000E` with the stock launcher) |
| NVMe | `nvme0n1p2` SLMOS-ESP (FAT32, 512 MiB) | `\EFI\SLMOS\SLMOS.efi` — the SLM-OS image |

Steps, run from SD-card Linux (the NVMe rootfs must not be mounted):

```bash
# Back up the partition table, then shrink the ext4 rootfs and add an ESP.
sgdisk --backup=/root/nvme0n1-gpt-backup-$(date +%Y%m%d).bin /dev/nvme0n1
e2fsck -f -y /dev/nvme0n1p1
resize2fs /dev/nvme0n1p1 115G
# Recreate p1 with the same start, PARTUUID and name, ending 512 MiB early.
sgdisk -d 1 -n 1:2048:249020415 -t 1:8300 -c 1:APP \
       -u 1:<original PARTUUID> /dev/nvme0n1
sgdisk -n 2:249020416:0 -t 2:EF00 -c 2:SLMOS-ESP /dev/nvme0n1
partprobe /dev/nvme0n1
resize2fs /dev/nvme0n1p1           # grow back to fill p1
mkfs.vfat -F 32 -n SLMOS-ESP /dev/nvme0n1p2

# Boot entry for the image, WITHOUT touching BootOrder (-C).
efibootmgr -C -d /dev/nvme0n1 -p 2 -L "SLM-OS NVMe" -l '\EFI\SLMOS\SLMOS.efi'
```

The sector numbers are for the 119.2 GiB SPCC drive on jetson-nano-2;
take the end of the disk from `sgdisk -p`.

A 512 MiB ESP cannot hold a model for `/boot/models` (the Qwen2.5-1.5B
GGUF is 1.1 GB). jetson-nano-1's ESP was grown to 4 GiB on 2026-12-07 the
same way, ending `p1` 4 GiB before the end of the disk; its layout is in
`docs/lab-operations.md`, with jetson-nano-2's.

`scripts/jetson-uefi-deploy.sh` boots through "SLM-OS NVMe" with BootNext.
An entry created with `-C` is not in BootOrder, so the F11 boot menu does
not list it. The menu's SLM-OS option is a second entry, "SLM-OS Direct"
(Boot0009 on jetson-nano-2). In the as-found order it sat in BootOrder
after the UEFI Shell; on jetson-nano-2 it is first since 2026-11-30
(#25), so it is also the default boot there. It must point at the same NVMe file, or the menu boots something the deploy
never updated. Until 2026-11-07 it pointed at `\EFI\BOOT\SLMOS.efi` on the
SD card's L4T ESP (`mmcblk0p10`), an April 2026 build that stopped the
board with a CBB "RAS Uncorrectable Error in IOB". To recreate it:

```bash
order=$(efibootmgr | sed -n 's/^BootOrder: //p')
efibootmgr -b 0009 -B
efibootmgr -C -d /dev/nvme0n1 -p 2 -L "SLM-OS Direct" -l '\EFI\SLMOS\SLMOS.efi'
efibootmgr -o "$order"   # if the new entry got another number, put it in 0009's place
```

The SD card has no SLM-OS partition; only the NVMe `SLMOS-ESP` holds the
SLM-OS image.

Do **not** put `\EFI\BOOT\BOOTAA64.efi` on the NVMe ESP. The firmware's
own NVMe entry (`0008`) boots that removable-media path; in the
as-found BootOrder it is first, so with the file present every cold boot
would start SLM-OS and the board would no longer fall back to Linux on a
power cycle. Without it, `0008` fails and the firmware continues to the
SD card. Making SLM-OS the default is done with BootOrder instead (as on
jetson-nano-2), which keeps the SD entry as a fall-through.

### Provisioning a board from scratch

jetson-nano-1 was rebuilt into the same layout on 2026-11-03 (#1043),
starting from a USB Force Recovery flash. The steps, in order:

1. **Flash QSPI + microSD from the host.** Close the recovery strap
   (labctl `enter_recovery`), check that exactly one `0955:7523 APX`
   device is on the host's USB, then from an R36.4.4 BSP whose
   `bootloader/tos-optee_t234.img` is the patched TOS
   (`tools/tfa-patches/README.md`):
   `sudo ./flash.sh jetson-orin-nano-devkit-super mmcblk0p1` (about
   20 min). Root SSH keys can be baked in beforehand at
   `rootfs/root/.ssh/authorized_keys`.
2. **Upgrade to R36.4.7 with apt.** R36.4.7 is not on NVIDIA's download
   archive (the BSP archive goes from 36.4.4 to 36.5.0); it ships only
   as the JetPack 6.2.x OTA in the `r36.4` apt channel.
   `apt-get dist-upgrade` installs it and the
   `nvidia-l4t-bootloader` postinst tries to stage the bootloader
   capsule. On nano-1 that step reported "Trigger Capsule update is
   done" but staged nothing (it runs `fwupdtool install-blob` with its
   output discarded, while fwupd itself is being upgraded), so the
   first reboot stayed on UEFI 36.4.4. Staging the capsule by hand
   works:
   ```bash
   mkdir -p /boot/efi/EFI/UpdateCapsule
   cp /opt/ota_package/t23x/TEGRA_BL_3767_super.Cap /boot/efi/EFI/UpdateCapsule/
   printf '\x07\x00\x00\x00\x04\x00\x00\x00\x00\x00\x00\x00' > /tmp/osind.bin
   dd if=/tmp/osind.bin of=/sys/firmware/efi/efivars/OsIndications-8be4df61-93ca-11d2-aa0d-00e098032b8c bs=12
   systemctl reboot
   ```
   A capsule updates the inactive bootloader slot and switches to it,
   so do it twice to put 36.4.7 on both slots (`nvbootctrl
   dump-slots-info`, `/sys/class/dmi/id/bios_version`).
3. **Put the patched BL31 back.** The capsule installs NVIDIA's stock
   TOS. Re-enter recovery and run
   `sudo ./flash.sh -k A_secure-os jetson-orin-nano-devkit-super mmcblk0p1`,
   then the same with `B_secure-os`. The RCM cold boot at the end of a
   flash does not re-sample the strap, so power-cycle the board (with
   the strap still closed) between the two. Verify with a
   `COOP_PREEMPT=OFF` build (the default) once SLM-OS boots (step 7):
   `timdiag`'s `timer_handler_count` must advance.
4. **Make the microSD install the deploy host.**
   `scripts/jetson-uefi-deploy.sh` runs everything over SSH as root, so
   the install needs root SSH login (key or the lab password), its
   address recorded in labctl, and `efibootmgr` and `fsck.vfat`
   (`dosfstools`); `nvme` (`nvme-cli`) is used for the drive cache flush
   when present. Nothing else from SLM-OS is installed on Linux: no
   kernel module, helper or patched driver.
5. **Make the NVMe.** Partition it as `APP` (ext4) plus a 4 GiB
   `SLMOS-ESP`, large enough for a model under `\slmos\models`
   (`sgdisk -o -n 1:2048:-4G -c 1:APP -n 2:0:0 -t 2:EF00
   -c 2:SLMOS-ESP`), copy the running rootfs
   (`rsync -aAXH --one-file-system`), then in the copy change every
   `root=/dev/mmcblk0p1` in `/boot/extlinux/extlinux.conf` to
   `root=/dev/nvme0n1p1` and mark the `/boot/efi` line in `/etc/fstab`
   `nofail`.
6. **Prove the ESP and entry before staging SLM-OS.** Copy
   `/boot/efi/EFI/BOOT/BOOTAA64.efi` (L4TLauncher) to
   `\EFI\SLMOS\SLMOS.efi`, create the entry with `efibootmgr -C`, boot
   it once with `efibootmgr -n`, and check that `findmnt -n -o SOURCE /`
   says `/dev/nvme0n1p1`. If the copy still said `mmcblk0p1`, the
   launcher would boot the microSD rootfs and the check would pass
   without proving anything. A power cycle must then return to the
   microSD. Also leave a copy at `\EFI\L4T\l4t.efi` on the same ESP:
   it is what the UEFI Shell recovery path in
   [Troubleshooting](#troubleshooting) runs.
7. **Deploy SLM-OS and check the provisioning.** Deploy with
   `scripts/jetson-uefi-deploy.sh` as below (or the `/deploy-and-test`
   skill). Before the first deploy and after it,
   `scripts/jetson-uefi-deploy.sh --check <board-ip> [sha256]` must exit
   0 and print `esp: fsck clean`, the `\EFI\SLMOS` listing (with
   `SLMOS.efi`'s sha256 equal to the build's after the deploy), no
   `BOOTAA64.efi` warning, and the "SLM-OS" boot entries. On the first
   UEFI-direct boot, `kernel status` on the serial console must print
   `running kernel: SLM-OS <v> (build <stamp>, sha <short sha>)` with the
   build's short sha. An `unsupported entry` line after the banner means
   the board did not boot through the EFI stub.

After a Linux shutdown, jetson-nano-1 needs its outlet off for at least
14 s before it powers back on. With anything shorter it stays off: no
APX device and a silent console, which on the way into recovery looks
like a strap problem. This was measured on 2026-11-03 in 1 s steps from
5 s. Disconnecting the USB-C cable made no difference, so the port is
not back-feeding the board. The board's labctl cycle delay is set to
15 s, so `power_cycle`, `enter_recovery` and `exit_recovery` wait that
long by default.

---

## Models on disk

The stub reads `\slmos\models\*.gguf` through the firmware's file
protocols, so a model is available after a cold boot with no host
(decision and alternatives:
[ADR 0002](../adr/0002-uefi-model-delivery.md)). The ESP is too small for
a model, so it goes on an ext4 partition. From SD Linux:

```bash
mount /dev/nvme0n1p1 /mnt
mkdir -p /mnt/slmos/models
cp /root/qwen2.5-1.5b-instruct-q4_k_m.gguf /mnt/slmos/models/
sync
sha256sum /mnt/slmos/models/*.gguf
umount /mnt

# Fallback copy on the SD rootfs; a hard link costs no space.
mkdir -p /slmos/models
ln /root/qwen2.5-1.5b-instruct-q4_k_m.gguf /slmos/models/
sync
```

Then, after `scripts/jetson-uefi-deploy.sh`:

```
slmos> ls /boot/models
slmos> slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
```

Limits: 4 files, 2 GiB per file, and half of the `0x100000000..0x240000000`
window in total. A file name is ASCII and at most 63 bytes. NVMe volumes are
read first; the first copy of a file name wins, and a failed read falls back
to the next volume. Any failure prints a `[slmos] model` line and the boot
continues without that file. The kernel checks the magic and hash again
before reserving the pages; `Boot model ...: failed its check` means the
file was dropped.

`slm load` on these paths is zero-copy, and `slm unload` leaves the pages
reserved, so the same file can be loaded again without a reboot.

CPU inference on this model is the first number on this boot path, measured
after a cold boot with EMC at 3199 MHz: the 64-token prompt
`bench/475/prompts/p1.txt`, greedy, `--gpu cpu`, 256 tokens gives TTFT 155.8 s
and 0.400 tok/s. The forward path is single-threaded, so `--threads 4` has no
effect yet. EMC at 204 MHz gives 165.6 s and 0.384 tok/s, so memory clock is
not what limits the CPU path. `slm load` does feel it: 590 ms at 204 MHz.

To test cold boots with `boot_test`:

- **jetson-nano-2** (BootOrder `0009,0001,0008,...` since 2026-11-30):
  a plain power cycle already boots `\EFI\SLMOS\SLMOS.efi` through
  "SLM-OS Direct", so stage the image from SD Linux (reached first
  through path A of "Ways back to SD Linux") with `BOOT=none
  scripts/jetson-uefi-deploy.sh <board-ip>` and run `boot_test`; no
  `BOOTAA64.efi` is needed (entry `0008` is reached only if `0009` and
  `0001` both fail). Afterwards reach SD Linux with F11 → "UEFI SD
  Device" (see "Ways back to SD Linux" below).
- **A board with the as-found order** (SD Linux first by fall-through,
  e.g. jetson-nano-1): copy the image to `\EFI\BOOT\BOOTAA64.efi` on the
  NVMe ESP so entry `0008` boots it on every power cycle, with
  `scripts/jetson-uefi-deploy.sh --put <board-ip> build/kernel/slmos.bin
  EFI/BOOT/BOOTAA64.efi`. Return to Linux through the boot manager
  (F11 → "UEFI SD Device", same procedure as below), delete the file with
  `scripts/jetson-uefi-deploy.sh --rm <board-ip> EFI/BOOT/BOOTAA64.efi`,
  and check that a power cycle reaches SD Linux. Never copy or delete it
  by hand: these two steps were the ones followed by hard power cycles
  in #1187, and the script's flush and on-disk check are what keep the
  write from being lost.
- **Same board, no ESP default change** (#1311): `scripts/jetson-uefi-loop.sh
  <board-ip> arm <N>` installs a counted boot hook on SD Linux that, for
  the next N Linux boots, sets BootNext to "SLM-OS NVMe" and reboots; then
  `boot_test(..., expect_pattern="slmos>")` runs unattended (each run is
  power-on, SD Linux, reboot, SLM-OS) and `jetson-uefi-loop.sh <board-ip>
  disarm` removes the hook, its state and any BootNext it left. BootOrder
  and the ESP are not written. These are warm resets from Linux, not cold
  boots: use `BOOTAA64.efi` above for a cold-boot measurement. Measured
  on jetson-nano-1 (2026-12-02, its installed `SLMOS.efi`, build
  20261130031517): `arm 9`, then three `boot_test(runs=3, timeout=240)`
  calls, 9/9 PASS at 125-128 s per run (power-on, SD Linux, the hook's
  15 s cancel window, reboot, SLM-OS); the next power cycle stayed at SD
  Linux (`remaining=0`), and after `disarm` the ESP, BootOrder and
  BootNext matched the record taken before `arm`. With
  `ENTRY_LABEL="SLM-OS Session"` the loop boots the session image written
  by `jetson-uefi-deploy.sh --session`, so `SLMOS.efi` is never replaced.

---

## Build, deploy, test

```bash
make kernel PLATFORM=JETSON_ORIN_NANO          # produces build/kernel/slmos.bin
scripts/jetson-uefi-deploy.sh <board-ip>       # IP from labctl lab://sbcs
```

`scripts/jetson-uefi-deploy.sh` waits for SD Linux to answer SSH, runs
`fsck.vfat -n` on the ESP (it refuses to write to a FAT that reports
errors), copies the image to `\EFI\SLMOS\SLMOS.efi`, unmounts, flushes
the drive's write cache, drops the page and buffer caches, runs
`fsck.vfat -n` again and checks the sha256 from a fresh read-only mount
(FAT hygiene, #1187), then sets `efibootmgr --bootnext` to the
"SLM-OS NVMe" entry and reboots with `systemctl reboot`. `BOOT=none`
stops after the verified write (no BootNext, no reboot), for a board
whose BootOrder already starts SLM-OS.

The flush is what makes a hard power cycle after the script safe. The
SPCC drive on jetson-nano-2 has its volatile write cache on
(`/sys/block/nvme0n1/queue/write_cache` reads `write back`; NVMe feature 6
is 1, checked 2026-12-02), and vfat has no `sync_fs`, so neither `sync`
nor `umount` sends the drive a FLUSH: before #1187 an ESP update made
with `sync` and `umount` was lost to a `power_cycle` 22 s later, and the
stale directory entry later cross-linked with `SLMOS.efi`. The script
now `fsync`s the partition's block device (the kernel sends a FLUSH) and
runs `nvme flush` after the unmount, and only then checks: dropping the
caches first means the after-write `fsck` and sha256 read the drive, not
the copy in memory that the old check saw. Any other write to the ESP
goes through the same steps with `--put <ip> <file> <esp-path>` and
`--rm <ip> <esp-path>`; `--check <ip> [sha256]` runs the read-only half
(fsck, caches dropped, sha256, `\EFI\SLMOS` listing, BootCurrent /
BootNext / BootOrder).

Rollback and session images (#1310), all with the same transaction:

| Command | What it does |
|---|---|
| `jetson-uefi-deploy.sh <ip> <image>` | Copies to `SLMOS.new`, renames `SLMOS.efi` to `SLMOS.efi.prev`, then `SLMOS.new` to `SLMOS.efi`; BootNext "SLM-OS NVMe" and reboot (`BOOT=none`: neither). A leftover `SLMOS.efi.prev` stops it with `PREV_EXISTS` (exit 3) unless `PREV=replace`; `PREV=none` overwrites with no backup. With no `SLMOS.efi` on the ESP it writes an empty `SLMOS.efi.none` marker (`NO_ORIGINAL`) |
| `--restore <ip>` | Renames `SLMOS.efi.prev` back over `SLMOS.efi` (after `NO_ORIGINAL`: deletes `SLMOS.efi` and the marker). `NOTHING_TO_RESTORE`, exit 4, if neither is there |
| `--clear-prev <ip>` | Deletes `SLMOS.efi.prev` and the marker (after a deliberate keep) |
| `--session <ip> <image>` | Writes `SESSION.efi`, creates the entry "SLM-OS Session" (`\EFI\SLMOS\SESSION.efi`, outside BootOrder) if missing, BootNext to it and reboot. `SLMOS.efi` is untouched, so the next plain power cycle boots the board's default again |
| `--session-clear <ip>` | Deletes `SESSION.efi`, the entry, and a BootNext still pointing at it |
| `--bootnext <ip>` / `--clear-bootnext <ip>` | BootNext "SLM-OS NVMe" and reboot, or delete a pending BootNext; no ESP write |

The firmware does take a second entry and path: on jetson-nano-2
(2026-12-02) a session image built at `90bb8063` booted through BootNext
to "SLM-OS Session" (Boot000F) while `SLMOS.efi` held the as-found image,
and the next plain `power_cycle` booted the as-found image again
(`kernel status` sha `c5e1e44e`). Exit status: 0 when every check passed
(a reboot, if any, was started last, in the background); non-zero means
no BootNext was set and no reboot was started. Exit 5, `ESP_NOT_PRESENT`
("ESP device not present"), means `/dev/disk/by-partlabel/SLMOS-ESP` did
not appear within `ESP_WAIT_SECS` (default 30) after ssh answered: right
after SD Linux boots, ssh can answer before udev has probed the NVMe
(#1328, the link appeared ~6 s later). Nothing was read or written; retry
once after 10 s. It is not a FAT error, unlike `fsck.vfat -n reports
errors`. `make test` runs
`scripts/tests/test-jetson-uefi-deploy.sh`, which checks that order and
the failure paths (dirty FAT before or after, a lost write) with
stubbed board commands.
Then capture the console with labctl:

```
serial_capture(jetson-nano-2, timeout=120,
               until_pattern="slmos>|Unhandled Exception|Powering off|ABORT")
```

From the SD-Linux reboot to the prompt takes about 40 s. To go again,
`power_cycle` the board (BootNext was consumed, so it returns to SD
Linux on a board with the as-found BootOrder) and rerun the script. On
jetson-nano-2, whose BootOrder starts SLM-OS, reach SD Linux through the
boot manager first and deploy with `BOOT=none` (see
[jetson-nano-2 boot order](#jetson-nano-2-boot-order-uefi-direct-slm-os-is-the-default)).

The pre-`ExitBootServices` stub prints its decisions on the console:

```
[slmos] A efi_entry
[slmos] CurrentEL=0x0000000000000008
[slmos] HCR_EL2  =0x0000000088000000
[slmos] load     =0x000000025C870000
[slmos] link     =0x0000000080000000
[slmos] size     =0x0000000001950000
[slmos] fdt      =0x00000002679DF000
[slmos] fdt_size =0x00000000000F39DC
[slmos]  mm 07 0x0000000080000000 +0x0003E000 link
[slmos]  mm 01 0x000000025C863000 +0x00001960 load
[slmos]  mm 04 0x0000000266CAC000 +0x00003CA4 fdt
[slmos] reloc: copy to link address after EBS
[slmos] C calling ExitBootServices
EL2
...
[INFO] Boot source: UEFI-direct (EFI stub)
```

`mm` lines are UEFI memory descriptors (type, start, pages) for the
link range, the loaded image and the DTB. A `reloc: ABORT ...` line
names the reason the relocation was refused; the board then continues
to the next boot option.

### Host-side checks

| Check | What it covers |
|---|---|
| `make test` | `kernel/tests/test_boot_entropy.c` (#1308): `efi_rng_fetch()` against a fake firmware (EFI_RNG_PROTOCOL present, absent, NULL interface, GetRNG error, GetRNG overrunning its buffer) and the record hand-off; also built natively by `make test-boot-entropy-host`. `kernel/tests/test_efi_reloc.c`: relocation decisions on synthetic memory maps, boot-source default. `kernel/tests/test_boot_models.c`: the model loader against a fake firmware (every failure path), range picking, kernel checks, reservation, `/boot/models`, zero-copy load |
| `make test-qemu-uefi` | Boots the QEMU_VIRT `slmos.bin` under QEMU's AArch64 UEFI (AAVMF) three times and asserts each boot's lines: in place (`prerelocated flag: 1`, not applicable); with ImageBase forced to a non-RAM address so the stub must relocate (`prerelocated flag: 2`, stub copy with caches on); and the same with the test-only veto (`PRERELOC_VETO=1`), so boot.S takes the caches-off fallback (`prerelocated flag: 1`, `boot.S fallback (test veto)`). The in-place boot has no RNG device, so the firmware has no EFI_RNG_PROTOCOL (`efi_rng=absent`); both relocated boots add virtio-rng-pci (`QEMU_RNG=on`), so the stub's seed must reach `rng_init` through both copy paths (`efi_rng=32B`, #1308). Then `scripts/test-qemu-uefi-models.sh` boots with a small GGUF on the virtual disk and with no file, a read error (QEMU blkdebug), a file too big and no memory. Needs `qemu-efi-aarch64` and `mtools` |
| `make test-jetson-uefi-layout` | Structural checks on the Jetson ELF: early VBAR table, MMU-off arms, VA cleaning (no set/way), ImageBase == link address, HCR_EL2 read-modify-write, inherited PAN cleared after the E2H flip (#1079), nothing with file contents past `__data_end` (#1224) |
| `make check-cam-i2c-cold-order` | The cam_i2c cold sequence reaches BPMP and the controller only through its ops table, and `main.c` / `imx219.c` call the right entry points (#1235) |
| `make check-pcie-c8-cold-order` | The PCIe C8 cold bring-up order (#25): `vpcie3v3` (PAA.05) enabled and REFCLK un-overridden before PERST# release, the block powered before the first C8 MMIO access and the power predicate tested first, and the boot hook called once after `bpmp_init`, deciding UEFI-direct only; the self-test (`scripts/tests/test-check-pcie-c8-cold-order.sh`) shows each rule failing when its order is reversed |
| `make check-c8-guard` | C8 MMIO is reached only through the C8 power guard (`pcie_c8_guard.h`), whose refusals return distinct codes (#25) |
| `make check-nic25-wiring` | Two #25 call sites no QEMU test reaches: `efi_stub_entry` re-checks the caches-on prerelocation with `efi_prereloc_final()` after ExitBootServices, before the decision is published and the copy runs; lwIP's `tcp_in.c` drops a PAWS-failing segment with an ACK (`tcp_paws_drop`) |
| `make check-imx219-session` | Every IMX219 register write goes through `imx219_session_write_table`, and every public `imx219_*` function is a thin locking wrapper except the three bus-level ones (`imx219_cam_bus_rc_from_init`, `_is_wedged`, `_note_boot_bring_up`); within `imx219.c`, the cam_i2c bring-up is reached only from `imx219_cam_bus_check` and `imx219_power_on_hw` (#1235) |

`scripts/qemu-uefi-boot.sh` is the script behind `test-qemu-uefi`; it
accepts `FORCE_IMAGE_BASE=`, `QEMU_ACPI=` and `QEMU_RNG=on` for manual runs, and the
variables its header lists for models and shell input.

---

## What works after a UEFI-direct boot

| Area | State |
|---|---|
| Console | UARTC output; input through the TCU HSP mailbox |
| CPUs | 6 online at EL2h through PSCI `CPU_ON`, NDIVs equalised to CPU 0's (1728 MHz) |
| Preemption | Hardware timer ticks on every CPU (patched BL31) |
| Memory | The PMM regions skip the OP-TEE carveout (~6.7 GB usable); UEFI's only firmware-owned RAM below `0x240000000` is 128 KB of RuntimeServicesData at `0xFFFE0000`, which the PMM range already stops at |
| BPMP | IVC handshake and MRQ calls work |
| USB / network | Works (#1084). `xhci_init` brings XUSB up from cold (see [XUSB cold bring-up](#xusb-cold-bring-up)); the hub on usb2-1 and the RTL8153 behind it enumerate, CDC-ECM binds; DHCP, ping and the telnet shell work. USB2 only: the SuperSpeed lanes are not used |
| Camera RCE | Works: `rcediag` completes HELLO, PING and `CH_SETUP`. MB2 loads the RCE firmware before UEFI, and `camrtc_init` powers RCE through BPMP |
| Camera I2C / IMX219 | Works (#1235; see [IMX219 camera](#imx219-camera-1235)): `imx219` reads CHIP_ID 0x0219, `csidiag` captures (status=1), and Lua capture, `camera_sweep.lua`, `camera_flatfield.lua` and `demo_imx219_mnist.lua` run |
| GPU | Works (#1088). Brought up from cold during boot (see [GA10B cold bring-up](#ga10b-cold-bring-up)); the MNIST GPU pipeline (`slm.gpu_run_mnist`, `slm.model_infer_file` with `gpu use inference on`) runs on an SLM-OS-created channel. The sched and eviction GPU consumers and the operator library run on the same channel (#1092, PR #1095; see [Scheduler and eviction GPU consumers](#scheduler-and-eviction-gpu-consumers-1092)) |
| PCIe | The generic PCIe layer has no Jetson backend (`pcie: no backend available`). PCIe C8, the only root complex SLM-OS uses on Jetson, is brought up by its own cold run (#25) |
| Onboard RJ45 | Works (#25; see [Onboard RJ45](#onboard-rj45-rtl8168-on-pcie-c8-25)): C8 cold bring-up, RTL8168 as `eth0` beside `usb0`, DHCP, telnet, iperf3 TCP/UDP at or above stock Linux, 1 GiB to-DUT about 0.2 % behind its best case |
| Models from disk | Works ([ADR 0002](../adr/0002-uefi-model-delivery.md), [Models on disk](#models-on-disk)): a 1.04 GiB GGUF reads in 780 ms from NVMe, 68 s from SD; 20/20 cold boots verified it, 55.6 s from power-on to `slmos>`; `slm load` takes 346 ms |
| Memory clock | UEFI leaves EMC at 204 MHz. Right after `bpmp_init`, `main.c` asks BPMP's bandwidth manager for a 3199 MHz floor (finding 18); the rate is checked after every boot step and every 2 s after boot. `clocks` shows the rates and the check counters, `clocks emc <MHz>` requests another floor |

### Onboard RJ45 (RTL8168 on PCIe C8, #25)

Works after a UEFI-direct boot. The Super Developer Kit's RJ45 is a
Realtek RTL8168H (`10EC:8168`, rev `0x15`) behind Tegra234 PCIe root
complex C8 (`pcie@140a0000`), Gen1 x1, not the Tegra EQOS MAC. UEFI
drives the NIC itself (the PXE and HTTP boot entries on jetson-nano-2
use it), and edk2's `OnExitBootServices` handler then tears C8 down:
link to L2, REFCLK cut through `APPL_PINMUX` (CLK_OUTPUT_IN_OVERRIDE_EN
set), core and APB resets asserted, core clock gated, controller
disabled through BPMP, power domain off. SLM-OS brings C8 up from cold
during boot (`tegra_pcie_c8_boot_hook()`, right after `bpmp_init`,
UEFI-direct only), as it does for XUSB and GA10B; the RTL8168 driver
then registers as `eth0`, beside the USB CDC-ECM `usb0`. Order
constraints, checked on the source by `make check-pcie-c8-cold-order`:

1. Power the block through BPMP before any C8 register access (an
   access to the unpowered block raises "Unhandled Exception in EL3").
2. Enable `vpcie3v3` (`VDD_3V3_PCIE`, a fixed regulator switched by AON
   GPIO PAA.05, active high) before PERST# is released. With the supply
   off the link stops at LTSSM 0x03, the stall of the April 2026
   attempts (then made after a kexec from Linux).
3. Clear CLK_OUTPUT_IN_OVERRIDE_EN (REFCLK on) before PERST# is
   released.
4. Enumerate bus 1 with Type 0 configuration requests.

Boot log lines to look for: `pcie-c8: link up: LTSSM 0x11 Gen1 x1, ...`
after the bring-up, then `rj45: PCIe C8 powered; RTL8168 driver may
register`, the RTL8168 open, and `net: default route via eth0` once eth0
holds a lease. A refusal prints one `rj45:` line with the code instead
(see Troubleshooting).

Measured on jetson-nano-2 (evidence `docs/evidence/nic-25/`): L0 and a
working link on 10/10 cold and 10/10 warm boots; power-on to the first
ping on the RJ45 47.25 s median (stock Linux 61.05 s); iperf3 TCP
941.5 / 940.6 Mbit/s DUT-RX / DUT-TX, UDP 950 / 950 Mbit/s with 0 %
loss (TCP and UDP at or above the Linux reference), and 1 GiB to /
from the DUT in 9.140-9.147 s / 9.142-9.143 s with matching sha256
(`final/slmos/bulk_fix/`). The to-DUT time is about 0.2 % behind the
Linux best case; Linux measured 9.127-9.320 s depending on the boot.
The full comparison is in
[`networking.md`](../networking.md) ("Onboard RJ45"); the bring-up and
the root cause of the old stall in
[`jetson-pcie-investigation.md`](../jetson-pcie-investigation.md).
Commands: `c8`, `rtl`, `net linklog`, `net dhcpbench`, `iperf3`,
`bulk` (see `help <cmd>`).

Still open: ☐ the operator cable-pull re-test on the final image (the
TX stall after a link loss is fixed and measured with `rtl linkflap`,
first TX 2-10 ms after the carrier opens, 2-61 ms after the PHY link); ☐ the final integrated Linux and
SLM-OS bench run.

### jetson-nano-2 boot order (UEFI-direct SLM-OS is the default)

Since 2026-11-30 jetson-nano-2 boots SLM-OS from the NVMe ESP on every
power cycle (#25 C4, recorded in
`docs/evidence/nic-25/slmos/c4/boot-config.md`):

```
BootOrder: 0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006
```

`0009` is "SLM-OS Direct" (`\EFI\SLMOS\SLMOS.efi` on the NVMe
SLMOS-ESP); `0001` (UEFI SD Device) is second, so a missing or
unloadable `SLMOS.efi` falls through to SD Linux. No
`\EFI\BOOT\BOOTAA64.efi` is on the ESP. A plain labctl `power_cycle`
gives the SLM-OS prompt with eth0 and usb0 leased within about 47 s.

Ways back to SD Linux (path A verified before and after the change,
path B before it):

A. **Boot manager over serial.** The firmware prints
   `F11   to enter Boot Manager Menu.` about 18-22 s after `power_cycle`
   returns and waits only 5 s, and the labctl confirmation round trip is
   slower than that. A `serial_send` confirmation token is single-use, so
   confirm both calls before the power cycle:
   1. one `serial_send` with `keys=["F11","F11","F11","F11","F11"]`
      (labctl pauses between keys), and
   2. one with `keys=["Down","Enter"]` (the boot manager menu also
      times out, so this one is confirmed in advance too).

   Then `power_cycle`, capture until the `Boot Manager` / `F11` prompt,
   send call 1 at once, and when the menu shows, send call 2 to pick
   "UEFI SD Device" (the second entry). Verified: BootCurrent 0001, `/`
   on `/dev/mmcblk0p1`. The extra F11s after the menu opens are
   harmless: in 22 entries on 2026-12-02 they left the highlight on the
   first entry and Down + Enter picked "UEFI SD Device" every time. The
   menu itself does not time out quickly (it stayed open 10-15 s while a
   fresh call-2 token was fetched). Keys sent before the 5 s window are
   dropped, not buffered (two bursts of 40-50 F11s, one during MB1 and
   one just after the UEFI banner, were both lost), so call 1 must go out
   after the prompt. A missed window boots SLM-OS and costs another power
   cycle: 9 of 31 tries that day, every one an agent turnaround of
   10-12 s between the prompt capture and the send; issuing the power
   cycle, the prompt capture and call 1 as consecutive calls in one
   message gave 21 of 21. Separately, `Down` was lost 2 times in 23 menu
   entries, so `Enter` booted "SLM-OS Direct"; cause not established, and
   the remedy is another power cycle. Each token expires
   120 s after it is issued, so all three (power cycle, call 1, call 2)
   must be used within 120 s of the first.
B. **UEFI Shell.** Same menu, "UEFI Shell" (the fourth entry with this
   BootOrder): confirm call 1 as in path A and call 2 as
   `keys=["Down","Down","Down","Enter"]`, both before the power cycle,
   since each token is single-use and the menu times out. FS3 is the
   NVMe SLMOS-ESP. Type `FS3:` and then
   `\EFI\L4T\l4t.efi`, one short command per line. L4TLauncher boots the
   NVMe rootfs (`/dev/nvme0n1p1`), from which `/dev/mmcblk0p1` mounts, so
   the SD install and BootOrder can be repaired. (Verified with the
   as-found order.)

Deploying a new image: reach SD Linux with path A, then
`BOOT=none scripts/jetson-uefi-deploy.sh <board-ip>` (FAT-checked,
verified write, no BootNext, no reboot) and `power_cycle`; the default
entry boots the new image. `BOOT=next` (the default) also works and
sets a one-shot BootNext to "SLM-OS NVMe" before rebooting.

Restoring the as-found order (SD Linux first by fall-through), from SD
Linux:

```
efibootmgr -o 0008,0001,0007,0009,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006
```

### XUSB cold bring-up

`kernel/drivers/usb/xhci/xusb_t234_cold.c` repeats what NVIDIA's own
UEFI drivers do when they start the controller
(`XhciControllerDxe`, `UsbPadCtlTegra234.c` in edk2-nvidia; cached at
`~/slmos-ref/tegra-l4t/edk2-nvidia-usb/`). UEFI's ExitBootServices
handler halts the controller, powers the pads down and power-gates
XUSBA/XUSBC, so all of it has to be redone:

1. BPMP: deassert `XUSB_PADCTL` reset; enable the fuse, `pll_e`,
   `utmip_pll`, `usb2_trk` and XUSB core/falcon/fs/ss clocks.
2. BPMP: power XUSBA (SuperSpeed partition) and XUSBC (host).
3. Pads: read `FUSE_USB_CALIB_0` / `_EXT_0`, power the bias pad and run
   tracking, program the USB2 pads of the host ports (usb2-1 hub,
   usb2-2 M.2), override VBUS/ID to host. The USB-C port (usb2-0) is a
   device-mode port and is left alone.
4. FPCI: BAR0/BAR2 decode, `AXI_CFG = 5`, memory space + bus master.
5. Wait for `USBSTS.CNR` to clear.

No falcon firmware is loaded: Tegra234 boots the falcon from IFR
firmware (MB2 logs `xusb: Authentication Finalize Done` / `Binary xusb
loaded`), which is why Linux's `tegra234_soc` has no `.firmware`. The
pad values the helpers produce match the registers Linux programs on
jetson-nano-2 (pinned in `kernel/tests/test_xhci_tegra.c`).

The driver then treats the bus as freshly reset: the first connected
USB2 root port is enumerated without waiting for a re-plug, and devices
are addressed with `ADDRESS_DEVICE` (BSR=0) so the controller assigns
the USB address; `usb_core` then reuses that address and sends no
`SET_ADDRESS` of its own.

### IMX219 camera (#1235)

UEFI leaves the camera I2C controller (`cam_i2c`, `0x03180000`)
unclocked. That controller is I2C3 (tegra234.dtsi gives it
`TEGRA234_CLK_I2C3`, parent `PLLP_OUT0`, and `TEGRA234_RESET_I2C3`).
SLM-OS used I2C2's ids until #1235 (the kexec boot used until ADR 0018
hid the error, because Linux had left I2C3 running). BPMP reports the
other camera blocks (extperiph1, VI, NVCSI, NVCSILP, the VI and ISPA
power domains) off, even under idle Linux, and SLM-OS powers them
itself. The RCE clocks read on after a UEFI-direct boot
because `camrtc_init` turns them on.

Right after `bpmp_init`, `main.c` calls
`tegra_i2c_cam_boot_hook(bpmp_rc)` (`kernel/drivers/i2c/i2c_tegra_cold.c`).
Without BPMP it does nothing. Otherwise it runs `tegra_i2c_cold_run()`
(through `tegra_i2c_cam_boot_hook_ops`):

1. Clock parent `PLLP_OUT0` (checked against what BPMP reports).
2. Div-clk rate 136 MHz; a rate more than 1% off is refused, because
   the 100 kHz bus timing depends on it.
3. Clock enable, checked with `CMD_CLK_IS_ENABLED`.
4. Reset pulse (a plain deassert if BPMP refuses the pulse).
5. `tegra_i2c_init`, the first controller register access.

Every step before 5 is a BPMP call, so a refusal leaves the controller
untouched. The boot log reports the result:

```
cam_i2c cold: I2C3 parent=102 rate=136000000 Hz, clock on, reset pulsed, controller programmed
```

A bus counts as powered only once `tegra_i2c_init` has succeeded on it
(`tegra_i2c_bus_is_powered`). The transfer entry points
(`tegra_i2c_write_reg16`, `tegra_i2c_write_reg16_val16`,
`tegra_i2c_read_reg16`, `tegra_i2c_dump_status`) refuse an unpowered
bus with -6 (`TEGRA_I2C_ERR_NOT_POWERED`) before any MMIO, and
`camera_open` turns that into -4 (`slm.camera.ERR_NOT_POWERED`). An init
that reached the controller but timed out is -7
(`IMX219_ERR_BUS_WEDGED`). That state is sticky until
`slm.camera.imx219_session_reset()`, which also marks the bus unpowered
so the next use reprograms the controller (the recovery for one that
faults mid-session). If the boot-time run failed before reaching the
controller (a refused BPMP step), the `imx219` command and the first
capture retry the cold sequence; if its `tegra_i2c_init` timed out, the
bus is wedged from boot and they return -7 without retrying.
`tegra_i2c_init` itself is not guarded: it writes the controller
registers, so after a UEFI-direct boot it must only be reached through
the cold run, which calls it last.

The capture session now tracks the RCE channel and the sensor state
separately. Before this change, a capture after `csidiag` or `imx219`
failed with status=14 (FALCON_ERROR, FRAME_START_TIMEOUT), because
those commands leave the sensor in standby
(`docs/jetson-camera-imx219-driver-notes.md`, "Session state and
locking"). The hardware evidence below covers both cases: the first Lua
capture after `csidiag`, and the first after `imx219`, each ran plan=2
(a restream on the open channel). The QEMU session runner tests cover
them too.

`camstate` prints the camera clocks and power domains from BPMP queries
only (no camera MMIO), so it is safe before the camera blocks are powered.

Measured on jetson-nano-1 at `31c64b4d`, on two UEFI-direct boots with
the commands in different orders, the camera facing an evenly lit
light-grey card:

| Check | Result |
|---|---|
| `boot_test --count 10` | 10/10, 56.6 s each to `slmos>` |
| `imx219` | `chip_id=0x0219`, `cam_i2c_powered=1`, pads already in I2C3 function |
| `csidiag` | status=1, 1640x1232 T_R16, before the Lua runs below and again after all of them |
| `lua-admin /mnt/files/camera_metrics.lua 20 imx219-0 reopen zeros` | 57/57 captures on each boot; 20/20 back-to-back, 5/5 after a close and re-open; SOF to EOF 23.279 ms, std 18-45 ns |
| Gain/exposure (same script) | Green mean 366 / 658 / 914 at A=192 with D 0x100 / 0x200 / 0x400; 460 / 790 / 940 at A=232 D=0x200 with E 400 / 800 / 1600. The first frame after a setter still has the previous setting |
| `demo_imx219_mnist.lua` | open 327 ms cold (first camera use after boot), 47 ms warm; capture 65 ms; preprocess 47 ms; inference 2 ms |
| `camera_sweep.lua` | 6/6 trials; gain restored to A=232 D=0x200 |
| `camera_flatfield.lua` | The default gain clips this scene (vignette 5.1%, clipped); a reference taken at A=192 D=0x100 gives 44.0% / 44.4%; `sweep 4` runs all four modes |

Samples in the odd (Gb/B) rows of a right-edge band, columns 1616-1639,
read zero in every frame, dark or lit; the cause is not established
(#1298).

### GA10B cold bring-up

After a UEFI-direct boot nothing has touched the GPU: no PRI ring, no
ACR, no ctxsw firmware, no channels. `main.c` therefore runs
`ga10b_cold_run()` (`kernel/gpu/nvidia/ga10b_cold.c`) on every boot. The
steps follow nvgpu's `nvgpu_finalize_poweron` (L4T R36.4.x)
and were checked against an MMIO trace of nvgpu's own first power-on on
jetson-nano-2 (instrumented `nvgpu_writel/readl`; trace and patch in
`~/slmos-ref/derivatives/nvgpu-traces/`). `nvgpu cold [step]` runs or
resumes them from the shell.

| Step | What it does |
|---|---|
| power | BPMP: GPU partition on, gpusysclk, gpcclk of each non-floorswept GPC (GPC1 is swept on Orin Nano) |
| pri | PRI ring enumerate/start, PBUS error enables |
| engines | FIFO/runlist/PBDMA setup, GR reset cycle (`reset_gpcs`), PERFMON reset |
| fb | NISO sysmem flush page, MMU debug pages |
| gr_hw | Netlist (NETC) non-context register loads |
| acr | ctxsw ucode surface + non-WPR LS blob (PMU, GPCCS, FECS) + `flcn2_acr_desc`; ACR-GSP on the GSP RISC-V copies them into the WPR carveout (MB2 programs it on every boot path) |
| pmu | LS PMU RTOS in its own VM: boot args via MAILBOX0/1, RISC-V start, INIT message (FBQ queues in the super surface) |
| falcons | PMU RPCs ACR `INIT_WPR_REGION` + `BOOTSTRAP_GR_FALCONS`, SM ids, FECS/GPCCS start, context image size |
| gr_init | Atomics, GPC MMU copies, constant GR programming (table generated from the trace by `scripts/tools/gen-ga10b-reg-table.py`), copy-engine enables |
| golden | Global context buffers, golden context image (FECS `GOLDEN_IMAGE_SAVE`) |
| channel | VM, TSG, subcontext, instance block/RAMFC, USERD, GPFIFO, runlist, CHRAM; installed as the active handoff |
| mnist | MNIST v7 pipeline: shaders from the embedded operator library, weights from the embedded `mnist.onnx`, cbufs, outputs, QMD pool |
| policies | Scheduler MLP (kind 1) and eviction Q-net (kind 2) v7 pipelines built and stored next to MNIST's; operator library attached to the channel's VM (#1092) |

The firmware is the L4T set embedded at build time
(`GA10B_FIRMWARE_DIR`, auto-detected at `~/jetson-ga10b-firmware`); the
MNIST shaders are the `scripts/cuda/operator_library/*_shader.sass`
build artifacts. Without them the bring-up stops at the step that needs
them and MNIST stays on the CPU. Smoke checks after boot:
`nvgpu submit` (host semaphore through PBDMA) and `nvgpu submit-compute`
(AMPERE_COMPUTE_B semaphore through GR).

### Scheduler and eviction GPU consumers (#1092)

`ga10b_cold_pipelines.c` builds the scheduler MLP and eviction Q-net
pipelines on the cold channel (before ADR 0018 the kexec path built them
with Linux helpers):
- the same shaders (GEMM, add-bias-ReLU, sigmoid from the operator
  library) and the same op shapes;
- eviction batch 64; add-bias-ReLU with 32-thread CTAs (#1036/#1040);
- the scheduler's own `ai_mlp_*` weights, transposed at build time; the
  scheduler pipeline needs AI_SCHED=ON, the Jetson default (the
  Makefile sets it for `PLATFORM=JETSON_ORIN_NANO`; an `AI_SCHED=OFF`
  build skips the sched pipeline and `nvgpu cold check` reports it);
- the eviction weights from `runtime/src/mm/eviction/generated/mlp_policy_f32.rs`,
  extracted by `cmake/gen_eviction_mlp_weights.cmake`.

Each kind gets a v7 handoff (fresh QMD per launch, own QMD pool), and
`step_policies` stores them per kind next to MNIST's. The first dispatch
of a kind, from `ensure_bringup` in `slm_ffi.c`, installs that kind's
handoff and carries the channel's live GPFIFO cursor over
(`ga10b_cp_switch_handoff`). So MNIST, `gpu use sched` and
`gpu use eviction` share the one channel and switch freely; each switch
costs one warmup dispatch. A kind whose shaders or weights are missing
from the build is skipped with a warning and stays on the CPU.

`nvgpu cold check` runs both pipelines on fixed synthetic inputs (the
ones the former Linux helpers used) and compares them with a CPU
reference: argmax 8 and every
logit within 1e-3 for the scheduler, row-0 score 0.673633 within 1e-4
for eviction. The scheduler reference assumes the default
`AI_WEIGHTS=synthetic`.

| Command | Expected |
|---|---|
| `nvgpu cold` | `cold: rc=0 done=policies` |
| `nvgpu cold check` | `check sched: PASS - argmax 8 ...`, `check eviction: PASS - row 0 score bits 0x3f2c733x ...` |
| `gpu use inference on`, `gpu use sched on`, `sched policy ai_mlp`, `bench sched-policy`, `sched stats` | `ok` > 0 under `GPU dispatch (ai_mlp)` |
| `gpu use eviction on`, `eviction policy mlp`, `eviction stats` after eviction traffic | `ok` > 0, `scores rejected 0` |

### Operator library on the cold channel (#1092)

The operator library (SLM per-op kernels: `slm_runtime_dispatch_*_simt`,
`slm_runtime_stage_weight`, the `nvgpu oplib ...` verbs) runs on the cold
channel. Before ADR 0018 it ran on a Linux helper's channel after kexec,
through a page-table writer for that inherited channel; both are gone.

`oplib_cold_attach()` (`kernel/gpu/oplib_cold.c`) attaches the operator
library to the cold channel. It is called by the cold bring-up once
the channel's handoff is installed, and it:

1. selects the channel's `ga10b_vm` as the operator library's address
   space (`struct oplib_gpu_as`, `kernel/include/oplib_gpu_as.h`);
2. adds a QMD pool (1024 x 256 B) to the active handoff if it has none
   (channel-only handoff, MNIST step failed) and re-installs it;
3. stages the SASS/scratch pool and the cbuf page into the VM. SASS
   fills as many 64 KB slots as it needs from offset 0, and the three
   scratch slots follow it (`oplib_pool_self_bytes`). With every SLM op
   packed the SASS is ~88 KB, so the pool is 320 KB;
4. can add a weights pool from SLM-OS memory, in 64 MB physically
   contiguous chunks behind one GPU VA range. The boot passes no size;
   run `nvgpu oplib wpool <MB>` (1536 for Qwen2.5-1.5B Q4_K_M) before
   `slm load`. Every chunk is CPU-reachable, so
   `slm_runtime_stage_weight` copies with memcpy + cache clean: no
   bounce slot, no copy engine;
5. invalidates the VM's TLB once, then runs `oplib_probe_run()` (the
   tier flip).

While the attached channel's handoff is the active one
(`oplib_cold_active()`), `oplib_pool_stage_to_gpu`,
`oplib_weights_pool_*` and `slm_oplib_prepare_dispatch` use the cold
address space. Checks after boot:

| Command | Expected |
|---|---|
| `nvgpu oplib cold` | `attached: channel 1 ... active=yes`, pool and cbuf GPU VAs whose `GPU walk ->` equals their phys, QMD pool, `weights pool: none` until `nvgpu oplib wpool` |
| `nvgpu oplib status` | `GPU staging: pool gpu_va=0x...` |
| `nvgpu oplib probe 0 2 2` | RMSNORM SIMT FP16 kernel VA (needs `rmsnorm_f16_shader.sass` in the build) |
| `nvgpu oplib smoke 0` (also 2, 3, 5, 6, 12) | `PASS (N output bytes verified zero)` |
| `nvgpu oplib dispatch-rmsnorm 4 16` | output matches the CPU reference |

Without the SLM-op SASS (`rmsnorm_f16_shader.sass` etc., extracted on a
Jetson, gitignored) the library only holds the MNIST kernels: lookups
for the SLM ops miss and every op stays on the CPU.

### SLM GPU program (#475)

`slm launch --gpu auto|on` builds one GPU command stream for a session's
whole forward step instead of dispatching ops one at a time
([ADR 0003](../adr/0003-slm-gpu-graph.md)). It needs the cold channel:
without one (cold bring-up failed) `--gpu on` is refused and `--gpu auto`
keeps the per-op path.
The weights pool (`nvgpu oplib wpool`) is not used: the GGUF is mapped in
place.

The kernels come from `scripts/cuda/` and are not checked in. `make kernel
PLATFORM=JETSON_ORIN_NANO` builds them first when they are missing or older
than their sources and nvcc is installed (`scripts/cuda/ensure-oplib-shaders.sh`).
Without nvcc the kernel still builds, after a warning that every GPU consumer
will run on the CPU. Such a kernel boots normally: the cold bring-up stops at
its MNIST step and says the library has no SASS, and `slm launch --gpu on`
gives the same reason.

| Command | Expected |
|---|---|
| `slm gpu smoke [n]` | `PASS`, n launches, ns per launch. Needs only `rmsnorm_f16_shader.sass`; no model |
| `slm gpu opts <wfi-flush\|flush\|wfi> [lean] [profile] [simt]` | Barrier and QMD options for the next launch, to measure them. The default is `wfi lean` |
| `slm gpu opcheck <handle> [simt]` | Each kernel on the model's shapes against its CPU reference, one line per kernel and batch size |
| `slm gpu actdiff <handle> [layer]` | One layer's ops, GPU program against the CPU path at the last prompt position of the outcheck prompt: one line per op with max and RMS difference and cosine, `<-- DIVERGES` under cosine 0.99, and for each RoPE op which pairing the GPU applied. Ends with the first diverging op, or `no divergence` (#1431) |
| `slm gpu profile <session>` | Time per decode step, and per kernel with `opts ... profile`. Refused while a prompt runs on that session |
| `slm gpu inject <hang\|fault\|off>` | Make the next launch's decode program fail, to test the timeout path and the channel recovery (#1171). One launch only: the build that uses it clears it |
| `nvgpu cold race <n>` | A task runs every GPU consumer on the channel (sched, eviction, MNIST, the operator library's per-op RMSNorm) n times and checks each result against its reference, to run during prompts and step timeouts. One run at a time. `nvgpu cold race status` prints the counts and, per recovery, how many ms after the failure each consumer was correct again (`race: PASS` when all within 5000 ms); `... stop` ends it |
| `nvgpu cold recover [l1\|l2\|status\|opts <n>]` | Recover the channel by hand (`l1`: channel reset only; `l2`: straight to the GR engine reset), or list the recoveries so far with the level, time and the state each one found. `opts` sets the channel-reset options for experiments (default 0x2, no forced context reload; `ga10b_cold.h`) |
| `nvgpu oplib vmrace <rounds> [cpu]` | Test only (#1173). A task (CPU 2 by default) runs the weights-pool build's VM writes about once a millisecond, checks each page and unmaps it, to run during `slm launch --gpu on` / `slm close`. `nvgpu oplib vmrace` prints `bad walks 0, stale after unmap 0` and how often each side found the GPU VM lock held by the other; `... stop` ends it |
| `nvgpu oplib vmhold <ms> [cpu]` | Test only (#1159). A task (CPU 2 by default) holds the GPU VM lock for 1000 to 60000 ms, so a `slm close` of a `--gpu on` session meanwhile is deferred (it returns after 9 s). `slm unload` of that model then answers `in use` until the hold ends. `nvgpu oplib vmhold` prints `holding the lock` or `idle`, and how often an open or close waited on a VM writer |
| `slm gpu golden [batch]` | `PASS`: same top token every step, within 1.5 of llama.cpp and 0.1 of the exact CPU reference on the tiny model. Needs a build with the fixtures embedded (about 790 KB): `make kernel-clean && make kernel PLATFORM=JETSON_ORIN_NANO EXTRA_KERNEL_CMAKE_ARGS=-DSLM_GPU_GOLDEN=ON`, then deploy as above |
| `slm launch 0 --gpu on` | `backend=GPU program(launches=.. barriers=.. batch=.. arena=..MB weights=64KB)`, or the reason it was refused |
| `slm gpu` | EMC and GPC clocks, and per session the path and tokens run on it |
| `slm gpu ops [reset]` | Per-op path only (#1349): for each hybrid op (RMSNORM, EMBEDDING, GQA_ATTN, Q4K_DOT, SWIGLU), how many calls ran on the GPU and how many ran on the CPU, by reason: `path` (session not on the per-op path), `tier` (tier table says CPU), `shape` (outside the kernel's limits), `unstaged` (weight not on the GPU), or after a GPU error `e-shape`, `e-chan` (channel down), `e-disp` (dispatch failed; `rc` is the last code). Counters only, never printed from the dispatch path. A GPU-program or `--gpu cpu` session calls none of these ops, so a Qwen run on the program leaves every row at 0 |

UEFI leaves EMC at 204 MHz. `main.c` asks BPMP's bandwidth manager for a
3199 MHz floor right after `bpmp_init` (finding 18), so `slm gpu` reads
3199 MHz before any prompt; the first program to open asks for a floor of its
own as the GPU client (`[slm-prog] EMC was ...`), which covers a request that
failed at boot.

A step that times out (5 s) prints the GR and MMU fault state (in full at
the first timeout of a boot only), then the channel is recovered (#1171,
[ADR 0006](../adr/0006-gpu-channel-recovery.md)):
`[gpu] channel recovered: level N ...`. Level 1 preempts the channel and
resets it; level 2, when level 1 fails, also resets the GR engine. The
injected hang and fault both need level 2: about 125 ms from the timeout to a
working channel. The session then builds its program again and replays its
steps on the GPU: `[slm] GPU step timed out; the channel was recovered, the
program rebuilt and N tokens replayed on the GPU`. Its output is the same as
without the timeout, and the other consumers are correct again within about
0.2 s of the timeout line (jetson-nano-2, 25 recoveries in one boot). While the program is past its deadline and during the recovery, the
other GPU consumers take their CPU path at once instead of queueing behind the
hung step. If the recovery fails, the channel stays down
(`[gpu] channel DEAD`), the consumers stay on the CPU without touching it, and
the session replays on the CPU: `[slm] GPU program failed (...)`.
`nvgpu cold recover` tries again.

### Real-model golden (#1165)

The goldens that `/ci` runs use a 773 KB tiny model; the real Qwen2.5-1.5B
GGUF (1.1 GB) is too big for CI, so its golden is a hardware target. It runs
the GPU program, the production path for `slm prompt --gpu on` and the one
part of the stack only a board runs, on the model `/boot/models` delivers, and
compares it with reference data made on the host
(`scripts/fixtures/slm/qwen25_real_golden.rec`, provenance in
`PROVENANCE.md` there). The fixture holds two cases:

- `short`: a 10-token raw prompt and 8 greedy tokens;
- `long`: the 64-token benchmark prompt `bench/475/prompts/p1.txt` and 4
  greedy tokens. 64 rows is the most one program step takes, so in batch mode
  this is the largest prefill.

Each case holds llama.cpp's greedy continuation (pinned llama.cpp commit, CPU,
plain argmax), with every step's top-1 margin at least 1.0, and for each step
that predicts one of those tokens all 151936 logits of the exact CPU
reference: the GPU program's own reference with exact dot products (ADR 0004),
run on the host one token at a time. They are stored as 16-bit values with a
per-row offset and scale, at most 0.001 from the reference.

For each case the board builds the GPU program as `slm launch --gpu on`
builds it (context 512) and feeds the prompt and llama.cpp's tokens,
teacher-forced, through `GpuProgram::run`, the call a session's decode makes.
A step passes when every one of its logits is within 0.1 of the exact
reference (`GOLDEN_EXACT_TOLERANCE`, the bound ADR 0004 sets for the real
model) and its top token is llama.cpp's. The verdict is `PASS` only when every
step of every case passes.

Build, deploy and run:

```bash
make jetson-real-golden                       # Jetson image with the fixture
scripts/jetson-uefi-deploy.sh <board-ip>      # as above
```

```
slmos> slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
slmos> slm golden 0
slmos> slm golden 0 batch
slmos> slm golden 0 drop-bias
```

| Command | Expected |
|---|---|
| `slm golden <handle>` | Per case a `[slm] real golden <case>: GPU program(launches=.. barriers=.. batch=64 arena=..MB) ...` line, one `[slm] real golden <case> step N` line per step (largest error and where, top token against llama.cpp's), then `slm golden: PASS (GPU program, per token), 2 cases, largest step 1 rows, 12 steps, 12 with llama.cpp's top token ...` |
| `slm golden <handle> batch` | The same with each prompt in one prefill step, as `slm prompt` feeds it: `PASS (GPU program, batch), 2 cases, largest step 64 rows` |
| `slm golden <handle> drop-bias` | The deliberate mutation: the Q, K and V biases of layer 0 are zeroed in the weights the GPU program maps for this run and put back afterwards. Must print `FAIL` and `restored: yes`. Refused while a session's GPU program maps that handle's weights |

`drop-bias` must run with no prompt running anywhere and with no second slot
borrowing the same boot model (a second `slm load` of the same
`/boot/models` file shares its pages). Neither is enforced: the verb takes
the shell's mutation lock, but `slm-runner` and the HTTP API do not, and the
GPU-program check covers only the handle given. A prompt or another slot that
reads the weights during the run sees the zeroed biases. The plain and `batch`
runs change nothing and can run beside other work. A `slm golden` that cannot
run (no GPU channel, a different model file, a session holding
the weights) says why and prints `FAIL, the check did not run`.

The same check runs on the host, on the real model and the software GPU, which
executes the exact reference: `make slm-real-golden-host` (needs the GGUF,
`SLM_GOLDEN_MODEL=`, default `~/models/qwen2.5-1.5b-instruct-q4_k_m.gguf`). It
passes both ways and fails with the mutation, so it shows the fixture and the
harness agree; only the board tests the GPU kernels. Regenerate the fixture only
when the reference itself moves: `scripts/tools/slm-gen-goldens.py --only
real-model --llama-cpp <dir> --model <gguf>`.

### GPU program against the CPU path: `slm outcheck` (#1145)

`slm golden` compares the GPU program with a fixed reference, teacher-forced.
`slm outcheck <handle>` checks free-running output on the production image:
it greedy-decodes the fixed prompt `The capital of France is Paris. The
capital of Germany is` for 16 tokens, once on the GPU program and once on the
pure CPU path (`--gpu cpu`), on the same boot, and compares the token streams.

```
slmos> slm load /boot/models/qwen2.5-1.5b-instruct-q4_k_m.gguf
slmos> slm outcheck 0
```

It prints both streams with their text, the CPU top-2 logit margin at every
step, and a verdict:

| Verdict | Meaning |
|---|---|
| `PASS (identical)` | The two streams are the same |
| `PASS (near-tie)` | They first differ at step k, and the CPU top-2 margin at k is under 0.2 |
| `FAIL` | They first differ at a step whose CPU margin is 0.2 or more (the command returns -1) |

The 0.2 threshold is twice `slm golden`'s per-logit tolerance (0.1): two
logits that are each within 0.1 of the exact value can swap order only when
their exact gap is under 0.2, so a divergence there is FP16 rounding, not a
wrong result. A larger gap means the GPU program produced a different token
than any rounding allows. The verb needs the GPU program, so it runs after a
UEFI-direct boot only; it takes about a minute (the CPU path dominates).

Before the verdict it also prints the first pick's logits, GPU program against
the CPU path (#1431): `first-step logits GPU vs CPU: max|d|=... at <token>
rms(d)=... rms(cpu)=... cos=...`. The line is informational; the verdict
depends on the picks only. The CPU path rounds activations to Q8_K and the
program keeps them in FP16, so the two never match exactly. On jetson-nano-2
(2026-12-08) Qwen2.5-1.5B read max 0.370, cos 0.99966, and Llama-3.2-1B read
max 0.373, cos 0.99948. A value well above `GOLDEN_LLAMA_TOLERANCE` (1.5)
points at the program, not the rounding.
Source: `runtime/src/slm/output_check.rs`, `kernel/src/slm_shell.c`
(`slm_outcheck`).

### Program fixture against references: the suite's fixture check (#1336, #1431)

The `slm launch` tests load `build_program_test_fixture` (#1327), whose
weights are seeded and non-zero (seed `PROGRAM_FIXTURE_SEED`, generated, no
file committed, 0.29 MB). `test_slm_launch_fixture_reference_output` runs the
prompt `Hi!` and 8 greedy steps four ways on one boot and prints:

```
[fixture-check] cpu [80 80 214 67 37 0 86 224] gaps [<8 values>] milli (floor 200); reference [...]
[fixture-check] naive [...] vs cpu <n> micro (bound 1500 milli)
[fixture-check] program rc 0 [...] vs naive <d> micro at <i> (tol 100 milli)
[fixture-check] per-op [...] max|dlogit| <p> micro at <i>; failures 0x0
```

- **CPU path:** picks equal to the host-pinned ones. Precondition: a top-2
  logit gap of at least 0.2 at every one of the 8 steps. Under it the test
  fails with `fixture degenerate`; it does not pass.
- **Naive reference** (`runtime/src/slm/naive_ref.rs`): a straight-line FP32
  forward over the loaded GGUF bytes, with its own GGUF reader, Q4_K/Q6_K
  decoding, RMSNorm, RoPE, attention and SwiGLU. It uses none of the GPU
  program's plan, arena layout or kernels, nor the CPU path's ops. It must be
  within 1.5 (`GOLDEN_LLAMA_TOLERANCE`, the CPU path's Q8_K activation
  rounding) of the CPU path and pick the same tokens.
- **GPU program** (UEFI-direct only): first-step logits within 0.1
  (`slm golden`'s FP16-vs-FP32 standard) of the naive reference, and the same
  8 picks as the naive reference and as the CPU path. Elsewhere the arm must
  report no backend.
- **Per-op path:** within 0.1 of the CPU path, same picks, and on UEFI-direct
  RMSNorm and GQA on the GPU for every call.

`test_slm_launch_llama_fixture_reference_output` runs the same check on
`build_llama_program_test_fixture` (#1431, seed `LLAMA_PROGRAM_FIXTURE_SEED`
0x143a since #1468, 0.27 MB). It has what Llama-3.2-1B has and the qwen2
fixture lacks: arch `llama` (interleaved RoPE pairs), head dim 64 with four
query heads per KV head, no Q/K/V biases, a tied Q6_K head, Llama 3
`rope_freqs` (seeded in [0.1, 1), so every pair moves) and Llama's RMSNorm
epsilon 1e-5 over a small embedding (#1468). The naive reference reads the
arch, the epsilon and the factors and applies them itself. The line starts
`[fixture-check] llama cpu [113 75 181 120 27 167 119 238]`, and the test
prints `[fixture-check-llama] ...`. With the GPU program's RoPE forced back
to half-split, the first-step logits are 20.2 from the naive reference (host
test `llama_fixture_catches_half_split_rope`). Without `rope_freqs` they are
4.7 away (`llama_fixture_catches_ignored_rope_freqs`). With the CPU path and
the program on the old hard-coded epsilon 1e-6, the program is 3.25 away and
the CPU path 3.54 (`llama_fixture_catches_hard_coded_eps`). All are far above
the 0.1 tolerance.

The drains the GPU program depends on (barriers between launches, lean QMD
data invalidates, the end-of-program drain, the prologue invalidate, the
profile and mark drains, and the v7 dispatcher's trailing drain from #1345)
each have a host test in `make test-ga10b-bringup` (run by `make test` and
CI) that fails when the drain is removed; the plan's barrier placement is `every_dependency_has_a_barrier`
in `make runtime-test`. The reasoning, and how the seed was chosen, are in
`runtime/src/slm/fixture_check.rs`.

## Findings

These are the causes found while making the path work, recorded so the
next change to it does not rediscover them. They supersede the
conclusions of `docs/archive/investigations/jetson-uefi-direct-result.md`
where the two disagree.

1. **The RAS "ADDR" field moves PA bit 31 to bit 63.** TF-A's
   `RAS Uncorrectable Error in IOB ... ADDR = 0x8000000000157000` was a
   reference to PA `0x80157000`, and `0x8000000000000080` to PA
   `0x80000080`. The archived write-up read the first as a non-DRAM
   address.
2. **The archived "Device-nGnRnE writes to DRAM are rejected" blocker was
   not the cause.** The kernel writes DRAM with the MMU off on both the
   kexec and the UEFI path. The failure came from
   `efi_disable_mmu()`: it cleaned the caches **by set/way**, turned the
   MMU off, and then kept running C code that loaded its saved frame
   from the stack. Set/way maintenance only operates on the executing
   PE's caches and is not a way to reach the Point of Coherency (Arm ARM
   D7.5.9), so the frame read back from DRAM with the caches off can be
   stale. Bisecting with spin loops placed the fault in exactly that
   window: after the MMU-off, before the next UART write in `boot.S`.
   Cleaning by VA and moving the MMU-off into stack-free assembly removed
   the fault (10/10 boots); the stale-frame mechanism is the explanation
   consistent with that, not separately confirmed.
3. **Unpowered peripherals stop the board instead of reading
   `0xFFFFFFFF`.** The first XUSB aperture read after a UEFI-direct boot
   produced an SError that BL31 escalated to "Unhandled Exception in
   EL3". `xhci_init` now powers XUSB up (#1084) before the first
   aperture access. Unbacked registers inside a powered block do the
   same: `peek 0x03520000 256` stopped the board at padctl offset
   `0x38`, so read padctl one known register at a time.
4. **BPMP state queries do not show what Linux left on.** `MRQ_PG`
   `GET_STATE` for XUSBC and `MRQ_CLK` `IS_ENABLED` for `xusb_core_host`
   both read "off" from SLM-OS after kexec (the boot path used until
   ADR 0018), while the controller was running and enumerating the USB
   network adapter. They report this requester's own requests, so they
   cannot replace a driver's own power-state check.
5. **PSCI-booted cores request an out-of-table frequency.** UEFI leaves
   CPU 0 at NDIV 135 (1728 MHz) while cores started with `CPU_ON`
   request NDIV 157 (2009 MHz). The cpufreq sync now moves every core
   to CPU 0's NDIV in either direction.
6. **UEFI 36.4.7 runs at EL2 with `HCR_EL2 = 0x88000000`** (TGE and RW,
   E2H clear), confirming the archived §5b correction.
7. **UEFI leaves the DTB above the RAM identity map.** The blob sits in
   BootServicesData at `0x2679DF000`, above the `0x240000000` limit of
   the kernel's RAM mapping. `dtb_parse` runs before the MMU is on and
   reads it fine; the first FDT walk afterwards (the xHCI handoff
   loaders searching for `/slmos-handoff`) ended in a RAS
   "Address Range Error" (`ADDR = 0x80000000401ffd40`) and a powered-off
   core. `vmm_map_firmware_dtb()` now maps the blob read-only at 4 KB
   granularity when no RAM mapping covers it (#1084).
8. **The PORTSC reset ack disabled the port.** After `PRC`, the ack was
   built as `(portsc & ~RW1CS) | PRC`, which still carries `PED`. PED is
   write-1-to-disable, so the write disabled the port the reset had just
   enabled: the hub went from `0x00200e03` (enabled, high speed) to
   `0x000006e1` (PED=0, Polling) on every attempt. All PORTSC
   read-modify-writes now start from a Linux-style neutral value
   (`xhci_portsc_neutral`). The kexec path ran the same code, which is
   the likely source of its "PED=0 / PLS=7 after reset" retries.
9. **A cold port has no speed until it is reset.** A connected USB2
   port reports CCS=1, PED=0, speed 0 and PLS=Polling, so the kexec
   port scan, which keys on a decoded speed, found no device.

10. **FECS/GPCCS need the LS PMU.** Bootstrapped by ACR alone (nvgpu's
    `support_ls_pmu = false` mode) the L4T ctxsw ucode runs and then
    halts with ctxsw mailbox 6 = `0x98`. Linux nvgpu with
    `support_ls_pmu` forced off fails the same way ("falcon ucode init
    timeout"), so this is the firmware's requirement, not a porting
    error: the LS PMU RTOS must load them.
11. **The PMU reports its sw-managed DMEM area at offset 0.** nvgpu's
    bitmap allocator moves a zero base up one block; without that the
    first command buffer lands at offset 0, which the allocator reports
    as failure, and every PMU command fails.
12. **The GSP-RM path was wrong for GA10B** (#579). `gsp_init()` drives
    the discrete-Ampere GSP-RM stack and only printed "firmware missing"
    on Jetson; it is no longer called there.
13. **Every v7 dispatch spent ~146 ms writing to the UART** (#1092). The
    #844 FECS recovery and an op-by-op dump printed about 1.6 KB per
    dispatch, at 115200 baud, with IRQs masked under the dispatch lock.
    Timed with the CPU counter, MNIST spent 146 ms before the doorbell
    and 0.36 ms waiting for the GPU. The lines now print only under
    `gpu debug on`. MNIST went from 146 ms to 0.41 ms per run; on the
    kexec path (removed in ADR 0018) the same change took it from 154 ms
    to 0.30 ms. The kexec sched and eviction helpers published v6
    handoffs, which took another path, so their 0.23–0.25 ms numbers never
    included this cost.
14. **oplib dispatches read their own sentinel.** `slm_oplib_dispatch`
    waited for the trailing semaphore and then read the output from
    the scratch slots, without the post-launch L2 evict that
    `ga10b_bringup_read_pipeline_output` does for the pipelines (#715).
    On the cold channel, every `nvgpu oplib smoke` read back its 0xCAFE
    sentinel. It passed on kexec only because those slots sat in the
    helper's own buffer. The evict now runs after every oplib dispatch.
15. **The full operator library does not fit one 64 KB slot.** The
    pool layout put SASS in slot 0 and scratch in slots 1-3. With all 14
    kernels packed (88 KB), staging failed, and every SLM op silently
    stayed on the CPU. Self-allocated pools now size the SASS area to
    the library and move the scratch slots behind it. (The helper-staged
    kexec pool, removed in ADR 0018, was used only when the SASS fit
    slot 0.)
16. **"The board goes silent under load" was a CPU 0 deadlock, not
    heat** (#1093). During `bench eviction-e2e`, ping, telnet and the
    serial shell all stopped together. `thermal log` (BPMP
    temperatures plus per-CPU tick counters) showed temperatures under
    72 °C and CPUs 1-5 still running. CPU 0's tick count was frozen
    with `net_pump` current, i.e. it was spinning with IRQs masked.
    Breadcrumbs placed it in the 1 Hz telemetry publish, which reads
    model-memory and eviction-policy stats inside the lwIP core lock.
    The telnet shell running the bench (pinned to CPU 0 like
    `net_pump`) had been preempted holding those Rust spinlocks, so
    neither could ever run again. The model-memory lock now masks IRQs
    while held, and the stats read try-locks the eviction registry
    (see runtime/CLAUDE.md §"Locks reached from IRQs-off context").
    The same code ran after kexec; nothing about it was UEFI-specific.
    At the time SLM-OS did not drive the fan on either boot path (fixed
    by #1105, item 17). Load testing still stayed far from any trip
    point (70 °C hot-surface, 99 °C slowdown).
17. **SLM-OS drives the fan itself** (#1105). After a UEFI-direct boot
    the fan PWM (PWM3, `0x032a0000`) has no clock (and after the kexec
    boots used until ADR 0018, Linux had disabled it, CSR 0, on its way
    out). Nothing cooled the board. `tegra_fan_init()` (`kernel/drivers/tegra_fan.c`, right
    after BPMP comes up) clocks PWM3 and the tachometer (`0x039c0000`)
    through BPMP, deasserts their resets and sets a level. A task pinned
    to the last CPU then follows nvfancontrol's default "quiet" curve
    every 2 s on the hottest of cpu/gpu/soc0-2. The curve is off at or
    below 35 °C, linear up to 187 at 74 °C, and 255 from 95 °C. The
    level moves 10 per step and is kicked to 64 from a stop. Two failed
    temperature reads in a row (or none at boot) drive the fan at 255,
    with BPMP then retried every 16 s. 95 °C or a lost temperature
    also overrides a manual level, which stays at 255 until `auto` (or
    a new level once the temperature is back). BPMP gives PWM3 9.6 MHz
    after UEFI (Linux's 11.03 MHz was seen after kexec); both need PFM 0.
    `thermal fan` shows the mode, level, rpm and CSR. `thermal fan <n>`
    holds a level and `thermal fan auto` returns to the curve. On
    nano-2, level 70 gives about 1400 rpm and 255 gives 5500 rpm. With
    the fan held off, an idle board rose from 53.4 to 56.3 °C in
    2.5 min; on auto it fell to 48.3 °C. A stopped fan sends no tach
    pulses, and the tachometer keeps its last period without setting
    its overflow bit, so the shell labels the reading at level 0 as
    stale.
18. **EMC has to be asked for as a bandwidth-manager floor, not set with
    MRQ_CLK** (#1161). BPMP's bandwidth manager owns the memory clock. A
    rate set with MRQ_CLK `CMD_CLK_SET_RATE` takes effect, but the next
    recompute puts it back to what the clients' floors and bandwidths
    call for, 204 MHz when none has asked. On jetson-nano-2 after a
    UEFI-direct boot, the first MRQ_CLK request (right after `bpmp_init`)
    read 3199 MHz and then 204 MHz 250 ms later, with no other request
    from SLM-OS in between. Any `MRQ_BWMGR_INT` request triggers the same
    recompute, even a zero floor from another client. The old workaround
    (an MRQ_CLK request after `xhci_init`) only worked because nothing
    recomputed afterwards on most boots; the baseline run on main saw
    204 MHz again when the GPU program opened. A floor
    (`CMD_BWMGR_INT_CALC_AND_SET`, client CPU cluster 0, in kHz) is part
    of the computation: it read 3199 MHz through the whole boot (63
    checks, no drop) and through another client's recompute. An MRQ_CLK
    request can still pull the rate below a floor until the next
    recompute, so `make check-emc-rate-path` (part of `make test`) rejects
    any `bpmp_clk_set_rate` on the EMC clock. The bisection used a
    post-request hook in `bpmp.c` that reads EMC back after every BPMP
    request at boot (`kernel/drivers/emc_hold.c`; build with
    `EMC_HOLD_BISECT` set to 1 in that file to log every request).
19. **Only what ends by `__data_end` survives the hand-off** (#1224).
    Step 9 copies `_kernel_file_size` (`__data_end - _start`) bytes, the
    PE `.data` raw data ends at the same place, and `primary_cpu` clears
    only `.bss`. The linker scripts had no rule for `.got`, so `ld` placed
    it as an orphan right after `__data_end`. The kexec path loaded it
    (it is in the ELF's RW segment), but after a UEFI-direct boot it held
    whatever was in RAM there. GCC reaches weak symbols through the GOT,
    so `camera_open("mock")` computed the frame size from two garbage
    pointers and the test kernel faulted in `camera_preprocess_mnist`;
    `cmd_reboot`'s weak `hailo_control_signal_driver_shutdown` and
    `cmd_hailo`'s `hailo_fw_*` read the same table. `.got`/`.got.plt` now
    sit inside `.data` in `kernel-jetson.ld` and `kernel.ld`, and
    `make test-jetson-uefi-layout` fails if any section with file
    contents lies past `__data_end` (`LAYOUT_ELF=<elf>` runs the checks
    on an existing image).

## Troubleshooting

| Symptom | Likely cause |
|---|---|
| L4TLauncher / Linux boots instead of SLM-OS | BootNext not set (deploy script failed), or the image on the ESP is not a PE file |
| `reloc: ABORT ...` then Linux boots | The relocation check refused the move; the line names the reason |
| Console stops after `C calling ExitBootServices` | Post-EBS fault before `primary_cpu`; the early VBAR_EL2 handler prints `!FAULT` with ESR/ELR/FAR over UARTC if it is a synchronous exception |
| `unsupported entry: Jetson boots UEFI-direct only (boot source: ...); halting` right after the banner | The image was not started by UEFI through the EFI stub (for example a kexec from Linux, or `slmos.elf` loaded by another loader). Jetson boots UEFI-direct only (ADR 0018): deploy `slmos.bin` with `scripts/jetson-uefi-deploy.sh` and boot it through the "SLM-OS NVMe" / "SLM-OS Direct" entry. The board stays halted (watchdog off) until power-cycled |
| `Unhandled Exception in EL3` later in boot | A driver touched an unpowered block (or an unbacked register); power it through its cold bring-up first |
| `xusb-cold: step N/5` is the last console line | The step stopped the board: 1-2 are BPMP calls, 3 pads/fuse MMIO, 4 FPCI, 5 the CNR wait |
| `xusb-cold: controller not ready, USBSTS=...` | CNR never cleared: the falcon did not start from IFR firmware |
| `cam_i2c cold: ... controller left unpowered` at boot, or `imx219: cam_i2c not powered` | BPMP refused a step of the cam_i2c cold run (the line names it); `camstate` shows the I2C3 clock as BPMP sees it. No controller register was touched |
| `imx219: cam_i2c controller wedged after init` | `tegra_i2c_init` timed out on a clocked controller (-7). Sticky until `slm.camera.imx219_session_reset()` from `lua-admin` |
| `imx219: cam_i2c controller wedged at boot` | The boot-time cold run reached the controller but `tegra_i2c_init` timed out. `imx219` and captures return -7 at once, without retrying, until `slm.camera.imx219_session_reset()` from `lua-admin`, which reruns the cold sequence on next use |
| `rj45: ... not started; no C8 access made (rc=-2N)` at boot | The RJ45 (RTL8168 on PCIe C8) boot step refused: -22 BPMP unavailable, -20 C8 not powered (its bring-up did not complete). `rtldiag` and `pcietrain` refuse the same way and return the code; no C8 register was touched (`kernel/drivers/pcie/pcie_c8_guard.h`, #25). -21 (not a UEFI boot) is reachable only on QEMU DIRECT: a non-UEFI Jetson boot halts at the refusal first |
| `cdc_ecm: no USB device` after a UEFI boot | No connected USB2 root port at enumeration; check the `xhci: cold boot — device on USB2 PORTSC[...]` line |
| Board stuck in SLM-OS on every power cycle | Expected on jetson-nano-2 since 2026-11-30 (BootOrder starts "SLM-OS Direct"). On another board: a `BOOTAA64.efi` reached the NVMe ESP, or BootOrder was changed. Either way, pick "UEFI SD Device" from the UEFI boot manager (F11 at the prompt: two `serial_send` calls confirmed before the power cycle, `keys=["F11","F11","F11","F11","F11"]` then `keys=["Down","Enter"]`, as in "Ways back to SD Linux", path A) and fix it from Linux |
| `rtl` prints a refusal with -39 | The C8 endpoint is not usable: link down, or not enumerated since the last power-up or retrain (`c8 status` shows which). No register was read |
| `GA10B cold bring-up stopped at step N` at boot | The log names the step; `nvgpu cold` resumes from it. `acr`/`pmu`/`falcons` failures print the falcon mailboxes and the PMU's RISC-V debug-buffer lines (`pmu-fw:`) |
| `nvgpu cold check` FAIL, or `sched stats` / `eviction stats` show only fallbacks | `nvgpu cold` must reach `done=policies`; the boot log names a skipped kind (`sched-mlp-gpu:` / `eviction-qnet-gpu:` warnings: shader missing from the operator library, or AI_SCHED=OFF). `gpu debug on` traces each dispatch (slow: it prints under the dispatch lock) |
| Network, telnet and the serial shell all stop, but the board is powered | CPU 0 is wedged with IRQs masked. `thermal log 2000` (start it first) keeps printing from another CPU: a frozen CPU 0 tick count names the stuck task. Look for a lock taken from an IRQs-off path while a preemptible task holds it (#1093) |
| SD Linux does not come up (no SSH, silent console) | Recover without a re-flash: F11 at the firmware prompt and choose UEFI Shell, both with `serial_send` calls confirmed before the power cycle (`keys=["F11","F11","F11","F11","F11"]`, then `keys=["Down","Down","Down","Enter"]`; path B), run `FS3:\EFI\L4T\l4t.efi` (an L4TLauncher copy on the NVMe ESP, so it boots the NVMe rootfs), then mount `mmcblk0p1` from there and fix it. The UEFI Shell sees the SD ext4 rootfs read-only. Type one short command per line; long lines get mangled on this console |
