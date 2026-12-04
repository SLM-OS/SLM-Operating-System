#!/bin/bash
# Final cleanup: test-pc temp files, then SD Linux poweroff and wait for ping to stop.
ssh -o ConnectTimeout=8 root@192.168.4.136 'rm -fv /tmp/parity2b-bulk_xfer.py /tmp/parity2b-1g.bin; ls /tmp/parity2b-* 2>&1'
ssh -o ConnectTimeout=8 -o StrictHostKeyChecking=no root@192.168.4.5 'ls /root/slmos-parity2b-* 2>&1; sha256sum /boot/efi/EFI/SLMOS/SLMOS.efi 2>/dev/null; date -u; systemctl poweroff'
for i in $(seq 1 40); do
  if ! ping -c1 -W1 192.168.4.5 >/dev/null; then echo "ping stopped $(date -u +%T)"; break; fi
  sleep 1
done
