set -e
T=../tree/kernel; cd "$(dirname "$0")"
gcc -g -O1 -w -Werror=implicit-function-declaration -fsanitize=address -fno-sanitize-recover -fno-builtin -DPLATFORM_QEMU_VIRT -I$T/include -I../tree/kernel/sched/ai -I$T/lib/fatfs -I$T/lib/littlefs -I$T h.c $T/src/blob_autoload.c $T/lib/fatfs/{ff,ffunicode,diskio}.c -o h; export ASAN_OPTIONS=detect_leaks=0
for n in 1 2 3 4 5 8; do ./h $n; echo; done
