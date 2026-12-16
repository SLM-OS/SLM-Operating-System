#!/usr/bin/env bash
#
# test-files-persist.sh - /mnt/files keeps a file across boots when the
# board has an SD card with a FAT boot partition (#1551).
#
# Boots a production QEMU_VIRT kernel twice with the same SD card image
# (sdhci-pci + sd-card), laid out like a Pi 5 card: MBR, partition 1 FAT32
# with the kernel image and config.txt on it, no /slmstore. kernel_main()
# runs unmodified, so the test covers the real order of the /mnt/files
# mount and the boot-media gate (#414), not a copy of it:
#
#   boot 1  write a file with a fresh random text, read it back
#   (QEMU is stopped, as a power cut after the write would)
#   boot 2  read the file
#
# Passes when boot 2 prints the text, the files that were on the FAT
# partition before the run are unchanged after it, and the only thing added to
# the partition is slmstore/files.lfs. `kernel status` in each
# boot is the control: it must read the kernel image from the card, so a
# card the kernel cannot use is a setup error (exit 2), not a test failure.
#
# Usage: scripts/test-files-persist.sh <slmos.elf> [timeout-seconds-per-boot]
# Environment: OUT_DIR  logs and card image (default build/files-persist)
#              QEMU_GUARD  command prefix that caps QEMU (from the Makefile)
# Needs mtools and qemu-system-aarch64. Exit: 0 pass, 1 fail, 2 setup error.

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ELF="${1:?usage: test-files-persist.sh <slmos.elf> [timeout]}"
TIMEOUT="${2:-120}"
OUT_DIR="${OUT_DIR:-$ROOT/build/files-persist}"
CARD="$OUT_DIR/card.img"
PART="$CARD@@1M"

[ -f "$ELF" ] || { echo "test-files-persist: missing $ELF" >&2; exit 2; }
for tool in mformat mcopy mdir qemu-system-aarch64; do
    command -v "$tool" >/dev/null || {
        echo "test-files-persist: $tool not found (apt: mtools, qemu-system-arm)" >&2
        exit 2
    }
done

mkdir -p "$OUT_DIR"
rm -f "$CARD" "$OUT_DIR"/*.log "$OUT_DIR"/*.out

# 512 MiB card: MBR with one FAT32 (LBA) partition from 1 MiB to the end.
truncate -s 512M "$CARD"
python3 -I - "$CARD" <<'PY'
import struct, sys
start, total = 2048, 512 * 2048
entry = struct.pack("<B3sB3sII", 0x80, b"\xfe\xff\xff", 0x0C, b"\xfe\xff\xff",
                    start, total - start)
with open(sys.argv[1], "r+b") as f:
    f.seek(446)
    f.write(entry)
    f.seek(510)
    f.write(b"\x55\xaa")
PY
mformat -i "$PART" -F -T $((511 * 2048)) -h 64 -s 32 -H 2048 ::
head -c 1500000 /dev/urandom >"$OUT_DIR/kernel_2712.img"
printf 'kernel=kernel_2712.img\n' >"$OUT_DIR/config.txt"
mcopy -i "$PART" "$OUT_DIR/kernel_2712.img" "$OUT_DIR/config.txt" ::/

# boot <log> <command>...  Boot the card, run the commands, stop QEMU.
boot() {
    local log="$1" fifo="$OUT_DIR/stdin.fifo" pid want=1 cmd
    shift
    rm -f "$fifo"
    mkfifo "$fifo"
    exec 9<>"$fifo"
    : >"$log"
    # shellcheck disable=SC2086  # QEMU_GUARD is a command prefix
    ${QEMU_GUARD:-} timeout "$TIMEOUT" \
        qemu-system-aarch64 -machine virt -cpu cortex-a76 -smp cores=4 -m 1G \
            -nographic -accel tcg,tb-size=128 -nic none -no-reboot \
            -drive id=slmos-sd,if=none,format=raw,file="$CARD" \
            -device sdhci-pci -device sd-card,drive=slmos-sd \
            -kernel "$ELF" >"$log" 2>&1 <&9 &
    pid=$!
    for cmd in "" "$@"; do
        if [ -n "$cmd" ]; then
            printf '%s\r' "$cmd" >&9
        fi
        while [ "$(grep -a -c 'slmos>' "$log" || true)" -lt "$want" ]; do
            if ! kill -0 "$pid" 2>/dev/null; then
                exec 9>&-
                echo "test-files-persist: no prompt after '${cmd:-boot}' ($log)" >&2
                tail -c 1500 "$log" >&2
                exit 1
            fi
            sleep 0.2
        done
        want=$((want + 1))
    done
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
    exec 9>&-
    rm -f "$fifo"
    if ! grep -a -q 'active kernel:  kernel_2712.img (1500000 bytes)' "$log"; then
        echo "test-files-persist: the kernel cannot read the card ($log)" >&2
        exit 2
    fi
}

TEXT="persist-$(od -An -N8 -tx1 /dev/urandom | tr -d ' \n')"
FILE=/mnt/files/p1551.txt

boot "$OUT_DIR/boot1.log" "kernel status" "write $FILE $TEXT" "cat $FILE"
# The write command's echo also has the text, so ask for a line of its own.
if ! tr -d '\r' <"$OUT_DIR/boot1.log" | grep -a -q "^$TEXT"; then
    echo "test-files-persist: boot 1 did not read its own write back ($OUT_DIR/boot1.log)" >&2
    exit 2
fi
boot "$OUT_DIR/boot2.log" "kernel status" "cat $FILE"

fail=0
for n in 1 2; do
    dev=$(grep -a -o 'Mounted LittleFS at /mnt/files (device: [^)]*)' \
        "$OUT_DIR/boot$n.log" | tail -1 || true)
    echo "boot $n: ${dev:-/mnt/files not mounted}"
done
if grep -a -q "$TEXT" "$OUT_DIR/boot2.log"; then
    echo "[PASS] $FILE written in boot 1 was read in boot 2"
else
    echo "[FAIL] $FILE written in boot 1 is gone in boot 2:"
    grep -a "^cat: " "$OUT_DIR/boot2.log" || true
    fail=1
fi
for f in kernel_2712.img config.txt; do
    if mcopy -n -i "$PART" "::/$f" "$OUT_DIR/$f.out" &&
       cmp -s "$OUT_DIR/$f" "$OUT_DIR/$f.out"; then
        echo "[PASS] $f on the boot partition is unchanged"
    else
        echo "[FAIL] $f on the boot partition changed"
        fail=1
    fi
done
# Every file and directory on the partition, one path per line.
listing=$(mdir -b -/ -a -i "$PART" :: | sed 's|^::||' | sort)
expected=$(printf '%s\n' /config.txt /kernel_2712.img /slmstore/ /slmstore/files.lfs)
if [ "$listing" = "$expected" ]; then
    echo "[PASS] the kernel added only slmstore/files.lfs to the boot partition"
else
    echo "[FAIL] unexpected content on the boot partition:"
    diff <(echo "$expected") <(echo "$listing") || true
    fail=1
fi
exit "$fail"
