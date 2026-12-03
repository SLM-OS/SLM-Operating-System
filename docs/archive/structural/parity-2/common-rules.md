# Parity-2: rules for every builder

Kexec-sunset Phase 2 parity run (#1252, gate c). A **measurement** run: no
code changes, no fixes, no edits to either known-failures list. Every defect
is filed as a GitHub issue with its captures, not fixed. Builders do **not**
grade their own results; a blind critic does that from the raw captures and
tables. Write counts and facts, never a verdict.

Worktree (cwd for every command):
`/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/kexec-sunset-Phase-2`
(branch `structural/parity-2`). Don't commit, push, switch branches or
build; the orchestrator commits and the images are built. Read the root
`CLAUDE.md` (Jetson section, lab rules) and
`.claude/skills/deploy-and-test/SKILL.md` (Jetson UEFI-direct steps, F11
path to SD Linux, `--runs`, networking smoke mode, Step 5 restore) first.

## Images (main 23786ed9, `~/slmos-ref/derivatives/parity-2/images/`)

| File | sha256 (full) | Banner sha |
|---|---|---|
| `production.bin` | `d4f4b91589f935318246b2da8e93a55415782011373928ed3e7370cc5a60a994` | 23786ed9 |
| `sshd.bin` (production + `NET_SSHD=ON`) | `3d2c48c8f939d1b4ea5002fdf3905f19ef5611cb2b4371864f9d754e61810314` | 23786ed9 |
| `test.bin` (SASS test kernel) | `4581a0ec85cfa507a8483bb4b6774c8441c5d6885647b13100bc2befe834387d` | 23786ed9 |
| `test.elf` (same build, for kexec) | `11f2189fb8c3988339999e9dc696c99773b00fe6565e3e262beee08d13cc29f4` | 23786ed9 |

Banners (corrected 01:52): `production.bin` reads `build 20261203065925
(23786ed9)`; `sshd.bin` reads `build 20261203070115 (23786ed9-dirty)`;
`test.bin`/`test.elf` read `build 20261203070353 (23786ed9-dirty)`. The
build counts untracked files, and two untracked run-log Markdown files
existed for the later two builds
(`~/slmos-ref/derivatives/parity-2/images/PROVENANCE.md`). Record the banner
verbatim; identity is the file sha256 and the unique build stamp.

`production.bin` and `sshd.bin` have the same build sha in `kernel status`;
tell them apart by the deploy script's `esp: ... sha256=` line and by
whether `adduser` / sshd exist.

## Lab rules (hard)

- Hardware only through the **labctl MCP tools** (never the labctl CLI),
  plus ssh/scp to a board's SD Linux and to test-pc (192.168.4.136, root,
  iperf3 client) as the skill allows. ESP writes and boot-variable changes
  only through `scripts/jetson-uefi-deploy.sh` (and the #1311 hook through
  `scripts/jetson-uefi-loop.sh`). No `mount`, no `/dev/sd*`, no `nc`, no
  `picocom`, no ser2net changes. No BL31/TF-A flashing. Don't read files.lfs
  through labctl. Never change a board's BootOrder.
- **The orchestrator holds the claim** on the board you are given. Don't
  call `claim_sbc`, `release_sbc` or `force_release_sbc`, and don't touch any
  other board. If a call says the board is claimed by someone else or the
  claim lapsed, stop and report. Do no lab work until the orchestrator says
  the board is yours.
- `boot_test` at most 3 runs per call. No foreground wait over 10 minutes.
  Never two `serial_capture` calls in one message. Kill only processes you
  started.
- Destructive labctl tools may answer `confirmation_required` with a token:
  check the plan, repeat the identical call with the token (single use,
  120 s).
- `serial_send` always with `capture_until` (literal `slmos>`, or a known
  last line). On Jetson, output can slip to the next send: if a reply is
  empty or belongs to the previous command, send it again and say so.
- Every boot: capture from the moment `power_cycle` returns to `slmos>`,
  save it whole, and run `kernel status` (the sha must be 23786ed9).
- If blocked (claim lost, board unreachable after the skill's retries, a
  Step 1b stop condition, a labctl defect), stop and report; don't work
  around it. If unsure whether an action is allowed, don't do it.

## Tallies every builder keeps (TSV in its summary dir)

- `esp-transactions.tsv`: one row per `jetson-uefi-deploy.sh` invocation,
  `--check` included (it runs fsck too): time, board, command, exit code,
  fsck before, fsck after (or n/a for `--check`: its one fsck), any exit 5
  (`ESP_NOT_PRESENT`, #1328) and whether the retry passed. Save each
  invocation's full output as `esp-NN-<cmd>.txt`.
- `power-ups.tsv`: one row per power-on: time, board, what preceded it (SD
  Linux `systemctl poweroff` / running SLM-OS / board off), off time in s
  (the `power_cycle` delay, or the gap between `power_off` and `power_on`),
  firmware output seen (y/n), reached `slmos>` or SD Linux (y/n). Rows after
  an SD Linux `systemctl poweroff` are #1329 evidence: if one gives a silent
  board, record it, then `power_off`, 45 s, `power_on`, and record that too.

## Filing

A defect (failed check, halt, wrong output) is filed: check
`gh issue list --search` first and comment on an open issue that already
owns it; otherwise `gh issue create` with labels `bug`, `platform:jetson`,
the subsystem label, a priority, `origin:hardware`, milestone `Backlog`,
citing capture paths and "found in the kexec-sunset Phase 2 parity run
(#1252, Cn)". Never write "fix/close/resolve #N".

## Where things go

- Raw serial captures and host-side raw output (iperf3 JSON etc.):
  `~/slmos-ref/derivatives/parity-2/<Cn>/`.
- Summaries, tables, TSVs, `--check` outputs:
  `docs/archive/structural/parity-2/<Cn>/`.
