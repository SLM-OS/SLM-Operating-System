# A secondary CPU's death and restart (#1883)

Captures from 2026-12-27 UTC on pi-5-2 and jetson-nano-1.

## Images

| Name | Commit | Notes |
|---|---|---|
| head | e71ca45bc | the change, production, default options; its Pi 5 image embeds the 529920 B operator library |
| diag | b618b30ce | head plus `fault-command.patch`: the shell commands `cpu fault <N> [locked]` and `cpu loop` |
| main | ac0ead9d3 | without the change; its Pi 5 image has no operator library |
| head2, main2 | 3f55a6ed1, e6f928ae5 | the same pair after merging #1863, both with the operator library |

#1863 changes only comments in the files that the Pi 5 and Jetson images use, so the runs on head stand for head2.
The two image pairs differ in one way that matters for the benches: head and main place `.data` about 520 KB apart on the
Pi 5, head2 and main2 do not.

## Cold boots, pi-5-2, head

**10 of 10 pass.** Boot 1 is in `pi-5-2-console.log` (03:33:30Z), boots 2 to 10 are in `boots/`. Each reached the prompt
with 3 of 3 secondary CPUs online. The only `[ERROR]` line is the known pcie1 link training timeout (#1622).

## Forced faults, pi-5-2, diag

A task pinned to the CPU reads an unmapped address; the production supervisor does the rest. One pinned task waits in the
CPU's queue each time (`pi-5-2-console.log`, 03:32:33Z to 03:33:09Z).

| Step | Result |
|---|---|
| parallel loop before | 4 CPUs |
| fault 1 and fault 2 on CPU 2 | the running task ended, the CPU restarted, the pinned task was kept and ran on CPU 2; the next loop used 4 CPUs |
| fault 3 on CPU 2 | the pinned task ended by name; the CPU stays off until a reboot; `cpu resurrect 2` is refused (-5); the loop used 3 CPUs |
| fault on CPU 3 with its own run-queue lock held | the CPU stays off, said once; CPU 0 kept running; the loop used 2 CPUs |

`slots used` grows by one per fault: the ended task's own slot, which is kept for its owner (`docs/smp.md`). The idle task's
slot is reused.

Not shown on hardware: moving an unpinned queued task when its CPU dies. CPU 0 took the task before the fault each time.
The QEMU tests cover it.

## jetson-nano-1

UEFI-direct through the session slot, warm reboots from SD Linux, in the order head, main, head, main. On head, 6 of 6 CPUs
were online and `bench smp` completed on CPUs 1 to 5. The board has no automatic restart of a CPU, so no fault was forced.
`jet-check-before.txt` and `jet-check-after.txt` show the boot state before and after: identical.

## Benches

Means of the run means, in ns, with the range of the runs.

| Board | Bench | Without | With | Difference |
|---|---|---|---|---|
| jetson-nano-1, 2 boots per side, `clocks fixed` | context | 161.1 (159-163, n=10) | 161.1 (161-162, n=9) | 0.0 |
| | ipc same | 699.3 (695-704, n=9) | 686.3 (681-701, n=9) | -13.0 (-1.9 %), ranges overlap |
| pi-5-2, main2 and head2, 3 cold boots per side, alternating | context | 233.2 (232-234, n=6) | 235.2 (235-236, n=6) | **+2.0 (+0.9 %)**, no overlap |
| | ipc same | 920.3 (912-928, n=6) | 911.3 (903-919, n=6) | -9.0 (-1.0 %), ranges overlap |
| pi-5-2, main and head, 3 cold boots per side | context | 233.0 (231-234, n=8) | 235.6 (234-237, n=8) | +2.6 (+1.1 %), ranges meet at 234 |
| | ipc same | 927.2 (921-938, n=9) | 913.0 (906-922, n=7) | -14.2 (-1.5 %), ranges overlap |

The first Pi 5 pair was repeated because of the operator library. The second pair confirms the cost.

`schedule()` changes in one way: it stores `next->on_cpu` before it takes the task off the queue, with two compiler barriers
(no barrier instruction). The compiler then allocates registers differently, and the function grows from 881 to 890
disassembly lines on the Pi 5. Which part of that costs the 2 ns was not looked for.
