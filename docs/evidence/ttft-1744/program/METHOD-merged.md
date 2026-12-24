# Boots after merging main (#1744)

Written before the boots. #1811 is in main now, with three scheduler changes that are
in the image (#1765, #1808, #1821). Under `kernel/gpu` and `runtime/src/slm` nothing but
a comment differs from `43983cbfa`, the image of boots 1 and 2, so the golden checks
are not repeated.

Two cold power-on boots (`boot5/`, `boot6/`) of the head that has this file, on
jetson-nano-2, from the session slot, with `clocks fixed`. Bars and expected figures are
those of `METHOD.md`, checked by `tools/check_boot.py`: first token, decode, the 51
prompt lengths, the 30 texts. The scheduler changes are expected to change nothing.
Both boots: no `[ERROR]` line up to the prompt. `slm outcheck 0` on both models and
boots. `slm gpu opcheck 0`, the profile and the injected hang once, on boot 5.
