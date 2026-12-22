set -e
cd "$(dirname "$0")"; T=../tree/kernel
gcc -g -O1 -w -include shim.h -Werror=implicit-function-declaration -fsanitize=address -fno-sanitize-recover -fno-builtin -ffunction-sections -Wl,--gc-sections -DLFS_NO_MALLOC -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR -DLFS_NO_ASSERT -DPLATFORM_X86_64 -I$T/include -I$T/lib/littlefs -I$T l.c $T/fs/littlefs_slm.c $T/fs/littlefs_vfs.c $T/lib/littlefs/lfs.c $T/lib/littlefs/lfs_util.c -o l; export ASAN_OPTIONS=detect_leaks=0
./l
