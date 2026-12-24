# `bench ipc same` on jetson-nano-1: written before the first boot (2026-12-23 PST)

Question: is the series' 692.2 (O) against 696.0 ns (F), one boot each, the image or the boot?

- **Images:** O d146e32f5 (884bc37e), F 5ee6eedaf (f7279c11), C = d146e32f5 + #1828 e1f92745a + #1812 a01e2e45d, without
  #1827. Same operator library. Hashes in IMAGES.txt.
- **Boots:** nine cold ones, O F C, F C O, C O F. `--session --no-reboot`, `power_off`, at least 45 s at 0 W, `power_on`.
- **Per boot** (`jb.py`): `clocks fixed`; `bench context 1 1000` six times, `bench ipc same 1000` and `bench ipc cross 1000` ten
  times each; `clocks` before and after. Every boot must show 0 clock changes, the image's sha, 6 CPUs, no new `[ERROR]`.
- **Rule:** the value of a boot is the mean of its runs. A difference from O counts if all three boots of the image lie on
  one side of all three boots of O. Its size is the difference of the means of the three boot means.
  By chance alone this happens in 2 of 20 cases (both directions) per figure and image. So with six comparisons one false
  hit is likely enough: size and direction are always given with it. The two boots of the series are not counted in.
- **`ipc same` is the question asked.** `context` and `cross` are judged by the same rule and reported.
- **If C differs:** compare the code of the switch, IPC and entry functions (same instructions, other addresses?). An
  address change counts as the explanation only if shown, for example with an image that has the same code moved.
- No boot is repeated for its figure. A boot that doesn't meet the conditions doesn't count, is reported, and stops the run.
- If pi-5-1 becomes free: finish the round, do pi-5-1, come back.

## Result (nine boots, 2026-12-24 07:0x-07:43 UTC; all PASS, 0 clock changes)

ns, boot means. ipc same: O 694.0 693.2 693.0 | F 695.8 696.7 696.3 | C 697.0 697.7 697.5. F +2.9 (+0.41 %), C +4.0 (+0.58 %): both
differ by the rule. context 1 and ipc cross: overlap for both images.
Code (path.py): of 286 functions reachable by direct calls from the two bench tasks, schedule and the switch, 285 have the same
instructions in O and C (addresses taken out). The other, maybe_arm_resched_trampoline, has two more nops after its last
branch. Indirect calls are not followed. So the cause is not shown; two candidates:
 M  mapping: 0x83200000-0x833fffff holds the end of the image and the start of the heap; #1828 maps it with 4 KB pages.
    No static data of the bench lies there; whether its stacks or queues do has not been looked at.
 A  addresses: text moved by up to some hundred bytes, .bss after l3_image_edge by 0x2000, the image end by 0x10000.

## Proposed test (NOT approved, nothing built): four images, three rounds, rotated order, same per-boot script and rule
 O, C as above. CM = C with that block mapped as one executable 2 MB block (measurement only, never committed).
 OA = O with 0x2000 of unused .bss at l3_image_edge's place, so data addresses are C's. Check addresses with fn.py before booting.
 CM on O's side of C: mapping. OA on C's side of O: data addresses. Neither: open, reported as open.

## The test as run (approved by the lead 2026-12-24; written before its first counted boot)

**Where the bench's memory lies** (lookup boot LC of image C, not counted, run/LC-where.txt): queues at 0xffc92000-0xffc95fff, stacks
at 0xffb00000 and 0xffb40000, task structs in .bss. Nothing of it lies in 0x83200000-0x833fffff. The replay of the page
allocator was confirmed by the queue pointers in 3 of 3 runs. So CM is expected to change nothing and is not run.
**OA is not built:** O's runtime library was rebuilt after O was linked, so O no longer relinks to the same image. C does,
byte for byte. Both causes are therefore tested on C, by linking its finished objects again (nothing compiled):
- **CT** = C with the code at O's addresses (chk.txt). Not at O's: vmm.c (at the end, vmm_user_addrspace_switch at the same offset in
  16 KB), preempt.c, smp_boot.S; task_destroy_impl. Rust code and .rodata move too.
- **CD** = C with the data at O's addresses; vmm.c's own .bss (page tables) goes to the end instead, into the block with 4 KB pages.
Same objects, same operator library; functions are compared with addresses taken out.
**Order:** T1: O CT C CD. T2: C O CD CT. T3: CD C CT O. Per boot as before; after the bench, where.py (addresses, first
instructions of three functions as in the ELF, because C, CT and CD show the same sha).
**Judged on ipc same only.** O against C of these boots must repeat (all three C above all three O), else stop and report.
"Back" for CT or CD: all three boots below all three of C (by chance 1 in 20). Share = (C - image) / (C - O).
Full: share 75 % or more. Partial: back, but less. Not back: overlap with C or above it.
| CT | CD | Meaning |
|---|---|---|
| full | not | the code's addresses are the cause |
| not | full | the data's addresses are the cause |
| partial | partial | both contribute if the shares add up to 75-125 %; else the rest is open, with its size |
| full | full | addresses are the cause; either move is enough, how they interact is open |
| full | partial | code addresses are enough; data addresses count too |
| partial | full | data addresses are enough; code addresses count too |
| partial | not, or the reverse | that part is explained, the rest is open, with its size |
| not | not | not shown: stop and report |
An image clearly faster than O or slower than C shows that layout alone moves the figure by that much; it is reported, and does
not by itself explain C against O. No boot is repeated for its figure.
**Seen in T1-O, written before the second boot:** O's queues lie at 0xffcc2000, C's (LC) at 0xffc92000: the same offset in 64 KB, other
upper bits. The stacks lie at the same place. So the queue pages are a third thing that differs; where.py logs them per boot. If neither
CT nor CD comes back, or CT and CD boots have other queue addresses than C's, this is named as open, not ruled out.

## Result (twelve boots, 2026-12-24 07:56-08:33 UTC; all PASS, 0 clock changes; run/result2.txt)
ipc same, ns: O 693.7 693.3 693.3 | CT 694.7 694.6 694.4 | CD 696.7 696.5 697.6 | C 698.2 698.1 697.4.
- O against C repeats: +4.47 ns (+0.64 %).
- CT: back in all three boots, share 74.6 %: 0.4 points under the 75 % set for "full", so **partial**. +1.13 ns (+0.16 %) over O is left.
- CD: **not back** (697.6 is above C's lowest, 697.4). Its mean is 22 % of the way; not shown.
By the table: about three quarters (3.3 of 4.5 ns) come from the addresses of the kernel's code; the other 1.1 ns are open.
Mapping: CT has C's mapping, so it cannot be more than those 1.1 ns, and nothing the bench allocates lies in the block with 4 KB pages.
Left in CT that differs from O: data addresses, queue pages (0xffc92000 in C, CT, CD; 0xffcc2000 in O), vmm.c and preempt.c code, Rust code, .rodata.
Not tested: CT and CD together, the queue pages, which function matters, F, the other boards.

## Correction to CD (found while building CB, 2026-12-24)
vmm.c's .bss is not only page tables: it holds spinlock_hw_enabled, which every lock reads (23 of the bench's functions). CD had moved
it to 0x832fb00c, into the block with 4 KB pages; O, C and CT have it at 0x80b8e00c. So CD was not "the data at O's
addresses", and its "not back" says nothing sure about the data's addresses. CT is not affected.

## Last test (approved by the lead 2026-12-24; written before its first boot)
**CB** (e064da29c0d164c8) = C's objects linked again: code as in CT, data at O's addresses. relink/pathdata.txt, taken from the code of the
286 functions: one data address on the path differs from O, l1_table, a page table that only the page walker reads. The same check
gives 182 for C and CT, 15 for CD. __kernel_end is O's 0x83390000, so the allocator starts where O's does; whether the queue
pages follow (0xffcc2000) is logged per boot by where.py. To make room, kbuf.c, ncmem.c and test_elf.c data and three Rust
benchmark buffers changed places. Not at O's: the code of vmm.c, preempt.c, smp_boot.S, task_destroy_impl, Rust code, .rodata.
**Order:** U1: O CB C. U2: CB C O. U3: C O CB. Same script, same conditions, ipc same only.
- O against C must repeat (all C above all O), else stop and report.
- **Gone:** CB overlaps with O (not all three CB above all three O). Then C against O is explained by addresses.
  An overlap can hide a small rest: the difference of the means is given with it.
- **A rest stays:** all three CB above all three O. Its size is CB - O; it stays open, goes to the owner, and no further image is built.
- CB below all of O: reported; addresses alone then move the figure by more than the whole difference.
- If the queue pages do not follow, that is said with the result.
No boot is repeated for its figure.

## Result (nine boots, 2026-12-24 08:44-09:15 UTC; all PASS, 0 clock changes; run/result3.txt)
ipc same, ns: O 693.0 694.0 693.2 | CB 693.5 693.6 695.0 | C 698.1 697.8 698.2.
- O against C repeats: +4.63 ns (+0.67 %).
- **CB: gone by the rule.** It overlaps O (693.5 and 693.6 are under O's 694.0) and lies below all of C.
- Difference of the means CB - O: +0.63 ns (+0.09 %). Three boots a side can't tell that from nothing. One CB boot (695.0) is above all O.
- The queue pages followed: 0xffcc2000 in all three CB boots, as in O.
CB has C's instructions and C's page tables, so addresses explain C against O; no cost of the mapping is seen.
CB against CT moves data addresses and queue pages together: which of the two gives the last part is not separated.
After U1-CB's measurement a mistyped confirmation token was refused; the board only stayed on about 2.5 min longer.
