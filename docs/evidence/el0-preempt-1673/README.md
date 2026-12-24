# #1673 board runs: the tick preempts EL0 code

Console captures of `kernel/tests/test_el0_preempt.c` on jetson-nano-1 and
pi-5-1, and of `bench context` on jetson-nano-1, pi-5-1 and pi-5-2. All were
taken through labctl. The boot captures of the tests were taken on cold power-on
boots.

In these files home-directory paths were replaced with `~` (the source paths in
the `FAILED at` lines of the two `nofix` files) and MAC addresses with `<mac>`
(in `bc-pi-5-2-base.txt` and `bc-jetson-nano-1-base.txt`). Nothing else was
changed.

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

## `bench context` (2026-12-23; pi-5-1 2026-12-24 UTC)

`bench context 1 1000` on production images, one cold boot per board and image:
main 55b4e9566 without the change (`base`) and 5ad3c4643, this branch with that
main merged in (`head`). The figures are the `Mean` lines, in ns. The ledger row
is in `docs/perf/context-switch.md`.

| File | Image sha256 (first 8 digits) | Runs | Mean of the runs |
|---|---|---|---|
| `bc-pi-5-1-base.txt` | `537e8a56` | 234, 233, 233, 232, 234, 233 | 233.2 |
| `bc-pi-5-1-head.txt` | `046cfc2c` | 231, 232, 232, 232, 231, 232 | 231.7 |
| `bc-pi-5-2-base.txt` | `537e8a56` | 234, 234, 234, 234 | 234.0 |
| `bc-pi-5-2-head.txt` | `046cfc2c` | 232, 233, 232, 232 | 232.3 |
| `bc-jetson-nano-1-base.txt` | `5c30e06a` | 162, 162, 161, 160, 162, 160 | 161.2 |
| `bc-jetson-nano-1-head.txt` | `2f37ebfe` | 162, 161, 162, 161, 161, 161 | 161.3 |

- **Clocks:** the Jetson ran after `clocks fixed`. `clocks` before and after the
  runs shows 0 clock changes and the EMC at 3199 MHz.
- **Build ids:** `kernel status` prints `-dirty` because untracked build logs lay
  in the tree. No tracked file differed. `bc-jetson-nano-1-head.txt` has no
  `kernel status` line; its image is identified by the sha256 of `SESSION.efi`,
  which the deploy script read back from the board. On pi-5-1 the sha256 was read
  back from the card before each boot.
- **Lost input:** the pi-5-2 console dropped some of the pasted input. That is why
  it has four runs and not six, and why its files have `Unknown benchmark` lines.
  pi-5-1 ran the same two images later, with six runs each.
  The one `Unknown command` line in `bc-jetson-nano-1-head.txt` is of the same
  kind.
- **The two Pi 5 images are not laid out alike:** `base` embeds the 32-byte stub
  of the operator library, `head` the full library of 411,008 bytes. So in `head`
  `.data` starts 409,600 bytes and `.bss` 393,216 bytes higher. The code differs
  only in `preempt_el0_irq_exit()` and its two calls, in `el0_irq` and `el0_fiq`.
  The 1.5 ns by which `head` was faster on pi-5-1 (1.8 ns on pi-5-2) is therefore
  not to be credited to this change. Both Jetson images have the full library and
  the same section addresses.

## Shared series (2026-12-24 UTC)

This change was run on the boards together with other open branches, in images
built from tree 5ee6eedaf: main d146e32f5 with #1809, #1693 part 1, #1695 and this branch
at a01e2e45d. The captures are in `docs/evidence/series-1693-1812/`, which comes
with PR #1828.

**pi-5-1:**

- 10 of 10 cold boots and the boot for the SSH test passed, as reported by the
  session that ran the series.
- Test image T2: the four tests of `test_el0_preempt.c` passed in 10 of 10 repeats
  each, ignored=0. In each repeat the exit path made 327 calls of `schedule()`,
  with 0 faults of the pending flag or the interrupt mask.
- Test image T1: `test_cpu_that_is_off_gets_no_tasks` failed. This change is not
  the cause: the test fails on plain main d146e32f5 on this board too, and the T1
  image passes it on pi-5-2 (#1832).

**jetson-nano-1:**

- 10 of 10 boots passed, as reported by the same session.
- Test image T2: the four tests of `test_el0_preempt.c` passed in 10 of 10 repeats
  each, ignored=0. In each repeat the exit path made 327 calls of `schedule()`,
  with 0 faults of the pending flag or the interrupt mask.
- Test image T1: the 14 tests that exist in the Jetson image passed in 10 of 10
  repeats each. The log ends with "1 total failure(s)" because the filter also
  names `test_cpu_that_is_off_gets_no_tasks`, which is not built for the Jetson
  ("not found (0 runs)").
- Boot for the SSH test: one check of #1695 (PR #1827) failed, as reported by the
  same session: the session of a client that had dropped its connection stayed.
  #1827 is being fixed and is not merged together with this change.

Because #1827 stays out, `sched.c` of the merged head differs from tree 5ee6eedaf,
so one more boot per board on the exact head repeats the four tests of
`test_el0_preempt.c`; its result goes into the text of PR #1812.
