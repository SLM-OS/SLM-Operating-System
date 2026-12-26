#!/usr/bin/env python3
"""check-boot-fat.py - only boot_fat.c attaches and mounts the FAT volume.

FatFs has one volume, one attached card and no lock (#802).
boot_fat_session_begin() (kernel/include/boot_fat.h) takes the lock, attaches
the card and mounts the volume. A caller that does those steps itself takes the
volume from whoever is using it, so the names of the steps are refused outside
these files:

  fs/boot_fat.c     the session
  include/fat32.h   the declarations
  src/fat_entry.c   f_mount only: a remount by the session's holder

Tests (kernel/tests) prepare cards without a session, and kernel/lib holds
FatFs itself; neither is checked.

Usage: check-boot-fat.py [kernel directory]   (default: kernel)
Exits 1 and names each use that breaks the rule.
"""
import os
import re
import sys

STEPS = re.compile(r"\b(fatfs_disk_attach|fatfs_disk_detach|f_mount)\b")
# Comments and string literals; newlines are kept so line numbers match.
SKIP = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"', re.S)
ALL = {"fatfs_disk_attach", "fatfs_disk_detach", "f_mount"}
ALLOWED = {
    "fs/boot_fat.c": ALL,
    "include/fat32.h": {"fatfs_disk_attach", "fatfs_disk_detach"},
    "src/fat_entry.c": {"f_mount"},
}
NOT_CHECKED = {"lib", "tests"}


def main(argv):
    kernel = argv[1] if len(argv) > 1 else "kernel"
    bad = []
    if not os.path.isfile(os.path.join(kernel, "fs/boot_fat.c")):
        print(f"check-boot-fat: {kernel}/fs/boot_fat.c not found")
        return 1
    for root, dirs, files in os.walk(kernel):
        if root == kernel:
            dirs[:] = [d for d in dirs if d not in NOT_CHECKED]
        dirs.sort()
        for name in sorted(files):
            if not name.endswith((".c", ".h")):
                continue
            path = os.path.join(root, name)
            allowed = ALLOWED.get(os.path.relpath(path, kernel), set())
            with open(path, encoding="utf-8", errors="replace") as f:
                text = SKIP.sub(lambda m: "\n" * m.group(0).count("\n"), f.read())
            for m in STEPS.finditer(text):
                if m.group(1) not in allowed:
                    line = text.count("\n", 0, m.start()) + 1
                    bad.append(f"{path}:{line}: {m.group(1)}()")
    for where in bad:
        print(f"check-boot-fat: {where}: use boot_fat_session_begin() and "
              "boot_fat_session_end() (boot_fat.h, #802)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
