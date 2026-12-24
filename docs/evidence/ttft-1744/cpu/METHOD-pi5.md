# Plan: the CPU path on a Pi 5 (#1744)

Written on 2026-12-23, before any Pi 5 was touched. pi-5-1 only, once, on the PR's final
head. The Pi 5 runs the same tokenizer and decoder; its prompts always make the scratch.

- **A**: main, **B**: the PR's head; both `make kernel PLATFORM=RASPI5`. Two cold boots
  each, in the order A B A B.
- Model: SmolLM2-135M-Instruct Q4_K_M, the one the Pi 5's figures in `docs/results.md`
  are for. If it isn't on the card, the run doesn't start and nothing is put on the card:
  the lead is asked first. The way to propose is the one of #1544, an upload over the
  network into RAM on each boot (`scripts/tools/slm-xload.py`, paced as in
  `docs/evidence/neon-decode-1544/tools/pi_decode.py`), which leaves the card as it is.
- The supply and the throttling state (`cpu`, `thermal`) are recorded at the start and the
  end of each boot. One thread, so a 15 W supply should not throttle (three or more
  threads at 2.4 GHz do); a boot that throttled is void.

| Step | Command | Expected |
|---|---|---|
| 1 | `kernel status` | the image's sha |
| 2 | `cpu` | recorded |
| 3 | `slm load <model>` | `handle=0` |
| 4 | `slm launch 0 --ctx 2048 --sampler greedy --seed 1 --gpu cpu` | CPU, one thread |
| 5 | the 64-token prompt, `--raw --max 128`, three times with `slm reset 0` between | see below |
| 6 | `slm stats 0`, `cpu`, `thermal` | not throttled |

**Bars, medians of six runs each:**

- the text and the token counts of every B run equal A's (token ids are not printed by the
  shell; equal text and counts, with the host's differential tests, stand for them);
- first token of B at most A's + 1 %; predicted a little lower, since tokenizing is faster;
- decode of B at least A's - 0.5 %;
- no `[ERROR]` line outside the deploy skill's list.
