# Clock governor (#39): power measurement method

Written on 2026-12-23 (UTC), before any counted run. Deviations are in `LOG.md`,
dated, with the reason. The method is that of the
[D1 power add-on](../../d1-power/METHOD.md) and of
[#1543](../../power-1543/METHOD.md); only the differences are listed here.

## Why every row is measured again

The code on `main` changed after #1543, and Linux decode in the 25W mode had not
been measured on the board's present setup. All rows are measured again,
interleaved.

## Cycles

Five cycles on jetson-nano-1. One cycle is three cold boots, each at least 45 s
off:

1. SD Linux. In its default 25W mode: idle, llama.cpp, Ollama. Then in MAXN_SUPER
   with `jetson_clocks` (the matched clocks): the same three. The order of the two
   runtimes alternates between cycles.
2. and 3. SLM-OS **before** (`main` without the clock governor) and SLM-OS
   **after** (with it), same build flags as D1. Their order alternates between
   cycles.

The "after" boot measures its default mode (`auto`) first, then the loaded idle
and decode windows again after `clocks fixed`. In fixed mode the clocks are those
of "before" and of Linux in MAXN_SUPER with `jetson_clocks`.

`nvpmodel`'s mode survives a power cycle. The script therefore refuses a Linux
boot that did not start in 25W, and sets 25W again at the end of each.

## Windows

- Idle and decode windows are at least 60 s. Settling is 90 s after the prompt (or
  the Linux boot) and 45 s before every other window, longer than the governor's
  longest hold of 30 s.
- Nothing talks to the board during an idle window. The clocks are read before and
  after it, and the governor's change counter shows whether they moved in between.
- Coverage below 90 % (gaps over 2 s count as lost): the window is redone and the
  discard logged.
- Decode: D1's prompt p1, greedy, 256 tokens, back to back. Request 1 is left out
  of the power and decode figures. Its time to first token is reported separately,
  because it is the one that starts from the idle clocks.

## Figures and comparison rule

As in #1543: mean, sample standard deviation and n over the cycles; energy per
token is window energy over generated tokens. A difference is claimed only if the
per-cycle values do not overlap and Welch's t-test gives p < 0.01, and for decode
energy only if that also holds in each third of the window. Otherwise: "no
difference shown".
