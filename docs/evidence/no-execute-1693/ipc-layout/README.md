# `bench ipc same` on jetson-nano-1: 0.6 % slower, from addresses (#1693 part 1)

The shared series showed `bench ipc same` at 692.2 ns on plain main and 696.0 ns on the
series image, one boot each. These boots, 2026-12-24 UTC, ask whether that is the image,
and what in it. `PLAN.md` holds the rules, each written before the first boot of its
test, and the results.

**Result:** the difference is repeatable, and it goes away when the same instructions are
linked at plain main's addresses. No cost of the new page tables is seen.

## Images

| Name | What | sha256 |
|---|---|---|
| O | plain main d146e32f5 | 884bc37e3d970126 |
| F | the series image 5ee6eedaf: #1828, #1812 and #1827 | f7279c11d845b8e6 |
| C | d146e32f5 with #1828 and #1812, without #1827 (854a81d42) | 1acecb69b3b9ecd5 |
| CT | C's finished objects linked again, code at O's addresses | 0d0be7a5c6305321 |
| CD | the same, data moved to O's addresses except `vmm.c`'s | 5b9847d29d5a5ea4 |
| CB | the same, code as in CT and data at O's addresses | e064da29c0d164c8 |

Nothing was compiled for CT, CD and CB, and all six images hold the same operator
library. CT, CD and CB print C's commit in `kernel status`.

Two images of the plan have no boots:

- **CM** (C with one 2 MB block mapped as a block again) was not run: a lookup boot of C
  (`LC`) showed that no queue, stack or task structure of the bench lies in that block.
- **OA** (O with C's data addresses) was not built: O's runtime library had been rebuilt
  after O was linked, so O no longer links to the same image. CD took its place.

## Results

`bench ipc same 1000`, ten runs per boot, `clocks fixed`; boot means in ns. Every boot is
a cold power-on boot after at least 45 s off, all 30 reached the prompt, and none had a
clock change.

| Boots | O | C | F | CT | CD | CB |
|---|---|---|---|---|---|---|
| nine (`O1` to `F3`) | 694.0 693.2 693.0 | 697.0 697.7 697.5 | 695.8 696.7 696.3 | | | |
| twelve (`T1` to `T3`) | 693.7 693.3 693.3 | 698.2 698.1 697.4 | | 694.7 694.6 694.4 | 696.7 696.5 697.6 | |
| nine (`U1` to `U3`) | 693.0 694.0 693.2 | 698.1 697.8 698.2 | | | | 693.5 693.6 695.0 |

- **C against O:** +4.0, +4.5 and +4.6 ns (0.6 to 0.7 %) in the three tests, never an
  overlap. `bench context` and `bench ipc cross` overlap in the first nine boots.
- **Same code:** of 286 functions reachable by direct calls from the bench, 285 have the
  same instructions in O and C, addresses aside. The other has two more `nop`s after its
  last branch.
- **CT:** the code's addresses alone take back 3.3 of 4.5 ns.
- **CB:** overlaps O and lies below every boot of C. The means differ by 0.63 ns
  (0.09 %), which three boots per side can't tell from nothing. One CB boot, 695.0 ns, is
  above every boot of O.
- **CD shows nothing sure.** It moved `spinlock_hw_enabled`, which every lock reads, away
  from the address it has in O, C and CT. This was found while CB was built.

## Not shown

- Whether the data or the queue pages give the last part: CB moves both. The queues lie
  at 0xffcc2000 in O and CB, at 0xffc92000 in C, CT and CD.
- Which function or address matters, and why.
- F was not linked again. It has #1827's code in addition.
- Other boards. On pi-5-1 the series image was 3.7 ns faster than plain main.

CB still differs from O in the place of `vmm.c`'s, `preempt.c`'s and `smp_boot.S`'s code,
of `task_destroy_impl`, the Rust code and `.rodata`.

## Files

| Path | What |
|---|---|
| `runs/<boot>-boot.txt` | console from the firmware to the prompt |
| `runs/<boot>-bench.log` | the bench runs and the clock state around them |
| `runs/<boot>-where.*` | addresses of queues, stacks and heap, and the first instructions of three functions, read on the board |
| `runs/check-*`, `runs/deploy-*` | boot files and variables, and the write of each image |
| `runs/result2.txt`, `runs/result3.txt` | output of `scripts/eval2.py` and `scripts/eval3.py` |
| `relink/*.ld` | the linker scripts of CT, CD and CB |
| `relink/chk.txt`, `chk3.txt`, `dat.txt`, `pathdata.txt` | which addresses differ from O |
| `scripts/` | the scripts as run, private paths replaced by `<work>`, `<scratch>`, `<repo>` |
