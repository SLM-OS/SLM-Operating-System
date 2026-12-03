# C1 builder brief: Jetson test suite, UEFI-direct vs kexec (jetson-nano-2)

You are the C1 builder in the kexec-sunset Phase 2 parity run (#1252, gate c).
This is a **measurement** job: no code changes, no fixes, no edits to either
known-failures list. Every defect you find is filed as a GitHub issue with
its captures, not fixed. You do **not** grade your own results; a blind
critic does that from your raw captures and tables. Don't write a verdict.

Repository worktree (cwd for every command):
`/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/kexec-sunset-Phase-2`
(branch `structural/parity-2`, at main 23786ed9 plus the run log). Read the
root `CLAUDE.md` (Jetson section, lab rules) and
`.claude/skills/deploy-and-test/SKILL.md` (Jetson UEFI-direct steps, F11
path to SD Linux, `--runs`, Step 5 restore) before starting. Don't commit
or push; the orchestrator does.

## Lab rules (hard)

- Hardware only through the **labctl MCP tools** (never the labctl CLI),
  plus ssh/scp to the board's SD Linux and to test-pc as the skill allows.
  ESP writes and boot-variable changes only through
  `scripts/jetson-uefi-deploy.sh`. No `mount`, no `/dev/sd*`, no `nc`, no
  `picocom`, no ser2net changes. No BL31/TF-A flashing. Don't read files.lfs
  through labctl.
- **The orchestrator holds the claim on jetson-nano-2 for you** (session
  hold). Don't call `claim_sbc`, `release_sbc` or `force_release_sbc`, and
  don't touch jetson-nano-1 or any other board. If a labctl call says the
  board is claimed by someone else or your claim lapsed, stop and report.
- `boot_test` at most 3 runs per call (not used in C1). No foreground wait
  over 10 minutes. Never two `serial_capture` calls in one message. Kill
  only processes you started.
- Destructive labctl tools may answer `confirmation_required` with a token:
  check the plan, repeat the identical call with the token (single use,
  120 s).
- Serial captures: `serial_send` always with `capture_until` (literal
  `slmos>` or a known last line). Suite capture patterns must **not**
  contain "panic" (test names include it).

## Images (main 23786ed9, in `~/slmos-ref/derivatives/parity-2/images/`)

| File | sha256 (full) | Use |
|---|---|---|
| `test.bin` | `4581a0ec85cfa507a8483bb4b6774c8441c5d6885647b13100bc2befe834387d` | UEFI arm, installed as `\EFI\SLMOS\SLMOS.efi` |
| `test.elf` | `11f2189fb8c3988339999e9dc696c99773b00fe6565e3e262beee08d13cc29f4` | kexec arm, copied to `/root/slmos-parity2-test.elf` on SD Linux |

Both come from one `make kernel-test PLATFORM=JETSON_ORIN_NANO` build with
the operator-library SASS (`make oplib-shaders` first). Short git sha in the
banner: 23786ed9.

## Board

jetson-nano-2, primary IP 192.168.4.5 (SD Linux, root). Console port
`jetson-nano-2` (alias `jetson-console`). Starting state: **off**,
recovery_mode binding released. A plain power cycle boots UEFI-direct
SLM-OS (BootOrder `0009,...`); SD Linux is reached only through the F11
boot manager (skill Step 2J.1: issue `power_cycle`, `serial_capture` until
"Boot Manager", and the F11x5 `serial_send` as consecutive calls in one
message; then `Down`,`Enter`).

## Procedure

1. **Before state.** `run_health_check`, `bindings_list` +
   `actuation_status(recovery_mode)` for jetson-nano-2. Reach SD Linux (F11).
   `scripts/jetson-uefi-deploy.sh --check 192.168.4.5` -> save as
   `before-check.txt`. Stop and report on any of the skill's Step 1b.7
   stop conditions (fsck errors, `.prev`/`.none` present, BootNext set,
   unexpected BootOrder, leftover session).
2. **Stage both images** (one ESP transaction, plus the scp):
   - `BOOT=none scripts/jetson-uefi-deploy.sh 192.168.4.5 ~/slmos-ref/derivatives/parity-2/images/test.bin`
     (replacing deploy: `SLMOS.efi` -> `SLMOS.efi.prev`, test image becomes
     `SLMOS.efi`; no reboot). The `esp: ... sha256=` line must match
     `test.bin`.
   - `scp test.elf root@192.168.4.5:/root/slmos-parity2-test.elf`, then
     `ssh root@192.168.4.5 'sync; sha256sum /root/slmos-parity2-test.elf'`
     must match `test.elf`. Don't touch `/root/slmos.elf`.
3. **Ten pairs, interleaved: UEFI i, then kexec i, for i = 1..10.**
   - **UEFI boot i.** From SD Linux: `ssh root@192.168.4.5 'systemctl poweroff'`,
     wait for ping to stop, then `power_cycle(jetson-nano-2)` (from a running
     SLM-OS after a kexec boot: `power_cycle` directly). Immediately
     `serial_capture(jetson-nano-2, timeout=<= 540, until_pattern=<the line
     that ends the suite summary, e.g. "All test suites passed|total failure">)`.
     The capture starts as soon as `power_cycle` returns, so it holds
     everything from firmware onward. Save the full text to
     `~/slmos-ref/derivatives/parity-2/C1/uefi-NN.txt` (the tool result can
     exceed 500 KB and land in a file: extract it with jq, don't paste it).
     It must show `Boot source: UEFI-direct` and the banner build sha
     23786ed9.
   - **kexec boot i.** `power_cycle` + F11 -> SD Linux; then over ssh
     (`-o ServerAliveInterval=2 -o ServerAliveCountMax=2`, give up after
     ~60 s): `setsid nohup slmos-kexec /root/slmos-parity2-test.elf > /tmp/slmos-kexec.log 2>&1 < /dev/null &`.
     Plain `slmos-kexec` (helpers on, cpufreq pin on), same for all ten.
     Immediately `serial_capture` as above; save as
     `~/slmos-ref/derivatives/parity-2/C1/kexec-NN.txt`. It must show the
     kexec boot source and banner sha 23786ed9. The capture starts at the
     kexec, not at power-on: Linux's boot is not part of the measurement;
     say so in the summary.
   - If a boot halts or the capture times out without the summary, save
     what was captured, note it, power-cycle and go on to the next boot.
     Don't re-run a boot to replace a bad one; a halted boot is data.
   - Record the wall-clock time of each power-on (the #1124 uptime window
     depends on time since power-on: 36-72 min).
4. **Classify** each capture:
   `scripts/hw-suite/classify.sh scripts/hw-suite/known-failures-jetson-uefi-1109-1231.txt ~/slmos-ref/derivatives/parity-2/C1/uefi-*.txt`
   and `scripts/hw-suite/classify.sh scripts/hw-suite/known-failures-jetson-1109.txt ~/slmos-ref/derivatives/parity-2/C1/kexec-*.txt`;
   save the raw output and exit codes as `classify-uefi.txt`,
   `classify-kexec.txt`. Where classify exits 1, read its "not in known
   list" field and record which test(s) caused it.
5. **Restore** (skill Step 5): reach SD Linux (F11 from SLM-OS);
   `ssh root@192.168.4.5 'rm -f /root/slmos-parity2-test.elf && sync'`;
   `scripts/jetson-uefi-deploy.sh --restore 192.168.4.5`;
   `scripts/jetson-uefi-deploy.sh --check 192.168.4.5 <SLMOS.efi sha from before-check>`
   -> `after-check.txt`. Then leave the board **at SD Linux** (the
   orchestrator hands it straight to C2, which starts from SD Linux). Don't
   power it off.

## Tallies you keep for the whole component (TSV, one row per event)

- `esp-transactions.tsv`: time, command (deploy / restore / check),
  exit code, fsck-before result, fsck-after result, any exit 5 and whether
  its retry passed. Every `jetson-uefi-deploy.sh` invocation, `--check`
  included (read-only checks run fsck too). Save each invocation's full
  output as `esp-NN-<cmd>.txt`.
- `power-ups.tsv`: every power-on: time, what preceded it (SD Linux
  `systemctl poweroff` / running SLM-OS / board off), off time in seconds
  (the `power_cycle` delay, or the gap between `power_off` and `power_on`),
  and whether firmware output appeared. Rows after an SD Linux
  `systemctl poweroff` are #1329 evidence: if one gives a silent board,
  record it, wait, `power_off` 45 s + `power_on`, record that too.

## Where things go

- Raw serial captures: `~/slmos-ref/derivatives/parity-2/C1/` (`uefi-01.txt`
  ... `uefi-10.txt`, `kexec-01.txt` ... `kexec-10.txt`).
- Everything else: `docs/archive/structural/parity-2/C1/` in the worktree:
  `before-check.txt`, `after-check.txt`, `classify-*.txt`, the TSVs,
  `esp-*.txt`, and `tables.md`.

## What you hand back (`tables.md` and your final message)

One table per bar cell, filled with **counts and facts only**, no pass/fail
judgement:

- (a) per UEFI boot: reached summary (y/n), halts, failing tests, listed vs
  unlisted, named-intermittent tests seen (#1262 `test_wake_during_switch_out`,
  #1284 `test_preempt_flag_follows_migrated_task`, #1292
  `test_golden_first_step_logits`), classify exit code.
- (b) the same for kexec boots against the kexec list.
- (c) per UEFI boot: every `[slm-launch-path]` line (test, rc, path, banner).
- (d) one table: test / issue / UEFI failures (of 10) / kexec failures (of
  10), for #1124 `test_slm_uptime_us`, #1262, #1284, #1292, plus any other
  test that failed on one path and not consistently on both; include the
  power-on-to-test time for each #1124 occurrence.
- (e) every `coherency litmus scale N: R rows in X ms` line, per boot, both
  arms; per scale: median, min, max of X/R (ms per row) per path, the
  UEFI/kexec ratio of medians, and whether R differs between paths. State
  next to it that the totals mix same- and cross-cluster rows, so the ratio
  understates the cross-cluster gap #1204 describes. Don't comment on #1204
  yourself; the orchestrator does after the critic.
- An index of every raw capture: path, arm, boot number, power-on time,
  banner line, boot-source line, image sha seen.
- Before and after `--check` side by side.
- Anything you filed (issue numbers), and anything that went differently
  from this procedure, with the reason.

Filing: an unlisted failure that is not a named intermittent, a halt, or a
missing `path=program` is filed (`gh issue create`, labels `bug`,
`platform:jetson`, the subsystem label, a priority, `origin:hardware`,
milestone `Backlog`), citing the capture paths and "found in the
kexec-sunset Phase 2 parity run (#1252, C1)". Check `gh issue list --search`
first: if an open issue already owns it, comment there instead. Don't write
"fix/close/resolve #N" anywhere.
