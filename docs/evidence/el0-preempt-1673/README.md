# #1673 board runs: the tick preempts EL0 code

Console captures of `kernel/tests/test_el0_preempt.c` on jetson-nano-1 and
pi-5-1. The boot captures were taken on cold power-on boots.

In these files home-directory paths were replaced with `~` (the source paths in
the `FAILED at` lines of the two `nofix` files). The rule also covers MAC
addresses (`<mac>`); the captures contain none. Nothing else was changed.

## Commit 0d527738a (2026-12-23)

The test kernel of that commit has three tests: `test_el0_loop_shares_its_cpu`,
`test_el0_loop_can_be_killed` and `test_el0_registers_kept_when_preempted`. The
control image is the same kernel without the calls of `preempt_el0_irq_exit()`
in `el0_irq` and `el0_fiq`.

| File | Board | Image | What it shows |
|---|---|---|---|
| `nano1-nofix.txt` | jetson-nano-1 | control | all three tests fail: the kernel task gets 0 turns, `task_kill()` gives up (-6) after 2005 ms, the tick does not preempt the EL0 loops |
| `nano1-fix.txt` | jetson-nano-1 | with the change | all three pass at boot |
| `nano1-ktest-10x.txt` | jetson-nano-1 | with the change | `ktest` from the shell, 10 repeats of each of the three tests: 30 of 30 pass |
| `pi51-nofix.txt` | pi-5-1 | control | all three tests fail, in the same way |
| `pi51-fix.txt` | pi-5-1 | with the change | all three pass at boot |
| `pi51-ktest-10x.txt` | pi-5-1 | with the change | `ktest` from the shell, 10 repeats of each of the three tests: 30 of 30 pass |

How each image is identified:

- **jetson-nano-1:** the banner in the boot capture. `nano1-fix.txt` prints
  `0d527738a`. `nano1-nofix.txt` prints `0d527738a-dirty`, because the change
  was removed from the working tree for the control image.
- **pi-5-1:** the captures start after the banner and carry no build id. The
  identification is the sha256 of the kernel that `sdwire_hash` read from the
  card before each boot:
  - control: `4744c117624012584948cf4a4bd078ee5b660639720d2c83274d5dfc52b4bc67`
  - with the change: `72346f8262b83221c7c212e237e8567c0c3b5ee06a59a9290c7d5127203bb8da`

The control captures print "preempted 1 times on CPU 1". That is an error in the
count of this commit, which included the first time a task was switched in. No
loop was preempted there. Later commits count correctly.

## Final head

Not run yet.
