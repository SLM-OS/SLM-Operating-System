# `ubench` on both boards: what a system call and a round trip from EL0 cost (#1673)

Raw captures behind the user-mode figures in
[`docs/benchmarks.md`](../../benchmarks.md#user-mode-system-call-and-round-trip-ubench)
and in the cost basis of
[ADR 0019](../../adr/0019-user-mode-isolation.md#cost-basis).

There are two series of five cold boots per board, and one single run:

| | Commit | Date | Captures |
|---|---|---|---|
| **Main series**, the merged code | `ed0d32524` | 2026-12-25, 12:54 to 13:16 UTC | [`ed0d32524/`](ed0d32524/) |
| Earlier series | `417febf3a` | 2026-12-23 | [`jetson-nano-1/`](jetson-nano-1/), [`pi-5-2/`](pi-5-2/) |
| One run at the Jetson's idle clocks | `417febf3a` | 2026-12-23 | [`jetson-nano-1-idle/`](jetson-nano-1-idle/) |

**Result:** in both series every line that decides stage 1's stop rule is within its
limit on both boards, the Jetson at `clocks fixed` and the Pi 5 at 1500 MHz. **At the
Jetson's idle clocks one of them is not:** in the single run the round trip with
256 bytes on one CPU took 5057.3 ns, over its limit of 4000 ns
([below](#one-run-at-the-jetsons-idle-clocks)). That run was not repeated at
`ed0d32524`.

## Images and boards

All images are `USER_BENCH=ON` builds; `kernel status` shows the commit in each of
the twenty boot captures.

| Commit | Board | Build | sha256 of `slmos.bin` |
|---|---|---|---|
| `ed0d32524` | jetson-nano-1 | `PLATFORM=JETSON_ORIN_NANO` | `93131dd64c020f4e8f63de26a0162bcdddb069a006d32c6498379497af76245d` |
| `ed0d32524` | pi-5-2 | `PLATFORM=RASPI5` | `889b69bda55434136421f2c3ff752048fecac41bbbd837cd0bc15eddc880d93f` |
| `417febf3a` | jetson-nano-1 | `PLATFORM=JETSON_ORIN_NANO` | `d1ac188aa44b3d7041ddf3e0fd72564240d4877ccaf02fd8d91ec92bf0727a19` |
| `417febf3a` | pi-5-2 | `PLATFORM=RASPI5` | `4cffad331e668e2210e204588d06c0111b7c14975f1033e3e970275a5187f8c7` |

## How each run was made

One capture file per boot. `===== <command> =====`
starts each part of a file, and the boot log comes first. In these twenty
captures the board's MAC address was replaced with `<mac>` (two places per file on
jetson-nano-1, three on pi-5-2), and in the pi-5-2 ones the build machine's home
directory with `~` (one place per file). Nothing else in them was changed, and none
of the replaced text is in a line with a measured figure.

| Board | Start | Commands |
|---|---|---|
| jetson-nano-1 | `scripts/jetson-uefi-deploy.sh --session --no-reboot` from SD Linux, then power on through labctl; the firmware log says `Boot-mode : Coldboot` | `kernel status`, `clocks fixed`, `ubench`, `clocks` (boot 1 of the earlier series also `clocks` before `ubench`) |
| pi-5-2 | SLM-OS from the SD card, power on through labctl | `kernel status`, `ubench`, `shutdown` |

Recorded when the main series was run, and not readable from its captures: the Jetson
was in its 25 W power mode, each Jetson boot followed at least 50 s and each Pi 5 boot
at least 20 s without power, and pi-5-2 had an active cooler. In the earlier series it
had none. The main series was planned as one boot per board and extended to five
because the first boot lay slightly outside the earlier series' range; that boot is
boot 1. On pi-5-2 `/mnt/files` was new and empty at boots 1 and 2 and was the store
from the SD card at boots 3 to 5.

`ubench` runs 200,000 calls per system-call line and 1,000 round trips per
round-trip line.

**Conditions**, the same in both series:

- *Jetson:* `clocks fixed`. After each run `clocks` shows `fixed, 0 clock changes
  since it was set`, the CPUs at 1727-1728 MHz and the memory at 3199 MHz.
- *Pi 5:* it has no fixed-clock mode and ran at its idle clock, 1499-1500 MHz as
  `ubench` measured it on every run.
- Speculative store bypass was off in the kernel and at EL0 on both boards.

**Boots:** all twenty reached `slmos>`. The only `[ERROR]` line is the known
`pcie1: link training timeout` on the Pi 5
([#1622](https://github.com/SLM-OS/SLM-Operating-System/issues/1622)), once per
boot.

## Figures

ns, mean and standard deviation of the five boots' means.
[`summarize.py`](summarize.py) checks the conditions above in the captures and
prints this page's tables of figures, and the rows that the other documents quote.

The lines that decide are `+ handle, 16 bytes in` and `+ handle, 256 bytes in`
(limit 600 ns) and `receive + reply` with both tasks on CPU 1 (limit 4000 ns).

**Main series, `ed0d32524`:**

| | Line | jetson-nano-1: mean | sd | pi-5-2: mean | sd |
|---|---|---:|---:|---:|---:|
| System call | `null (today's path)` | 91.5 | 0.1 | 244.0 | 0.0 |
| System call | `+ branch history cleared` | 140.7 | 0.1 | 334.6 | 0.0 |
| System call | `+ handle, 16 bytes in` | 160.1 | 0.2 | 359.3 | 3.3 |
| System call | `+ handle, 256 bytes in` | 168.1 | 0.2 | 374.9 | 0.1 |
| System call | `SYS_YIELD, none ready` | 320.0 | 81.6 | 504.2 | 3.6 |
| Round trip, both on CPU 1 | `8 bytes, receive + reply` | 1401.6 | 9.8 | 2250.4 | 13.1 |
| Round trip, both on CPU 1 | `8 bytes, reply_wait` | 1234.5 | 10.8 | 1911.9 | 16.1 |
| Round trip, both on CPU 1 | `8 bytes, reply_wait, plain` | 1127.6 | 4.8 | 1725.9 | 26.4 |
| Round trip, both on CPU 1 | `64 bytes, receive + reply` | 1577.7 | 3.4 | 2561.9 | 28.2 |
| Round trip, both on CPU 1 | `64 bytes, reply_wait` | 1405.3 | 12.9 | 2183.6 | 21.9 |
| Round trip, both on CPU 1 | `64 bytes, reply_wait, plain` | 1300.2 | 9.0 | 2002.1 | 17.4 |
| Round trip, both on CPU 1 | `256 bytes, receive + reply` | 2141.6 | 2.4 | 3534.2 | 23.7 |
| Round trip, both on CPU 1 | `256 bytes, reply_wait` | 1974.7 | 7.2 | 3146.5 | 25.9 |
| Round trip, both on CPU 1 | `256 bytes, reply_wait, plain` | 1881.2 | 8.0 | 3033.5 | 22.2 |
| Round trip, CPU 1 and CPU 2 | `8 bytes, receive + reply` | 2833.3 | 35.5 | 4025.7 | 5.6 |
| Round trip, CPU 1 and CPU 2 | `8 bytes, reply_wait` | 2868.8 | 5.4 | 4099.8 | 3.7 |
| Round trip, CPU 1 and CPU 2 | `8 bytes, reply_wait, plain` | 2736.6 | 2.8 | 3926.8 | 0.9 |
| Round trip, CPU 1 and CPU 2 | `64 bytes, receive + reply` | 3098.8 | 7.2 | 4348.8 | 14.9 |
| Round trip, CPU 1 and CPU 2 | `64 bytes, reply_wait` | 3087.0 | 2.8 | 4424.5 | 2.3 |
| Round trip, CPU 1 and CPU 2 | `64 bytes, reply_wait, plain` | 2982.4 | 3.0 | 4264.1 | 4.9 |
| Round trip, CPU 1 and CPU 2 | `256 bytes, receive + reply` | 3747.0 | 6.8 | 5499.3 | 6.9 |
| Round trip, CPU 1 and CPU 2 | `256 bytes, reply_wait` | 3730.2 | 1.4 | 5584.1 | 17.2 |
| Round trip, CPU 1 and CPU 2 | `256 bytes, reply_wait, plain` | 3650.3 | 3.1 | 5474.9 | 4.4 |

`SYS_YIELD` varies widely between boots on the Jetson in both series (178 to 368 ns
here, 236 to 367 ns in the earlier one). It decides nothing, and the cause was not
looked for.

On pi-5-2 `+ handle, 16 bytes in` read 365.3 ns at boot 1, as in the earlier series,
and 357.7 to 357.9 ns at boots 2 to 5. The cause was not looked for either.

**Earlier series, `417febf3a`:**

| | Line | jetson-nano-1: mean | sd | pi-5-2: mean | sd |
|---|---|---:|---:|---:|---:|
| System call | `null (today's path)` | 92.0 | 0.2 | 244.0 | 0.0 |
| System call | `+ branch history cleared` | 145.1 | 3.5 | 334.9 | 0.1 |
| System call | `+ handle, 16 bytes in` | 164.6 | 3.4 | 365.3 | 0.0 |
| System call | `+ handle, 256 bytes in` | 173.3 | 3.5 | 374.3 | 0.2 |
| System call | `SYS_YIELD, none ready` | 291.6 | 58.5 | 504.0 | 3.9 |
| Round trip, both on CPU 1 | `8 bytes, receive + reply` | 1391.3 | 18.6 | 2320.8 | 4.6 |
| Round trip, both on CPU 1 | `8 bytes, reply_wait` | 1215.1 | 8.3 | 1939.6 | 14.1 |
| Round trip, both on CPU 1 | `8 bytes, reply_wait, plain` | 1121.0 | 1.2 | 1752.9 | 4.4 |
| Round trip, both on CPU 1 | `64 bytes, receive + reply` | 1553.3 | 11.1 | 2615.6 | 2.1 |
| Round trip, both on CPU 1 | `64 bytes, reply_wait` | 1383.2 | 9.1 | 2212.7 | 18.4 |
| Round trip, both on CPU 1 | `64 bytes, reply_wait, plain` | 1294.1 | 1.7 | 2040.3 | 1.5 |
| Round trip, both on CPU 1 | `256 bytes, receive + reply` | 2117.8 | 13.0 | 3572.8 | 8.0 |
| Round trip, both on CPU 1 | `256 bytes, reply_wait` | 1957.8 | 10.8 | 3167.3 | 13.4 |
| Round trip, both on CPU 1 | `256 bytes, reply_wait, plain` | 1881.4 | 0.6 | 3041.7 | 5.3 |
| Round trip, CPU 1 and CPU 2 | `8 bytes, receive + reply` | 2851.6 | 9.9 | 4034.2 | 6.2 |
| Round trip, CPU 1 and CPU 2 | `8 bytes, reply_wait` | 2878.2 | 11.1 | 4102.8 | 3.9 |
| Round trip, CPU 1 and CPU 2 | `8 bytes, reply_wait, plain` | 2732.1 | 3.1 | 3926.3 | 1.6 |
| Round trip, CPU 1 and CPU 2 | `64 bytes, receive + reply` | 3106.3 | 3.5 | 4360.0 | 8.8 |
| Round trip, CPU 1 and CPU 2 | `64 bytes, reply_wait` | 3091.5 | 5.9 | 4424.3 | 3.6 |
| Round trip, CPU 1 and CPU 2 | `64 bytes, reply_wait, plain` | 2981.6 | 2.3 | 4263.1 | 2.5 |
| Round trip, CPU 1 and CPU 2 | `256 bytes, receive + reply` | 3752.2 | 3.4 | 5512.8 | 8.3 |
| Round trip, CPU 1 and CPU 2 | `256 bytes, reply_wait` | 3731.0 | 4.6 | 5589.4 | 7.7 |
| Round trip, CPU 1 and CPU 2 | `256 bytes, reply_wait, plain` | 3641.7 | 2.9 | 5469.6 | 4.4 |

## What changed between the two series

Change of the mean from `417febf3a` to `ed0d32524`. "Apart" means that every boot of one
series lies above every boot of the other.

| | Line | jetson-nano-1: change | ranges of the boots | pi-5-2: change | ranges of the boots |
|---|---|---:|---|---:|---|
| System call | `null (today's path)` | -0.5 % | apart | +0.0 % | overlap |
| System call | `+ branch history cleared` | -3.1 % | apart | -0.1 % | apart |
| System call | `+ handle, 16 bytes in` | -2.7 % | apart | -1.6 % | overlap |
| System call | `+ handle, 256 bytes in` | -3.0 % | apart | +0.1 % | apart |
| System call | `SYS_YIELD, none ready` | +9.7 % | overlap | +0.0 % | overlap |
| Round trip, both on CPU 1 | `8 bytes, receive + reply` | +0.7 % | overlap | -3.0 % | apart |
| Round trip, both on CPU 1 | `8 bytes, reply_wait` | +1.6 % | overlap | -1.4 % | overlap |
| Round trip, both on CPU 1 | `8 bytes, reply_wait, plain` | +0.6 % | overlap | -1.5 % | overlap |
| Round trip, both on CPU 1 | `64 bytes, receive + reply` | +1.6 % | apart | -2.1 % | apart |
| Round trip, both on CPU 1 | `64 bytes, reply_wait` | +1.6 % | overlap | -1.3 % | overlap |
| Round trip, both on CPU 1 | `64 bytes, reply_wait, plain` | +0.5 % | overlap | -1.9 % | apart |
| Round trip, both on CPU 1 | `256 bytes, receive + reply` | +1.1 % | apart | -1.1 % | apart |
| Round trip, both on CPU 1 | `256 bytes, reply_wait` | +0.9 % | overlap | -0.7 % | overlap |
| Round trip, both on CPU 1 | `256 bytes, reply_wait, plain` | -0.0 % | overlap | -0.3 % | overlap |
| Round trip, CPU 1 and CPU 2 | `8 bytes, receive + reply` | -0.6 % | overlap | -0.2 % | overlap |
| Round trip, CPU 1 and CPU 2 | `8 bytes, reply_wait` | -0.3 % | overlap | -0.1 % | overlap |
| Round trip, CPU 1 and CPU 2 | `8 bytes, reply_wait, plain` | +0.2 % | overlap | +0.0 % | overlap |
| Round trip, CPU 1 and CPU 2 | `64 bytes, receive + reply` | -0.2 % | overlap | -0.3 % | overlap |
| Round trip, CPU 1 and CPU 2 | `64 bytes, reply_wait` | -0.1 % | overlap | +0.0 % | overlap |
| Round trip, CPU 1 and CPU 2 | `64 bytes, reply_wait, plain` | +0.0 % | overlap | +0.0 % | overlap |
| Round trip, CPU 1 and CPU 2 | `256 bytes, receive + reply` | -0.1 % | overlap | -0.2 % | overlap |
| Round trip, CPU 1 and CPU 2 | `256 bytes, reply_wait` | -0.0 % | overlap | -0.1 % | overlap |
| Round trip, CPU 1 and CPU 2 | `256 bytes, reply_wait, plain` | +0.2 % | apart | +0.1 % | overlap |

No cause is claimed. The two are builds of different code, and the layout of the code
alone moves such figures ([example](../no-execute-1693/ipc-layout/README.md): 0.6 to
0.7 % on `bench ipc same`). The cooling of pi-5-2 differed as well.

## One run at the Jetson's idle clocks

**This is one run on one cold boot, not an n=5 result, and it was made at
`417febf3a` only.** Board jetson-nano-1, the image of the earlier series, 2026-12-23, clock mode `auto` with nothing else running: CPU 729 MHz,
EMC 204 MHz. The captures hold the output of the three commands only: the image and
the cold boot are as recorded when the run was made, and cannot be read from them.

| File in [`jetson-nano-1-idle/`](jetson-nano-1-idle/) | Command |
|---|---|
| `clocks-before.txt` | `clocks` |
| `ubench-idle.txt` | `ubench` |
| `clocks-after.txt` | `clocks` |

`clocks` shows the same rates and the same count of clock changes (5) before and
after, so the clock governor did not raise the clocks during the run. The output of
`ubench` was captured in 0.8 s.

ns, the mean of this run beside the mean of the earlier series' five boots at
`clocks fixed`:

| | Line | idle clocks, one run | `clocks fixed`, n=5 | Idle, against the limit |
|---|---|---:|---:|---|
| System call | `null (today's path)` | 218.2 | 92.0 |  |
| System call | `+ branch history cleared` | 349.7 | 145.1 |  |
| System call | `+ handle, 16 bytes in` | 396.2 | 164.6 | within (600) |
| System call | `+ handle, 256 bytes in` | 417.4 | 173.3 | within (600) |
| System call | `SYS_YIELD, none ready` | 514.1 | 291.6 |  |
| Round trip, both on CPU 1 | `8 bytes, receive + reply` | 3325.4 | 1391.3 | within (4000) |
| Round trip, both on CPU 1 | `8 bytes, reply_wait` | 2864.5 | 1215.1 |  |
| Round trip, both on CPU 1 | `8 bytes, reply_wait, plain` | 2624.9 | 1121.0 |  |
| Round trip, both on CPU 1 | `64 bytes, receive + reply` | 3704.1 | 1553.3 | within (4000) |
| Round trip, both on CPU 1 | `64 bytes, reply_wait` | 3254.9 | 1383.2 |  |
| Round trip, both on CPU 1 | `64 bytes, reply_wait, plain` | 3044.1 | 1294.1 |  |
| Round trip, both on CPU 1 | `256 bytes, receive + reply` | 5057.3 | 2117.8 | OVER (4000) |
| Round trip, both on CPU 1 | `256 bytes, reply_wait` | 4604.7 | 1957.8 |  |
| Round trip, both on CPU 1 | `256 bytes, reply_wait, plain` | 4433.4 | 1881.4 |  |
| Round trip, CPU 1 and CPU 2 | `8 bytes, receive + reply` | 6086.2 | 2851.6 |  |
| Round trip, CPU 1 and CPU 2 | `8 bytes, reply_wait` | 6203.9 | 2878.2 |  |
| Round trip, CPU 1 and CPU 2 | `8 bytes, reply_wait, plain` | 5894.1 | 2732.1 |  |
| Round trip, CPU 1 and CPU 2 | `64 bytes, receive + reply` | 6742.5 | 3106.3 |  |
| Round trip, CPU 1 and CPU 2 | `64 bytes, reply_wait` | 6730.7 | 3091.5 |  |
| Round trip, CPU 1 and CPU 2 | `64 bytes, reply_wait, plain` | 6457.1 | 2981.6 |  |
| Round trip, CPU 1 and CPU 2 | `256 bytes, receive + reply` | 8221.5 | 3752.2 |  |
| Round trip, CPU 1 and CPU 2 | `256 bytes, reply_wait` | 8203.0 | 3731.0 |  |
| Round trip, CPU 1 and CPU 2 | `256 bytes, reply_wait, plain` | 7983.1 | 3641.7 |  |
