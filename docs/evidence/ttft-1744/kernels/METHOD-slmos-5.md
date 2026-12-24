# Plan: repeat after merging the scheduler changes, written before the boots

The branch now contains main's #1765, #1808 and #1821 (scheduler, task wake-up, IPC,
`cpu_boost.c`, `cpu_par.c`) and #1810 (telnet), which are built into the image. The
GPU program, its kernels and the decoder are those of run 5.

- Two cold boots, H and I, on jetson-nano-2: same steps as boots F and G. Clocks
  fixed, read before and after, 0 changes.
- Bars: those of run 5. `kernel status` shows the commit the image was built from; the
  boot reaches the prompt with no `[ERROR]` line that is not on the deploy skill's
  list; `tools/check_boot.py slmos-1/main slmos-6/H` and `I`: every line `ok`;
  `slm outcheck` passes on both models on both boots.
- On one boot also `slm gpu opcheck 0` on both models: 0 failed.
- Expected: times equal to F and G within 1 ms to 512 tokens and 4 ms at 2048.
- Not repeated: goldens, race and hang.
- The captures are scrubbed before they are compared and before their first commit.
