#!/usr/bin/env bash
# qemu-store.sh <slmos.elf> <files.lfs> <outdir>: boot the production QEMU
# kernel with an SD card laid out like a Pi 5's whose /slmstore/files.lfs is the
# given store, list /mnt/files and load smol.gguf from it. The kernel must be
# built with RUST_HEAP_MB 48 in kernel/include/config.h (a local edit): QEMU's
# 4 MB Rust heap can't hold the model's tokenizer. Card setup as scripts/test-files-persist.sh.
set -euo pipefail
elf=$1 store=$2 out=$3
mkdir -p "$out"
card="$out/card.img" log="$out/qemu.log" part="$out/card.img@@1M" fifo="$out/in.fifo"
rm -f "$card" "$fifo"
truncate -s 512M "$card"
python3 -I - "$card" <<'PY'
import struct, sys
start, total = 2048, 512 * 2048
with open(sys.argv[1], "r+b") as f:
    f.seek(446)
    f.write(struct.pack("<B3sB3sII", 0x80, b"\xfe\xff\xff", 0x0C, b"\xfe\xff\xff", start, total - start))
    f.seek(510)
    f.write(b"\x55\xaa")
PY
mformat -i "$part" -F -T $((511 * 2048)) -h 64 -s 32 -H 2048 ::
mmd -i "$part" ::/slmstore
mcopy -i "$part" "$store" ::/slmstore/files.lfs
mkfifo "$fifo"
exec 9<>"$fifo"
systemd-run --user --scope -q -p MemoryMax=3G -p CPUQuota=200% timeout 300 \
    qemu-system-aarch64 -machine virt -cpu cortex-a76 -smp cores=4 -m 1G -nographic \
    -accel tcg,tb-size=128 -nic none -no-reboot \
    -drive id=sd,if=none,format=raw,file="$card" -device sdhci-pci -device sd-card,drive=sd \
    -kernel "$elf" >"$log" 2>&1 <&9 &
want=1
for cmd in "" "ls /mnt/files" "slm load /mnt/files/smol.gguf" "slm list" "shutdown"; do
    [ -z "$cmd" ] || printf '%s\r' "$cmd" >&9
    [ "$cmd" != shutdown ] || break
    until grep -a -q "KERNEL PANIC" "$log" && exit 1; [ "$(grep -a -c 'slmos>' "$log")" -ge "$want" ]; do kill -0 $! || exit 1; sleep 0.2; done
    want=$((want + 1))
done
wait
rm -f "$fifo" "$card"
grep -a 'loaded handle' "$log"
