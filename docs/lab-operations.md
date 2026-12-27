# Lab Operations Guide

How agents and operators use the SLM-OS lab boards: the rules, the board
policy, the labctl tools for power, serial and SD cards, what each board is,
and lab troubleshooting. All hardware access goes through **labctl**
(Embedded Lab Control,
[github.com/johnjezl/Embedded-Lab-Control](https://github.com/johnjezl/Embedded-Lab-Control)),
through its **MCP tools**. The step-by-step deploy procedures are the
`/deploy-and-test` skill (`.claude/skills/deploy-and-test/SKILL.md`) and the
deploy guides it follows:

| Board | Deploy guide |
|---|---|
| Raspberry Pi 5 with an SDWire | [`deploy/pi5-sdwire.md`](deploy/pi5-sdwire.md) |
| Raspberry Pi 5, card built by hand, dual boot | [`deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md), [`pi5-dual-boot-setup.md`](pi5-dual-boot-setup.md) |
| Jetson Orin Nano (UEFI-direct) | [`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md) |
| x86-64 `test-pc` | [`deploy/x86-64-sdwire.md`](deploy/x86-64-sdwire.md) |

Where a guide and the skill disagree, the skill is what agents run, and the
guide is the one to fix.

---

## labctl holds the lab configuration

This document does not record lab wiring or addresses. labctl owns, per
board: network addresses, serial ports and their adapters, power plugs and
outlets, SDWire assignments, relay actuators and bindings. Read them live:

| What | MCP resource or tool |
|---|---|
| Boards, IPs, SSH user, console port, power plug, SDWire | resource `lab://sbcs`, one board `lab://sbcs/<sbc>` (also `lab://status`); no tool yet (Embedded-Lab-Control#103) |
| Console ports and the adapter behind each | resources `lab://ports`, `lab://serial-devices`; tool `serial_discover` |
| SDWire devices and assignments | resource `lab://sdwire-devices`; tool `sdwire_discover` |
| Relay bindings (Jetson recovery strap) | `bindings_list`, `actuation_status` |
| Claims | `list_claims` (resource `lab://claims`) |
| Custody: who used a board since this task's last claim | the `custody` block in `claim_sbc`'s result; `get_custody` |
| Wall power of a board | `power_read` (now); `power_watch` and `power_samples` (over a window) |

Placeholders such as `<ip>` below stand for the board's `primary_ip` in
`lab://sbcs`, and SSH logs in as its `ssh_user` (root on the Jetsons). The
resources need MCP resource access (in Claude Code, `ReadMcpResourceTool`,
loaded through ToolSearch); no labctl tool returns an address, so an agent
without resource access asks whoever started it. Use only that address: on the
lab host a Jetson's hostname (`slmos-1.local`) resolves by mDNS to
`192.168.55.1`, the board's USB-C device-mode link (L4T's USB gadget
default, not a lab address), where SSH fails host-key
verification. If a document disagrees with labctl, labctl is right and the
document should be fixed. Board IPs are not to be hard-coded in scripts or docs (#1025).

---

## Rules

### labctl only, MCP only

- Use the labctl **MCP tools**, never the labctl CLI. `make x86-hw-validate`
  still drives the CLI, so it is owner-only until #1405 moves it to MCP.
  Agents don't run `make kexec-deploy` either: it belongs to the lab-only
  x86-64 kexec harness, kept until #185 is answered (ADR 0018, #1405).
- Never `mount` a card or touch `/dev/sd*`; never run `picocom` or `nc` on a
  console port; never stop or restart `ser2net`.
- The one non-labctl step is the Jetson deploy over SSH to the board's SD
  Linux, and only through `scripts/jetson-uefi-deploy.sh` for ESP and
  boot-variable writes ([`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md)).
- If labctl misbehaves, record it. If it blocks the task, stop and report the
  missing capability rather than working around it.
- After the lab host's labctl is updated, reconnect the labctl MCP server
  (`/mcp`, then reconnect labctl) or start a new session before hardware work:
  a long-lived session keeps its old server process, and with it the old
  labctl (Embedded-Lab-Control#137). Never kill labctl processes on the lab
  host; that is the operator's job.

Common operations:

| Operation | MCP tool |
|---|---|
| Health (power, ping, serial) | `run_health_check(<sbc>)` |
| Power | `power_on`, `power_off`, `power_cycle` (off for the board's stored minimum delay, then on) |
| Console | `serial_capture(<sbc>, timeout, until_pattern, tail)`; `serial_send(<sbc>, data=... or keys=[...], capture_until, capture_timeout)` |
| SD card (SDWire boards) | `sdwire_info`, `sdwire_ls`, `sdwire_cat`, `sdwire_hash` (a card file's sha256 computed on the lab host; board off), `sdwire_update` (copies, renames, deletes, optional reboot), `sdwire_to_host`, `sdwire_to_dut` |
| Claims and custody | `list_claims`, `claim_sbc`, `get_custody`, `renew_sbc_claim`, `release_sbc` (with a release statement) |
| Power readings | `power_read(<sbc>)` (watts, volts, amps at the plug outlet; labctl's `server_time`); `power_watch(<sbc>, minutes)` (sample about 3 times a second); `power_samples(<sbc>, since, until)` (energy, mean, coverage over a window) |
| Change declarations | `record_change(<sbc>, category, description, revert_hint)` (needs the active claim) |
| Boot reliability | `boot_test(<sbc>, expect_pattern, runs, timeout)` |
| Jetson recovery strap | `enter_recovery`, `exit_recovery`, `actuation_status` |

Destructive tools (among them `sdwire_update`, `sdwire_to_host`,
`power_cycle`, `power_off`, `serial_send`, `boot_test`, `flash_image`,
`enter_recovery`, `exit_recovery` and the actuator tools; `power_on` is not
one) return `status: confirmation_required` with a `confirm_token` on the
first call; repeating the call with identical
arguments plus the token runs it. A token is single-use and lasts 120 s.

On SLM-OS, `serial_send` always sets `capture_until` and `serial_capture`
sets `until_pattern` (a literal `slmos>`, not `&gt;`), or the call blocks for its whole timeout.
Until labctl's fixes for Embedded-Lab-Control#137 land, a `serial_send` with
`capture_until` names the wrong pattern in its result header (`pattern 'None'
matched`) and can stop mid-line at the match: trust that the capture matched,
not the pattern name, and when the rest of the matched line is needed, follow
with a short `serial_capture` or match on a string that ends that line.
Garbled first characters in an echoed command are a known cosmetic labctl
issue; the command arrives intact.

### One call at a time

A session's stdio labctl MCP server serializes every call, across boards. A
long call on one board stalls every other labctl call in the session: during a
10- and a 20-boot `boot_test` on pi-5-1, jetson-nano-2 serial calls stalled 26
to 30 minutes, and a Jetson boot capture started after the boot it was meant to
catch (coherency run 2, #1193). So:

- `boot_test` at most 3 runs per call; repeat it and sum the results. Until
  labctl's fixes for Embedded-Lab-Control#137 land, use `runs=1` per call and
  loop in the agent's own steps, or expect a multi-run call to outlive the MCP
  client's call limit and finish as a background task, and wait for it. Never
  start a second `boot_test` on a board while one is running. `boot_test`
  writes a run's output file only when the run printed something, so a run
  with no file printed nothing on the console: take the run count from the
  tool's result, not from the files;
- start a Jetson boot capture only when no other long labctl call is in
  flight;
- never put two `serial_capture` calls in one message: they run together and
  split the console stream.

### Claims, custody and release

labctl's device custody (Embedded-Lab-Control#84, phase 1 #85) is live on the
lab's server since 2026-12-08. It tells an agent what labctl recorded about a
board since that agent's task last held it, and carries each holder's
statement about the state it left.

1. `list_claims` first. If another agent holds the board, report who and
   stop; `request_sbc_release` may be used, nothing is forced.
2. `claim_sbc(<sbc>, reason=..., agent_name=..., custody_id="<task id>",
   context={branch, issue})` (`issue` only when there is one). `agent_name` is
   unique to the session, `claude-code-<task>`, never the bare `claude-code`,
   so that two sessions' claims can be told apart. For a task of
   unknown length, or any Jetson run, use `hold="session"`; on a Pi 5 the
   skill uses `duration_minutes=30` for a single run and 2 per boot + 10 for
   a boot series. A fixed claim lapses after its duration with no call on the board (time spent over SSH
   counts as no call). `custody_id` names the task (a branch or issue), so a
   resumed session of the same task keeps its identity while other tasks'
   claims show as activity; without it labctl uses the session.
3. Read the claim result's `custody` block (`get_custody(<sbc>)` has the full
   lists):
   - `activity_since_your_release: false`: nothing on record since this
     task's last claim ended. Proceed.
   - `activity_since_your_release: true`: another holder (`holders_since`,
     each with its `summary`, `functional_state` and `functional`), actions
     outside any claim (`actions_since`), a labctl configuration change, or
     `history_complete: false` (every first claim of a task). Verify the board
     before relying on anything remembered: take the live record (Jetson:
     `scripts/jetson-uefi-deploy.sh --check <ip>`, `kernel status`; Pi 5:
     `sdwire_info`, `sdwire_ls`, `sdwire_hash` of the kernel) and compare it
     with `last_fingerprint`. Report what changed.
   - `warning`: the last holder said `functional: no` or ended without a
     statement. Verify as above, and tell the user before deploying onto a
     board left broken.

   Custody records only what went through labctl: changes over SSH to a
   board's OS, direct console sessions and bench work are not in it.
4. Note the board's starting power state (and on a Jetson, which OS is
   running) before changing anything.
5. During the run, declare every change: ESP files, boot entries,
   BootOrder, BootNext, card files (`kernel_2712.img` swaps, `.prev`
   backups), packages on a board's Linux, partitioning, each with how to
   revert it: call `record_change(<sbc>, category, description,
   revert_hint)` at each change (Embedded-Lab-Control#86; categories
   `software`, `boot`, `storage`, `firmware`, `config`, `hardware`, `other`;
   at most 100 per claim), so later holders see it in their custody block.
   Declare a revert the same way: a declaration can't be edited, so without
   it the change still looks in place. Keep the list in the run as well and put it in the release summary.
6. Release on every path, failures included, with a statement:
   `release_sbc(<sbc>, summary=..., functional_state=..., functional=...,
   fingerprint={...})`. `summary` is what the run did and the change list;
   `functional_state` is what a plain power-on does now and whether the board
   is on; `functional` is `yes` (seen booting, or its boot files checked
   against a state seen booting), `no` (left broken; also tell the user) or
   `unknown`. `fingerprint` is facts the next holder can check, at most 32
   string keys and 2048 bytes (that is labctl's only limit; writing 16 hex
   digits of a sha256 is the deploy skill's convention): on a Jetson what `--check` prints
   (`SLMOS.efi` sha256, other `\EFI\SLMOS` files, BootOrder, BootNext, the
   SLM-OS entries, what is running); on a Pi 5 the `sdwire_hash` of each
   kernel image and `config.txt`, `autoboot.txt` state, leftover `.prev`
   files and the partition layout. An invalid statement is refused
   (`invalid_release_statement`) and nothing is released.
7. End in the power state the task specifies, or as found when the task
   doesn't say, and state it.

### Measuring power

Power readings (Embedded-Lab-Control#94) are live. `power_read(<sbc>)`
returns the watts, volts and amps of the board's plug outlet on the metering
strip, with `measured_at` and labctl's `server_time`. It is wall power,
including the power supply's loss, and `outlet_shared_with` lists any other
board on the same outlet, whose draw is in the reading.

labctl's monitor reads every metered outlet about every 5 s and stores the
readings. To measure a run:

1. `power_watch(<sbc>, minutes)` before the workload: the outlet is then read
   about 3 times a second until the watch ends (`minutes=0` stops it).
   Watched outlets on one strip share its query budget.
2. Bracket the workload with a `power_read` (or any labctl call) just before
   and just after, and use their `server_time` values as the window: labctl's
   clock (ISO-8601; without an offset, UTC), not the agent's.
3. `power_samples(<sbc>, since, until)` returns `energy_joules` and
   `mean_watts` over the covered time, `min_watts`, `max_watts`,
   `sample_count`, `coverage` (0-1: the share of the window whose readings are
   no more than 3 baseline intervals apart) and `gaps` (longest first).
   Asked right after the window ends, `readings_pending` and a note say how
   long to wait for the last reading. `include_samples=true` adds the
   readings. The error `no_poller` (or a `warning`) means no power poller is
   running.

`power_read` and `power_watch` skip labctl's hardware lock, so they answer
while another labctl call (a long `serial_capture`, `serial_send` or
`boot_test`) is in flight: on jetson-nano-1 on 2026-12-08, six `power_read`
calls issued in one message with five 3 s captures returned about 1 s apart
(13.35 to 13.42 W idle at `slmos>`; 62.8 J over 4.70 s, 7.96 W idle at SD
Linux, from a trapezoid sum of those reads, before `power_samples` existed).
Before any measurement on a Jetson's SD Linux, speed or power, run `nvpmodel -q`
and record the mode with the result: the board keeps its mode across power cycles,
so it may still be in the one an earlier session set.
Report mean, min and max watts, `energy_joules`, the window, the sample count,
the longest gap and the coverage together, and what the board was doing.

### Board policy

- Agents may modify a board as the task needs: deploy kernels, change card or
  ESP files, change boot settings, power it on and off.
- Leave every board functional: it boots to a working OS or SLM-OS from a
  plain power-on, its deploy path still works, and nothing is left half-done.
- State the board's **power-on behaviour** at the end (for example: "a plain
  power cycle boots SLM-OS `<sha>` from `SLMOS.efi`", or "boots SD Linux").
- **Report every change** made to a board: files added, renamed or deleted,
  boot variables, power state, binding state.

Hard limits:

- **No BL31 / TF-A flashing** on any board (#976). The patched Jetson BL31 is
  owner work until a build, flash and valid-verification guide exists.
- **Don't read `files.lfs` through labctl.** `0:/slmstore/files.lfs` (the
  `/mnt/files` store on a Pi 5 card, 32 MB, or 8 MB from an older build)
  dropped the session's labctl MCP connection when read with
  `sdwire_cat` on 2026-11-15, and the session's claims lapsed. Read only small
  card files; record a large file's size from `sdwire_ls`.

### Credentials

Agents log in to board Linux installs (Jetson SD Linux as `root`, Pi OS as the
SSH user labctl lists) with **SSH keys from the lab host**. Passwords are held
by the owner and are not in the repo. Never print, log or commit a password,
key or token value; a run that needs a temporary password (for example the
SLM-OS `adduser` in the networking smoke test) generates a random one for that
run only.

### Verify live board state first

Board state drifts from what this document records. Before debugging an
unresponsive board, and before any hardware verification run:

1. `run_health_check(<sbc>)`: power, ping, serial.
2. `bindings_list(<sbc>)`, then `actuation_status` for each binding. A
   Jetson `recovery_mode` binding with `desired_state: asserted` holds the board
   in USB Force Recovery on every power-up: silent console, no network.
3. Serial port ownership: a capture that fails at once with `Port already in
   use` means another console session holds the port.
4. On an SDWire board, `sdwire_info` (the card layout) before any
   `sdwire_update`. Read or write a Pi 5 card only with the board powered
   off: claim the board, then `power_off` before a read; `sdwire_update`
   powers it off itself.
5. On a Jetson at SD Linux: `hostname`, `lsblk`, and
   `scripts/jetson-uefi-deploy.sh --check <ip>`.

Record any difference found here (addresses go in labctl only).

### labctl features not on the lab's server yet

- **A board-info tool** (#103): addresses and console names through a tool
  rather than the `lab://sbcs` resource.
- **Serial expect-and-send** (#83): wait for a console pattern and send keys
  within a set time, server side. It would remove the timing problem of the
  Jetson F11 boot menu, which until then uses the token sequence in the skill.

---

## Lab hardware

The current board list is labctl's (`lab://sbcs`). The SLM-OS boards are
`pi-5-1`, `pi-5-2`, `jetson-nano-1`, `jetson-nano-2` and `test-pc`. Boards
used by long-running campaigns (for example a scheduler gauntlet) show up as
claimed; a claimed board is not touched.

### Raspberry Pi 5 boards

| Component | Details |
|-----------|---------|
| Board | Raspberry Pi 5 (BCM2712), 4 GB RAM |
| Power supply | Official 27 W supplies on both boards, swapped by the owner about 2026-12-23 (reported done on 2026-12-24 at 04:38 UTC); before that both ran on generic 5 V / 3 A (15 W) chargers, on which SLM prompts need `--threads 2` ([why](pi5-baremetal-status.md#threads-and-power-supply)). The supply can't be read from the board |
| Cooling | `pi-5-2`: active cooler, fitted by the owner on 2026-12-24 (first boots with it on 2026-12-25 UTC); before that none (no heatsink, no fan). `pi-5-1`: no active cooler (owner, 2026-12-25) |
| Fan | SLM-OS has no Pi 5 fan control ([#1859](https://github.com/SLM-OS/SLM-Operating-System/issues/1859)): it never sets up the control pin (GPIO45), so the fan of `pi-5-2` runs at full speed, about 8,500 rpm (readings from 8,324 to 8,836), and adds about 1 W at the wall. Raspberry Pi OS as it comes keeps it off below 50 °C and slower above ([measured](evidence/pi5-cpu-cooler/METHOD.md#the-fan-comes-first)) |
| Benchmarks | A speed or energy figure states the cooling and the fan's state for both sides, as [`evidence/pi5-cpu-final/METHOD.md`](evidence/pi5-cpu-final/METHOD.md) does (there: bare chip, no fan, on both) |
| EEPROM | The September 2024 bootloader build only. Do NOT update it: builds after January 2025 break bare-metal RP1 UART access ([`pi5-baremetal-status.md`](pi5-baremetal-status.md)) |
| Deploy | SDWire on both boards (`sd-wire-2` on `pi-5-1`, `sd-wire-3` on `pi-5-2` as labctl assigned them on 2026-12-08; check `lab://sdwire-devices`): [`deploy/pi5-sdwire.md`](deploy/pi5-sdwire.md) |
| Console | CP2102 USB-to-UART adapter on the lab host, wired to GPIO 14/15 (pins 8/10), 115200 8N1 ([Hardware reference](#hardware-reference)) |
| Card layouts | `pi-5-1` is single boot (a single-partition `SLMOS` FAT card, per the owner 2026-12-15; it has carried a dual-boot card before); `pi-5-2` is dual boot (SLM-OS `p1` + Pi OS `p2`/`p3`, below). Read the layout with `sdwire_info` before a run |

**`kernel activate` on a Pi 5:** it refuses a card that could not boot with
tryboot ([`shell.md`](shell.md#what-kernel-activate-checks)). Kernels built
before the #1572 fix have no such check: their `kernel activate` arms tryboot on
any card with a `tryboot.img`. `kernel status` shows the sha of the running
kernel. If it may be an older one, look for `tryboot.txt` on the card by hand, or
deploy a current kernel first. The card of `pi-5-2` had no `tryboot.txt` on
2026-12-16.

`pi-5-2` card, read through labctl on 2026-12-08:

| Item | State |
|---|---|
| Partitions (MBR, 31.3 GB card) | `p1` FAT32 `SLMOS` 7629 MiB; `p2` FAT32 `PIOS_BOOT` 7622 MiB; `p3` ext4 `PIOS_ROOT` 14566 MiB |
| Default boot | SLM-OS: `autoboot.txt` is renamed `autoboot.txt.disabled` (content `[all] tryboot_a_b=1`, `boot_partition=2`, `[tryboot] boot_partition=1`). Renaming it back (`sdwire_update` rename on `p1`) makes Pi OS the power-on default and SLM-OS the tryboot choice ([`pi5-dual-boot-setup.md`](pi5-dual-boot-setup.md)) |
| `p1` `config.txt` | `kernel=kernel_2712.img`, `kernel_address=0x80000`, `os_check=0`, `uart_2ndstage=1`, `pciex4_reset=0`, `dtparam=pciex1`, `enable_rp1_uart=0`, `armstub=armstub8-2712.bin` |
| `p1` armstub | `armstub8-2712.bin`, the patched TF-A BL31 from `make tfa-pi5` (32870 bytes, patches 0001-0003), installed 2026-12-08; until then the card had no `armstub=` line and booted the firmware's built-in BL31. Checked on the next boot: `diag el2` shows `Sentinel C ... magic=0xcafe0003 OK` with timer PPIs 27 and 30 in Group 1 NS, all 4 CPUs online, and the suite's PSCI, GIC and hardware-tick tests pass ([evidence](evidence/pi5-2-armstub/suite-boot-2026-12-08.txt)). The previous `config.txt` is kept as `config.txt.before-armstub`; the older 192-byte stub stays as `armstub8-2712.bin.disabled` |
| `p1` leftovers | `kernel_2712.img.prev` (4686752 bytes, April 2026) and `kernel_2712.img.pre-stab` (7398048 bytes, November 2026), read 2026-12-27. Accepted by the owner on 2026-12-27 as the card's state: a run leaves both as found, records them in its release fingerprint, and backs the current kernel up under another name (the deploy skill, Step 2 item 3). Any other kernel backup on the card still stops the skill's leftover-backup check |
| Pi OS | Debian 13 Lite, kernel 6.12.75; `p2` `cmdline.txt` reads `root=PARTUUID=1d0c498d-03` (fixed 2026-12-07; the image's own PARTUUID left Pi OS without a root, the "no network in Pi OS" of 2026-11-30; original kept as `cmdline.txt.d1orig`). Pi OS has internet on `eth0`, and a CPU-only llama.cpp v1.1.1 (`1579b025`) build with the pinned Qwen GGUF in `/home/pi/d1/` for Linux baselines. Pi OS prints nothing on the console before its root mounts: a silent console on a Pi OS boot is not proof it failed, ping it |

### x86-64 PC (`test-pc`)

| Component | Details |
|-----------|---------|
| Board | Gigabyte H610M S2H V2, i3-12100F, 16 GB DDR4, NVIDIA RTX 3050 (GA107) |
| Linux | Ubuntu on an external SSD (root SSH, key auth); boots when no bootable SD card is switched to `test-pc` |
| SLM-OS | UEFI disk image on the SDWire-switched SD card (`sd-wire-1`), first in the boot order |
| Console | Prolific USB-serial adapter (`port-2-9` in labctl) |
| Deploy guide | [`deploy/x86-64-sdwire.md`](deploy/x86-64-sdwire.md) |

### Jetson Orin Nano boards

Both boards: Jetson Orin Nano Super Developer Kit, UEFI 36.4.7 with the
patched BL31 (`tools/tfa-patches/0004-*`; recorded in both bootloader slots
on jetson-nano-1, slot coverage not recorded on jetson-nano-2), JetPack
R36.4.7 (kernel 5.15.148-tegra, 25 W mode) on the microSD card as the deploy
host ("SD Linux"), and an NVMe with an ext4 `APP` partition and a 4 GiB FAT32
`SLMOS-ESP` holding the SLM-OS image and the models. SLM-OS boots UEFI-direct
only (ADR 0018). Boot entries, BootOrder, what a plain power cycle boots and
how SD Linux is reached are in
[`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md#the-boards-as-set-up).

**Console:** a CP2102 USB-to-UART adapter on the lab host for each board
(labctl, 2026-12-08: `jetson-nano-1` on `port-2-3`, `jetson-nano-2` on
`port-2-1`, both Silicon Labs CP2102, 115200 baud). SLM-OS writes UARTC and
reads the TCU mailbox ([`jetson-boot.md`](jetson-boot.md#serial-console)).
The board's USB-C port is not the console: it is a device-mode port, used for
USB Force Recovery. `jetson-nano-1`'s is cabled to the lab host for that,
`jetson-nano-2`'s is not (owner, 2026-12-25). labctl records the adapter, not the
board-side pins. The 40-pin header UART (UARTA) is blocked by the CBB firewall
and unused.

**Recovery strap:** each board has a labctl `recovery_mode` latch binding
(relay to J14 pins 9-10 on jetson-nano-1, per the binding's note). It must read
`released` for a normal boot. Every power-up re-applies it (it is a pre-power
relay), so its `last_changed_at` in `actuation_status` moves on every
`power_on` or `power_cycle` with the state unchanged; that is not a change.

#### `jetson-nano-1`

| Component | Details |
|-----------|---------|
| Status | 🟢 Working (hostname `slmos-1`), reprovisioned 2026-11-03 (#1043). Live check 2026-12-08: at SD Linux, ESP `fsck` clean, `\EFI\SLMOS` holds only `SLMOS.efi` (an old build, sha256 `2344cca7bd49a259...`: deploy a session image for current code), no BootNext, no session entry |
| Power-on default | SD Linux (BootOrder `0002,0001,...`; no `BOOTAA64.efi` on the ESP, so `0002` falls through to `0001` "UEFI SD Device"). SLM-OS boots only through BootNext to `Boot000D` "SLM-OS NVMe" or "SLM-OS Session" |
| NVMe | 512 GB Samsung MZVL4512HBLU: `p1` ext4 `APP` 472.9 GiB (a copy of the SD rootfs, `root=/dev/nvme0n1p1`), `p2` `SLMOS-ESP` 4 GiB (grown from 512 MiB on 2026-12-07, FAT volume ID `8E60-624E`; backups in `~/slmos-ref/derivatives/nano1-esp/`). The ESP holds `\EFI\SLMOS\SLMOS.efi`, `\EFI\L4T\l4t.efi` and `\slmos\models\qwen2.5-1.5b-instruct-q4_k_m.gguf` (the `scripts/fetch-slm.sh` pin) |
| microSD | 64 GB, JetPack layout, `root=/dev/mmcblk0p1`. extlinux offers only "primary" |
| Linux extras | D1 baselines (2026-12-07): CUDA 12.6, llama.cpp v1.1.1 (`1579b025`, CUDA sm_87) in `/root/d1/llama.cpp`, Ollama 0.40.21 (`ollama.service` enabled at boot) with model `qwen2.5-1.5b-d1` from the same GGUF |
| Network | Ethernet cable in the onboard RJ45 since December 2026 (moved from a USB RTL8153 dongle, no longer attached): SD Linux `enP8p1s0`, SLM-OS `eth0`, the same DHCP address on both. Checked 2026-12-18 with 3 cold boots of SLM-OS: link at 1000 Mb/s, DHCP and ping on each (#1340). Addresses from labctl |
| Power | After a Linux shutdown the board stayed off for every outlet-off time up to 13 s and first came back at 14 s (2026-11-03, 1 s steps); labctl's power-cycle delay for it is 15 s. After an OS poweroff the 45 s rule applies ([Power](#power)) |
| Camera | IMX219 on the camera connector; works after a UEFI-direct boot with no Linux involvement ([`jetson-bringup.md`](jetson-bringup.md#imx219-camera-1235), measured on this board) |

#### `jetson-nano-2`

| Component | Details |
|-----------|---------|
| Status | 🟢 Working. Used by long-running campaigns (the scheduler gauntlet in December 2026); check `list_claims` |
| Power-on default | UEFI-direct SLM-OS since 2026-11-30 (#25): BootOrder `0009,0001,0008,0007,0003,0005,0002,0004,0000,0006` with `0009` "SLM-OS Direct" (read 2026-12-27; the order recorded 2026-11-30 also had `000D,000C,000B,000A` after `0007`). The ESP also holds an `SLMOS.efi.prev` (9260032 bytes, sha256 `b56eb010c6ec4785`) between runs. Both were accepted by the owner on 2026-12-27 as the board's state: a run leaves them as found and records them in its release fingerprint, and uses a session deploy, because a replacing deploy stops on the `.prev` file (exit 3). SD Linux (hostname `gradient-desktop`) is reached with F11 → "UEFI SD Device" ([path A](deploy/jetson-uefi-direct.md#ways-back-to-sd-linux)) |
| NVMe | SPCC, 119.2 GiB: `p1` ext4 `APP` 115.2 GiB (spare L4T rootfs), `p2` `SLMOS-ESP` 4.0 GiB (grown 2026-12-07, FAT volume ID `CD0A-3B5C`, `Boot0009` and `Boot000E` "SLM-OS NVMe" recreated with the same numbers; backups in `~/slmos-ref/derivatives/nano2-esp/`). The ESP holds `\EFI\SLMOS\SLMOS.efi`, `\EFI\L4T\l4t.efi`, and the Qwen2.5-1.5B and Llama-3.2-1B GGUFs under `\slmos\models` (as recorded 2026-12-07/08; not re-read for this document) |
| microSD | 238 GiB, JetPack layout, `root=/dev/mmcblk0p1`. extlinux offers only "primary" |
| Network | Onboard RJ45 only (RTL8168, #25), SLM-OS `eth0`; labctl lists its address as the primary IP. The USB RTL8153 dongle was removed in December 2026 (owner, [#1852](https://github.com/SLM-OS/SLM-Operating-System/issues/1852)), so there is no `usb0` |
| Power | labctl power-cycle delay 15 s (threshold not measured separately). The #1329 silent boots were all on this board |

**Board-side kexec leftovers.** The kexec path was removed in ADR 0018.
Removed from SD Linux on 2026-12-04/05: `/usr/local/bin/slmos-kexec*`, the
`slmos-autokexec` units, the extlinux kexec entries on both boards, and on
jetson-nano-2 the `slmos-kexec` sudoers rule, the extlinux "SLM-OS" entry and
the kexec logs (manifest and copies:
`~/slmos-ref/derivatives/kexec-sunset-cleanup/<board>/MANIFEST.txt`). Still on
the boards and unused by any current flow: `/root/slmos.elf`,
`/root/gpu-mnist`, `arm_smmu_noshutdown.ko`, a patched `nvgpu.ko` (stock kept
as `nvgpu.ko.stock`), and on jetson-nano-2 `/boot/slmos.bin` and
`/root/jetson-kexec-slmos.sh`. Removing those is the owner's call.

---

## Power

Each board's power is a smart-plug outlet in labctl. Boards must power on
when AC is applied (on `test-pc` a BIOS setting), or a plug cycle leaves them
off.

- `power_cycle` waits the board's stored minimum off time (15 s on the
  Jetsons).
- **Jetson, after any OS-initiated poweroff** (SD Linux `systemctl poweroff`,
  or SLM-OS powering off): never `power_cycle`. Wait for ping to stop,
  `power_off`, wait **at least 45 s** (check it with the clock), then
  `power_on` (#1329). jetson-nano-2 came up silent after 15 s, 12 s and 3 s
  off times following a poweroff; every silent board came back after 45 s or
  more off. A 10-per-arm trial on 2026-12-03 booted 10/10 with 15 s, so the
  cause is not established and 45 s is a margin. A `power_cycle` of a running
  SLM-OS (no OS poweroff first) is unaffected.
- **SLM-OS `shutdown`** (#1561) saves `/mnt/files` and powers off. Use it before
  a `power_off` or an `sdwire_update` on any board at `slmos>` whose image has
  the command: `serial_send(<sbc>, data="shutdown", capture_until="Powering
  off", capture_timeout=15)`, then wait 5 s. `SYNC FAILED` or `refused` in the
  reply means something is not saved: report it before cutting the power. On a
  Jetson it is an OS poweroff, so the 45 s rule above applies; the command
  prints it.
- **Powered off by its OS, or hung?** With the outlet on and no answer from the
  board, `power_read` tells: a Jetson whose OS powered off reads about 0 W
  (one reading: jetson-nano-2, 0.0 W after SLM-OS `shutdown`), an idle or hung
  one several watts (about 8 to 14 W idle). A halted Pi 5 is not at 0 W: pi-5-2 reads about
  1.2 W (halted and powered-off readings from 2026-12-16).
- **SD Linux has its rootfs on the SD card:** shut it down cleanly
  (`ssh root@<ip> systemctl poweroff`) before cutting its power.

---

## Serial console

Capture and send only through labctl (`serial_capture`, `serial_send`). Each
board's console is the port labctl lists; the adapter behind each port is in
`lab://serial-devices` and `serial_discover`. In the lab (2026-12-08) the Pi 5
and Jetson consoles are CP2102 adapters and `test-pc`'s is a Prolific adapter.

**Owner-only emergency access.** If labctl or ser2net is itself broken, the
owner can stop ser2net, open the port directly and restart ser2net
afterwards. Agents never do this (CLAUDE.md, "labctl Is the Only Hardware
Interface"): it causes device conflicts with the other projects that share
the lab. Report the missing labctl capability instead.

---

## Deploying

Use the `/deploy-and-test` skill. The procedures are in the deploy guides
listed at the top; a summary of what differs by board:

- **Pi 5:** `sdwire_update` on partition 1: copy the new kernel as
  `<kernel>.new`, rename `<kernel>` to `<kernel>.prev` and `<kernel>.new` to
  `<kernel>`, `reboot=false`; `sdwire_hash` the written kernel against the
  build, then `power_on`; take the test kernel off with the reverse renames. The kernel name
  is the card's `config.txt` `kernel=` line (both `kernel_2712.img` and
  `kernel8.img` when there is none). labctl reads images only from its
  `mcp.allowed_read_paths` (`list_images` shows them): the main checkout's
  `build/kernel` and `/var/lib/labctl/images`. A build in a git worktree is
  staged by copying `slmos.bin` into the main checkout's `build/kernel/` under
  a unique name, and the copy deleted afterwards. In a two-board run each
  board has its own build directory (`KERNEL_BUILD_DIR=build/kernel-<sbc>` on
  the make command line), and the Pi 5 image is staged the same way. The order
  of work is `make test`, both builds, then the boards, simplest one after the
  other (skill, Step 1).
- **Jetson:** no SDWire; `scripts/jetson-uefi-deploy.sh --session <ip> build/kernel/slmos.bin`
  against SD Linux, which writes the NVMe ESP as one flushed, verified
  transaction and boots the image once. `--session-clear` (or `--restore` after
  a replacing deploy) takes the test image off again, and `--check` verifies it.
- **test-pc:** `flash_image` of the UEFI disk image to its SD card.

### Pi 5 card contents

The SLM-OS boot partition (FAT32, label `SLMOS`) holds the Pi firmware
(`bootcode.bin`, `start*.elf`, `fixup*.dat`, DTBs, `overlays/`),
`config.txt`, the kernel (`kernel_2712.img`, from `build/kernel/slmos.bin`),
and, on a card built from the reference `deploy/pi5/config.txt`, the
`armstub8-2712.bin` that config names (the patched TF-A BL31 from
`make tfa-pi5`; [`deploy/pi5-sdcard.md`](deploy/pi5-sdcard.md)). SLM-OS's own
files live under `0:/slmstore/`: the policy autoload store and `files.lfs`, the
`/mnt/files` store that the first boot creates
([`filesystem.md`](filesystem.md#the-store-on-the-sd-card)). `files.lfs` holds
the SSH host key and password hashes of a `NET_SSHD=ON` build, unencrypted.
pi-5-2's card had no `slmstore` directory on 2026-12-16.

### Jetson networking smoke test

The skill's `--net-smoke` mode checks a Jetson's onboard RJ45 (`eth0`) after a
UEFI-direct boot (DHCP, ping, ARP, the TCP shell on 2323, SSH on 2222 in a
`NET_SSHD=ON` build, iperf3), with the board side over labctl serial and the host side in
`scripts/tests/jetson-uefi-net-smoke.sh` (SKILL.md, "Networking smoke mode").
Pass `--require eth0`: the script still asks for `usb0` too by default
([#1860](https://github.com/SLM-OS/SLM-Operating-System/issues/1860)), which the
lab boards no longer have.
Measured on jetson-nano-2 on 2026-12-02, when it still had its USB dongle: 3 boots, 12/12 checks each; iperf3
from a Wi-Fi host gave eth0 185-251 Mbit/s and usb0 15-18 Mbit/s (the gap is
on the board side, #1318). The SSH
check waits `SSH_CMD_WAIT` (3 s) after sending `net status` and `SSH_EXIT_WAIT`
(1 s) after `exit`, so the board answers before the session closes. `make test`
runs `scripts/tests/test-jetson-uefi-net-smoke.sh` (the host script against a
captured `ifconfig`, stubbed network tools and a fake TCP shell, with both
waits set to 0). Network documentation is [`networking.md`](networking.md).

---

## Troubleshooting

### Jetson: silent console and no network after power-on

Labctl reports power on and the serial port opens, but a capture after power-up
shows no boot output (at most a stray character), and the board never answers
ping. A healthy board prints MB1/MB2/UEFI output from the first second.

1. **Recovery strap asserted.** `actuation_status(<sbc>, "recovery_mode")`.
   `desired_state: asserted` (relay closed) means the boot ROM enters USB Force
   Recovery and waits for a flash host. Release it with `exit_recovery` and
   power the board up.
2. **Too short an off time after an OS poweroff** (#1329): `power_off`, wait
   at least 45 s, `power_on`.
3. **Confirm Force Recovery from the lab host:** `lsusb | grep 0955` (a
   read-only host check). A board in recovery enumerates on its USB-C port as
   `0955:7523 NVIDIA Corp. APX` about 3 s after power-on; a normally booting
   board shows no APX device.
4. **Actuator access:** if `actuator_probe` reports `Permission denied` on
   `/dev/lab/relay-*`, the labctl process lacks the `dialout` group (a
   long-running labctl keeps the groups it started with). Binding state can
   still be read, but the relay can't be changed from that process.

### Jetson: the F11 menu was missed

The board booted SLM-OS instead of SD Linux: start path A again with new
tokens ([`deploy/jetson-uefi-direct.md`](deploy/jetson-uefi-direct.md#ways-back-to-sd-linux)).

### No serial output

1. `run_health_check(<sbc>)`: is the board powered, and does labctl see the
   serial port?
2. Port ownership: a `Port already in use` error means another session holds
   it.
3. On an SDWire board, the card must be switched to the board
   (`sdwire_to_dut`; `sdwire_update` does it).
4. `serial_discover` lists the adapters the host sees; compare with
   `lab://serial-devices`.
5. Pi 5: a card without `uart_2ndstage=1` is silent until SLM-OS's own UART
   starts; a Pi OS boot prints nothing before its root mounts.

### Smart plug authentication error

A Kasa plug occasionally rejects labctl's authentication (seen when the cloud
token expires). Retry once; if it keeps failing, the plug's credentials in
labctl need the owner.

### SDWire not detected

`sdwire_discover` lists every attached SDWire with its serial number. The
SDWireC is `0bda:0316` (Realtek); the original SDWire is an FTDI device. The
block device behind an SDWire can change after USB re-enumeration; labctl
resolves it, so nothing should use a remembered `/dev/sdX`.

### Build fails for the wrong platform

The CMake cache remembers the last platform: `make kernel-clean` before
switching platform or flags.

---

## Hardware reference

### Pi 5 40-pin header serial

| Pin | Function | Connect to USB-serial |
|-----|----------|----------------------|
| 6 | GND | GND |
| 8 | GPIO14 (TX) | RX |
| 10 | GPIO15 (RX) | TX |

Use a 3.3 V adapter; 5 V can damage the Pi.

### Jetson console

Not on the 40-pin header: the header UART (UARTA, pins 8/10) is blocked by the
CBB firewall and SLM-OS never uses it. The console is UARTC, on the
devkit's debug UART; see [`jetson-boot.md`](jetson-boot.md#serial-console) and
the carrier board specification for the pinout. J14 button-header pins used by
the lab: 9-10 USB Force Recovery (the `recovery_mode` relay), 7-8 reset, 11-12
power button.

---

*Created: 25 December 2025*
*Last updated: 25 December 2026 (Pi 5 supplies, cooling and fan; no USB network dongles on the Jetsons; 23 December: claim names, Jetson power mode)*
*Updated: 17 December 2026 (D2 batch 11c: `shutdown` before a power-off,
powered off or hung, reverts declared, two-board order; 16 December: `sync` and
`shutdown`, #1561)*
*Updated: 8 December 2026 — labctl custody (claim custody block, release
statement and fingerprint), power readings, `sdwire_hash`; features not yet on
the server listed*
*Updated: 8 December 2026 — MCP-first rewrite (docs refresh D2 batch 5): rules,
board policy, credentials, serialization, claims, the 45 s rule, coming labctl
features; Jetson console read from labctl (CP2102 adapters, not the USB-C
port); 4 GiB ESPs; pi-5-2 card read live; Jetson header-UART table removed*
