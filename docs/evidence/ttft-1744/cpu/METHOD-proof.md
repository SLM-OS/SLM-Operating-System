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
   tokens`, `slm stats` shows CPU tokens, and the 32 tokens equal those of a session
   on `--gpu cpu`. If the first tokens differ, the near ties of the GPU and the CPU path
   (`slm outcheck` allows them) are looked at before it is called a failure.

`slm outcheck` does not prove this: it calls `ForwardScratch::new` itself for a session
opened on the CPU path (`output_check.rs`), so it shows that the scratch can be made and
used beside a GPU session's image, not that a failed step makes it. A heap without room
at that moment is not made on the board; host tests cover it (`oom_tests.rs`).
