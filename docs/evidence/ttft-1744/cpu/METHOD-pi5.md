# Plan: the CPU path on a Pi 5 (#1744)

Written on 2026-12-23, before any Pi 5 was touched. pi-5-1 only, once, on the PR's final
head. The Pi 5 runs the same tokenizer and decoder; its prompts always make the scratch.

**New power supplies (added on 2026-12-24, before any run).** The Pi 5 supplies were swapped
on 2026-12-24 at about 04:40 UTC. Source: the Review-2 session, which has it from the
owner; not checked here. So:

- Both sides are measured on the new supply. Nothing is compared with a figure from before
  the swap, the published Pi 5 decode speed in `docs/results.md` included; where that figure is
  mentioned, a note says it is from before the swap.
- No wall power or J/token is compared across the swap.
- One cold boot more comes first and is not measured: `thermal` prints the firmware's throttle
  word, for now and since boot, and it is logged. If it shows under-voltage or throttling,
  the run stops and the lead is told. The word is read again after every measured boot.
- If a bar is missed, A is repeated before the code is blamed ("What counts as a regression"
  below); those boots come on top of the five.

**Heat, delays and the card (added on 2026-12-24, before any run).** Reported by the Review-2
and #1170 sessions, not checked here:

- On plain main, after 5 to 8 requests, decode gets 1 to 1.4 % slower in one step, at about
  45 to 48 C, with the clock measured at 2400 MHz and throttle word 0x0. It recovers after
  some minutes of cooling (below about 40 C) and comes back when warm.
- A slow firmware reply (#1732) adds about 0.1 s to single requests, the first token included.
- The model is on pi-5-1's card, as `/mnt/files/smol.gguf` inside `slmstore/files.lfs`. The
  network upload has failed on that board before.
- The lab's power strip lost commands from about 04:25 to 05:20 UTC on 2026-12-24.

## Boots and card

- **A**: main, **B**: the PR's head; both `make kernel PLATFORM=RASPI5`. Five cold boots: the
  check (image A), then two each in the order A B A B, each after at least 45 s off.
- **Restart check:** after every power-on, `uptime` must be shorter than the time since the
  power-on command, and `kernel status` must show the image's sha. If not, the board did not
  restart, and the boot is done again.
- **Model:** SmolLM2-135M-Instruct Q4_K_M, from the card, for both sides. The pinned file is
  105,454,144 bytes, sha256
  `8030f04528538d47bda434f6f0bdf3952c40a58123e4d5e755332f23731a8684`. The shell has no hash
  command, so the check boot compares the size (`stat`) and logs what `slm load` reports; the
  #1170 session is asked, through the lead, for the sha256 of the file it stored. Without
  that the report says "same size, content not verified". With another size the run stops and
  the lead is told. This run does not write the file, so A and B read the same one. The
  upload (`tools/pi5_upload.py`) is not used unless the lead agrees again.
- **Card, board off, before the first write:** `sdwire_info`, then `sdwire_hash` of
  `kernel_2712.img` and `slmstore/files.lfs`. The kernel found there is kept under a name of
  this run's own and put back at the end, with its hash checked; if it can't be kept, the run
  stops before any write. `kernel_2712.img.prev` and `slmstore/files-orig-1633.lfs` are the
  board's originals and stay untouched. `files.lfs` is only hashed through labctl, never
  read. Mounting it changes its hash, which the #1170 session accepts; the hashes before and
  after are both reported.

## Temperature rule: only warm requests count

Every boot runs the same 30 requests back to back. The first 18 warm the chip and do not
count; the last 12 do, so each side has 24. `thermal` runs before every request and after the
last one, outside the timed part. All 30 are recorded.

Why warm and not a fixed number from cold: from cold, the step falls inside the requests that
would count, and not always at the same one (5 to 8). Below it there is room for only about
five requests a boot, and the start temperature depends on the room and on the boot before.
Past the step the speed is reported to stay level, so many requests can count.

A boot is **warm** if both hold:

- every counted request starts at 50 C or more (the reported step is at 45 to 48 C);
- the median decode of its first six counted requests and of its last six differ by at most
  0.5 %, so the step is not among them.

The check boot tries this out and is not measured. If it is not warm by request 19, the number of
warm-up requests is raised, or the 50 C replaced by a level the check boot shows to be past
the step. The change is written to `LOG.md` before the first measured boot and is the same for all
four. If no step is seen, or the chip does not get warm enough, the lead is asked first.

**If the temperatures don't match:** the four measured boots' median temperatures over the counted
requests must lie within 3 C of each other. If they don't, or a boot is not warm, there is no
verdict. One more pair, A then B, is run with the lead's agreement, and replaces the pair
with the boot that did not fit. If it still doesn't fit, the result is "no result".

## Every boot

One thread, set with `--threads 1` on both sides, because main's default on the Pi 5 is 2. One
thread because two gave a wider spread in `docs/results.md` (66.15 ± 1.59 tok/s against
44.25 ± 0.31, from before the supply swap).

| Step | Command | Expected |
|---|---|---|
| 1 | `uptime`, `kernel status` | restarted; the image's sha |
| 2 | `stat /mnt/files/smol.gguf`, `slm load /mnt/files/smol.gguf` | the size above; `handle=0` |
| 3 | `cpu`, `thermal`, `mboxclk 3` (the clock) | recorded |
| 4 | `slm launch 0 --ctx 2048 --sampler greedy --seed 1 --gpu cpu --threads 1` | CPU, one thread |
| 5 | 30 times: `slm reset 0`, `thermal`, the 64-token prompt with `--raw --max 128` | see below |
| 6 | `thermal`, `slm stats 0`, `cpu`, `mboxclk 3` | not throttled |

A boot that shows under-voltage or throttling is void; the run stops there and the lead is
told. `tools/pi5_boot.sh` still has the earlier steps (upload, three prompts, no `--threads`).
It is changed to these before the run.

## Bars

- The text and the token counts of every B request equal A's, all 30 of each boot (token ids
  are not printed by the shell; equal text and counts, with the host's differential tests,
  stand for them).
- First token: B's median at most A's + 1 %. Predicted a little lower, since tokenizing is
  faster.
- Decode: B's median at least A's - 0.5 %.
- No `[ERROR]` line outside the deploy skill's list.

Medians are over a side's 24 counted requests; each boot's median is given too.

**Delays (#1732):** no request is dropped for its value. A request is counted as delayed if
its first token, or its decode time, is more than 50 ms above its boot's median. The number
of delayed requests is reported per boot. If more than a quarter of a side's counted requests
are delayed, the medians can't be trusted and the lead is told before any verdict.

**What counts as a regression.** 0.5 % is half of the smallest reported heat step, so a
step on one side only would miss the decode bar. A missed bar is therefore not yet blamed on the code:

1. The boots are checked against the temperature rule and for delays.
2. One more pair, A then B, is run with the lead's agreement, and the medians are taken over
   all measured boots that fit the rule.
3. It is a **regression** if the bar is still missed and every B boot's median is worse than
   every A boot's. If the bar is still missed but the boots overlap, the result is
   **unclear**: reported as a bar not met, with the numbers, and not as a pass.

At most one extra pair is run in all, so at most seven boots.
