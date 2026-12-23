# Image or time? SD failures and silent boots on pi-5-1 (#1663, #1195, #1170)

**Status: stopped at boot 1 of 8, a silent boot on `main`. No model load was reached, so the question about the SD read failures is still open.** The same plan was run after the card and the SDWire had been reseated: [eight good boots](../pi-5-1-after-reseat/README.md).

Plan: `main`, branch, branch, `main`, `main`, branch, branch, `main`, with the image written to the card before every boot, 75 s off and one model load per boot. A second silent boot was a stop condition. Same images and the same 15 W charger as in [the speed series](../speed-4f933bc2/README.md): `main` `4215b686` (sha256 `810dac65e2e9a47d...`), branch `4f933bc2` (`2de9ea7782523c4f...`).

| Boot | Image | Card write and hash | Off before power-on | Result |
|---|---|---|---|---|
| a1, 2026-12-22 21:32 UTC | `main` | written, hash right before and after the boot | about 4 min 40 s: the board was off already, 75 s could not be kept for the first boot | no console output in 360 s, no answer to telnet or ping |

The same `main` image had booted twice at 21:13 and 21:16.

## The last six power-ons of the board

| Time (UTC) | Image | Card moved to the host and back since the last boot | Result |
|---|---|---|---|
| 21:13 | `main` | yes | prompt, model loaded |
| 21:16 | `main` | no | prompt, model loaded |
| 21:18 | branch | yes | prompt, model load failed after 1.1 s |
| 21:20 | branch | no | prompt, model load failed after 10.2 s |
| 21:21 | branch | no | silent |
| 21:32 | `main` | yes | silent |

- **The branch image is not needed for a silent boot.** `main` had one too.
- Silent boots came with and without a round trip of the card.
- The change from good to bad falls together with the change of the image and with the time, so these six do not separate the two.

## Load counts, first load of each cold boot

pi-5-1, SmolLM2 from the 160 MB store, all loads with a record since 2026-12-21.

| Images | Loaded | Failed |
|---|---|---|
| `main` (`a756753f` 3, `50548717` 2, `4215b686` 2) | 7 | 0 |
| other images without the worker pool (`e57c0e1a` 1 of 2 failed, `80fbf58d` 3, `b549db3c`, `387fd3fc`, `525bdddc`, `df15316f`) | 8 | 1 |
| images with the worker pool (`5cae4b7c`, `6c2d552d`, `913a45c9` 1 of 2 failed, `4f933bc2` 2 of 2 failed) | 3 | 3 |

Sources: `../../neon-rest-1633/raw/`, `../preliminary-pi5/`, `../merged-pi5/`, `../speed-4f933bc2/`, and #1663 for the good second boot of `e57c0e1a`.

- **Shown:** the fault happens without the worker pool (`e57c0e1a`).
- **Not shown:** that the pool makes it more frequent. The rates differ (1 of 16 without, 3 of 6 with), and Fisher's exact test, one-sided, gives p = 0.046. But the test was chosen after seeing the data, the boots were not in random order, and two of the three failures are consecutive boots within two minutes, just before the silent boots. A card or contact that got worse at that time would give the same counts.

## The two ELF files, what the SD read path uses

- **No buffer address reaches the SD controller.** The driver copies each word from the data port with the CPU (`op_copy_block`, `kernel/drivers/sdhci.c:573`); there is no DMA and no descriptor. The CRC is checked by the controller; the driver only reads the result.
- **Same code.** `kernel/drivers`, `kernel/fs` and `kernel/mm` are identical in source. `sdhci_run` (about 600 instructions, with the step functions inlined), `sdhci_set_clock`, `sdhci_blkdev_read` and `sdhci_blkdev_prog` have the same instructions except for the addresses of strings and of the statistics. `sdhci_run` is at 0x100ee4 on `main` and 0x102424 on the branch, the same offset in a 64-byte line.
- **Same heap.** The load buffer comes from `pmm_alloc_pages` (`kernel/src/slm_shell.c:288`). `__kernel_end` is 0x2bf3000 in both, and both consoles print that heap start. The address of the buffer itself was not printed.
- **Static data.** The littlefs state with its read buffers (`mounts`) moved from 0xc66160 to 0xc667e0 (+0x680). The pool's data (`lost_task` to `step`, 0xc5ce48 to 0xc5d478) is about 37 KB before it and about 250 KB before the driver's `g_stats`. The pool has no static stacks.
- **Nothing of the pool runs during a load.** Its workers are created at the first split loop of a prompt (`spawn_worker` from `post`, `kernel/src/cpu_par.c`), and there is no init call. `slm threads` after the failed load of boot 3 showed 0 workers, 0 tasks and 0 loops. The branch adds no timer and no clock change; the only call into the pool outside of `slm` commands is on the fault-dump path (`fault_dump.c:220`).
- **Same boot.** The consoles of boot 2 (`main`) and boot 3 (branch) are equal up to the shell prompt, except for the build line, the ends of `.text`, `.data` and one duration.

What remains different is the image itself: 20 KB longer, with code and read-only data at other addresses. An effect of that on timing is not excluded.

## After a failed read

From `sdhci.c`: a data error resets the CMD and DAT lines and sends CMD12 (`op_data_error`). Here CMD12 got a command timeout, and `op_cmd_step` then resets only the CMD line. The next CMD18 timed out as well, and from then on DAT stayed busy. Nothing re-initialises the card. This describes why the card stays unusable, not why the first CRC error came.
