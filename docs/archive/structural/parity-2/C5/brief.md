# C5 builder brief: deploy hygiene across the run (#1187)

Read `docs/archive/structural/parity-2/common-rules.md` first. C5 uses no
board: it aggregates what C1-C4 recorded. Start only when the orchestrator
says C1-C4 have finished their lab work.

## Scope

Every ESP transaction in the run: every `scripts/jetson-uefi-deploy.sh`
invocation on either board (deploys, `--session`, `--restore`,
`--session-clear`, `--check`), and the #1311 loop's BootNext writes if they
touch the ESP (they don't: efivars only; say so if you confirm it in the
script).

Bar cells (the critic grades; you report): FAT errors reported by any fsck,
before or after any write (count); exit 5 (`ESP_NOT_PRESENT`, #1328) events
and whether each retry passed.

## Procedure

1. Read each component's `esp-transactions.tsv` and every `esp-NN-*.txt`
   in `docs/archive/structural/parity-2/C1..C4/`. Recount from the
   `esp-*.txt` raw outputs, not from the TSVs: for each invocation, the
   fsck lines (before / after), their result, the exit code, any
   `ESP_NOT_PRESENT`, `PREV_EXISTS`, checksum mismatch.
2. Also grep every component's other files (tables, notes) for deploy-script
   invocations that have no `esp-*.txt`, and list them as missing evidence.
3. Write `docs/archive/structural/parity-2/C5/tables.md`: one row per
   invocation (component, board, time, command, exit, fsck before, fsck
   after, exit 5 / retry, raw file); totals per board and overall (writes,
   checks, fsck runs, FAT errors, exit 5s, retries passed); missing
   evidence.
4. Draft (don't post) the #1187 comment with the totals in
   `issue-1187-draft.md`; the orchestrator posts it after the critic.

## Hand back

`tables.md`, `issue-1187-draft.md`, and in your final message the totals and
any missing or inconsistent evidence.
