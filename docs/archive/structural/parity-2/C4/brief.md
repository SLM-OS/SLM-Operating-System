# C4 builder brief: camera, jetson-nano-1, UEFI-direct

Read `docs/archive/structural/parity-2/common-rules.md` first; it applies
in full. jetson-nano-1 is the only board with the IMX219 camera, and C4 is
the run's only use of it.

## Scope

3 UEFI-direct boots of `production.bin` on jetson-nano-1, each running, in
order: IMX219 CHIP_ID, a capture, `csidiag`, the Lua capture, the MNIST
camera demo. Bar cells (the critic grades; you report): each step on each
boot passes against the expected line written before the run; nano-1 is
restored exactly (`--check` before and after identical except BootCurrent;
the #1311 hook disarmed).

## Board

jetson-nano-1, SD Linux at 192.168.4.100 (root), console port
`jetson-nano-1`. Starting state: **off**, recovery_mode released. Its cold
boot falls through to SD Linux (BootOrder does **not** start SLM-OS). Never
change its BootOrder. UEFI-direct boots go through the session image and the
#1311 counted BootNext hook (`scripts/jetson-uefi-loop.sh`), so each SLM-OS
boot follows a warm reset from SD Linux, not a cold power-on: say so.

## Phase A (now, no lab): the checklist

Write `docs/archive/structural/parity-2/C4/checklist.md` before any lab
work: one row per step, the exact command(s), the **expected line** that
counts as a pass (regex or literal, with its source), and the timeout.
Sources: `docs/deploy/jetson-uefi-direct.md` (camera rows of "What works"
and the camera section around lines 566-652), CLAUDE.md's IMX219 paragraph,
`kernel/src/help.c` and the camera shell code (read-only), the #1235 and
#1299 evidence. The "capture" step is the plain shell capture (not Lua);
the Lua capture is a separate step; name the Lua script or one-liner you
will run. Then stop and report that the checklist is ready; the
orchestrator commits it before your lab time. Don't change it after that;
add dated notes under a row if needed.

## Phase B (when the orchestrator hands you the board)

1. `run_health_check`, `bindings_list` + `actuation_status(recovery_mode)`
   for jetson-nano-1. `power_on` (it is off), wait for ssh (<= 200 s).
   `findmnt -n -o SOURCE /` must be `/dev/mmcblk0p1`.
   `scripts/jetson-uefi-deploy.sh --check 192.168.4.100` ->
   `before-check.txt`; `scripts/jetson-uefi-loop.sh 192.168.4.100 status`
   -> `before-loop-status.txt`. Stop on any skill Step 1b.7 condition or a
   hook already installed.
2. **Boot 1:** `scripts/jetson-uefi-deploy.sh --session 192.168.4.100 ~/slmos-ref/derivatives/parity-2/images/production.bin`
   (boots the session image once). Capture to `slmos>`, `kernel status`,
   then the five steps. Save the whole serial output as
   `~/slmos-ref/derivatives/parity-2/C4/boot-01.txt`.
3. `power_cycle(jetson-nano-1)`, wait for ssh, then
   `ENTRY_LABEL="SLM-OS Session" scripts/jetson-uefi-loop.sh 192.168.4.100 arm 2`.
4. **Boots 2-3:** `power_cycle`, `serial_capture` to `slmos>` (timeout
   240: SD Linux, the hook's 15 s cancel window, reboot, SLM-OS),
   `kernel status`, the five steps; `boot-02.txt`, `boot-03.txt`.
5. **Restore:** `power_cycle`, wait for ssh (the hook count is now 0, so
   Linux stays up); `scripts/jetson-uefi-loop.sh 192.168.4.100 disarm`;
   `scripts/jetson-uefi-deploy.sh --session-clear 192.168.4.100`;
   `--check 192.168.4.100 <SLMOS.efi sha from before-check>` ->
   `after-check.txt`; `jetson-uefi-loop.sh 192.168.4.100 status` ->
   `after-loop-status.txt`. Then `ssh root@192.168.4.100 'systemctl poweroff'`,
   wait for ping to stop, `power_off(jetson-nano-1)`.

## Hand back (`docs/archive/structural/parity-2/C4/tables.md` and final message)

- Per boot and step: command, observed line (verbatim), capture path and
  line number, image sha seen in `kernel status`.
- Before/after `--check` and loop `status` side by side.
- `power-ups.tsv`, `esp-transactions.tsv` with totals; deviations with
  reasons; issues filed.
