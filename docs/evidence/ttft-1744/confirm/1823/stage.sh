# usage: stage.sh <outdir>; SD Linux coming up: check, stage the session image, shut down
O=$1; IP=192.168.4.5; mkdir -p $O
for i in $(seq 1 40); do nc -z -w2 $IP 22 2>/dev/null && break; sleep 2; done; sleep 6
ssh -o BatchMode=yes root@$IP 'cut -d" " -f1 /proc/uptime; nvpmodel -q | head -1' | tee $O/linux.txt
scripts/jetson-uefi-deploy.sh --check $IP > $O/before.txt 2>&1; echo "check $?"; grep "BootNext\|BootOrder\|SESSION" $O/before.txt
scripts/jetson-uefi-deploy.sh --session --no-reboot $IP build/kernel-jetson-nano-2/slmos.bin 2>&1 | tee $O/deploy.txt | tail -5
for i in $(seq 1 30); do ping -c1 -W1 $IP >/dev/null 2>&1 || break; sleep 1; done; sleep 8; echo down; date -u
