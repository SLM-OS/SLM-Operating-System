# Deploying SLM-OS to Raspberry Pi 5 through an SDWire

This guide covers the SDWire deploy model: a Pi 5 whose SD card sits
behind an SDWire (or SDWireC) multiplexer that labctl switches between
the lab host (for writing) and the Pi 5 (for booting). A build, deploy
and serial capture then needs no physical handling.

Which boards have an SDWire, and which card is in each, is labctl
state (`lab://sbcs`, `sdwire_info`), not something this guide records.
Per-board notes that labctl does not hold are in
[`../lab-operations.md`](../lab-operations.md).

For first-time provisioning of a card, see [`pi5-sdcard.md`](pi5-sdcard.md):
it writes the firmware, the bare-metal `config.txt` and the armstub.
This guide starts from a provisioned card and replaces only the kernel
file.

Everything here goes through the labctl **MCP** tools. The labctl CLI
is not used (CLAUDE.md, "labctl Is the Only Hardware Interface").

---

## When to use this guide

| Scenario | Guide |
|---|---|
| New Pi 5, blank SD card | [`pi5-sdcard.md`](pi5-sdcard.md) first, then this |
| Pi 5 with an SDWire, iterative development | This guide |
| Pi 5 without an SDWire | [`pi5-sdcard.md`](pi5-sdcard.md) (in-place and host-side updates) |
| Pi 5 with an SDWire and a dual-boot (SLM-OS + Pi OS) card | This guide for the kernel on partition 1, plus [`../pi5-dual-boot-setup.md`](../pi5-dual-boot-setup.md) for which OS boots |

---

## Prerequisites

| Item | Source / Version |
|---|---|
| SDWire assigned to the board in labctl | `lab://sbcs` lists an `sdwire` entry for the board |
| SD card provisioned for bare-metal SLM-OS | Per [`pi5-sdcard.md`](pi5-sdcard.md). The reference [`deploy/pi5/config.txt`](../../deploy/pi5/config.txt) names `armstub=armstub8-2712.bin`, so that file must be on partition 1 (Step 4 there installs it) |
| Pi 5 EEPROM firmware | The September 2024 build only; see [Troubleshooting](#kernel-builds-but-does-not-boot) |
| labctl MCP access | See [`../lab-operations.md`](../lab-operations.md) |
| A build | `make kernel PLATFORM=RASPI5` produces `build/kernel/slmos.bin` |

---

## One-shot deploy and test

The usual path is the `/deploy-and-test` skill:

```
/deploy-and-test <sbc> [build flags] [--cmd "<shell cmd>"] [--keep] [--runs N]
```

The skill (`.claude/skills/deploy-and-test/SKILL.md`) is what agents
run, and it is the reference when this guide and the skill disagree.
For a Pi 5 it:

1. Builds with `make kernel PLATFORM=RASPI5 <flags>` (`make
   kernel-clean` first when the platform or flags change).
2. Checks live state (`run_health_check`, `list_claims`,
   `bindings_list`), records the starting power state, claims the board
   (`claim_sbc` with a task `custody_id`; `duration_minutes=30` for a
   single run, 2 per boot + 10 for a boot series) and reads the claim's custody block: if it shows activity since
   the task's last claim, it verifies the card against the last release
   fingerprint before deploying.
3. Checks the card and deploys with one `sdwire_update` call that keeps
   the current kernel as `<kernel>.prev`, checks the written kernel with
   `sdwire_hash` while the board is off, then powers it on (the steps
   below).
4. Captures the console until `slmos>` (90 s timeout), scans for errors
   and runs the requested shell commands with `serial_send`.
5. Takes the test kernel off again unless `--keep` was given, leaves the
   board functional with its power state stated, and releases the claim
   with a statement (summary and change list, power-on behaviour,
   `functional`, and a fingerprint with the `sdwire_hash` of each kernel
   image).

---

## Manual workflow (MCP tools)

These are the skill's Pi 5 steps, for when a run needs something the
skill does not do. Claim the board first (`claim_sbc`, reading its custody
block) and release it at the end with a statement (`release_sbc`;
[lab rules](../lab-operations.md#claims-custody-and-release)). Destructive tools (here `sdwire_update`,
`power_cycle`, `power_off`, `serial_send`, `boot_test`; `power_on` needs no
token) answer the first
call with `status: confirmation_required` and a `confirm_token`; repeat
the identical call with the token (single use, valid 120 s).

### Step 1: Build and stage the image

```bash
bash -lc 'make kernel-clean && make kernel PLATFORM=RASPI5'
```

labctl reads images only from its allowed read paths: the main
checkout's `build/kernel` and `/var/lib/labctl/images` (`list_images`
lists them). A build in the main checkout can be passed by its absolute
path. A build in a git worktree cannot: copy its `build/kernel/slmos.bin`
into the main checkout's `build/kernel/` under a unique name (for
example `slmos-<issue>-pi5.bin`, so nothing there is overwritten), pass
that path, and delete the copy afterwards.

### Step 2: Check the card

Read or write the card only with the board powered off: `power_off` before
a read if it is on; `sdwire_update` powers it off itself. If the board is at
`slmos>`, shut SLM-OS down first, here and in Step 5, so that `/mnt/files` is
saved (#1561):

```
serial_send(port_name="<sbc>", data="shutdown",
            capture_until="Powering off", capture_timeout=15)
```

Wait 5 s, then cut the power. `SYNC FAILED` or `refused` in the reply means
something is not saved and the board is still up: report it first. An older
image without the command (`Unknown command`) or a hung board goes straight to
the power-off. If Pi OS is running (`login:` or a Linux prompt), ask the board
owner before cutting its power.

1. `sdwire_info(sbc_name)` reads the partition table. A card made by
   [`pi5-sdcard.md`](pi5-sdcard.md) for SLM-OS only has a single FAT
   partition labelled `SLMOS`. A dual-boot card has `SLMOS` as partition
   1 plus Pi OS partitions ([`../pi5-dual-boot-setup.md`](../pi5-dual-boot-setup.md)).
   If the layout is not what the run expects, stop and ask the board
   owner.
2. `sdwire_cat(sbc_name, 1, "config.txt")`. If it sets `kernel=<name>`,
   deploy to that name only. With no `kernel=` line, deploy to both
   `kernel_2712.img` and `kernel8.img`: the Pi 5 firmware loads
   `kernel_2712.img`, and a stale copy under either name can keep
   booting silently.
3. `sdwire_ls(sbc_name, 1)`:
   - a `<kernel>.prev` already there means an earlier run never
     restored. It may be the board's real original kernel, and this
     deploy would overwrite it: stop and ask whether to restore it or
     keep the current kernel;
   - on a dual-boot card, an `autoboot.txt` (not `autoboot.txt.disabled`)
     means power-on boots Pi OS, and the new kernel runs only on a
     tryboot reboot ([`../pi5-dual-boot-setup.md`](../pi5-dual-boot-setup.md));
   - note which kernel names exist: the restore needs the list.

### Step 3: Deploy with a backup

One `sdwire_update` call does the power-off, the switch to the host,
the mount, the copies (first) and renames (second), the unmount and the
switch back. For each kernel name:

- **The name exists on the card:** copy to `<kernel>.new`, then rename
  `<kernel>` to `<kernel>.prev` and `<kernel>.new` to `<kernel>`.
- **The name does not exist:** copy straight to `<kernel>`, no renames
  (the restore deletes it).

```
sdwire_update(sbc_name="<sbc>", partition=1,
  copies=["<abs path>/build/kernel/slmos.bin:kernel_2712.img.new"],
  renames=["kernel_2712.img:kernel_2712.img.prev",
           "kernel_2712.img.new:kernel_2712.img"],
  reboot=false)
```

Then, with the board still off, check what was written:
`sdwire_hash(sbc_name="<sbc>", partition=1, path="kernel_2712.img")`.
Its `digest` must equal the sha256 of `build/kernel/slmos.bin`; `"changed":
true` means hash it again. Then `power_on(sbc_name="<sbc>")`. Declare the
copy, renames and backup as changes made to the board: labctl's
`record_change` (#86) at each change, and list them in the release summary
too.

The firmware loads only the file `kernel=` names, never `slmos.bin`. A
kernel copied under another name is ignored and the old kernel keeps
booting, which once caused weeks of stale-binary boots that looked like
regressions
(`docs/archive/investigations/pi5-cross-cpu-dispatch-investigation.md:193`).

### Step 4: Capture the boot

```
serial_capture(port_name="<sbc>", timeout=90,
  until_pattern="slmos>|PANIC|panic|Unhandled Exception")
```

Then run shell commands:

```
serial_send(port_name="<sbc>", data="<cmd>",
            capture_until="slmos>", capture_timeout=<s>)
```

Always set `capture_until` to a literal `slmos>`; without it the call
blocks for the whole timeout. Garbled first characters of the echoed
command are a known cosmetic labctl issue.

### Step 5: Take the test kernel off, release

Unless the new kernel is to stay, one call puts the card's kernel back
(`shutdown` first if the board is at `slmos>`, Step 2). It powers the board off before switching the card and leaves it off.

- For each name that existed before: rename `<kernel>` to
  `<kernel>.test` and `<kernel>.prev` to `<kernel>`, then delete
  `<kernel>.test`.
- For each name the deploy created: delete `<kernel>`.

```
sdwire_update(sbc_name="<sbc>", partition=1,
  renames=["kernel_2712.img:kernel_2712.img.test",
           "kernel_2712.img.prev:kernel_2712.img"],
  deletes=["kernel_2712.img.test"],
  reboot=false)
```

To keep the new kernel instead, delete the backup
(`deletes=["<kernel>.prev"]`) so the next run's leftover check does not
stop on it, or declare the kept backups.

With the board off, `sdwire_hash` each kernel image and `config.txt` for
the fingerprint, then `power_on` if the board should end on: it ends in the
power state the task specifies, or as found when the task doesn't say.
`functional="yes"` needs each kernel left on the card to hash equal to one
already seen booting. A restored kernel counts as seen booting if its hash
equals a fingerprint released with `functional: yes`, or this run saw it at
`slmos>`. With neither (a first claim with no earlier statement), boot it once
to `slmos>`, or release `functional="unknown"` and say why. The skill writes 16
hex digits of a sha256 in a fingerprint (its own convention, not a labctl rule),
so compare the first 16 digits of the `sdwire_hash` digest with a recorded one.
Declare the restore with `record_change` too. Release with
`release_sbc(sbc_name="<sbc>", summary=..., functional_state=...,
functional=..., fingerprint={"kernel_2712.img sha256": ..., "config.txt
sha256": ..., "autoboot.txt": ..., ".prev files": "none", "partitions":
...})`.

---

## Boot reliability runs

CLAUDE.md requires at least 10 cold boots for changes to boot, platform
init, firmware, the timer, interrupts, the scheduler or SMP, and not for
docs, host tools or runtime-only changes.

Deploy and hash as in Step 3. Run 1 is by hand: `power_on`, then Step 4's
capture, scanned for errors (`[ERROR]`, `[FAIL]`, `panic`, `fault`,
`exception`, `Synchronous`) and warnings (`[WARN]`, `warning`). Then repeat:

```
boot_test(sbc_name="<sbc>", expect_pattern="slmos>", runs=<at most 3>, timeout=90,
          output_dir="/var/lib/labctl/output/<task>-<sbc>-call<k>")
```

until the other N-1 runs are done, and sum the results. A boot passes when it
reaches `slmos>` and prints no `[ERROR]` line other than those on the deploy
skill's known-errors list. `boot_test` matches only the pattern, so scan each
run's file after the call, and run `kernel status` after the last call (its
`sha` must be the build's). The series stops at the first failed boot: capture
diagnostics, report, and after a fix run the whole series again. Keep each call to 3 runs or fewer: one labctl MCP
server runs one call at a time across all boards, so a long
`boot_test` stalls every other board's calls
([`../lab-operations.md`](../lab-operations.md)). Leave out `image` and
`dest`: the kernel is already on the card, and passing them makes
`boot_test` overwrite it with no backup. A result that starts with
`Stopped:` means the series is incomplete, not a pass rate. Afterwards,
`shutdown` and restore (Step 5).

---

## Expected output

A healthy boot prints, in order:

1. the Pi firmware banner (enabled by `uart_2ndstage=1` in `config.txt`);
2. SLM-OS boot messages: MMU, PMM and VMM setup, scheduler start, SMP
   bring-up of cores 1-3 through PSCI;
3. the `slmos>` prompt, about 15 s after power-on (the skill's figure).

`[TELNETD] autostart: net_init failed` on a Pi 5 without a network is
expected noise.

---

## Alternative: in-place update from a running SLM-OS

A Pi 5 that is already running SLM-OS with networking can take a new
kernel without the SDWire: the `kernel stage` / `activate` / `promote`
commands and the firmware's one-shot tryboot. Procedure:
[`pi5-sdcard.md`](pi5-sdcard.md), "In-place update from a running
SLM-OS". The SDWire path stays the recovery route when the running
kernel cannot reach the network, when the board is wedged, or for a
first-boot regression.

---

## Troubleshooting

### `sdwire_update` refuses: "is powered on"

labctl does not switch a card to the host while the board has power:
host and board on the same SD bus can corrupt the card. `sdwire_update`
powers the board off first; when that fails (for example a smart plug
rejecting labctl's authentication) it refuses before touching the card.
labctl's message is `Error: <sbc> is powered on. Power off before
switching SD to host mode.` Check the plug with `run_health_check(<sbc>)`,
power the board off with `power_off(<sbc>)`, and retry. `sdwire_update`
has no override; `sdwire_to_host` has a `force` argument, which is not for
agents.

### Block device names change

The SDWire's block device (`/dev/sdc`, `/dev/sdd`, ...) can change when
USB devices come and go. labctl looks it up on every call, which is why
nothing outside labctl touches `/dev/sd*`.

### Kernel builds but does not boot

Most common causes, in order:

1. **The copy's destination does not match `kernel=` in `config.txt`.**
   See Step 3.
2. **`config.txt` lacks a required key.** Compare it with
   [`deploy/pi5/config.txt`](../../deploy/pi5/config.txt), the source
   of truth (key-by-key reasons: [`../pi5-baremetal-status.md`](../pi5-baremetal-status.md)
   §Configuration). Without `os_check=0`, `arm_64bit=1` and a `kernel=`
   line naming the deployed file the firmware does not start SLM-OS.
   Without `uart_2ndstage=1` the card is silent until SLM-OS's own UART
   comes up. An `armstub=armstub8-2712.bin` line needs that file on
   partition 1 (the patched TF-A BL31 from `make tfa-pi5`;
   [`pi5-sdcard.md`](pi5-sdcard.md) Step 4). Lab cards differ from the
   reference in some keys (a card's own `config.txt` is the record), so
   a missing key is not by itself proof of the cause.
3. **The EEPROM firmware is not the September 2024 build.** It is the
   only firmware known to keep the bare-metal console working. Any
   version after January 2025 breaks RP1 UART access from SLM-OS
   (v2025.05.08, v2025.07.17 and v2025.11.05 tested): the bootloader
   output still appears, then the kernel prints nothing although it is
   running (the LED still blinks). Do not update the EEPROM. Evidence:
   [`../pi5-baremetal-status.md`](../pi5-baremetal-status.md) §"EEPROM
   Firmware Investigation".
4. **A dual-boot card boots Pi OS.** An `autoboot.txt` on partition 1
   sends a normal power-on to Pi OS (Step 2).

---

## Related documents

- [`../lab-operations.md`](../lab-operations.md): labctl use, claims, power and serial, board notes
- [`pi5-sdcard.md`](pi5-sdcard.md): first-time provisioning, in-place and host-side updates
- [`../pi5-dual-boot-setup.md`](../pi5-dual-boot-setup.md): SLM-OS + Pi OS on one card
- [`../pi5-baremetal-status.md`](../pi5-baremetal-status.md): `config.txt` keys, EEPROM compatibility
- `.claude/skills/deploy-and-test/SKILL.md`: the procedure agents run

---

*Last updated: 17 December 2026 (D2 batch 11c: `shutdown` before a power-off, run 1 by hand with the error scan, when a restored kernel counts as seen booting, scope of the 10-boot series; 15 December, batch 11b: board off for card access, claim durations, end power state, `functional` basis; 8 December: labctl custody and release statement, `sdwire_hash` check of the written kernel; D2 batch 5: MCP-only steps, the skill's backup and restore, worktree staging, reliability runs)*
