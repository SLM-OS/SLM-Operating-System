#!/bin/bash
# jd.sh <tag> <image>: from SD Linux: check, stage the image as SESSION.efi, power the OS off, wait for ping to stop
S=<scratch>; D=$S/ev/1693/ipc/run; IP=$(cat $S/ev/1695/nano1.ip); DEP=$S/wt/series3/scripts/jetson-uefi-deploy.sh; n=0
until ssh -o BatchMode=yes -o ConnectTimeout=5 root@$IP true 2>/dev/null; do [ $((n++)) -gt 60 ] && { echo "no ssh"; exit 1; }; sleep 2; done
$DEP --check $IP > $D/check-$1.txt 2>&1; rc=$?; [ $rc = 5 ] && { sleep 10; $DEP --check $IP > $D/check-$1.txt 2>&1; rc=$?; }
cat $D/check-$1.txt; [ $rc = 0 ] || exit $rc
grep -q BootNext: $D/check-$1.txt && { echo "BootNext NOT consumed"; exit 1; }
grep -q 'BootOrder: 0002,0001,0008,0007,000A,0009,0000,000B,000C$' $D/check-$1.txt || { echo "BootOrder CHANGED"; exit 1; }
ssh -o BatchMode=yes root@$IP 'nvpmodel -q | head -1'
echo "image $(sha256sum $2 | cut -c1-16)"
$DEP --session --no-reboot $IP $2 > $D/deploy-$1.txt 2>&1; rc=$?; cat $D/deploy-$1.txt; [ $rc = 0 ] || exit $rc
for i in $(seq 60); do ping -c1 -W1 $IP >/dev/null 2>&1 || break; sleep 1; done; sleep 3
ping -c1 -W1 $IP >/dev/null 2>&1 && { echo "still up"; exit 1; }; echo "ping stopped $(date -u +%T)"
