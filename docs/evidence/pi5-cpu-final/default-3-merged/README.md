# Three threads by default, with `main` merged in: check on pi-5-1 (#1170)

**Result: 3 of 3 cold boots passed with commit `43fa93b58` (#1839 with #1824 merged in).** In each, the shell came up, `kernel status` showed that commit, `slm launch` without `--threads` showed `threads=3`, 256 tokens had the reference text, the throttle word was 0x0 at every reading, now and since boot, and the captured console has no `[ERROR]` line.

pi-5-1, 2026-12-24, 10:16 to 10:22 UTC, 27 W supply. Image sha256 `f451dae796b4653c13c74e1ccf5a483de6c5e90723f89696f906e5d7c9b3699a`, hashed on the card before the first boot and after the last. Everything else is as in the check of commit `70a180864` two hours earlier (`docs/evidence/cpu-par-1170/default-3-pi-5-1/`, part of #1839): the same driver, model, card store and prompt.

| Boot | Time without power | Launch option | Banner | Decode tok/s | TTFT ms | °C after it | Slow replies in the boot |
|---|---|---|---|---:|---:|---:|---:|
| m1 | off since before the session | none | `threads=3` | 88.61 | 805 | 36.7 | 5 |
| m1 | | `--threads 1` | `threads=1` | 44.40 | 1345 | 33.4 | |
| m1 | | `--threads 2` | `threads=2` | 70.52 | 861 | 36.7 | |
| m1 | | `--threads 4` | `threads=4` | 83.52 | 696 | 40.0 | |
| m2 | about 50 s | none | `threads=3` | 88.60 | 806 | 40.0 | 1 |
| m3 | about 50 s | none | `threads=3` | 88.64 | 804 | 41.6 | 1 |

## Against the three boots of `70a180864`

One request per boot and setting, so these are observations, not speed figures. The change in decode was not looked into.

| | `70a180864` (p1, p2, p3) | `43fa93b58` (m1, m2, m3) |
|---|---|---|
| Text, 256 tokens | reference | the same |
| `slm load` to the next command | 43.5 s | 43.5 s |
| Decode, 3 threads | 86.68, 86.74, 86.77 tok/s | 88.61, 88.60, 88.64 tok/s |
| Decode, 1 / 2 / 4 threads, one boot each | 44.40 / 68.84 / 81.59 | 44.40 / 70.52 / 83.52 |
| TTFT, 3 threads, as measured | 817, 816, 714 ms | 805, 806, 804 ms |

- **TTFT:** a slow firmware reply adds about 101 ms (#1732). p3 had none, p2, m2 and m3 had one each. Taken off, that gives about 715 ms before and 704 ms now. This is calculated.
- The new image is 352,032 bytes smaller. It was built in a worktree where the GPU operator library is empty; in the image of `70a180864` it takes 366,912 bytes. It is for the Jetson GPU and not used on a Pi 5.

This is not a 10-boot reliability series.

## Card restored

After the three boots the board's own kernel (`69e8db94...`, commit `402bbab2`) and store (`15527759...`) were renamed back, and the test kernel and test store deleted. One boot reached the shell, without an `[ERROR]` line up to the prompt, where the capture ends. That kernel has no `thermal` command, so the throttle word was not read there. Both files had the same hashes before and after this boot. The board was left off.

## Files

- `default_run.py`: the driver, unchanged.
- `<boot>-console.txt`, `<boot>-telnet.txt`, `<boot>-summary.txt`; `restored-console.txt`: the last boot.
- `m-after.txt`: uptime and throttle word before each power-off.
- `card-hashes.txt`: labctl's answers for the files on the card.

Addresses are replaced by `<board>`, `<lan>` and `<mac>`.
