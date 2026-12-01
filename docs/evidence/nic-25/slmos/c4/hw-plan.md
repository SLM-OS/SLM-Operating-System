# C4 hardware plan: RJ45 robustness and boot paths on jetson-nano-2 (#25)

## Status (2026-11-30, board session 1, image 171449ea)

| Step | Status | Evidence |
|------|--------|----------|
| 0 live state | ✅ | `boot-config.md` (as found) |
| 1 way back A and B | ✅ A before and after the change, B before | `boot-config.md` |
| 2 persistent default | ✅ 0009 first, 0001 second | `boot-config.md` |
| 3 cold boots ×10 + `boot_test` ×10 | ✅ 10/10 and 10/10; first ping median 47.25 s (Linux 61.05 s) | `raw/cold_boots.jsonl`, `bundle.json`, `boot_checks.txt` |
| 4 cable-absent boot | ☐ operator step, lead runs it | QEMU: `test_cable_absent_boot_does_not_block` |
| 5 warm reboots ×10 | ✅ 10/10; reboot to ping median 41.51 s | `raw/warm_reboots.jsonl` |
| 6 link flap | ☐ operator step, lead runs it | capture recipe below |
| 7 kexec ×3 | ✅ 3/3 refused rc=-21, no EL3 exception, usb0 up | `raw/kexec_refusal.txt` |

Flap capture (step 6): every carrier change prints exactly one console
line `[  123.456789] eth0: link down` / `... link up` (boot clock, from
`net_poll` in task context, printed after the lwIP lock is released); a
between-polls bounce prints a down and an up line. After the flaps,
`net linklog 64 eth0` over the TCP shell (port 2323, either address)
prints the same lines oldest first (" (replayed)" suffix on a bounce
seen only as an IRQ event); feed that text to `tools/flap_analyze.py` as
the carrier log. `net status` shows the per-interface counters. Nothing
in SLM-OS tears TCP connections down on carrier loss (lwIP retransmits;
TCP_MAXRTX 12), so a telnet session across a ~10 s pull is expected to
survive; checked so far only across an `rtl reset` (no carrier change,
session alive after 22 s, `telnet_across_rtl_reset.txt`).

Original plan below.

---

Draft for the C4 board session. Preconditions: C1 (C8 cold
bring-up, `tegra_pcie_c8_is_powered()`) and C2 (RTL8168 driver calling
`net_driver_link_event()`) are merged into the branch under test, and
`make test` plus `make check-c8-guard` pass on it.

Board rules for the whole session (CLAUDE.md, common brief): labctl MCP
tools only; `flock .../scratchpad/nic25-board.lock` around the session;
`capture_until="slmos>"` on every `serial_send`; ESP writes with
`fsck.vfat -n` plus a fresh-mount sha256 and never a power cycle with the
ESP mounted; no firmware flashing; SD Linux must stay bootable.

## 0. Live state first (every session)

1. `run_health_check`, `list_claims`, `bindings_list`, and
   `actuation_status(jetson-nano-2, recovery_mode)`: must be released.
2. From SD Linux (`ssh root@192.168.4.5`): `efibootmgr -v` (BootOrder,
   BootCurrent, entries 0001/0009/000E), sha256 of
   `\EFI\SLMOS\SLMOS.efi` on the NVMe ESP. Compare with the as-found
   block in `PROGRESS.md`; record any difference before changing anything.
3. Image under test: `build/kernel/slmos.bin` built from the branch head
   (`make kernel PLATFORM=JETSON_ORIN_NANO`); record its sha256 and the
   branch commit in every log header line.

Log directory: `docs/evidence/nic-25/slmos/c4/raw/`. One file per test
below. Lines are plain `KEY VALUE` or the existing reference formats; no
banners, prompts or commentary in evidence files.

## 1. Way back to SD Linux (verify BEFORE any boot-order change)

Two independent paths must work before step 2:

- **A. Boot manager over serial.** `power_cycle`; send `F11` at the
  firmware prompt (`serial_send keys=["F11"]`, repeated each 1 s for the
  first 10 s); pick "UEFI SD Device" (entry 0001). Pass: SD Linux answers
  SSH on 192.168.4.5 within 120 s and `efibootmgr` shows BootCurrent 0001.
- **B. UEFI Shell.** Same menu, "UEFI Shell", then `FS3:\EFI\L4T\l4t.efi`
  (one short command per line). Pass: Linux boots (NVMe rootfs); from it
  `mount /dev/mmcblk0p1` works, which is enough to repair the SD install
  or BootOrder.

Log `raw/wayback.txt`: `path A|B`, `result pass|fail`, `seconds`,
`bootcurrent`. If A fails, stop and report: no boot-order change without a
verified way back.

## 2. Persistent-default proposal (needs the lead's go-ahead)

UEFI-direct `boot_test` needs SLM-OS to start on every power cycle; the
current one-shot BootNext returns to SD Linux after each cycle.

Proposal: from SD Linux, `efibootmgr -o 0009,0001,0008,0007,...` (the
as-found order with "SLM-OS Direct" 0009 moved to the front; 0001 kept
second so a missing or broken `SLMOS.efi` falls through to SD Linux, as
UEFI moves on when an image fails to load). Nothing is written to
`\EFI\BOOT\BOOTAA64.efi`. Record the before/after `efibootmgr -v` output
in `raw/bootorder.txt`.

Ways back while it is in force:
- path A above (F11, "UEFI SD Device"): one-shot, BootOrder unchanged;
- from SD Linux reached that way, `efibootmgr -o <as-found order>`
  restores the original default;
- path B if SD Linux itself is broken.

Re-verify path A once right after the change (log in `raw/wayback.txt`).
At the end of the session the lead decides whether the default stays;
if not, restore the as-found order and log it.

## 3. UEFI-direct boot reliability (count 10)

`boot_test(jetson-nano-2, count=10)` with the persistent default, pattern
`slmos>`, cable connected to the lab switch. The pattern must not match
panic text (lab gotcha: a pattern matching PANIC words truncates dumps).
After each boot, through `serial_send`: `net status`, `rtldiag`. From the
lab host: `docs/evidence/nic-25/tools/wait_first_ping.sh <dhcp-ip>` started
right after the power cycle returns (same axis as the Linux
`cold_boots.jsonl`).

Log `raw/cold_boots.jsonl`, one object per boot, same keys as the Linux
reference (`boot`, `poweron_to_ping_s`, `kernel.{pcie_c8_link_up_s,
eth_link_up_s, dhcp_bound_s, speed}`), times taken from SLM-OS boot log
timestamps. Pass: 10/10 boots reach `slmos>`, `rj45:` line is the OK one,
link up at 1000 Mb/s, DHCP bound, first ping answered. Report the pass
ratio and any failure pattern (last console line, `rj45:` code).

## 4. Cable-absent boot (count 3)

Operator unplugs the RJ45 at the board before the first cycle, on the
lead's cue. Three power cycles.

Per boot, log in `raw/cable_absent.txt`: time to `slmos>` (serial
timestamp), `net status` output (`Link: disconnected`, DHCP pending, the
`Link changes:` line), and the time `uptime` takes to answer (shell not
stalled). Pass: `slmos>` within the same budget as step 3 (no wait for
carrier or DHCP), shell responsive, no DHCP fallback line while carrier
is down.

Then, without rebooting, the operator plugs the cable in on cue; log the
cue time (lead's clock) and poll `net status` every 1 s until DHCP is
bound. Pass: `up=1`, DHCP bound, ping answered; log cue-to-link and
cue-to-lease seconds.

## 5. Warm reboot loop (count 10)

`reboot` from the SLM-OS shell (PSCI SYSTEM_RESET, no power removal),
ten times in a row, cable connected. The firmware keeps C8 and the NIC
powered through UEFI and tears C8 down again in ExitBootServices, so
this checks that SLM-OS brings C8 up from that state every time and
that the RTL8168 resets cleanly without a power cut.

Per boot, log in `raw/warm_reboots.jsonl`: `boot`, `reboot_to_prompt_s`,
`reboot_to_ping_s`, `rj45_rc`, `link_speed`, `dhcp_bound`. Pass: 10/10,
same checks as step 3.

## 6. Link flap (operator pulls on the lead's cue)

Cable connected, DHCP bound, one telnet session open from the lab host
and a continuous `ping -i 0.2 <ip>` running on the lab host, logged with
timestamps (`ping -D`).

Sequence, each item on the lead's cue, cue time logged by the lead:
1. pull, wait 10 s, replug (long flap);
2. pull, replug within about 1 s (short flap);
3. five pull/replug cycles about 3 s apart;
4. pull, wait 60 s (longer than the 10 s DHCP timeout), replug.

After each item, through `serial_send`: `net status` (the `Link changes:`
line: `up`, `down`, `replayed`, `driver_events`, `dhcp_restarts`,
`last_ms`). Log `raw/link_flap.txt`: per item the cue time, the counter
deltas, first ping loss and first ping reply after replug (from the
`ping -D` log), and whether the telnet session survived. Pass: every pull
counted as one down and every replug as one up (or a replayed pair for
the sub-poll case), DHCP lease kept or re-confirmed (same address, no
fallback to 10.0.2.15), ping recovers within the Linux reference's
recovery time for the same item, telnet session survives items 1-3.

The same sequence is run on SD Linux in the remaining Linux bench run
(`ip monitor link`, `journalctl -f` for DHCP), so both bundles have the
same raw format.

## 7. kexec-path regression check (count 3)

Path A to SD Linux, then the standard kexec helper
(`/usr/local/bin/slmos-kexec`, after `scp` of `build/kernel/slmos.elf` to
`/root/slmos-25c4.elf` and `ssh sync`), three times.

Per boot, log in `raw/kexec.txt`: the `rj45:` boot line, `rtldiag` and
`pcietrain` output and their return codes as printed, `net status`, and
whether USB CDC-ECM networking still works (ping over 192.168.4.5's
adapter address). Pass: 3/3 reach `slmos>`; boot line is the -21 refusal;
`rtldiag` and `pcietrain` each print one refusal line and return -21;
no "Unhandled Exception in EL3"; USB networking unaffected.

## 8. End of session

Restore or keep the boot order per the lead; power state as found;
report every board change with hashes/listings for `PROGRESS.md`.
