# Power cuts during `kernel promote` on pi-5-2 (#1552)

Procedure for the hardware check of the one-write kernel switch. Results go in
`RESULTS.md` beside this file. Pass rule: every boot after a cut reaches
`slmos>` and `kernel status` names one of the two test builds. One failure
stops the run: the board is left as it is and reported.

**`kernel activate` is never run here.** pi-5-2's card has no `tryboot.txt`,
and arming tryboot without it has wedged a Pi 5 (#462). Promote does not need
it.

## Why a stretched build

Promote makes about 45 block writes with these images, and they take
milliseconds in all. The
power plug answers in a second or so, so a cut on the normal build lands before
or after the writes, hardly ever between them. Validation builds use two
options, both off by default:

- `PROMOTE_STRETCH_MS=<n>` waits `n` ms before every block write of a promote
  and prints `[promote-cut] W<k> wait lba=... <step>`, `W<k> go` and
  `W<k> done rc=0`.
- `PROMOTE_HAMMER_SWITCH=ON` replaces the wait before the switch write with four
  times that time (6 s at 1500 ms) of rewriting that sector, alternately with
  the new and the old contents. Both are valid at that point, and a cut then
  lands inside a real write of the sector, which a plain wait does not test.

Apart from those extra rewrites of the switch sector, the order and contents of
promote's writes are the same as in the normal build. The time between them is
not. A stretched image prints `[promote-cut] VALIDATION BUILD: ...` at boot and
in `kernel status`. Results from these builds are labelled
"stretched".

## Images

Two committed heads, so that `kernel status` shows different shas:

| Name | Commit | Options |
|---|---|---|
| A | the PR head | `PROMOTE_STRETCH_MS=1500 PROMOTE_HAMMER_SWITCH=ON` |
| B | the PR head plus one empty commit | the same |
| NA, NB | the same two commits | none (normal build) |

```bash
make kernel PLATFORM=RASPI5 KERNEL_BUILD_DIR=build/kernel-1552-a \
  EXTRA_KERNEL_CMAKE_ARGS="-DPROMOTE_STRETCH_MS=1500 -DPROMOTE_HAMMER_SWITCH=ON"
```

For each image, write a sidecar holding the first 64 characters of
`sha256sum slmos.bin` and a newline. Boot each image once as
`kernel_2712.img` before the first cut: a cut result means nothing if an image
cannot boot by itself.

## Before the run

1. Claim pi-5-2 and read the custody block. Power off. `sdwire_info`,
   `sdwire_ls`, `sdwire_hash` of `kernel_2712.img` and `config.txt`. No
   `autoboot.txt` may be active.
2. Make sure that the board's own kernel is on the card under another name. It
   is the way back after a failure. On pi-5-2 it already was, as
   `kernel_2712.img.asfound` (sha256 `7218fe57...`); nothing here touches it.
3. Install A as `kernel_2712.img`. Record the change.

## First: one normal promote, no cut

The SD driver's `sync` now sends CMD13 and fails if the card does not answer
"ready". No real card has seen that yet. Before any cut, with a normal image:

1. Install NA as `kernel_2712.img`, boot it, and check its sha.
2. Put NB's image in `/mnt/files`: boot a carrier image once, which is NA's
   source with NB's `slmos.bin` embedded through the build option
   `USER_HEF_BLOB`, and which writes it to `/mnt/files/user.hef` at boot. Run
   `kernel stage /mnt/files/user.hef`, then
   `kernel status`, `kernel promote` and `kernel status` again. Every command
   must succeed, without an `sdhci:` error and without a warning. Time the
   promote.
3. Power-cycle. NB must boot and nothing may be staged.

Any error here stops the run. This is also the only time that `/mnt/files` is
written: during the trials nothing writes to it, because FatFs calls from
different features are not serialized (#802).

## One trial

1. With the board off, copy the image that is not active to `tryboot.img` and
   its sidecar to `tryboot.sha`. The card must be clean (step 7 of the trial
   before).
2. Power on, wait for `slmos>`, run `kernel status`: running sha, staged image
   present.
3. Do one uncut promote first and time it: `BEGIN` to `END` is the duration
   `D`. Trials draw the cut time from a uniform distribution over 0 to `D`,
   with a recorded seed, for 10 of the 20 stretched trials. The other 10 are
   aimed at the switch: uniform over the middle 4 s of its 6 s of rewriting.
   The delay between the `power_off` call and the last console output is
   measured on the first trials and subtracted from later draws.
4. Send `kernel promote`, capturing the console until the drawn time, then
   `power_off`. Record the server time of both calls and the last marker
   captured.
5. The serial capture ends before the power does, so the last marker is a lower
   bound. The card gives the position: with the board off, `sdwire_ls` and
   `sdwire_hash` of `kernel_2712.img`, `kernel_2712.old`, `tryboot.img` and
   `tryboot.sha`. Read only.

   | `kernel_2712.img` | `tryboot.img` | `kernel_2712.old` | Cut position |
   |---|---|---|---|
   | old | new | absent | before or during `create-old-name` |
   | old | new | empty | before `name-old-kernel` |
   | old | new | old | before or inside `SWITCH` |
   | new | new | old | inside `SWITCH`, or after it and before the staged name is emptied |
   | new | empty or absent | old | `clean-up` |
   | new | absent | absent | finished, or freeing the old kernel |

6. Stay off for at least 20 s, then power on. Capture the boot to `slmos>` and
   run `kernel status`. The running sha must be the one the card showed. This
   boot is the trial's result.
   `kernel status` must also warn whenever `kernel_2712.old` was on the card.
7. Run `kernel rollback` before anything writes to the card from outside.
   Names can share clusters after a cut. Replacing, renaming or deleting
   `kernel_2712.img`, `tryboot.img` or `kernel_2712.old` from the SDWire host,
   or an `fsck` there, can then damage the kernel. pi-5-2 also holds Pi OS,
   which can run `fsck` on this partition while it boots, so Pi OS must not be
   booted during the run. Check with `kernel status` that the warning is gone
   and nothing is staged, then power off.

## Count

- 20 trials on the stretched build, alternating A and B.
- 4 trials on the normal build (NA, NB), cut at random within the seconds that
  promote takes there, most of which is reading the image for its checksum.

Expected positions on the stretched build: promote makes 43 to 45 writes
(the number depends on the image's and the card's clusters), so `D` is about
80 s, of which the switch takes 6 s. About 1 of the 10 uniform
draws and most of the 10 aimed ones should land inside the rewriting, so about
9 in all. If fewer than 6 do after 20 trials, more aimed trials are run until
6 have. Each adds about 900 to 1700 writes of one
sector.

## What is not checked

The card is never mounted on the host, and neither labctl nor SLM-OS has a FAT
checker. Lost clusters and cross-linked chains elsewhere on the card are
therefore **not** looked for. What is checked: the kernel boots, the files'
hashes are right, and `config.txt` and the other firmware files keep their
hashes from before the run. `RESULTS.md` says this too.

`RESULTS.md` lists every trial with its drawn time, the call times, the last
marker, the card state, the booted sha and pass or fail, and the number of cuts
before, inside and after `SWITCH`.

## After the run

With the card clean after the last rollback, leave NA or NB as
`kernel_2712.img`, hash every file again and compare with the hashes from before
the run, boot once, and power off. Delete the staged images on the lab host. The
board's own kernel goes back when no later run needs the card: board off, rename
`kernel_2712.img.asfound` to `kernel_2712.img`, check its hash.
