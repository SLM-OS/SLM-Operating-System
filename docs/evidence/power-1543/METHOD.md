# #1543 power measurement: method

Written on 2026-12-21 (UTC), before any counted run. Deviations, if any, are in
`LOG.md`, dated, with the reason. The method is that of the
[D1 power add-on](../d1-power/METHOD.md); only the differences are listed here.

## Why every row is measured again

jetson-nano-1's hardware setup changed after D1: the network cable is in the
onboard RJ45 and the USB Ethernet adapter is gone. The figures are therefore not
comparable with D1's one to one. SLM-OS before the fixes, SLM-OS after them,
llama.cpp and Ollama are all measured again on the present setup, interleaved.

## Cycles

Five cycles on jetson-nano-1. One cycle is three cold boots:

1. SD Linux: idle in the default 25W mode; then in MAXN_SUPER with
   `jetson_clocks` (the matched clocks): idle, llama.cpp, Ollama. The order of
   the two runtimes alternates between cycles.
2. and 3. SLM-OS **before** (main without the #1543 changes) and SLM-OS
   **after** (main with all of them), same build flags as D1. Their order
   alternates between cycles.

Every SLM-OS boot is a cold power-on through
`scripts/jetson-uefi-deploy.sh --session --no-reboot`, at least 45 s off.

## Windows

- Idle and decode windows are at least 60 s (D1: 75 s and 70 s), limits in UTC
  lab-host time. Settling: 90 s after the prompt before the first idle window,
  20 s before every other window. Nothing talks to the board in an idle window.
- Coverage below 90 % (gaps over 2 s count as lost): the window is discarded
  and redone, and the discard is logged.
- Decode: D1's prompt p1, greedy, 256 tokens, back to back; request 1 is
  discarded. SLM-OS over telnet, Linux with a client on the board.
- Idle, no model: at the prompt, no telnet session open. Idle, model loaded:
  one telnet session open at its prompt, as in D1.

llama.cpp and Ollama in the 25W mode are not measured again; D1's figures for
them stay, marked as D1's setup.

## Figures and comparison rule

As in D1: mean, sample standard deviation and n over the cycles; energy per
token is window energy over generated tokens; the idle-subtracted figure takes
off the mean of the two loaded-idle windows around the decode window. A
difference is claimed only if the per-cycle values do not overlap and Welch's
t-test gives p < 0.01, and for decode only if that also holds in each third of
the window. Otherwise: "no difference shown".
