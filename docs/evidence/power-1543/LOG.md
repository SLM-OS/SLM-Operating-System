# #1543 power measurement: log

Times are UTC. Deviations from [`METHOD.md`](METHOD.md) and events that touch
the evidence.

- **2026-12-21, pilot.** One Linux cold boot (cycle 0) was run to test the
  scripts. It is not counted.
- **2026-12-22, "after" image.** Cycles 1 and 2 ran 9f0aa24d, a local merge of
  the three branches made before #1658 and #1662 were on `main`. Its tree is
  that of 30db5644. Cycles 3 to 5 ran 977a5d31, whose tree (`fe27d3c8`) is that
  of `main` 21e7ae20, the merge of #1662. The two trees differ in one file,
  `kernel/tests/test_scheduler.c` (#1670): test code that is linked into the
  image and does not run in these measurements.
- **2026-12-22, "before" image.** 38222948 is `main` before the first #1543
  change. The commits other than #1543's that reached `main` later (#1655,
  #1656, #1654, #1670) changed only tests and docs.
- **2026-12-22, cycles interrupted.** Between cycles 2 and 3 the board ran
  #1662's 10-boot series and a `JETSON_HW_TICK=OFF` boot (04:00 to 04:56).
- **2026-12-22 04:37, a power-on that was not sent.** In boot 6 of #1662's
  series labctl's `power_on` timed out at the smart plug ("the switch command
  was not sent"). The meter read 0.0 W and the console stayed silent, so the
  board had not started. The next `power_on` worked, and that boot is boot 6.
- **2026-12-22, #1662's series was restarted.** Nine boots of 9f0aa24d passed
  before `main` moved to #1670. That change is linked into the board image, so
  the ten boots were run again on 977a5d31. The nine logs are not kept here.
- **2026-12-22, three windows below 90 % meter coverage, redone.** With all
  five cycles run, the analysis rejected cycle 1's Ollama idle window before the
  decode (87 %) and Ollama decode window (89 %), and cycle 5's "before" idle
  window at the prompt (89 %): the meter had gaps over 2 s there. `METHOD.md`
  asks for such windows to be redone. Each was redone by running its whole boot
  sequence again on a new cold boot, after cycle 5: SD Linux from 06:28 and the
  "before" image from 06:41. Only the rejected windows were replaced in
  `raw/windows.jsonl` (marked `void` and `redo`), plus cycle 1's Ollama idle
  window after the decode, because the idle-subtracted figure needs both idle
  windows of the same boot as the decode. The other windows of the two repeat
  boots are not counted; they are in `raw/redo-1/` and `raw/redo-5/`, and lie
  within 0.15 W and 0.4 % (energy per token) of the counted means. The
  figures of the other windows were known when the repeat was run.
- **2026-12-22, checks after the measurements.** After the windows of each
  "after" boot, the board was asked for its build, the clock-gating read-back
  (166 of 166 registers match), the mean GPU-wait pause (15.4 to 15.5 µs) and
  `slm outcheck` (identical on all five): `raw/after-checks.jsonl`.
- **2026-12-22, end state.** The session image and its boot entry were removed
  and the 25W power mode, in which the board was found and which the first Linux
  boot had changed, restored; `jetson-uefi-deploy.sh --check` printed the
  same as before the first boot.
- **2026-12-22, the first "25W" idle windows were not in the 25W mode; measured
  again.** The review of PR #1671 found this. The mode that `nvpmodel` sets
  survives a power cycle, and the Linux part of a cycle ends in MAXN_SUPER, so
  every counted Linux boot started in MAXN_SUPER, not in 25W; D1's script only
  printed the mode. The first idle window of each cycle was therefore MAXN_SUPER
  without `jetson_clocks` (dynamic clocks), and it started about 20 s after SD
  Linux answered, not 90 s. Those windows are kept in `raw/windows.jsonl` under
  the label `linux-maxn-dynamic/idle-login` (renamed; the `state-linux-*.txt`
  files keep the old heading `linux-25w`) and no figure in the docs uses them.
  The later windows of each cycle set MAXN_SUPER and `jetson_clocks` themselves
  and are not affected. The 25W idle was measured on five new cold boots of SD
  Linux after the end of the cycles, from 07:01, not interleaved with them:
  `run_1543.py linux25` stops unless the board reports 25W on a fresh boot, and
  waits 90 s. The result is 7.75 W; the relabelled windows gave 7.87 W. State
  files: `raw/redo-25w/`. Nothing on the board was changed for these boots.
