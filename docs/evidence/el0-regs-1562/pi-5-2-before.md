# bench context 1 1000, pi-5-2, BEFORE (main 2879f7dd, kernel_2712.img sha256 4898c69b688c1943 by sdwire_hash), 2026-12-16
Transcribed from the labctl captures. 3 cold boots x 3 runs.
Every run: Switches timed: 1000, switch_to into the pair: 1004, switch_to on CPU 1 during the run: 1005; Min 222, p95 241, p99 241; Result: ok.
boot 1: mean 233 230 233; p50 240 223 240; max 334 296 296
boot 2: mean 230 232 232; p50 223 240 240; max 426 334 296
boot 3: mean 231 231 231; p50 223 240 240; max 463 314 296
Mean of the run means: 231.4 ns (range 230-233)
