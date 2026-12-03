# C2 builder brief: boot reliability, jetson-nano-2

Read `docs/archive/structural/parity-2/common-rules.md` first; it applies
in full.

## Scope

`boot_test`, cold power-on, `production.bin` installed as
`\EFI\SLMOS\SLMOS.efi` (the board's default "SLM-OS Direct" entry,
BootOrder `0009,...`), N = 20.

Bar cells (the critic grades them; you report counts):
- reach: how many of the 20 boots reached `slmos>`.
- #1329 evidence: every power-up that followed an SD Linux
  `systemctl poweroff`, with its off time and outcome.

## Starting state

C1 leaves jetson-nano-2 **at SD Linux** (192.168.4.5) with its original
`SLMOS.efi` restored, no `.prev`. The orchestrator tells you when the board
is yours.

## Procedure (skill "Boot reliability mode", jetson-nano-2)

1. `run_health_check`, `bindings_list` + `actuation_status(recovery_mode)`.
   `scripts/jetson-uefi-deploy.sh --check 192.168.4.5` -> `before-check.txt`
   (it must match C1's `after-check.txt`; if not, stop and report).
2. `BOOT=none scripts/jetson-uefi-deploy.sh 192.168.4.5 ~/slmos-ref/derivatives/parity-2/images/production.bin`
   (replacing deploy with backup, no reboot). The `esp:` sha must match
   `production.bin`.
3. **Run 1 by hand:** `ssh root@192.168.4.5 'systemctl poweroff'`, wait for
   ping to stop, `power_cycle(jetson-nano-2)`, `serial_capture` to
   `slmos>` (timeout 120, `until_pattern="slmos>|Unhandled Exception|L4TLauncher|login:"`),
   then `kernel status` (sha 23786ed9). Save as
   `~/slmos-ref/derivatives/parity-2/C2/run-01.txt`. Scan it for
   `[ERROR]`, `[FAIL]`, `panic`, `fault`, `exception`, `Synchronous`,
   `[WARN]`.
4. **Runs 2-20:** `boot_test(sbc_name="jetson-nano-2", expect_pattern="slmos>", runs=3, timeout=120, output_dir=<see below>)`
   six times and `runs=1` once (19 runs), without `image`/`dest`. If
   `output_dir` is refused (must be inside `mcp.allowed_write_paths`), run
   without it and save each call's full result text instead; say which.
   If a result starts with `Stopped:`, stop and report the series as
   incomplete. After the last call, `kernel status` once more.
   Record each call's per-run times and pass/fail.
5. Leave `production.bin` installed as `SLMOS.efi` (with its `.prev`
   backup) and the board **at the SLM-OS shell**: C3 runs on the same
   image next and does the final restore. Don't restore.

## Hand back (`docs/archive/structural/parity-2/C2/tables.md` and final message)

- Per run: run number, how booted (by hand / boot_test call k run j),
  power-on time, time to `slmos>` if reported, pass/fail, where its output is.
- The boot_test result text of every call, verbatim (in `boot-test-results.txt`).
- Run 1's error/warn scan.
- `power-ups.tsv`, `esp-transactions.tsv` with totals.
- `before-check.txt`; deviations from this brief with reasons; issues filed.
