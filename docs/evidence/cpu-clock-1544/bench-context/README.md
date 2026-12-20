# `bench context` before and after the clock boost (PR #1637)

`bench context 1 1000`, three runs per cold boot, on 2026-12-20 (UTC). The
ledger row is in [`context-switch.md`](../../../perf/context-switch.md). The
files hold the console text as received over telnet, with the time of each
command.

| Board | Image | Boots | Run means, ns | Mean (sd) |
|---|---|---|---|---|
| pi-5-2 | before: main `f69b4437`, sha256 `7a9a3c642d440aa0...` | 2 | 234, 234, 234 / 233, 234, 233 | 233.67 (0.52) |
| pi-5-2 | after: `b57b79a5`, sha256 `5539eb434b316c22...` | 3 | 235, 234, 234 / 234, 232, 232 / 235, 233, 233 | 233.56 (1.13) |
| jetson-nano-1 | before: main `f69b4437`, sha256 `50e910afb0aa7324...` | 2 | 163, 161, 162 / 163, 162, 163 | 162.33 (0.82) |
| jetson-nano-1 | after: `b57b79a5`, sha256 `5b372a3678d6a8bb...` | 2 | 162, 161, 160 / 162, 160, 160 | 160.83 (0.98) |

- **Order:** pi-5-2 before, then after. jetson-nano-1 before, after, after,
  before. All CPUs of the Jetson requested NDIV 135 (1728 MHz) on every boot.
- **The first pi-5-2 "before" boot was not fresh:** it had run the 25-minute idle
  measurement of #1544 first, with a model loaded.
- **jetson-nano-1 booted session images** (`SESSION.efi`, `--session
  --no-reboot`), each from a power-on. Before the two "after" boots the board
  was off for about 44 s and 33 s, less than the 45 s the procedure asks for. It
  booted normally both times and the two boots agree. `nano1-before.txt` and
  `nano1-after.txt` show its boot state, identical before and after.
