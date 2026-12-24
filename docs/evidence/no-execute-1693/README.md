# Decode speed on a Pi 5 with 2 MB blocks in the first GB (#1693 part 1)

Three sessions on pi-5-2 on 2026-12-23, before the shared boot series
(`../series-1693-1812/`). Question: does mapping the first GB with 2 MB blocks
instead of one 1 GB block cost decode speed? Result and tables: PR #1828.

| Folder | Images | Boots | What |
|---|---|---|---|
| `session-1/` | `o` = 52b18b80 (before), `f` = 10d1845f (after), hashes in `HASHES.txt` | 3 per image | one request discarded, five timed; boots 5 and 6 with the weights in two places; boot 6 with 24 further requests |
| `session-2/` | the same two | 5 per image, alternating | seven requests per boot, back to back; `RESULTS.txt` has one line per boot |
| `part1-head/` | dce0d39e9 (#1828 before `main` was merged in) | 2 | `bench context`, `bench ipc`, seven requests with the console recorded |

In sessions 1 and 2 the console was recorded up to the prompt only, so their delays
can't be matched with `mailbox: slow reply` lines (#1732). In `part1-head/` they are:
6 delays and 6 lines in boot 1, 9 and 9 in boot 3. Boots 2 and 4 of that session ran an
image of another branch and are not here.

All three sessions ran on the old power supply, a generic 5 V / 3 A USB-C charger (15 W).
The owner swapped the supplies of the Pi 5 boards on 2026-12-24 at about 04:40 UTC;
details in `../series-1693-1812/README.md`.

Two later questions from the shared series have their own folders, both from 2026-12-24:

- `drift/`: the decode that gets about 1 % slower once the board is warm (pi-5-1).
- `ipc-layout/`: `bench ipc same`, 0.6 % slower on jetson-nano-1.

Part 2 (code read-only, constants and data not executable, PR #1843) has its boot series
and its relink test in `part2/`, with a README of its own.

LAN addresses are replaced by `<board>`, MAC addresses by `<mac>`.
`measure-session-1.py` is the script of session 1 with its paths made relative to the
repository.
