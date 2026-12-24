# Does the decode slow down from request 7 on? (pi-5-1) Written 2026-12-23 PST, before the first boot

Found in the shared series: on image F the 7th decode is 15 to 40 ms slower than the boot's fastest, 10 of 10 boots;
on plain main (O) 2 to 5 ms, 3 boots. #1828, #1695 and #1812 do not merge before this is explained (team-lead).

## Images (hashes in SERIES-IMAGES.txt and one.out)

F be7ffb51 (5ee6eedaf), O 845a2908 (d146e32f5): the ones of the series. For the split, each d146e32f5 + one branch, same
529,920-byte operator library: P1693 (e45ac67bb), P1695 (b06ecdb2b), P1812 (355b93539).

## Run

Order O, F, F, O. Each boot: at least 60 s without power, card hash checked, cold boot, boot check, upload, then
`drift_run.py <ip> <log>` with the console captured from before its start to the "Unmounted" line of its `shutdown`,
written to a file before the next boot. About 9 minutes per boot.

1. Prelude as in the series: status verbs, `bench context`, `bench ipc` same and cross, ten each.
2. 25 requests, prompt, pauses and settings as in the series.
3. Then two requests each: after `slm close` and a new `slm launch`; after a new telnet connection; after 60 s idle.
4. `mem`, `mem buddy`, `thermal` at the start, after 7, after 25, after the idle minute, at the end. Largest free block =
   highest order with blocks in `mem buddy` (console). `thermal` gives temperature, throttle word and clock. Pi 5 has no
   verb for the clock during a prompt; `thermal` shows it between prompts only.
5. Last, the address of the weights (GGUF magic).

New against the series, on both images alike: `poke` without arguments after each request (one usage line on the
console as a marker), and the readings after request 7, which lengthen that one pause.

## Evaluation (`drift_eval.py`), rule fixed now

- From each decode the milliseconds of the slow-reply lines printed during it are taken off, line by line. Lines of a
  request that fell into its first token (first token later than the boot's earliest by 101 ms each) stay out.
- Base of a boot: median of requests 1 to 5. **A request is slow from more than 10 ms above it.** Source of the 10 ms:
  the 21 requests of the three O boots lie at most 6 ms above their boot's fastest, the 7th of the ten F boots at least 15.
- **Drift:** 10 or more of requests 7 to 25 are slow. **No drift:** 3 or fewer. Between: unclear, report.
- **Grows:** the mean of 20 to 25 is more than 10 ms above the mean of 7 to 12.
- A boot without a complete capture, or with a throttle word other than 0x0, gives no result: report.

| F, F | O, O | Then |
|---|---|---|
| drift twice | none twice | one boot each of P1693, P1695, P1812; a second boot of the one that drifts. If none drifts: it takes two of them together, report |
| none twice | none twice | the 7th alone was slow, or the pause after request 7 ended it: report, one F boot without that pause |
| drift | drift | main has it too, only later: not a reason against the three PRs, own issue |
| anything mixed | | report before any further boot |

## Known before the run

- **Not uptime.** F2 ran its requests at 395 to 423 s after boot, the other nine at 221 to 286 s; all slowed at the 7th.
  So it follows requests, or time under load (about 30 s). In F1 and F10 the 6th was already 8 ms slower; only these two
  boots ran `lua -e` before.
- **Not temperature alone:** F8 (46.0 C at the end) slowed, O2 (46.6 C) did not.
- **The Rust heap is at 0xe0000000 on both images**, 256 MB in the fourth GB, whose mapping (2 MB blocks) no branch
  changes. KV cache and every decode buffer (`ForwardScratch`) are in it.
- F's PMM starts one page later (0x2c61000 against 0x2c60000).
- Part 1 images on pi-5-2, 7 boots: nothing at the 7th request.

## Candidates, none assumed

| Candidate | For and against, from the code | What the run would show |
|---|---|---|
| A decode buffer lands elsewhere after some requests | `ForwardScratch` is allocated anew per prompt from the Rust heap; `slm reset` keeps the KV cache and frees nothing. No branch changes that code or the heap's address, so O should move alike. Would fit "F faster, then level with O" | a step that does not grow; `slm close` and launch changes or removes it; heap "Used" differs between the readings |
| Smaller mappings since part 1 | Heap: unchanged. Weights: 2 MB instead of 1 GB blocks if they lie in the first GB. 4 KB pages only for 0x2c61000 to 0x2e00000 behind the image, where small PMM blocks (stacks, session memory) can lie. A mapping alone is the same for request 1 and 7 | alone: no drift at all. With a placement change: step, and only P1693 |
| Memory not returned per request | #1695 changes Lua slots only, part 1 removes unused loader code | free pages or heap "Used" fall from reading to reading; growth |
| More work per tick or poll | #1695: `net_poll()` calls `lua_slm_poll_closed_sessions()`, which returns at once while no Lua runs. #1812: only `el0_irq` and `el0_fiq`; decode and network run as kernel tasks, so the new call never runs here (its larger code can still move other code) | from request 1 on, not from the 7th; P1695 only |
| Something kept per shell session or connection | #1695 touches `shell_session.c` (sleep, close) | gone after the new connection |
| Clock or voltage lowered by the firmware under load | same firmware on both; F decodes 0.7 % faster, so its load is slightly higher. pi-5-1 has a 15 W supply. An earlier boot on pi-5-2 slowed by 60 to 120 ms at 81.7 C | gone after 60 s idle, not after relaunch or a new connection; maybe a throttle word; O drifts later |
| Code or data placement (cache sets) | .text 0x320 shorter, .bss 0x400 longer; fits "F faster" | constant from request 1; explains no drift by itself |

## Layout of the five images (nm, readelf; all with the same operator library, sha256 3497545e...)

| | F | O | P1693 | P1695 | P1812 |
|---|---|---|---|---|---|
| End of .text | 0x33c6e8 | 0x33ca08 | 0x33bea8 | 0x33d248 | 0x33ca08 |
| .data | 0x8a7000 | 0x8a7000 | 0x8a7000 | **0x8a8000** | 0x8a7000 |
| .bss start | 0x8d0000 | same | same | same | same |
| End of .bss | 0x2c5c200 | 0x2c5be00 | 0x2c5be00 | 0x2c5c200 | 0x2c5be00 |
| PMM starts | 0x2c61000 | 0x2c60000 | 0x2c60000 | 0x2c61000 | 0x2c60000 |

The later PMM start of F comes from #1695. P1695 has .data one page later than F and O: if only P1695 is odd, that is
a second possible reason beside its code. `preempt_el0_irq_exit` (#1812) is called from two places, both in the EL0
interrupt and FIQ entries.

## Team-lead's additions, before the first boot

- 4 to 9 slow requests of 7 to 25 is a third result, "unclear": report it, like a mixed result.
- F drifts twice and O not at all: go straight on with one boot each of P1693, P1695, P1812. If one shows it: one repeat
  of that image and one more O, then report. This replaces the first row of the table above. **At most 10 boots in all.**
- Two images showing it, or none, is a mixed result: report.
- First O boot: check the marker (`poke` without arguments) and the evaluation by hand before the second boot.
- Board: custody and fingerprint first; the owner's files go back with equal hashes: `kernel_2712.img` 69e8db94,
  `slmstore/files.lfs` 15527759 (set aside by renaming, never read), `config.txt` 97646aac. 2 threads. One console command at a time.
  Any throttle word other than 0x0 is reported. At least 20 s off is required; this run keeps its 60 s.

## New power supplies (owner's rules, written before the first boot; they replace what differs above)

The owner swapped the supplies of the Pi 5 boards on 2026-12-24 at about 04:40 UTC, boards idle. The series on pi-5-1
(01:35 to 03:43 UTC) and T1 on pi-5-2 ran on the old ones. This run is on the new one. "15 W supply" above is the old
one: generic 5 V / 3 A USB-C chargers on both boards. The plan of 2026-12-22 was the official 27 W supply for both; the
report of the swap does not say which supplies were fitted. 2 threads stay.

- **Boot 0, check boot, image O, not measured and not one of the 10:** prompt reached, `thermal`, one decode, `thermal`.
  The throttle word must be 0x0 both times, the bits for "since boot" included. Otherwise stop and report.
- **F is compared only with O of this run.** The series' 3686 and 3660 ms are not used, nor any wall power or energy
  figure from before the swap.
- If O's decode is not the series' 3686 to 3687 ms: plain main is then already rerun here. Report it, blame no code.
- **Neither F nor O drifts:** not an explanation. Two more F boots, then stop and report "not reproduced since the
  swap", with the old supply as a candidate, not a proven cause. This replaces the row "none twice | none twice".
- The swap and its time go into the log of every boot and into the evidence.
- **Start temperature (team-lead):** the first reading of the 13 series boots was 34.5 to 38.3 C, median 37.2. If the check boot starts
  more than 3 C above that (from 41 C on), leave the board off for ten minutes more.
- **Card files with other hashes:** read the custody record first. Explained by a declared change: go on, note it, put those
  files back. Not explained: stop and report.

## The card as the #1170 session leaves it (team-lead, 2026-12-24). Replaces "the owner's files go back"

- **Slot:** after that session's five cold boots, before its heat run. On team-lead's go, after its release.
- **Four files are protected:** `kernel_2712.img` (its test image), `slmstore/files.lfs` (its 160 MB store),
  `kernel_2712.img.prev` and `slmstore/files-orig-1633.lfs` (the board's originals). Plus `config.txt`.
  Hash all five on the card (board off) before and after; before = its release fingerprint. Files not in the
  fingerprint: hash them anyway and note it. A difference: custody record first, report if unexplained.
- **Replaces line 89 f. above** (the owner's hashes there apply to the two originals now under other names).
- **Its state goes back at the end,** not the owner's original one.

| Step | One `sdwire_update` each |
|---|---|
| Before | `sdwire_ls` recursive: no name with `review2` may exist (labctl refuses a rename onto an existing name; a copy overwrites without a word). Space: partition size minus the sizes listed must hold one image (9 MB) and a new store (32 MB) with 20 MB to spare |
| 1 | copy O as `kernel.review2-new`; rename `kernel_2712.img` to `kernel_2712.img.review2`, `slmstore/files.lfs` to `slmstore/files.lfs.review2`, then `kernel.review2-new` to `kernel_2712.img` |
| Other image | only while `kernel_2712.img.review2` is listed: copy it straight onto `kernel_2712.img` (overwrites my own image only); hash |
| End | check with `ls` that both `.review2` files are there; rename my image to `kernel.review2-out` and my store to `slmstore/files.review2-out`, rename both `.review2` files back, delete the two `review2-out` files; hash all five; no `review2` name left |

`copies` run before `renames`, `deletes` last. Never delete a file that was not made by this run. The original `kernel_2712.img` is moved away before anything takes its name.

**Who writes a `.prev`:** nobody by itself. `sdwire_update` does only what its arguments say (read in labctl's source); `.prev` is
the deploy skill's own convention, not used here. In SLM-OS only `kernel stage`, `activate`, `promote` and `rollback` write
kernel files, under `.old` and `tryboot`, and the run uses `kernel status` only. The store code opens and renames only its
own fixed names (`files.lfs`, `files.new`, and the old `.bak`, `.tmp`, `.delta` ones), so no `.review2` or `files-orig-1633.lfs`.

**Power strip with network dropouts (15 to 37 s):** after `power_off`, `power_read` until `outlet_on` is false and 0 W; the 60 s
count from that reading. After `power_on`, `power_read` shows the outlet on. At the prompt `uptime` must fit the time since
`power_on`: a longer one means the board was never off, and the boot doesn't count. A power command with an error is not
sent again before a `power_read`. A refused card read is repeated after 40 s; it changes nothing.

**Expected on this supply,** by that session's statement: throttle word 0x0 at 1 to 4 threads, at most 44.9 C. It calls the
supply a 27 W one; the owner has not said so. The check boot runs all the same.

## Added after O1, F1, F2 and the void O boot, before any boot that tests it (2026-12-24)

Seen: one step of 28 to 40 ms, no growth, on O and F alike, at request 8 or 9. The chip is at 45 to 46 C at request 7.
Relaunch, a new connection and 60 s of idle (chip back at 42.2 C) do not undo it. Free pages and heap stay the same.

**Hypothesis: heat.** The step comes when the board has reached a certain temperature, not after a number of requests;
a guess at the mechanism is the firmware's SDRAM refresh, which it can change with the temperature. The step may
switch back only at a lower temperature than the one at which it came. Test, on O:

1. *Cool again in the same boot.* Requests until 5 in a row are slow; idle until well below; requests again.
   Heat: the first requests after a long idle are fast again, then the step returns. Count or time since boot: stay slow.
2. *Warm without requests.* Load without the model until the chip is above the temperature of the step; then request 1.
   Heat: slow from request 1. Count: fast for the first 7.

Correction to "Seen": this section was written while F2 ran, before its figures were read. F2 then slowed at request 6.
Start temperature and first slow request: O1 36.7 C, 9; F1 37.8 C, 8; F2 38.9 C, 6. The void O boot: 8 (start 36.7 C to be read from its log).

O2: start 37.8 C, slow from request 5. So the start temperature alone does not order the boots (F1 also 37.8 C: 8).
H1 (test 1, O): slow from request 6; after 60 s idle at 39.4 C request 11 was +1 ms, 12 to 14 +5 to +8, then slow
again from 15 on (+15, +37, +40). A count of requests or time since boot is excluded.

Test 2 (`heat2_run.py`, written before its boot): warm the chip with `bench stealing`, no request before.
Heat: request 1 is slow (more than 10 ms above 3687). If it is fast although the chip read 47 C twice: not heat alone.
Memory or core: the 2 MB copy (more than the last cache) and the 4 KB loop, cold, hot and cooled. Memory: only the copy
gets slower. Core clock: both. The benches run at 1500 MHz, the decode at 2400 MHz.

H2 (test 2, O): the condition was not reached. 15 loads of 20 s warmed the chip to 41.6 C at most (they run at 1500 MHz).
All 7 requests were fast. No evidence for or against heat. The 2 MB copy is limited by its loop (750 MB/s, equal to the
nanosecond in 15 runs), so it says nothing about memory; it was also never run in the slow state.

Test 3 (`heat3_run.py`, written before its boot), O:
- Temperature or recent load: in the four drift boots 60 s idle after 27 requests left 42.2 to 43.3 C and the decode
  slow; in H1 60 s idle after 10 requests left 39.4 C and it was fast. Same pause, other temperature. Repeated in one boot:
  after 15 more requests, 60 s idle: slow if still at 42 C or more; 180 s more idle: fast below 40 C.
- Core clock or memory: measured clock during a fast and a slow prompt. Core clock: about 2376 instead of 2400 MHz, and
  every class 1 % slower. Memory: 2400 MHz in both, and the time is added in the classes that read the weights.

## Result (nine boots; stopped there)

H3 (test 3, O): 9 fast requests 3686 to 3689 ms, 21 slow 3725 to 3729. Slow from request 8, chip at 47 to 48 C under load.
After 60 s idle (41.6 C): slow. After 180 s more (38.3 C): fast twice. The prediction named 42 C or more and below 40 C;
41.6 C lies between, so it narrows the return point (39.4 fast, 41.6 slow) and does not count as a hit.
Measured clock 2400.0 MHz in 4 of 4 readings in the fast state, 4 of 4 in the slow state, 4 of 4 fast again.
Per token, slow against fast (0.32 ms of a slow mailbox reply taken off where it fell): matmul-mlp +0.056 ms (+0.7 %),
lm_head +0.036 (+1.6 %), matmul-attn +0.017 (+0.7 %), gqa +0.017 (+1.2 %), rmsnorm and rope +0.000.
Not a uniform 1 %, clock unchanged: against a core clock change, fits slower memory. The SDRAM refresh stays a guess.
Not shown: why the 7th request of the series slowed on F in 10 of 10 and on O in 0 of 3 (old supply).
