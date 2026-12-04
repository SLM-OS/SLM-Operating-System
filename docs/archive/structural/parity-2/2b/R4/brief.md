# R4 builder brief: Jetson test suite re-run, UEFI-direct vs kexec (jetson-nano-2)

You are the R4 builder in the kexec-sunset Phase 2b run (#1252). R4 repeats
Phase 2's C1 on main `94f8d160`, which carries session E's fix for #1338
(PR #1345). This is a **measurement** job: no code changes, no fixes, no
edits to either known-failures list. Every defect you find is filed as a
GitHub issue with its captures, not fixed. You do **not** grade your own
results; a blind critic does that from your raw captures and tables. Don't
write a verdict.

Repository worktree (cwd for every command):
`/home/john/projects/CS-496-Capstone-SLM-Operating-System/.claude/worktrees/Session-F-Phase-2-re-verification-and-verdict`
(branch `structural/parity-2b`). Read the root `CLAUDE.md` (Jetson section,
lab rules) and `.claude/skills/deploy-and-test/SKILL.md` (Jetson UEFI-direct
steps, Step 2J.1 F11 path to SD Linux, the #1329 poweroff rule, Step 5
restore) before starting. Phase 2's C1 brief and tables
(`docs/archive/structural/parity-2/C1/brief.md`, `tables.md`) show the same
job done once; follow this brief where they differ. Don't commit or push;
the orchestrator does. Worktree isolation refuses compound shell commands
that `cd` or chain git: write helper scripts with the Write tool into
`/tmp/claude-1000/s/768577317251/scratchpad/p2b/r4/` and run them with
`bash <path>`; no `cd`. Shell PATH may be minimal: `jq`, `ssh`, `scp`,
`python3` are in /usr/bin.

## Lab rules (hard)

- Hardware only through the **labctl MCP tools** (never the labctl CLI),
  plus ssh/scp to the board's SD Linux (root@192.168.4.5). ESP writes and
  boot-variable changes only through `scripts/jetson-uefi-deploy.sh`. No
  `mount`, no `/dev/sd*`, no `nc`, no `picocom`, no ser2net changes. No
  BL31/TF-A flashing. Don't read files.lfs through labctl.
- **The orchestrator holds the claim on jetson-nano-2 for you** (session
  hold, agent session-F-parity-2b). Don't call `claim_sbc`, `release_sbc` or
  `force_release_sbc`, and don't touch any other board. If a labctl call
  says the board is claimed by someone else or the claim lapsed, stop and
  report.
- `boot_test` is not used. No foreground wait over 10 minutes (split long
  captures: a capture that returns before the summary can be followed by
  another `serial_capture`, appended to the same file). Never two
  `serial_capture` calls in one message. Kill only processes you started.
- Destructive labctl tools answer `confirmation_required` with a token:
  check the plan, repeat the identical call with the token (single use,
  120 s).
- `serial_send` always with `capture_until`. Suite capture patterns must
  **not** contain "panic" (test names include it). Use
  `until_pattern="total failure|All test suites passed"`.
- **#1329 rule (skill, merged in #1343):** after any OS-initiated poweroff
  (SD Linux `systemctl poweroff`), never `power_cycle`: wait for ping to
  stop, `power_off`, wait **at least 45 s** (measure it with `date`), then
  `power_on`. From a running SLM-OS (no OS poweroff), `power_cycle` is fine.
  If the F11 path is ever needed after an OS poweroff, fetch the call A and
  call B tokens first, then issue `power_on`, the "Boot Manager" capture and
  call A as consecutive calls in one message (Step 2J.1 with `power_on` in
  place of `power_cycle`).

## Images (main 94f8d160, `~/slmos-ref/derivatives/parity-2b/images/`)

| File | sha256 (full) | Use |
|---|---|---|
| `test.bin` | `e311b3b3df3ecb7d84519cdd41127aab6c34e6a3e1f6683ea1053ccf5ac75819` | UEFI arm, installed as `\EFI\SLMOS\SLMOS.efi` |
| `test.elf` | `f94716a34d6f5994ac2719fd8226be8566ed33d3d41e94f42fded625e40baca9` | kexec arm, `/root/slmos-parity2b-test.elf` on SD Linux |

One `make kernel-test PLATFORM=JETSON_ORIN_NANO` build with the
operator-library SASS. Banner short sha: `94f8d160`.

## Board, as handed to you

jetson-nano-2 is **running kexec SLM-OS** (`sshd.elf`, R2's kexec boot).
The ESP holds `SLMOS.efi` = `sshd.bin` (sha256 b7841fae71d39ec5…) with the
original image as `SLMOS.efi.prev` (e639471193f089e7…). SD Linux holds
`/root/slmos-parity2b-sshd.elf`. A plain power cycle boots UEFI-direct
SLM-OS (BootOrder `0009,...`); SD Linux only through F11 (Step 2J.1).
Primary IP in SD Linux and in SLM-OS: 192.168.4.5.

## Procedure

1. **Reach SD Linux** (`power_cycle` from SLM-OS + F11, Step 2J.1).
   `scripts/jetson-uefi-deploy.sh --check 192.168.4.5` -> `esp-01-check.txt`
   (expect `SLMOS.efi` b7841fae…, `.prev` e639…).
2. **Stage both images:**
   - `scripts/jetson-uefi-deploy.sh --restore 192.168.4.5` ->
     `esp-02-restore.txt` (back to e639…, `.prev` gone);
   - `BOOT=none scripts/jetson-uefi-deploy.sh 192.168.4.5 ~/slmos-ref/derivatives/parity-2b/images/test.bin`
     -> `esp-03-deploy.txt`; its `esp: EFI/SLMOS/SLMOS.efi sha256=` must be
     `e311b3b3df3ecb7d`, `.prev` e639…;
   - `scp` test.elf to `root@192.168.4.5:/root/slmos-parity2b-test.elf`,
     then `ssh root@192.168.4.5 'sync; sha256sum /root/slmos-parity2b-test.elf'`
     must match. Don't touch `/root/slmos.elf`.
3. **Ten pairs, interleaved: UEFI i, then kexec i, for i = 1..10.**
   - **UEFI boot i.** Start it as the next bullet says. Immediately
     `serial_capture(jetson-nano-2, timeout<=540, until_pattern="total failure|All test suites passed")`.
     The result usually exceeds the tool limit and lands in a file: extract
     `.result` with `jq -r` into `~/slmos-ref/derivatives/parity-2b/R4/uefi-NN.txt`;
     don't paste it. It must show `Boot source: UEFI-direct` and banner
     `94f8d160`.
   - **kexec boot i.** From the UEFI SLM-OS: `power_cycle` + F11 -> SD
     Linux; then over ssh (`-o ServerAliveInterval=2 -o ServerAliveCountMax=2`,
     run in the background, give up after ~60 s):
     `setsid nohup slmos-kexec /root/slmos-parity2b-test.elf > /tmp/slmos-kexec.log 2>&1 < /dev/null &`.
     Plain `slmos-kexec`, same for all ten. Immediately `serial_capture` as
     above; save as `~/slmos-ref/derivatives/parity-2b/R4/kexec-NN.txt`. It
     must show `Boot source: direct load` and banner `94f8d160`. The capture
     starts at Linux's tail, not at power-on: say so in the summary.
   - UEFI boots 2..10 follow a kexec boot (running SLM-OS, no OS
     poweroff): start them with a plain `power_cycle`, which boots
     UEFI-direct by default. Only UEFI boot 1 starts from an SD Linux
     poweroff (power_off / >= 45 s / power_on).
   - If a boot halts or the capture times out without the summary, save
     what was captured, note it, power-cycle and go on. Don't re-run a boot
     to replace a bad one; a halted boot is data. If a missed F11 window
     boots UEFI SLM-OS instead of SD Linux, that boot is not a suite boot:
     note it in `power-ups.tsv` and retry the F11.
   - Record the wall-clock UTC time of each power-on.
4. **Classify:**
   `scripts/hw-suite/classify.sh scripts/hw-suite/known-failures-jetson-uefi-1109-1231.txt ~/slmos-ref/derivatives/parity-2b/R4/uefi-*.txt`
   and
   `scripts/hw-suite/classify.sh scripts/hw-suite/known-failures-jetson-1109.txt ~/slmos-ref/derivatives/parity-2b/R4/kexec-*.txt`;
   save raw output and exit codes as `classify-uefi.txt`, `classify-kexec.txt`.
   Where classify exits 1, record the "not in known list" test(s). Also
   cross-check each capture's per-suite `Failed:` counts against the
   summary total, so no failure hides in interleaved output.
5. **Restore** (skill Step 5): reach SD Linux (F11 from SLM-OS);
   `ssh root@192.168.4.5 'rm -f /root/slmos-parity2b-test.elf /root/slmos-parity2b-sshd.elf && sync'`;
   `scripts/jetson-uefi-deploy.sh --restore 192.168.4.5` -> `esp-NN-restore.txt`;
   `scripts/jetson-uefi-deploy.sh --check 192.168.4.5` -> `after-check.txt`
   (expect `SLMOS.efi` e639471193f089e7, no `.prev`). Leave the board **at
   SD Linux, powered on**; the orchestrator does the final checks.

## Named intermittents (Phase 2b)

#1262 `test_wake_during_switch_out` and #1284
`test_preempt_flag_follows_migrated_task` (on neither list). #1292
(`test_golden_first_step_logits`) was closed by session E and is **not** a
named intermittent in 2b: if it fails, it is an unlisted failure, report it
as such. #1124 `test_slm_uptime_us` is on the lists; keep its
power-on-to-test time per occurrence as Phase 2 did.

## Tallies (TSV, one row per event)

- `esp-transactions.tsv`: time, command, exit code, fsck before, fsck after,
  any exit 5 and whether its retry passed. Every `jetson-uefi-deploy.sh`
  call, `--check` included. Save each output as `esp-NN-<cmd>.txt`.
- `power-ups.tsv`: every power-on: UTC time, what preceded it (SD Linux
  `systemctl poweroff` / running SLM-OS / board off), the method
  (`power_off`+`power_on` with the measured off seconds, or `power_cycle`
  15 s), and whether firmware output appeared. A silent board after any
  power-on: record it, `power_off`, >= 45 s, `power_on`, record that too
  (#1329 evidence).

## Where things go

- Raw serial captures: `~/slmos-ref/derivatives/parity-2b/R4/`
  (`uefi-01.txt` ... `uefi-10.txt`, `kexec-01.txt` ... `kexec-10.txt`).
- Everything else: `docs/archive/structural/parity-2/2b/R4/`:
  `esp-*.txt`, `after-check.txt`, `classify-*.txt`, the TSVs, `tables.md`.

## What you hand back (`tables.md` and your final message)

One table per bar cell, **counts and facts only**, no pass/fail judgement:

- (a) per UEFI boot: reached summary (y/n), halts, failing tests, listed vs
  unlisted, named-intermittent tests seen, classify exit code.
- (b) the same for kexec boots against the kexec list.
- (c) per UEFI boot: every `[slm-launch-path]` line (test, rc, path, banner).
- (d) one table: test / issue / UEFI failures (of 10) / kexec failures (of
  10), for #1124, #1262, #1284, `test_golden_first_step_logits` (ex-#1292),
  every intermittent on either list, and any other test that failed on one
  path and not consistently on both; the #1124 power-on-to-test times.
- (e) every `coherency litmus scale N: R rows in X ms` line per boot, both
  arms; per scale: median / min / max of X/R (ms per row) per path, the
  UEFI/kexec ratio of medians, and whether R differs. State that the totals
  mix same- and cross-cluster rows, so the ratio understates #1204's gap,
  and that the C1-D2 clock caveat applies (the kexec arm's CPU clock is
  pinned by `slmos-kexec`'s cpufreq step; the UEFI arm's is set by
  `tegra234_cpufreq_sync_to_boot_cpu`). If any boot prints a per-row litmus
  diagnostic, include it. Don't comment on #1204.
- An index of every raw capture: path, arm, boot number, power-on time,
  banner line, boot-source line.
- Before (`esp-01-check.txt`) and after `--check` side by side.
- Anything you filed, and anything that went differently from this brief,
  with the reason.

Filing: an unlisted failure that is not a named intermittent, a halt, or a
missing `path=program` is filed (`gh issue create`, labels `bug`,
`platform:jetson`, the subsystem label, a priority, `origin:hardware`,
milestone `Backlog`), citing capture paths and "found in the kexec-sunset
Phase 2b run (#1252, R4)". `gh issue list --search` first: if an open issue
owns it, comment there instead. Never write "fix/close/resolve #N".
