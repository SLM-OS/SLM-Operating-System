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
- If decode differs between the sides, A is repeated before the code is blamed; those boots
  come on top of the five below.

- **A**: main, **B**: the PR's head; both `make kernel PLATFORM=RASPI5`. Five cold boots: the
  check (image A), then two each in the order A B A B.
- Model: SmolLM2-135M-Instruct Q4_K_M, the one the Pi 5's figures in `docs/results.md`
  are for; sha256 `8030f04528538d47bda434f6f0bdf3952c40a58123e4d5e755332f23731a8684`, the
  same file for A and B. The card is looked at first, and whether it has the model is
  logged. Nothing is put on it: every boot gets the file over the network into RAM
  (`tools/pi5_upload.py`, agreed with the lead on 2026-12-24), over the network path the
  board already has and with no setting that outlasts the boot. If an upload fails twice
  on one boot, the run stops and the lead is told.
- Every boot: `tools/pi5_boot.sh`, the steps below.
- The throttle word (`thermal`) and the clock are recorded at the start and the end of each
  boot. The prompts use one thread. A boot that shows under-voltage or throttling is void,
  and the run stops there.

| Step | Command | Expected |
|---|---|---|
| 1 | the upload, `slm xload smol <size>` | `handle=0` |
| 2 | `kernel status` | the image's sha |
| 3 | `cpu`, `thermal`, `mboxclk 3` (the clock) | recorded |
| 4 | `slm launch 0 --ctx 2048 --sampler greedy --seed 1 --gpu cpu` | CPU, one thread |
| 5 | the 64-token prompt, `--raw --max 128`, three times with `slm reset 0` between | see below |
| 6 | `slm stats 0`, `cpu`, `thermal`, `mboxclk 3` | not throttled |

**Bars, medians of six runs each:**

- the text and the token counts of every B run equal A's (token ids are not printed by the
  shell; equal text and counts, with the host's differential tests, stand for them);
- first token of B at most A's + 1 %; predicted a little lower, since tokenizing is faster;
- decode of B at least A's - 0.5 %;
- no `[ERROR]` line outside the deploy skill's list.
