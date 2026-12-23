# Clock governor (#39) power measurement: log

Times are UTC. Deviations from [`METHOD.md`](METHOD.md) and events that touch
the evidence.

- **2026-12-23, images.** "Before" is `main` 75359df4, the last commit without the
  clock governor. "After" is af7d7d1a, the head of #1714; its tree is that of
  `main` bf4ad37a, the merge of #1714.
- **2026-12-23 02:47, the power meter stopped answering for about 3 minutes.** In
  cycle 1's Linux boot the readings have gaps of up to 49 s between 02:47:09 and
  02:50. Two windows are below 90 % coverage: Ollama in the 25W mode, decode
  (28 %) and the idle window after it (3 %).
- **2026-12-23 03:09, a second burst of meter gaps** (up to 14 s each, 03:09:42 to
  03:11:50). Cycle 1's "before" idle window after the decode has 32 % coverage.
  Nothing in these runs coincides with either burst; the cause is not known.
- **2026-12-23 03:25, a third burst** (gaps of 9 to 16 s, 03:25:36 to 03:26:35).
  Cycle 1's idle window after the fixed-mode decode has 11 % coverage. Both Jetsons
  are on one power strip, and another task sampled jetson-nano-2 at the same time.
  During the first burst the strip also did not answer that task's power commands,
  so the strip, not the board, stopped answering.
- **2026-12-23 04:24, `main` had moved.** #1681 and #1715 were merged during the cycles;
  #1715 makes prompts faster on the Jetson. The images stay 75359df4 and af7d7d1a
  for all five cycles, so times to first token here are those of these commits,
  not of the present `main`.
- **2026-12-23 06:03:49, the only watched outlet on the strip.** The session that
  measured on jetson-nano-2 (outlet 1 of the same strip) stopped its watch then.
  labctl's stated rate for this outlet went from about 1.55 to 2.9 a second (the
  counted windows hold 1.8 and 2.4 readings a second on average), and none of the
  next 16 minutes had a gap over 2 s.
- **2026-12-23 06:28, one more gap** of 4.9 s, in cycle 5's llama.cpp decode window
  at matched clocks (coverage 92 %, so it counts). Sampling both boards at once
  therefore doesn't explain every gap.
- **2026-12-23 06:38, rule for the repeats, written before any of them ran.** Cycle 1
  has four windows below 90 % coverage. The idle-subtracted energy needs the
  decode window and both idle windows around it from one boot, so the unit of a
  repeat is such a group of three: Ollama in the 25W mode, "before", and "after"
  in fixed mode. Each is repeated on a new cold boot, and its three windows
  replace cycle 1's (marked `void` and `redo` in `raw/windows.jsonl`), whatever
  they show. The other windows of the repeat boots do not count.
- **2026-12-23 07:09, one more window below the limit.** Cycle 5's "after" idle window without a
  model has 89.1 % coverage. It stands alone, so only it is repeated: by the same
  window of the "after" repeat boot, which starts after this entry.
- **2026-12-23 06:47 to 07:35, the repeats.** Ollama in the 25W mode at 06:49
  (the Linux boot of cycle 5's image change), "after" in fixed mode and cycle 5's
  idle window at 07:12, "before" at 07:28. All ten windows have at least 90 %
  coverage. The repeat boots' other windows are marked `void`. No boot failed.
- **2026-12-23 06:31 and 06:57, two more meter gaps** of 13.1 s and 6.6 s after the
  other task had stopped its watch. The second is the cause of the 89.1 % above.
- **Order of the entries.** The entries were written during the session, except
  "the repeats", "two more meter gaps" and the ones from here on, which were added
  after it. The folder was first committed after the last
  window, so the git history does not show when each was written; `raw/calls.jsonl`
  has the times of the repeat boots.
- **Check with every covered window.** With the voided windows counted too where
  their coverage is at least 90 % (n = 6 in some rows), every comparison in
  `summary.txt` keeps its result except one: decode speed in the default mode
  against "before" becomes "not shown" (-0.014 tok/s, p = 0.03).
- **Clock readings.** `METHOD.md` says the clocks are read before and after an idle
  window. The idle window without a model has a reading only after it; the
  governor's change counter is the same there (5) on every boot.
