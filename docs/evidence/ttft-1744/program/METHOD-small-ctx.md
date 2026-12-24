# One boot at a small context (#1744)

Written before the boot. The largest prompt step is `min(256, --ctx)` rows, and so far
that limit has run only on the tiny test model at 64. The open case is `--ctx 100` with
a prompt that fills it: the activation buffers then have exactly 100 rows, and the pf
matmuls load their input in tiles of 8 rows, so they read rows 100 to 103 out of the
next buffer. Those rows should reach no result that is kept.

One cold power-on boot (`boot7/`) on jetson-nano-2 from the session slot, `clocks fixed`,
with the image of `ae976d795` (sha256 `e7b734bb...`). Every later commit on the branch
changes only files under `docs/`.

`tools/small_ctx.py run`, on Qwen and Llama. Each prompt runs at `--ctx 4096` first,
then in a session of the small context until that is full:

| `--ctx` | Prompt tokens | What it covers |
|---|---|---|
| 100 | 70 | a pf step, then 31 tokens until the context is full |
| 100 | 99 | the prompt of ctx - 1: a pf step of 99 rows, 2 tokens |
| 100 | 100 | the longest prompt accepted: a pf step of 100 rows, 1 token |
| 65 | 64 | ctx - 1: one step of 64 rows, 2 tokens |
| 65 | 65 | the longest accepted: 64 + 1 rows, 1 token |
| 100, 65 | 127, 100 | over the limit: refused, no token |

At `--ctx 65` the longest step has 64 rows, whole tiles of 8 that end inside the
buffer of 65: it checks the arena and the step cutting, not a read past the end.
(Corrected after the boot: the plan said that the pf matmuls don't run there. They do,
from 2 rows up, except that N above 2048 takes `_b8` up to 8 rows: `kernel/gpu/slm_prog.c`.)

Passes if, for every accepted prompt, the text, token count and number of steps equal
those at `--ctx 4096`; the batch is 100 or 65; the longer prompts are refused; the serial
console shows no GPU fault, recovery or fallback to the CPU; the clocks show 0 changes;
and the boot prints no `[ERROR]` line up to the prompt. The arena size of each session is
recorded; no figure was predicted. `tools/small_ctx.py report` checks all but the console.

`slm outcheck 0` runs on both models, but always at its own context of 128 with a
12-token prompt fed one token at a time: it can't check a small context or a long step.

If a text differs or the GPU faults, the run stops there and is reported.

The full console capture of the boot is kept, with MAC addresses replaced.
