# Log: changes to the method after METHOD.md

## 2026-12-24, after the trial boots, before any counted run

Trial boots: jetson-nano-1 (twice; the first stopped at the first `slm pager on`) and
pi-5-2 (three; the first two did not reach a paged arm). Image `9b8524955`,
`WEIGHT_PAGER=ON`.

1. **MNIST is unloaded first.** Every boot preloads it into the weight pool, and
   `slm pager on` refuses to take a pool that holds an ONNX model's weights.
2. **The Pi 5 loads its three tenants from `/mnt/files/smol.gguf`,** on a 160 MB file
   store put on the card for these runs, not by network upload: an upload took 245 s
   per copy. The SD arms compare every block of the card's own copy with the loaded
   one, so the two files are shown to be the same.
3. **The card's copy is `0:/slmstore/smol1534.gguf`.**
4. **`over-lru-sd` is not in the counted boots.** One 2 MB block takes 0.69 s to read
   from the card (the driver moves data by PIO at 25 MHz, about 3 MB/s), so this one
   request of 4 tokens takes over 15 minutes. It ran once, in the trial boot, and is
   reported as one uncounted run. Its cost per fault does not depend on the policy; the
   counted `switch-lru-sd` arm measures the same thing five times.
5. **New tools:** `replay.py` (board counts against an offline replay, criterion 2, and
   Belady's count, criterion 4), `trace_run.py` (records the traces),
   `collect_power.py` (copies labctl's replies).
6. **Pager overhead is reported apart from eviction.** On the Jetson the pager itself
   slows decode, because a matrix is multiplied in one piece per block. `fit-lru`
   measures that without evictions. A comparison with `resident` contains both.
7. **The traces** of seeds 1 to 5 are recorded after the arms of the last counted boot.
   Seed 1 was also recorded in the Jetson trial boot, to check the recorder's capacity.
