set -e; cd /tmp/claude-1000/s/530786520787/scratchpad/work-boot; T=../tree/kernel
mkdir -p bpmp/src; cp $T/drivers/bpmp/{mrq,ivc}.c $T/drivers/bpmp/{mrq,ivc}.h bpmp/src/
# host build only: ARM barriers become compiler barriers
sed -i 's/"dmb sy"/""/;s/"dsb sy"/""/' bpmp/src/ivc.c
gcc -w -g -fsanitize=address -Ibpmp/inc -Ibpmp/src -o bpmp/t bpmp/main.c bpmp/src/mrq.c bpmp/src/ivc.c && ./bpmp/t
for s in 2 4; do for m in 512M 1G; do timeout 20 qemu-system-aarch64 -machine virt,dumpdtb=dtb/s$s-$m.dtb -cpu cortex-a76 -smp $s -m $m -nographic >/dev/null 2>&1; done; done
gcc -w -g -DPLATFORM_QEMU_VIRT -Dstrncmp=__builtin_strncmp -I$T/include -I$T/lib/fdt -o dtb/t dtb/main.c $T/src/dtb.c $T/lib/fdt/fdt.c
for d in dtb/*.dtb; do ./dtb/t $d; done
