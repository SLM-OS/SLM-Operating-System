# Speed series at 1 and 2 threads on the Pi 5: stopped at boot 5 of 10 (#1170)

**Status: incomplete. There is no 1- or 2-thread figure for the branch in this directory.** Boots 3 and 4 could not read the model from the SD card, boot 5 printed nothing, and the series was stopped there.

Board pi-5-1, 15 W charger, 1500 MHz, 2026-12-22 UTC. SmolLM2 from the card store, prompt p1 of D1 (64 tokens), 256 tokens, `--ctx 4096 --sampler greedy --seed 1 --gpu cpu`. Planned: main 2 boots, branch 3, main 3, branch 2, each from a cold power-on.

| Image | Commit | sha256 of the kernel |
|---|---|---|
| main | `4215b686` | `810dac65e2e9a47df3bb5e8ef963973e9b61da0108d4434d11f492b4fd406ff1` |
| branch | `4f933bc2` | `2de9ea7782523c4f4727451ea894eb21490dbc69005f3af93f7369141892f726` |

The card held the expected image after each write, and the branch image was still intact after boot 5 (`sdwire_hash`).

| Boot | Image | First model load | Result |
|---|---|---|---|
| s1 | main | ok, 44.1 s | 5 timed requests, mean 44.943 tok/s (44.934 to 44.952), TTFT 1341 ms in all 5 |
| s2 | main | ok, 44.1 s | 5 timed requests, mean 44.937 tok/s (44.931 to 44.943), TTFT 1341 ms in 4, 1444 ms in 1 |
| s3 | branch | failed after 1.1 s | no request; a second load on the same boot failed too |
| s4 | branch | failed after 10.2 s | no request |
| s5 | branch | not reached | no console output in 360 s |

One request before the timed ones is not counted. The text of all 12 requests on main is the same. The throttle word was 0x0 at every reading.

## The SD failures (#1663)

Same four lines on both boots; s4 has 0x01208000 in the first:

```
[ERROR] kernel/drivers/sdhci.c:754: sdhci: cmd18 data error, status=0x01208020
[ERROR] kernel/drivers/sdhci.c:754: sdhci: cmd12 command error, status=0x00018002
[ERROR] kernel/drivers/sdhci.c:754: sdhci: cmd18 command error, status=0x00018000
[ERROR] kernel/drivers/sdhci.c:754: sdhci: cmd18 lines busy at issue, status=0x1fff0206
```

By the bit names in `sdhci.c`, the first status is a data CRC error with an auto-CMD12 error. On s3 `slm threads` showed no worker created and no shared loop.

No cause is shown. All failures are on the branch image, but all branch boots also came after the main boots and after a card write, so image and time are not separated.

None of the four recorded consoles has "idle counter frozen", "queue drained" or "software wedge". Only the two main boots ran prompts, so this says nothing about busy workers.

## Files

`sN-*-console.txt`: serial console from power-on (boot 5 has no files, nothing was printed). `-telnet.txt`, `.json`, `-summary.txt`: the driver's record. `s3-again-telnet.txt`: the second load on boot 3. `speed_run.py`: the driver. Network addresses, MAC addresses and home paths are replaced in these copies.
