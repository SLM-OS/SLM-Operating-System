# Three threads by default on the Pi 5: check on pi-5-1 (#1170)

**Result: 3 of 3 cold boots passed.** In each, `slm launch` without `--threads` showed `threads=3`, 256 tokens had the reference text, the throttle word was 0x0 at every reading, now and since boot, and the captured console has no `[ERROR]` line and no `cpu_boost` warning. The word was read between the prompts, at 1.5 GHz, so its "since boot" bits are what covers the prompts. This image has not been run on a 15 W charger.

pi-5-1, 2026-12-24, 08:16 to 08:23 UTC, 27 W supply. Image: commit `70a180864`, `make kernel PLATFORM=RASPI5`, sha256 `c0912d040fa84e3c6a9dc2740a0242f49107f9c716eb3c7299270dcc0ee3a457`, hashed on the card before the first boot and after the last; `kernel status` showed the commit in every boot. SmolLM2-135M Q4_K_M from the card, prompt p1 of D1, `--ctx 4096 --sampler greedy --seed 1 --gpu cpu`.

| Boot | Time without power | Launch option | Banner | Decode tok/s | °C after it |
|---|---|---|---|---:|---:|
| p1 | off since before the session | none | `threads=3` | 86.68 | 35.6 |
| p1 | | `--threads 1` | `threads=1` | 44.40 | 33.9 |
| p1 | | `--threads 2` | `threads=2` | 68.84 | 37.2 |
| p1 | | `--threads 4` | `threads=4` | 81.59 | 40.5 |
| p2 | about 55 s | none | `threads=3` | 86.74 | 38.9 |
| p3 | about 55 s | none | `threads=3` | 86.77 | 39.4 |

**These are not speed figures:** one request each, the mailbox delays (`slow reply`, about 101 ms each, 6 in p1 and 1 in p2) are not taken out, and a build and a QEMU test suite ran on the host at the same time. The speed series is in [`../pi-5-1-27w/`](../pi-5-1-27w/README.md).

This is not a 10-boot reliability series: the change touches no boot, scheduler or SMP code.

## Files

- `default_run.py`: the driver; it stops at the first wrong banner, text or throttle word.
- `<boot>-console.txt`, `<boot>-telnet.txt`, `<boot>-summary.txt`: raw logs and the driver's output. The console capture ends when the telnet session closes.
- `p-after.txt`: uptime and throttle word before the last power-off.
- `card-hashes.txt`: labctl's answers for the files on the card, before and after.
- `check-output.txt`: `scripts/check-slm-default-threads.sh` with the Pi 5 value 2 and with 3.

Addresses are replaced by `<board>`, `<lan>` and `<mac>`.
