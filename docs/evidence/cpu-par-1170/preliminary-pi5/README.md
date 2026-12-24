# Preliminary Pi 5 run of the threaded CPU path (#1170)

pi-5-1, 2026-12-22 (UTC), one cold boot per clock. The images are a local trial
merge of this branch (4910eca5) with #1633 (06e6fc5b), so these are not final
figures. The table and what follows from it are in
[a comment on #1170](https://github.com/SLM-OS/SLM-Operating-System/issues/1170#issuecomment-7937895957).

| File | Image | Content |
|---|---|---|
| `boot1-2400mhz.txt` | trial 5cae4b7c, sha256 `78163dfe...` | 1, 2 and 4 threads, WFE and spin waits at 4, the same-text check on four prompts, stop and kill at 4 threads, 3 threads |
| `boot2-1500mhz-k1-k2.txt` | throwaway 6c2d552d, sha256 `bbf4fc04...` | 1 and 2 threads. The 3-thread run at the end was cut off by a time limit on the host |
| `boot2-1500mhz-k3-k4-k2.txt` | the same boot | 3, 4 and again 2 threads |
| `clock-1500mhz.diff` | | the one change of the throwaway image |
| `par_run.py`, `par_sum.py` | | the driver, and the figures of a `poll` run from its capture |

**Under-voltage.** With 3 and 4 threads at 2.4 GHz the throttle word read
0x50005: under-voltage and throttled. At 1.5 GHz it was 0x0 in every reading.
It is the likely cause of 4 threads being slower than 3 at 2.4 GHz: at 1.5 GHz
they are faster (64.23 against 59.36 tok/s), and a chunk with 4 threads took
the same time at both clocks (7.3 and 7.4 µs). The board was on a generic 5 V /
3 A (15 W) USB-C charger. That supply as the reason for the under-voltage is
likely, not shown: no run with another one existed when this was written. On a
27 W supply the same board later read 0x0 with up to 4 threads
([runs of 2026-12-24](../pi-5-1-27w/README.md)).

**The clock reading does not show it.** `thermal` read 2400 MHz measured in the
same output as 0x50005.

**Open observation.** At 1.5 GHz the fourth thread adds only 8 %. Chunks get
slower on every lane as threads are added. The reason was not tested.

**One run was discarded.** Between the two files of the second boot, a run sent
its prompts to the session that the cut-off run had left open, with 3 threads
and without a reset. The driver now stops unless its session is number 0.
