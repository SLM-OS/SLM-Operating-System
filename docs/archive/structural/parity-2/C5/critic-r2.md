# C5 critic, round 2 (blind)

Re-judged after the builder's text-only revision of `C5/tables.md` and
`C5/issue-1187-draft.md` (`git diff 54b642cf -- docs/archive/structural/parity-2/C5/`).
Same inputs and rules as `critic-r1.md`. The diff changes no count and no
table cell other than the exit marks of rows 13 and 16 and the off time
of #1329 row 1r; the round 1 recount stands and was not repeated beyond
the lines the edits cite.

## Verdicts

| Cell | Verdict | Kind | Evidence | Fix |
|---|---|---|---|---|
| FAT errors = 0 (bar for #1187) | PASS | - | Unchanged from round 1: pass line in all 16 raw outputs (10 `fsck clean before and after`, 6 `fsck clean; fresh mount`), `jetson-uefi-deploy.sh:285-291` exits 1 before `:345` / `:415` on any fsck failure; 26 runs, 0 failures. The new scope note (tables.md "Scope of FAT errors 0", missing-evidence item 7, draft bullet) says what the 0 is and what is not on record. | None. |
| Exit 5 = 0, retries = 0 | PASS | - | Unchanged: exit 5 (`:272-276`) precedes the first fsck, so the pass line rules it out in all 16; ssh-up times vs file mtimes leave no room for an overwritten 30 s failed attempt (C3/power-ups.tsv:4,6,8,10; C4/power-ups.tsv:2). | None. |
| Completeness: raw output per invocation | PASS | - | Unchanged: 16 TSV rows, 16 files; headerless files tied to board and image by content. The gap (9 of 16 without command, time or exit; local `$?` never recorded for them) is now stated in the table footnote, missing-evidence item 1 and the draft. | None. |
| Completeness: #1311 loop does not touch the ESP | PASS | - | Unchanged: `jetson-uefi-loop.sh:62-134`, no mount, fsck or ESP path. | None. |
| tables.md: `appeared after` statement (round 1 FAIL) | PASS | - | "Present at first look" is gone from both places (script paragraph and marker list); the replacement matches `jetson-uefi-deploy.sh:277-283`: `udevadm settle`, `break` with `waited` 0, nothing printed. The only remaining "first look" wording says it is not recorded. | None. |
| tables.md: exit for rows 13 and 16 (round 1 FAIL) | PASS | - | Rows marked `0**` with the derivation: both C4 `--check` files end at `efi: Boot000D* SLM-OS NVMe` (script `:355`), only the MISMATCH test (`:358-360`) follows; row 13 has no sha argument, row 16's listed `2344cca7bd49a259` equals the expected prefix in `C4/esp-transactions.tsv:5`; the command line is said to come from the TSV only. The `0*` footnote's line references (`:426-427`, `:440-441`) are right. | None. |
| #1329 table (report, not a parity cell) | PASS | - | Unchanged rows; row 1r now gives "~48 s (or 45 s)" with the source of both (`C1/power-ups.tsv:4`), and the times are labelled builder-typed notes. | None. |
| `issue-1187-draft.md` states only what the evidence supports (round 1 FAIL) | PASS | - | (1) First-look sentence replaced by "not recorded". (2) "built at 23786ed9 (test.bin and sshd.bin report 23786ed9-dirty)" matches `C1/uefi-01r.txt:1067`, `C3/boot-03-power-on.txt:1081`, and the clean `production.bin` banner (`C2/run-01.txt:1067`, `C4/boot-01.txt:1071`). (3) Exit-0 sentence splits 7 headerless writes (C3 5 + C4 2) from the 2 C4 `--check` outputs and gives the derivation. Numeric table unchanged (16 / 10 / 6 / 26 / 0 / 0 / 0 / 0 / 0). | None. |

## New statements checked

No new unsupported statement found. One sentence is loose but not wrong
in context, and no verdict rests on it: missing-evidence item 1 still
ends "the failure paths (fsck error, exit 5, mismatch) all exit before
the success lines, so their presence still rules those failures out".
That holds for the 7 headerless writes. The two `--check` outputs have no
success line and their MISMATCH exit comes after the last printed line;
the sentence before it now sends them to the `0**` derivation. Optional
wording: add "(writes)" after "success lines".

## Counts (unchanged from round 1, equal to the builder's)

| | nano-2 (C1-C3) | nano-1 (C4) | Overall |
|---|---|---|---|
| Invocations with a raw output | 12 | 4 | 16 |
| ESP writes / `--check` | 8 / 4 | 2 / 2 | 10 / 6 |
| fsck runs (2 per write, 1 per check) | 20 | 6 | 26 |
| fsck failures / FAT errors | 0 | 0 | 0 |
| Exit 5 / retries | 0 / 0 | 0 / 0 | 0 / 0 |
| Outputs with `# exit=0` / headerless | 7 / 5 | 0 / 4 | 7 / 9 |
| Power-ups after SD Linux `systemctl poweroff` | 2 (1 silent, 1 booted; 15 s off) | 1 (booted; 52 s off) | 3 |
