# Plan: repeat after merging main, written before the boots

The branch now contains main's #1792 (`boot.S`, `dtb.c`, `rng.c`, `main.c`), which is
built into the image, so the proof is repeated on an image of the merged head. The
GPU program, its kernels and the decoder are the ones of `3f480a999`, apart from
comments and host tests.

- Two cold boots, D and E, on jetson-nano-2: same steps as boots B and C of
  METHOD-slmos-3.md. Clocks fixed, read before and after, 0 changes.
- Bars: those of METHOD-slmos-3.md, with `tools/check_boot.py slmos-1/main slmos-4/D`
  and `E`: every line `ok`. The boot reaches the prompt with no `[ERROR]` line.
- On D also `slm outcheck` on both models: PASS.
- Expected: times equal to B and C within 1 ms to 512 tokens and 4 ms at 2048.
- Not repeated: goldens, opcheck, race and hang. Nothing they run has changed.
