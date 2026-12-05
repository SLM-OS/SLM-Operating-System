# P6 board states, before and after (#1252)

Records are in `~/slmos-ref/derivatives/sunset-3/P6/state/`, with pi-5-1's card listings in `P6/e/`. They were taken from labctl MCP results:

- `run_health_check`
- `bindings_list`
- `actuation_status`
- `sdwire_info`, `sdwire_ls` and `sdwire_cat` (`config.txt` only)

and from `jetson-uefi-deploy.sh --check` and `jetson-uefi-loop.sh status` on SD Linux. Each board was claimed with `hold="session"` and released before the next board started. No other claims were active.

## jetson-nano-2 (cells a, b, c, f, g)

| Item | Before (~10:05Z) | After (~18:58Z) |
|---|---|---|
| Power / health | off; ping false, serial true | off; ping false, serial true |
| `recovery_mode` binding (relay-a ch 1) | desired released, last_state open, cycle_count 14 | desired released, last_state open, cycle_count 14 |
| `SLMOS.efi` | 9193472 B, `e639471193f089e7` | 9193472 B, `e639471193f089e7` |
| BootOrder | `0009,0001,0008,0007,000D,000C,000B,000A,0003,0005,0002,0004,0000,0006` | same |
| BootNext / session entry / `.prev` / `SESSION.efi` | none | none (session entry Boot000F deleted by `--session-clear` in f1) |
| `/root` | `nano2-before-root.txt` | file list unchanged (`nano2-after-root.txt`). Only the directory's own mtime moved, from the f1 copy and f6 delete of `slmos-sunset3-integ-prod.elf` |
| `/usr/local/bin/slmos-kexec` | 55806 B, `3d5e19018e77fbae…` | unchanged |

- Last OS action: `systemctl poweroff` from SD Linux at 18:56:47Z, ping gone at 18:56:57Z, then labctl `power_off`.
- Every power-on after an OS poweroff waited at least 45 s off; f5 waited 46 s.

## jetson-nano-1 (cell d)

| Item | Before (~18:58Z) | After (~19:29Z) |
|---|---|---|
| Power / health | off; ping false, serial true | off; ping false, serial true |
| `recovery_mode` binding (relay-b ch 1) | desired released, last_state open, cycle_count 12 | desired released, last_state open, cycle_count 12 |
| `SLMOS.efi` | 8930304 B, `2344cca7bd49a259` | same (`--check` output identical) |
| BootOrder | `0002,0001,0008,0007,0006,0005,0004,0003,000A,0009,0000,000B,000C` | same |
| #1311 loop | `loop: not armed` | `loop: not armed` (disarmed; unit, hook and state removed) |
| Session entry | none | none (`Boot000E 'SLM-OS Session'` deleted by `--session-clear`) |
| ESP tree | no models | `/EFI`, `/EFI/L4T/l4t.efi`, `/EFI/SLMOS/SLMOS.efi`. The model and the `slmos/` folder were removed with `--rm` |

- Last OS action: `systemctl poweroff` from SD Linux at 19:29:05Z, ping gone at 19:29:14Z, then labctl `power_off`.

## pi-5-1 (cell e)

| Item | Before (~19:29Z) | After (~19:58Z) |
|---|---|---|
| Power / health | off; ping false, serial true | off; ping false, serial true |
| Bindings | none | none |
| Card | one FAT32 partition `SLMOS`; `config.txt` `kernel=kernel_2712.img` | unchanged |
| `kernel_2712.img` | 6935256 B, mtime 2026-10-29T04:54:04Z | 6935256 B, mtime 2026-10-29T04:54:04Z (restored from `.prev`) |
| `kernel_2712.img.prev` | absent | absent |
| `kernel8.img` | 6935256 B, 2026-10-29T04:54:04Z | untouched |
| `slmstore/` | `e/before-ls.txt` | unchanged |
| Whole recursive listing | `e/before-ls.txt`, 415 entries | `e/after-ls.txt`, identical (`diff` exit 0) |

- Staged images `build/kernel/sunset3-{integ,bench}-pi5-{test,prod}.img` in the main checkout were deleted.
- `sdwire_update` without `reboot` leaves the board off.

## Required end states (orchestrator)

| Board | Required | Met |
|---|---|---|
| jetson-nano-2 | `SLMOS.efi` `e639471193f089e7`, BootOrder `0009`, off | yes |
| jetson-nano-1 | `SLMOS.efi` `2344cca7bd49a259`, #1311 loop disarmed, off | yes |
| pi-5-1 | original `kernel_2712.img`, off | yes |
