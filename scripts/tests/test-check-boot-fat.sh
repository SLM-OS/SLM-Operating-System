#!/bin/bash
#
# test-check-boot-fat.sh - Host-only test for scripts/check-boot-fat.py.
set -euo pipefail

CHECK="$(cd "$(dirname "$0")/.." && pwd)/check-boot-fat.py"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
fails=0

expect() {  # expect <name> <exit status> <grep pattern or "-"> <file under kernel/>; source on stdin
    local name="$1" want="$2" pattern="$3" file="$WORK/kernel/$4" got=0 output
    rm -rf "$WORK/kernel"
    mkdir -p "$WORK/kernel/fs" "$(dirname "$file")"
    echo 'f_mount(0, "0:", 0); fatfs_disk_attach(d); fatfs_disk_detach();' > "$WORK/kernel/fs/boot_fat.c"
    cat > "$file"
    output="$(python3 "$CHECK" "$WORK/kernel" 2>&1)" || got=$?
    if [[ "$got" != "$want" ]]; then
        echo "FAIL: $name: exit $got, wanted $want"; echo "$output"
        fails=$((fails + 1))
    elif [[ "$pattern" != "-" ]] && ! grep -qE "$pattern" <<<"$output"; then
        echo "FAIL: $name: no match for '$pattern'"; echo "$output"
        fails=$((fails + 1))
    else
        echo "PASS: $name"
    fi
}

# What each caller did before #802.
expect "a caller's own attach fails" 1 "src/x.c:2: fatfs_disk_attach" src/x.c <<'C'
    dev = boot_media_acquire();
    fatfs_disk_attach(dev);
C
expect "a caller's own detach fails" 1 "drivers/x.c:1: fatfs_disk_detach" drivers/x.c <<'C'
    fatfs_disk_detach();
C
expect "a caller's own mount fails" 1 "ai_accel/hailo/x.c:4: f_mount" ai_accel/hailo/x.c <<'C'
/* a comment
 * of three
 * lines */ const char *s = "text";
    res = f_mount (&fs, "0:", 1);
C
expect "a pointer to a step fails" 1 "src/x.c:1: f_mount" src/x.c <<'C'
FRESULT (*mount)(FATFS *, const TCHAR *, BYTE) = f_mount;
C
expect "an attach in fat_entry.c fails" 1 "fat_entry.c:1: fatfs_disk_attach" src/fat_entry.c <<'C'
    fatfs_disk_attach(dev);
C
expect "a file of the same name elsewhere fails" 1 "src/boot_fat.c:1" src/boot_fat.c <<'C'
    fatfs_disk_attach(dev);
C

expect "a session passes" 0 - src/x.c <<'C'
    if (boot_fat_session_begin(BOOT_FAT_NORMAL, &vol) == BOOT_FAT_OK) {
        res = f_open(&fp, path, FA_READ);
        (void)boot_fat_session_end();
    }
C
expect "the holder's remount passes" 0 - src/fat_entry.c <<'C'
    FRESULT mount_res = f_mount(fs, vol, 1);
C
expect "the declarations pass" 0 - include/fat32.h <<'C'
void fatfs_disk_attach(struct blkdev *dev);
void fatfs_disk_detach(void);
C
expect "tests pass" 0 - tests/x.c <<'C'
    fatfs_disk_attach(dev);
C
expect "FatFs itself passes" 0 - lib/fatfs/ff.c <<'C'
FRESULT f_mount(FATFS *fs, const TCHAR *path, BYTE opt)
C
expect "comments and text pass" 0 - src/x.c <<'C'
/* f_mount() and fatfs_disk_attach() are boot_fat.c's */
    ERROR("f_mount failed");    // fatfs_disk_detach()
C

got=0
python3 "$CHECK" "$WORK/nowhere" > /dev/null || got=$?
if [[ "$got" != 1 ]]; then
    echo "FAIL: a missing directory: exit $got, wanted 1"
    fails=$((fails + 1))
fi

if [[ "$fails" -ne 0 ]]; then
    echo "test-check-boot-fat: $fails failure(s)"
    exit 1
fi
echo "test-check-boot-fat: all passed"
