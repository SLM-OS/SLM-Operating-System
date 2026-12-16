# Power cuts during `kernel promote` on pi-5-2: results (#1552)

Two runs on 2026-12-16, both by the procedure in `PROCEDURE.md`. The first, 24
cuts from 13:05 to 14:21 UTC, used images of `d0966da8` and is described first.
The second, 7 cuts from 15:58 to 16:24 UTC, repeated it on `369ad38e`, after
`main` with #1577 was merged: see "Repeat on the merged head".

**24 cuts, 24 counted, 24 boots to `slmos>`.** After every cut
`kernel_2712.img` was one of the two test images, whole (sha256), and
`kernel status` after the boot named that image's commit. 11 boots ran the old
kernel and 13 the new one. No trial was void: the console showed the command's
echo, and on the stretched build also `BEGIN`, in all of them.

| | Cuts | Old kernel booted | New kernel booted |
|---|---|---|---|
| Before the switch | 5 (2 stretched, 3 normal) | 5 | 0 |
| While the switch sector was being rewritten | 12 (stretched) | 6 | 6 |
| After the switch, during clean-up | 7 (6 stretched, 1 normal) | 0 | 7 |

## Images

| Name | Commit | Build | sha256 |
|---|---|---|---|
| A | `d0966da8` | stretched | `930797584a2d3005...` |
| B | `ac3dbf6c` (`d0966da8` plus an empty commit, not pushed) | stretched | `227d03f8cfb39f6c...` |
| NA | `d0966da8` | normal | `470a52ef049511ff...` |
| NB | `ac3dbf6c` | normal | `8560e04aa64c2ff9...` |

Every image booted once by itself before the first cut.

## Uncut promotes

- Normal build, from `kernel stage` of NB in `/mnt/files`: stage 7.9 s, promote
  9.5 s, no `sdhci:` error, NB booted. This was the first time a real card
  answered the CMD13 check in `sync`.
- Stretched build, twice: 45 and 43 block writes, about 81 s and 78.6 s. The
  switch sector was rewritten 1668 and 921 times in its 6 s. From sending the
  command, the first write came at 6.2 s, the rewriting began at 9.2 s and the
  clean-up at 15.2 s.

## Trials

Times are seconds after `kernel promote` was sent. "Achieved" is the interval
in which the plug's power reading fell: from labctl's call times and its stored
readings (about 3 a second). `*` marks trials whose readings were not looked
at; their interval is the capture time plus the widest delay seen in the
others. The board can run a little longer on its supply's charge. `U` is drawn
over the whole promote, `S` aimed at the switch, `N` the normal build.
"Last marker" is from the console, whose capture ends 2 to 4 s before the
power does, so it is a lower bound.

| # | Kind | Drawn | Achieved | Active → staged | Last marker | `kernel_2712.img` | `.old` | `tryboot.img` | Cut | Booted | Warning | Result |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | U | 72.91 | 72.5-75.1* | A → B | W38 clean-up | B | absent | absent | after | B (new) | no | pass |
| 2 | S | 12.41 | 12.6-13.2 | B → A | W3 SWITCH | B | B | A | inside | B (old) | yes | pass |
| 3 | U | 9.52 | 9.3-10.2 | B → A | W1 create-old-name | B | empty | A | before | B (old) | yes | pass |
| 4 | U | 13.46 | 13.2-14.4 | B → A | W3 SWITCH | B | B | A | inside | B (old) | yes | pass |
| 5 | U | 14.31 | 14.4-15.4 | B → A | W3 SWITCH | B | B | A | inside | B (old) | yes | pass |
| 6 | S | 10.22 | 10.3-11.1 | B → A | W1 create-old-name | B | B | A | inside (by time) | B (old) | yes | pass |
| 7 | S | 13.93 | 13.6-14.9 | B → A | W3 SWITCH | A | B | A | inside | A (new) | yes | pass |
| 8 | U | 44.67 | 44.3-46.9* | A → B | W19 clean-up | B | absent | absent | after | B (new) | no | pass |
| 9 | S | 13.38 | 13.1-14.0 | B → A | W3 SWITCH | A | B | A | inside | A (new) | yes | pass |
| 10 | U | 73.18 | 72.8-75.4* | A → B | W38 clean-up | B | absent | absent | after | B (new) | no | pass |
| 11 | U | 68.22 | 67.8-70.4* | B → A | W35 clean-up | A | absent | absent | after | A (new) | no | pass |
| 12 | S | 11.52 | 12.1-12.6 | A → B | W2 name-old-kernel | B | A | B | inside | B (new) | yes | pass |
| 13 | S | 11.48 | 11.1-11.8 | B → A | W2 name-old-kernel | B | B | A | inside (by time) | B (old) | yes | pass |
| 14 | S | 12.04 | 11.8-13.1 | B → A | W3 SWITCH | A | B | A | inside | A (new) | yes | pass |
| 15 | U | 53.97 | 53.6-56.2* | A → B | W25 clean-up | B | absent | absent | after | B (new) | no | pass |
| 16 | S | 10.65 | 10.5-11.2 | B → A | W2 name-old-kernel | B | B | A | inside (by time) | B (old) | yes | pass |
| 17 | U | 61.46 | 61.1-63.7* | B → A | W31 clean-up | A | absent | absent | after | A (new) | no | pass |
| 18 | S | 11.77 | 11.8-12.9 | A → B | W3 SWITCH | B | A | B | inside | B (new) | yes | pass |
| 19 | U | 0.14 | 4.3-4.8 | B → A | BEGIN | B | absent | A | before | B (old) | no | pass |
| 20 | S | 12.98 | 13.1-13.5 | B → A | W3 SWITCH | A | B | A | inside | A (new) | yes | pass |
| 21 | N | 1.56 | 3.0-3.6 | NA → NB | echo | NA | absent | NB | before | NA (old) | no | pass |
| 22 | N | 3.52 | 3.3-4.3 | NA → NB | echo | NA | absent | NB | before | NA (old) | no | pass |
| 23 | N | 8.52 | 8.7-9.9 | NA → NB | echo | NB | NA | absent | after | NB (new) | yes | pass |
| 24 | N | 0.55 | 2.9-3.8 | NB → NA | echo | NB | absent | NA | before | NB (old) | no | pass |

How the position was decided:

- 9 of the 12 cuts inside the rewriting are certain: either the console had
  shown the switch step and the card still held the old contents (2, 4, 5), or
  the card held the new contents with the staged name still there, at a time
  before the clean-up (7, 9, 12, 14, 18, 20).
- The other 3 (6, 13, 16, "by time") had the old contents, and the power went
  after 10.3 s, when the uncut promotes had been rewriting since 9.2 s.
- Whether the power went during the transfer of a sector or between two of them
  cannot be seen from outside.

Every boot reached the prompt 14.1 to 14.7 s after the capture started.
`kernel status` warned in exactly the trials where `kernel_2712.old` was on the
card. `kernel rollback` cleaned up every time; in trials 7, 9, 12, 14, 18, 20 and
23 it reported that the promote had already switched. After it, `kernel status`
showed nothing staged and no warning.

## The card afterwards

- `kernel_2712.img` is NB (`8560e04a...`). It booted once more after the last
  trial, with nothing staged and no warning. No `tryboot.*` or
  `kernel_2712.old` is left.
- The other 26 files hashed before the run (firmware, device trees,
  `config.txt`, the armstubs, the model files, `kernel_2712.img.prev` and the
  board's own kernel, `kernel_2712.img.asfound`, `7218fe57...`) have the same
  sha256 as before.
- The board was left off. The board's own kernel goes back by renaming
  `kernel_2712.img.asfound`.

## Deviations and oddities

- The boot of NB during the preparation came 15 to 17 s after the last card
  access instead of 20. Every boot after a cut had at least 21 s.
- The normal build prints no markers, so for trials 21 to 24 the only sign that
  promote had started is the echo of the command. In 21, 22 and 24 the
  card was still unchanged. Their cuts came while the image was being read for
  its checksum, or before that.
- The rollback after trial 15 (13:54:22) printed `mailbox: no response (status
  EMPTY throughout budget)` and `clearing tryboot flag failed (rc=-1)`. The card
  was clean and the next boots showed nothing of the kind. This is the rare
  mailbox timeout of #1280, not part of promote.

## Repeat on the merged head (`369ad38e`)

The images of the first run come from before #1577 was merged. `kernel_cmd.c`,
`fat_entry.c`, FatFs and its `diskio.c` did not change with the merge. Two things
the first run depended on did:

- `kernel/drivers/sdhci.c`: a read or write now fails at the first data error
  that the controller reports, instead of at a timeout, and the driver then
  resets the lines. Without an error it sends the card the same commands in the
  same order.
- Boot: `/mnt/files` is now a file on this card, `0:/slmstore/files.lfs`. In the
  first run it was a RAM disk. The first boot after a cut can therefore write to
  the card before anyone runs `kernel rollback`; it creates the 32 MB file if
  there is none.

So 7 more cuts were made with the stretched build, 4 aimed at the switch and 3
at the clean-up. In 3 of them the store was on the card with a file in it; in the
other 4 it was deleted just before the promote. **All 7 booted to `slmos>` at the first
power-on.** Every time `kernel_2712.img` was one of the two test images, whole
(sha256): after the cut, after the first boot and after `kernel rollback`.

| Image | Commit | Build | sha256 |
|---|---|---|---|
| A | `369ad38e` | stretched | `5b0794bf868543b9...` |
| X | `f901dd52`: `369ad38e` plus a test command, not pushed | stretched | `55ba00a4eeffb11f...` |
| N | `369ad38e` | normal | `e89e5f62707d1e29...` |

X adds `kernel delstore`, which deletes `0:/slmstore/files.lfs` and nothing else;
the promote code is the same. It is needed because every boot of `369ad38e`
creates the store, and deleting it from the lab host after the cut would have
been a host write to a card with an unfinished promote. In the "deleted" trials
X therefore ran the promote that was cut, and A, the plain `369ad38e`, was the
kernel that booted afterwards and created the store.

| # | Store | Aimed at | Achieved (s) | Active → staged | Last marker | `kernel_2712.img` | `.old` | `tryboot.img` | Cut | Booted | Store after the cut |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | with a file | switch | 13.1-13.8 | A → X | W3 SWITCH | X | A | X | inside | X (new) | file reads back |
| 2 | with a file | switch | 13.4-14.4 | X → A | W3 SWITCH | X | X | A | inside | X (old) | file reads back |
| 3 | deleted | switch | 13.4-14.0 | X → A | W3 SWITCH | A | X | A | inside | A (new) | created, mounts again |
| 4 | deleted | switch | 13.3-14.4 | X → A | W3 SWITCH | A | X | A | inside | A (new) | created, mounts again |
| 5 | with a file | clean-up | 30.5-31.3 | A → X | W10 clean-up | X | absent | absent | after | X (new) | file reads back |
| 6 | deleted | clean-up | 16.8-17.5 | X → A | W3 SWITCH | A | X | A | end of the switch | A (new) | created, mounts again |
| 7 | deleted | clean-up | 47.3-48.0 | X → A | W21 clean-up | A | absent | absent | after | A (new) | created, mounts again |

- The file was one line with a random word, written with `append` just before
  the promote. `append` closes the file, which saves it to the card.
- "Created" means that `/slmstore` was empty after the cut, that the next boot
  printed `no store on the SD card, starting a new, EMPTY one` and `new store
  saved`, and that the file was then there with 32 MB. "Mounts again" means
  that a further boot mounted it without those lines. In trials 4, 6 and 7 this
  further boot came before `kernel rollback`. In trial 3 the console lines of
  that boot were not captured, and the boot that shows it came after the
  rollback.
- In trials 3, 4 and 6 the store was created while `kernel_2712.img` and
  `tryboot.img` still shared their clusters. In trial 7 it was created after a
  cut halfway through freeing the old kernel.
- Trial 6 missed its aim. `tryboot.img` was still whole, and the first write of
  the clean-up changes its entry, so that write had not reached the card.
  Trial 7 was added for this reason, as a seventh cut to the six planned. It
  is the only one of the "deleted" trials that was cut in the clean-up.
- `kernel status` warned in trials 1, 2, 3, 4 and 6, where the staged name and
  `kernel_2712.old` were left, and not in 5 and 7. `kernel rollback` cleaned up
  in those five and had nothing to do in the other two. The captured console
  output shows no `sdhci:` error.
- The first boots took 14.5 to 17.8 s to the prompt; the longest was trial 6.

Deviations:

- The first boot after cut 4 came less than 10 s after the last card access,
  and the second boot in trial 1 about 17 s after it, instead of 20 s. Both
  booted. The wait guards against boots that fail for a reason outside this
  change, so a short one does not make the result easier to pass.
- In trial 4 a stray `{` on the serial line spoiled the `kernel status` before
  the promote. The promote itself was received and ran.

The card after the repeat: `kernel_2712.img` is N (`e89e5f62...`), which booted
once with nothing staged and no warning. `tryboot.*`, `kernel_2712.old` and
`slmstore/files.lfs` are gone. The same 26 other files as in the first run have
the same sha256 as before it. The board was left off.

Not repeated on `369ad38e`: cuts before the switch, and cuts of the normal
build.

## What was not checked

- No FAT checker ran on the card: neither labctl nor SLM-OS has one. Lost
  clusters and cross-linked chains outside the files hashed above were not
  looked for.
- One board and one card. Another card may handle a cut during a block write
  differently.
- `kernel activate` was not run (#462, #1572).
- One of the mutations used to check the QEMU tests, M1, is caught by no test:
  removing only the `CTRL_SYNC` at the start of `repoint_sector()`
  (`kernel/src/fat_entry.c`). Every step before the switch already ends with its
  own sync and nothing is written in between, so that call changes nothing
  today. It guards against a later caller that does not sync. These power cuts
  do not test it either.
