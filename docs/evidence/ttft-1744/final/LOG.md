# Log of the final benchmark (#1744)

Times are UTC. Deviations from [`METHOD.md`](METHOD.md) and events that touch the
evidence.

- 2026-12-24: plan and tools committed before the preparation boot. `final_tables.py`
  was tried on the published data and gives the published medians and claims.
- 01:34-01:40, preparation boot (not counted): versions, model files, prompts and the
  client script are the published ones; all four servers started and answered.
- 01:41-02:19, boot 1 (llama.cpp first): complete. The Llama/llama.cpp idle window
  after the load had 87.7 % coverage (two gaps in the plug's readings at 02:04:57 and
  02:05:03) and was repeated on the same boot at 02:17:25.
- 02:19-02:55, boot 2 (Ollama first): the over-current counter `oc3_event_cnt` went
  from 0 to 1 between 02:44:54 and 02:48:48, in the Ollama/Llama energy run. All clock
  and mode read-backs were right. By the rule in `METHOD.md` that runtime's results are
  void and the boot is repeated. Decided at 02:57, before any table with boot 2 was
  made: the repeat (boot 6, the same order) replaces boot 2 **as a whole**, so that
  every figure comes from the same five boots (1, 3, 4, 5, 6). Boot 2's data stay in
  the raw files. The published runs did not record these counters, so whether such an
  event happened in them is unknown.
- 02:56-03:31, boot 3 (llama.cpp first): complete, nothing void.
- 03:32-04:10, boot 4 (Ollama first): complete. The Ollama/Llama energy window had
  86.8 % coverage (a 9.0 s gap at 03:59:19) and was repeated on the same boot at
  04:07:52. Ollama's first token with Llama at 512 tokens was 228.9 ms, against 208 and
  215 ms on boots 1 and 3. Single requests take 5 to 28 ms longer than about 208 ms in
  the published boots as well (`linux-*-llama.ollama.jsonl`), and the median of five
  moves with their number. Nothing is void because of its value.
- 04:10-05:38, boot 5 (llama.cpp first): complete after repeats. From about 04:15 to
  05:21 the lab host's Wi-Fi link was slow (its gateway answered in 0.2 to 7 s;
  normally 3 to 6 ms), and labctl's power readings, which travel over it, had gaps.
  Nine of the twelve windows had less than 90 % coverage. All nine were repeated on
  the same boot from 05:22 on, after a minute with the gateway under 40 ms; the repeats
  have 95 % or more. The speed series are not touched by the link: the client runs on
  the board. The likely cause is given under "Added at 07:52". Two rules were added to
  `METHOD.md` because of it.
- 05:39, first attempt at boot 6: the plug did not answer and labctl did not send the
  switch command, so the board stayed off; nothing was measured. It was powered on at
  05:42.
- 05:42-06:01, boot 6 (Ollama first): void as a whole, the script did not finish. At
  about 05:52 the lab host's traffic moved from Wi-Fi to a wired link with another
  address, and the open ssh session was lost near the end of the first series. The 17
  requests on the board were kept (`partial-6-qwen-ollama.jsonl`). The repeat is boot 8,
  not 7, because the order follows from the number and boot 2's order is wanted
  (Ollama first).
- 06:03-06:38, boot 8 (Ollama first): `oc3_event_cnt` went from 0 to 1 again, this time
  in the llama.cpp/Llama energy run. Handled as boot 2: boot 10 (the same order)
  replaces it as a whole. Written down before boot 10 ran. In both events no request of
  the run took longer than the others, and all clock read-backs were right; the counter
  went up in two of the 12 Llama energy runs so far, and never in a Qwen run.
- Boot 8 drew about 0.24 W more than boots 1 to 5 in every window, idle and under load
  (idle 10.4 instead of 10.2 W), at the same GPU temperature; its energies per token are
  1.1 to 1.5 % higher. Boot 6 already idled at 10.3 W from 05:52. So the step came
  between 05:38 and 05:52, when the plug had dropped out for a moment and the lab host
  was being connected by cable. The cause is unknown. This is no reason to make a boot
  void. If it lasts, the control boot will show it (`METHOD.md`, "The two sides are
  hours apart").
- 06:39-07:14, boot 10 (Ollama first): `oc3_event_cnt` went from 0 to 1 for the third
  time, in the Ollama/Llama energy run. Void by the same rule; boot 12 (the same order)
  replaces it. All its windows had full coverage, and the extra 0.2 to 0.3 W of boot 8
  was there again (idle 10.3 to 10.5 W). The published runs did not record this
  counter, so whether it rose there too is unknown.
- Decided before boot 12 ran: if the counter goes up in boot 12 as well, no further
  boot is run to avoid it, because repeating until it stays at 0 would select boots.
  The lead then decides, and the figures are shown with and without the void boots. They
  are shown both ways in any case.
- 07:15-07:51, boot 12 (Ollama first): complete, all counters 0, all windows covered,
  the extra power still there (idle 10.3 to 10.5 W). The five counted boots are 1, 3, 4,
  5 and 12. The board was left off, SD Linux at 25W, boot order unchanged.

## Added at 07:52, after boot 12's results were known

**The lead's decision on the counter.** Sent while boot 12 ran, and by its own words made
before boot 12's result and without having seen a figure of the void boots. It was read
here at 07:51, when boot 12's results were known. Boot 12 clean: the five are 1, 3, 4,
5 and 12, by the committed rule. (Counter up again: the rule would have been dropped for
Linux and boots 1 to 5 taken.) So the first case holds. In both cases:

- the figures of every complete boot are published, void ones included, and it is stated
  whether a claim changes with the other set (possible only after the SLM-OS boots);
- SLM-OS gets the same treatment of the counter. **A difference between the sides**: no
  code in the SLM-OS kernel reads this counter, so an event there would go unseen.

**Energy runs with an `oc3` event**, repeats included, all eight complete boots:

| Runtime | Llama | Qwen |
|---|---|---|
| Ollama | 2 of 10 (boots 2 and 10) | 0 of 9 |
| llama.cpp | 1 of 9 (boot 8) | 0 of 9 |

The published runs did not record the counter.

**The lab host's network.** The user reports a large incoming upload to the lab host
(about 3.4 MB/s by the lead's measurement) and confirmed its end; the gateway's delay
then fell from 1.1 s to 9 ms. It is the likely cause of the congestion during boot 5, not
a proven one. The cable was plugged in between 04:57 and 05:40; by the lead's report its
link was up at 05:40:12 and went down and up once more after that, which fits the session
lost at 05:52. The power readings come from the same plug as before; only their path to
the host changed. Two other lab sessions report that the power strip lost commands
between about 04:25 and 05:20. The failed switch command at 05:39 is of the same kind;
that this has to do with the rise in power is not shown.

**Coverage of the earlier boots.** Below 90 % and repeated on the same boot: boot 1
llama.cpp/Llama idle-post (87.7 %), boot 4 Ollama/Llama decode (86.8 %). Boot 3 had none.
The host's network is not in the speed figures: the client runs on the board and talks
to the servers over 127.0.0.1.

**How two files were edited.** For commit `a6d5cfb39` this log and
`tools/final_tables.py` were changed with shell writes, not with the Edit tool as the
project asks for tracked files. The content is as intended; later changes to tracked
files use the Edit tool.

## Result of the Linux side

`linux/compare.txt` has every figure beside the published one. 27 of 28 are within the
limits: first tokens within 0.35 %, decode within 0.10 %, energy 0.29 to 0.48 % higher.
One is beyond: Ollama, Llama, 512 tokens, first token 214.9 ms against 210.9 (+1.87 %,
limit 1.5 %). Its single requests lie between 207 and 237 ms in both sets, so a median
of five requests moves by up to 20 ms from boot to boot (208.3, 214.9, 228.9, 208.4 and
228.1 ms). A 1.5 % limit does not resolve this figure.

`linux/compare-with-void.txt` has the same with boots 2, 8 and 10 counted too: 0 of 28
beyond, energy 0.37 to 0.56 % higher.

Of the counted boots only boot 12 was measured after the rise in power, so the median
energies are those of the earlier level. If the rise lasts, the control boot's energies
come out about 1 % above these medians, at the limit, and four more Linux boots are
likely to be needed in the SLM-OS session.

## SLM-OS side

- 10:06, image for all five boots, built by the command of `RUNSHEET.md` from a clean
  checkout of `main` at `429a2dac38e56ed7faaf77fe48da3f856372de32` (with #1811, #1823
  and #1824), after `make kernel-clean`: build 20261224100401, `slmos.bin` 10182144
  bytes, sha256 `a2d0e634503e62f16ea5eba548f0fb792517637923696e86aec9c7530e5b019d`.
- 10:10, check boot (not counted): image sha as built, both models load, both `outcheck`
  results PASS, no `[ERROR]` line.
- 10:14-10:27, boot 1, and 10:30-10:42, boot 2: complete. All 34 clock checks ok, all
  `outcheck` results PASS, no `[ERROR]` line, all energy windows with full coverage, at
  most 0.017 s per request outside the requests. The text of all six prompts is the
  published one.
- 10:43-11:20, control boot (Linux, llama.cpp first): complete, booted in 25W, counters
  0, clocks matched, all windows covered. **Verdict: one of 28 figures is beyond its
  limit**, llama.cpp/Llama energy 0.3865 against 0.3825 J/token, +1.05 % (limit 1 %);
  the other three energies are +0.79 to +0.99 %, first tokens within 1.13 %, decode
  within 0.22 % (`control/verdict.txt`). The rise in power of 05:38 to 05:52 is still
  there (idle 10.3 to 10.4 W).
- So four more Linux boots follow, and the five of this session (the control boot as
  boot 1, then 2 to 5) replace the earlier five for all figures; both sets are
  published. Decided at 11:20, before any of them: the order alternates by the number as
  before (2 and 4 Ollama first), and they take turns with the remaining SLM-OS boots:
  SLM-OS 3, Linux 2, SLM-OS 4, Linux 3, SLM-OS 5, Linux 4, Linux 5. The void rules are
  the same, the counter included, with the limit of three boots replaced for it. A
  replaced boot gets the next free number of its order. The data go to `linux-2/`.
- The first reading of the control boot's power came back averaged, because the spans
  asked for held more than 2000 readings; the same readings were fetched again in
  shorter pieces. No window was repeated.
- 11:21-11:34, SLM-OS boot 3: complete, as boots 1 and 2 (17 clock checks ok, both
  `outcheck` PASS, no `[ERROR]` line, windows covered, at most 0.021 s per request
  outside the requests, text as published).
- 11:35-12:10, Linux boot 2 of the second set (Ollama first): `oc3_event_cnt` went from
  0 to 1 in the Ollama/Llama energy run. Void by the rule, the first of at most three;
  boot 6 (the same order) replaces it, after boot 5. Clocks right, windows covered.
- 12:11-12:25, SLM-OS boot 4: complete, as the boots before (17 clock checks ok, both
  `outcheck` PASS, no `[ERROR]` line, windows covered, at most 0.026 s per request
  outside the requests, text as published).
- 12:26-13:01, Linux boot 3 of the second set (llama.cpp first): `oc3_event_cnt` went
  from 0 to 1 between the last two state records, which enclose the Ollama/Llama energy
  run. Void, the second; boot 7 (the same order) replaces it. Clocks right, windows
  covered.
- 13:02-13:16, SLM-OS boot 5: complete, as the boots before. All five SLM-OS boots
  together: 85 of 85 clock checks ok, 10 of 10 `outcheck` PASS, no `[ERROR]` line, no
  void or repeated window, text of all six prompts the published one in every boot.
- 13:18-13:52, Linux boot 4 of the second set (Ollama first): complete, counters 0,
  clocks matched, windows covered.
- 13:54-14:28, Linux boot 5 of the second set (llama.cpp first): `oc3_event_cnt` went
  from 0 to 1 between the last two state records, which enclose the Ollama/Llama energy
  run. Void, the third; boot 9 (the same order) replaces it. Clocks right, windows
  covered. In this set the counter has gone up in 3 of 5 Ollama/Llama energy runs and in
  none of the 15 others.
- Decided at 14:28, before boots 6, 7 and 9 ran: these three are the last replacements.
  If the counter goes up in one of them, no further Linux boot is run, the remaining
  ones included, and the lead decides which boots count, as in the first set. The
  figures are shown with and without the void boots in any case.
- 14:30-15:04, Linux boot 6 of the second set (Ollama first): complete, counters 0,
  clocks matched, windows covered.
- 15:06-15:16, first start of Linux boot 7: the choice in the UEFI boot menu did not
  take, and the board started its default, SLM-OS, instead of SD Linux. The script found
  no ssh and ended before its first measurement; no result exists
  (`linux-2/session/run-7-not-started.log`). Boot 7 is started again from power-off. This
  start is not one of the three replacements, because it gave nothing to choose from.
- 15:17-15:52, Linux boot 7 of the second set (llama.cpp first): complete, counters 0,
  clocks matched, windows covered.
- 15:53-16:28, Linux boot 9 of the second set (llama.cpp first): complete, counters 0,
  clocks matched, windows covered. The five counted boots of the second set are 1 (the
  control boot), 4, 6, 7 and 9: three with llama.cpp first, two with Ollama first, as in
  the first set. Session slot cleared, boot order unchanged, no BootNext, SD Linux at
  25W, board off.

## Results

`result/linux-2.txt` has the primary comparison: five SLM-OS boots against the five
counted Linux boots of the same session. The three others are the same comparison with
the void boots counted too (`linux-2-with-void.txt`, eight boots), and with the earlier
Linux set without and with its void boots (`linux.txt`, `linux-with-void.txt`). The "NOT
FIVE BOOTS" lines in the two tables with void boots only state that count.

**All four tables give the same verdict on each of the 28 comparisons, so each holds by
the rule in `METHOD.md`:**

- First token: SLM-OS leads in 10 of 12, by 11.2 to 39.4 % in the primary table. It is
  behind llama.cpp on the 66-token Llama prompt (44.0 against 41.4 ms, +6.2 %). Against
  Ollama on that prompt nothing is claimed: 44.0 against 47.6 ms, but SLM-OS + 1 ms is
  4.0 % above the server's own prompt time.
- Decode: SLM-OS leads in 12 of 12, by 34.2 to 38.7 % (Qwen) and 19.0 to 19.6 % (Llama).
- Energy per token: SLM-OS leads in 4 of 4, by 15.6 and 16.1 % (Qwen), 8.4 and 9.1 %
  (Llama).

| SLM-OS, median of five boots | 64/66 tokens | 512 | 2048 | Energy, J/token |
|---|---|---|---|---|
| Qwen, first token, ms | 36.0 | 232.0 | 976.0 | |
| Qwen, decode, tok/s | 62.58 | 61.93 | 58.91 | 0.4403 |
| Llama, first token, ms | 44.0 | 172.0 | 725.0 | |
| Llama, decode, tok/s | 80.15 | 79.31 | 76.33 | 0.3513 |

What to keep in mind with these figures:

- **Ollama's first token on the 512-token Llama prompt varies between boots**: 209.8 ms,
  range 208.6 to 214.8, in the second set, and 214.9 ms, range 208.3 to 228.9, in the
  first. It is quoted with its range. SLM-OS leads against the lowest value too.
- **The counter differs between the sides.** On Linux, boots with an `oc3` event are void
  and were replaced; SLM-OS cannot read the counter, so an event there would go unseen.
  In the second set it rose in 3 of 8 Ollama/Llama energy runs and in none of the 24
  others.
- **Power.** The Linux energy medians of the second set are 0.8 to 1.1 % above the first
  set's. The SLM-OS boots all ran after the rise in power, so the second set is the
  like-for-like comparison; the first set makes the SLM-OS lead smaller. The cause of the
  rise is unknown.
- One llama.cpp/Llama energy value, 0.3909 J/token in boot 7, is 1.1 % above that set's
  median. The boot counts, as nothing is void for its value.
- SLM-OS prints the first token in whole milliseconds; the rule's extra 1 ms covers that.

## Corrections and notes, 2026-12-24, after a review of the results

- **The control boot's energy deviation is +1.03 %, not +1.05 %.** The entry of
  10:43-11:20 and `control/verdict.txt` give +1.05 %, which was calculated from J/token
  rounded to four decimals. From the windows' joules and tokens it is 0.38646 against
  0.38250 J, +1.03 %. In the same way the other three are +0.78, +0.89 and +0.97 % (above:
  +0.79 to +0.99 %), and the second set's Linux energy medians are 0.8 to 1.0 % above the
  first set's (above: 0.8 to 1.1 %). The verdict stays, because the limit is 1 %.
- **The trigger was marginal, and what it led to favours SLM-OS on energy.** With the second
  Linux set its lead is 16.1 and 15.6 % on Qwen and 9.1 and 8.4 % on Llama (against
  llama.cpp and Ollama), with the first 15.5, 14.9, 8.2 and 7.6 %.
- **The times in this log are approximate; the commit times are the reliable ones.** "Decided
  at 02:57" (Linux boot 2 of the first set) was committed at 02:55:05 (`a6d5cfb39`), and
  "Decided at 11:20" (the four more Linux boots) at 11:19:02 (`e08bf99ff`), so the times
  written here are late by up to about two minutes. Both commits came before the boots they decide
  about.
- **The over-current counter** rose in 6 of the 16 complete Linux boots, only in Llama energy
  runs, at 25.6 to 25.9 W. SLM-OS draws 27.7 W in the same runs. An event that SLM-OS cannot
  see is there at least as likely.

## First token at other prompt lengths

By [`METHOD-lengths.md`](METHOD-lengths.md), committed as `b144854e5` at 17:17:48 and pushed
before the first boot. Times are from the tools' records.

- 17:18-17:20: SD Linux started from the boot menu, power mode 25W as booted, image sha256
  `a2d0e634...` checked and staged in the session slot.
- 17:22-17:24, SLM-OS boot 1 (lengths going up); 17:26-17:29, Linux boot 1 (up);
  17:31-17:35, Linux boot 2 (down); 17:37-17:39, SLM-OS boot 2 (down). All four cold, after
  at least 45 s with the outlet off.
- **Nothing void, no repeat, no deviation in what decides a figure.** SLM-OS: 176 of 176
  clock checks ok, 4 of 4 `outcheck` PASS, no `[ERROR]` line. Linux: 176 of 176 state
  records matched, all counters 0. All 1056 requests (528 per side) had the token count of their length.
  Each prompt's four output tokens were the same in every request, on both sides.
- Linux boot 2 staged the image for SLM-OS boot 2 before it shut down, so SD Linux was not
  started once more in between.
- Qwen's first token on SLM-OS was 234 and 985 ms at 512 and 2048 tokens on boot 1 (232 and
  979 on boot 2), against 232 and 975 to 977 ms in the main boots. The GPU time is higher by
  the same amount in every request of the boot. The cause is not known; it is below the
  1.5 % limit.
- 17:40: session slot cleared, boot order as before, no BootNext, SD Linux at 25W, board off
  (`lengths/session/after.txt`).

Result (`lengths/tables.txt`): on Qwen SLM-OS is ahead of llama.cpp at all 22 lengths, on
Llama at 19. On Llama it is behind at 66 tokens (+6.3 %) and 80 (+5.3 %), and at 96 nothing
is claimed.

## Correction, 2026-12-24, after the second review: the rise in power is a Linux finding

This log calls the rise of 05:38 to 05:52 one of the board and, under "Power" above, the
second Linux set "the like-for-like comparison" because SLM-OS ran after the rise. The data
do not support that:

- **SLM-OS's idle power did not rise.** Model loaded, clocks fixed, median over the idle
  windows: 9.24 W (Qwen) and 9.25 W (Llama) on 2026-12-23 with `2f58a9ae`
  (`../../gpu-speed-1488/after/windows.csv`), 9.25 and 9.26 W in the five boots here
  (`slmos/windows.csv`). Under Linux it went from about 10.2 to about 10.4 W
  (`linux/windows.csv`, `linux-2/windows.csv`). That the newer build idles lower by just
  that amount is possible but not shown.
- SLM-OS's power while decoding is 0.16 and 0.21 W higher than on 2026-12-23. The time between
  requests, spent near idle power (about 18 W lower), is shorter now: 0.015 instead of 0.059 s
  per request on Qwen and 0.017 instead of 0.042 s on Llama (medians from the two
  `raw/windows.jsonl`). That accounts for about 0.19 and 0.14 W, so this is no evidence of the
  rise.
- So the rise may be part of SLM-OS's energy lead. The second set stays the primary one
  because `METHOD.md`'s rule, written beforehand, says so and because it was measured in the
  same session, not because it is like for like.
- SLM-OS's energy per token against the three Linux measurements (llama.cpp / Ollama):

| Linux measured | Qwen | Llama |
|---|---|---|
| Second set, 2026-12-24, after the rise | -16.1 / -15.6 % | -9.1 / -8.4 % |
| First set, 2026-12-24, four of five boots before it | -15.5 / -14.9 % | -8.2 / -7.6 % |
| 2026-12-22 (`../../gpu-speed-1488/baseline/`) | -15.1 / -14.6 % | -7.9 / -7.3 % |

All are beyond the 1 % limit, so the verdicts stand.
