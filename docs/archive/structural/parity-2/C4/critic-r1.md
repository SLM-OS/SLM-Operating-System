# C4 critic, round 1 (blind) (#1252)

Inputs read: the pre-run checklist (`git show 79dac905:.../C4/checklist.md`),
`tables.md`, the builder's `.tsv`/`.txt` records, the raw captures in
`~/slmos-ref/derivatives/parity-2/C4/`, `images/PROVENANCE.md`, and
repository source to check commands (`kernel/src/shell_sys.c`,
`kernel/drivers/camera/imx219.c`, `scripts/jetson-uefi-deploy.sh`,
`scripts/jetson-uefi-loop.sh`). Line numbers are `grep -a -n` numbers in
`boot-0N.txt`.

## Verdict

**C4 `steps` cell: FAIL (data).** 4 of the 5 steps pass on 3 of 3 boots.
Step 3 misses one pre-run expected item on 3 of 3 boots: the checklist's
Expected cell for step 3 says "the `frame_id` differs from step 2's", and
both captures read `frame_id=2` on every boot. **C4 `restore` cell: PASS.**

| Cell / step x boot | Verdict | Kind | Evidence (file:line) | Fix |
|---|---|---|---|---|
| Pre-step (prompt, `cam_i2c cold`, image), boots 1-3 | PASS (recorded, not one of the five) | n/a | banner `build 20261203065925 (23786ed9)` boot-01:1071, boot-02:2606, boot-03:1772; `cam_i2c cold: ... controller programmed` :1243 / :2778 / :1944; `running kernel: ... sha 23786ed9` :1417 / :2952 / :2118; `Boot source: UEFI-direct (EFI stub)` :1076 / :2611 / :1777 | none |
| Step 1 `imx219`, boots 1-3 | PASS | n/a | all six expected lines: boot-01:1430, 1444, 1445, 1446, 1435, 1447; boot-02:2965, 2979, 2980, 2981, 2970, 2982; boot-03:2131, 2145, 2146, 2147, 2136, 2148; no fail-list line | none |
| Step 2 first `csidiag`, boots 1-3 | PASS | n/a | header, `CAPTURE SUCCESS`, `capture_status: status=1 frame_id=2`, `sof_ts/eof_ts`: boot-01:1454, 1486, 1487, 1488; boot-02:2989, 3021, 3022, 3023; boot-03:2155, 2187, 2188, 2189; no fail-list line | none |
| Step 3 second `csidiag`, boots 1-3 | **FAIL** | **data** | four lines present (boot-01:1495, 1500, 1501, 1502; boot-02:3030, 3035, 3036, 3037; boot-03:2196, 2201, 2202, 2203), but `frame_id=2` at :1501 / :3036 / :2202 equals step 2's `frame_id=2` at :1487 / :3022 / :2188. The pre-run Expected cell requires them to differ | Not a re-capture: the result is the same on 3 of 3 boots and each run restreams the sensor (`sensor streaming restarted on the open channel (plan=2)`, :1499 / :3034 / :2200). The builder's dated note cannot change the row. The run owner has to rule: either the pre-run expectation was wrong (then record that as a dated ruling by the owner, with the differing `sof_ts` as the distinct-frame evidence, and correct the `shell_sys.c` comment that says frame_id increments), or the frame counter restarting is a defect to file |
| Step 4 Lua capture, boots 1-3 | PASS | n/a | `metrics begin` :1509 / :3044 / :2210; `metrics open phase=b2b ok=yes` :1514 / :3049 / :2215; 20 b2b lines `ok=yes capture_status=1`, i=1..20 unique, each boot; `metrics summary ... n=20 success=20 status_hist=1:20 frame_id_monotonic=yes` :1575 / :3110 / :2276; `metrics end ok=yes captures=51 success=51` :1651 / :3186 / :2352; 0 `ok=no`, no Lua error | none |
| Step 5 MNIST demo, boots 1-3 | PASS | n/a | all seven expected lines: boot-01:1669, 1672, 1679, 1684, 1689, 1703, 1706; boot-02:3204, 3207, 3214, 3219, 3224, 3238, 3241; boot-03:2370, 2373, 2380, 2385, 2390, 2404, 2407; no fail-list line | none |
| `steps` cell (3/3 boots, every step) | **FAIL** | **data** | step 3, above | as step 3 |
| `restore` cell | PASS | n/a | `before-check.txt` and `after-check.txt` identical (BootCurrent 0001 in both, no BootNext line, only `Boot000D* SLM-OS NVMe`); `before-loop-status.txt` and `after-loop-status.txt` identical, `loop: not armed`, no `present` lines; `loop-disarm.txt`; `esp-03-session-clear.txt` (`deleted Boot000E`) | none |
| Evidence provenance of the shell steps (applies to every step row) | accepted, with a caveat | method/evidence | `boot-0N-shell.txt` is not a capture file: see below | The owner should re-extract the `serial_send` results from the transcript by tool-use id and compare with `boot-0N-shell.txt`; a critic cannot (transcripts are off limits) |

## Recomputed observations

**Checklist timing.** 79dac905 committed 2026-12-02 23:12:45 -0800
(07:12:45Z); `git diff --stat 79dac905 HEAD -- checklist.md` is empty, so
no row changed. First capture 11:20Z. The checklist precedes the run.

**Image and method.** `esp-02-session.txt` prints
`esp: EFI/SLMOS/SESSION.efi sha256=d4f4b91589f93531` (a 16-digit prefix of
the stated sha, which is all the script prints). All three banners carry
the production build stamp 20261203065925, which PROVENANCE.md gives as
unique to `production.bin`. Each boot log shows the stated path: boot 1
SD Linux `reboot: Restarting system` (boot-01:12), UEFI banner (:855),
SLM-OS; boots 2 and 3 firmware, `L4TLauncher: Attempting Direct Boot`
(boot-02:1036, boot-03:202), SD Linux, `reboot: Restarting system`
(:1547 / :713), a second UEFI banner (:2390 / :1556), SLM-OS. So all three
are warm resets from SD Linux, as allowed. `prerelocated flag: 2` on all.

**Boot log warnings.** Two `[WARN]` lines per boot, the same on all three
(pcie-c8 `rc=-35` :1250 / :2785 / :1951 and rtl8168 :1307 / :2842 / :2008).
No `[ERROR]`, `[FAIL]`, PANIC, `Unhandled`, `left unpowered` or `wedged`
in any file. Matches the builder's table.

**Step counts.** My counts agree with every row and line number in
`tables.md`. I found no difference.

**Step 2 extra line.** Each first `csidiag` has one garbled RCE firmware
line (`WARNING: core/hsp/hs[...` :1457 / :2992 / :2158). It is not on the
fail list and the capture succeeded; recorded only.

**Step 3.** The frames are different frames: `sof_ts` 0x16ae000e20 vs
0x1bfe2ac4e0 (boot 1), 0x12cf035b60 vs 0x1758ca8d40 (boot 2),
0x11402eea40 vs 0x149e74d480 (boot 3). The checklist cited
`shell_sys.c` 13196-13199, a comment that says frame_id increments on
back-to-back runs; the observed behaviour is a restream and a counter that
starts again at 2. That explains the result but the expected item was
written before the run and is not met, so the step fails as written.

**Boot 3 capture.** The to-prompt capture starts at the OP-TEE stage
(boot-03:1-3), not at MB1; the builder reports a failed first
`serial_capture` whose error is not in the raw directory. The whole
SLM-OS boot is in the file, so no step depends on the missing part. It is
an evidence gap for the power-up tally only (firmware output "from the UEFI
banner on").

## Provenance of the shell output

- `boot-0N-to-prompt.txt` looks like a direct `serial_capture` result
  (labctl header `[Captured N lines in T s, pattern '...' matched]`, raw
  bytes at the start).
- `boot-0N-shell.txt` is, by the builder's own description, **extracted
  from the agent transcript**, with a builder-written `### serial_send at
  ...` header per block. It is a copy of tool results, not a file written
  by the capture. `boot-01-shell.txt` has mtime 11:32:55Z, nine minutes
  after boot 1's last send (11:23:38Z) and after boot 1 was power-cycled
  (11:25:26Z); boot 2's and boot 3's files were both written at 11:36:45Z.
  So none was written as the sends happened.
- `boot-0N.txt` is exactly `to-prompt` + `shell` (`cmp` identical, 3 of 3).
- Checks I could make without the transcript, all consistent with
  unedited tool output:
  - each block's labctl line count equals the lines present (5, 27, 39,
    13, 146, 61 on every boot; the 39-line block holds one bare CR);
  - the RCE timestamps are nanoseconds (eof - sof = 23.28 ms) and rise
    through each boot, and their differences equal the differences of the
    header times within 0.3 s (boot 1 step 2 to 3: 22.8 s vs 23.0 s; boot 2:
    19.5 s vs 19.8 s; boot 3: 14.5 s vs 14.7 s);
  - the reset instants they imply (11:20:18Z, 11:29:58Z, 11:34:38Z) fit
    `power-ups.tsv` and the Linux uptimes at reboot;
  - per-boot values differ where they should (HELLO cookie 0xa75b4b vs
    0xaf9c1d, timestamps, `wall_us`, Bayer histograms) and are equal where
    they are fixed;
  - each first `csidiag` shows RCE transaction ids starting at `tx=0x1`
    and `channel_id=0`, and the demo's `model_id=1` follows exactly one
    earlier model load, so there is no sign of an earlier, unreported
    camera run in any boot.
- One inconsistency: each block header says `capture_until='slmos>'` but
  labctl's own line reads `pattern 'None' matched`. Either `serial_send`
  always prints `None`, or the pattern was not passed. Every block ends at
  `slmos>`, so no step is affected.
- Judgment: acceptable as evidence for this round, because a
  `serial_send` result exists only in the caller's transcript and the
  internal checks above hold. It is weaker than a capture file, and I
  cannot confirm that "every confirmed send" is every send. The fix is in
  the table.
