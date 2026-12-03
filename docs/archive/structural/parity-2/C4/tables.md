# C4 tables: camera on jetson-nano-1, UEFI-direct (#1252)

Builder record, 2026-12-03 (Phase B 11:17-11:40 UTC). Facts and counts
only; the critic grades against `checklist.md` (committed 79dac905).

- Image: `~/slmos-ref/derivatives/parity-2/images/production.bin`, sha256
  `d4f4b91589f935318246b2da8e93a55415782011373928ed3e7370cc5a60a994`
  (checked locally before deploy; the deploy printed
  `esp: EFI/SLMOS/SESSION.efi sha256=d4f4b91589f93531`, `esp-02-session.txt`).
- Every SLM-OS boot was the session image ("SLM-OS Session", Boot000E) and
  followed a **warm reset from SD Linux**, not a cold power-on: boot 1 by
  the deploy script's `systemctl reboot` after BootNext, boots 2-3 by the
  #1311 counted BootNext hook (`jetson-uefi-loop.sh ... arm 2`). Each of
  boots 2-3 began with a power-on into SD Linux (nano-1's BootOrder falls
  through to SD Linux; it was never changed).
- Captures: `~/slmos-ref/derivatives/parity-2/C4/boot-0N.txt` = the
  `serial_capture` from the boot (`boot-0N-to-prompt.txt`) followed by every
  confirmed `serial_send` of that boot, verbatim (`boot-0N-shell.txt`,
  extracted from the agent transcript by tool-use id; each block header
  carries the send's timestamp and arguments). Line numbers below are in
  `boot-0N.txt`.
- Each send got its reply in the same call (no output slipped to the next
  send; no command was re-sent).

## Pre-step (per boot)

| Boot | Banner (verbatim) | `cam_i2c cold` boot line | `kernel status` (verbatim) | To `slmos>` |
|---|---|---|---|---|
| 1 | `SLM-OS v0.4.0 build 20261203065925 (23786ed9)` (L1071) | `[INFO] cam_i2c cold: I2C3 parent=102 rate=136000000 Hz, clock on, reset pulsed, controller programmed` (L1243) | `running kernel: SLM-OS 0.4.0 (build 20261203065925, sha 23786ed9)` (L1417) | capture started 11:20:10Z (deploy returned), matched after 36.2 s |
| 2 | same (L2606) | same (L2778) | same (L2952) | 107.8 s from `power_on` 11:28:39Z |
| 3 | same (L1772) | same (L1944) | same (L2118) | first capture: tool error; second capture matched after 99.9 s (see Deviations) |

Other boot-log `[WARN]` lines, identical on all 3 boots (no `[ERROR]`,
`[FAIL]`, panic or `Unhandled` in any capture):
`[WARN] pcie-c8: cold bring-up stopped at msi: no interrupt delivered (rc=-35, bpmp=0)`
(L1250 / L2785 / L1951) and
`[WARN] rtl8168: C8 link is not up; RJ45 driver not registered`
(L1307 / L2842 / L2008). Filed as #1340.

## Steps (per boot)

### Step 1: `imx219`

| Boot | `imx219_power_on` | `cam_i2c_powered` | CHIP_ID line | `chip_id=` line | GREEN line | `power_on_us` |
|---|---|---|---|---|---|---|
| 1 | `imx219_power_on:      rc=0` (L1430) | `cam_i2c_powered=1` (L1435) | `CHIP_ID:              0x0219 (expect 0x0219)` (L1444) | `chip_id=0x0219 read_rc=0` (L1445) | `*** IMX219 detected — Hardware Task 2 GREEN ***` (L1446) | 25818 |
| 2 | same (L2965) | same (L2970) | same (L2979) | same (L2980) | same (L2981) | 25815 |
| 3 | same (L2131) | same (L2136) | same (L2145) | same (L2146) | same (L2147) | 25815 |

No fail-list line in any boot. Controller registers, clock, pinmux and GPIO
readbacks identical across boots.

### Step 2: `csidiag` (first, straight after `imx219`)

| Boot | Success line | capture_status line | sof/eof |
|---|---|---|---|
| 1 | `*** CAPTURE SUCCESS — 1640x1232 T_R16, 4040960 bytes @ 0xa1000000 ***` (L1486) | `capture_status: status=1 frame_id=2 src_stream=1 vc=0` (L1487) | `sof_ts=0x16ae000e20 eof_ts=0x16af6343c0 (ticks)` |
| 2 | same (L3021) | same (L3022) | `sof_ts=0x12cf035b60 eof_ts=0x12d06690c0 (ticks)` |
| 3 | same (L2187) | same (L2188) | `sof_ts=0x11402eea40 eof_ts=0x1141921fa0 (ticks)` |

Every first `csidiag` (RCE HELLO) also showed one garbled line, firmware
text interleaved with a camrtc line on the shared console, beginning
`WARNING: core/hsp/hs[pI-NvFmO.]c :c2a8m4r t[cc:a m2rmtsc _ahfstpe_rf uIlRlQ_ swsa_kies r`
(L1457 / L2992 / L2158); de-interleaved it reads approximately
`WARNING: core/hsp/hsp-NvFmO.c:284 ... TMX0 issued IVC in inactive state`
plus a `camrtc: after IRQ ...` fragment. Not on the checklist's fail list;
recorded only.

### Step 3: `csidiag` (second, back-to-back)

| Boot | Restream line | Success line | capture_status line |
|---|---|---|---|
| 1 | `imx219_capture: sensor streaming restarted on the open channel (plan=2)` (L1499) | same as step 2 (L1500) | `capture_status: status=1 frame_id=2 src_stream=1 vc=0` (L1501) |
| 2 | same (L3034) | same (L3035) | same (L3036) |
| 3 | same (L2200) | same (L2201) | same (L2202) |

Dated note (2026-12-03, not a checklist change): the checklist's step-3 row
also expects "the `frame_id` differs from step 2's". On all 3 boots both
captures read `frame_id=2`; step 3 restreams the sensor (plan=2), and the
first frame after each stream-on is frame 2 in every run (step 4's first
b2b capture after its own restream reads 4, then +2 per capture). sof/eof
timestamps differ (boot 1: `0x1bfe2ac4e0` / `0x1bff8dfac0`; boot 2:
`0x1758ca8d40` / `0x175a2dc2c0`; boot 3: `0x149e74d480` / `0x149fd80a40`).

### Step 4: `lua-admin /mnt/files/camera_metrics.lua 20 imx219-0`

| Boot | `metrics begin` | `metrics open` | b2b capture lines `ok=yes capture_status=1` | `metrics summary phase=b2b` | `metrics end` | lines with `ok=no` |
|---|---|---|---|---|---|---|
| 1 | `metrics begin camera=imx219-0 n=20 reopen=no zeros=no reopen_n=5 bayer_frames=10` (L1509) | `metrics open phase=b2b ok=yes wall_us=129849` (L1514) | 20 of 20 | `n=20 success=20 status_hist=1:20 frame_id_monotonic=yes sof_eof_mean_ns=23278996 sof_eof_std_ns=46` (L1575) | `metrics end ok=yes captures=51 success=51` (L1651) | 0 |
| 2 | same (L3044) | `... ok=yes wall_us=129852` (L3049) | 20 of 20 | `n=20 success=20 status_hist=1:20 frame_id_monotonic=yes sof_eof_mean_ns=23278970 sof_eof_std_ns=38` (L3110) | `metrics end ok=yes captures=51 success=51` (L3186) | 0 |
| 3 | same (L2210) | `... ok=yes wall_us=129850` (L2215) | 20 of 20 | `n=20 success=20 status_hist=1:20 frame_id_monotonic=yes sof_eof_mean_ns=23278956 sof_eof_std_ns=38` (L2276) | `metrics end ok=yes captures=51 success=51` (L2352) | 0 |

Recorded, not graded: b2b frame_id 4..42 step 2; capture wall mean
52775-52776 us; Bayer means R 64.9, Gr 64.3, Gb 63.9, B 63.6 on every boot
(the sensor's black level is 64, so the scene was dark); all 9 sweep trials
`ok=yes` with green means 59.4-67.3 (scene too dark to show a gain
response); `metrics sweep_restore A=232 D=0x0200 E=1600`;
`metrics mnist ok=yes argmax=6` on every boot.

### Step 5: `lua-admin /mnt/files/demo_imx219_mnist.lua`

| Boot | camera.open | capture line | preprocess line | model_load line | inference | Prediction | Footer |
|---|---|---|---|---|---|---|---|
| 1 | `camera.open: 60 ms` (L1669) | `capture:     65 ms  (frame_id=0, 1640x1232, bayer=0)` (L1672) | `preprocess:  46 ms  (3136 bytes = 784 fp32 samples)` (L1679) | `model_load:  0 ms  (model_id=1)` (L1684) | `inference:   2 ms` (L1689) | `Predicted digit: 6` (L1703) | `Demo Complete` (L1706) |
| 2 | `camera.open: 65 ms` (L3204) | `capture:     65 ms  (...)` (L3207) | `preprocess:  47 ms  (...)` (L3214) | same (L3219) | `inference:   2 ms` (L3224) | `Predicted digit: 6` (L3238) | (L3241) |
| 3 | `camera.open: 63 ms` (L2370) | `capture:     64 ms  (...)` (L2373) | `preprocess:  46 ms  (...)` (L2380) | same (L2385) | `inference:   2 ms` (L2390) | `Predicted digit: 6` (L2404) | (L2407) |

Warm open (the camera was used by steps 1-4 first); DEPLOY's figures are
47 ms warm, capture 65, preprocess 47, inference 2 ms.

## Board restore: before / after

`--check` (`before-check.txt` 11:19:49Z, `after-check.txt` 11:38:32Z with
expected sha prefix `2344cca7bd49a259`, exit 0): byte-identical (`diff`
empty), BootCurrent included.

| Field | Before | After |
|---|---|---|
| fsck | `esp: fsck clean; fresh mount, caches dropped` | same |
| `\EFI\SLMOS` | `SLMOS.efi 8930304 2344cca7bd49a259` (no SESSION.efi, no .prev/.none) | same |
| BootCurrent | 0001 | 0001 |
| BootNext | (none) | (none) |
| BootOrder | `0002,0001,0008,0007,0006,0005,0004,0003,000A,0009,0000,000B,000C` | same |
| SLM-OS entries | `Boot000D* SLM-OS NVMe` | same (Boot000E "SLM-OS Session" created at deploy, deleted by `--session-clear`) |

Loop `status` (`before-loop-status.txt`, `after-loop-status.txt`):
byte-identical, `loop: not armed`. Intermediate: `loop-arm.txt`
(11:26:35Z, `armed for 2 boots (BootNext=000E 'SLM-OS Session' each time)`),
`loop-disarm.txt` (11:38:05Z, `loop: disarmed`, `loop: not armed`).

Final state: SD Linux `systemctl poweroff` 11:38:42Z (ping stopped
11:38:50Z), `power_off` 11:39:16Z; health check `power: off`;
`recovery_mode` last_state `open` (desired `released`). Same as the
starting state (off, recovery released).

## Tallies

`power-ups.tsv`: 5 power-ons. 1 from off (start), 3 after running SLM-OS
with `power_cycle` 15 s (step 3 to arm the hook, boot 3, restore leg),
1 after an SD Linux `systemctl poweroff` with
`power_off` + 45 s + `power_on` (boot 2, off 52 s). Firmware output seen on
5 of 5 (boot 3 from the UEFI banner on); reached `slmos>` or SD Linux on
5 of 5. No silent board. The one #1329-type row (after `systemctl
poweroff`) used the 45 s procedure, not a short cycle.

`esp-transactions.tsv`: 4 invocations (2 `--check`, 1 `--session`,
1 `--session-clear`), all exit 0, every fsck clean, no exit 5.

## Deviations

1. **Boot 2 power-up** (brief Step 4 says `power_cycle`): the board was at
   SD Linux after `arm 2`, so it was shut down with `systemctl poweroff`
   first and powered up with `power_off`, 45 s, `power_on` (skill: clean
   SD Linux shutdown before any power cut; orchestrator's #1329
   precaution). The `power_cycle` confirmation token fetched before this
   decision was left unused (no action). The boot sequence after the
   power-on is the same.
2. **Boot 3 capture**: the first `serial_capture` (issued right after
   `power_cycle` returned at ~11:33:06Z) returned `Error executing tool
   serial_capture` with no detail. A second capture started at once and
   matched `slmos>` after 99.9 s; it begins inside the first firmware pass
   (OP-TEE stage), so MB1/MB2 output of that power-on is not recorded. The
   UEFI banner, L4TLauncher, SD Linux, the hook's reboot and the whole
   SLM-OS boot are in `boot-03.txt`.
3. Boot 1's capture starts with SD Linux's shutdown lines (the deploy
   script's reboot was already under way when the capture began).

## Issues filed

- #1340: Jetson nano-1 UEFI-direct: PCIe C8 cold bring-up stops at MSI
  (rc=-35), RJ45 not registered (3/3 boots).
