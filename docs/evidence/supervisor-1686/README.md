# Task-switch code before and after PR #1728 (#1686)

PR #1728 changes `kernel/sched/`, which calls for a `bench context`
measurement on a Pi 5 and a Jetson (`docs/perf/context-switch.md`). The Jetson
was **not measured**. This directory shows instead that the task-switch code of
the Jetson image is the same before and after. The Pi 5 images were compared in
the same way.

**Result: identical apart from relocated addresses, on both boards.** 46
functions (Jetson 3579 instructions, Pi 5 3530). No instruction, struct offset
or constant differs.

## Builds

| | Commit | Board | `slmos.bin` sha256 |
|---|---|---|---|
| before | `b9f93b7f` (`main`) | Jetson | `4b97f6de89816de0a1bee17f1a030da3895d566c4793416a3d452640fd31e938` |
| after | `4db8d71d` (PR branch with that `main` merged in) | Jetson | `71a6768a10c37ede34a4388d857cd0821e66a319ef2c8f9d918f64b2afd86954` |
| before | `b9f93b7f` | Pi 5 | `c124b8d76b47c68ce136a72c846cfdde6cd0131fd5f0fb3044840cbe53641efc` |
| after | `4db8d71d` | Pi 5 | `4a5f8b48c86c0cc6d235b4c21ccfee944c0dfeda982b477d848cd99ed0b3dfe7` |

All are default production images, built on 2026-12-22 with
aarch64-none-elf-gcc 13.3.1 (Arm GNU Toolchain 13.3.Rel1). In each source tree:

```bash
make kernel PLATFORM=JETSON_ORIN_NANO KERNEL_BUILD_DIR=build/kernel-jetson-m
make kernel PLATFORM=RASPI5 KERNEL_BUILD_DIR=build/kernel-pi5-m
```

The CMake options are the same on both sides, and all four images embed the same
GPU operator library (sha256 `3a922fe980d4f839...`). The "before" source is a
`git archive` export, so those images report their commit as `unknown`. The image
hashes contain the build time and do not reproduce.

## Functions

- `kernel/sched/sched.c`: `schedule`, `sched_finish_switch`, `yield`,
  `scheduler_add_task`, and the static functions that they branch to:
  `pick_next_task`, `pick_ready_locked`, `remove_from_cpu_queue_locked`,
  `add_to_cpu_queue_locked`, `update_deadline_boost`, `spin_unlock`,
  `scheduler_add_task_to_cpu.part.0`
- `kernel/sched/task.c`: `task_block_begin`, `task_wake_locked`,
  `task_create_with_priority`, `task_exit`
- `kernel/arch/arm64/context.S`: `switch_to`
- The 30 other global functions that these 16 call directly, for example
  `smp_notify_cpu`, `task_set_current` and `steal_deque_push`: `CALLEES` and
  `RUST` in `compare.py`. Five of them are Rust and are not in the C objects, so
  they are compared in the linked `slmos.elf` only.

## What the comparison masks

Nothing in the instruction words. `compare.py` compares every word and every
relocation of the unlinked objects, where a struct offset or a constant is still
plain in the instruction and an address is a named relocation. In the listings,
only the start address of each function is removed.

`switch.diff` holds every difference, 56 lines per board in the same three groups:

| Lines | Difference | Why it is only an address |
|---|---|---|
| 11 | direct branches (9 in `schedule`, 1 each in `scheduler_add_task` and `scheduler_terminate_task`) | same branch instruction to the same function in the same file. `sched_drain_cpu_runqueue`, which the PR changes, lies between and grew, so the distance changed |
| 9 | calls from two Rust functions to C functions, in the linked image | same `bl` to the same function, which moved by 64 bytes |
| 36 | relocations to message strings (`task_create_with_priority`, `task_exit`, `pmm_alloc_pages`, `pmm_free_pages`) | same instruction and same text at another position in the string section. The two source trees have paths of different length, and `__FILE__` strings lie before them. `result.txt` prints each text |

Also checked, because a relocation such as `.bss+0xd70` names only a position:
the data symbols of each object have the same names, sizes and positions, the
`.rodata` and `.data` contents are the same, and strings at an unchanged position
have the same text apart from the source tree's path.

In the linked `slmos.elf`, a word differs only where the object has a relocation
or one of those branches. The linker changed no other word.

**Control:** with one struct offset changed by hand in a copy of an "after"
image (`0x338` to `0x340` in `sched_finish_switch`), `compare.py` reports it as
unexplained and exits with 1. This was run once, on an earlier pair of images
(`4215b686` and `23660e75`).

## What this does not show

- The cost in nanoseconds. `schedule` moved by 64 bytes (same offset in its
  cache line) and `sched_finish_switch` by 44 bytes (still inside one line).
  An effect of that placement on timing is not excluded.
- Functions outside the list, such as the timer and interrupt handlers, and what
  the 30 called functions call in turn.
- Rust code apart from the five functions named above. The Rust objects were not
  compared; the PR changes no Rust source.

## Files

- `compare.py`: the comparison. Usage: `compare.py <before build dir> <after build dir> <before source> <after source> <output dir>`
- `jetson/`, `pi-5/`: per board
  - `result.txt`: its output
  - `switch.diff`: `diff -u0` of `before.txt` and `after.txt`
- `jetson/` only:
  - `raw-before.txt`, `raw-after.txt`: `objdump -dr` of each function
  - `before.txt`, `after.txt`: the same as offset, word, instruction, relocation
- `board/`: console captures from pi-5-2, next section

## Board captures (`board/`)

The captures behind the hardware figures in PR #1728, pi-5-2, 2026-12-22
(times in the files are UTC). Each part of a `serial-*` file starts with a line
that gives the time and the labctl call; the text after it is what labctl
returned, so these are transcripts, not raw logs. The `boot-*` files are the
files that `boot_test` wrote.

| File | Image (`slmos.bin` sha256) | Content |
|---|---|---|
| `serial-4db8d71d-and-before.txt`, 23:30 to 23:39 | `4db8d71d`, production (`4a5f8b48c86c0cc6...`) | `bench context 1 1000` six times (the "after" side); two tasks pinned to CPU 2 for 40 s, three times; `cpu resurrect 2` during that load |
| same file, 23:41 to 23:42 | `4db8d71d`, test kernel (`5a5db76e90e39b94...`) | the seven new tests, 10 times each; `test_supervisor_restarts_cpu_that_is_off` turns CPU 3 off and the supervisor restarts it |
| same file, 23:43 to 23:44 | `b9f93b7f`, production (`c124b8d76b47c68c...`), reports its commit as `unknown` | `bench context 1 1000` six times (the "before" side); the same load on the old code: the busy CPU is "resurrected" and task B never finishes |
| `boot-987b1fa7-01.txt` to `-10.txt` | `987b1fa7`, production (`9d6896b0e8933115...`) | the 10 cold boots |
| `serial-987b1fa7.txt`, 00:28 to 00:36 | same image | one `bench context` run; the load three times; `cpu resurrect 2` during it |
| same file, 00:38 | `987b1fa7`, test kernel (`a4b8ea05d94cd69f...`) | the seven tests, 10 times each, with CPU 3 off and restarted |

The `987b1fa7` images embed a 32-byte stub instead of the GPU operator library,
so that `bench context` run is not comparable with the six-run pair. The console
files of the 10 cold boots of `4db8d71d` are not included. Every boot prints one
`[ERROR]` line, for the empty `pcie1` slot (#1622).
