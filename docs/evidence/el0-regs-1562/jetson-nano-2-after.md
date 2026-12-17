jetson-nano-2, 778302ba, NDIV 135 (1728 MHz) on every core, bench context 1 1000, means in ns
boot 1: 164 161 163 | boot 2: 162 161 161 | boot 3: 162 161 163 ; mean 162.0, range 161-164
tests x5 (warm reboot from SD Linux into session slot, test kernel acdcf8d8): 3 tests 5/5; production cold boots 3/3 47.9-48.0 s
usertest, mmaptest, userelf: ok (once)
Production image: slmos.bin sha256 e77ea48a79cf8d033235a0c6441475c1b884e704630dafbb76d38433dfab8ab5; the deploy script's fresh-mount check showed e77ea48a79cf8d03 on the ESP; `kernel status` showed sha 778302ba on boot 1.
