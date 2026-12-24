# Log

Times in UTC, 2026-12-24.

- 10:03 pi-5-2 off (0.0 W). Hashes on `p1` as in the last release: `kernel_2712.img` 26495c0b, `slmstore/files.lfs`
  ae91ec8f, `config.txt` b72050f2, `armstub8-2712.bin` d9fdf67d; `autoboot.txt.disabled` present, 65 bytes.
- 10:07 `p1`: `autoboot.txt.disabled` renamed to `autoboot.txt`, so a power-on boots Pi OS.
- 10:07:21 power on, Pi OS boot l1 (order 4 1 3). First use of the board after at least 7 minutes off, so not the fixed off time.
  Cold boot shown by the uptime: booted at 10:07:37. Build `1579b0254`, model hash and no other llama process checked.
- 10:09:32 to 10:10:47 idle window with the model loaded: 2.634 W, coverage 1.0. 36.7 °C after it, so the board was brought to
  40.0 °C with three short prompts (10:11:23), as the method says.
- 10:11:25 heat phase: 55 °C passed after two prompts, 6.7 s. Warm-up with 4 threads: 17 prompts.
- **10:12:28 stopped by the throttle rule: word `0x80000` at 81.8 °C**, before the counted window. Bit 19: the soft temperature limit
  was reached since boot. No under-voltage bit, no "throttled" or "clock capped" bit. The clock read 2400 MHz at
  every reading. Linux lists no fan for this board (`llama/l1-after-stop.txt`: no fan speed or fan control under `hwmon`).
- **No window of boot l1 counts, and there is no result.** 1 and 3 threads did not run.
- 10:12:53 own server stopped by its process id, clean `systemctl poweroff`; 10:13:13 outlet off, 0.0 W at 10:13:31. No command of the
  power strip was lost.
- 10:13:23 `p1`: `autoboot.txt` renamed back to `autoboot.txt.disabled`. The four hashes are the same as at the start. Board left off.

## METHOD.md amended, before any counted boot

**Cooling from here on, until noted otherwise: pi-5-2, bare chip: no heatsink, no fan; 27 W supply.** The same held for
boot l1. Source: the owner, 2026-12-24.

| Change | Reason |
|---|---|
| 1 and 2 threads now; 3 and 4 wait for an active cooler | owner's decision after boot l1 |
| Order fixed, 1 then 2 | the "since boot" bits of the throttle word must not reach the 1-thread window |
| No heating with 4 threads; each setting heats itself, at least 60 s and up to 300 s, to 55 °C | 4 threads reach the limit |
| Readings also inside the counted window, about every 20 s, and around every idle window | owner: temperature and flags throughout |
| Any throttle bit discards the run; rules for replacement boots | owner's decision |
| A void window is repeated at once instead of after the last setting | after 2 threads it could no longer be trusted |
| Start band 40 to 44 °C confirmed by an idle probe | SLM-OS might have idled warmer than Pi OS |

The changed tools were run against a stand-in for the board (a stub server and stub commands) before the first boot: normal
run, throttle bit at 2 threads, 55 °C not reached, step in a window.

## Idle probe of SLM-OS (boot s0, not counted)

- 11:57 to 11:58 `p1`: `kernel_2712.img` and `slmstore/files.lfs` renamed aside. In their place the image of commit 43fa93b58
  (f451dae7) and the 160 MB test store (aa0af476). The kernel on the card is too old for the `thermal` command.
- **This is not the final image:** #1828 and #1812 come after it. The start temperature is checked on every counted SLM-OS
  boot anyway.
- 11:58:56 power on. SmolLM2 loaded, launched with 1 thread at 12:00:01, no prompt. A reading every 30 s, word 0x0 at all of them,
  clock 1500 MHz.
- **37.2 °C 95 s after the launch, 43.9 °C settled** (mean of 12:07:31 to 12:10:31; 43.3 to 44.4 °C). The rise over the last 3
  minutes was 0.5 °C, the limit of the rule. The reading moves in steps of about 0.5 °C. 44.4 °C once more at 12:13.
- Idle power over the same 3 minutes: 2.98 W, coverage 1.0.
- 12:13 `shutdown`, "Powering off", outlet off. Both originals renamed back, test files deleted, the four hashes as at the start.
- 12:14 `p1`: `autoboot.txt.disabled` renamed to `autoboot.txt` for Pi OS.

## llama.cpp, counted boots

- About 12:23, during boot c1 and before any power figure was read: the rule for low coverage changed in METHOD.md. The old text
  asked for a repeat like a void window's, which is no longer possible once the next setting has run.
- **c1**, 12:14:46 power on, 1 then 2 threads, word 0x0 throughout. 1 thread: up to 65.3 °C, counts.
- **c1, 2 threads: discarded, the first of this side.** Up to 80.1 °C. Decode took 3596 to 3600 ms for requests 1 to 12, then 3604,
  3610, 3612, 3626, 3676 and 3678 ms. The clock read 2400 MHz between the prompts and no throttle bit was set. The cause is
  unproven.
- **About 12:31, method changed after c1's data had been seen:** throttling rule (b) in METHOD.md. Reason: the owner wants runs
  discarded where throttling appears, and a run that slows down at 80 °C fits that, with or without a bit. Under the old
  rule c1 would have counted at 2 threads with 70.65 tok/s and 0.1187 J/token. Boot c2 was in its first idle window at that
  time, with nothing of it evaluated.
- **c2**, 12:29:00 power on, 1 then 2 threads, word 0x0 throughout. 1 thread: up to 65.3 °C, counts.
- **c2, 2 threads: discarded, the second of this side.** Request 13 took 3649 ms and 14 to 18 took 3688 to 3690 ms, against a median of 3594 ms in the
  first half (up to 2.7 % slower), with 78.5 to 79.6 °C at the readings around them and no bit set. **2 threads therefore stop and wait for
  the cooler on both sides.** From c3 on the boots have 1 thread only.
- c2's driver had been started before rule (b) existed. It saw a step in the window and began the repeat `t2r`. At 12:43:43
  the shutdown was sent while that repeat was in its heat phase, because the wait for the driver had run out. Nothing was lost:
  under (b) the boot ends without a repeat. No data of `t2r` was fetched.
- **c3** 12:44:49, **c4** 12:53:26, **c5** 13:02:02 power on, 1 thread only, word 0x0 throughout, highest 66.4 °C each. All count.
- Between two boots: clean poweroff over ssh, 1.7 W read at the outlet, outlet off for 50 to 62 s. **Deviation: METHOD.md asks for
  60 to 90 s,** so some of these times were up to 10 s too short (marked as a deviation only in the review of the pull request).
  Uptime was 13 to 14 s at the first login of every boot, so each was a cold start. No silent boot and no lost power command.
- No start temperature had to be adjusted: 41.1 to 43.3 °C at the end of the first idle window. The short time off between boots
  kept the chip warm.
- 13:09:50 `p1`: `autoboot.txt` renamed back to `autoboot.txt.disabled`. The four hashes and the one of
  `autoboot.txt.disabled` are as at the start. Board left off and released.
- **1 thread on llama.cpp is complete (n = 5). 2, 3 and 4 threads are pending until the cooler is fitted.** Figures:
  `llama/summary.txt`, from `tools/summarize.py`.

## SLM-OS half, prepared after the llama.cpp boots

- **Driver `tools/slmos_run.py` written; it has not run yet**, neither on a board nor against a stub. The rules that both
  drivers use are now in `tools/rules.py`, moved out of `pios_run.py`.
- `tools/summarize.py` covers both sides and also gives the pause per prompt. Run again on c1 to c5, it gives the same
  figures and the same two discarded runs as before.
- **The count of late replies was tried on recorded boots before it was fixed.** On the ten boots of
  `../cpu-par-1170/speed-pi-5-2/` the times and the console agree 10 of 10 (3 to 32 late replies per boot). In that trial
  one limit was widened for the first token, because a base from a warm chip had missed one reply in boot b02. On other
  recorded boots the numbers differed in seven of 13: there, some prompts were sent only once or twice, which leaves the smallest
  time unsure. That explanation was not checked for each boot.
- METHOD.md amended for the SLM-OS half: 1 thread only, the reference text, the remaining differences between the drivers, and
  how late replies are counted and compared with the console.
- **Stub test `tools/test_tools.py`** (sha256 505cbece), written after the entry above. The owner ran it on the development host at
  about 20:01, not the agent that wrote it. It runs both drivers unchanged on a virtual clock against a simulated board.
  - Seen, by reading the event files it left (the coordinating agent did this): all 32 driver cases ended as expected. A throttle bit stops
    at setting 1 and at setting 2. Rule (b) stops both drivers (requests 15/16 and 16/17 at 79 to 82 °C). A slowdown on a cool chip ends in "void
    twice". A void window is repeated and the repeat counts. Start temperatures are waited for (40.0 to 44.0 °C). Late replies are counted
    as planted. A wrong text, commit or thread count is refused, and so is a boot that never lost power.
  - **Not seen:** the printed PASS and FAIL lines, and with them the checks on `summarize.py`'s text, the check that both drivers have the
    same limits, and the replay of recorded boots. `summarize.py` works on saved data only, so its figures for the first boot are
    checked by hand before the second one.
  - No driver was changed after the test.

## SLM-OS, counted boots

- Image: main 4e526d56c836afd83d7306c9ab6260386ee077c8, default flags, built by the coordinating agent; sha256
  0ae3e0dfcbe141fdaab830857043d9c763bf2f70883a269545154d262c547731, checked before the copy. Test store: aa0af476, as in the idle probe.
- 20:02 `p1`: the four hashes as at the last release. Both originals renamed aside, image and store copied, all hashes checked.
  Cooling as before: bare chip, 27 W supply.
- **k1** 20:03:44 power on, uptime 13 s at the first login, word 0x0 throughout, highest 63.6 °C. The start temperature had to be raised
  from 39.4 °C with one short prompt. The only `[ERROR]` line is the known one of `pcie1` (#1622). Counts.
- **k1 checked by hand before k2**, from the stats lines in `k1-telnet.txt` and the energies in the three power replies, without
  `summarize.py`: decode mean 45.198 tok/s, first token 1412.0 ms, 408.495 J over 2560 tokens = 0.1596 J/token, 0.0767 J/token above
  idle, 35.96 tok/s all-in, 66.1 ms pause per prompt. Late replies: 9 in the heat phase and 7 in the window by the first-token times
  (about 1442 against 1339 ms), 16 lines on the console. First token without them 1341.3 ms. **`summarize.py` gives the same figures.**
- **k2** 20:12:23 power on: **void, no speed measured. The first replacement boot of this side is used.** The driver stopped at 20:21:24:
  46.6 °C, never inside 40 to 44 °C in 300 s of waiting (44.9 to 46.6 °C), without a prompt having run. Word 0x0 throughout, no new
  `[ERROR]` line, idle power 2.99 W.
  - **Operator error: the outlet had been off for only about 19 s** (off by 20:12:04), not the 60 to 90 s of METHOD.md. The driver and the
    power-on had been queued together with the bookkeeping of k1. The outlet read as off and the uptime was 7 s at 20:12:41, so it was still a cold
    start. How much the short off time had to do with the temperature is not known: the board also stayed at that level for
    more than 6 minutes, above the 43.9 °C at which it had settled in the idle probe.
  - **From k3 on the outlet stays off for at least 5 minutes.** METHOD.md allows a longer off time if it is logged. k1, after hours off, came
    up below the band and was warmed with one prompt. The band and all other rules stay as they are.
- **k3** 20:27:05 power on after 5 min 17 s off, uptime 8 s at the first login, word 0x0 throughout, highest 64.7 °C, start 41.6 °C
  without help. Only the known `[ERROR]` line. Counts. **Late replies not confirmed, so no figure "without delays":** 15 by the times, 16
  lines on the console. The 16th line is for tag 0x00030006, the temperature query of a `thermal` command, which is outside every prompt;
  the 15 others are for tag 0x00030046. METHOD.md counts all lines, and the rule is not changed after the fact.
- **k4** 20:40:21 power on after 5 min 14 s off, uptime 8 s at the first login, word 0x0 throughout, highest 65.3 °C, start 41.6 °C
  without help. Only the known `[ERROR]` line. Late replies confirmed, 10 and 10. Counts.
- **k5** 20:53:32 power on after 5 min 12 s off, uptime 8 s at the first login, word 0x0 throughout, start 42.2 °C without help. Only the
  known `[ERROR]` line. Late replies confirmed, 13 and 13. Counts.
- **k6** 21:06:42 power on after 5 min 9 s off, uptime 9 s at the first login, word 0x0 throughout, start 41.1 °C without help. It replaces
  k2. Only the known `[ERROR]` line. Late replies confirmed, 36 and 36, the most of all boots. Counts.
  **It counts only because METHOD.md takes confirmed late replies off before it looks for a step:** 2 of the first
  five decodes in the window had some, and 3 of the last five, which moves the second median. On the times as measured the two halves differ by 3.5 %, over the 0.5 % limit. Without
  the late replies there is no step.
- No silent boot and no lost power command in the six boots. Shutdown by `shutdown` over telnet each time, then the outlet off.
- 21:15 `p1`: both originals renamed back, both test files deleted. The four hashes and the one of `autoboot.txt.disabled` are as at the
  start. Board left off and released.
- **1 thread on SLM-OS is complete (n = 5: k1, k3, k4, k5, k6).** Figures: `slmos/summary.txt`. The two sides under the rule for a
  difference: `comparison.txt`, from `tools/compare.py`. That tool was written after the data was seen; the rule it applies was not
  changed. It calculates Welch's p itself, because the host's scipy does not load. Checked against two values of the t table (0.05 and
  0.01 at 8 degrees of freedom).
- **The decode difference is close to the 3 % limit and depends on the late replies:** 3.4 % as measured, a difference by the rule;
  2.7 % without the delays (n = 4), no difference shown.
