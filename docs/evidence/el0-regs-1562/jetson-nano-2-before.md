# bench context 1 1000, jetson-nano-2, BEFORE (c441bb0e, slmos.bin sha256 6dd87efb31c0573f), 2026-12-16
Transcribed from the labctl captures. 3 cold boots x 3 runs. cpu: NDIV 135 (1728 MHz) on all six CPUs on each boot.
Every run: Switches timed: 1000, switch_to into the pair: 1004, switch_to on CPU 1 during the run: 1005; Min 128, p50 160, p95 192, p99 192; Result: ok.
boot 1 (~145 s after the prompt; one default `bench context` run before it, mean 160): mean 158 160 160; max 224 192 224
boot 2: mean 161 160 159; max 384 192 192
boot 3: mean 161 160 159; max 384 192 192
Mean of the run means: 159.8 ns (range 158-161)
