## Component bars

### C1. Jetson test suite, UEFI vs kexec (jetson-nano-2)

10 UEFI-direct and 10 kexec suite boots of the Step 0 test kernel,
interleaved (UEFI, kexec, UEFI, ...); `classify.sh` on each against the
matching list (`known-failures-jetson-uefi-1109-1231.txt`,
`known-failures-jetson-1109.txt`). "Named intermittents": #1262, #1284, #1292
(their tests are on neither list).

- (a) 10/10 UEFI boots reach Test Suite Summary with no halt, and every
  failure is on the UEFI list or a named intermittent. classify exits 1 on a
  named intermittent: read its output and record "pass (a), intermittent:
  <test>/<issue>". Any other unlisted failure fails (a).
- (b) The same rule for the kexec boots against the kexec list. Reference
  only: reported, does not fail parity.
- (c) `[slm-launch-path]` shows `path=program` on all 10 UEFI boots.
- (d) For each named intermittent and every intermittent on the lists: UEFI
  failures <= kexec failures + 2, in 10 boots each; both columns in one
  table. A test with UEFI >= 2 and kexec 0 passes (d) but is flagged for a
  follow-up measurement.
- (e) #1204, report only: every `coherency litmus scale N: R rows in X ms`
  line on both arms; per scale, median / min / max of X/R per path and the
  UEFI/kexec ratio of medians; note if R differs; note that totals mix
  same- and cross-cluster rows, so the ratio understates #1204's gap.
  Commented on #1204.

Neither list is edited during the run. A failure of (a), (c) or (d) is a
parity blocker: filed with the captures, not fixed.

### C2. Boot reliability (jetson-nano-2)

`boot_test`, cold power-on, `production.bin` as `SLMOS.efi` (UEFI-direct,
the board's default entry), N = 20, at most 3 runs per call (run 1 by hand
with the `kernel status` sha check).
- Bar: 20/20 reach `slmos>`.
- Every power-up that follows an OS poweroff is recorded with its off time
  (#1329 evidence).

### C3. Capability re-check (jetson-nano-2, UEFI-direct)

Every parity-0 matrix row with U = ✅, on 5 cold boots as settled above
(each row on at least 2 boots). Each row's check (command and expected line
or number) is written and committed **before** the run. Rows at least: 6 CPUs
online; HW preemption; EMC floor; fan; BPMP; RNG (`efi_rng=32B`, no WARN);
`usertest`, `mmaptest`, `userelf`; `/boot/models` listing; `slm launch` of
the real Qwen model on the GPU program (tok/s against 53.0, flag < 47.7);
MNIST GPU pipeline; `gpu use sched on`; eviction Q-net on the GPU;
`nvgpu oplib` smoke; `nvgpu cold recover`; networking smoke (#1312) 3 times
with usb0 and eth0 iperf3 from test-pc, usb0 >= 90 % of #1333's after-table
both directions.
- Bar: every row passes on every boot it runs on. A failing row is a parity
  blocker unless parity-0 §4 exempts it.

### C4. Camera (jetson-nano-1)

UEFI-direct through the #1311 loop (session image, counted BootNext hook);
no BootOrder change. 3 boots, each: IMX219 CHIP_ID, a capture, `csidiag`,
the Lua capture, the MNIST camera demo.
- Bar: 3/3 boots, every step passes.
- nano-1 restored exactly: `--check` before and after, hook disarmed.

### C5. Deploy hygiene (whole run)

Every ESP transaction counted: fsck before and after, every exit 5
(`ESP_NOT_PRESENT`, #1328) and whether its retry passed.
- Bar: 0 FAT errors. Met: totals commented on #1187 and #1187 closed. Not
  met: evidence attached, #1187 stays open.

