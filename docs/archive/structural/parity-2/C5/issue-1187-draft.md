<!-- Draft for #1187; not posted. The orchestrator posts it after the C5 critic. -->

ESP hygiene tally from the kexec-sunset Phase 2 parity run (#1252, C5), 2026-12-03, images built at 23786ed9 (test.bin and sshd.bin report 23786ed9-dirty). C1-C3 ran on jetson-nano-2, C4 on jetson-nano-1. Every count is recounted from the raw output of each `scripts/jetson-uefi-deploy.sh` invocation (`docs/archive/structural/parity-2/C1..C4/esp-*.txt`, `*-check.txt`); the full table is `docs/archive/structural/parity-2/C5/tables.md`.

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

- No `PREV_EXISTS`, `NOTHING_TO_RESTORE` or `esp: ... appeared after Ns` line in any output. The script prints no `appeared after` line when `udevadm settle` alone brings the ESP node up (`jetson-uefi-deploy.sh:277-283`), so whether the node was present at first look is not recorded.
- Before/after `--check` pairs match on both boards (same files, sizes, sha256, BootCurrent, BootOrder); nano-2 ends with `SLMOS.efi` `e639471193f089e7` and no `.prev`, nano-1 with `2344cca7bd49a259`.
- The #1311 loop (`scripts/jetson-uefi-loop.sh`, nano-1: `arm 2`, 2 hook BootNext writes, `disarm`) writes only EFI variables and SD Linux rootfs files, never the ESP (confirmed in the script).
- Scope of "0 FAT errors": it counts 26 exit statuses of `fsck.vfat -n`, all 0. The script discards fsck's output on success, so no fsck text is on record, and neither is the dosfstools version.
- Evidence gap: 9 of the 16 raw outputs (C3's five writes, all four of C4's) have no header line, so they record no command, time or exit code. For the 7 headerless writes, exit 0 is inferred from the success line (`done:` or `BootNext=...; rebooting`), which the script prints only on its exit-0 paths. The 2 headerless `--check` outputs (C4) print no such line; for them exit 0 is derived: the output reached the `efi:` entry listing (`:355`), after which only the MISMATCH test remains, and the first check had no sha argument while the second's listed prefix `2344cca7bd49a259` equals the expected one recorded in C4's TSV (the command line comes from that TSV only). No headerless file records the local `$?`.

Power-ups after an SD Linux `systemctl poweroff` (#1329 evidence, table in `C5/tables.md`): 3. On nano-2, one 15 s `power_cycle` (~25 s after ping stopped) was silent and recovered with `power_off` + 45 s + `power_on` (off 45 s or 48 s: C1's power-ups.tsv gives both power_off times); one 15 s `power_cycle` (~7 s after ping stopped) booted. On nano-1, one `power_off` + 45 s + `power_on` (52 s off) booted.
