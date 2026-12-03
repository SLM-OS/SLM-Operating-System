<!-- Draft for #1187; not posted. The orchestrator posts it after the C5 critic. -->

ESP hygiene tally from the kexec-sunset Phase 2 parity run (#1252, C5), 2026-12-03, images from main 23786ed9. C1-C3 ran on jetson-nano-2, C4 on jetson-nano-1. Every count is recounted from the raw output of each `scripts/jetson-uefi-deploy.sh` invocation (`docs/archive/structural/parity-2/C1..C4/esp-*.txt`, `*-check.txt`); the full table is `docs/archive/structural/parity-2/C5/tables.md`.

| | nano-2 | nano-1 | Overall |
|---|---|---|---|
| Invocations | 12 | 4 | 16 |
| ESP writes | 8 (2 deploy `BOOT=none`, 2 `--restore`, 3 `--session`, 1 `--session-clear`) | 2 (1 `--session`, 1 `--session-clear`) | 10 |
| `--check` (read-only) | 4 | 2 | 6 |
| `fsck.vfat -n` runs (2 per write, 1 per check) | 20 | 6 | 26 |
| FAT errors reported | 0 | 0 | 0 |
| Non-zero exits | 0 | 0 | 0 |
| Exit 5 `ESP_NOT_PRESENT` (#1328) | 0 | 0 | 0 |
| Retries | 0 | 0 | 0 |
| Checksum mismatches (fresh-mount read-back) | 0 | 0 | 0 |

- No `PREV_EXISTS`, `NOTHING_TO_RESTORE` or `esp: ... appeared after Ns` line in any output: the ESP node was present at first look on all 16 runs.
- Before/after `--check` pairs match on both boards (same files, sizes, sha256, BootCurrent, BootOrder); nano-2 ends with `SLMOS.efi` `e639471193f089e7` and no `.prev`, nano-1 with `2344cca7bd49a259`.
- The #1311 loop (`scripts/jetson-uefi-loop.sh`, nano-1: `arm 2`, 2 hook BootNext writes, `disarm`) writes only EFI variables and SD Linux rootfs files, never the ESP (confirmed in the script).
- "0 FAT errors" means all 26 fsck runs returned 0: the script discards fsck's output on success, so no per-run fsck text exists.
- Evidence gap: 9 of the 16 raw outputs (C3's five writes, all four of C4's) have no header line, so they record no command, time or exit code. Exit 0 is inferred from the success line, which the script prints only on its exit-0 paths.

Power-ups after an SD Linux `systemctl poweroff` (#1329 evidence, table in `C5/tables.md`): 3. On nano-2, one 15 s `power_cycle` (~25 s after ping stopped) was silent and recovered with `power_off` + 45 s + `power_on`; one 15 s `power_cycle` (~7 s after ping stopped) booted. On nano-1, one `power_off` + 45 s + `power_on` (52 s off) booted.
