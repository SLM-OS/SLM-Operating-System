# C5 critic, round 1 (blind)

Inputs read: `C5/tables.md`, `C5/issue-1187-draft.md`; `C1..C4/esp-*`,
`*-check.txt`, `esp-transactions.tsv`, `power-ups.tsv`, `tables.md`,
C4 `loop-*.txt`; captures under `~/slmos-ref/derivatives/parity-2/C1..C4/`;
`scripts/jetson-uefi-deploy.sh`, `scripts/jetson-uefi-loop.sh`. No brief,
no `parity-2.md`, no other critic file.

## Verdicts

| Cell | Verdict | Kind | Evidence | Fix |
|---|---|---|---|---|
| FAT errors = 0 (bar for #1187) | PASS | - | 16 raw outputs, each with its pass line: 10 x `esp: fsck clean before and after` (C1/esp-02, -03; C2/esp-02; C3/esp-01..05; C4/esp-02, -03), 6 x `esp: fsck clean; fresh mount` (C1/esp-01, -04; C2/esp-01; C3/after-check; C4/esp-01, -04). `jetson-uefi-deploy.sh:285-291`: a failing fsck exits 1 before either line (`:345`, `:415`) can print, so the line proves fsck returned 0 whether or not stderr was saved. 10 x 2 + 6 x 1 = 26 runs, 0 failures. | None for the count. State the scope with it: "0" is 26 exit statuses of `fsck.vfat -n`; no fsck text and no dosfstools version is on record. |
| Exit 5 = 0, retries = 0 | PASS | - | Exit 5 (`:272-276`) happens before the first fsck, so the fsck pass line in all 16 outputs rules it out for those invocations. An overwritten earlier attempt is ruled out for the headerless files by time: an exit 5 needs >= 30 s, and the first invocation after each SD Linux boot ended 2-10 s after ssh answered (C3/power-ups.tsv:4,6,8,10 ssh 10:35:04 / 10:47:08 / 11:02:54 / 11:09:45Z vs file mtimes 10:35:14, 10:47:10, 11:02:57, 11:09:46Z; C4/power-ups.tsv:2 ssh 11:19:44Z vs `esp-01-check.txt` mtime 11:19:51Z). No `ESP_NOT_PRESENT`, `exit=5` or retry in any C1..C4 file. | None for the count. |
| Completeness: raw output per invocation | PASS | - | 16 invocations in the four `esp-transactions.tsv` (4 + 2 + 6 + 4), each with a file; mtimes are within 3 s of the TSV time, except `C3/after-check.txt` (header 11:09:54Z, mtime 11:10:15Z). Every SD Linux visit in the four `power-ups.tsv` is accounted for; no further invocation is named in `C1..C4/tables.md` or the checklists. Headerless files are tied to their rows by content: BootOrder `0002,...` and `Boot000E` session entry are nano-1's, `Boot000F` is nano-2's; the printed prefixes equal `sha256sum` of `images/sshd.bin` (`3d2c48c8f939d1b4`) and `production.bin` (`d4f4b91589f93531`). | None required. For later runs: one wrapper that writes command, time, `2>&1` and `$?` for every invocation (9 of 16 have none; `C2/esp-01-check.raw` vs `.txt` shows headers were added after the run). |
| Completeness: #1311 loop does not touch the ESP | PASS | - | `jetson-uefi-loop.sh:62-134`: no `mount`, no `fsck`, no ESP path; writes are the unit, hook and state on the rootfs and `efibootmgr --bootnext` / `-N` (`:98`, `:126-127`). C4 `loop-arm.txt`, `loop-disarm.txt`, both status files: BootOrder unchanged. | None. |
| tables.md: "`appeared after` 0 (the ESP node was present at first look every time)" | FAIL | method/evidence | `jetson-uefi-deploy.sh:277-279`: on the first pass of the wait loop the script runs `udevadm settle` and, if the node then exists, `break`s with `waited` still 0, so `:283` prints nothing. A node missing at first look and created during the settle (the #1328 case, up to 30 s) leaves no trace in the output. The outputs show only that no 1 s sleep iteration was needed. | Reword to "no `appeared after` line; the script prints none when `udevadm settle` alone brings the node up, so first-look presence is not recorded". Drop "present at first look". |
| tables.md: exit `0*` for rows 13 and 16 (C4 `--check`) | FAIL | method/evidence | The stated basis is "the final success line (`done: ...` or `BootNext=...; rebooting`)". `--check` prints neither (`:340-361`); `C4/esp-01-check.txt` and `esp-04-check.txt` end at an `efi:` line. Exit 0 can still be derived: the output reached `:355`, leaving only the MISMATCH test (`:358`); row 13 has no sha argument, and row 16's listed `2344cca7bd49a259` equals the expected prefix in `C4/esp-transactions.tsv:5`. | Replace the footnote for the two `--check` rows with that derivation, and say the command line (so the expected sha) comes from the TSV only. |
| #1329 table (report, not a parity cell) | PASS | - | 3 power-ups after an SD Linux `systemctl poweroff`: C1/power-ups.tsv:3 (silent; `C1/uefi-01.txt:1` "Captured 0 lines in 540.0s"), C2/power-ups.tsv:2 (`C2/run-01.txt:1` 1419 lines in 43.9 s, MB1 at :3, `slmos>` at :1420), C4/power-ups.tsv:4 (`C4/boot-02.txt:1` 107.8 s, MB1 :3, Direct Boot :1036, `reboot: Restarting system` :1547, second MB1 :1551, `slmos>` :2948). Recovery row `C1/uefi-01r.txt` 11654 lines. Intervals recomputed: 25 s, 7 s, 42 s after ping stop; off 15, 15, 52 s. No other row in the four TSVs follows a poweroff. | Minor: C1/power-ups.tsv:4 gives `power_off` both 07:21:04Z and "returned 07:21:01Z" (45 s or 48 s off); the table carries "~48 s" without noting it. All power/ping times are builder-typed notes, no tool log. |
| `issue-1187-draft.md` states only what the evidence supports | FAIL | method/evidence | (1) "the ESP node was present at first look on all 16 runs": unsupported, see the `udevadm settle` row. (2) "images from main 23786ed9": `test.bin` and `sshd.bin` report `23786ed9-dirty` (`C1/uefi-01r.txt:1067`, `C3/boot-03-power-on.txt:1081`); only `production.bin` is clean (`C2/run-01.txt:1067`). (3) "Exit 0 is inferred from the success line" does not cover C4's two `--check` outputs, which have no such line. The numeric table (16 / 10 / 6 / 26 / 0 / 0 / 0 / 0) and the #1329 paragraph match the recount. | Fix the three sentences as in the rows above; for (2) write "built at 23786ed9 (test.bin and sshd.bin report 23786ed9-dirty)". |

## Recomputed counts

| | nano-2 (C1-C3) | nano-1 (C4) | Overall | Builder |
|---|---|---|---|---|
| Invocations with a raw output | 12 | 4 | 16 | 16 |
| ESP writes | 8 | 2 | 10 | 10 |
| `--check` | 4 | 2 | 6 | 6 |
| `fsck clean before and after` lines | 8 | 2 | 10 | 10 |
| `fsck clean; fresh mount` lines | 4 | 2 | 6 | 6 |
| fsck runs implied (2 per write, 1 per check) | 20 | 6 | 26 | 26 |
| fsck failures / FAT errors | 0 | 0 | 0 | 0 |
| Exit 5 / retries | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |
| Failure markers (`ESP_NOT_PRESENT`, `MISMATCH`, `mismatch`, `PREV_EXISTS`, `NOTHING_TO_RESTORE`, `NO_ORIGINAL`, `reports errors`, `WARNING`, `appeared after`) | 0 | 0 | 0 | 0 |
| Outputs with a recorded `# exit=0` | 7 | 0 | 7 | 7 |
| Outputs with no header, time or exit | 5 | 4 | 9 | 9 |
| Power-ups after SD Linux `systemctl poweroff` | 2 (1 silent, 1 booted; both 15 s off) | 1 (booted; 52 s off) | 3 | 3 |

No count differs from the builder's. The three FAILs are statements, not
counts.

## Notes on the two questions asked

- **Is "0 FAT errors" supported when passing fsck output is discarded?**
  Yes, as a count of exit statuses. On failure the script prints
  `fsck.vfat -n reports errors on <dev> <when>` and the fsck text to
  stderr and exits 1 (`:286-290`); the pass line is on stdout and comes
  later. A saved output with the pass line therefore cannot come from a
  run in which a fsck failed, even if stderr was not saved. What a
  failure would look like in a stdout-only file: the pass line missing
  and, for writes, no `done:` / `BootNext=` line. None of the 16 looks
  like that.
- **Do headerless outputs prove exit 0?** For the 7 headerless writes,
  yes for the remote script: `done:` is followed by `exit 0` (`:426-427`)
  and `BootNext=...; rebooting` is the last command (`:440-441`). For the
  2 headerless `--check` outputs, only through the derivation in the
  table, which needs the command line from the TSV. In no headerless file
  is the local `$?` itself on record.
- Not checked by this evidence: the ESP's state between invocations
  (no SD Linux `FAT-fs` kernel line appears in any capture, but the
  captures do not show the dmesg of the ssh sessions), and whether SD
  Linux mounts the ESP itself.
