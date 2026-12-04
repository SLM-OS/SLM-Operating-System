# C5 tables: deploy hygiene across the parity-2 run (#1187, #1252)

Builder record, 2026-12-03. No lab hardware used: every count below is
recounted from the raw `esp-*.txt` / `*-check.txt` outputs in
`docs/archive/structural/parity-2/C1..C4/`, cross-checked against each
component's `esp-transactions.tsv`, and from each `power-ups.tsv` plus the
captures it cites. Facts and counts only.

## What touches the ESP (from the scripts)

`scripts/jetson-uefi-deploy.sh` runs one remote shell on the board's SD
Linux per invocation:

| Mode | ESP mounted rw | fsck.vfat -n runs | EFI variables written |
|---|---|---|---|
| deploy (`BOOT=none` / `next`) | yes (`cp` SLMOS.new, `bak` to SLMOS.efi.prev, `mv`) | 2 (before, after) | `BOOT=next` only: BootNext to "SLM-OS NVMe" |
| `--restore`, `--clear-prev`, `--put`, `--rm` | yes | 2 | none |
| `--session` | yes (`cp` SESSION.efi) | 2 | creates "SLM-OS Session" if missing (`efibootmgr -C`, not in BootOrder), BootNext |
| `--session-clear` | yes (`rm` SESSION.efi) | 2 | deletes a BootNext pointing at the entry, deletes the entry |
| `--check` | no (read-only mount after a flush and cache drop) | 1 | none |
| `--bootnext`, `--clear-bootnext` | no (never mounted) | 1 | BootNext set / deleted |

Every mode first waits up to `ESP_WAIT_SECS` (30) for the ESP node; if it
never appears the script exits 5 (`ESP_NOT_PRESENT`) before any fsck
(lines 266-283). It prints `esp: <dev> appeared after Ns` only if a 1 s
sleep iteration was needed: when the node is missing at first look and
`udevadm settle` alone brings it up, the loop breaks with `waited` still 0
and nothing is printed (lines 277-283). `fsck_or_die` (lines 285-291) discards fsck.vfat's output on success
and exits 1 on any error after printing the fsck output to stderr; so a raw
output holding `esp: fsck clean before and after` (writes, line 415) or
`esp: fsck clean; fresh mount` (`--check`, line 345) proves every fsck in
that invocation returned 0. The fsck text itself is never recorded on
success, so there is no fsck message to recount, only the pass line.

`scripts/jetson-uefi-loop.sh` (#1311) never mounts or fscks the ESP.
`arm` writes the unit, hook and state files on the SD Linux rootfs
(`/etc/systemd/system`, `/usr/local/sbin`, `/var/lib/slmos-uefi-loop`);
the hook writes only BootNext (`efibootmgr --bootnext`) and its counter on
the rootfs; `disarm` removes those files and deletes a leftover BootNext.
Confirmed: the loop's BootNext writes are EFI variables only.

## Every deploy-script invocation

C1-C3 on jetson-nano-2 (192.168.4.5), C4 on jetson-nano-1 (192.168.4.100).
"fsck" = pass line present (`clean`). Exit: `0` where the raw file records
`# exit=0`; `0*` where the raw file has no header and exit 0 is inferred
from the final success line (`done: ...` or `BootNext=...; rebooting`),
which the script prints only on its exit-0 paths (`done:` is followed by
`exit 0`, lines 426-427; `BootNext=...; rebooting` is the last command,
lines 440-441); `0**` for the two headerless `--check` outputs (rows 13
and 16), which print neither line: see the note under the table. In no
headerless file is the local `$?` itself on record.

| # | Comp | Board | Time (UTC) | Command | Exit | fsck before | fsck after | Exit 5 / retry | Other markers | Raw file |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | C1 | nano-2 | 07:09:35 | `--check` | 0 | clean (single) | n/a | none / n/a | SLMOS.efi `e639471193f089e7` | `C1/esp-01-check.txt` (= `before-check.txt`) |
| 2 | C1 | nano-2 | 07:09:49 | `BOOT=none` deploy `test.bin` | 0 | clean | clean | none / n/a | backup .prev `e6394711...`; SLMOS.efi `4581a0ec85cfa507` | `C1/esp-02-deploy.txt` |
| 3 | C1 | nano-2 | 09:24:48 | `--restore` | 0 | clean | clean | none / n/a | SLMOS.efi `e6394711...`, .prev absent | `C1/esp-03-restore.txt` |
| 4 | C1 | nano-2 | 09:24:55 | `--check e639471193f089e7` | 0 | clean (single) | n/a | none / n/a | no MISMATCH | `C1/esp-04-check.txt` (= `after-check.txt`) |
| 5 | C2 | nano-2 | 09:29:51 | `--check` | 0 | clean (single) | n/a | none / n/a | SLMOS.efi `e6394711...` | `C2/esp-01-check.txt` (+ `.raw`, = `before-check.txt`) |
| 6 | C2 | nano-2 | 09:30:17 | `BOOT=none` deploy `production.bin` | 0 | clean | clean | none / n/a | backup .prev `e6394711...`; SLMOS.efi `d4f4b91589f93531` | `C2/esp-02-deploy.txt` |
| 7 | C3 | nano-2 | 10:35:11 | `--session` `sshd.bin` | 0* | clean | clean | none / n/a | SESSION.efi `3d2c48c8f939d1b4`; created Boot000F; BootNext=000F | `C3/esp-01-session.txt` |
| 8 | C3 | nano-2 | 10:47:08 | `--session` `sshd.bin` | 0* | clean | clean | none / n/a | SESSION.efi `3d2c48c8...`; BootNext=000F | `C3/esp-02-session.txt` |
| 9 | C3 | nano-2 | 11:02:54 | `--session` `sshd.bin` | 0* | clean | clean | none / n/a | SESSION.efi `3d2c48c8...`; BootNext=000F | `C3/esp-03-session.txt` |
| 10 | C3 | nano-2 | 11:09:45 | `--session-clear` | 0* | clean | clean | none / n/a | SESSION.efi absent; deleted Boot000F | `C3/esp-04-session-clear.txt` |
| 11 | C3 | nano-2 | 11:09:46 | `--restore` | 0* | clean | clean | none / n/a | SLMOS.efi `e6394711...`, .prev absent | `C3/esp-05-restore.txt` |
| 12 | C3 | nano-2 | 11:09:54 | `--check e639471193f089e7` | 0 | clean (single) | n/a | none / n/a | no MISMATCH; only SLMOS.efi listed | `C3/after-check.txt` |
| 13 | C4 | nano-1 | 11:19:49 | `--check` | 0** | clean (single) | n/a | none / n/a | SLMOS.efi `2344cca7bd49a259` | `C4/esp-01-check.txt` (= `before-check.txt`) |
| 14 | C4 | nano-1 | 11:20:07 | `--session` `production.bin` | 0* | clean | clean | none / n/a | SESSION.efi `d4f4b91589f93531`; created Boot000E; BootNext=000E | `C4/esp-02-session.txt` |
| 15 | C4 | nano-1 | 11:38:15 | `--session-clear` | 0* | clean | clean | none / n/a | SESSION.efi absent; deleted Boot000E | `C4/esp-03-session-clear.txt` |
| 16 | C4 | nano-1 | 11:38:32 | `--check 2344cca7bd49a259` | 0** | clean (single) | n/a | none / n/a | no MISMATCH | `C4/esp-04-check.txt` (= `after-check.txt`) |

`0**` (rows 13 and 16, C4 `--check`): `--check` prints no `done:` or
`BootNext=` line (lines 340-361), and `C4/esp-01-check.txt` and
`esp-04-check.txt` end at an `efi:` line. Exit 0 is derived instead: the
output reached line 355 (the `efi: Boot... SLM-OS` listing), after which
only the MISMATCH test (line 358) can fail. Row 13 was run with no sha
argument, so that test cannot fire; row 16's listed `SLMOS.efi` prefix
`2344cca7bd49a259` equals the expected prefix in
`C4/esp-transactions.tsv:5`. The command line, and so the expected sha,
comes from the TSV only.

Markers searched in all 16 raw outputs: `ESP_NOT_PRESENT` 0, `appeared
after` 0 (no `appeared after` line was printed; the script prints none
when `udevadm settle` alone brings the node up, lines 277-283, so
first-look presence is not recorded), `PREV_EXISTS`
0, `NOTHING_TO_RESTORE` 0, `NO_ORIGINAL` 0, `checksum mismatch` 0,
`MISMATCH` 0, `fsck.vfat -n reports errors` 0, `WARNING ... BOOTAA64` 0.
Every row agrees with its component's `esp-transactions.tsv` (time,
command, exit, fsck cells).

SLMOS.efi chain on nano-2, from the raw outputs: `e6394711` (1, 5) ->
`4581a0ec` test.bin with .prev `e6394711` (2) -> `e6394711`, .prev absent
(3, 4) -> `d4f4b915` production.bin with .prev `e6394711` (6) ->
SESSION.efi `3d2c48c8` beside it (7-9) -> SESSION.efi absent (10) ->
`e6394711`, .prev absent (11, 12). nano-1: `2344cca7` unchanged (13, 16),
SESSION.efi `d4f4b915` present between 14 and 15. Before/after `--check`
pairs: nano-2 (1 vs 12) and nano-1 (13 vs 16) list the same files, sizes,
hashes, BootCurrent and BootOrder.

## Totals

| | nano-2 (C1-C3) | nano-1 (C4) | Overall |
|---|---|---|---|
| Invocations | 12 | 4 | 16 |
| ESP writes | 8 (2 deploy, 2 `--restore`, 3 `--session`, 1 `--session-clear`) | 2 (1 `--session`, 1 `--session-clear`) | 10 |
| `--check` (read-only) | 4 | 2 | 6 |
| fsck.vfat -n runs | 20 (8 x 2 + 4 x 1) | 6 (2 x 2 + 2 x 1) | 26 |
| FAT errors reported (see scope note) | 0 | 0 | 0 |
| Non-zero exits | 0 | 0 | 0 |
| Exit 5 (`ESP_NOT_PRESENT`) | 0 | 0 | 0 |
| Retries / retries passed | 0 / n/a | 0 / n/a | 0 / n/a |
| Checksum mismatch after write | 0 | 0 | 0 |
| Exit code recorded in raw file | 7 (C1 4, C2 2, C3 `after-check`) | 0 | 7 of 16 |

Scope of "FAT errors 0": it is the count of 26 exit statuses of
`fsck.vfat -n`, all 0 (proved by the pass lines, lines 285-291, 345,
415). No fsck text and no dosfstools version is on record.

EFI-variable-only writes in the run (no ESP access): nano-2, by the deploy
script, Boot000F created once, BootNext set 3 times, Boot000F deleted
once. nano-1, by the deploy script, Boot000E created once, BootNext set
once, Boot000E deleted once; by `jetson-uefi-loop.sh`, `arm 2` (11:26:35Z,
`loop-arm.txt`), 2 hook BootNext writes (C4 boots 2 and 3), `disarm`
(11:38:05Z, `loop-disarm.txt`, no leftover BootNext reported). No
`--bootnext` / `--clear-bootnext` invocation. BootOrder was the same in
every `--check` and loop status output of a board.

## #1329: power-ups after an SD Linux `systemctl poweroff`

All rows from the four `power-ups.tsv` files whose `preceded_by` is an SD
Linux `systemctl poweroff`, checked against the cited capture.

| # | Comp | Board | `poweroff` sent | Ping stopped | Power cut | Ping stop -> cut | Off time | Method | Firmware output | Reached | Capture |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | C1 | nano-2 | 07:10:20Z (capture header) | 07:10:28Z | ~07:10:53Z | ~25 s | 15 s | `power_cycle` | **no**: 0 lines in 540 s, CRLF probe 0 lines in 10 s; health: power on, ping false, serial true | **no** (silent board) | `~/slmos-ref/derivatives/parity-2/C1/uefi-01.txt` (3 lines, header only) |
| 1r | C1 | nano-2 | (recovery of row 1, board silent but powered) | - | `power_off` returned 07:21:01Z | - | ~48 s (or 45 s, see note) | `power_off`, 45 s, `power_on` 07:21:49Z | yes (11653 lines) | yes (`slmos>`) | `.../C1/uefi-01r.txt` (11654 lines) |
| 2 | C2 | nano-2 | 09:30:42Z | 09:30:52Z | ~09:30:59Z (estimated from claim stamp) | ~7 s | 15 s | `power_cycle` | yes (MB1 at line 3, 1419 lines) | yes (`slmos>` 43.9 s after `power_cycle` returned) | `.../C2/run-01.txt` (1428 lines) |
| 3 | C4 | nano-1 | 11:26:57Z | 11:27:05Z | 11:27:47Z (`power_off`) | 42 s | 52 s | `power_off`, 45 s, `power_on` 11:28:39Z | yes (MB1 at line 3) | yes (SD Linux, hook warm reset, `slmos>` 107.8 s after `power_on`) | `.../C4/boot-02.txt` (3251 lines) |

Counts: 3 power-ups followed an SD Linux `systemctl poweroff` (2 on
nano-2, 1 on nano-1). Short off (15 s `power_cycle`): 2, of which 1 silent
(C1, nano-2) and 1 booted (C2, nano-2). Long off (`power_off` + 45 s +
`power_on`): 1 planned (C4, 52 s) plus 1 recovery (C1 row 1r, ~48 s); both
booted. Row 1r's off time is 45 s or 48 s: `C1/power-ups.tsv:4` gives
`power_off` both as 07:21:04Z and as "returned 07:21:01Z", with
`power_on` 07:21:49Z. All power and ping times in these rows are
builder-typed notes, not a tool log. C1 commented the silent row on #1329 (C1/tables.md, issue comment
7373680877).

SD Linux `systemctl poweroff` with no later power-up in the run (board
left off): C3 11:10:28Z (nano-2, `power_off` 11:10:55Z) and C4 11:38:42Z
(nano-1, `power_off` 11:39:16Z). Power-ups from "board off" at a
component's start (C1 07:08:07Z, C4 11:18:43Z) record no cause for the
off state, so they are not in this table.

## Missing or inconsistent evidence

1. **No header in 9 raw outputs.** `C3/esp-01..05-*.txt` and
   `C4/esp-01..04-*.txt` (and `C4/before-check.txt`, `C4/after-check.txt`)
   hold only the script's output: no command line, no timestamp, no exit
   code. For those invocations time and command come from the TSVs only;
   the image is identified by the printed sha256 prefix (`3d2c48c8` =
   `sshd.bin`, `d4f4b915` = `production.bin`), and exit 0 is inferred from
   the success line (writes) or derived as in the `0**` note (the two
   `--check` outputs). Whether these files captured stderr is not recorded;
   the failure paths (fsck error, exit 5, mismatch) all exit before the
   success lines, so their presence still rules those failures out.
2. **C3 `--check` has no `esp-NN` file**: its raw output is
   `C3/after-check.txt` (header and `# exit=0` present). Naming only.
3. **C1 `esp-transactions.tsv`** has no board column (the brief puts C1 on
   nano-2; the raw `--check` outputs show nano-2's BootOrder `0009,...`)
   and leaves the exit-5 column empty instead of "none"/"no".
4. **C4 `power-ups.tsv` omits C4 boot 1**, the warm reboot the
   `--session` deploy started at ~11:20:10Z (C4/tables.md lists it); C3's
   TSV does list its three deploy warm reboots as rows. Not a #1329 row.
5. **C1 row 1 `poweroff` send time** (07:10:20Z) is only in the
   `uefi-01.txt` capture header, not in `power-ups.tsv`. C2 row 2's power
   cut time is an estimate (claim renewal stamp), as its TSV says.
6. **C4 hook BootNext writes**: the hook's own `slmos-uefi-loop:` line
   does not appear in `boot-02.txt` or `boot-03.txt`. Each shows
   `L4TLauncher: Attempting Direct Boot` (boot-02 L1036, boot-03 L202),
   SD Linux `reboot: Restarting system` (boot-02 L1547, boot-03 L713),
   then a second MB1 pass (boot-02 L1551, boot-03 L717) and the session
   image; the BootNext write is inferred from that and from
   `loop-arm.txt` / `loop-disarm.txt`.
7. **fsck detail**: by design the script records only pass/fail for each
   fsck (output discarded on success), so "0 FAT errors" means 26 of 26
   `fsck.vfat -n` runs returned 0; there is no per-run fsck text and no
   dosfstools version on record.
8. No deploy-script invocation was found in any component's tables,
   checklists or notes without a raw output file (grep of
   `jetson-uefi-deploy`, `--session`, `--restore`, `--check`, `--bootnext`
   over `C1..C4/*.md`, `*.txt`).

## Round 2 changes (2026-12-03, after `critic-r1.md`)

Text only; no count changed.

1. Dropped "the ESP node was present at first look every time": no
   `appeared after` line was printed, and the script prints none when
   `udevadm settle` alone brings the node up (`jetson-uefi-deploy.sh:277-283`),
   so first-look presence is not recorded. Same change in the
   "What touches the ESP" paragraph and in `issue-1187-draft.md`.
2. Rows 13 and 16 (C4 `--check`): exit marked `0**` with the derivation
   from line 355 and the MISMATCH test (row 13 no sha argument; row 16's
   listed prefix equals the expected one in `C4/esp-transactions.tsv:5`;
   command line from the TSV only), in place of the success-line footnote,
   which `--check` output does not have. Missing-evidence item 1 updated
   to match.
3. Added the scope note for "FAT errors 0" (26 exit statuses of
   `fsck.vfat -n`; no fsck text or dosfstools version on record), here and
   in missing-evidence item 7.
4. #1329 table: C1 recovery off time is 45 s or 48 s (both `power_off`
   times are in `C1/power-ups.tsv:4`); power and ping times are
   builder-typed notes.
5. `issue-1187-draft.md`: "built at 23786ed9 (test.bin and sshd.bin
   report 23786ed9-dirty)"; exit-0 sentence covers the two `--check`
   outputs by the derivation; FAT-error scope note added.
