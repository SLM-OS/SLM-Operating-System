# C4 checklist: camera on jetson-nano-1, UEFI-direct (#1252)

Written 2026-12-02, before any lab work (Phase A). Applies to each of the
3 UEFI-direct boots of `production.bin` (main 23786ed9). The steps run in
the order below, once per boot, from the serial console with
`serial_send(jetson-nano-1, ..., capture_until="slmos>")`. After a step
the next one starts only once `slmos>` has come back. Output that slips
to the next send (Jetson) is re-sent and noted, as `common-rules.md` says.

A step **passes** only when every line in its "Expected" cell appears in
that step's output and none of the "Fail if" lines do. A step whose
expected lines are missing when the timeout runs out counts as missing,
not passed. The critic grades; this file only fixes the bar ahead of time.

Sources, short names used below:

- **DEPLOY**: `docs/deploy/jetson-uefi-direct.md` (line 499 "What works"
  camera row; lines 660-745 "IMX219 camera (#1235)", results table at
  lines 727-735).
- **CLAUDE**: root `CLAUDE.md` line 268 (IMX219 paragraph).
- **SHELL**: `kernel/src/shell_sys.c` (`cmd_imx219` line 12916,
  `cmd_csidiag` line 13181) and `kernel/src/shell.c` lines 186, 207.
- **PR1299**: PR #1299 (merged), "Hardware results" table; **I1235**:
  issue #1235 comments (feature-list runs at `31c64b4d`, critic rounds).
- **LUA**: `docs/lua.md` lines 262-325; scripts `scripts/camera_metrics.lua`
  and `scripts/demo_imx219_mnist.lua`, both written to `/mnt/files/` at
  every boot by `kernel/src/demo_init.c` (no upload needed).

Note on "capture" vs `csidiag`: the shell has no capture command other
than `csidiag` (the full shell command table, `kernel/src/shell.c`; the
camera commands are `imx219`, `nvcsi`, `rcediag`, `csidiag`, `camstate`).
`csidiag` itself is the plain shell capture: it calls
`camera_open("imx219-0")` and prints `CAPTURE SUCCESS` (SHELL 13184-13190).
So step 2 (capture) is the first `csidiag` of the boot, run straight after
`imx219`: the capture-after-`imx219` order that failed with status=14
before #1235 (CLAUDE; DEPLOY 709-717). Step 3 (`csidiag`) is a second
`csidiag` right after it: a back-to-back capture on the open session (the
capture-after-`csidiag` order), with a new `frame_id`.

## Pre-step (every boot, recorded, not one of the five steps)

| Item | Command | Expected | Source | Timeout |
|---|---|---|---|---|
| Boot reaches the prompt | `serial_capture` from `power_cycle` return | `slmos>` | common-rules | Boot 1: 180 s; boots 2-3: 240 s (brief) |
| cam_i2c cold bring-up in the boot log | (same capture) | regex `cam_i2c cold: I2C3 parent=102 rate=136000000 Hz, clock on, reset pulsed, controller programmed` | DEPLOY 686-688; `kernel/drivers/i2c/i2c_tegra_cold.c:206` | (same) |
| Image | `kernel status` | regex `running kernel: SLM-OS \S+ \(build \S+, sha 23786ed9\)` | `kernel/src/kernel_cmd.c:137`; common-rules | 10 s (`capture_until="running kernel"` then wait for `slmos>`) |

A boot log with `cam_i2c cold: ... controller left unpowered` or
`imx219: cam_i2c controller wedged at boot` (DEPLOY 1188-1190) is
recorded; the five steps are still run and will show the refusal.

## The five steps

| # | Step | Command (exact) | Expected (all must appear) | Fail if any appears | Source | Timeout |
|---|---|---|---|---|---|---|
| 1 | IMX219 CHIP_ID | `imx219` | `imx219_power_on:      rc=0` (regex `imx219_power_on:\s+rc=0`); `CHIP_ID:              0x0219 (expect 0x0219)` (regex `CHIP_ID:\s+0x0219 \(expect 0x0219\)`); `chip_id=0x0219 read_rc=0`; `*** IMX219 detected — Hardware Task 2 GREEN ***`; `cam_i2c_powered=1`; `=== End ===` | `cam_i2c not powered`; `controller wedged`; `Re-read CHIP_ID failed`; `CHIP_ID read failed`; `CHIP_ID mismatch`; `Power-up failed` | SHELL 12943-12974, 12893; DEPLOY 729 (`chip_id=0x0219`, `cam_i2c_powered=1`); PR1299 ("CHIP_ID 0x0219") | 20 s |
| 2 | Capture (shell, first `csidiag`, straight after step 1) | `csidiag` | `=== IMX219 capture via camera_open("imx219-0") ===`; regex `\*\*\* CAPTURE SUCCESS — 1640x1232 T_R16, \d+ bytes @ 0x[0-9a-f]+ \*\*\*`; regex `capture_status: status=1 frame_id=\d+ src_stream=\d+ vc=\d+`; regex `sof_ts=0x[0-9a-f]+ eof_ts=0x[0-9a-f]+ \(ticks\)` | `camera_open: rc=`; any `capture_status: status=` other than 1 (e.g. 14 FALCON_ERROR, 130); `no capture_status`; `capture refused`; `capture not attempted` | SHELL 13184-13209; DEPLOY 499, 730 (`status=1, 1640x1232 T_R16`); I1235 (`CAPTURE SUCCESS 1640x1232 T_R16, status=1`) | 30 s |
| 3 | `csidiag` (second, back-to-back) | `csidiag` | same four lines as step 2; the `frame_id` differs from step 2's (recorded both) | same as step 2 | as step 2; SHELL 13196-13199 (frame_id increments on back-to-back runs) | 30 s |
| 4 | Lua capture | `lua-admin /mnt/files/camera_metrics.lua 20 imx219-0` | regex `metrics begin camera=imx219-0 n=20 reopen=no zeros=no`; `metrics open phase=b2b ok=yes`; 20 lines matching `metrics capture phase=b2b i=\d+ ok=yes capture_status=1 `; regex `metrics summary phase=b2b n=20 success=20 status_hist=1:20 frame_id_monotonic=yes`; regex `metrics end ok=yes captures=(\d+) success=\1` | `ok=no` on any `metrics` line; `metrics end ok=no`; any Lua error (`lua:` traceback) | LUA 277-285, 323; `scripts/camera_metrics.lua` 100, 157, 179, 384; DEPLOY 731 (`20/20 back-to-back`, 57/57 captures with `reopen`); PR1299 capture row | 180 s |
| 5 | MNIST camera demo | `lua-admin /mnt/files/demo_imx219_mnist.lua` | regex `camera\.open: \d+ ms`; regex `capture:\s+\d+ ms  \(frame_id=0, 1640x1232, bayer=0\)`; regex `preprocess:\s+\d+ ms  \(3136 bytes = 784 fp32 samples\)`; regex `model_load:\s+\d+ ms  \(model_id=\d+\)`; regex `inference:\s+\d+ ms`; regex `Predicted digit: [0-9]`; `Demo Complete` | `Camera open failed`; `Capture failed`; `preprocess_mnist failed`; `model_load_mnist failed`; `model_infer_bytes failed`; any Lua error | `scripts/demo_imx219_mnist.lua` 52-137; DEPLOY 733 (open 327 ms cold / 47 ms warm, capture 65, preprocess 47, inference 2 ms); PR1299 MNIST row | 60 s |

Not part of the pass bar, recorded as observed:

- Step 1 `power_on_us` (PR1299 blind A/B: about 26 ms) and the rest of
  `imx219_print_diag`.
- Step 4 `sof_eof_mean_us` / `sof_eof_std_ns` (DEPLOY 731: 23.279 ms,
  std 18-45 ns), the Bayer, sweep and `metrics mnist` lines, and
  `metrics sweep_restore` (the script puts gain and exposure back).
  Means depend on the scene and lighting, which this run does not
  control.
- Step 5 timings against DEPLOY 733. In this order step 1 is the first
  camera use after boot, so the demo's `camera.open` is a warm open
  (DEPLOY: 47 ms warm), not the 327 ms cold figure. The predicted digit
  has no meaning (the camera does not face a digit; script lines
  130-137).
- Gb/B zero samples in columns 1616-1639 are known (#1298) and are not a
  failure of any step.

## Why this Lua capture

`camera_metrics.lua` is the script behind DEPLOY 731 and the #1235
capture rows, it prints one greppable line per capture with the RCE
status, and it ends with a single pass/fail count line. Without `reopen`
it opens one session and leaks no RCE VI channel (script header, lines
30-33). It also runs the gain sweep and an MNIST inference; those lines
are recorded but are not graded here.
