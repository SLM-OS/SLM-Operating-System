# bench context 1 1000, jetson-nano-2, #1558 (cee2d888, SLMOS.efi sha256 d6f91aed24119ea5 by jetson-uefi-deploy.sh --check), 2026-12-16
Transcribed from the labctl captures. 3 cold boots x 3 runs. `kernel status` on boot 1: sha cee2d888. The CPU frequency (NDIV) was not read in this session.
Every run: Switches timed: 1000, switch_to into the pair: 1004, switch_to on CPU 1 during the run: 1005; Min 128, p50 160, p95 192, p99 192; Result: ok.
boot 1: mean 161 160 161; max 416 224 224
boot 2: mean 160 160 159; max 384 224 192
boot 3: mean 160 159 158; max 384 224 192
Mean of the run means: 159.8 ns (range 158-161)

bench idle-wakes 5000, boot 1, one run after the bench runs (idle passes / ticks in 5000640 us): cpu0 861/501, cpu1 508/500, cpu2 503/500, cpu3 508/500, cpu4 503/500, cpu5 508/500; resched SGIs taken: 360, 8, 3, 9, 3, 10.
