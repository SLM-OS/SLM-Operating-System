# Power cuts during `kernel promote` on pi-5-2 (#1552)

Procedure for the hardware check of the one-write kernel switch. Results go in
`RESULTS.md` beside this file. Pass rule: every boot after a cut reaches
`slmos>` and `kernel status` names one of the two test builds. One failure
stops the run: the board is left as it is and reported.

**`kernel activate` is never run here.** pi-5-2's card has no `tryboot.txt`,
and arming tryboot without it has wedged a Pi 5 (#462). Promote does not need
it.

## Why a stretched build

Promote makes about 20 block writes, and they take milliseconds in all. The
power plug answers in a second or so, so a cut on the normal build lands before
or after the writes, hardly ever between them. Validation builds use two
options, both off by default:

- `PROMOTE_STRETCH_MS=<n>` waits `n` ms before every block write of a promote
  and prints `[promote-cut] W<k> wait lba=... <step>`, `W<k> go` and
  `W<k> done rc=0`.
- `PROMOTE_HAMMER_SWITCH=ON` spends the wait before the switch write rewriting
  that sector, alternately with the new and the old contents. Both are valid
  at that point, and a cut then lands inside a real write of the sector, which
  a plain wait does not test.

Apart from those extra rewrites of the switch sector, the order and contents of
promote's writes are the same as in the normal build. The time between them is
not. Results from these builds are labelled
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
2. Copy the board's own kernel to `kernel_2712.img.pre-1552`. It is the way
   back after a failure.
3. Install A as `kernel_2712.img`. Record the change.

## One trial

1. With the board off, copy the image that is not active to `tryboot.img` and
   its sidecar to `tryboot.sha`. The card must be clean (step 7 of the trial
   before).
2. Power on, wait for `slmos>`, run `kernel status`: running sha, staged image
   present.
3. Do one uncut promote first and time it: `BEGIN` to `END` is the duration
   `D`. Trials draw the cut time from a uniform distribution over 0 to `D`,
   with a recorded seed. Half of the draws are confined to the span of the
   writes from `name-old-kernel` to the first `clean-up` write, so that the
   steps around the switch get enough cuts.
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
   | old | new | old | before or at `SWITCH` |
   | new | new | old | after `SWITCH`, before the staged name is emptied |
   | new | empty or absent | old | `clean-up` |
   | new | absent | absent | finished, or freeing the old kernel |

6. Stay off for at least 20 s, then power on. Capture the boot to `slmos>` and
   run `kernel status`. The running sha must be the one the card showed. This
   boot is the trial's result.
7. Run `kernel rollback` before anything else touches the card. After a cut,
   `tryboot.img` can share the active kernel's clusters, and overwriting it
   from the SDWire host would then destroy the kernel. Check with
   `kernel status` that nothing is staged, then power off.

## Count

- 20 trials on the stretched build, alternating A and B.
- 4 trials on the normal build (NA, NB), cut at random within the seconds that
  promote takes there, most of which is reading the image for its checksum.

`RESULTS.md` lists every trial with its drawn time, the call times, the last
marker, the card state, the booted sha and pass or fail, and the number of cuts
before, at and after `SWITCH`.

## After the run

Restore `kernel_2712.img.pre-1552` to `kernel_2712.img`, check its hash, delete
the files added here, boot once, and release with the fingerprints.
