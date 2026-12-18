# #1539: cold boots of a session image on jetson-nano-1 (`--no-reboot`)

Hardware validation of `scripts/jetson-uefi-deploy.sh --session --no-reboot`
on jetson-nano-1 (SD Linux at 192.168.4.100), 2026-12-17/18 UTC. Each boot:

1. From SD Linux, `--session --no-reboot` (or `--no-reboot --session`) deploys
   `build/kernel/slmos.bin` as `SESSION.efi`, sets BootNext to "SLM-OS
   Session" (Boot000E) and powers SD Linux off.
2. Wait for ping to stop, `power_read` (OS off: 0 W, outlet on), `power_off`,
   `power_read` (outlet off), wait 50 s, `power_read` (still off), `power_on`.
3. `serial_capture(timeout=180, until_pattern="slmos>|PANIC|panic|Unhandled Exception|L4TLauncher|login:")`,
   then `kernel status` (round 2 also `c8 status` and `rtl status`).
4. `power_cycle` from the running SLM-OS back to SD Linux, `--check`.

After the last boot: `--session-clear`, then `--check <ip> 2344cca7bd49a259`.

Off time is labctl server time from `power_off` to `power_on` (each taken
from the claim's `expires_at` minus 1800 s in that call's result); the
`power_read` server times inside each window all read `outlet_on: false`.

## Round 2: final script (head `69a8255a`, image sha256 `5618f1e422f77669`)

Before boot 1, the critic's form `--session <ip> <img> --no-reboot` was run
on the real host: refused, exit 2, board not contacted
(`round2/boot1-trailing-option-refused.txt`; SD Linux uptime unchanged).

| Boot | Command | OS off (0 W) | `power_off` | Off reads | `power_on` | Off (s) | `slmos>` | `kernel status` sha | New `[ERROR]` | C8 / RJ45 | BootNext after | BootOrder unchanged |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | `--session --no-reboot` | 23:54:16.1 | 23:54:18.1 | 23:54:21.7, 23:55:14.3 | 23:55:15.5 | 57.4 | yes (Coldboot, 40.1 s capture) | `69a8255a` | none | MSI 500/500, rtl8168 up, eth0 registered, link down (no carrier) | unset | yes |
| 2 | `--session --no-reboot` | 23:58:26.0 | 23:58:27.8 | 23:58:31.0, 23:59:24.1 | 23:59:25.8 | 58.0 | yes (Coldboot, 40.0 s) | `69a8255a` | none | MSI 500/500, rtl8168 up, eth0 registered, link down | unset | yes |
| 3 | `--no-reboot --session` | 00:02:21.6 | 00:02:23.9 | 00:02:29.4, 00:03:22.3 | 00:03:24.8 | 60.9 | yes (Coldboot, 40.0 s) | `69a8255a` | none | MSI 500/500, rtl8168 up, eth0 registered, link down | unset | yes |

`[WARN]` lines: only `/mnt/files is a RAM disk (64 MB)` on each boot. The RJ45
link is down with no carrier on every boot: no cable link at the board's
RJ45 at the time (not established which).

## Round 1: first script (build `9f8d184f`, image sha256 `b0548370aa2430d4`)

| Boot | Command | `power_off` | Off read | `power_on` | Off (s) | `slmos>` | `kernel status` sha | New `[ERROR]` | C8 / RJ45 (boot log) | BootNext after | BootOrder unchanged |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | `--session --no-reboot` | 23:27:53.1 | 23:27:55.3 | 23:28:50.1 | 57.0 | yes (Coldboot, 39.9 s) | `9f8d184f` | none | MSI 500/500, rtl8168 up | unset | yes |
| 2 | `--session --no-reboot` | 23:31:46.9 | 23:31:50.8, 23:32:43.2 | 23:32:45.1 | 58.2 | yes (Coldboot, 40.2 s) | `9f8d184f` | none | `[WARN] pcie-c8: cold bring-up stopped at msi: no interrupt delivered (rc=-35)`, RJ45 not registered (#1340) | unset | yes |
| 3 | `--no-reboot --session` | 23:35:33.3 | 23:35:36.5, 23:36:30.4 | 23:36:32.2 | 58.9 | yes (Coldboot, 40.0 s) | `9f8d184f` | none | same as boot 2 (#1340) | unset | yes |

Round 1 boot 1 had one off read only: a `power_read` issued in the same
message as the wait ran before it (23:27:58.1, also off).

## Board state

Both rounds: before record and final `--check` identical
(`round*/check-before.txt`, `round*/check-final.txt`): `SLMOS.efi`
`2344cca7bd49a259`, BootOrder
`0002,0001,0008,0007,0006,0005,0004,0003,000A,0009,0000,000B,000C`, no
BootNext, `Boot000D* SLM-OS NVMe` only. Claimed with custody id
`deploy/1539-no-reboot`, each change recorded, released at SD Linux with
`functional: yes`.

## Files

- `round*/bootN-serial.txt`: the full `serial_capture` from power-on to
  `slmos>` (firmware and SLM-OS boot log, all `[INFO]`/`[WARN]` lines).
- `round*/bootN-deploy.txt`: the deploy script's output.
- `round*/bootN-check-after.txt`: `--check` back at SD Linux after the boot.
- `round2/bootN-shell.txt`: `kernel status`, `c8 status`, `rtl status`.
- `round2/session-clear.txt`, `round*/check-before.txt`, `round*/check-final.txt`.
