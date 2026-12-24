# Plan: the boots that count, jetson-nano-2 (#1744)

Written on 2026-12-23, after the development boots (`LOG.md`) and before #1811 was
merged. The images and their shas are added to `LOG.md` before the first boot.

- **A**: main with #1811 merged. **B**: the PR's head, with that main merged in.
- Four cold power-on boots from the session slot, in the order A B B A.
- Settings as in `METHOD-dev.md`: `clocks fixed`, read before and after, void with a
  clock change; Qwen2.5-1.5B and Llama-3.2-1B, `--ctx 4096`, greedy.

## Every boot: `tools/ab.sh`

Six runs of each prompt (p1, L512, L2048) on each model. `tools/ab_table.py` gives the
median and range per image and per boot.

**Decode must not drop.** In the development boots the first tokens of p1 decoded at
62.38 and 62.53 tok/s (Qwen), against 62.63 quoted for main and 62.51 to 62.60 on
#1811's two boots. The rule, fixed here: a drop is real if B's median is more than
0.2 % under A's and both B boots' medians are under both A boots' medians, at any
length on either model. A real drop is looked into before the PR goes on.

**Bars for B**, the medians: as committed in `METHOD-dev.md`. First token at most
39 / 243 / 1020 ms (Qwen) and 47 / 185 / 776 ms (Llama), decode at least
62.29 / 61.54 / 58.64 and 79.67 / 78.83 / 75.86 tok/s.

## The first B boot, afterwards

1. `CHECKS=1 tools/boot.sh`: texts equal to A's, `slm outcheck` PASS on both models,
   the texts after `inject hang` and the speed of the prompt after it.
2. `tools/fallback.sh` with the serial console captured: **the fallback to the CPU after
   a GPU failure.** `slm gpu inject hang` arms the next build of a program. Armed for
   the launch and again before the prompt, the program that the recovery builds hangs
   too, `resume_on_gpu` gives up and `fall_back_to_cpu` runs: it makes the CPU's KV
   cache and scratch at that moment, replays the prompt and goes on. Expected: the
   console says `GPU program failed (...); session continues on the CPU, replaying N
   tokens`, `slm stats` shows CPU tokens, and the text passes the rule below.

**The fallback's rule** (changed on 2026-12-24, see below). The hang is in the first
decode step, so the first token is the GPU's and the other 31 are the CPU's. Tokens 2 to
32 must equal, without exception, what a session on `--gpu cpu` gives after the same
first token. `tools/fallback.sh` runs that session too: on Llama the CPU alone picks
another first token, so its prompt there is p1 with the GPU's first token added
(`p1-llama-I.txt`). `tools/check_fallback.py` compares.

The first version of this rule asked for all 32 tokens to equal the `--gpu cpu` session's
and left near ties of the first token to be looked at. The first B boot ran under that
version. The strict rule was written after its result was known, so the check is repeated
under it on a later boot.

This proves the fallback from a failed decode step. A GPU failure in the first prompt step
has no proof on the board, only host tests (`oom_tests.rs`, `gpu_program.rs`).

## Two confirming boots on the final head

Written on 2026-12-24, before either. The proof image 37f9fb1ac doesn't have what main brought
in since: the weight pager (#1825; it changes `forward.rs`, `decoder.rs`, `registry.rs` and
`session.rs`, its own code is off in this build), the wolfCrypt settings (#1809) and, by
then, #1823. So the CPU path's checks are repeated, not only GPU prompts. The build is
as before, from the final head; the image's sha256 is written down before the first boot.

Each of the two cold boots, both models:

1. `CHECKS=1 tools/boot.sh`, then `check_boot.py <reference> <boot> --checks`: texts equal to the
   reference's, `slm outcheck` PASS, recovery from one hang.
2. `tools/fallback.sh` with the serial console captured, under the strict rule above:
   `check_fallback.py` says ok for both models, the console shows the fallback line for both,
   and `slm stats` shows CPU tokens.
3. No `[ERROR]` line at boot outside the deploy skill's list, 0 clock changes.

**The bars, set on 2026-12-24 before the first of these boots.** The bars for B above were set on
#1811. Main now has #1823 (eecef182b), so these boots are judged against its first tokens, as
its evidence and the lead give them (`../program/LOG.md`, boots 5 and 6): 44, 243 to 244 and
1000 to 1002 ms on Qwen, 48, 177 and 733 to 734 ms on Llama. This change claims a gain at every
length, so every median over the four runs of both boots must be below main's lowest:

| | 64 / 66 tokens | 512 | 2048 |
|---|---|---|---|
| Qwen, at most | 43 ms | 242 ms | 999 ms |
| Llama, at most | 47 ms | 176 ms | 732 ms |

Expected, derived by subtracting the gain measured against 177729973 and not measured: 36, 234
and 979 ms; 44, 172 and 722 ms. The decode bars stay (62.29 / 61.54 / 58.64 and 79.67 / 78.83 /
75.86 tok/s). Main is not booted again: its figures are from other boots of the same board.

The head must not move after these boots, so their captures, the image's sha256 and the results
are kept outside the PR until it is merged.

`check_boot.py` holds single runs against the bars; a FAIL line of a single run is reported,
and the first p1 run after a launch was under the decode bar on main too (62.25 on A1).
Any other failure stops the series and goes to the lead.

## What `slm outcheck` doesn't show

`slm outcheck` does not prove the fallback: it calls `ForwardScratch::new` itself for a session
opened on the CPU path (`output_check.rs`), so it shows that the scratch can be made and
used beside a GPU session's image, not that a failed step makes it. A heap without room
at that moment is not made on the board; host tests cover it (`oom_tests.rs`).
