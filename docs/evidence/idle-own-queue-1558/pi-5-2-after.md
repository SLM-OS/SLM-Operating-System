# bench context 1 1000, pi-5-2, #1558 (cee2d888, kernel_2712.img sha256 54b861327cfc9a28 by sdwire_hash), 2026-12-16
Transcribed from the labctl captures. 3 cold boots x 3 runs. `kernel status` on boot 1: sha cee2d888.
Every run: Switches timed: 1000, switch_to into the pair: 1004, switch_to on CPU 1 during the run: 1005; Min 222, p50 240, p95 241, p99 241; Result: ok.
boot 1 (after one `bench idle-wakes 5000`): mean 233 232 233; max 463 982 296
boot 2: mean 233 232 232; max 444 333 297
boot 3: mean 232 232 232; max 352 297 296
Mean of the run means: 232.3 ns (range 232-233)

bench idle-wakes 5000, boot 1, one run (idle passes / ticks in 5000206 us): cpu0 682/500, cpu1 500/500, cpu2 500/501, cpu3 500/500; resched SGIs taken: cpu0 182, others 0.
